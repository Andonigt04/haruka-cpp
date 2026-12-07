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
            kSdfClear, kSdfSplat, kSdf, kThin, kResid, kMgExport, kMgImport, kFreeRebuild, kSplit, kTall, kShift, kForm, kInt };
// UBOs de pase: uno por pase (0..kShift); detrás los colores de más de la celda alta (1-5) y del desplazamiento (1-4); y los 5 de
// siempre al final (`kPassUbos − 5..`).
constexpr int kExtra = kInt + 1;
constexpr int kTallC1 = kExtra, kTallC2 = kExtra + 1, kTallC3 = kExtra + 2, kTallC4 = kExtra + 3, kTallC5 = kExtra + 4;
constexpr int kShiftC1 = kExtra + 5, kShiftC2 = kExtra + 6, kShiftC3 = kExtra + 7, kShiftC4 = kExtra + 8;
// LA FORMA INTEGRADA: `P_INT` colores 2, 3, 4, 7, 8, 9, 10, 12 (el 0, y el del criterio `P_FORM`, son su UBO de pase).
constexpr int kIntColors[8] = { 2, 3, 4, 7, 8, 9, 10, 12 };
constexpr int kIntC0 = kExtra + 9;                        // .. kIntC0 + 6
constexpr int kExtraCount = 17;
// Punto fijo del P2G: 2^20. Una cara recibe Σw ≈ partículas por celda (8) y |v| de pocos m/s, así
// que la suma cabe en int32 con dos órdenes de margen; la resolución (1e-6) sobra.
constexpr float kFixedScale = 1048576.0f;

struct ParamsUBO { glm::ivec4 dims; glm::vec4 grid, wall, misc, force, sponge, air;
                   glm::ivec4 inDims; glm::vec4 inGrid, inXform, inRate, air2, density, aeration, rot, shift, source, src[4];
                   glm::vec4 wxGrid, wx[ApicFluid::kWeatherMapSide * ApicFluid::kWeatherMapSide];
                   glm::vec4 vort[4], vortInfo; };
struct PassUBO   { glm::ivec4 pass; };
struct GpuParticle { glm::vec4 x, v, cu, cv, cw; };

uint32_t hashU(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
float rand01(uint32_t& s) { s = hashU(s + 0x9e3779b9u); return (float)(s >> 8) * (1.0f / 16777216.0f); }
} // namespace

bool ApicFluid::init(RHI::Device* dev, const Config& cfg) {
    m_countsStale = true;   // aún no hubo P2G (ver `m_countsStale`)
    shutdown();
    if (!dev || cfg.nx < 3 || cfg.ny < 3 || cfg.nz < 1) return false;
    m_dev = dev; m_cfg = cfg;
    m_hasTall = false; m_baseY = 0.0; m_shiftRows = 0;
    const int nx = cfg.nx, ny = cfg.ny, nz = cfg.nz;
    if ((int)m_cfg.bed.size() != nx * nz) m_cfg.bed.assign((size_t)nx * nz, 0.0f);
    if (m_cfg.bedMin.size() != m_cfg.bed.size()) m_cfg.bedMin = m_cfg.bed;

    // Siembra: 2×2×2 por celda con jitter, en las celdas líquidas (centro entre lecho y llenado,
    // delante de la pared en t = 0).
    std::vector<GpuParticle> parts;
    const float dx = cfg.dx;
    const float wall0 = 0.5f * cfg.wallStroke * (1.0f + std::tanh((0.0f - cfg.wallT0) / cfg.wallTau));
    const int sub = cfg.perCell >= 27 ? 3 : cfg.perCell >= 8 ? 2 : 1;
    // LAS CELDAS ALTAS (`Config::tallCellBand`, fase 1a): el SUELO de la banda por columna, 2/3 de la banda por debajo de la
    // superficie de partida (la banda cubre la ola y lo que se ve); por debajo, agua solo rejilla, sin partículas. 0 = sin.
    m_bandFloor.assign((size_t)nx * nz, 0.0f);
    static const int s_tallInit = std::getenv("APIC_TALL") ? std::atoi(std::getenv("APIC_TALL")) : -1;
    if (s_tallInit >= 0) m_cfg.tallCellBand = s_tallInit;
    if (m_cfg.tallCellBand > 0) {
        for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) {
            const float top = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)k * nx + i] : cfg.fillLevel;
            const int f = (int)std::floor(top / dx) - (m_cfg.tallCellBand * 2) / 3;
            const int bedJ = (int)std::ceil(m_cfg.bed[(size_t)k * nx + i] / dx);
            m_bandFloor[(size_t)k * nx + i] = f > bedJ + 1 ? (float)f : 0.0f;
        }
    }
    // UN NIVEL INTEGRADO (`Config::integratedOnly`, opción C): todas las columnas nacen integradas — sin partículas, con su cota.
    const bool formsAtInit = cfg.integratedOnly;
    if (formsAtInit) std::fill(m_bandFloor.begin(), m_bandFloor.end(), 0.0f);
    // THE PARTICLES' BED, bilinear between column centres: the same as the shader's `bedAt` (cut cells).
    // Seeded in every cell with water and only above the bed. See docs/history/2026-11-20-apic-fluid-changes.md
    auto bedBil = [&](float x, float z) {
        const float gx = cfg.periodicX ? x / dx - 0.5f : std::clamp(x / dx - 0.5f, 0.0f, (float)(nx - 1));
        const float gz = z / dx - 0.5f;
        const int i0 = cfg.periodicX ? (int)std::floor(gx) : std::min((int)std::floor(gx), nx - 2);
        auto wrap = [](int v, int n) { return ((v % n) + n) % n; };
        const int ia = cfg.periodicX ? wrap(i0, nx) : std::max(i0, 0), ib = cfg.periodicX ? wrap(i0 + 1, nx) : std::min(i0 + 1, nx - 1);
        const int kf = (int)std::floor(gz);
        const int k0 = cfg.periodicZ ? wrap(kf, nz) : std::clamp(kf, 0, nz - 1), k1 = cfg.periodicZ ? wrap(kf + 1, nz) : std::clamp(kf + 1, 0, nz - 1);
        const float fx = gx - (float)i0, fz = gz - (float)kf;
        auto b = [&](int ii, int kk) { return m_cfg.bed[(size_t)kk * nx + ii]; };
        const float bz0 = b(ia, k0) + (b(ib, k0) - b(ia, k0)) * fx, bz1 = b(ia, k1) + (b(ib, k1) - b(ia, k1)) * fx;
        return bz0 + (bz1 - bz0) * fz;
    };
    uint32_t seed = 12345u;
    for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        if (formsAtInit) continue;
        const float xc = (i + 0.5f) * dx, yc = (j + 0.5f) * dx;
        const float top = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)k * nx + i] : cfg.fillLevel;
        const float bedLo = std::min(std::min(bedBil(i * dx, k * dx), bedBil((i + 1) * dx, k * dx)), std::min(bedBil(i * dx, (k + 1) * dx), bedBil((i + 1) * dx, (k + 1) * dx)));
        if (bedLo >= (j + 1) * dx || yc - 0.5f * dx > top || xc < wall0) continue;   // entera bajo el lecho, sobre el agua o tras la pared
        if (j < (int)m_bandFloor[(size_t)k * nx + i]) continue;   // solo rejilla (celdas altas)
        for (int a = 0; a < sub; ++a) for (int b = 0; b < sub; ++b) for (int c = 0; c < sub; ++c) {
            GpuParticle p{};
            const float h = dx / sub;
            p.x = glm::vec4(i * dx + (a + rand01(seed)) * h, j * dx + (b + rand01(seed)) * h,
                            k * dx + (c + rand01(seed)) * h, 1.0f);
            if (p.x.y > top || p.x.y < bedBil(p.x.x, p.x.z)) continue;
            if (cfg.seedVelocity) p.v = glm::vec4(cfg.seedVelocity(glm::vec3(p.x)), 0.0f);
            parts.push_back(p);
        }
    }
    m_seeded = (int)parts.size();
    if (m_seeded == 0 && !formsAtInit) return false;
    // `APIC_SHUFFLE=1` (A/B): las partículas en orden AL AZAR, como quedan en el juego tras minutos de olas y remuestreo (el
    // emisor las mete en huecos sueltos): mide cuánto cuesta perder el orden por celdas.
    if (std::getenv("APIC_SHUFFLE")) { uint32_t h = 12345u; for (size_t q = parts.size(); q > 1; --q) { h = hashU(h + (uint32_t)q); std::swap(parts[q - 1], parts[h % q]); } }
    // Con algún borde no periódico puede haber BORDE ABIERTO: huecos de reserva (muertos, x.w = 0) para
    // el agua que entre. La pila de libres empieza con ellos.
    // Todo periódico: una reserva más pequeña, para el REMUESTREO (`Config::resample`).
    int spare = (cfg.periodicX && cfg.periodicZ) ? std::max(m_seeded / 16, 1024) : std::max(m_seeded / 4, 1024);
    // Con CELDAS ALTAS el suelo de la banda BAJA con el agua (marea, senos) y siembra filas enteras: reserva de una banda más
    // (lo sembrado es casi todo banda). Con la de siempre se agotaba al bajar 5 filas y la banda se vaciaba.
    if (m_cfg.tallCellBand > 0) spare = std::max(spare, m_seeded);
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
    {   // esferas + cascos (05-12): la cuenta de cascos a 0 desde el principio (el shader la lee siempre)
        std::vector<glm::vec4> zero((size_t)kHullBase + 1, glm::vec4(0.0f));
        m_solids = dev->createBuffer(RHI::BufferUsage::Storage, (size_t)kSolidSlots * sizeof(glm::vec4), nullptr, RHI::BufferMemory::Dynamic);
        dev->updateBuffer(m_solids, 0, zero.size() * sizeof(glm::vec4), zero.data());
    }
    m_wind = glm::vec2(0.0f); m_numSpheres = 0; m_air = glm::vec4(0.0f);
    uploadParams();
    // Un UBO por (pase, color), fijos: cambiar UNO entre dispatches del mismo frame no vale en
    // Vulkan (el command buffer lee la memoria al ejecutarse, todos verían el último valor).
    for (int p = 0; p < kPassUbos; ++p) {
        PassUBO q{ glm::ivec4(p, 0, 0, 0) };
        if (p == kP2G && std::getenv("APIC_P2G_GLOBAL")) q.pass.z = 1;   // A/B: el P2G sin memoria compartida
        if ((p == kSplat || p == kSdfSplat) && std::getenv("APIC_SPLAT_GLOBAL")) q.pass.z = 1;   // A/B: los repartos sin ella
        if (p == kTallC1) q.pass = glm::ivec4(kTall, 1, 0, 0);
        if (p == kTallC2) q.pass = glm::ivec4(kTall, 2, 0, 0);
        if (p == kTallC3) q.pass = glm::ivec4(kTall, 3, 0, 0);
        if (p == kTallC4) q.pass = glm::ivec4(kTall, 4, 0, 0);
        if (p == kTallC5) q.pass = glm::ivec4(kTall, 5, 0, 0);
        if (p == kShiftC1) q.pass = glm::ivec4(kShift, 1, 0, 0);
        if (p == kShiftC2) q.pass = glm::ivec4(kShift, 2, 0, 0);
        if (p == kShiftC3) q.pass = glm::ivec4(kShift, 3, 0, 0);
        if (p == kShiftC4) q.pass = glm::ivec4(kShift, 4, 0, 0);
        if (p == kForm) q.pass = glm::ivec4(kForm, 0, kFormEvery, 0);   // el criterio: cada `kFormEvery` pasos (su dt)
        if (p >= kIntC0 && p < kIntC0 + 8) q.pass = glm::ivec4(kInt, kIntColors[p - kIntC0], 0, 0);
        if (p == kPassUbos - 5) q.pass = glm::ivec4(kThin, 2, 0, 0);
        if (p == kPassUbos - 4) q.pass = glm::ivec4(kThin, 3, 0, 0);
        if (p == kPassUbos - 3) q.pass = glm::ivec4(kThin, 1, 0, 0);
        if (p == kPassUbos - 2) q.pass = glm::ivec4(kPress, 1, 0, 0);
        if (p == kPassUbos - 1) q.pass = glm::ivec4(kExtrap, 1, 0, 0);
        // Los del DESPLAZAMIENTO llevan sus filas (`uPass.z`): se escriben al desplazar (como mucho una vez por frame), así que Dynamic.
        const bool shiftUbo = p == kShift || p == kShiftC1 || p == kShiftC2 || p == kShiftC3 || p == kShiftC4;
        m_passUbo[p] = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(q), &q, shiftUbo ? RHI::BufferMemory::Dynamic : RHI::BufferMemory::Static);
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
    // + [nivel integrado: -, columnas integradas, que piden un nivel 3D más fino, -] (`uForm`).
    int32_t state[32] = {};
    state[24] = (int32_t)parts.size();
    m_particles = dev->createBuffer(RHI::BufferUsage::Storage, parts.size() * sizeof(GpuParticle), parts.data(), RHI::BufferMemory::Static);
    m_particlesAlt = dev->createBuffer(RHI::BufferUsage::Storage, parts.size() * sizeof(GpuParticle), nullptr, RHI::BufferMemory::Static);
    m_accum    = dev->createBuffer(RHI::BufferUsage::Storage, 2 * faces * 4, zeroU.data(), RHI::BufferMemory::Static);
    m_faces    = dev->createBuffer(RHI::BufferUsage::Storage, faces * 4, zeroF.data(), RHI::BufferMemory::Static);
    // Por celda, juntos (GL: como mucho 16 bloques de almacenamiento por shader): [cuentas | tipo] y
    // [presión | lado derecho | distancia φ].
    const std::vector<uint32_t> zeroCells(3 * cells, 0u);
    m_count    = dev->createBuffer(RHI::BufferUsage::Storage, 2 * cells * 4, zeroCells.data(), RHI::BufferMemory::Static);
    // Con CELDAS ALTAS debajo, la presión de la rejilla también parte HIDROSTÁTICA (como la de ellas): partiendo de 0, las primeras
    // pasadas de la celda alta se resolvían contra una banda sin presión y el conjunto quedaba oscilando (el nivel ±5 cm en calma).
    std::vector<uint32_t> pres0(zeroCells);
    bool anyTall = false;
    for (float b : m_cfg.bed) if (b < -1.5f * dx) { anyTall = true; break; }
    if (anyTall) {
        float* pf = reinterpret_cast<float*>(pres0.data());
        for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
            const float top = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)k * nx + i] : cfg.fillLevel;
            const float yc = (j + 0.5f) * dx;
            pf[((size_t)k * ny + j) * nx + i] = yc < top ? cfg.gravity * cfg.dt * (top - yc) : 0.0f;
        }
    }
    m_pressure = dev->createBuffer(RHI::BufferUsage::Storage, 3 * cells * 4, pres0.data(), RHI::BufferMemory::Static);
    {   // [lecho | lecho más bajo de la columna] (ver `Config::bedMin`)
        std::vector<float> both(m_cfg.bed); both.insert(both.end(), m_cfg.bedMin.begin(), m_cfg.bedMin.end());
        m_bed  = dev->createBuffer(RHI::BufferUsage::Storage, both.size() * 4, both.data(), RHI::BufferMemory::Static);
    }
    m_state    = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(state), &state, RHI::BufferMemory::Static);
    const size_t nodes = (size_t)(nx + (cfg.periodicX ? 0 : 1)) * (ny + 1) * (nz + (cfg.periodicZ ? 0 : 1));
    // Dos campos por nodo, juntos (GL: 16 bloques como mucho): [presencia | aireación].
    m_numNodes = (int)nodes;
    const std::vector<uint32_t> zeroN(2 * nodes, 0u);
    m_nodeAcc  = dev->createBuffer(RHI::BufferUsage::Storage, 2 * nodes * 4, zeroN.data(), RHI::BufferMemory::Static);
    m_field    = dev->createBuffer(RHI::BufferUsage::Storage, 2 * nodes * 4, zeroN.data(), RHI::BufferMemory::Static);
    // [superficie | presión del aire | suelo de la banda (celdas altas, fila; 0 = sin) | superficie LENTA (mueve el suelo) |
    //  CELDA ALTA de debajo (lecho < 0, dos muestras): pt | pb | u de la cara −x arriba, abajo | w de la −z arriba, abajo |
    //  vertical interior arriba, abajo].
    // + LA FORMA INTEGRADA (21-11, `S_*` en el shader, 12..23): forma | caudal −x | −z | vertical en la superficie | q no hidrostática |
    //   velocidad en la superficie x, z | banderas | factor de salida | cota media | caudales nuevos x, z.
    std::vector<float> zeroS((size_t)kSurfParts * nx * nz, 0.0f);
    for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) {   // la celda alta parte HIDROSTÁTICA: g·dt·(η − y de cada muestra)
        const float bedC = m_cfg.bed[(size_t)k * nx + i];
        if (bedC >= -1.5f * dx) continue;
        const int rows = std::max((int)std::lround(-bedC / dx), 2);
        const float top = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)k * nx + i] : cfg.fillLevel;
        zeroS[(size_t)4 * nx * nz + (size_t)k * nx + i] = cfg.gravity * cfg.dt * (top + 0.5f * dx);
        zeroS[(size_t)5 * nx * nz + (size_t)k * nx + i] = cfg.gravity * cfg.dt * (top + ((float)rows - 0.5f) * dx);
        m_hasTall = true;
    }
    std::copy(m_bandFloor.begin(), m_bandFloor.end(), zeroS.begin() + (size_t)2 * nx * nz);
    for (int q = 0; q < nx * nz && formsAtInit; ++q) {
        zeroS[(size_t)kPartForm * nx * nz + q] = 1.0f;                             // forma: integrada
        zeroS[(size_t)kPartFlags * nx * nz + q] = 4.0f;                            // banderas: integrada
        const float topQ = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)q] : cfg.fillLevel;
        const float bedQ = q < (int)m_cfg.bed.size() ? m_cfg.bed[(size_t)q] : -1e30f;
        zeroS[(size_t)kPartDrawMask * nx * nz + q] = topQ > bedQ ? 1.0f : 0.0f;  // dibujo: con agua, a su cota (el criterio la rehace)
        zeroS[(size_t)q] = std::max(topQ, bedQ);                                   // su cota (en seco, el lecho)
    }
    for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) {
        const float top = (cfg.fill.size() == (size_t)nx * nz) ? cfg.fill[(size_t)k * nx + i] : cfg.fillLevel;
        zeroS[(size_t)3 * nx * nz + (size_t)k * nx + i] = top;
        // LA COTA DE PARTIDA, también en 3D (05-12): a 0 hasta el primer paso, quien la leyera antes veía la superficie en el fondo de la
        // rejilla — `LiquidLevels::step` (`followSurface`) bajaba la rejilla 10 filas, el agua quedaba sobre el techo y el hijo se vaciaba
        // (`LiquidDeepRoot` con `LDR_TRACE=1`: 60 de 256 columnas mojadas, el anillo del borde).
        zeroS[(size_t)k * nx + i] = std::max(top, m_cfg.bed[(size_t)k * nx + i]);
        // Starting mean height (integrated-level criterion): the TRUE one — the bed when dry, not the starting
        // water level. See docs/history/2026-11-20-apic-fluid-changes.md
        zeroS[(size_t)21 * nx * nz + (size_t)k * nx + i] = std::max(top, m_cfg.bed[(size_t)k * nx + i]);
        // Y la PROFUNDIDAD de partida (`S_DEPTH`, la escribe `P_FORM` cada `kFormEvery` pasos): a 0, durante los primeros pasos de un nivel
        // nuevo todas sus columnas parecían secas y el borde de sus hijos (`inflowSurfaceBase`) los vaciaba (27-11).
        zeroS[(size_t)kPartDepth * nx * nz + (size_t)k * nx + i] = std::max(top - m_cfg.bed[(size_t)k * nx + i], 0.0f);
        zeroS[(size_t)20 * nx * nz + (size_t)k * nx + i] = 1.0f;  // factor de salida
        zeroS[(size_t)kPartDrawEta * nx * nz + (size_t)k * nx + i] = top;   // la cota del dibujo de partida
    }
    m_surface  = dev->createBuffer(RHI::BufferUsage::Storage, zeroS.size() * 4, zeroS.data(), RHI::BufferMemory::Static);
    // LA CORRECCIÓN BAROTRÓPICA de la celda alta (ver `P_TALL` 4/5): un multigrid 2D (nx × 1 × nz) para la presión media de cada
    // columna, el modo que el rojo-negro no quita (medido 20-11: con 4 pasadas la ola perdía el 16 % de energía; con 60, nada).
    m_tallMg.reset();
    if (m_hasTall) {
        Renderer::GpuGridMultigrid::Config tc;
        tc.nx = nx; tc.ny = 1; tc.nz = nz;
        tc.periodic[0] = cfg.periodicX; tc.periodic[1] = false; tc.periodic[2] = cfg.periodicZ;
        tc.prolongAlpha = 1.3f;   // con 1,8 (la de la presión 3D) este operador casi singular DIVERGE (`GridMultigrid2D`, 20-11)
        m_tallMg = std::make_unique<Renderer::GpuGridMultigrid>();
        if (!m_tallMg->init(dev, tc)) m_tallMg.reset();
    }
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
    // UN NIVEL SOLO INTEGRADO (`Config::integratedOnly`) no tiene presión 3D ni partículas que ordenar: ni multigrid ni orden.
    if (m_cfg.integratedOnly) { m_cfg.pressureMgCycles = 0; m_cfg.sortEvery = 0; m_cfg.tallCellBand = 0; }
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
    m_forms = {}; m_forms.cols3D = nx * nz; m_sinceForm = 0;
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
    kill(m_particles); kill(m_particlesAlt); m_sort.reset(); m_tallMg.reset(); kill(m_accum); kill(m_faces); kill(m_count);
    kill(m_pressure); kill(m_bed); kill(m_state); kill(m_nodeAcc); kill(m_field); kill(m_solids); kill(m_surface); kill(m_free); kill(m_sdfAcc);
    kill(m_inColVel); kill(m_inColSurf); m_inColWidth = 0.0f; kill(m_seaWavesUbo);
    kill(m_nestUbo); if (RHI::valid(m_nestPipe)) { m_dev->destroy(m_nestPipe); m_nestPipe = {}; }
    for (auto& b : m_relaxUbo) kill(b);
    if (RHI::valid(m_relaxPipe)) { m_dev->destroy(m_relaxPipe); m_relaxPipe = {}; }
    m_relaxNext = 0;
    for (ResidSlot& r : m_resid) { kill(r.buf); r = ResidSlot{}; }
    for (ResidSlot& r : m_formRb) { kill(r.buf); r = ResidSlot{}; }
    m_forms = {}; m_sinceForm = 0; m_formRbNext = 0;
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
    // + 4·banda: las CELDAS ALTAS (`Config::tallCellBand`, `APIC_TALL=<n>` manda; 0 = sin).
    static const int s_tall = std::getenv("APIC_TALL") ? std::atoi(std::getenv("APIC_TALL")) : -1;
    const int band = std::clamp(s_tall >= 0 ? s_tall : c.tallCellBand, 0, 255);
    pu.inRate.z = (s_noExtrap ? 1.0f : 0.0f) + 4.0f * (float)band
                + (std::getenv("APIC_TALL_FROZEN") ? 1024.0f : 0.0f)    // depuración: el suelo de la banda quieto
                + (std::getenv("APIC_BAND_VY") ? 4096.0f : 0.0f)        // A/B: la banda impone la vertical de la fuente
                + (std::getenv("APIC_NO_GHOST") ? 8192.0f : 0.0f)       // A/B: sin la presión fantasma del extremo de mar
                + (c.integratedOnly ? 16384.0f : 0.0f)                  // el nivel integrado (`Config::integratedOnly`)
                + (c.drawEta ? 32768.0f : 0.0f)                         // la cota del dibujo (`Config::drawEta`)
                + (std::getenv("APIC_INT_NOFILT") ? 65536.0f : 0.0f);   // A/B (22-11): la forma integrada sin el filtro biarmónico de la cota
    pu.inRate.x = c.zoneRelaxHorizontal;
    // A/B: `APIC_RESAMPLE=0` apagado · `1` añadir + quitar (de serie) · `a` solo añadir · `m` mudar en vez de quitar.
    static const char s_res = std::getenv("APIC_RESAMPLE") ? std::getenv("APIC_RESAMPLE")[0] : '-';
    const bool on = s_res == '-' ? c.resample : s_res != '0';
    // Remove WITH a budget (1) or without (6): `Config::thinBudget`, set by `LevelLoop`; `APIC_THIN_BUDGET=0|1` overrides.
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
    pu.shift = glm::vec4((float)m_shiftRows, m_bodyAccel.x, m_bodyAccel.y, m_bodyAccel.z);
    pu.source = glm::vec4(m_rain, m_evap, (float)m_srcCount, m_restLocal);
    for (int q = 0; q < 4; ++q) pu.src[q] = m_src[q];
    pu.wxGrid = m_wxGrid;
    for (int q = 0; q < 4; ++q) pu.vort[q] = q < m_vortCount ? m_vort[q] : glm::vec4(0.0f);
    pu.vortInfo = glm::vec4((float)m_vortCount, m_vortReach, 0.0f, 0.0f);
    for (size_t q = 0; q < m_wx.size() && q < (size_t)(kWeatherMapSide * kWeatherMapSide); ++q) pu.wx[q] = m_wx[q];
    pu.air = m_air;
    // THE 3D SOURCE (another liquid): periodic (the sea tile) or walled (the COARSE level of a nested fine
    // one: its 3D field as-is in the band, not a column mean). `inRate` carries resampling, tall cells
    // and the surface.
    if (m_inSrc) {
        const auto& sc = m_inSrc->m_cfg;
        pu.inDims = glm::ivec4(sc.nx, sc.ny, sc.nz, 1 + (sc.periodicX ? 0 : 2) + (sc.periodicZ ? 0 : 4));
        pu.inGrid = glm::vec4(sc.dx, m_in.yOffset, m_in.scale, m_in.width);
        pu.inXform = glm::vec4(std::cos(m_in.angle), std::sin(m_in.angle), m_in.offset.x, m_in.offset.y);
    }
    if (m_inColWidth > 0.0f) {
        pu.inDims = glm::ivec4(c.nx, c.ny, c.nz, 2);
        pu.inGrid = glm::vec4(c.dx, 0.0f, 1.0f, m_inColWidth);
        pu.inXform = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
    }
    m_dev->updateBuffer(m_params, 0, sizeof(pu), &pu);
}

void ApicFluid::setForcing(const glm::vec2& windAccel, const std::vector<Sphere>& spheres, const std::vector<HullSolid>& hulls) {
    if (!m_dev || !RHI::valid(m_params)) return;
    m_wind = windAccel;
    m_numSpheres = std::min((int)spheres.size(), kMaxSpheres);
    // TODO LO QUE SE USA, en un solo envío (Vulkan: un buffer dinámico tiene una copia por frame, así que se reescribe ENTERO lo que se usa cada frame —
    // también la cuenta de cascos, aunque sea 0).
    thread_local std::vector<glm::vec4> data;
    data.assign((size_t)kHullBase + 1, glm::vec4(0.0f));
    for (int i = 0; i < m_numSpheres; ++i) {
        data[(size_t)2 * i]     = glm::vec4(spheres[(size_t)i].center, spheres[(size_t)i].radius);
        data[(size_t)2 * i + 1] = glm::vec4(spheres[(size_t)i].velocity, 0.0f);
    }
    // LOS CASCOS: cabecera de 6 vec4 cada uno y sus mapas detrás, mientras quepan.
    int nh = 0, texels = 0;
    for (const HullSolid& h : hulls) {
        if (nh >= kMaxHulls) break;
        const int nt = h.nx * h.nz;
        if (!h.map || nt <= 0 || (int)h.map->size() < nt || texels + nt > kMaxHullTexels || !(h.cell > 0.0f)) continue;
        ++nh; texels += nt;
    }
    data.resize((size_t)kHullBase + 1 + (size_t)kMaxHulls * kHullHeader + (size_t)texels, glm::vec4(0.0f));
    int at = 0, off = 0;
    for (const HullSolid& h : hulls) {
        if (at >= nh) break;
        const int nt = h.nx * h.nz;
        if (!h.map || nt <= 0 || (int)h.map->size() < nt || off + nt > kMaxHullTexels || !(h.cell > 0.0f)) continue;
        glm::vec4* hd = &data[(size_t)kHullBase + 1 + (size_t)at * kHullHeader];
        hd[0] = glm::vec4(h.position, h.cell);
        hd[1] = h.rotation;
        hd[2] = glm::vec4(h.velocity, (float)h.nx);
        hd[3] = glm::vec4(h.angularVel, (float)h.nz);
        hd[4] = glm::vec4(h.mapOrigin, (float)off, 0.0f);
        std::copy(h.map->begin(), h.map->begin() + nt, data.begin() + (ptrdiff_t)((size_t)kHullBase + 1 + (size_t)kMaxHulls * kHullHeader + off));
        off += nt; ++at;
    }
    m_numHulls = at;
    data[(size_t)kHullBase] = glm::vec4((float)m_numHulls, 0.0f, 0.0f, 0.0f);
    const size_t used = m_numHulls > 0 ? data.size() : (size_t)kHullBase + 1;
    m_dev->updateBuffer(m_solids, 0, used * sizeof(glm::vec4), data.data());
    uploadParams();
}

bool ApicFluid::readPressure(std::vector<float>& pa, std::vector<uint32_t>* types) {
    pa.clear();
    const size_t cells = (size_t)m_cfg.nx * m_cfg.ny * m_cfg.nz;
    if (!readFloats(m_pressure, cells, pa)) return false;
    const float k = pressureScale();
    for (float& v : pa) v *= k;
    if (types) {
        std::vector<float> f;
        if (!readFloats(m_count, 2 * cells, f)) return false;
        types->resize(cells);
        for (size_t c = 0; c < cells; ++c) { uint32_t u; std::memcpy(&u, &f[cells + c], 4); (*types)[c] = u; }
    }
    return true;
}

void ApicFluid::setInflow(const ApicFluid* source, const Inflow& in) {
    m_inSrc = source; m_in = in;
    if (m_dev && RHI::valid(m_params)) uploadParams();
}

void ApicFluid::setInflowColumns(float width, bool gpuFed) {
    if (!m_dev || !RHI::valid(m_params)) return;
    m_inColWidth = std::max(width, 0.0f);
    if (m_inColWidth > 0.0f && !RHI::valid(m_inColVel)) {
        const size_t columns = (size_t)m_cfg.nx * m_cfg.nz;
        const std::vector<float> zero(columns * 3, 0.0f);
        // `gpuFed` (los niveles anidados, `feedFrom`): las escribe la GPU → estáticos (un `Dynamic` en Vulkan es una copia por frame
        // que escribe la CPU: lo que escribiera la GPU en la de este frame no estaría en la del siguiente).
        const auto mem = gpuFed ? RHI::BufferMemory::Static : RHI::BufferMemory::Dynamic;
        m_inColVel = m_dev->createBuffer(RHI::BufferUsage::Storage, columns * 3 * sizeof(float), zero.data(), mem);
        m_inColSurf = m_dev->createBuffer(RHI::BufferUsage::Storage, columns * sizeof(float), zero.data(), mem);
    }
    uploadParams();
}

void ApicFluid::feedFrom(RHI::Context* ctx, const ApicFluid& coarse, const glm::vec3& originInCoarse) {
    // LOS NIVELES ANIDADOS: el grueso a las columnas de entrada de este (`fluid_nest_feed.comp`), en la GPU.
    if (!ctx || !m_dev || !RHI::valid(m_inColVel) || !RHI::valid(coarse.m_surface) || !RHI::valid(coarse.m_faces)) return;
    if (!RHI::valid(m_nestPipe)) {
        const std::string cs = Renderer::Shader::baseDir() + "shaders/fluid_nest_feed.comp";
        RHI::PipelineDesc pd; pd.computePath = cs.c_str();
        m_nestPipe = m_dev->createPipeline(pd);
        if (!RHI::valid(m_nestPipe)) return;
        m_nestUbo = m_dev->createBuffer(RHI::BufferUsage::Uniform, 4 * sizeof(glm::vec4), nullptr, RHI::BufferMemory::Dynamic);
    }
    const auto& cc = coarse.m_cfg;
    struct { glm::ivec4 c, f; glm::vec4 dx, off; } u;
    u.c = glm::ivec4(cc.nx, cc.ny, cc.nz, (cc.periodicX ? 1 : 0) + (cc.periodicZ ? 2 : 0));
    u.f = glm::ivec4(m_cfg.nx, m_cfg.ny, m_cfg.nz, 0);
    u.dx = glm::vec4(cc.dx, m_cfg.dx, coarse.m_restLocal, 0.0f);   // z: el reposo del grueso (solo el MAR alimenta el borde)
    // La horizontal media de la columna (de serie) o la de bajo la superficie: A/B `APIC_NEST_UMEAN=0`.
    static const bool s_uMean = !(std::getenv("APIC_NEST_UMEAN") && std::getenv("APIC_NEST_UMEAN")[0] == '0');
    u.off = glm::vec4(originInCoarse, s_uMean ? 1.0f : 0.0f);
    m_dev->updateBuffer(m_nestUbo, 0, sizeof(u), &u);
    ctx->memoryBarrier(RHI::Barrier_Storage);
    ctx->bindPipeline(m_nestPipe);
    ctx->bindUniformBuffer(0, m_nestUbo);
    ctx->bindStorageBuffer(1, coarse.m_surface);
    ctx->bindStorageBuffer(2, coarse.m_faces);
    ctx->bindStorageBuffer(3, m_inColSurf);
    ctx->bindStorageBuffer(4, m_inColVel);
    ctx->bindStorageBuffer(5, coarse.m_bed);
    ctx->dispatch(((uint32_t)(m_cfg.nx * m_cfg.nz) + 127u) / 128u, 1, 1);
    ctx->memoryBarrier(RHI::Barrier_Storage);
}
void ApicFluid::setSources(float rain, float evap, float restLocal, const glm::vec4* src, int n) {
    n = std::clamp(n, 0, 4);
    bool same = rain == m_rain && evap == m_evap && restLocal == m_restLocal && n == m_srcCount;
    for (int q = 0; q < n && same; ++q) same = src[q] == m_src[q];
    if (same) return;
    m_rain = rain; m_evap = evap; m_restLocal = restLocal; m_srcCount = n;
    for (int q = 0; q < 4; ++q) m_src[q] = q < n ? src[q] : glm::vec4(0.0f);
    if (m_dev && RHI::valid(m_params)) uploadParams();
}

void ApicFluid::setWeatherMap(const glm::vec4* cells, int n, const glm::vec2& originLocal, float cell) {
    n = (cells && cell > 0.0f) ? std::clamp(n, 0, kWeatherMapSide) : 0;
    const glm::vec4 grid = n > 0 ? glm::vec4(originLocal, cell, (float)n) : glm::vec4(0.0f);
    bool same = grid == m_wxGrid && (size_t)(n * n) == m_wx.size();
    for (int q = 0; q < n * n && same; ++q) same = cells[q] == m_wx[(size_t)q];
    if (same) return;
    m_wxGrid = grid;
    m_wx.assign(cells, cells + (size_t)(n * n));
    if (m_dev && RHI::valid(m_params)) uploadParams();
}

void ApicFluid::setVortices(const glm::vec4* v, int n, float reachCores) {
    n = v ? std::clamp(n, 0, 4) : 0;
    bool same = n == m_vortCount && reachCores == m_vortReach;
    for (int q = 0; q < n && same; ++q) same = v[q] == m_vort[q];
    if (same) return;
    m_vortCount = n; m_vortReach = reachCores;
    for (int q = 0; q < 4; ++q) m_vort[q] = q < n ? v[q] : glm::vec4(0.0f);
    if (m_dev && RHI::valid(m_params)) uploadParams();
}

void ApicFluid::setBodyAccel(const glm::vec3& a) {
    if (a == m_bodyAccel) return;
    m_bodyAccel = a;
    if (m_dev && RHI::valid(m_params)) uploadParams();
}

void ApicFluid::relaxTo(RHI::Context* ctx, const ApicFluid& source, const glm::vec2& offsetXZ, float yOffset, const glm::vec4& rect,
                        float taperM, float weight, int seaWaves, bool keepLand) {
    if (seaWaves < 0 && !RHI::valid(source.m_seaWavesUbo)) seaWaves = 0;   // la fuente no tiene olas que quitar
    if (!ctx || !m_dev || !RHI::valid(m_particles) || !RHI::valid(source.m_faces) || !RHI::valid(source.m_surface) || weight <= 0.0f) return;
    if (!RHI::valid(m_relaxPipe)) {
        const std::string cs = Renderer::Shader::baseDir() + "shaders/fluid_relax_to.comp";
        RHI::PipelineDesc pd; pd.computePath = cs.c_str();
        m_relaxPipe = m_dev->createPipeline(pd);
        if (!RHI::valid(m_relaxPipe)) return;
    }
    // Un UBO por llamada (Vulkan: un `Dynamic` no se puede reescribir entre dispatches del mismo frame); anillo.
    RHI::BufferHandle& ubo = m_relaxUbo[m_relaxNext];
    m_relaxNext = (m_relaxNext + 1) % kRelaxRing;
    struct { glm::ivec4 t; glm::vec4 tg; glm::ivec4 s; glm::vec4 sg, off, rect; } u;
    const auto& sc = source.m_cfg;
    u.t = glm::ivec4(m_cfg.nx, m_cfg.ny, m_cfg.nz, m_numParticles);
    // w = el tiempo simulado del dueño de las olas que se atan abajo (la fuente al quitarlas, éste al sembrar): su hora es `uSwA.y` + él.
    u.tg = glm::vec4(m_cfg.dx, 0.0f, (float)std::clamp(seaWaves, -1, 1), (float)(seaWaves < 0 ? source.m_time : m_time));
    u.s = glm::ivec4(sc.nx, sc.ny, sc.nz, (sc.periodicX ? 0 : 2) + (sc.periodicZ ? 0 : 4));
    u.sg = glm::vec4(sc.dx, yOffset, std::clamp(weight, 0.0f, 1.0f), std::max(taperM, 0.0f));
    u.off = glm::vec4(offsetXZ, m_restLocal, m_restLocal < 1e8f ? (keepLand ? 2.0f : 1.0f) : 0.0f);   // zw: el reposo de aquí (tierra: se lleva la PROFUNDIDAD)
    u.rect = rect;
    if (!RHI::valid(ubo)) ubo = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(u), &u, RHI::BufferMemory::Dynamic);
    else m_dev->updateBuffer(ubo, 0, sizeof(u), &u);
    ctx->memoryBarrier(RHI::Barrier_Storage);
    ctx->bindPipeline(m_relaxPipe);
    ctx->bindUniformBuffer(0, ubo);
    ctx->bindStorageBuffer(1, m_particles);
    ctx->bindStorageBuffer(2, source.m_faces);
    ctx->bindStorageBuffer(3, source.m_surface);
    ctx->bindStorageBuffer(4, m_surface);
    ctx->bindStorageBuffer(5, m_bed);
    ctx->bindStorageBuffer(6, source.m_bed);
    {   // las olas del mar (`seaWaves`): las de aquí al sembrar (+1), las de la fuente en el retorno (−1); sin ellas, cualquiera válido
        if (!RHI::valid(m_seaWavesUbo)) setSeaWaves({}, 0, 0.0f, 0.0f, 0.0f, glm::vec2(0.0f), 9.81f);
        const RHI::BufferHandle sw = seaWaves < 0 && RHI::valid(source.m_seaWavesUbo) ? source.m_seaWavesUbo : m_seaWavesUbo;
        ctx->bindUniformBuffer(6, sw);
    }
    ctx->dispatch(((uint32_t)m_numParticles + 127u) / 128u, 1, 1);
    ctx->memoryBarrier(RHI::Barrier_Storage);
    // LAS COLUMNAS INTEGRADAS de aquí (nivel integrado): no tienen partículas; el retorno va a su cota y su caudal (otro UBO: modo columnas).
    if (m_cfg.integratedOnly) {
        RHI::BufferHandle& ubo2 = m_relaxUbo[m_relaxNext];
        m_relaxNext = (m_relaxNext + 1) % kRelaxRing;
        u.tg.y = 1.0f;
        if (!RHI::valid(ubo2)) ubo2 = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(u), &u, RHI::BufferMemory::Dynamic);
        else m_dev->updateBuffer(ubo2, 0, sizeof(u), &u);
        ctx->bindUniformBuffer(0, ubo2);
        ctx->dispatch(((uint32_t)(m_cfg.nx * m_cfg.nz) + 127u) / 128u, 1, 1);
        ctx->memoryBarrier(RHI::Barrier_Storage);
    }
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
        // ⚠️ RECORDED IN THE FRAME (`Context::copyBuffer`), not `Device::copyBuffer`: that one is submitted at
        // once, BEFORE this frame's `buildField`, and would return the PREVIOUS read. See docs/history/2026-11-20-apic-fluid-changes.md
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
    const size_t bytes = 32 * sizeof(uint32_t);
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
    if (ok) { out.edgeIn = u[16]; out.resampleAdd = u[17]; out.resampleRemove = u[18]; out.edgeOut = u[19]; out.budget = u[7]; out.tallCredit = u[25] / 16.0; out.tallLost = u[26] / 16.0; out.tallSeeded = u[27] / 16.0; }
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

bool ApicFluid::readFloats(RHI::BufferHandle src, size_t count, std::vector<float>& out) {
    out.clear();
    if (!m_dev || !RHI::valid(src) || count == 0) return false;
    const size_t bytes = count * 4;
    RHI::BufferHandle tmp = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    if (!RHI::valid(tmp)) return false;
    RHI::FenceHandle fence{};
    if (RHI::Context* c = m_dev->beginFrame()) {
        c->memoryBarrier();
        m_dev->copyBuffer(src, tmp, 0, 0, bytes);
        c->memoryBarrier();
        fence = c->signalFence();
        m_dev->endFrame();
    }
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        if (RHI::valid(fence)) { c2->waitFence(fence, 10000000000ull); c2->deleteFence(fence); }
        m_dev->endFrame();
    }
    const float* p = (const float*)m_dev->mappedData(tmp);
    if (p) out.assign(p, p + count);
    m_dev->destroy(tmp);
    return p != nullptr;
}

bool ApicFluid::readSurface(std::vector<float>& eta, int parts) {
    parts = std::clamp(parts, 1, kSurfParts);
    return readFloats(m_surface, (size_t)m_cfg.nx * m_cfg.nz * parts, eta);
}

bool ApicFluid::readInflowColumns(std::vector<float>& eta, std::vector<float>& vel) {
    const size_t columns = (size_t)m_cfg.nx * m_cfg.nz;
    return readFloats(m_inColSurf, columns, eta) && readFloats(m_inColVel, 3 * columns, vel);
}

void ApicFluid::dispatchPass(RHI::Context* ctx, int pass, int color, uint32_t threads) {
    // `APIC_PASS_SCOPES=1`: un tramo de GPU POR PASE ("pase.<nombre>", dentro de los de fase): para saber cuál pesa.
    static const bool s_scopes = std::getenv("APIC_PASS_SCOPES") != nullptr;
    static const char* const kNames[] = { "pase.tick", "pase.clear", "pase.p2g", "pase.mark", "pase.faces", "pase.div", "pase.press",
        "pase.project", "pase.g2p", "pase.nodeClear", "pase.splat", "pase.field", "pase.eta", "pase.air", "pase.emit", "pase.extrap",
        "pase.sdfClear", "pase.sdfSplat", "pase.sdf", "pase.thin", "pase.resid", "pase.mgExport", "pase.mgImport", "pase.freeRebuild",
        "pase.split", "pase.tall", "pase.shift", "pase.forma", "pase.integrada" };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == kExtra && kExtra + kExtraCount + 5 == kPassUbos, "un nombre por pase, y los UBOs cuadran");
    std::optional<RHI::GpuScopeGuard> scope;
    if (s_scopes) scope.emplace(kNames[pass]);
    // El segundo color de la presión y la segunda capa de la extrapolación tienen su UBO al final.
    const int slot = (pass == kTall && color == 1) ? kTallC1 : (pass == kTall && color == 2) ? kTallC2 : (pass == kTall && color == 3) ? kTallC3
                   : (pass == kTall && color == 4) ? kTallC4 : (pass == kTall && color == 5) ? kTallC5
                   : (pass == kShift && color >= 1) ? kShiftC1 + color - 1
                   : (pass == kInt && color >= 1) ? kIntC0 + (color == 2 ? 0 : color == 3 ? 1 : color == 4 ? 2 : color == 7 ? 3 : color == 8 ? 4 : color == 9 ? 5 : color == 10 ? 6 : 7)   /* 12 */
                   : (pass == kPress && color == 1) ? kPassUbos - 2 : (pass == kExtrap && color == 1) ? kPassUbos - 1
                   : (pass == kThin && color == 1) ? kPassUbos - 3 : (pass == kThin && color == 2) ? kPassUbos - 5
                   : (pass == kThin && color == 3) ? kPassUbos - 4 : pass;
    ctx->bindUniformBuffer(1, m_passUbo[slot]);
    ctx->dispatch((threads + 127u) / 128u, 1, 1);
    // ENTRE PASES, SOLO STORAGE (compute → compute): con la barrera de todos los comandos, los ~100 dispatches de cada paso
    // (80 de la presión) esperaban cada uno a que se vaciara la GPU entera. La completa, al final (`step`, `buildField`).
    ctx->memoryBarrier(RHI::Barrier_Storage);
}

bool ApicFluid::shiftGrid(int rows, RHI::Context* inFrame) {
    // EL FONDO DE LA REJILLA SE MUEVE (ver `P_SHIFT`): sube `rows` filas (< 0 baja) sobre la celda alta. Por física lo pide quien
    // la usa (la superficie se aleja de la profundidad que necesita la ola, ~λ/2; la marea; el agua que se va).
    // ⚠️ `inFrame`: with the caller's frame OPEN, record into it (opening/closing our own would end and
    // present the game's frame half-done). The rows go in THIS pass's UBO (`uPass.z`), not the params:
    // rewriting those twice in a frame makes Vulkan see the last value.
    if (!m_dev || !RHI::valid(m_pipe) || rows == 0) return false;
    const int nx = m_cfg.nx, ny = m_cfg.ny, nz = m_cfg.nz;
    const size_t cells = (size_t)nx * ny * nz;
    const size_t faces = (size_t)(nx + (m_cfg.periodicX ? 0 : 1)) * ny * nz + (size_t)nx * (ny + 1) * nz + (size_t)nx * ny * (nz + (m_cfg.periodicZ ? 0 : 1));
    if (faces > 4 * cells || std::abs(rows) >= ny) return false;   // el temporal (`uSdfAcc`, 4 por celda) no cabe, o no tiene sentido
    for (int c = 0; c <= 4; ++c) {
        const int slot = c == 0 ? kShift : kShiftC1 + c - 1;
        const PassUBO q{ glm::ivec4(kShift, c, rows, 0) };
        m_dev->updateBuffer(m_passUbo[slot], 0, sizeof(q), &q);
    }
    // El lecho local baja (la celda alta crece) y la base en el mundo sube.
    for (float& b : m_cfg.bed) b -= (float)rows * m_cfg.dx;
    for (float& b : m_cfg.bedMin) b -= (float)rows * m_cfg.dx;
    std::vector<float> both(m_cfg.bed); both.insert(both.end(), m_cfg.bedMin.begin(), m_cfg.bedMin.end());
    RHI::BufferHandle t = m_dev->createBuffer(RHI::BufferUsage::Storage, both.size() * 4, both.data(), RHI::BufferMemory::Static);
    auto record = [&](RHI::Context* ctx) {
        ctx->memoryBarrier();
        bindAll(ctx);
        dispatchPass(ctx, kShift, 1, (uint32_t)faces);
        dispatchPass(ctx, kShift, 2, (uint32_t)faces);
        dispatchPass(ctx, kShift, 0, (uint32_t)(nx * nz));
        dispatchPass(ctx, kShift, 3, (uint32_t)m_numParticles);
        dispatchPass(ctx, kShift, 4, (uint32_t)cells);
        ctx->memoryBarrier();
        ctx->copyBuffer(t, m_bed, 0, 0, 2 * m_cfg.bed.size() * 4);   // el lecho nuevo (y el más bajo), DESPUÉS (los pases leían el de antes)
        ctx->memoryBarrier();
    };
    if (inFrame) record(inFrame);
    else if (RHI::Context* ctx = m_dev->beginFrame()) { record(ctx); m_dev->endFrame(); }
    m_countsStale = true;   // las cuentas por celda son de las filas de antes (ver `m_countsStale`)
    m_dev->destroy(t);   // (Vulkan lo suelta cuando el frame que lo usa acaba)
    m_baseY += (double)rows * m_cfg.dx;
    m_hasTall = false;
    for (float b : m_cfg.bed) if (b < -1.5f * m_cfg.dx) { m_hasTall = true; break; }
    m_shiftRows = 0;
    m_fieldFresh = false;   // el campo de densidad, entero otra vez
    return true;
}

int ApicFluid::followSurface(double meanSurfLocal, double needDepthM, int hysteresisRows, RHI::Context* inFrame) {
    // LA REGLA, POR FÍSICA: el fondo de la rejilla, `needDepthM` bajo la superficie media (lo que la ola mueve: ~λ/2 de la
    // dominante, y la banda); si se aparta más de `hysteresisRows` filas, se desplaza hasta ahí. Nunca por debajo del lecho real
    // (sin celda alta, la rejilla ya llega al fondo) ni dejando la superficie fuera por arriba (margen de 1/4 de la rejilla de aire).
    if (!m_dev) return 0;
    const double dx = m_cfg.dx;
    int want = (int)std::floor((meanSurfLocal - needDepthM) / dx);   // filas que debería subir (desde y local 0)
    float bedMin = 1e30f; for (float b : m_cfg.bed) bedMin = std::min(bedMin, b);
    want = std::max(want, (int)std::ceil(bedMin / dx));               // no bajar del lecho real
    const int topRoom = (int)std::floor((m_cfg.ny * dx - meanSurfLocal) / dx) - m_cfg.ny / 4;
    want = std::max(want, -std::max(topRoom, 0));                     // al bajar, la superficie sube en la rejilla: que quepa
    // HACIA ARRIBA, LA HISTÉRESIS CABE EN EL AIRE (05-12): sobre la superficie objetivo quedan `ny − needDepth/dx` filas (3 en un nivel 3D,
    // `LiquidLevels::kAirCells3D`); con 4 de histéresis el agua que sube choca con el techo antes de pedir el desplazamiento y la rejilla no la
    // seguía NUNCA (`LiquidDeepRoot`, marea de 20 m: 0 desplazamientos, el hijo 11,5 m bajo la raíz). Hacia abajo hay sitio: la de siempre.
    const int upHyst = std::min(std::max((int)std::floor((m_cfg.ny * dx - needDepthM) / dx) - 1, 1), hysteresisRows);
    if (want > 0 ? want <= upHyst : -want <= hysteresisRows) return 0;
    return shiftGrid(want, inFrame) ? want : 0;
}

void ApicFluid::tallBarotropic(RHI::Context* ctx) {
    // El residuo de cada columna, al nivel 0 del multigrid 2D (en el binding 19 mientras tanto), un V-ciclo, y la δ de vuelta.
    const uint32_t cols = (uint32_t)(m_cfg.nx * m_cfg.nz);
    ctx->bindStorageBuffer(19, m_tallMg->buffer());
    dispatchPass(ctx, kTall, 4, cols);
    m_tallMg->setup(ctx);
    m_tallMg->vcycle(ctx);
    bindAll(ctx);
    ctx->bindStorageBuffer(19, m_tallMg->buffer());
    dispatchPass(ctx, kTall, 5, cols);
    bindAll(ctx);
}

void ApicFluid::step(RHI::Context* ctx, int steps) {
    if (!ctx || !RHI::valid(m_pipe)) return;
    const uint32_t nx = m_cfg.nx, ny = m_cfg.ny, nz = m_cfg.nz;
    const uint32_t cells = nx * ny * nz, cols = nx * nz;
    const glm::ivec3 fd = fieldDims();
    const uint32_t nodes = (uint32_t)(fd.x * fd.y * fd.z);
    const uint32_t faces = (nx + (m_cfg.periodicX ? 0u : 1u)) * ny * nz + nx * (ny + 1) * nz + nx * ny * (nz + (m_cfg.periodicZ ? 0u : 1u));
    static const int s_itEnv = std::getenv("APIC_PRESS_IT") ? std::atoi(std::getenv("APIC_PRESS_IT")) : 0;
    const bool closed = m_cfg.pressureTolPerS > 0.0f && s_itEnv <= 0;
    const bool measure = m_cfg.measureResidual || closed;
    if (closed) pollResidual(ctx);
    const int iters = s_itEnv > 0 ? s_itEnv : pressureIterations();
    if (m_cfg.integratedOnly) pollForms(ctx);
    bindAll(ctx);
    // EL NIVEL SOLO INTEGRADO (21-11, opción C de Andoni: un nivel es entero 3D o entero integrado): nada de la tubería 3D — reloj, el
    // criterio (sus banderas piden niveles 3D más finos, `LiquidLevels::gpuNeeds`; sin conversiones), la presión del viento y el paso
    // integrado (que deja su perfil en las caras: lo que leen los hijos 3D). Cuesta por columna.
    if (m_cfg.integratedOnly) {
        const uint32_t colsI = (uint32_t)(m_cfg.nx * m_cfg.nz);
        for (int s = 0; s < steps; ++s) {
            dispatchPass(ctx, kTick, 0, 1);
            if (++m_sinceForm >= kFormEvery) { m_sinceForm = 0; dispatchPass(ctx, kForm, 0, colsI); }
            dispatchPass(ctx, kAir, 0, colsI);
            integratedStep(ctx);
            m_time += m_cfg.dt;
        }
        ctx->memoryBarrier();
        if (steps > 0) queueForms(ctx);
        return;
    }
    for (int s = 0; s < steps; ++s) {
        { HARUKA_GPU_SCOPE("apic.p2g+marca");
        dispatchPass(ctx, kTick, 0, 1);
        const bool countsOk = !m_countsStale;   // ver `m_countsStale`
        m_countsStale = false;
        if (countsOk) dispatchPass(ctx, kEmit, 0, cells);       // borde abierto: entra agua donde falta; y el remuestreo: añade
        static const char s_resEnv = std::getenv("APIC_RESAMPLE") ? std::getenv("APIC_RESAMPLE")[0] : '-';
        if (countsOk && (s_resEnv == '-' ? m_cfg.resample : s_resEnv != '0')) {         // el remuestreo: quita donde sobran (contador por celda en el SDF)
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
        // LA CELDA ALTA (lecho < 0, ver `P_TALL`): unas pasadas antes (la fila 0 la ve como Dirichlet) y una tras cada iteración.
        if (m_hasTall) {
            dispatchPass(ctx, kTall, 3, cols);   // predecir: la gravedad en su vertical interior
            static const int s_sw = std::getenv("APIC_TALL_SWEEPS") ? std::atoi(std::getenv("APIC_TALL_SWEEPS")) : kTallPre;   // A/B
            static const int s_cy = std::getenv("APIC_TALL_MG") ? std::atoi(std::getenv("APIC_TALL_MG")) : kTallMgCycles;     // A/B (0 = sin)
            for (int cy = 0; cy < std::max(s_cy, 1); ++cy) {
                for (int t = 0; t < s_sw; ++t) { dispatchPass(ctx, kTall, 0, cols); dispatchPass(ctx, kTall, 1, cols); }
                if (s_cy > 0 && m_tallMg) tallBarotropic(ctx);
            }
            for (int t = 0; t < s_sw; ++t) { dispatchPass(ctx, kTall, 0, cols); dispatchPass(ctx, kTall, 1, cols); }
        }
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
            if (m_hasTall) { dispatchPass(ctx, kTall, 0, cols); dispatchPass(ctx, kTall, 1, cols); }
        }
        if (measure) dispatchPass(ctx, kResid, 0, cells);
        }
        HARUKA_GPU_SCOPE("apic.proyectar+g2p");
        if (m_hasTall) dispatchPass(ctx, kTall, 2, cols);   // las caras horizontales de la celda alta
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

void ApicFluid::integratedStep(RHI::Context* ctx) {
    const uint32_t cols = (uint32_t)(m_cfg.nx * m_cfg.nz), cells = cols * (uint32_t)m_cfg.ny;
    HARUKA_GPU_SCOPE("apic.integrada");
    dispatchPass(ctx, kInt, 0, cols);
    static const int s_nhIt = std::getenv("APIC_INT_NH") ? std::atoi(std::getenv("APIC_INT_NH")) : kIntNhIters;   // A/B (22-11): vueltas de la no hidrostática
    for (int it = 0; it < s_nhIt; ++it) { dispatchPass(ctx, kInt, 2, cols); dispatchPass(ctx, kInt, 3, cols); }
    dispatchPass(ctx, kInt, 4, cols);
    dispatchPass(ctx, kInt, 7, cols);
    dispatchPass(ctx, kInt, 8, cols);
    dispatchPass(ctx, kInt, 12, cols);   // el laplaciano de la cota (el filtro del color 9)
    dispatchPass(ctx, kInt, 9, cols);
    dispatchPass(ctx, kInt, 10, cells);
}

void ApicFluid::pollForms(RHI::Context* ctx) {
    for (int k = 0; k < kResidRing; ++k) {
        ResidSlot& r = m_formRb[(m_formRbNext + k) % kResidRing];
        if (!r.pending || !ctx->waitFence(r.fence, 0)) continue;
        ctx->deleteFence(r.fence); r.fence = {}; r.pending = false;
        if (const int32_t* u = (const int32_t*)m_dev->mappedData(r.buf)) {
            // El criterio va cada `kFormEvery` pasos: con 0 y 0 es que este paso no lo midió (P_TICK los borró); se queda lo anterior.
            if (u[0] + u[1] > 0) { m_forms.cols3D = u[0]; m_forms.colsInt = u[1]; m_forms.colsRefine = u[2]; }
            m_forms.conversions = u[3];
        }
    }
}

void ApicFluid::queueForms(RHI::Context* ctx) {
    ResidSlot* slot = nullptr;
    for (int k = 0; k < kResidRing && !slot; ++k) {
        ResidSlot& r = m_formRb[(m_formRbNext + k) % kResidRing];
        if (!r.pending) { slot = &r; m_formRbNext = (m_formRbNext + k + 1) % kResidRing; }
    }
    if (!slot) return;
    if (!RHI::valid(slot->buf)) slot->buf = m_dev->createBuffer(RHI::BufferUsage::Storage, 16, nullptr, RHI::BufferMemory::Readback);
    ctx->copyBuffer(m_state, slot->buf, 28 * 4, 0, 16);   // `uForm`, detrás de `uLive`
    slot->fence = ctx->signalFence();
    slot->pending = true;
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

void ApicFluid::setSeaWaves(const std::vector<glm::vec4>& packed, int count, float lambdaMin, float lambdaMax, float t, const glm::vec2& toSea,
                            float gravity) {
    if (!m_dev) return;
    struct { glm::vec4 a, b; glm::vec4 w[2 * kMaxSeaWaves]; } u{};
    const int n = std::clamp(count, 0, std::min(kMaxSeaWaves, (int)packed.size() / 2));
    u.a = glm::vec4((float)n, t, toSea.x, toSea.y);
    u.b = glm::vec4(lambdaMin, lambdaMax, gravity, 0.0f);
    for (int i = 0; i < 2 * n; ++i) u.w[i] = packed[(size_t)i];
    if (!RHI::valid(m_seaWavesUbo)) m_seaWavesUbo = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(u), &u, RHI::BufferMemory::Dynamic);
    else m_dev->updateBuffer(m_seaWavesUbo, 0, sizeof(u), &u);
}

void ApicFluid::bindAll(RHI::Context* ctx) {
    ctx->bindPipeline(m_pipe);
    ctx->bindUniformBuffer(0, m_params);
    if (!RHI::valid(m_seaWavesUbo)) setSeaWaves({}, 0, 0.0f, 0.0f, 0.0f, glm::vec2(0.0f), 9.81f);   // ninguna (el UBO tiene que estar atado)
    ctx->bindUniformBuffer(6, m_seaWavesUbo);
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
