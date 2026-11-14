#include "Haruka/Physics/Fluid/ApicFluid.h"

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>

namespace Haruka::Physics::Fluid {

namespace {
// Mismo orden que `apic_fluid.comp`.
enum Pass { kTick = 0, kClear, kP2G, kMark, kFaces, kDiv, kPress, kProject, kG2P, kNodeClear, kSplat, kField, kEta, kAir, kEmit, kExtrap,
            kSdfClear, kSdfSplat, kSdf };
// Punto fijo del P2G: 2^20. Una cara recibe Σw ≈ partículas por celda (8) y |v| de pocos m/s, así
// que la suma cabe en int32 con dos órdenes de margen; la resolución (1e-6) sobra.
constexpr float kFixedScale = 1048576.0f;

struct ParamsUBO { glm::ivec4 dims; glm::vec4 grid, wall, misc, force, sponge, air;
                   glm::ivec4 inDims; glm::vec4 inGrid, inXform, inRate, air2, density; };
struct PassUBO   { glm::ivec4 pass; };
struct GpuParticle { glm::vec4 x, v, cu, cv, cw; };

uint32_t hashU(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
float rand01(uint32_t& s) { s = hashU(s + 0x9e3779b9u); return (float)(s >> 8) * (1.0f / 16777216.0f); }
} // namespace

bool ApicFluid::init(RHI::Device* dev, const Config& cfg) {
    shutdown();
    if (!dev || cfg.nx < 3 || cfg.ny < 3 || cfg.nz < 1) return false;
    m_dev = dev; m_cfg = cfg;
    const int nx = cfg.nx, ny = cfg.ny, nz = cfg.nz;
    if ((int)m_cfg.bed.size() != nx * nz) m_cfg.bed.assign((size_t)nx * nz, 0.0f);

    // Siembra: 2×2×2 por celda con jitter, en las celdas líquidas (centro entre lecho y llenado,
    // delante de la pared en t = 0).
    std::vector<GpuParticle> parts;
    const float dx = cfg.dx;
    const float wall0 = 0.5f * cfg.wallStroke * (1.0f + std::tanh((0.0f - cfg.wallT0) / cfg.wallTau));
    const int sub = cfg.perCell >= 27 ? 3 : cfg.perCell >= 8 ? 2 : 1;
    uint32_t seed = 12345u;
    for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        const float xc = (i + 0.5f) * dx, yc = (j + 0.5f) * dx;
        const float top = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)k * nx + i] : cfg.fillLevel;
        if (yc < m_cfg.bed[(size_t)k * nx + i] || yc - 0.5f * dx > top || xc < wall0) continue;
        for (int a = 0; a < sub; ++a) for (int b = 0; b < sub; ++b) for (int c = 0; c < sub; ++c) {
            GpuParticle p{};
            const float h = dx / sub;
            p.x = glm::vec4(i * dx + (a + rand01(seed)) * h, j * dx + (b + rand01(seed)) * h,
                            k * dx + (c + rand01(seed)) * h, 1.0f);
            if (p.x.y > top) continue;
            parts.push_back(p);
        }
    }
    m_seeded = (int)parts.size();
    if (m_seeded == 0) return false;
    // Con algún borde no periódico puede haber BORDE ABIERTO: huecos de reserva (muertos, x.w = 0) para
    // el agua que entre. La pila de libres empieza con ellos.
    const int spare = (cfg.periodicX && cfg.periodicZ) ? 0 : std::max(m_seeded / 4, 1024);
    parts.resize((size_t)m_seeded + spare, GpuParticle{});
    m_numParticles = (int)parts.size();
    std::vector<int32_t> freeList((size_t)spare + 1);
    freeList[0] = spare;
    for (int s = 0; s < spare; ++s) freeList[(size_t)s + 1] = m_seeded + s;

    const std::string cs = Renderer::Shader::baseDir() + "shaders/apic_fluid.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = dev->createPipeline(pd); }
    if (!RHI::valid(m_pipe)) { shutdown(); return false; }

    m_perCellSeeded = sub * sub * sub;
    m_params = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    m_solids = dev->createBuffer(RHI::BufferUsage::Storage, kMaxSpheres * 2 * sizeof(glm::vec4), nullptr, RHI::BufferMemory::Dynamic);
    m_wind = glm::vec2(0.0f); m_numSpheres = 0; m_air = glm::vec4(0.0f);
    uploadParams();
    // Un UBO por (pase, color), fijos: cambiar UNO entre dispatches del mismo frame no vale en
    // Vulkan (el command buffer lee la memoria al ejecutarse, todos verían el último valor).
    for (int p = 0; p < kPassUbos; ++p) {
        PassUBO q{ glm::ivec4(p, 0, 0, 0) };
        if (p == kPassUbos - 2) q.pass = glm::ivec4(kPress, 1, 0, 0);
        if (p == kPassUbos - 1) q.pass = glm::ivec4(kExtrap, 1, 0, 0);
        m_passUbo[p] = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(q), &q, RHI::BufferMemory::Static);
    }

    const size_t cells = (size_t)nx * ny * nz;
    const size_t faces = (size_t)(nx + (cfg.periodicX ? 0 : 1)) * ny * nz + (size_t)nx * (ny + 1) * nz + (size_t)nx * ny * (nz + (cfg.periodicZ ? 0 : 1));
    const std::vector<float> zeroF(std::max(cells, faces), 0.0f);
    const std::vector<uint32_t> zeroU(std::max(cells, 2 * faces), 0u);
    const glm::vec4 state(0.0f);
    m_particles = dev->createBuffer(RHI::BufferUsage::Storage, parts.size() * sizeof(GpuParticle), parts.data(), RHI::BufferMemory::Static);
    m_accum    = dev->createBuffer(RHI::BufferUsage::Storage, 2 * faces * 4, zeroU.data(), RHI::BufferMemory::Static);
    m_faces    = dev->createBuffer(RHI::BufferUsage::Storage, faces * 4, zeroF.data(), RHI::BufferMemory::Static);
    // Por celda, juntos (GL: como mucho 16 bloques de almacenamiento por shader): [cuentas | tipo] y
    // [presión | lado derecho | distancia φ].
    const std::vector<uint32_t> zeroCells(3 * cells, 0u);
    m_count    = dev->createBuffer(RHI::BufferUsage::Storage, 2 * cells * 4, zeroCells.data(), RHI::BufferMemory::Static);
    m_pressure = dev->createBuffer(RHI::BufferUsage::Storage, 3 * cells * 4, zeroCells.data(), RHI::BufferMemory::Static);
    m_bed      = dev->createBuffer(RHI::BufferUsage::Storage, m_cfg.bed.size() * 4, m_cfg.bed.data(), RHI::BufferMemory::Static);
    m_state    = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(state), &state, RHI::BufferMemory::Static);
    const size_t nodes = (size_t)(nx + (cfg.periodicX ? 0 : 1)) * (ny + 1) * (nz + (cfg.periodicZ ? 0 : 1));
    const std::vector<uint32_t> zeroN(nodes, 0u);
    m_nodeAcc  = dev->createBuffer(RHI::BufferUsage::Storage, nodes * 4, zeroN.data(), RHI::BufferMemory::Static);
    m_field    = dev->createBuffer(RHI::BufferUsage::Storage, nodes * 4, zeroN.data(), RHI::BufferMemory::Static);
    const std::vector<float> zeroS((size_t)2 * nx * nz, 0.0f);
    m_surface  = dev->createBuffer(RHI::BufferUsage::Storage, zeroS.size() * 4, zeroS.data(), RHI::BufferMemory::Static);
    m_free     = dev->createBuffer(RHI::BufferUsage::Storage, freeList.size() * 4, freeList.data(), RHI::BufferMemory::Static);
    const std::vector<uint32_t> zero4c(4 * cells, 0u);
    m_sdfAcc   = dev->createBuffer(RHI::BufferUsage::Storage, zero4c.size() * 4, zero4c.data(), RHI::BufferMemory::Static);

    m_time = 0.0;
    return true;
}

void ApicFluid::shutdown() {
    if (!m_dev) return;
    auto kill = [&](RHI::BufferHandle& b) { if (RHI::valid(b)) m_dev->destroy(b); b = {}; };
    kill(m_params); for (auto& b : m_passUbo) kill(b);
    kill(m_particles); kill(m_accum); kill(m_faces); kill(m_count);
    kill(m_pressure); kill(m_bed); kill(m_state); kill(m_nodeAcc); kill(m_field); kill(m_solids); kill(m_surface); kill(m_free); kill(m_sdfAcc);
    kill(m_inColVel); kill(m_inColSurf); m_inColWidth = 0.0f;
    if (RHI::valid(m_pipe)) m_dev->destroy(m_pipe);
    m_pipe = {};
    m_dev = nullptr;
    m_numParticles = 0;
}

void ApicFluid::uploadParams() {
    const ApicFluid::Config& c = m_cfg;
    ParamsUBO pu{};
    pu.dims = glm::ivec4(c.nx, c.ny, c.nz, m_numParticles);
    pu.grid = glm::vec4(c.dx, c.dt, c.gravity, (float)m_perCellSeeded);
    // Pared quieta: τ no puede ser 0 en el tanh; con stroke 0 la posición es 0 igual.
    pu.wall = glm::vec4(c.wallStroke, c.wallT0, c.wallTau > 0.0f ? c.wallTau : 1.0f, 0.0f);
    pu.density = glm::vec4(c.densityGain, c.densityBand, c.densityPos, c.surfaceThetaMin);
    pu.air2 = glm::vec4(c.flip, 0.0f, 0.0f, 0.0f);
    static const bool s_noExtrap = std::getenv("APIC_NOEXTRAP") != nullptr;   // depuración
    pu.inRate.z = s_noExtrap ? 1.0f : 0.0f;

    static const int s_surf = [] { const char* e = std::getenv("APIC_SURF"); return e ? (e[0] == 'd' ? 1 : 0) : -1; }();
    pu.inRate.w = (s_surf >= 0 ? s_surf == 1 : c.surfaceFromDensity) ? 1.0f : 0.0f;
    pu.misc = glm::vec4(kFixedScale, c.sor, c.nx * c.dx, c.ny * c.dx);
    pu.force = glm::vec4(m_wind.x, 0.0f, m_wind.y, (float)((c.periodicZ ? 1 : 0) + (c.periodicX ? 2 : 0)));
    pu.sponge = glm::vec4(c.spongeWidth, c.spongeRate, (float)m_numSpheres, m_dampAll);
    pu.air = m_air;
    if (m_inSrc && m_inSrc->m_cfg.periodicX && m_inSrc->m_cfg.periodicZ) {
        const auto& sc = m_inSrc->m_cfg;
        pu.inDims = glm::ivec4(sc.nx, sc.ny, sc.nz, 1);
        pu.inGrid = glm::vec4(sc.dx, m_in.yOffset, m_in.scale, m_in.width);
        pu.inXform = glm::vec4(std::cos(m_in.angle), std::sin(m_in.angle), m_in.offset.x, m_in.offset.y);
        pu.inRate = glm::vec4(0.0f);
    }
    if (m_inColWidth > 0.0f) {
        pu.inDims = glm::ivec4(c.nx, c.ny, c.nz, 2);
        pu.inGrid = glm::vec4(c.dx, 0.0f, 1.0f, m_inColWidth);
        pu.inXform = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
    }
    m_dev->updateBuffer(m_params, 0, sizeof(pu), &pu);
}

void ApicFluid::setForcing(const glm::vec2& windAccel, const std::vector<Sphere>& spheres) {
    if (!m_dev || !RHI::valid(m_params)) return;
    m_wind = windAccel;
    m_numSpheres = std::min((int)spheres.size(), kMaxSpheres);
    if (m_numSpheres > 0) {
        glm::vec4 data[kMaxSpheres * 2];
        for (int i = 0; i < m_numSpheres; ++i) {
            data[2 * i]     = glm::vec4(spheres[(size_t)i].center, spheres[(size_t)i].radius);
            data[2 * i + 1] = glm::vec4(spheres[(size_t)i].velocity, 0.0f);
        }
        m_dev->updateBuffer(m_solids, 0, (size_t)m_numSpheres * 2 * sizeof(glm::vec4), data);
    }
    uploadParams();
}

void ApicFluid::setInflow(const ApicFluid* source, const Inflow& in) {
    m_inSrc = source; m_in = in;
    if (m_dev && RHI::valid(m_params)) uploadParams();
}

void ApicFluid::setInflowColumns(float width) {
    if (!m_dev || !RHI::valid(m_params)) return;
    m_inColWidth = std::max(width, 0.0f);
    if (m_inColWidth > 0.0f && !RHI::valid(m_inColVel)) {
        const size_t columns = (size_t)m_cfg.nx * m_cfg.nz;
        const std::vector<float> zero(columns * 3, 0.0f);
        m_inColVel = m_dev->createBuffer(RHI::BufferUsage::Storage, columns * 3 * sizeof(float), zero.data(), RHI::BufferMemory::Dynamic);
        m_inColSurf = m_dev->createBuffer(RHI::BufferUsage::Storage, columns * sizeof(float), zero.data(), RHI::BufferMemory::Dynamic);
    }
    uploadParams();
}
void ApicFluid::updateInflowColumns(const std::vector<float>& eta, const std::vector<glm::vec3>& vel) {
    const size_t columns = (size_t)m_cfg.nx * m_cfg.nz;
    if (!RHI::valid(m_inColVel) || eta.size() != columns || vel.size() != columns) return;
    m_dev->updateBuffer(m_inColSurf, 0, columns * sizeof(float), eta.data());
    m_dev->updateBuffer(m_inColVel, 0, columns * sizeof(glm::vec3), vel.data());
}

void ApicFluid::settle(int steps) {
    if (!m_dev || !RHI::valid(m_pipe) || steps <= 0) return;
    const glm::vec2 wind = m_wind; const glm::vec4 air = m_air; const int spheres = m_numSpheres;
    m_wind = glm::vec2(0.0f); m_air = glm::vec4(0.0f); m_numSpheres = 0;
    m_dampAll = 4.0f / (steps * m_cfg.dt);       // e^-4 de lo que se mueva, a lo largo del asentado
    uploadParams();
    const int perFrame = std::max(1, 1800 / dispatchesPerStep());
    for (int left = steps; left > 0; left -= perFrame)
        if (RHI::Context* c = m_dev->beginFrame()) { step(c, std::min(left, perFrame)); m_dev->endFrame(); }
    m_dampAll = 0.0f;
    m_wind = wind; m_air = air; m_numSpheres = spheres;
    uploadParams();
    // El reloj de vuelta a 0 (la pared móvil y las ráfagas lo leen). Por COPIA en la GPU: el estado lo
    // escribe el paso, y un buffer actualizable desde la CPU tiene en Vulkan una copia por frame.
    const glm::vec4 zero(0.0f);
    RHI::BufferHandle z = m_dev->createBuffer(RHI::BufferUsage::Storage, sizeof(zero), &zero, RHI::BufferMemory::Static);
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        m_dev->copyBuffer(z, m_state, 0, 0, sizeof(zero));
        c->memoryBarrier();
        m_dev->endFrame();
    }
    m_dev->destroy(z);
    m_time = 0.0;
}

void ApicFluid::setWind(const glm::vec2& windMS, float sheltering, float phillips) {
    if (!m_dev || !RHI::valid(m_params)) return;
    m_air = glm::vec4(windMS, sheltering, phillips);
    uploadParams();
}

bool ApicFluid::readGrid(std::vector<float>& faces, std::vector<uint32_t>& cellTypes) {
    faces.clear(); cellTypes.clear();
    if (!m_dev) return false;
    const size_t nx = m_cfg.nx, ny = m_cfg.ny, nz = m_cfg.nz, cells = nx * ny * nz;
    const size_t nf = (nx + (m_cfg.periodicX ? 0 : 1)) * ny * nz + nx * (ny + 1) * nz + nx * ny * (nz + (m_cfg.periodicZ ? 0 : 1));
    RHI::BufferHandle tf = m_dev->createBuffer(RHI::BufferUsage::Storage, nf * 4, nullptr, RHI::BufferMemory::Readback);
    RHI::BufferHandle tc = m_dev->createBuffer(RHI::BufferUsage::Storage, 2 * cells * 4, nullptr, RHI::BufferMemory::Readback);
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        m_dev->copyBuffer(m_faces, tf, 0, 0, nf * 4);
        m_dev->copyBuffer(m_count, tc, 0, 0, 2 * cells * 4);
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const float* pf = (const float*)m_dev->mappedData(tf);
    const uint32_t* pc = (const uint32_t*)m_dev->mappedData(tc);
    if (pf) faces.assign(pf, pf + nf);
    if (pc) cellTypes.assign(pc + cells, pc + 2 * cells);   // la segunda mitad: el tipo
    m_dev->destroy(tf); m_dev->destroy(tc);
    return pf && pc;
}

bool ApicFluid::readSurface(std::vector<float>& eta) {
    eta.clear();
    if (!m_dev || !RHI::valid(m_surface)) return false;
    const size_t bytes = (size_t)m_cfg.nx * m_cfg.nz * 4;
    RHI::BufferHandle tmp = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    if (!RHI::valid(tmp)) return false;
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        m_dev->copyBuffer(m_surface, tmp, 0, 0, bytes);
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const float* p = (const float*)m_dev->mappedData(tmp);
    if (p) eta.assign(p, p + (size_t)m_cfg.nx * m_cfg.nz);
    m_dev->destroy(tmp);
    return p != nullptr;
}

void ApicFluid::dispatchPass(RHI::Context* ctx, int pass, int color, uint32_t threads) {
    // El segundo color de la presión y la segunda capa de la extrapolación tienen su UBO al final.
    const int slot = (pass == kPress && color == 1) ? kPassUbos - 2 : (pass == kExtrap && color == 1) ? kPassUbos - 1 : pass;
    ctx->bindUniformBuffer(1, m_passUbo[slot]);
    ctx->dispatch((threads + 127u) / 128u, 1, 1);
    ctx->memoryBarrier();
}

void ApicFluid::step(RHI::Context* ctx, int steps) {
    if (!ctx || !RHI::valid(m_pipe)) return;
    const uint32_t nx = m_cfg.nx, ny = m_cfg.ny, nz = m_cfg.nz;
    const uint32_t cells = nx * ny * nz;
    const glm::ivec3 fd = fieldDims();
    const uint32_t nodes = (uint32_t)(fd.x * fd.y * fd.z);
    const uint32_t faces = (nx + (m_cfg.periodicX ? 0u : 1u)) * ny * nz + nx * (ny + 1) * nz + nx * ny * (nz + (m_cfg.periodicZ ? 0u : 1u));
    bindAll(ctx);
    for (int s = 0; s < steps; ++s) {
        dispatchPass(ctx, kTick, 0, 1);
        dispatchPass(ctx, kEmit, 0, cells);       // borde abierto: entra agua donde falta
        dispatchPass(ctx, kClear, 0, std::max(cells, 2 * faces));
        dispatchPass(ctx, kP2G, 0, (uint32_t)m_numParticles);
        dispatchPass(ctx, kNodeClear, 0, nodes);  // el campo suave de densidad,
        dispatchPass(ctx, kSplat, 0, (uint32_t)m_numParticles);
        dispatchPass(ctx, kSdfClear, 0, 4 * cells);   // y la superficie (de él o de Zhu y Bridson),
        dispatchPass(ctx, kSdfSplat, 0, (uint32_t)m_numParticles);   // antes de marcar: el tipo sale de ella
        dispatchPass(ctx, kSdf, 0, cells);
        dispatchPass(ctx, kMark, 0, cells);
        dispatchPass(ctx, kEta, 0, nx * nz);    // la superficie que sale de él, y sobre ella
        dispatchPass(ctx, kAir, 0, nx * nz);    // la presión del viento
        dispatchPass(ctx, kFaces, 0, faces);
        dispatchPass(ctx, kDiv, 0, cells);
        for (int it = 0; it < m_cfg.pressureIters; ++it) {
            dispatchPass(ctx, kPress, 0, cells);
            dispatchPass(ctx, kPress, 1, cells);
        }
        dispatchPass(ctx, kProject, 0, faces);
        dispatchPass(ctx, kExtrap, 0, faces);    // la velocidad del agua, dos capas al aire
        dispatchPass(ctx, kExtrap, 1, faces);
        dispatchPass(ctx, kG2P, 0, (uint32_t)m_numParticles);
        m_time += m_cfg.dt;
    }
}

void ApicFluid::bindAll(RHI::Context* ctx) {
    ctx->bindPipeline(m_pipe);
    ctx->bindUniformBuffer(0, m_params);
    ctx->bindStorageBuffer(2, m_particles);
    ctx->bindStorageBuffer(3, m_accum);
    ctx->bindStorageBuffer(4, m_faces);
    ctx->bindStorageBuffer(5, m_count);      // [cuentas | tipo]
    ctx->bindStorageBuffer(7, m_pressure);   // [presión | lado derecho | φ]
    ctx->bindStorageBuffer(9, m_bed);
    ctx->bindStorageBuffer(10, m_state);
    ctx->bindStorageBuffer(11, m_nodeAcc);
    ctx->bindStorageBuffer(12, m_field);
    ctx->bindStorageBuffer(13, m_solids);
    ctx->bindStorageBuffer(14, m_surface);
    // La fuente, o nuestras propias caras (Vulkan: un SSBO sin atar es indefinido; el shader no la lee).
    const bool columns = m_inColWidth > 0.0f;
    ctx->bindStorageBuffer(15, columns ? m_inColVel : m_inSrc ? m_inSrc->m_faces : m_faces);
    ctx->bindStorageBuffer(16, columns ? m_inColSurf : m_inSrc ? m_inSrc->m_surface : m_surface);
    ctx->bindStorageBuffer(17, m_free);
    ctx->bindStorageBuffer(18, m_sdfAcc);
}

void ApicFluid::buildField(RHI::Context* ctx) {
    if (!ctx || !RHI::valid(m_pipe)) return;
    const glm::ivec3 fd = fieldDims();
    const uint32_t nodes = (uint32_t)(fd.x * fd.y * fd.z);
    bindAll(ctx);
    dispatchPass(ctx, kNodeClear, 0, nodes);
    dispatchPass(ctx, kSplat, 0, (uint32_t)m_numParticles);
    dispatchPass(ctx, kField, 0, nodes);
}

bool ApicFluid::readParticles(std::vector<ParticleState>& out) {
    out.clear();
    if (!m_dev || m_numParticles == 0) return false;
    const size_t bytes = (size_t)m_numParticles * sizeof(GpuParticle);
    RHI::BufferHandle tmp = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    if (!RHI::valid(tmp)) return false;
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        m_dev->copyBuffer(m_particles, tmp, 0, 0, bytes);
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const GpuParticle* p = (const GpuParticle*)m_dev->mappedData(tmp);
    if (p) {

        out.clear();
        for (int i = 0; i < m_numParticles; ++i)
            if (p[i].x.w > 0.5f) out.push_back({ glm::vec3(p[i].x), glm::vec3(p[i].v) });
    }
    m_dev->destroy(tmp);
    return p != nullptr;
}

} // namespace Haruka::Physics::Fluid
