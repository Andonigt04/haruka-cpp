#include "Haruka/Physics/Fluid/ApicFluid.h"
#include "Haruka/RHI/RHIGPUScope.h"

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <algorithm>
#include <string>

namespace Haruka::Physics::Fluid {

namespace {
// Mismo orden que `apic_fluid.comp`.
enum Pass { kTick = 0, kClear, kP2G, kMark, kFaces, kDiv, kPress, kProject, kG2P, kNodeClear, kSplat, kField, kEta, kAir, kEmit, kExtrap,
            kSdfClear, kSdfSplat, kSdf, kThin, kResid, kMgExport, kMgImport, kFreeRebuild, kSplit };
// Punto fijo del P2G: 2^20. Una cara recibe Σw ≈ partículas por celda (8) y |v| de pocos m/s, así
// que la suma cabe en int32 con dos órdenes de margen; la resolución (1e-6) sobra.
constexpr float kFixedScale = 1048576.0f;

struct ParamsUBO { glm::ivec4 dims; glm::vec4 grid, wall, misc, force, sponge, air;
                   glm::ivec4 inDims; glm::vec4 inGrid, inXform, inRate, air2, density, aeration, rot; };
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
    // `APIC_SHUFFLE=1` (A/B): las partículas en orden AL AZAR, como quedan en el juego tras minutos de olas y remuestreo (el
    // emisor las mete en huecos sueltos): mide cuánto cuesta perder el orden por celdas.
    if (std::getenv("APIC_SHUFFLE")) { uint32_t h = 12345u; for (size_t q = parts.size(); q > 1; --q) { h = hashU(h + (uint32_t)q); std::swap(parts[q - 1], parts[h % q]); } }
    // Con algún borde no periódico puede haber BORDE ABIERTO: huecos de reserva (muertos, x.w = 0) para
    // el agua que entre. La pila de libres empieza con ellos.
    // Todo periódico: una reserva más pequeña, para el REMUESTREO (`Config::resample`).
    const int spare = (cfg.periodicX && cfg.periodicZ) ? std::max(m_seeded / 16, 1024) : std::max(m_seeded / 4, 1024);
    parts.resize((size_t)m_seeded + spare, GpuParticle{});
    m_numParticles = (int)parts.size();
    // La pila de libres cabe TODAS: al quitar partículas (`P_THIN`, y las que salen por un borde abierto) puede tener más
    // que la reserva inicial.
    std::vector<int32_t> freeList((size_t)m_numParticles + 1, 0);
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
        if (p == kP2G && std::getenv("APIC_P2G_GLOBAL")) q.pass.z = 1;   // A/B: el P2G sin memoria compartida
        if ((p == kSplat || p == kSdfSplat) && std::getenv("APIC_SPLAT_GLOBAL")) q.pass.z = 1;   // A/B: los repartos sin ella
        if (p == kPassUbos - 5) q.pass = glm::ivec4(kThin, 2, 0, 0);
        if (p == kPassUbos - 4) q.pass = glm::ivec4(kThin, 3, 0, 0);
        if (p == kPassUbos - 3) q.pass = glm::ivec4(kThin, 1, 0, 0);
        if (p == kPassUbos - 2) q.pass = glm::ivec4(kPress, 1, 0, 0);
        if (p == kPassUbos - 1) q.pass = glm::ivec4(kExtrap, 1, 0, 0);
        m_passUbo[p] = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(q), &q, RHI::BufferMemory::Static);
    }

    const size_t cells = (size_t)nx * ny * nz;
    const size_t faces = (size_t)(nx + (cfg.periodicX ? 0 : 1)) * ny * nz + (size_t)nx * (ny + 1) * nz + (size_t)nx * ny * (nz + (cfg.periodicZ ? 0 : 1));
    const std::vector<float> zeroF(std::max(cells, faces), 0.0f);
    const std::vector<uint32_t> zeroU(std::max(cells, 2 * faces), 0u);
    // [reloj, umbral de quitar del remuestreo (0 = sin arrancar), -, -] + [celdas de agua del interior, sus partículas, -, -].
    // + [residuo de la presión: peor, peor lado derecho, celdas, suma] (`P_RESID`).
    // + [contadores de masa: emite el borde, añade el remuestreo, quita el remuestreo, salen por el borde] (`readMassCounters`).
    // + [celdas hondas, su densidad sumada, celdas mojadas del borde, ídem del paso anterior] (`uDeep`).
    // + [cota de los huecos de partícula en uso, -, -, -] (`uLive`): de partida TODOS (segura); el primer orden la ajusta.
    int32_t state[28] = {};
    state[24] = (int32_t)parts.size();
    m_particles = dev->createBuffer(RHI::BufferUsage::Storage, parts.size() * sizeof(GpuParticle), parts.data(), RHI::BufferMemory::Static);
    m_particlesAlt = dev->createBuffer(RHI::BufferUsage::Storage, parts.size() * sizeof(GpuParticle), nullptr, RHI::BufferMemory::Static);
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
    // Dos campos por nodo, juntos (GL: 16 bloques como mucho): [presencia | aireación].
    m_numNodes = (int)nodes;
    const std::vector<uint32_t> zeroN(2 * nodes, 0u);
    m_nodeAcc  = dev->createBuffer(RHI::BufferUsage::Storage, 2 * nodes * 4, zeroN.data(), RHI::BufferMemory::Static);
    m_field    = dev->createBuffer(RHI::BufferUsage::Storage, 2 * nodes * 4, zeroN.data(), RHI::BufferMemory::Static);
    const std::vector<float> zeroS((size_t)2 * nx * nz, 0.0f);
    m_surface  = dev->createBuffer(RHI::BufferUsage::Storage, zeroS.size() * 4, zeroS.data(), RHI::BufferMemory::Static);
    m_free     = dev->createBuffer(RHI::BufferUsage::Storage, freeList.size() * 4, freeList.data(), RHI::BufferMemory::Static);
    const std::vector<uint32_t> zero4c(4 * cells, 0u);
    m_sdfAcc   = dev->createBuffer(RHI::BufferUsage::Storage, zero4c.size() * 4, zero4c.data(), RHI::BufferMemory::Static);

    m_time = 0.0;
    m_iters = std::clamp(m_cfg.pressureIters, m_cfg.pressureItersMin, m_cfg.pressureItersMax);
    // `APIC_MG=<ciclos>`: A/B del multigrid en TODO el líquido (tests y juego), manda sobre `Config`.
    if (const char* e = std::getenv("APIC_MG")) m_cfg.pressureMgCycles = std::atoi(e);
    if (const char* e = std::getenv("APIC_MG_ALPHA")) m_cfg.pressureMgAlpha = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_MG_PCG")) m_cfg.pressureMgPcg = std::atoi(e) != 0;
    if (const char* e = std::getenv("APIC_MG_NU")) m_cfg.pressureMgPre = m_cfg.pressureMgPost = std::atoi(e);
    if (m_cfg.pressureMgCycles > 0) {
        Renderer::GpuGridMultigrid::Config mc;
        mc.nx = (int)nx; mc.ny = (int)ny; mc.nz = (int)nz;
        mc.periodic[0] = cfg.periodicX; mc.periodic[1] = false; mc.periodic[2] = cfg.periodicZ;
        mc.prolongAlpha = m_cfg.pressureMgAlpha;
        mc.smoothPre = m_cfg.pressureMgPre; mc.smoothPost = m_cfg.pressureMgPost;
        if (const char* e = std::getenv("APIC_MG_TAIL")) mc.tailCells = std::atoi(e);   // A/B: dónde empieza la cola
        if (const char* e = std::getenv("APIC_MG_COARSE")) mc.coarseSweeps = std::atoi(e);   // A/B: vueltas en el más grueso
        m_mg = std::make_unique<Renderer::GpuGridMultigrid>();
        if (!m_mg->init(dev, mc)) m_mg.reset();
    }
    m_lastResid = {};
    m_fieldFresh = false;
    m_sinceSort = 0;
    if (const char* e = std::getenv("APIC_SORT_EVERY")) m_cfg.sortEvery = std::atoi(e);   // A/B (0 = nunca)
    if (m_cfg.sortEvery > 0) {
        Renderer::GpuCellSort::Config sc;
        sc.nx = (int)nx; sc.ny = (int)ny; sc.nz = (int)nz; sc.dx = cfg.dx;
        sc.periodic[0] = cfg.periodicX; sc.periodic[2] = cfg.periodicZ;
        sc.records = m_numParticles; sc.stride = (int)(sizeof(GpuParticle) / sizeof(glm::vec4));
        m_sort = std::make_unique<Renderer::GpuCellSort>();
        if (!m_sort->init(dev, sc)) m_sort.reset();
    }
    return true;
}

void ApicFluid::shutdown() {
    if (!m_dev) return;
    auto kill = [&](RHI::BufferHandle& b) { if (RHI::valid(b)) m_dev->destroy(b); b = {}; };
    kill(m_params); for (auto& b : m_passUbo) kill(b);
    kill(m_particles); kill(m_particlesAlt); m_sort.reset(); kill(m_accum); kill(m_faces); kill(m_count);
    kill(m_pressure); kill(m_bed); kill(m_state); kill(m_nodeAcc); kill(m_field); kill(m_solids); kill(m_surface); kill(m_free); kill(m_sdfAcc);
    kill(m_inColVel); kill(m_inColSurf); m_inColWidth = 0.0f;
    for (ResidSlot& r : m_resid) { kill(r.buf); r = ResidSlot{}; }
    m_mg.reset();   // (una fence pendiente se pierde, como en `DepthPyramid`)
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
    // QUÉ partícula quita el remuestreo en una celda apiñada: de serie (2) la que MÁS se aparta del flujo de su celda (el
    // ruido de FLIP más destacado). A/B con `APIC_THIN_FLOW`: 0 al azar, 1 la que menos. Medido 18-11 (`SeaTile`, energía a
    // los 500 pasos): 2 → 3,1-3,4 % (como la regla vieja, "la de índice más bajo", que dependía del ORDEN en memoria:
    // ordenando por celda daba +10 % de partículas en `MatchesSea`); 0 → 1,8-2,0 %; 1 → 1,0 %.
    static const float s_thinFlow = std::getenv("APIC_THIN_FLOW") ? (float)std::atof(std::getenv("APIC_THIN_FLOW")) : 2.0f;
    pu.wall = glm::vec4(c.wallStroke, c.wallT0, c.wallTau > 0.0f ? c.wallTau : 1.0f, s_thinFlow);
    pu.density = glm::vec4(c.densityGain, c.densityBand, c.densityPos, c.surfaceThetaMin);
    pu.air2 = glm::vec4(c.flip, m_inColWidth > 0.0f ? std::min(c.zoneRelaxRate, kZoneRelaxMaxPerStep / std::max(c.dt, 1e-6f)) : 0.0f,
                        c.zoneFreeSlope0, std::max(c.zoneFreeSlope1, c.zoneFreeSlope0 + 1e-3f));
    pu.rot = glm::vec4(2.0f * c.frameRotation, std::max(c.aerationSprayV, 0.0f));   // Coriolis: 2·Ω · w = velocidad de la rociada
    pu.aeration = glm::vec4(c.aerationShear, m_aerationOn ? c.aerationGain : 0.0f, std::max(c.aerationLife, 1e-3f),
                            m_aerationOn ? c.aerationSpray : 0.0f);
    static const bool s_noExtrap = std::getenv("APIC_NOEXTRAP") != nullptr;   // depuración
    // bit 2: la MASA ADAPTATIVA (`Config::adaptiveMass`, `APIC_ADAPTIVE=0|1` manda): pesadas en lo hondo tranquilo (modo 8).
    static const int s_adapt = std::getenv("APIC_ADAPTIVE") ? (std::getenv("APIC_ADAPTIVE")[0] == '1' ? 1 : 0) : -1;
    const bool adapt = s_adapt >= 0 ? s_adapt == 1 : c.adaptiveMass;
    pu.inRate.z = (s_noExtrap ? 1.0f : 0.0f) + (adapt ? 2.0f : 0.0f);
    pu.inRate.x = c.zoneRelaxHorizontal;
    // A/B: `APIC_RESAMPLE=0` apagado · `1` añadir + quitar (de serie) · `a` solo añadir · `m` mudar en vez de quitar.
    static const char s_res = std::getenv("APIC_RESAMPLE") ? std::getenv("APIC_RESAMPLE")[0] : '-';
    const bool on = s_res == '-' ? c.resample : s_res != '0';
    // Quitar CON presupuesto (1) o sin él (6, lo de antes del 19-11): `Config::thinBudget`, que pone `LevelLoop`; `APIC_THIN_BUDGET=0|1` manda.
    static const int s_budget = std::getenv("APIC_THIN_BUDGET") ? (std::getenv("APIC_THIN_BUDGET")[0] == '0' ? 0 : 1) : -1;
    const bool budget = s_budget >= 0 ? s_budget == 1 : c.thinBudget;
    // 8: el que conserva el agua (partir y juntar, `Config::resampleConserve`, `APIC_RESAMPLE=c`).
    pu.inRate.y = !on ? 0.0f : (s_res == 'c' || (s_res == '-' && c.resampleConserve)) ? 8.0f
                : s_res == 'a' ? 2.0f : s_res == 'm' ? 5.0f : budget ? 1.0f : 6.0f;

    static const int s_surf = [] { const char* e = std::getenv("APIC_SURF"); return e ? (e[0] == 'd' ? 1 : 0) : -1; }();
    pu.inRate.w = (s_surf >= 0 ? s_surf == 1 : c.surfaceFromDensity) ? 1.0f : 0.0f;
    pu.misc = glm::vec4(kFixedScale, c.sor, c.nx * c.dx, c.ny * c.dx);
    // y = el mando de masa en PARTÍCULAS POR PASO (`Config::massRate`, m de nivel/s): nivel · área · partículas por m³.
    // Con el remuestreo que conserva (modo 8), `massRate` va TAL CUAL (m/s): es el ritmo de la válvula del borde (`valveSpeed`).
    const float massPerStep = pu.inRate.y == 8.0f ? c.massRate : c.massRate * c.dt * (float)(c.nx * c.nz) * (float)m_perCellSeeded / c.dx;
    pu.force = glm::vec4(m_wind.x, massPerStep, m_wind.y, (float)((c.periodicZ ? 1 : 0) + (c.periodicX ? 2 : 0)));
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

bool ApicFluid::readField(std::vector<float>& field, bool withAeration) {
    field.clear();
    if (!m_dev) return false;
    const glm::ivec3 d = fieldDims();
    const size_t bytes = (withAeration ? 2 : 1) * (size_t)d.x * d.y * d.z * sizeof(float);
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        buildField(c);
        c->memoryBarrier();
        // ⚠️ GRABADA EN EL FRAME (`Context::copyBuffer`), no `Device::copyBuffer`: ésa sale en el acto (`submitOneShot`), ANTES
        // que el `buildField` de este frame (se envía en `endFrame`), y devolvía el campo de la lectura ANTERIOR (17-11: la
        // primera de cada fluido, vacía en Vulkan; en GL sí salía bien).
        c->copyBuffer(m_field, t, 0, 0, bytes);
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const float* pf = (const float*)m_dev->mappedData(t);
    if (pf) field.assign(pf, pf + bytes / sizeof(float));
    m_dev->destroy(t);
    return pf != nullptr;
}

bool ApicFluid::readMassCounters(MassCounters& out) {
    out = {};
    if (!m_dev || !RHI::valid(m_state)) return false;
    const size_t bytes = 20 * sizeof(uint32_t);
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        c->copyBuffer(m_state, t, 0, 0, bytes);   // en el frame (ver `readField`)
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const int32_t* u = (const int32_t*)m_dev->mappedData(t);
    const bool ok = u != nullptr;
    if (ok) { out.edgeIn = u[16]; out.resampleAdd = u[17]; out.resampleRemove = u[18]; out.edgeOut = u[19]; out.budget = u[7]; }
    m_dev->destroy(t);
    return ok;
}

bool ApicFluid::readPressureResidual(PressureResidual& out) {
    out = {};
    if (!m_dev) return false;
    const size_t bytes = 16 * sizeof(uint32_t);
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        c->copyBuffer(m_state, t, 0, 0, bytes);   // en el frame (ver `readField`)
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const uint32_t* u = (const uint32_t*)m_dev->mappedData(t);
    if (u) {
        std::memcpy(&out.worst, &u[8], 4);
        std::memcpy(&out.rhsWorst, &u[9], 4);
        out.cells = u[10];
        out.mean = out.cells ? (float)((double)u[11] * 1e-7 / out.cells) : 0.0f;
        out.worstCell = (int)(u[12] & 0xFFFFFFu);
    }
    m_dev->destroy(t);
    return u != nullptr;
}

bool ApicFluid::readFreeList(int& top, std::vector<int32_t>& entries) {
    top = 0; entries.clear();
    if (!m_dev) return false;
    const size_t bytes = ((size_t)m_numParticles + 1) * sizeof(int32_t);
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        c->copyBuffer(m_free, t, 0, 0, bytes);
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const int32_t* u = (const int32_t*)m_dev->mappedData(t);
    if (u) { top = u[0]; entries.assign(u + 1, u + 1 + std::clamp(top, 0, m_numParticles)); }
    m_dev->destroy(t);
    return u != nullptr;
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
    // `APIC_PASS_SCOPES=1`: un tramo de GPU POR PASE ("pase.<nombre>", dentro de los de fase): para saber cuál pesa.
    static const bool s_scopes = std::getenv("APIC_PASS_SCOPES") != nullptr;
    static const char* const kNames[] = { "pase.tick", "pase.clear", "pase.p2g", "pase.mark", "pase.faces", "pase.div", "pase.press",
        "pase.project", "pase.g2p", "pase.nodeClear", "pase.splat", "pase.field", "pase.eta", "pase.air", "pase.emit", "pase.extrap",
        "pase.sdfClear", "pase.sdfSplat", "pase.sdf", "pase.thin", "pase.resid", "pase.mgExport", "pase.mgImport", "pase.freeRebuild",
        "pase.split" };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == kPassUbos - 5, "un nombre por pase");
    std::optional<RHI::GpuScopeGuard> scope;
    if (s_scopes) scope.emplace(kNames[pass]);
    // El segundo color de la presión y la segunda capa de la extrapolación tienen su UBO al final.
    const int slot = (pass == kPress && color == 1) ? kPassUbos - 2 : (pass == kExtrap && color == 1) ? kPassUbos - 1
                   : (pass == kThin && color == 1) ? kPassUbos - 3 : (pass == kThin && color == 2) ? kPassUbos - 5
                   : (pass == kThin && color == 3) ? kPassUbos - 4 : pass;
    ctx->bindUniformBuffer(1, m_passUbo[slot]);
    ctx->dispatch((threads + 127u) / 128u, 1, 1);
    // ENTRE PASES, SOLO STORAGE (compute → compute): con la barrera de todos los comandos, los ~100 dispatches de cada paso
    // (80 de la presión) esperaban cada uno a que se vaciara la GPU entera. La completa, al final (`step`, `buildField`).
    ctx->memoryBarrier(RHI::Barrier_Storage);
}

void ApicFluid::step(RHI::Context* ctx, int steps) {
    if (!ctx || !RHI::valid(m_pipe)) return;
    const uint32_t nx = m_cfg.nx, ny = m_cfg.ny, nz = m_cfg.nz;
    const uint32_t cells = nx * ny * nz;
    const glm::ivec3 fd = fieldDims();
    const uint32_t nodes = (uint32_t)(fd.x * fd.y * fd.z);
    const uint32_t faces = (nx + (m_cfg.periodicX ? 0u : 1u)) * ny * nz + nx * (ny + 1) * nz + nx * ny * (nz + (m_cfg.periodicZ ? 0u : 1u));
    static const int s_itEnv = std::getenv("APIC_PRESS_IT") ? std::atoi(std::getenv("APIC_PRESS_IT")) : 0;
    const bool closed = m_cfg.pressureTolPerS > 0.0f && s_itEnv <= 0;
    const bool measure = m_cfg.measureResidual || closed;
    if (closed) pollResidual(ctx);
    const int iters = s_itEnv > 0 ? s_itEnv : pressureIterations();
    bindAll(ctx);
    for (int s = 0; s < steps; ++s) {
        { HARUKA_GPU_SCOPE("apic.p2g+marca");
        dispatchPass(ctx, kTick, 0, 1);
        dispatchPass(ctx, kEmit, 0, cells);       // borde abierto: entra agua donde falta; y el remuestreo: añade
        static const char s_resEnv = std::getenv("APIC_RESAMPLE") ? std::getenv("APIC_RESAMPLE")[0] : '-';
        if (s_resEnv == '-' ? m_cfg.resample : s_resEnv != '0') {         // el remuestreo: quita donde sobran (contador por celda en el SDF)
            const bool conserve = s_resEnv == 'c' || (s_resEnv == '-' && m_cfg.resampleConserve);
            if (conserve) {   // partir (contador por celda en el SDF) y, con los contadores a 0 otra vez, juntar en 4 colores
                dispatchPass(ctx, kSdfClear, 0, 4 * cells);
                dispatchPass(ctx, kSplit, 0, (uint32_t)m_numParticles);
            }
            dispatchPass(ctx, kSdfClear, 0, 4 * cells);
            dispatchPass(ctx, kThin, 0, (uint32_t)m_numParticles);   // elige (por celda, al azar)
            dispatchPass(ctx, kThin, 1, (uint32_t)m_numParticles);   // y quita (o, juntando, elige la receptora)
            if (conserve) { dispatchPass(ctx, kThin, 2, (uint32_t)m_numParticles); dispatchPass(ctx, kThin, 3, (uint32_t)m_numParticles); }
        }
        dispatchPass(ctx, kClear, 0, std::max(cells, 2 * faces));
        dispatchPass(ctx, kP2G, 0, (uint32_t)m_numParticles);
        // El campo suave de densidad es el del FINAL del paso anterior, al día: el emisor y el remuestreo (arriba) sumaron y
        // restaron lo suyo (`splatParticle`, exacto). Solo el primer paso lo reparte entero.
        static const bool s_splatOld = std::getenv("APIC_SPLAT_OLD") != nullptr;   // A/B: repartir entero en cada paso y en el campo
        if (!m_fieldFresh || s_splatOld) { dispatchPass(ctx, kNodeClear, 0, nodes); dispatchPass(ctx, kSplat, 0, (uint32_t)m_numParticles); m_fieldFresh = true; }
        dispatchPass(ctx, kSdfClear, 0, 4 * cells);   // y la superficie (de él o de Zhu y Bridson),
        dispatchPass(ctx, kSdfSplat, 0, (uint32_t)m_numParticles);   // antes de marcar: el tipo sale de ella
        dispatchPass(ctx, kSdf, 0, cells);
        dispatchPass(ctx, kMark, 0, cells);
        dispatchPass(ctx, kEta, 0, nx * nz);    // la superficie que sale de él, y sobre ella
        dispatchPass(ctx, kAir, 0, nx * nz);    // la presión del viento
        }
        { HARUKA_GPU_SCOPE("apic.caras+presion");
        dispatchPass(ctx, kFaces, 0, faces);
        dispatchPass(ctx, kDiv, 0, cells);
        if (m_mg) {
            // El nivel 0 desde el sistema de la presión, los gruesos (Galerkin), los V-ciclos y la presión de vuelta.
            dispatchPass(ctx, kMgExport, 0, cells);
            m_mg->setup(ctx);
            if (m_cfg.pressureMgPcg) m_mg->pcg(ctx, m_cfg.pressureMgCycles);
            else for (int c = 0; c < m_cfg.pressureMgCycles; ++c) m_mg->vcycle(ctx);
            bindAll(ctx);
            dispatchPass(ctx, kMgImport, 0, cells);
        }
        // `APIC_PRESS_IT=<n>`: A/B de las iteraciones de presión en TODO el líquido (tests y juego), manda sobre `Config`.
        for (int it = 0; it < iters; ++it) {
            dispatchPass(ctx, kPress, 0, cells);
            dispatchPass(ctx, kPress, 1, cells);
        }
        if (measure) dispatchPass(ctx, kResid, 0, cells);
        }
        HARUKA_GPU_SCOPE("apic.proyectar+g2p");
        dispatchPass(ctx, kProject, 0, faces);
        dispatchPass(ctx, kExtrap, 0, faces);    // la velocidad del agua, dos capas al aire
        dispatchPass(ctx, kExtrap, 1, faces);
        dispatchPass(ctx, kG2P, 0, (uint32_t)m_numParticles);
        // El campo suave con las partículas ya movidas: lo dibuja `buildField` y lo usa el paso siguiente.
        dispatchPass(ctx, kNodeClear, 0, nodes);
        dispatchPass(ctx, kSplat, 0, (uint32_t)m_numParticles);
        // EN ORDEN DE CELDA, de vez en cuando (`Config::sortEvery`): a otro buffer, se intercambian, y la pila de libres de nuevo.
        if (m_sort && ++m_sinceSort >= m_cfg.sortEvery) {
            m_sinceSort = 0;
            { HARUKA_GPU_SCOPE("pase.orden");
            m_sort->sort(ctx, m_particles, m_particlesAlt);
            std::swap(m_particles, m_particlesAlt);
            bindAll(ctx);
            dispatchPass(ctx, kFreeRebuild, 0, (uint32_t)m_numParticles); }
        }
        m_time += m_cfg.dt;
    }
    ctx->memoryBarrier();   // lo que lea después (la superficie, el dibujo, las copias) ve el paso entero
    if (closed && steps > 0) queueResidual(ctx, iters);
}

// EL LAZO CERRADO de las iteraciones de presión. El residuo baja más o menos GEOMÉTRICO con las iteraciones (medido en
// `ApicFluidPressureResidual`: ×e cada 9-18 iteraciones según el agua; se toma la lenta, 1/kRate), así que las que faltan para
// la tolerancia son ln(residuo/tolerancia)/kRate más que las que lo dieron. A medias (la lectura llega unos frames tarde y
// un salto entero oscilaría) y acotado.
void ApicFluid::pollResidual(RHI::Context* ctx) {
    constexpr double kRate = 0.055, kGain = 0.5;
    for (int k = 0; k < kResidRing; ++k) {   // del más viejo al más nuevo: gana el último que llegó
        ResidSlot& r = m_resid[(m_residNext + k) % kResidRing];
        if (!r.pending || !ctx->waitFence(r.fence, 0)) continue;
        ctx->deleteFence(r.fence); r.fence = {}; r.pending = false;
        const uint32_t* u = (const uint32_t*)m_dev->mappedData(r.buf);
        if (!u) continue;
        PressureResidual p;
        std::memcpy(&p.worst, &u[0], 4);
        std::memcpy(&p.rhsWorst, &u[1], 4);
        p.cells = u[2];
        p.mean = p.cells ? (float)((double)u[3] * 1e-7 / p.cells) : 0.0f;
        m_lastResid = p;
        const double tol = (double)m_cfg.pressureTolPerS * m_cfg.dt;
        if (p.cells == 0 || tol <= 0.0) continue;
        const double want = r.iters + std::log(std::max((double)p.mean, 1e-12) / tol) / kRate;
        m_iters = std::clamp((int)std::lround(m_iters + kGain * (want - m_iters)), m_cfg.pressureItersMin, m_cfg.pressureItersMax);
    }
}

void ApicFluid::queueResidual(RHI::Context* ctx, int iters) {
    ResidSlot* slot = nullptr;
    for (int k = 0; k < kResidRing && !slot; ++k) {
        ResidSlot& r = m_resid[(m_residNext + k) % kResidRing];
        if (!r.pending) { slot = &r; m_residNext = (m_residNext + k + 1) % kResidRing; }
    }
    if (!slot) return;   // los cuatro esperan a la GPU: este paso no se mide
    if (!RHI::valid(slot->buf)) slot->buf = m_dev->createBuffer(RHI::BufferUsage::Storage, 16, nullptr, RHI::BufferMemory::Readback);
    ctx->copyBuffer(m_state, slot->buf, 32, 0, 16);   // `uResid`, detrás de uState y uStats
    slot->fence = ctx->signalFence();
    slot->pending = true;
    slot->iters = iters;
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
    ctx->bindStorageBuffer(19, m_mg ? m_mg->buffer() : m_state);   // sin multigrid, cualquiera válido (no se lee)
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
    HARUKA_GPU_SCOPE("apic.campo");
    bindAll(ctx);
    // El reparto ya está: lo hizo el final del último paso (`step`). Sin ningún paso aún, se reparte aquí.
    static const bool s_splatOld = std::getenv("APIC_SPLAT_OLD") != nullptr;
    if (!m_fieldFresh || s_splatOld) { dispatchPass(ctx, kNodeClear, 0, nodes); dispatchPass(ctx, kSplat, 0, (uint32_t)m_numParticles); m_fieldFresh = true; }
    dispatchPass(ctx, kField, 0, nodes);
    ctx->memoryBarrier();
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
            if (p[i].x.w > 0.0f) out.push_back({ glm::vec3(p[i].x), glm::vec3(p[i].v), p[i].x.w });
    }
    m_dev->destroy(tmp);
    return p != nullptr;
}

} // namespace Haruka::Physics::Fluid
