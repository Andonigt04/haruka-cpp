#include "Haruka/Renderer/GpuGridMultigrid.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

namespace Haruka::Renderer {

namespace {
// Mismo orden que `grid_multigrid.comp`.
enum Op { OP_SETUP = 0, OP_SMOOTH, OP_RESTRICT, OP_PROLONG, OP_TAIL,
          OP_PCG_INIT1, OP_PCG_INIT2, OP_PCG_DOT, OP_PCG_P, OP_PCG_Q, OP_PCG_X, OP_PCG_FINAL, OP_PCG_RED, OP_MASK_CLEAR = 13, OP_MASK0 = 14, OP_COMPACT = 15 };
constexpr int kFields = 6;   // x, b, d, wx, wy, wz
// Los bloques dispersos (no LANZAR los grupos de 128 celdas sin sistema: lista por nivel + dispatch indirecto): A/B
// `HARUKA_MG_SPARSE=1`, APAGADO de serie. La versión de 20-11 tarde (saltar dentro de un dispatch denso) era exacta pero no
// ahorraba nada; ésta (20-11 noche) está SIN MEDIR. Apagado no cuesta ni los dispatches de máscaras y listas.
bool sparseBlocksEnv() { static const bool s = [] { const char* e = std::getenv("HARUKA_MG_SPARSE"); return e && e[0] == '1'; }(); return s; }
}

bool GpuGridMultigrid::sparseOn() const { return m_cfg.sparse >= 0 ? m_cfg.sparse != 0 : sparseBlocksEnv(); }

bool GpuGridMultigrid::init(RHI::Device* dev, const Config& cfg) {
    shutdown();
    if (!dev || cfg.nx < 1 || cfg.ny < 1 || cfg.nz < 1) return false;
    m_dev = dev;
    m_cfg = cfg;
    const std::string cs = Shader::baseDir() + "shaders/grid_multigrid.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = m_dev->createPipeline(pd); }
    if (!RHI::valid(m_pipe)) { m_dev = nullptr; return false; }

    // Los niveles: cada eje a la mitad (redondeando hacia arriba) mientras pase de 1, hasta que ninguno pase de `maxCoarseDim`.
    int n[3] = { cfg.nx, cfg.ny, cfg.nz };
    int32_t off = 0;
    for (;;) {
        m_dims.insert(m_dims.end(), { n[0], n[1], n[2], off });
        off += kFields * n[0] * n[1] * n[2];
        if (std::max({ n[0], n[1], n[2] }) <= std::max(cfg.maxCoarseDim, 1) || (int)m_dims.size() / 4 == kMaxLevels) break;
        for (int& a : n) a = a > 1 ? (a + 1) / 2 : 1;
    }
    // El bloque del gradiente conjugado, detrás de los niveles: sol · r · p · q (nivel 0), sumas parciales (dos, una por grupo)
    // y escalares.
    const int32_t n0 = cfg.nx * cfg.ny * cfg.nz, groups0 = (n0 + 127) / 128, pcgOff = off;
    off += 4 * n0 + 2 * groups0 + 4;
    // LAS MÁSCARAS de los bloques dispersos (un float por grupo de 128 celdas de cada nivel), detrás de todo.
    const int32_t maskOff = off;
    m_maskGroups = 0;
    for (size_t l = 0; l < m_dims.size() / 4; ++l) m_maskGroups += (m_dims[4 * l] * m_dims[4 * l + 1] * m_dims[4 * l + 2] + 127) / 128;
    off += m_maskGroups;
    const std::vector<float> zero((size_t)off, 0.0f);
    m_buf = m_dev->createBuffer(RHI::BufferUsage::Storage, zero.size() * sizeof(float), zero.data(), RHI::BufferMemory::Static);
    // LAS LISTAS de grupos con sistema por nivel y sus argumentos de dispatch INDIRECTO (bloques dispersos): [4·nivel] cabeceras
    // (grupos, 1, 1, -) y detrás las listas. Siempre creado y ligado (el shader lo nombra); se usa con `HARUKA_MG_SPARSE=1`.
    {
        std::vector<uint32_t> act((size_t)(4 * kMaxLevels + m_maskGroups), 0u);
        for (int l = 0; l < kMaxLevels; ++l) { act[(size_t)4 * l + 1] = 1u; act[(size_t)4 * l + 2] = 1u; }
        m_act = m_dev->createBuffer(RHI::BufferUsage::Indirect, act.size() * sizeof(uint32_t), act.data(), RHI::BufferMemory::Static);
    }

    // Un UBO fijo por (operación, nivel): en Vulkan no se puede cambiar uno entre dispatches del mismo frame.
    const int L = levels();
    const int32_t per[4] = { cfg.periodic[0] ? 1 : 0, cfg.periodic[1] ? 1 : 0, cfg.periodic[2] ? 1 : 0, 0 };
    // La cola: desde el primer nivel pequeño (el más grueso, como mucho).
    m_tail = L - 1;
    for (int l = 0; l < L; ++l) if (m_dims[4 * l] * m_dims[4 * l + 1] * m_dims[4 * l + 2] <= cfg.tailCells) { m_tail = l; break; }
    auto make = [&](int op, int color, int sweeps, int l, int lc) {
        PassUBO u{};
        u.op[0] = op; u.op[1] = color; u.op[2] = sweeps; u.op[3] = m_tail;
        for (int q = 0; q < 4; ++q) { u.dimF[q] = m_dims[4 * l + q]; u.dimC[q] = lc < L ? m_dims[4 * lc + q] : 0; u.per[q] = per[q]; }
        u.per[3] = L;
        for (int k = 0; k < L; ++k) for (int q = 0; q < 4; ++q) u.lv[k][q] = m_dims[4 * k + q];
        u.pcg[0] = pcgOff; u.pcg[1] = groups0; u.pcg[2] = maskOff; u.pcg[3] = sparseOn() ? 1 : 0;
        u.misc[0] = cfg.prolongAlpha; u.misc[1] = cfg.omega;
        return m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(u), &u, RHI::BufferMemory::Static);
    };
    m_ubo.assign((size_t)L * kPerLevel, RHI::BufferHandle{});
    for (int l = 0; l + 1 < L; ++l) {
        m_ubo[(size_t)l * kPerLevel + kSetup]    = make(OP_SETUP, 0, 0, l, l + 1);
        m_ubo[(size_t)l * kPerLevel + kSmooth0]  = make(OP_SMOOTH, 0, 0, l, l + 1);
        m_ubo[(size_t)l * kPerLevel + kSmooth1]  = make(OP_SMOOTH, 1, 0, l, l + 1);
        m_ubo[(size_t)l * kPerLevel + kRestrict] = make(OP_RESTRICT, 0, 0, l, l + 1);
        m_ubo[(size_t)l * kPerLevel + kProlong]  = make(OP_PROLONG, 0, 0, l, l + 1);
    }
    if (L == 1) {   // un solo nivel (rejilla ya pequeña): suavizar también hace falta
        m_ubo[kSmooth0] = make(OP_SMOOTH, 0, 0, 0, 1);
        m_ubo[kSmooth1] = make(OP_SMOOTH, 1, 0, 0, 1);
    }
    const int pcgOps[kPcgUbos][2] = { { OP_PCG_INIT1, 0 }, { OP_PCG_INIT2, 0 }, { OP_PCG_DOT, 0 }, { OP_PCG_P, 1 }, { OP_PCG_P, 0 },
                                      { OP_PCG_Q, 0 }, { OP_PCG_X, 0 }, { OP_PCG_FINAL, 0 }, { OP_PCG_RED, 0 }, { OP_PCG_RED, 1 } };
    for (int q = 0; q < kPcgUbos; ++q) m_pcgUbo[q] = make(pcgOps[q][0], pcgOps[q][1], 0, 0, L > 1 ? 1 : L);
    m_maskClearUbo = make(OP_MASK_CLEAR, 0, 0, 0, L > 1 ? 1 : L);
    m_mask0Ubo = make(OP_MASK0, 0, 0, 0, L > 1 ? 1 : L);
    m_compactUbo = make(OP_COMPACT, 0, 0, 0, L > 1 ? 1 : L);
    m_tailUbo = make(OP_TAIL, std::max(cfg.smoothPre, 0), std::max(cfg.coarseSweeps, 1), L - 1, L);
    return RHI::valid(m_buf);
}

void GpuGridMultigrid::shutdown() {
    if (!m_dev) return;
    for (auto& b : m_ubo) if (RHI::valid(b)) m_dev->destroy(b);
    m_ubo.clear();
    if (RHI::valid(m_tailUbo)) m_dev->destroy(m_tailUbo);
    for (auto& b : m_pcgUbo) { if (RHI::valid(b)) m_dev->destroy(b); b = {}; }
    if (RHI::valid(m_maskClearUbo)) m_dev->destroy(m_maskClearUbo);
    if (RHI::valid(m_mask0Ubo)) m_dev->destroy(m_mask0Ubo);
    if (RHI::valid(m_compactUbo)) m_dev->destroy(m_compactUbo);
    if (RHI::valid(m_act)) m_dev->destroy(m_act);
    m_maskClearUbo = {}; m_mask0Ubo = {}; m_compactUbo = {}; m_act = {};
    if (RHI::valid(m_buf)) m_dev->destroy(m_buf);
    if (RHI::valid(m_pipe)) m_dev->destroy(m_pipe);
    m_tailUbo = {}; m_buf = {}; m_pipe = {};
    m_dims.clear();
    m_dev = nullptr;
}

void GpuGridMultigrid::run(RHI::Context* ctx, RHI::BufferHandle ubo, uint32_t threads) {
    ctx->bindUniformBuffer(0, ubo);
    ctx->dispatch((threads + 127u) / 128u, 1, 1);
    ctx->memoryBarrier(RHI::Barrier_Storage);   // compute → compute
}

void GpuGridMultigrid::runLevel(RHI::Context* ctx, RHI::BufferHandle ubo, int level, uint32_t threads) {
    if (!sparseOn()) { run(ctx, ubo, threads); return; }
    // Solo los grupos con sistema del nivel (su lista, `OP_COMPACT`): los vacíos no se lanzan.
    ctx->bindUniformBuffer(0, ubo);
    ctx->dispatchIndirect(m_act, (size_t)16 * (size_t)level);
    ctx->memoryBarrier(RHI::Barrier_Storage);
}

void GpuGridMultigrid::bindAll(RHI::Context* ctx) {
    ctx->bindPipeline(m_pipe);
    ctx->bindStorageBuffer(2, m_buf);
    ctx->bindStorageBuffer(3, m_act);
}

void GpuGridMultigrid::setup(RHI::Context* ctx) {
    if (!ready() || !ctx) return;
    bindAll(ctx);
    // Las máscaras de los bloques dispersos: a 0, la del nivel 0 de lo que escribió quien lo usa; las gruesas las pone OP_SETUP.
    if (sparseOn()) {
        run(ctx, m_maskClearUbo, (uint32_t)m_maskGroups);
        run(ctx, m_mask0Ubo, (uint32_t)(m_dims[0] * m_dims[1] * m_dims[2]));
    }
    for (int l = 0; l + 1 < levels(); ++l) {
        const int* c = &m_dims[4 * (l + 1)];
        run(ctx, m_ubo[(size_t)l * kPerLevel + kSetup], (uint32_t)(c[0] * c[1] * c[2]));
    }
    if (sparseOn()) run(ctx, m_compactUbo, (uint32_t)m_maskGroups);   // las listas, con todas las máscaras ya puestas
}

void GpuGridMultigrid::smooth(RHI::Context* ctx, int level, int sweeps) {
    if (!ready() || !ctx || level < 0 || level >= levels() || (level + 1 == levels() && levels() > 1)) return;
    bindAll(ctx);
    const int* d = &m_dims[4 * level];
    const uint32_t n = (uint32_t)(d[0] * d[1] * d[2]);
    for (int s = 0; s < sweeps; ++s) {
        runLevel(ctx, m_ubo[(size_t)level * kPerLevel + kSmooth0], level, n);
        runLevel(ctx, m_ubo[(size_t)level * kPerLevel + kSmooth1], level, n);
    }
}

void GpuGridMultigrid::cycle(RHI::Context* ctx, int l) {
    if (l >= m_tail) {   // la cola: un grupo
        ctx->bindUniformBuffer(0, m_tailUbo);
        ctx->dispatch(1, 1, 1);
        ctx->memoryBarrier(RHI::Barrier_Storage);
        return;
    }
    const int* f = &m_dims[4 * l];
    const int* c = &m_dims[4 * (l + 1)];
    const uint32_t nf = (uint32_t)(f[0] * f[1] * f[2]), nc = (uint32_t)(c[0] * c[1] * c[2]);
    const size_t u = (size_t)l * kPerLevel;
    for (int s = 0; s < m_cfg.smoothPre; ++s) { runLevel(ctx, m_ubo[u + kSmooth0], l, nf); runLevel(ctx, m_ubo[u + kSmooth1], l, nf); }
    runLevel(ctx, m_ubo[u + kRestrict], l + 1, nc);
    cycle(ctx, l + 1);
    runLevel(ctx, m_ubo[u + kProlong], l, nf);
    // Al subir, los colores al revés: el V-ciclo queda simétrico.
    for (int s = 0; s < m_cfg.smoothPost; ++s) { runLevel(ctx, m_ubo[u + kSmooth1], l, nf); runLevel(ctx, m_ubo[u + kSmooth0], l, nf); }
}

void GpuGridMultigrid::vcycle(RHI::Context* ctx) {
    if (!ready() || !ctx) return;
    bindAll(ctx);
    cycle(ctx, 0);
}

void GpuGridMultigrid::pcg(RHI::Context* ctx, int iters) {
    if (!ready() || !ctx) return;
    bindAll(ctx);
    const uint32_t n0 = (uint32_t)(m_dims[0] * m_dims[1] * m_dims[2]);
    run(ctx, m_pcgUbo[kPcgInit1], n0);
    run(ctx, m_pcgUbo[kPcgInit2], n0);
    for (int it = 0; it < iters; ++it) {
        cycle(ctx, 0);                                    // z = M⁻¹·r en x del nivel 0
        run(ctx, m_pcgUbo[kPcgDot], n0);
        run(ctx, m_pcgUbo[kPcgRedRz], 128);
        run(ctx, m_pcgUbo[it == 0 ? kPcgPFirst : kPcgP], n0);
        run(ctx, m_pcgUbo[kPcgQ], n0);
        run(ctx, m_pcgUbo[kPcgRedPq], 128);
        run(ctx, m_pcgUbo[kPcgX], n0);
    }
    run(ctx, m_pcgUbo[kPcgFinal], n0);
}

int GpuGridMultigrid::dispatchesPcg(int iters) const { return 3 + iters * (dispatchesPer(1) - (levels() - 1) + 6); }

bool GpuGridMultigrid::uploadLevel0(const std::vector<float>& level0) {
    if (!ready()) return false;
    const size_t n = (size_t)m_dims[0] * m_dims[1] * m_dims[2];
    if (level0.size() != 6 * n) return false;
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, level0.size() * sizeof(float), level0.data(), RHI::BufferMemory::Static);
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        c->copyBuffer(t, m_buf, 0, 0, level0.size() * sizeof(float));
        c->memoryBarrier();
        RHI::FenceHandle f = c->signalFence();
        m_dev->endFrame();
        if (RHI::Context* c2 = m_dev->beginFrame()) {
            if (RHI::valid(f)) { c2->waitFence(f, 10000000000ull); c2->deleteFence(f); }
            m_dev->endFrame();
        }
    }
    m_dev->destroy(t);
    return true;
}

bool GpuGridMultigrid::readX(std::vector<float>& x) {
    x.clear();
    if (!ready()) return false;
    const size_t bytes = (size_t)m_dims[0] * m_dims[1] * m_dims[2] * sizeof(float);
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    RHI::FenceHandle f{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        c->copyBuffer(m_buf, t, 0, 0, bytes);
        c->memoryBarrier();
        f = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(f)) { c2->waitFence(f, 10000000000ull); c2->deleteFence(f); }
        m_dev->endFrame();
    }
    const float* p = (const float*)m_dev->mappedData(t);
    if (p) x.assign(p, p + bytes / sizeof(float));
    m_dev->destroy(t);
    return p != nullptr;
}

int GpuGridMultigrid::dispatchesPer(int cycles) const {
    return (sparseOn() ? 3 : 0) + (levels() - 1) + cycles * (m_tail * (2 * m_cfg.smoothPre + 2 * m_cfg.smoothPost + 2) + 1);   // + máscaras y listas (si hay bloques dispersos)
}

} // namespace Haruka::Renderer
