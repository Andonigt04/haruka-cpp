#include "Haruka/Renderer/GpuSparseSolver.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

namespace Haruka::Renderer {

namespace {
// Los pases del shader (mismo orden que `sparse_bicgstab.comp`).
enum Pass { P_SPMV = 0, P_INIT_R, P_INIT_S, P_A, P_B, P_C, P_D, P_E, P_FINAL };
constexpr int kPartSlots = 3;   // BICG_PART_SLOTS
enum Vec  { V_X = 0, V_R, V_R0, V_P, V_V, V_PH, V_SH, V_Y, kVecs };
// Los UBO fijos: un hueco por (pase, entrada, salida).
enum Slot { S_SPMV_X_Y = 0, S_INIT_R, S_INIT_S, S_A, S_B, S_C, S_D, S_E, S_FINAL };
struct ParamsUBO { int32_t dims[4]; int32_t pad[4]; double tol[4]; };   // std140: el dvec4 va a 32
static_assert(sizeof(ParamsUBO) == 64, "SolveParams descuadrado (std140)");
constexpr int kScalars = 8;
}

bool GpuSparseSolver::init(RHI::Device* dev) {
    shutdown();
    m_dev = dev;
    if (!m_dev) return false;
    const std::string cs = Shader::baseDir() + "shaders/sparse_bicgstab.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = m_dev->createPipeline(pd); }
    if (!RHI::valid(m_pipe)) { m_dev = nullptr; return false; }
    m_params = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    const int32_t slots[kSlots][4] = {
        { P_SPMV, V_X, V_Y, 0 }, { P_INIT_R, 0, 0, 0 }, { P_INIT_S, 0, 0, 0 }, { P_A, 0, 0, 0 }, { P_B, 0, 0, 0 },
        { P_C, 0, 0, 0 }, { P_D, 0, 0, 0 }, { P_E, 0, 0, 0 }, { P_FINAL, 0, 0, 0 } };
    for (int s = 0; s < kSlots; ++s)
        m_passUbo[s] = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(slots[s]), slots[s], RHI::BufferMemory::Static);
    m_scal  = m_dev->createBuffer(RHI::BufferUsage::Storage, kScalars * sizeof(double), nullptr, RHI::BufferMemory::Static);   // Static: ver GpuWaterColumns::fit
    m_readS = m_dev->createBuffer(RHI::BufferUsage::Storage, kScalars * sizeof(double), nullptr, RHI::BufferMemory::Readback);
    return true;
}

void GpuSparseSolver::shutdown() {
    if (!m_dev) return;
    for (RHI::BufferHandle* b : { &m_params, &m_rowOff, &m_rowCol, &m_rowV, &m_diag, &m_vecs, &m_part, &m_scal, &m_readX, &m_readS })
        if (RHI::valid(*b)) { m_dev->destroy(*b); *b = {}; }
    for (auto& b : m_passUbo) if (RHI::valid(b)) { m_dev->destroy(b); b = {}; }
    if (RHI::valid(m_pipe)) { m_dev->destroy(m_pipe); m_pipe = {}; }
    m_capN = m_capNnz = 0;
    m_dev = nullptr;
}

bool GpuSparseSolver::ensure(int n, int nnz) {
    // Crecen con margen (+25 %) y no encogen: rehacerlos en cada subpaso costaría más que el solve.
    auto remake = [&](RHI::BufferHandle& b, size_t bytes, RHI::BufferMemory mem) {
        if (RHI::valid(b)) m_dev->destroy(b);
        b = m_dev->createBuffer(RHI::BufferUsage::Storage, std::max<size_t>(bytes, 16), nullptr, mem);
        return RHI::valid(b);
    };
    bool ok = true;
    if (n > m_capN) {
        const int cap = n + n / 4 + 256;
        const int groups = (cap + 255) / 256;
        ok &= remake(m_rowOff, (size_t)(cap + 1) * sizeof(int32_t), RHI::BufferMemory::Static);
        ok &= remake(m_diag, (size_t)cap * sizeof(double), RHI::BufferMemory::Static);
        ok &= remake(m_vecs, (size_t)kVecs * cap * sizeof(double), RHI::BufferMemory::Static);
        ok &= remake(m_part, (size_t)2 * kPartSlots * groups * sizeof(double), RHI::BufferMemory::Static);
        ok &= remake(m_readX, (size_t)cap * sizeof(double), RHI::BufferMemory::Readback);
        m_capN = cap;
    }
    if (nnz > m_capNnz) {
        const int cap = nnz + nnz / 4 + 256;
        ok &= remake(m_rowCol, (size_t)cap * sizeof(int32_t), RHI::BufferMemory::Static);
        ok &= remake(m_rowV, (size_t)cap * sizeof(double), RHI::BufferMemory::Static);
        m_capNnz = cap;
    }
    return ok;
}

void GpuSparseSolver::pass(RHI::Context* c, int slot, uint32_t groups) {
    c->bindUniformBuffer(1, m_passUbo[slot]);
    c->dispatch(groups, 1, 1);
    c->memoryBarrier();
}

int GpuSparseSolver::solve(int n, int nnz, const int* rowOff, const int* rowCol, const double* rowV,
                           const double* diag, const double* rhs, double* x, double tol, double* residual, int maxIter) {
    if (!ready() || n <= 0) return -1;
    const auto t0 = std::chrono::steady_clock::now();
    // ⚠️ Los vectores van uno tras otro con paso n (no la capacidad): el shader los indexa con k·n.
    if (!ensure(n, nnz)) return -1;
    const uint32_t groups = (uint32_t)((n + 255) / 256);
    ParamsUBO pu{};
    pu.dims[0] = n; pu.dims[1] = nnz; pu.dims[2] = (int32_t)groups; pu.dims[3] = maxIter;
    pu.tol[0] = tol;
    m_dev->updateBuffer(m_params, 0, sizeof(pu), &pu);
    m_dev->updateBuffer(m_rowOff, 0, (size_t)(n + 1) * sizeof(int32_t), rowOff);
    if (nnz > 0) {
        m_dev->updateBuffer(m_rowCol, 0, (size_t)nnz * sizeof(int32_t), rowCol);
        m_dev->updateBuffer(m_rowV, 0, (size_t)nnz * sizeof(double), rowV);
    }
    m_dev->updateBuffer(m_diag, 0, (size_t)n * sizeof(double), diag);
    m_dev->updateBuffer(m_vecs, (size_t)V_X * n * sizeof(double), (size_t)n * sizeof(double), x);
    m_dev->updateBuffer(m_vecs, (size_t)V_R * n * sizeof(double), (size_t)n * sizeof(double), rhs);
    const double zeros[kScalars] = {};
    m_dev->updateBuffer(m_scal, 0, sizeof(zeros), zeros);

    // POR TANDAS: tantas vueltas como el solve anterior + 1 y se mira `done`; si no, otra tanda del doble.
    // Despachar siempre `maxIter` costaba más que el solve (660 dispatches para ~6 vueltas de verdad).
    auto bindAll = [&](RHI::Context* c) {
        c->bindPipeline(m_pipe);
        c->bindUniformBuffer(0, m_params);
        c->bindStorageBuffer(2, m_rowOff); c->bindStorageBuffer(3, m_rowCol); c->bindStorageBuffer(4, m_rowV);
        c->bindStorageBuffer(5, m_diag);   c->bindStorageBuffer(6, m_vecs);   c->bindStorageBuffer(7, m_part);
        c->bindStorageBuffer(8, m_scal);
        c->memoryBarrier();
    };
    // Esperar a que la GPU acabe lo enviado (en GL la copia va en la cola: hay que esperarla para leer).
    auto drain = [&]() {
        if (RHI::Context* c = m_dev->beginFrame()) {
            const RHI::FenceHandle f = c->signalFence();
            m_dev->endFrame();
            if (RHI::valid(f)) if (RHI::Context* c2 = m_dev->beginFrame()) { c2->waitFence(f, 10000000000ull); c2->deleteFence(f); m_dev->endFrame(); }
        }
    };
    auto runAndWait = [&](auto&& record) {
        RHI::FenceHandle fence{};
        if (RHI::Context* c = m_dev->beginFrame()) {
            bindAll(c);
            record(c);
            fence = c->signalFence();
            m_dev->endFrame();
        }
        if (!RHI::valid(fence)) return false;
        if (RHI::Context* c2 = m_dev->beginFrame()) {
            c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence);
            m_dev->endFrame();
        }
        // ⚠️ La copia de vuelta FUERA del frame (ver `GpuWaterColumns::step`: en Vulkan `copyBuffer` se
        // envía al momento y dentro del frame iba antes que los dispatches).
        m_dev->copyBuffer(m_scal, m_readS, 0, 0, kScalars * sizeof(double));
        drain();
        return true;
    };
    auto iterations = [&](RHI::Context* c, int k) {
        for (int it = 0; it < k; ++it) {
            pass(c, S_A, groups); pass(c, S_B, groups); pass(c, S_C, groups); pass(c, S_D, groups); pass(c, S_E, groups);
        }
        pass(c, S_FINAL, 1);   // ¿convergió la última? (la CPU mira `done` tras cada tanda)
    };
    int sent = 0, batch = std::min(maxIter, m_lastIters + 1);
    if (!runAndWait([&](RHI::Context* c) {
            pass(c, S_SPMV_X_Y, groups); pass(c, S_INIT_R, groups); pass(c, S_INIT_S, 1);
            iterations(c, batch);
        })) return -1;
    sent = batch;
    const double* ps = (const double*)m_dev->mappedData(m_readS);
    if (!ps) return -1;
    while (ps[6] < 0.5 && sent < maxIter) {
        batch = std::min(maxIter - sent, std::max(batch * 2, 2));
        if (!runAndWait([&](RHI::Context* c) { iterations(c, batch); })) return -1;
        sent += batch;
    }
    // La solución.
    m_dev->copyBuffer(m_vecs, m_readX, (size_t)V_X * n * sizeof(double), 0, (size_t)n * sizeof(double));
    drain();
    const double* px = (const double*)m_dev->mappedData(m_readX);
    if (!px) return -1;
    std::memcpy(x, px, (size_t)n * sizeof(double));
    if (residual) *residual = ps[5];
    m_lastIters = std::max(1, (int)ps[7]);
    m_lastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return (int)ps[7];
}

} // namespace Haruka::Renderer
