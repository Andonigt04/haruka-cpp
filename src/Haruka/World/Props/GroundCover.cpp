#include "Haruka/World/Props/GroundCover.h"
#include "Haruka/Settings/QualityBudget.h"   // la calidad como presupuesto de ms

#include "Haruka/Core/Logger.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/World/Planet/Biomes.h"
#include "Haruka/World/Terrain/CubeSphere.h"
#include "Haruka/World/Terrain/TerrainNode.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstddef>

namespace Haruka::World::Props {

using RHI::valid;

namespace {
constexpr int kMaxCraters = 32;
constexpr int kIdxDim     = 32;   ///< lado de la rejilla del índice de nodos

/// Gemelo std140 del UBO `GroundSeedFrame` de ground_seed.comp. Los `dvec4` van alineados a 32 B.
struct FrameUBO {
    glm::vec4  center, centerLo, px, elem, misc;
    glm::ivec4 nodeGrid, idxGrid;
    glm::vec4  solids;   ///< cámara − ancla de lo sólido · 1 = hay
    glm::dvec4 idx;
    glm::dvec4 radius;
    glm::vec4  plane[4];
    glm::mat4  cutSpace;
    glm::vec4  cutInfo;
    glm::mat4  cutFineSpace;
    glm::vec4  cutAtlas;
    glm::vec4  craterC[kMaxCraters];
    glm::vec4  craterU[kMaxCraters];
};
static_assert(offsetof(FrameUBO, idx) == 128, "uIdx (dvec4) tiene que caer en 128 (std140)");
static_assert(offsetof(FrameUBO, radius) == 160, "FrameUBO descuadrado");
static_assert(offsetof(FrameUBO, plane) == 192, "FrameUBO descuadrado");
static_assert(offsetof(FrameUBO, craterC) == 416, "FrameUBO descuadrado");
static_assert(sizeof(FrameUBO) == 1440, "FrameUBO: 1440 B (std140, múltiplo de 32)");

constexpr uint32_t kCmdWords  = 8;    ///< por nivel: 5 del comando + pedidas + relleno
constexpr uint32_t kCmdAll    = kCmdWords * GroundCover::kLods;
constexpr uint32_t kInstWords = 10;   ///< 40 B por instancia (lib/instance_pack.glsl)

/// Horizontal (sobre el plano tangente de `up`) de `d`.
inline double horizLen(const glm::dvec3& d, const glm::dvec3& up) {
    return glm::length(d - up * glm::dot(d, up));
}
} // namespace

// ── la regla de una capa (CPU, gemela del compute) ────────────────────────────────────────────

CoverLayerGpu makeCoverLayer(const PropLayer& L, uint32_t planetSeed, int layerIndex) {
    CoverLayerGpu g;
    g.bandA = glm::vec4(L.humMin, L.humMax, L.tempMin, L.tempMax);
    g.bandB = glm::vec4(L.slopeMin, L.slopeMax, L.feather, L.elevFeatherM);
    g.bandC = glm::vec4(L.elevMinM, L.elevMaxM, L.clumpM, L.clumpAmount);
    g.dens  = glm::vec4(L.density, L.buryM, L.scaleMin, L.scaleMax);
    g.ids   = glm::uvec4(L.biomeMask(), (uint32_t)layerIndex, planetSeed ^ (uint32_t)(layerIndex * 7919), glm::floatBitsToUint(L.waterLimitM()));
    return g;
}

float coverLayerRule(const PropLayer& L, const CoverLayerGpu& g, float humidity, float tempC, float slopeRad,
                     float elevM, const glm::vec3& dir, double planetR) {
    const float hum = std::clamp(humidity, 0.0f, 1.0f);
    float rule = softBand(hum, L.humMin, L.humMax, L.feather)
               * softBand(tempC, L.tempMin, L.tempMax, L.feather)
               * softBand(std::clamp(slopeRad, 0.0f, 1.0f), L.slopeMin, L.slopeMax, L.feather)
               * softBand(elevM, L.elevMinM, L.elevMaxM, L.elevFeatherM);
    if (rule <= 0.0f) return 0.0f;
    rule *= Planet::softBiomeWeight(Planet::BiomeSample{ tempC, hum, elevM, slopeRad }, g.ids.x);
    if (rule <= 0.0f) return 0.0f;
    // La mancha con la MISMA semilla mezclada que el compute (`ids.z` = semilla ^ capa × 7919): clumpFactor la
    // vuelve a mezclar con la capa, así que se le pasa la semilla del planeta y la capa, como al scatter de CPU.
    const uint32_t planetSeed = g.ids.z ^ (uint32_t)((int)g.ids.y * 7919);
    return rule * L.clumpFactor(dir, planetR, planetSeed, (int)g.ids.y);
}

// ── el planificador (CPU, sin GPU) ────────────────────────────────────────────────────────────

int groundCoverLevel(double planetR, double cellM) {
    // La arista de una cara mide ~R·π/2; 2^level celdas por lado.
    const double want = std::max(planetR * 1.5707963267948966 / std::max(cellM, 1e-3), 1.0);
    return std::clamp((int)std::lround(std::log2(want)), 1, 28);
}

GroundCoverPlan planGroundCover(const GroundCoverPlanInput& in) {
    GroundCoverPlan plan;
    plan.reachM = pxReachM(in.px);
    if (in.perGroup == 0 || plan.reachM <= 0.0 || !(in.planetR > 0.0)) return plan;   // sin planeta no hay suelo

    const glm::dvec3 rel = in.camPos - in.planetC;
    const double camR = glm::length(rel);
    if (camR <= 1e-6) return plan;
    const glm::dvec3 up = rel / camR;
    Tools::PlanetFace face; double lx, ly;
    Terrain::dirToCubeFaceClosed(up, face, lx, ly);
    const int    cellsFace = 1 << in.level;
    const double cellD = 2.0 / (double)cellsFace;
    const int    c0x = std::clamp((int)std::floor((lx + 1.0) * 0.5 * cellsFace), 0, cellsFace - 1);
    const int    c0y = std::clamp((int)std::floor((ly + 1.0) * 0.5 * cellsFace), 0, cellsFace - 1);

    // Plano tangente LINEALIZADO en la celda de la cámara: a 300 m la esfera se separa del plano
    // d²/2R ≈ 7 mm y la retícula de la cara es aún más recta. Así cada grupo cuesta cuatro sumas.
    const double Rg = in.planetR + in.groundM;
    auto cellPos = [&](Tools::PlanetFace fc, double cx, double cy) {
        return Terrain::cubeFaceToDir(fc, -1.0 + (cx + 0.5) * cellD, -1.0 + (cy + 0.5) * cellD) * Rg;
    };
    const glm::dvec3 P00 = cellPos(face, c0x, c0y);
    const glm::dvec3 Ex  = cellPos(face, c0x + 1, c0y) - P00;
    const glm::dvec3 Ey  = cellPos(face, c0x, c0y + 1) - P00;
    const double stepM   = std::max(std::min(glm::length(Ex), glm::length(Ey)), 1e-6);
    const double halfDiag = 0.5 * glm::length(Ex + Ey);
    const int    nR = (int)std::ceil((plan.reachM + halfDiag) / stepM) + 1;
    const bool   frustum = glm::dot(in.planes[0], in.planes[0]) > 0.0f;
    // Holgura vertical del recorte por planos: la cota real del grupo no se conoce aquí.
    const double camAlt = camR - in.planetR;
    const double vSlack = std::abs(camAlt - in.groundM) + 3.0;

    struct Cand { uint32_t face, cx, cy, b, n; double dNear; };
    std::vector<Cand> cands;
    std::vector<Cand> cross;   // los que caen en otra cara (se deduplican al final)
    // ¿Se ve algo en `half` metros alrededor de este punto? Los hilos por celda que merece (0 = nada).
    auto worth = [&](const glm::dvec3& Prel, double half, double& dNear) -> uint32_t {
        const glm::dvec3 d = Prel - rel;
        dNear = std::max(0.0, horizLen(d, up) - half);
        if (dNear >= plan.reachM) return 0u;
        if (frustum) {
            const double rad = half + vSlack + 1.0;
            for (int i = 0; i < 4; ++i)
                if (glm::dot(d, glm::dvec3(in.planes[i])) < -rad) return 0u;
        }
        return pxGroupThreads(in.px, in.perGroup, (float)dNear);
    };
    // POR BLOQUES: de grande a chico, y se para en cuanto todos los elementos de sus celdas caben en una tanda.
    auto block = [&](auto&& self, int x, int y, int b) -> void {
        const int s = 1 << b;
        const double mid = 0.5 * (double)(s - 1);
        double dNear;
        const uint32_t n = worth(P00 + Ex * (double)(x - c0x + mid) + Ey * (double)(y - c0y + mid), halfDiag * s, dNear);
        if (n == 0) return;
        if (b == 0 || (n << (2 * b)) <= 64u) { cands.push_back({ (uint32_t)face, (uint32_t)x, (uint32_t)y, (uint32_t)b, n, dNear }); return; }
        const int h = s >> 1;
        self(self, x, y, b - 1); self(self, x + h, y, b - 1); self(self, x, y + h, b - 1); self(self, x + h, y + h, b - 1);
    };
    auto outside = [&](const glm::dvec3& Prel) {
        double dNear;
        const uint32_t n = worth(Prel, halfDiag, dNear);
        if (n == 0) return;
        // Fuera de la cara: la celda de la OTRA cara que contiene este punto.
        Tools::PlanetFace f2; double lx2, ly2;
        Terrain::dirToCubeFaceClosed(glm::normalize(Prel), f2, lx2, ly2);
        const int cx2 = std::clamp((int)std::floor((lx2 + 1.0) * 0.5 * cellsFace), 0, cellsFace - 1);
        const int cy2 = std::clamp((int)std::floor((ly2 + 1.0) * 0.5 * cellsFace), 0, cellsFace - 1);
        cross.push_back({ (uint32_t)f2, (uint32_t)cx2, (uint32_t)cy2, 0u, n, dNear });
    };
    constexpr int kTop = 3, kSide = 1 << kTop;   // bloques de 8 × 8 celdas: 64 hilos con uno por celda
    for (int by = (c0y - nR) >> kTop; by <= (c0y + nR) >> kTop; ++by)
        for (int bx = (c0x - nR) >> kTop; bx <= (c0x + nR) >> kTop; ++bx)
            if (bx >= 0 && by >= 0 && (bx + 1) * kSide <= cellsFace && (by + 1) * kSide <= cellsFace) block(block, bx * kSide, by * kSide, kTop);
    const bool spills = c0x - nR < 0 || c0y - nR < 0 || c0x + nR >= cellsFace || c0y + nR >= cellsFace;
    if (spills) for (int dy = -nR; dy <= nR; ++dy) {
        for (int dx = -nR; dx <= nR; ++dx) {
            const int cx = c0x + dx, cy = c0y + dy;
            if (cx >= 0 && cy >= 0 && cx < cellsFace && cy < cellsFace) continue;
            // Otra cara: su retícula no casa con esta, así que se muestrea a medio paso (sin huecos)
            // y se deduplica.
            for (int s = 0; s < 4; ++s) {
                const double ox = (s & 1) ? 0.25 : -0.25, oy = (s & 2) ? 0.25 : -0.25;
                outside(P00 + Ex * (dx + ox) + Ey * (dy + oy));
            }
        }
    }
    if (!cross.empty()) {
        std::sort(cross.begin(), cross.end(), [](const Cand& a, const Cand& b) {
            if (a.face != b.face) return a.face < b.face;
            if (a.cx != b.cx) return a.cx < b.cx;
            if (a.cy != b.cy) return a.cy < b.cy;
            return a.dNear < b.dNear;
        });
        for (size_t i = 0; i < cross.size(); ++i)
            if (i == 0 || cross[i].face != cross[i - 1].face || cross[i].cx != cross[i - 1].cx || cross[i].cy != cross[i - 1].cy)
                cands.push_back(cross[i]);
    }
    // Lo cercano primero: si se llega al tope de tandas, lo que se pierde es lo lejano.
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.dNear < b.dNear; });

    plan.work.reserve(cands.size() * 2);
    for (const Cand& c : cands) {
        const uint32_t n = c.n, nCells = 1u << (2u * c.b);
        const uint32_t batches = c.b > 0 ? 1u : (n + 63u) / 64u;
        if (plan.work.size() + batches > in.maxWork) { plan.clipped = true; break; }
        for (uint32_t b = 0; b < batches; ++b)
            plan.work.push_back({ c.cx, c.cy, c.face | ((b * 64u) << 3) | (c.b << 28), n });
        plan.groups  += nCells;
        plan.threads += (uint64_t)n * nCells;
    }
    return plan;
}

// ── el índice del suelo dibujado ──────────────────────────────────────────────────────────────

GroundViewIndex buildGroundViewIndex(const Planet::GroundView& g, const glm::dvec3& camPos,
                                     double reachM, int dim) {
    GroundViewIndex gi;
    gi.dim = dim;
    const double R = g.planetRadiusM;
    const glm::dvec3 up = glm::normalize(camPos - g.planetCenter);
    Tools::PlanetFace camFace; double lx, ly;
    Terrain::dirToCubeFaceClosed(up, camFace, lx, ly);
    gi.span = 2.0 * reachM / R;
    gi.x0 = lx - gi.span * 0.5; gi.y0 = ly - gi.span * 0.5;
    gi.cell = gi.span / (double)dim;
    std::vector<std::vector<uint32_t>> lists((size_t)dim * dim);
    for (size_t ni = 0; ni < g.nodes.size(); ++ni) {
        const auto& nd = g.nodes[ni];
        if (nd.node[0] != (int32_t)camFace) continue;   // las otras caras van por el barrido completo
        const double cw = 2.0 / std::ldexp(1.0, nd.node[1]);
        const double nX0 = -1.0 + (double)nd.node[2] * cw, nX1 = nX0 + cw;
        const double nY0 = -1.0 + (double)nd.node[3] * cw, nY1 = nY0 + cw;
        if (nX1 <= gi.x0 || nX0 >= gi.x0 + gi.span || nY1 <= gi.y0 || nY0 >= gi.y0 + gi.span) continue;
        const int gx0 = std::max((int)std::floor((nX0 - gi.x0) / gi.cell), 0);
        const int gx1 = std::min((int)std::floor((nX1 - gi.x0) / gi.cell), dim - 1);
        const int gy0 = std::max((int)std::floor((nY0 - gi.y0) / gi.cell), 0);
        const int gy1 = std::min((int)std::floor((nY1 - gi.y0) / gi.cell), dim - 1);
        for (int gy = gy0; gy <= gy1; ++gy)
            for (int gx = gx0; gx <= gx1; ++gx) lists[(size_t)gy * dim + (size_t)gx].push_back((uint32_t)ni);
    }
    gi.off.assign(lists.size() + 1, 0u);
    for (size_t c = 0; c < lists.size(); ++c) {
        gi.off[c + 1] = gi.off[c] + (uint32_t)lists[c].size();
        gi.list.insert(gi.list.end(), lists[c].begin(), lists[c].end());
    }
    if (gi.list.empty()) gi.list.push_back(0u);   // un SSBO vacío no se puede atar
    return gi;
}

// ── GPU ───────────────────────────────────────────────────────────────────────────────────────

bool GroundCover::init(RHI::Device* dev, const Config& cfg) {
    shutdown();
    if (!dev) return false;
    m_dev = dev; m_cfg = cfg;
    const std::string cs = Renderer::Shader::baseDir() + "shaders/ground_seed.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = dev->createPipeline(pd); }
    m_ubo = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(FrameUBO), nullptr, RHI::BufferMemory::Dynamic);
    {
        const uint8_t black[4] = { 0, 0, 0, 0 };
        RHI::TextureDesc dd;
        dd.width = dd.height = 1; dd.format = RHI::Format::RGBA8;
        dd.filter = RHI::Filter::Nearest; dd.wrap = RHI::Wrap::ClampToEdge;
        dd.mipmaps = false; dd.initialData = black;
        m_dummy2D = dev->createTexture(dd);
    }
    {   // sin plataformas: la cabecera de `TerrainPads::packed()` vacía (0 grupos, 0 zonas)
        const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_noPads = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(none), none, RHI::BufferMemory::Static);
    }
    {   // sin lagos: con las texturas de relleno (1×1) nadie lee el recuadro, pero tiene que estar atado
        const float none[12] = {};   // `LakeWindowParams` (inland_water.glsl): tres recuadros
        m_noLakeWin = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(none), none, RHI::BufferMemory::Static);
    }
    m_ready = valid(m_pipe) && valid(m_ubo) && valid(m_dummy2D) && valid(m_noPads) && valid(m_noLakeWin);
    if (!m_ready) {
        HARUKA_LOGW("GroundCover", "no se pudo crear (compute %s) — la cubierta del suelo no se dibuja", valid(m_pipe) ? "ok" : "FALLO");
        shutdown();
        return false;
    }
    // Sin medida de GPU el lazo solo baja por el tope duro: se arranca a media escala, no al máximo.
    m_ctl = LoadController{};
    m_ctl.budgetMs = m_cfg.budgetMs;
    m_ctl.detail   = 0.5f;
    // Los ms van como 1/umbral^1,2 alrededor de los 2 ms: fijo + hilos + matas, con lo medido en la partida del 23-12
    // (0,46 ms + 0,88 por 100 000 hilos + 1,02 por 100 000 matas).
    m_ctl.costPerDetail = 1.2 * std::log((double)m_cfg.thrMaxPx / (double)m_cfg.thrMinPx);
    if (const char* e = std::getenv("HARUKA_COVER_BUDGET_MS")) m_ctl.budgetMs = std::max(0.1, std::atof(e));
    return true;
}

void GroundCover::freeKind(KindGpu& kg) {
    kg.ubo.reset(); kg.inst.reset(); kg.cmd.reset(); kg.readback.reset();
    kg.dispatched = false;
}

void GroundCover::shutdown() {
    m_kinds.clear();
    m_ubo.reset(); m_nodes.reset(); m_work.reset(); m_idxOff.reset(); m_idxList.reset(); m_cover.reset(); m_dummy2D.reset(); m_noPads.reset(); m_noLakeWin.reset(); m_pipe.reset();
    m_nodesCap = m_workCap = m_idxListCap = m_coverCap = 0;
    m_ready = false; m_dev = nullptr;
}

size_t GroundCover::instanceOffset(int lod) const { return (size_t)lod * perKindCapacity() * kInstWords * 4u; }
size_t GroundCover::commandOffset(int lod) { return (size_t)lod * kCmdWords * 4u; }

uint32_t GroundCover::perKindCapacity() const {
    return m_kinds.empty() ? 0u : std::max<uint32_t>(m_cfg.capacity / (uint32_t)m_kinds.size(), 1024u);
}

void GroundCover::setKinds(std::vector<Kind> kinds, uint32_t planetSeed) {
    for (KindGpu& kg : m_kinds) freeKind(kg);
    m_kinds.clear();
    if (!m_ready) return;
    m_kinds.resize(kinds.size());
    const uint32_t cap = std::max<uint32_t>(m_cfg.capacity / (uint32_t)std::max<size_t>(kinds.size(), 1), 1024u);
    std::string names;
    for (size_t i = 0; i < kinds.size(); ++i) {
        KindGpu& kg = m_kinds[i];
        kg.k = std::move(kinds[i]);
        kg.gpu = makeCoverLayer(kg.k.layer, planetSeed, kg.k.layerIndex);
        kg.gpu.pick = glm::uvec4(kg.k.variant, std::max(kg.k.variants, 1u), cap, 0u);
        bool exact = true;
        kg.k.layer.biomeMask(&exact);
        if (!exact)
            HARUKA_LOGW("GroundCover", "capa '%s': su `when` mira el material o la zona; la cubierta solo sabe del bioma (%s)",
                        kg.k.layer.name.c_str(), kg.k.layer.when.c_str());
        if (!kg.k.layer.zones.empty() || !kg.k.layer.densityMap.empty())
            HARUKA_LOGW("GroundCover", "capa '%s': `zones`/`densityMap` no se leen en la cubierta (solo clima, bioma y campo de suelo)",
                        kg.k.layer.name.c_str());
        kg.ubo  = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(CoverLayerGpu), &kg.gpu, RHI::BufferMemory::Dynamic);
        // La salida la escribe el compute y la lee el stream de vértices: Storage (+ Vertex en Vulkan).
        // Un trozo de `cap` instancias por nivel de malla (ver `kLods`).
        kg.inst = m_dev->createBuffer(RHI::BufferUsage::Storage, (size_t)cap * kLods * kInstWords * 4u, nullptr, RHI::BufferMemory::Static);
        const uint32_t cmd0[kCmdAll] = {};
        kg.cmd  = m_dev->createBuffer(RHI::BufferUsage::Indirect, sizeof(cmd0), cmd0, RHI::BufferMemory::Dynamic);
        kg.readback = m_dev->createBuffer(RHI::BufferUsage::Storage, sizeof(cmd0), nullptr, RHI::BufferMemory::Readback);
        names += (names.empty() ? "" : ", ") + kg.k.layer.name + (kg.k.variants > 1 ? "#" + std::to_string(kg.k.variant) : "");
    }
    if (!m_kinds.empty())
        HARUKA_LOGI("GroundCover", "%zu tipos (%s) · %.0f candidatos/m² · tope %u por tipo (%.1f MB) · presupuesto %.1f ms",
                    m_kinds.size(), names.c_str(), m_cfg.elemPerM2, cap, gpuBytes() / 1048576.0, m_ctl.budgetMs);
}

size_t GroundCover::gpuBytes() const {
    return (size_t)perKindCapacity() * kLods * kInstWords * 4u * m_kinds.size() + m_workCap + m_nodesCap + m_idxListCap + m_coverCap + sizeof(FrameUBO);
}

float GroundCover::thrPx() const {
    static const int s_forced = [] { const char* e = std::getenv("HARUKA_COVER_DETAIL"); return e ? std::atoi(e) : -1; }();
    const float d = (s_forced >= 0) ? std::clamp((float)s_forced / 1000.0f, 0.0f, 1.0f) : m_ctl.detail;
    return pxThrPx(d, m_cfg.thrMinPx, m_cfg.thrMaxPx);
}

void GroundCover::feedGpuMs(double ms, double now, double movedM) {
    if (!m_ready) return;
    // El presupuesto: el de su configuración por la calidad del follaje (`Settings::foliageBudgetScale`); el entorno manda.
    static const bool s_budgetEnv = std::getenv("HARUKA_COVER_BUDGET_MS") != nullptr;
    if (!s_budgetEnv) m_ctl.budgetMs = m_cfg.budgetMs * Settings::foliageBudgetScale();
    m_ctl.update(ms, now, m_over, movedM);
}

bool GroundCover::dispatch(RHI::Context* ctx, const Frame& f, const std::function<uint32_t(size_t, int)>& indexCount) {
    for (KindGpu& kg : m_kinds) kg.dispatched = false;
    if (!m_ready || !ctx || m_kinds.empty() || !f.ground || f.ground->nodes.empty()) return false;
    HARUKA_PROFILE("ground.cover"); HARUKA_GPU_SCOPE("ground.cover");
    const Planet::GroundView& g = *f.ground;
    ++m_frame;

    // Lo que contaron los computes de hace unos frames (el device espera en endFrame). Cada 15 frames basta.
    if ((m_frame % 15u) == 1u) {
        m_over = false;
        for (KindGpu& kg : m_kinds) {
            if (!valid(kg.readback)) continue;
            m_dev->copyBuffer(kg.cmd, kg.readback, 0, 0, kCmdAll * 4u);
            if (const uint32_t* rb = (const uint32_t*)m_dev->mappedData(kg.readback)) {
                kg.lastCount = 0; kg.lastWanted = 0;
                for (int l = 0; l < kLods; ++l) {
                    const uint32_t* c = rb + l * kCmdWords;
                    kg.lodCount[l] = c[1]; kg.lastCount += c[1]; kg.lastWanted += c[5];
                    m_over = m_over || c[5] > kg.gpu.pick.z;   // un nivel que no cabe en su trozo
                }
            }
        }
    }

    // ── EL PLAN (uno para todos los tipos) ───────────────────────────────────────────────────
    const double R = g.planetRadiusM;
    const int level = groundCoverLevel(R, m_cfg.cellM);
    const double cellM = R * 1.5707963267948966 / (double)(1 << level);
    const uint32_t perGroup = (uint32_t)std::clamp(std::lround(m_cfg.elemPerM2 * cellM * cellM), 1L, 4096L);

    GroundCoverPlanInput pin;
    pin.camPos = f.view.camPos; pin.planetC = g.planetCenter; pin.planetR = R; pin.groundM = f.groundM;
    pin.px.focalPx  = (float)f.view.focalPx();
    pin.px.widthM   = m_cfg.widthM;
    pin.px.thrPx    = thrPx();
    pin.px.tallM    = m_cfg.tallM;
    pin.perGroup = perGroup; pin.level = level;
    glm::vec4 planes[4];
    f.view.sidePlanes(planes);
    for (int i = 0; i < 4; ++i) pin.planes[i] = glm::vec3(planes[i]);
    GroundCoverPlan plan;
    { HARUKA_PROFILE("ground.cover.plan"); plan = planGroundCover(pin); }
    m_lastReach = plan.reachM; m_lastGroups = plan.groups; m_lastThreads = plan.threads;
    if (plan.clipped) m_over = true;
    if (plan.work.empty()) return false;

    // ── LOS BUFFERS DEL FRAME ────────────────────────────────────────────────────────────────
    auto put = [&](RHI::OwnedBuffer& buf, size_t& cap, const void* data, size_t bytes) {
        if (cap < bytes) {
            buf.reset();
            cap = bytes + bytes / 2 + 1024;
            buf = m_dev->createBuffer(RHI::BufferUsage::Storage, cap, nullptr, RHI::BufferMemory::Dynamic);
        }
        if (valid(buf) && bytes > 0) m_dev->updateBuffer(buf, 0, bytes, data);
    };
    put(m_work, m_workCap, plan.work.data(), plan.work.size() * sizeof(GroundCoverWork));
    put(m_nodes, m_nodesCap, g.nodes.data(), g.nodes.size() * sizeof(g.nodes[0]));
    // El campo de suelo empaquetado, CADA frame (como el terreno: un Dynamic subido solo al cambiar deja viejas las
    // copias en vuelo en Vulkan). Sin campo, la cabecera a ceros: nada encima.
    {
        static const std::vector<uint32_t> s_empty(16, 0u);
        const std::vector<uint32_t>& gc = (g.groundCover && !g.groundCover->empty()) ? *g.groundCover : s_empty;
        put(m_cover, m_coverCap, gc.data(), gc.size() * sizeof(uint32_t));
    }

    const GroundViewIndex gi = buildGroundViewIndex(g, f.view.camPos, plan.reachM + 2.0 * cellM + 4.0, kIdxDim);
    if (!valid(m_idxOff))   // tamaño fijo: kIdxDim² + 1
        m_idxOff = m_dev->createBuffer(RHI::BufferUsage::Storage, gi.off.size() * 4u, nullptr, RHI::BufferMemory::Dynamic);
    if (valid(m_idxOff)) m_dev->updateBuffer(m_idxOff, 0, gi.off.size() * 4u, gi.off.data());
    put(m_idxList, m_idxListCap, gi.list.data(), gi.list.size() * 4u);
    if (!valid(m_work) || !valid(m_nodes) || !valid(m_idxOff) || !valid(m_idxList) || !valid(m_cover)) return false;

    // ── EL UBO DEL FRAME ─────────────────────────────────────────────────────────────────────
    FrameUBO u{};
    const glm::dvec3 relC = g.planetCenter - f.view.camPos;
    const double kQ = 64.0;   // grueso (múltiplo de 64 m, exacto en float) + fino: la convención de terrain_node.vert
    const glm::dvec3 hi(std::round(relC.x / kQ) * kQ, std::round(relC.y / kQ) * kQ, std::round(relC.z / kQ) * kQ);
    u.center   = glm::vec4(glm::vec3(hi), (float)R);
    u.centerLo = glm::vec4(glm::vec3(relC - hi), g.seaLevelM);
    u.px       = glm::vec4(pin.px.focalPx, pin.px.widthM, pin.px.thrPx, pin.px.tallM);
    u.elem     = glm::vec4((float)perGroup, (float)(1 << level), m_cfg.baseScale, 0.0f);
    const uint32_t seed = 0x6A55u;
    float seedF; std::memcpy(&seedF, &seed, sizeof(seedF));
    u.misc     = glm::vec4(g.finestTexelM, seedF, 0.0f, m_cfg.sinkM);
    const int nCr = (int)std::min<size_t>({ g.craterC.size(), g.craterU.size(), (size_t)kMaxCraters });
    u.nodeGrid = glm::ivec4((int)Terrain::TERRAIN_NODE_TEXELS, (int)Terrain::TERRAIN_NODE_CELLS, (int)g.nodes.size(), nCr);
    u.idxGrid  = glm::ivec4(kIdxDim, kIdxDim, 0, 0);
    u.idx      = glm::dvec4(gi.x0, gi.y0, gi.cell, gi.span);
    u.radius   = glm::dvec4(R, 0.0, 0.0, 0.0);
    u.solids   = valid(f.solids) ? glm::vec4(glm::vec3(f.view.camPos - f.solidsAnchor), 1.0f) : glm::vec4(0.0f);
    for (int i = 0; i < 4; ++i) u.plane[i] = planes[i];
    const bool hasCut = valid(g.cutTex);
    u.cutSpace     = g.cutSpace;
    u.cutInfo      = glm::vec4(hasCut ? 1.0f : 0.0f, 0.0f, hasCut ? g.cutFineR : 0.0f, 0.0f);
    u.cutFineSpace = g.cutFineSpace;
    u.cutAtlas     = hasCut ? g.cutAtlas : glm::vec4(0.0f);
    for (int i = 0; i < nCr; ++i) { u.craterC[i] = g.craterC[(size_t)i]; u.craterU[i] = g.craterU[(size_t)i]; }
    m_dev->updateBuffer(m_ubo, 0, sizeof(u), &u);

    // ── UN DISPATCH POR TIPO ─────────────────────────────────────────────────────────────────
    bool any = false;
    ctx->bindPipeline(m_pipe);
    ctx->bindUniformBuffer(0, m_ubo);
    ctx->bindStorageBuffer(1, m_nodes);
    ctx->bindStorageBuffer(2, g.heights);
    ctx->bindStorageBuffer(5, m_work);
    ctx->bindStorageBuffer(6, m_idxOff);
    ctx->bindStorageBuffer(7, m_idxList);
    ctx->bindStorageBuffer(9, m_cover);
    ctx->bindStorageBuffer(10, valid(g.pads) ? g.pads : m_noPads);   // lo que hay encima del terreno
    ctx->bindStorageBuffer(11, valid(f.solids) ? f.solids : m_noPads);   // lo sólido apoyado en él
    ctx->bindTexture(15, g.baseField);
    ctx->bindTexture(16, hasCut ? g.cutTex : m_dummy2D);
    ctx->bindTexture(18, valid(g.lakeTex) ? g.lakeTex : m_dummy2D);   // el agua que hay encima: lib/inland_water.glsl
    ctx->bindTexture(19, valid(g.lakeWinTex) && valid(g.lakeWinUBO) ? g.lakeWinTex : m_dummy2D);
    ctx->bindUniformBuffer(26, valid(g.lakeWinUBO) ? g.lakeWinUBO : m_noLakeWin);
    for (size_t i = 0; i < m_kinds.size(); ++i) {
        KindGpu& kg = m_kinds[i];
        uint32_t cmd0[kCmdAll] = {};
        bool anyMesh = false;
        for (int l = 0; l < kLods; ++l) {
            cmd0[l * kCmdWords] = indexCount ? indexCount(i, l) : 0u;
            anyMesh = anyMesh || cmd0[l * kCmdWords] != 0u;
        }
        if (!anyMesh || !valid(kg.ubo) || !valid(kg.inst) || !valid(kg.cmd)) continue;
        m_dev->updateBuffer(kg.cmd, 0, sizeof(cmd0), cmd0);
        ctx->bindUniformBuffer(8, kg.ubo);
        ctx->bindStorageBuffer(3, kg.inst);
        ctx->bindStorageBuffer(4, kg.cmd);
        ctx->dispatch((uint32_t)plan.work.size(), 1, 1);
        kg.dispatched = true;
        any = true;
    }
    ctx->memoryBarrier();   // el dibujo lee instancias (vértices) y el comando (indirecto)
    return any;
}

uint32_t GroundCover::readBack(size_t i, std::vector<uint32_t>& cmdOut, std::vector<uint32_t>& instOut, uint32_t maxInst,
                               std::vector<uint32_t>* lodCounts) {
    cmdOut.clear(); instOut.clear();
    if (lodCounts) lodCounts->assign(kLods, 0u);
    if (!m_ready || i >= m_kinds.size()) return 0;
    KindGpu& kg = m_kinds[i];
    // La copia va en la cola y hay que esperarla: frame con copia + barrera + fence, y otro frame que la espera.
    auto copyAndWait = [&](RHI::BufferHandle src, RHI::BufferHandle dst, size_t bytes) {
        RHI::FenceHandle fence{};
        if (RHI::Context* c = m_dev->beginFrame()) {
            c->memoryBarrier();
            m_dev->copyBuffer(src, dst, 0, 0, bytes);
            c->memoryBarrier();
            fence = c->signalFence();
            m_dev->endFrame();
        }
        if (RHI::Context* c2 = m_dev->beginFrame()) {
            if (valid(fence)) { c2->waitFence(fence, 5000000000ull); c2->deleteFence(fence); }
            m_dev->endFrame();
        }
    };
    copyAndWait(kg.cmd, kg.readback, kCmdAll * 4u);
    std::vector<uint32_t> all;
    if (const uint32_t* rb = (const uint32_t*)m_dev->mappedData(kg.readback)) all.assign(rb, rb + kCmdAll);
    if (all.size() < kCmdAll) return 0;
    cmdOut.assign(all.begin(), all.begin() + kCmdWords);   // el del nivel 0, con las sumas de los tres
    cmdOut[1] = cmdOut[5] = 0;
    uint32_t count = 0;
    const uint32_t cap = kg.gpu.pick.z;
    RHI::OwnedBuffer tmp(m_dev->createBuffer(RHI::BufferUsage::Storage, (size_t)cap * kLods * kInstWords * 4u, nullptr, RHI::BufferMemory::Readback));
    const uint32_t* p = nullptr;
    if (valid(tmp)) { copyAndWait(kg.inst, tmp, (size_t)cap * kLods * kInstWords * 4u); p = (const uint32_t*)m_dev->mappedData(tmp); }
    for (int l = 0; l < kLods; ++l) {
        const uint32_t n = all[(size_t)l * kCmdWords + 1], wanted = all[(size_t)l * kCmdWords + 5];
        cmdOut[1] += n; cmdOut[5] += wanted; count += n;
        if (lodCounts) (*lodCounts)[(size_t)l] = n;
        const uint32_t take = std::min({ n, cap, maxInst > instOut.size() / kInstWords ? maxInst - (uint32_t)(instOut.size() / kInstWords) : 0u });
        if (p && take > 0) instOut.insert(instOut.end(), p + (size_t)l * cap * kInstWords, p + ((size_t)l * cap + take) * kInstWords);
    }
    return count;
}

} // namespace Haruka::World::Props
