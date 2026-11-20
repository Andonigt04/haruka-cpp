#include "Haruka/Core/Modules.h"   // HARUKA_MOD_FLUIDS: el solver es del módulo de fluidos
#include "Haruka/Settings/QualityBudget.h"   // la calidad como presupuesto de ms
#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/World/Water/LiquidPatch.h"
#include <cstring>
#include <atomic>

#include "Haruka/Core/Camera.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/World/Water/OpenSea.h"
#include "Haruka/World/Water/PlanetWater.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace Haruka::World::Water {

namespace {
constexpr double kHeadroomM   = 1.0;     ///< aire sobre el reposo: lo que pueden subir olas y salpicadura
constexpr double kMaxDepthM   = 1.5;     ///< agua simulada bajo el reposo, como mucho: más hondo, un fondo
                                         ///< (las olas de hasta ~3 m de largo no lo notan); medido: con
                                         ///< 2,5 m el coste se iba en la columna y el parche era de 2,6 m
constexpr int    kMaxNy       = 40;      ///< celdas en vertical como mucho (lo hondo se corta con un fondo)
/// LA PRESIÓN (18-11): MGPCG (`Renderer::GpuGridMultigrid`, multigrid como precondicionador de CG) 3 vueltas + 4 de
/// Gauss-Seidel para pulir. Medido frente a 40 de Gauss-Seidel (`ApicFluidCost`/`ApicFluidPressureResidual`, máquina libre):
/// 1,33 → 1,02 ms de presión en la franja de 37×1 m y 14,3 → 5,0 ms en una de 37×15 m (escala con el ancho); residuo medio
/// 1,4-10× menor (20× el peor mientras entra una ola larga); las olas, la rompiente y la energía, las mismas.
constexpr int    kPressureMg  = 3;
constexpr int    kPressureIt  = 4;
constexpr int    kMaxSubsteps = 2;       ///< más lento de lo que pide el frame → el agua va a cámara lenta
constexpr double kRebuildEvery = 2.0;    ///< s entre re-siembras, como mucho
/// Re-sembrar MATA las olas que hay dentro (14-11: la franja se rehacía cada 2-10 s por el ruido del lazo de ms y las
/// rompientes se cortaban a medias). Solo por el ANCHO: crecer pide de verdad holgura (coste < ½ presupuesto) y como
/// mucho cada `kWidenEvery`; encoger (pasarse de ms) sigue siendo inmediato.
constexpr double kWidenEvery = 10.0;
constexpr double kRhoAirCd    = 1.225 * 1.3e-3;   ///< ρ_aire · C_d del esfuerzo del viento sobre el agua
constexpr double kInflowBand  = 0.15;    ///< ancho de la franja del borde, en lados del parche
constexpr double kInflowSampleM = 1.0;   ///< una muestra del mar cada tanto (las columnas tienen ≥ 4 m; el mar, celdas de decímetros a metros)
constexpr double kInflowRateS = 0.1;     ///< ventana con la que se mide cómo sube y baja la cota del mar
} // namespace

bool LiquidPatch::ensureGpu() {
    if (m_gpuReady) return true;
    RHI::Device* dev = RHI::device();
    if (!dev) return false;
    if (!m_iso.init(dev, 1500000)) return false;
    const std::string base = Renderer::Shader::baseDir();
    const std::string vs = base + "shaders/iso_mesh.vert", fs = base + "shaders/water_surface.frag";
    RHI::PipelineDesc pd;
    pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
    pd.blend.enable = true;
    pd.depth.write = false;       // transparente: no tapa lo que se dibuje detrás después
    m_pipe = dev->createPipeline(pd);
    m_drawUbo = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(Renderer::IsoSurface::DrawUBO), nullptr, RHI::BufferMemory::Dynamic);
    m_tileUbo.assign(2 * kMaxTileSide + 1, {});
    for (auto& u : m_tileUbo) u = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(Renderer::IsoSurface::DrawUBO), nullptr, RHI::BufferMemory::Dynamic);
    m_gpuReady = RHI::valid(m_pipe) && RHI::valid(m_drawUbo);
    return m_gpuReady;
}

void LiquidPatch::disable() {
    if (!m_active && !m_sim) return;
    if (m_ownerPlanets) m_ownerPlanets->setWaterOwner({});
    m_owner.reset(); m_ownerPlanets = nullptr;
    m_sim.reset();
    m_active = false;
    m_cells = 0; m_msSmooth = 0.0;
}

void LiquidPatch::shutdown() {
    m_sim.reset();
    m_iso.shutdown();
    if (RHI::Device* dev = RHI::device()) {
        if (RHI::valid(m_pipe)) dev->destroy(m_pipe);
        if (RHI::valid(m_drawUbo)) dev->destroy(m_drawUbo);
        for (auto& u : m_tileUbo) if (RHI::valid(u)) dev->destroy(u);
        if (RHI::valid(m_probeBuf)) dev->destroy(m_probeBuf);
        if (RHI::valid(m_surfBuf)) dev->destroy(m_surfBuf);
        if (RHI::valid(m_edgeBuf)) dev->destroy(m_edgeBuf);
    }
    m_edgeBuf = {}; m_edgeBytes = 0;
    m_pipe = {}; m_drawUbo = {}; m_probeBuf = {}; m_probeBytes = 0; m_probeFence = {};
    m_tileUbo.clear(); m_tileN = 0;
    m_surfBuf = {}; m_surfBytes = 0; m_surfFence = {};
    m_gpuReady = m_active = false;
}

void LiquidPatch::sampleSea(const Frame& f, bool all) {
    const int n = m_nx, nzC = m_nz, s = m_inStride;
    const int nodes = (n - 1) / s + 2, nodesZ = (nzC - 1) / s + 2;
    const auto nodeAt = [&](int a) { return std::min(a * s, n - 1); };
    const auto nodeZ = [&](int b) { return std::min(b * s, nzC - 1); };
    m_inNode.resize((size_t)nodes * nodesZ);
    const auto* tp = f.planets->activeTerrestrial();
    const bool sea = tp && PlanetWater::enabled() && tp->planetWater().ready();
    const int reach = m_inBand + s;
    const auto inBand = [&](int i) { return i < reach || i > n - 1 - reach; };   // periódica de través: solo los extremos
    for (int b = 0; b < nodesZ; ++b) for (int a = 0; a < nodes; ++a) {
        const int i = nodeAt(a), k = nodeZ(b);
        if (!all && !inBand(i)) continue;
        const glm::dvec3 p = m_origin + m_axisX * ((i + 0.5) * m_dx) + m_axisZ * ((k + 0.5) * m_dx) + m_axisY * m_depthM;
        const double level = f.planets->sampleWaterLevelOutsideOwner(p);
        if (level == Planet::PlanetarySystem::kNoWater) { m_inNode[(size_t)b * nodes + a] = glm::vec3(0.0f); continue; }
        glm::dvec3 v = f.planets->sampleWaterVelocity(p);
        if (sea) {
            // LA VELOCIDAD DEL MAR ABIERTO: la parte que `sampleWaterLevel` suma a las columnas, con el mismo peso. El estado
            // da el caudal Q de la columna entera; en la superficie, Q·k/tanh(k·h) con la escala que más pesa allí.
            const Water::OpenSea::State st = tp->openSea().stateAt(p);
            if (st.valid && st.lambdaP > 0.0) {
                const double kp = 2.0 * 3.141592653589793 / st.lambdaP;
                const double h = std::max(tp->planetWater().depthAt(p), 0.1);
                double hc = 0.0;
                const double cell = tp->planetWater().cellSizeAt(p, &hc);
                v += st.Q * (Water::OpenSea::drawWeight(cell, hc, st.lambdaP) * kp / std::tanh(kp * h));
            }
        }
        m_inNode[(size_t)b * nodes + a] = glm::vec3((float)std::clamp(level - m_baseM, 0.0, (m_ny - 1) * (double)m_dx),
                                                    (float)glm::dot(v, m_axisX), (float)glm::dot(v, m_axisZ));
    }
    for (int k = 0; k < nzC; ++k) for (int i = 0; i < n; ++i) {
        if (!all && !inBand(i)) continue;
        const int a = i / s, b = k / s;
        const int i0 = nodeAt(a), i1 = nodeAt(a + 1), k0 = nodeZ(b), k1 = nodeZ(b + 1);
        const float u = i1 > i0 ? (float)(i - i0) / (float)(i1 - i0) : 0.0f, t = k1 > k0 ? (float)(k - k0) / (float)(k1 - k0) : 0.0f;
        const glm::vec3 q = glm::mix(glm::mix(m_inNode[(size_t)b * nodes + a], m_inNode[(size_t)b * nodes + a + 1], u),
                                     glm::mix(m_inNode[(size_t)(b + 1) * nodes + a], m_inNode[(size_t)(b + 1) * nodes + a + 1], u), t);
        m_inEta[(size_t)k * n + i] = q.x;
        m_inVel[(size_t)k * n + i] = glm::vec3(q.y, 0.0f, q.z);
    }
}

namespace { std::atomic<double> g_artificialWaveH{ 0.0 }; }
void LiquidPatch::requestArtificialWave(double heightM) { g_artificialWaveH.store(heightM); }

bool LiquidPatch::rebuild(const Frame& f, float dx, int nCells) {
    m_active = false;
    glm::dvec3 pc; double R = 0.0;
    if (!f.planets || !f.planets->getActivePlanet(pc, R) || R <= 0.0) return false;
    const glm::dvec3 cam(f.camera->position);
    // En el modo del cuerpo (`kBodyLeaveS`), centrado en él; si no, bajo la cámara.
    const glm::dvec3 here = m_bodyMode ? m_bodyAt : cam;
    const glm::dvec3 up = glm::normalize(here - pc);
    // El NIVEL DE REPOSO: un lago horneado bajo la cámara (su lámina, > 0), o el mar CON SU MAREA.
    // Con la cota 0 fija, en marea baja el parche era un bloque de agua 0,5 m sobre la arena seca.
    const auto s = f.planets->sampleSurface(here);
    const bool lake = s.waterType != decltype(s.waterType)::None && std::isfinite(s.waterLevelKm) && s.waterLevelKm > 0.0f;
    const double level = lake ? (double)s.waterLevelKm * 1000.0 : (double)f.planets->oceanState().seaLevelM;

    const int ny = std::clamp((int)std::ceil((kHeadroomM + kMaxDepthM) / dx), 12, kMaxNy);
    const double depth = ny * (double)dx - kHeadroomM;          // agua que cabe bajo el reposo
    const glm::dvec3 foot = pc + up * (R + level);

    // LA FRANJA: media ola de largo, para que quepa el frente que rompe; el ancho, lo que dé el presupuesto.
    const auto* tp = f.planets->activeTerrestrial();
    double lambda = 0.0;
    if (tp && PlanetWater::enabled() && tp->planetWater().ready()) {
        const Water::OpenSea::State st = tp->openSea().stateAt(foot);
        if (st.valid) lambda = st.lambdaP;
    }
    const double wantLength = lambda > 0.0 ? std::clamp(0.5 * lambda, kMinLengthM, kMaxLengthM) : kMinLengthM;
    // EL PARCHE DEL CUERPO: las mismas celdas, cuadrado y sin copias.
    const int nSq = std::clamp((int)std::lround(std::sqrt((double)nCells / ny)), 16, 400);
    const int n = m_bodyMode ? nSq : std::clamp((int)std::ceil(wantLength / dx), 16, 400);
    const int nz = m_bodyMode ? nSq : std::clamp(nCells / (n * ny), kMinWidthCells, 400);
    const double side = n * (double)dx, width = nz * (double)dx;
    // Las copias de través (ver `kMaxTileSide`): ancho total ≈ largo. El parche del cuerpo no es periódico: ninguna.
    const int tileN = m_bodyMode ? 0 : std::clamp((int)std::ceil((side / width - 1.0) * 0.5), 0, kMaxTileSide);

    // El marco: Y = vertical del sitio; X hacia donde sube el fondo (por ahí acaba rompiendo el agua), o con el viento si
    // está llano. A 400 celdas de 0,6 m la curvatura baja 2 cm en el borde: se ignora.
    const auto sampler = f.planets->terrainSampler(foot);
    if (!sampler) return false;
    const glm::dvec3 ref = std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 X0 = glm::normalize(glm::cross(ref, up)), Z0 = glm::cross(X0, up);
    const double probe = 0.5 * side;
    const glm::dvec3 slope = X0 * (sampler.heightAt(foot + X0 * probe, dx) - sampler.heightAt(foot - X0 * probe, dx))
                           + Z0 * (sampler.heightAt(foot + Z0 * probe, dx) - sampler.heightAt(foot - Z0 * probe, dx));
    const glm::dvec3 wind = glm::dvec3(f.wind) - up * glm::dot(glm::dvec3(f.wind), up);
    // ORIENTADA CON EL OLEAJE (15-11, Andoni): X hacia donde VIAJA la ola aquí (el flujo de energía medio de las columnas,
    // `m_waveFlux`). La franja es periódica de través y se dibuja repetida: solo así sus crestas (rectas de través) son las de
    // fuera; con X por la pendiente, el oleaje oblicuo (~22°) se volvía una cresta recta a destiempo (medido: rms de la
    // diferencia con el agua de fuera del tamaño de su ola). Sin oleaje medido aún: la pendiente, o el viento.
    const glm::dvec3 flux = m_waveFlux - up * glm::dot(m_waveFlux, up);
    const bool haveFlux = glm::length(flux) > kWaveFluxMin;
    const glm::dvec3 along = haveFlux ? flux : (glm::length(slope) > 2e-3 * 2.0 * probe ? slope : wind);
    const glm::dvec3 X = glm::length(along) > 1e-6 ? glm::normalize(along) : X0;
    const glm::dvec3 Z = glm::cross(X, up);
    const glm::dvec3 origin = foot - X * (side * 0.5) - Z * (width * 0.5) - up * depth;

    Physics::Fluid::ApicFluid::Config c;
    c.nx = n; c.nz = nz; c.ny = ny; c.dx = dx;
    c.dt = std::min(1.0f / 60.0f, 0.5f * dx / 3.0f);            // CFL 0,5 con ~3 m/s de agua
    c.pressureIters = kPressureIt; c.pressureMgCycles = kPressureMg;
    c.aerationShear = kWaterAerationShear; c.aerationGain = kWaterAerationGain;   // es AGUA: su espuma
    c.aerationSpray = kWaterAerationSpray; c.aerationLife = kWaterAerationLife; c.aerationSprayV = kWaterAerationSprayV;
    // LA GRAVEDAD DE LA FÍSICA (`IEnvironment`), la misma que mueve los cuerpos que flotan aquí; no un
    // 9,81 propio. El parche es pequeño: vale la del centro, y su vertical ya es `up`.
    if (f.physics) c.gravity = (float)glm::length(f.physics->gravityAt(foot));
    // Y SU ROTACIÓN (Coriolis), en los ejes del parche: x a lo largo, y arriba, z de través.
    if (f.physics) { const glm::dvec3 om = f.physics->frameRotation(); c.frameRotation = glm::vec3(glm::dot(om, X), glm::dot(om, up), glm::dot(om, Z)); }
    c.periodicZ = !m_bodyMode;   // el parche del cuerpo: abierto por los cuatro bordes (el mar entra por la banda de cada uno)
    // ATADA AL MAR EN TODA SU ZONA (`kZoneRelaxPerPeriod`): el periodo de pico, de su largo (aguas hondas; sin mar medido, el
    // de una ola del doble de la franja).
    // `HARUKA_LIQUID_ZONE=<por periodo>` para medir otra (0 = sin atar: solo el borde, como antes del 16-11).
    { static const double s_perPeriod = [] { const char* e = std::getenv("HARUKA_LIQUID_ZONE"); return e ? std::atof(e) : kZoneRelaxPerPeriod; }();
      const double lp = lambda > 0.0 ? lambda : 2.0 * side;
      c.zoneRelaxRate = (float)(s_perPeriod / std::sqrt(2.0 * 3.141592653589793 * lp / std::max((double)c.gravity, 1.0))); }
    c.fillLevel = (float)depth;
    c.bed.assign((size_t)n * nz, 0.0f);
    // Se siembra con la cota del mar de ahora, no plano: si no, cada borde entra de golpe en un agua que no es la suya.
    m_origin = origin; m_axisX = X; m_axisY = up; m_axisZ = Z;
    m_dx = dx; m_depthM = depth; m_nx = n; m_ny = ny; m_nz = nz; m_tileN = tileN;
    m_levelLoop = {}; m_levelErr = 0.0;   // franja nueva, lazo nuevo
    if (m_bodyMode) HARUKA_LOGI("Liquido", "PARCHE DEL CUERPO: la franja se reforma en %.1f x %.1f m sin copias, centrado en el cuerpo", side, width);
    HARUKA_LOGI("Liquido", "franja colocada: %.1f m de largo x %.1f m de ancho (%d x %d x %d celdas de %.2f m) · %d copias por lado de traves (zona propia %.1f m de ancho) · orientada %s (%.0f grados de la pendiente) · flujo de la ola %.1e m2/s (umbral %.0e)",
                side, width, n, ny, nz, dx, tileN, (2 * tileN + 1) * width, haveFlux ? "con el oleaje" : "por la pendiente",
                glm::length(slope) > 0.0 ? glm::degrees(std::acos(std::clamp(glm::dot(X, glm::normalize(slope - up * glm::dot(slope, up))), -1.0, 1.0))) : 0.0,
                glm::length(flux), kWaveFluxMin);
    m_baseM = level - depth;
    m_inStride = std::max(1, (int)std::lround(kInflowSampleM / dx));
    m_inBand = std::max(2, (int)std::ceil(side * kInflowBand / dx));
    m_inEta.assign((size_t)n * nz, 0.0f); m_inVel.assign((size_t)n * nz, glm::vec3(0.0f));
    sampleSea(f, true);
    c.fill = m_inEta;
    m_inEtaPrev = m_inEta; m_inPrevClock = -1.0;
    int wetColumns = 0;
    for (int k = 0; k < nz; ++k) for (int i = 0; i < n; ++i) {
        const glm::dvec3 p = origin + X * ((i + 0.5) * dx) + Z * ((k + 0.5) * dx) + up * depth;
        const double h = sampler.heightAt(p, dx) - (level - depth);   // cota del suelo sobre el fondo del parche
        const float b = (float)std::clamp(h, 0.0, ny * (double)dx);
        c.bed[(size_t)k * n + i] = b;
        if (b < c.fill[(size_t)k * n + i] - dx) ++wetColumns;
    }
    if (wetColumns == 0) { m_lastBuild = m_clock; return false; }   // aquí no hay agua: nada que simular

    if (!m_sim) m_sim = std::make_unique<Physics::Fluid::ApicFluid>();
    if (!m_sim->init(RHI::device(), c)) { m_sim.reset(); return false; }
    m_sim->setInflowColumns((float)(side * kInflowBand));
    m_bed = c.bed;
    m_cells = n * nz * ny;
    m_lastBuild = m_clock; m_acc = 0.0;
    m_active = true;
    double bedSea = 1e9, bedLand = -1e9;
    for (int i = 0; i < n; ++i) { bedSea = std::min(bedSea, (double)c.bed[(size_t)i]); bedLand = std::max(bedLand, (double)c.bed[(size_t)i]); }
    HARUKA_LOGI("Liquido", "franja %dx%dx%d celdas de %.2f m (%.1f m de largo, %.1f m de ancho, ola de pico %.1f m) · lecho de %.2f a %.2f m sobre el fondo, reposo a %.2f · %d partículas · %d columnas mojadas",
                n, ny, nz, dx, side, width, lambda, bedSea, bedLand, depth, m_sim->particleCount(), wetColumns);
    return true;
}

void LiquidPatch::prepare(RHI::Context* ctx, const Frame& f) {
    if (!ctx || !f.camera || !f.planets) return;
    if (!ensureGpu()) return;
    HARUKA_PROFILE("liquid.prepare");
    m_clock += std::min((double)f.dt, 0.1);

    // El presupuesto: `kBudgetMs` por la calidad del agua (`Settings::waterBudgetScale`); el entorno manda (medir).
    static const double budgetEnv = [] { const char* e = std::getenv("HARUKA_LIQUID_BUDGET_MS"); return e ? std::atof(e) : -1.0; }();
    const double budgetMs = budgetEnv > 0.0 ? budgetEnv : kBudgetMs * Settings::waterBudgetScale();
    // ── EL LAZO: ms de GPU del líquido entero → celdas ──────────────────────────────────────────
    // MULTIPLICATIVO y solo con medidas DEL PARCHE QUE HAY: tras re-sembrar se espera `kSettleS`
    // antes de creerse el tiempo. El `LoadController` aditivo oscilaba aquí (95² → 22² → 110² en 6 s):
    // el error llega a +180 % y su paso lineal saltaba al mínimo; y medía aún el parche anterior.
    if (RHI::Device* dev = RHI::device()) {
        double ms = 0.0;
        for (const auto& s : dev->gpuScopes())
            if (s.name == "liquid.step" || s.name == "liquid.surface" || s.name == "liquid.draw") ms += s.ms;
        if (m_active && ms > 0.0 && m_clock - m_lastBuild > kSettleS)
            m_msSmooth = (m_msSmooth <= 0.0) ? ms : m_msSmooth + (ms - m_msSmooth) * 0.1;
    }

    // ── EL TAMAÑO DE CELDA, POR PÍXELES: lo que mide una celda a la altura del ojo sobre el agua ──
    glm::dvec3 pc; double R = 0.0;
    if (!f.planets->getActivePlanet(pc, R)) return;
    const glm::dvec3 cam(f.camera->position);
    const double alt = std::max(2.0, glm::length(cam - pc) - R);
    const double radPerPx = glm::radians((double)f.camera->zoom) / std::max(1, f.viewH);
    const float dxWant = (float)std::clamp(kCellPx * alt * radPerPx, 0.12, 0.6);
    // Lo que cuesta va ~lineal con lo simulado: se escala por (presupuesto/medido)^0,7 (amortiguado).
    int cellsWant = m_cells > 0 ? m_cells : kStartCells;
    if (m_active && m_msSmooth > 0.0)
        cellsWant = (int)std::clamp(m_cells * std::pow(budgetMs / m_msSmooth, 0.7), m_cells * 0.5, m_cells * 2.0);
    cellsWant = std::clamp(cellsWant, kMinCells, kMaxCells);

    // ── HACIA DÓNDE VIAJA EL OLEAJE AQUÍ (ver `m_waveFlux`): media de η·u de las columnas bajo la cámara (con la refracción) ──
    // ⚠️ ANTES de colocar la franja (19-11): se medía solo con ella activa, y como se coloca una vez al acabar el arranque del
    // agua, el flujo valía 0 al colocarla y SIEMPRE salía "orientada por la pendiente" (logs del autotest 17/18-11). El
    // arranque (~30-40 s) ya da más que su τ.
    if (const auto* tpw = f.planets->activeTerrestrial(); tpw && PlanetWater::enabled() && tpw->planetWater().ready()) {
        glm::dvec3 pcw; double Rw = 0.0;
        if (f.planets->getActivePlanet(pcw, Rw)) {
            const glm::dvec3 upw = glm::normalize(cam - pcw);
            const double rest = (double)f.planets->oceanState().seaLevelM;
            const glm::dvec3 foot = pcw + upw * (Rw + rest);
            // η y u del MISMO solver: la cota de las COLUMNAS (sin el mar abierto ni la escalera) y su velocidad. La escalera
            // suma su relieve entero a la cota que se dibuja y NO tiene velocidad: con la cota dibujada η·u no tiene correlación
            // (19-11: 1e-6..6e-6 m²/s). Las columnas llevan la ola que avanza y se refracta hacia la costa. En calma a 1 m de
            // calado (autotest 19-11, viento 2,5 m/s) dan ~5e-7: no hay oleaje que viaje y manda la pendiente, como debe.
            const auto s = f.planets->sampleSurface(foot);
            if (s.waterType != decltype(s.waterType)::None && std::isfinite(s.waterLevelKm)) {
                const double eta = (double)s.waterLevelKm * 1000.0 - rest;   // la cota va sobre el radio del planeta
                const glm::dvec3 u0 = tpw->planetWater().velocityAt(foot);
                const glm::dvec3 u = u0 - upw * glm::dot(u0, upw);
                // Sin las MEDIAS (covarianza ⟨η'u'⟩): una sobreelevación por una corriente media no es una ola que viaja.
                const double a = std::clamp((double)f.dt / kWaveFluxTauS, 0.0, 1.0);
                m_waveEtaMean += (eta - m_waveEtaMean) * a;
                m_waveUMean += (u - m_waveUMean) * a;
                m_waveEtaU += (eta * u - m_waveEtaU) * a;
                m_waveFlux = m_waveEtaU - m_waveEtaMean * m_waveUMean;
            }
        }
    }
    // ── ¿UN CUERPO QUE NO CABE EN LA FRANJA, EN EL AGUA? (ver `kBodyLeaveS`) ──
    // El más cercano a la cámara de los que están en el agua (su centro a menos de su radio + el aire del parche de la cota del
    // agua de ahí), dentro de la zona de la franja, y demasiado ancho para ella (diámetro > ancho/3).
    const bool bodyModeWas = m_bodyMode;
    static const bool s_bodyOff = std::getenv("HARUKA_LIQUID_BODY") && std::getenv("HARUKA_LIQUID_BODY")[0] == '0';   // A/B
    if (f.physics && f.planets && !s_bodyOff) {
        glm::dvec3 pcb; double Rb = 0.0;
        f.planets->getActivePlanet(pcb, Rb);
        const double across = m_active && !m_bodyMode ? m_nz * (double)m_dx : 0.0;
        const glm::dvec3 zoneC = m_active ? m_origin + m_axisX * (0.5 * m_dx * m_nx) + m_axisZ * (0.5 * m_dx * m_nz) + m_axisY * m_depthM : cam;
        const double reach = m_active ? 0.5 * std::max(m_nx, (2 * m_tileN + 1) * m_nz) * (double)m_dx : 0.0;
        double best = 1e300; const Physics::RigidBody* found = nullptr;
        for (const auto& b : f.physics->getBodies()) {
            if (!b || b->anchored || b->radius <= 0.0) continue;
            if (!m_bodyMode && 2.0 * b->radius <= across / 3.0) continue;   // cabe: la franja lo lleva
            const glm::dvec3 upb = glm::normalize(b->position - pcb);
            const glm::dvec3 d = b->position - zoneC;
            if (glm::length(d - upb * glm::dot(d, upb)) > std::max(reach, b->radius)) continue;
            const double lvl = f.planets->sampleWaterLevelOutsideOwner(b->position);
            if (!std::isfinite(lvl) || lvl == Planet::PlanetarySystem::kNoWater) continue;
            const double above = glm::length(b->position - pcb) - Rb - lvl;
            if (above > b->radius + kHeadroomM || above < -kMaxDepthM - b->radius) continue;
            const double dc = glm::length(b->position - cam);
            if (dc < best) { best = dc; found = b.get(); }
        }
        if (found) { m_bodySeen = m_clock; m_bodyAtNow = found->position; if (!m_bodyMode) { m_bodyMode = true; m_bodyAt = found->position; } }
        else if (m_bodyMode && m_clock - m_bodySeen > kBodyLeaveS) m_bodyMode = false;
    }
    // ¿Recolocar? Lejos del centro, o el tamaño que se pide difiere bastante del que hay.
    bool want = !m_active || m_bodyMode != bodyModeWas;
    if (m_active && m_bodyMode && m_bodyMode == bodyModeWas) {
        // El parche del cuerpo se recoloca si el cuerpo se aleja (no la cámara).
        const glm::dvec3 center = m_origin + m_axisX * (0.5 * m_dx * m_nx) + m_axisZ * (0.5 * m_dx * m_nz) + m_axisY * m_depthM;
        const glm::dvec3 d = m_bodyAtNow - center;
        if (glm::length(d - m_axisY * glm::dot(d, m_axisY)) > kBodyRecentre * m_dx * m_nx) { want = true; m_bodyAt = m_bodyAtNow; }
    }
    if (m_active && !m_bodyMode && !want) {
        const glm::dvec3 center = m_origin + m_axisX * (0.5 * m_dx * m_nx) + m_axisZ * (0.5 * m_dx * m_nz) + m_axisY * m_depthM;
        const glm::dvec3 d = cam - center;
        const double horiz = glm::length(d - m_axisY * glm::dot(d, m_axisY));
        // La franja no tiene que contener a la cámara: se mira desde fuera. Se recoloca al irse más de medio largo.
        const double side = m_dx * m_nx;
        want = horiz > 0.5 * side
            || std::abs(dxWant - m_dx) > 0.25f * m_dx
            || (cellsWant > m_cells * 1.6 && m_clock - m_lastBuild > kWidenEvery)   // crecer: holgura de verdad, sin prisa
            || (cellsWant < m_cells * 0.8 && m_nz > kMinWidthCells);              // encoger: en cuanto se pasa (si puede)
        // ⚠️ "SI PUEDE" (15-11): en el ancho mínimo el lazo seguía pidiendo menos y la franja se RE-SEMBRABA igual, del mismo
        // tamaño, cada `kRebuildEvery` (30 veces en 11 min): cada siembra la deja en reposo y mataba toda ola antes de
        // romper (0 rizos con olas de 0,6 m). En el mínimo se queda como está, aunque cueste algo más del presupuesto.
    }
    // NO DURANTE EL ARRANQUE DEL AGUA (`TerrestrialPlanet::waterAtPace`): el mar de aquí aún llega a ×40 y la franja, a tiempo
    // real, lo recibía como un escalón (17-11, `autotest_burbujas`: +0,28 m de nivel y ~60 columnas de espuma a los ~35 s).
    // Se siembra cuando el agua está al día; si ya había una, se quita (y se re-siembra entonces, del mar ya llegado).
    if (const auto* tp = f.planets->activeTerrestrial(); tp && !tp->waterAtPace()) { if (m_active || m_sim) disable(); return; }
    if (want && m_clock - m_lastBuild > kRebuildEvery) { if (rebuild(f, dxWant, cellsWant)) m_msSmooth = 0.0; }
    if (!m_active) return;

    // ── LO QUE LO EMPUJA ──
    const auto& cfg = m_sim->config();
    const glm::dvec3 w(f.wind);
    const glm::dvec2 U(glm::dot(w, m_axisX), glm::dot(w, m_axisZ));
    const glm::vec2 windAccel = glm::vec2(kRhoAirCd * glm::length(U) * U / (1000.0 * cfg.dx));
    std::vector<Physics::Fluid::ApicFluid::Sphere> spheres;
    if (f.physics) {
        const double side = cfg.nx * (double)cfg.dx, across = cfg.nz * (double)cfg.dx, height = cfg.ny * (double)cfg.dx;
        for (const auto& b : f.physics->getBodies()) {
            if (!b || b->anchored || b->radius <= 0.0) continue;
            const glm::dvec3 rel = b->position - m_origin;
            const glm::dvec3 l(glm::dot(rel, m_axisX), glm::dot(rel, m_axisY), glm::dot(rel, m_axisZ));
            const double r = b->radius;
            if (l.x < -r || l.z < -r || l.x > side + r || l.z > across + r || l.y < -r || l.y > height + r) continue;
            // ⚠️ SOLO LO QUE CABE DE TRAVÉS (15-11): la franja es periódica y se dibuja repetida (`kMaxTileSide`), así que un
            // cuerpo es un cuerpo en CADA copia, y uno casi tan ancho como ella (el jugador, ~1 m, en una franja de 1-1,3 m a
            // 5 ms) la tapona: el agua salía en un chorro por los lados, una lámina vertical a todo lo largo ("cortes en
            // rectángulos verticales"). Un cuerpo empuja si su diámetro es como mucho un tercio del ancho.
            if (2.0 * r > across / 3.0) continue;
            spheres.push_back({ glm::vec3(l), (float)r,
                                glm::vec3((float)glm::dot(b->velocity, m_axisX), (float)glm::dot(b->velocity, m_axisY),
                                          (float)glm::dot(b->velocity, m_axisZ)) });
            if ((int)spheres.size() >= Physics::Fluid::ApicFluid::kMaxSpheres) break;
        }
    }
    m_sim->setAerationActive(m_clock - m_lastBuild > kAerationSettleS);
    m_sim->setForcing(windAccel, spheres);
    m_probeSpheres.clear();
    for (const auto& sp : spheres) m_probeSpheres.push_back(glm::vec4(sp.center, sp.radius));
    // EL NIVEL MEDIO EN LAZO CERRADO (`ApicFluid::LevelLoop`, el mismo de `ApicFluidMatchesSea`): el líquido se comprime
    // despacio y su superficie bajaba ~0,1 m/min ("el rectángulo que se hunde"). Error = su nivel medio (lo de dentro, sin las
    // bandas de los extremos) − el del mar que entra por su extremo de mar.
    if (m_owner && m_owner->eta.size() == (size_t)m_nx * m_nz && m_inEta.size() == (size_t)m_nx * m_nz && m_bed.size() == (size_t)m_nx * m_nz) {
        double sIn = 0.0, sSea = 0.0; int nIn = 0, nSea = 0;
        for (int k = 0; k < m_nz; ++k) for (int i = 0; i < m_nx; ++i) {
            const size_t c = (size_t)k * m_nx + i;
            if (i < m_inBand) { if (m_inEta[c] > m_bed[c]) { sSea += m_inEta[c]; ++nSea; } }
            else if (i < m_nx - m_inBand && m_owner->eta[c] > m_bed[c]) { sIn += m_owner->eta[c]; ++nIn; }
        }
        if (nIn > 0 && nSea > 0) {
            m_levelErr = sIn / nIn - sSea / nSea;
            m_levelLoop.drive(*m_sim, m_levelErr, std::min((double)f.dt, 0.1));   // compresión y masa
        }
    }
    // EL MAR, POR EL BORDE. Su vertical en la superficie sale de cómo cambia su cota, en una ventana de `kInflowRateS`:
    // la cota del mar llega a saltos (su lectura de la GPU), y entre dos frames un salto de 1 cm serían metros por segundo.
    { HARUKA_PROFILE("liquid.inflow");
      sampleSea(f, true);   // TODA la zona: la franja está atada al mar en toda ella (`kZoneRelaxPerPeriod`)
      if (m_inPrevClock < 0.0) m_inPrevClock = m_clock;
      const double since = m_clock - m_inPrevClock;
      if (since >= kInflowRateS) {
          m_inRate.resize(m_inEta.size());
          for (size_t c = 0; c < m_inEta.size(); ++c) m_inRate[c] = (m_inEta[c] - m_inEtaPrev[c]) / (float)since;
          m_inEtaPrev = m_inEta; m_inPrevClock = m_clock;
      }
      if (m_inRate.size() == m_inEta.size())
          for (size_t c = 0; c < m_inEta.size(); ++c) m_inVel[c].y = m_inRate[c];
      // LA OLA ARTIFICIAL (prueba, ver `requestArtificialWave`): la solitaria del banco por el extremo de MAR (el de lecho
      // más bajo), uniforme de través (es periódica). Se suma a lo que llega del mar; se apaga sola cuando ha entrado.
      if (const double req = g_artificialWaveH.exchange(0.0); req > 0.0) {
          m_waveH = req; m_waveT0 = m_clock;
          HARUKA_LOGI("Liquido", "OLA ARTIFICIAL de %.2f m por el extremo de mar (t = %.1f s)", req, m_clock);
      }
      if (m_waveH > 0.0 && m_bed.size() == m_inEta.size()) {
          const int n = m_nx;
          double b0 = 0.0, b1 = 0.0;
          for (int k = 0; k < m_nz; ++k) { b0 += m_bed[(size_t)k * n]; b1 += m_bed[(size_t)k * n + n - 1]; }
          const bool seaAt0 = b0 <= b1;                                   // el extremo hondo es el del mar
          const int iEdge = seaAt0 ? 0 : n - 1;
          double hs = 0.0;
          for (int k = 0; k < m_nz; ++k) hs += m_inEta[(size_t)k * n + iEdge] - m_bed[(size_t)k * n + iEdge];
          const double h = std::max(hs / m_nz, 0.2), H = m_waveH, g = 9.81;
          const double kap = std::sqrt(3.0 * H / (4.0 * h * h * h)), cel = std::sqrt(g * (h + H));
          const double x0 = -4.0 / kap, t = m_clock - m_waveT0;
          const int reach = m_inBand + m_inStride;
          for (int q = 0; q < reach && q < n; ++q) {
              const int i = seaAt0 ? q : n - 1 - q;
              const double x = (q + 0.5) * m_dx, xi = kap * (x - x0 - cel * t);
              const double sech = 1.0 / std::cosh(xi), e = H * sech * sech;
              const double u = cel * e / (h + e) * (seaAt0 ? 1.0 : -1.0);   // Boussinesq, hacia tierra
              const double w = 2.0 * kap * cel * e * std::tanh(xi);
              for (int k = 0; k < m_nz; ++k) {
                  const size_t c = (size_t)k * n + i;
                  m_inEta[c] += (float)e; m_inVel[c].x += (float)u; m_inVel[c].y += (float)w;
              }
          }
          if (kap * (reach * m_dx - x0 - cel * t) < -8.0) { m_waveH = 0.0; HARUKA_LOGI("Liquido", "ola artificial: ha entrado entera (t = %.1f s)", m_clock); }
      }
      m_sim->updateInflowColumns(m_inEta, m_inVel); }

    // ── EL PASO: tiempo real, con tope (si no da, cámara lenta en vez de hundir el frame) ──
    m_acc += std::min((double)f.dt, 0.1);
    int steps = (int)std::floor(m_acc / cfg.dt);
    if (steps > kMaxSubsteps) { steps = kMaxSubsteps; m_acc = 0.0; }
    else m_acc -= steps * (double)cfg.dt;
    { HARUKA_GPU_SCOPE("liquid.step"); if (steps > 0) m_sim->step(ctx, steps); }
    { HARUKA_GPU_SCOPE("liquid.surface");
      m_sim->buildField(ctx);
      Renderer::IsoSurface::Grid g;
      g.nodes = m_sim->fieldDims(); g.periodicZ = cfg.periodicZ; g.cell = cfg.dx; g.iso = 0.5f;
      g.openSides = true;   // el agua sigue fuera del parche: sin paredes de superficie en x/z
      g.attributeOffset = m_sim->aerationOffset();   // la espuma: la aireación del líquido, al material
      m_iso.extract(ctx, m_sim->field(), g); }
    probeCurl(ctx);
    publishOwner(ctx, f);
    { HARUKA_PROFILE("liquid.edge");
      const auto e0 = std::chrono::steady_clock::now();
      updateEdgeGrid(f);
      const double ms = 1e3 * std::chrono::duration<double>(std::chrono::steady_clock::now() - e0).count();
      m_edgeMs = m_edgeMs <= 0.0 ? ms : m_edgeMs + (ms - m_edgeMs) * 0.05; }
    // ¿CASA CON EL MAR DE FUERA? (15-11, el "test de lo esperado" en el juego): cada 5 s, en una malla de 8×8 puntos de su
    // zona, la cota de la franja (la que se nada) frente a la de las columnas ahí. Lo esperado: diferencia media ~0 y rms
    // del orden de lo que la franja añade (la rotura), no del tamaño de la ola (eso es el rectángulo que baja y la línea).
    if (m_owner && !m_owner->eta.empty() && m_clock - m_matchLog > 5.0) {
        m_matchLog = m_clock;
        const double width = m_nz * (double)m_dx, length = m_nx * (double)m_dx;
        double sum = 0.0, sum2 = 0.0, mx = 0.0, so2 = 0.0; int n = 0;
        double rowZ[8] = {}, rowX[8] = {}; int nZ[8] = {}, nX[8] = {};
        double sOwn = 0.0, sOut = 0.0, sOwn2 = 0.0, sOut2 = 0.0, sOO = 0.0;   // ¿LLEVA la ola, y A SU HORA? (rms propia, correlación)   // el error por fila de TRAVÉS (b) y a LO LARGO (a)
        for (int a = 0; a < 8; ++a) for (int b = 0; b < 8; ++b) {
            const double lx = (a + 0.5) / 8.0 * length, lz = -m_tileN * width + (b + 0.5) / 8.0 * (2 * m_tileN + 1) * width;
            const glm::dvec3 p = m_origin + m_axisY * m_depthM + m_axisX * lx + m_axisZ * lz;
            const double own = f.planets->sampleWaterLevel(p), out = f.planets->sampleWaterLevelOutsideOwner(p);
            if (!std::isfinite(own) || !std::isfinite(out) || out == Planet::PlanetarySystem::kNoWater || own == Planet::PlanetarySystem::kNoWater) continue;
            const double d = own - out;
            sum += d; sum2 += d * d; mx = std::max(mx, std::abs(d)); ++n;
            rowZ[b] += d * d; ++nZ[b]; rowX[a] += d * d; ++nX[a];
            sOwn += own; sOut += out; sOwn2 += own * own; sOut2 += out * out; sOO += own * out;
            so2 += (out - (m_baseM + m_depthM)) * (out - (m_baseM + m_depthM));
        }
        char bub[256] = "";
        if (m_bubN > 0)
            std::snprintf(bub, sizeof(bub), " · burbujas dibujadas max %d media %.1f (%d lecturas) · espuma visible max %d media %.1f de %d columnas (aireacion max %.2f) · columnas secas max %d media %.1f",
                          m_bubMax, m_bubSum / m_bubN, m_bubN, m_foamMax, m_foamSum / m_bubN, m_nx * m_nz, m_aerMax, m_dryMax, m_drySum / m_bubN);
        m_whereLogged = 0;
        m_bubMax = m_foamMax = m_dryMax = 0; m_bubSum = m_foamSum = m_drySum = 0.0; m_bubN = 0; m_aerMax = 0.0f;
        if (n > 0)
            HARUKA_LOGI("Liquido", "casa con el mar de fuera (%d puntos de su zona): diferencia media %+.3f m · rms %.3f m · max %.3f m · ola de fuera rms %.3f m · lazo del nivel: error %+.3f m, ganancia %.4f%s",
                        n, sum / n, std::sqrt(sum2 / n), mx, std::sqrt(so2 / n), m_levelErr, m_sim->config().densityGain, bub);
        // ¿DÓNDE NO CASA? (17-11, Andoni: "0,3-0,5 m entre agua fina y gruesa"). Si crece hacia los lados de través, son las
        // copias de través (crestas rectas frente a un mar oblicuo); si hacia un extremo a lo largo, la entrada o el fondo falso.
        if (n > 0) {
            char bz[160] = "", bx[160] = "";
            for (int q = 0; q < 8; ++q) {
                std::snprintf(bz + std::strlen(bz), sizeof(bz) - std::strlen(bz), " %.2f", nZ[q] ? std::sqrt(rowZ[q] / nZ[q]) : 0.0);
                std::snprintf(bx + std::strlen(bx), sizeof(bx) - std::strlen(bx), " %.2f", nX[q] ? std::sqrt(rowX[q] / nX[q]) : 0.0);
            }
            const double mo = sOwn / n, mu = sOut / n;
            const double vo = std::max(sOwn2 / n - mo * mo, 0.0), vu = std::max(sOut2 / n - mu * mu, 0.0), cov = sOO / n - mo * mu;
            HARUKA_LOGI("Liquido", "no casa, rms por fila (m): de traves (lado a lado, %d copias por lado)%s · a lo largo (mar -> tierra)%s"
                        " · ola PROPIA rms %.3f m frente a la de fuera %.3f m (sin el nivel medio) · correlacion %.2f",
                        m_tileN, bz, bx, std::sqrt(vo), std::sqrt(vu), (vo > 0.0 && vu > 0.0) ? cov / std::sqrt(vo * vu) : 0.0);
        }
    }

    if (m_clock - m_lastLog > 5.0 && Core::diagLogs()) {
        m_lastLog = m_clock;
        const int64_t verts = m_iso.pollCount(ctx);
        float etaLo = 1e9f, etaHi = -1e9f, velHi = 0.0f, riseHi = 0.0f;
        for (int k = 0; k < m_nz; ++k) for (int i = 0; i < m_nx; ++i) {
            if (i != 0 && i != m_nx - 1) continue;   // el mar en los extremos de la franja
            const size_t q = (size_t)k * m_nx + i;
            if (m_inEta[q] <= 0.0f) continue;
            etaLo = std::min(etaLo, m_inEta[q]); etaHi = std::max(etaHi, m_inEta[q]);
            velHi = std::max(velHi, glm::length(glm::vec2(m_inVel[q].x, m_inVel[q].z))); riseHi = std::max(riseHi, std::abs(m_inVel[q].y));
        }
        if (const auto* tp = f.planets->activeTerrestrial()) {
            const glm::dvec3 q = m_origin + m_axisX * (0.5 * m_dx) + m_axisZ * (0.5 * m_nz * m_dx) + m_axisY * m_depthM;
            HARUKA_LOGDIAG("Liquido", "velocidad en el extremo de mar: consulta del planeta %.3f m/s · columnas %.3f m/s · fondo %.2f m",
                           glm::length(f.planets->sampleWaterVelocity(q)), glm::length(tp->planetWater().velocityAt(q)), tp->planetWater().depthAt(q));
        }
        HARUKA_LOGDIAG("Liquido", "el mar en el borde: cota %+.2f..%+.2f m sobre el reposo · horizontal %.2f m/s, vertical %.2f m/s como mucho · una muestra cada %d columnas",
                       etaLo - m_depthM, etaHi - m_depthM, velHi, riseHi, m_inStride);
        HARUKA_LOGDIAG("Liquido", "%.2f ms GPU (media, presupuesto %.1f) · celda %.2f m · %d celdas · %d partículas · %d esferas · %d pasos · superficie %lld vértices (de una lectura anterior) · borde con lo de fuera %.3f ms CPU (%dx%d)",
                       m_msSmooth, kBudgetMs, m_dx, m_cells, m_sim->particleCount(), (int)spheres.size(), steps, (long long)verts, m_edgeMs, m_edgeNx, m_edgeNz);
    }
}

void LiquidPatch::publishOwner(RHI::Context* ctx, const Frame& f) {
    RHI::Device* dev = RHI::device();
    const glm::dvec3 origin = m_origin + m_axisY * m_depthM;
    // Con las copias de través, la zona propia empieza `m_tileN` anchos antes (ver `kMaxTileSide`).
    const double width = m_nz * (double)m_dx;
    const glm::dvec3 ownOrigin = origin - m_axisZ * (m_tileN * width);
    if (!m_owner || m_owner->nx != m_nx || m_owner->nz != m_nz || m_owner->origin != ownOrigin) {
        // Franja nueva: su zona es suya desde ya; hasta la primera lectura, la cota de siempre (`level` da NaN).
        m_owner = std::make_shared<OwnerState>();
        m_owner->nx = m_nx; m_owner->nz = m_nz; m_owner->dx = m_dx; m_owner->baseM = m_baseM;
        m_owner->origin = ownOrigin; m_owner->axisX = m_axisX; m_owner->axisZ = m_axisZ;
        Planet::PlanetarySystem::WaterOwner o;
        o.origin = ownOrigin; o.axisX = m_axisX; o.axisZ = m_axisZ;
        o.lengthX = m_nx * (double)m_dx; o.lengthZ = (2 * m_tileN + 1) * width;
        m_owner->lengthX = o.lengthX; m_owner->lengthZ = o.lengthZ; m_owner->planets = f.planets;
        o.level = [s = m_owner](const glm::dvec3& p) {
            if (s->eta.empty()) return std::numeric_limits<double>::quiet_NaN();
            const glm::dvec3 d = p - s->origin;
            const int i = std::clamp((int)(glm::dot(d, s->axisX) / s->dx), 0, s->nx - 1);
            // De través, con el módulo del ancho: la franja es periódica y se dibuja repetida (`kMaxTileSide`).
            const int kz = (int)std::floor(glm::dot(d, s->axisZ) / s->dx);
            const int k = ((kz % s->nz) + s->nz) % s->nz;
            const double own = s->baseM + (double)s->eta[(size_t)k * s->nx + i];
            // EL BORDE SUAVE (`kEdgeFadeM`): junto al borde de la zona, fundida con la cota de fuera (la del dibujo es la misma idea).
            const double ex = glm::dot(d, s->axisX), ez = glm::dot(d, s->axisZ);
            const double dEdge = std::min(std::min(ex, s->lengthX - ex), std::min(ez, s->lengthZ - ez));
            if (dEdge >= kEdgeFadeM || !s->planets) return own;
            const double out = s->planets->sampleWaterLevelOutsideOwner(p);
            if (!std::isfinite(out) || out == Planet::PlanetarySystem::kNoWater) return own;
            const double t = std::clamp(dEdge / kEdgeFadeM, 0.0, 1.0), b = t * t * (3.0 - 2.0 * t);
            return out + (own - out) * b;
        };
        f.planets->setWaterOwner(o);
        m_ownerPlanets = f.planets;
    }
    const size_t bytes = (size_t)m_nx * m_nz * sizeof(float);
    if (RHI::valid(m_surfFence)) {
        if (!ctx->waitFence(m_surfFence, 0)) return;
        ctx->deleteFence(m_surfFence); m_surfFence = {};
        if (m_surfBytes == bytes)
            if (const float* e = (const float*)dev->mappedData(m_surfBuf)) m_owner->eta.assign(e, e + (size_t)m_nx * m_nz);
    }
    if (bytes != m_surfBytes) {
        if (RHI::valid(m_surfBuf)) dev->destroy(m_surfBuf);
        m_surfBuf = dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
        m_surfBytes = bytes;
    }
    ctx->memoryBarrier();
    ctx->copyBuffer(m_sim->surface(), m_surfBuf, 0, 0, bytes);
    ctx->memoryBarrier();
    m_surfFence = ctx->signalFence();
}

void LiquidPatch::probeCurl(RHI::Context* ctx) {
    static const char* s_dir = std::getenv("HARUKA_LIQUID_PROBE");
    static const bool s_bub = std::getenv("HARUKA_LIQUID_BUBBLES") != nullptr;
    static const int  s_bubWhere = s_bub ? std::atoi(std::getenv("HARUKA_LIQUID_BUBBLES")) : 0;
    if (!s_dir && !s_bub) return;
    RHI::Device* dev = RHI::device();
    if (RHI::valid(m_probeFence)) {
        if (!ctx->waitFence(m_probeFence, 0)) return;
        ctx->deleteFence(m_probeFence); m_probeFence = {};
        const float* field = (const float*)dev->mappedData(m_probeBuf);
        if (!field) return;
        // El tubo, igual que en el banco: en una columna, aire (≥ 2 celdas) con agua (≥ 2 celdas) encima y agua debajo.
        const glm::ivec3 d = m_probeDims;
        const auto wet = [&](int i, int j, int k) { return field[((size_t)k * d.y + j) * d.x + i] > 0.5f; };
        // BURBUJAS DIBUJADAS: nodo seco con agua ≥ 2 nodos más arriba en su columna (como `countDrawnBubbles` en los tests),
        // salvo los nodos dentro del lecho y el primero sobre él (el campo no es agua dentro de lo sólido).
        if (s_bub && (d.z == m_nz || d.z == m_nz + 1) && (d.x == m_nx || d.x == m_nx + 1) && m_bed.size() == (size_t)m_nx * m_nz) {   // + 1: el parche del cuerpo (no periódico)
            const float* aer = field + (size_t)d.x * d.y * d.z;   // [presencia | aireación], ver `ApicFluid::aerationOffset`
            int n = 0, foam = 0, dry = 0;
            for (int k = 0; k < m_nz; ++k) for (int i = 0; i < d.x; ++i) {
                const float bed = std::max(m_bed[(size_t)k * m_nx + std::min(i, m_nx - 1)], m_bed[(size_t)k * m_nx + std::max(i - 1, 0)]);
                const int jBed = (int)std::ceil(bed / m_dx) + 1;
                int top = -1;
                for (int j = d.y - 1; j >= 0; --j) if (wet(i, j, k)) { top = j; break; }
                // DÓNDE (`HARUKA_LIQUID_BUBBLES=2`): las 4 primeras de cada ventana, con el cuerpo más cercano (de través,
                // periódico) — para saber si salen junto al jugador, en un borde o al re-sembrar.
                auto where = [&](const char* what, int j) {
                    if (s_bubWhere < 2 || m_whereLogged >= 4) return;
                    ++m_whereLogged;
                    const glm::vec3 p(i * (float)m_dx, j * (float)m_dx, k * (float)m_dx);
                    float best = 1e9f;
                    for (const auto& sp : m_probeSpheres) {
                        glm::vec3 dd = p - glm::vec3(sp); const float W = m_nz * (float)m_dx;
                        dd.z -= W * std::round(dd.z / W);
                        best = std::min(best, glm::length(dd) - sp.w);
                    }
                    HARUKA_LOGI("Liquido", "%s en i %d/%d j %d k %d/%d · lecho j %d · cima j %d · cuerpo mas cercano a %.2f m (%zu cuerpos) · %.1f s tras sembrar",
                                what, i, d.x, j, k, d.z, jBed, top, best, m_probeSpheres.size(), m_clock - m_lastBuild);
                };
                // Ni dentro de un CUERPO (el parche del cuerpo: el interior del jugador sumergido no es aire bajo el agua).
                auto inBody = [&](int j) {
                    const glm::vec3 p(i * (float)m_dx, j * (float)m_dx, k * (float)m_dx);
                    for (const auto& sp : m_probeSpheres) if (glm::length(p - glm::vec3(sp)) < sp.w + m_dx) return true;
                    return false;
                };
                for (int j = std::max(jBed, 1); j + 2 <= top; ++j) if (!wet(i, j, k) && !inBody(j)) { ++n; where("burbuja", j); }
                if (top < jBed) { ++dry; where("columna seca", top); continue; }
                // La aireación que lleva la superficie: la del nodo de agua más alto y el de encima (el vértice cae entre ellos).
                const size_t q = ((size_t)k * d.y + top) * d.x + i;
                const float a = std::max(aer[q], top + 1 < d.y ? aer[q + d.x] : 0.0f);
                m_aerMax = std::max(m_aerMax, a);
                if (a >= 0.3f) ++foam;
            }
            m_bubMax = std::max(m_bubMax, n); m_bubSum += n; ++m_bubN;
            m_foamMax = std::max(m_foamMax, foam); m_foamSum += foam;
            m_dryMax = std::max(m_dryMax, dry); m_drySum += dry;
        }
        if (s_dir) {
            int bestRun = 0, bestI = 0, bestK = 0;
            for (int k = 0; k < d.z; ++k) {
                int run = 0;
                for (int i = 0; i < d.x; ++i) {
                    bool pocket = false;
                    int j = 0;
                    while (j < d.y && !wet(i, j, k)) ++j;
                    while (j < d.y && wet(i, j, k)) ++j;
                    int air = 0; while (j < d.y && !wet(i, j, k)) { ++j; ++air; }
                    int over = 0; while (j < d.y && wet(i, j, k)) { ++j; ++over; }
                    pocket = air >= 2 && over >= 2;
                    run = pocket ? run + 1 : 0;
                    if (run > bestRun) { bestRun = run; bestI = i; bestK = k; }
                }
            }
            const double len = bestRun * (double)m_dx;
            if (bestRun >= 3) {
                HARUKA_LOGI("Liquido", "RIZO: bolsillo de aire de %.2f m en x = %.2f m de la franja, t = %.1f s", len, bestI * (double)m_dx, m_clock);
            }
            if (bestRun >= 3 && len > m_probeBest) {
                m_probeBest = len;
                const std::string path = std::string(s_dir) + "/rizo_" + std::to_string(m_probeShot++) + ".pgm";
                if (FILE* fp = std::fopen(path.c_str(), "wb")) {
                    std::fprintf(fp, "P5 %d %d 255\n", d.x, d.y);
                    for (int j = d.y - 1; j >= 0; --j) for (int i = 0; i < d.x; ++i) std::fputc(wet(i, j, bestK) ? 255 : 0, fp);
                    std::fclose(fp);
                }
            }
        }
    }
    if (m_clock - m_probeLast < 0.1) return;
    m_probeLast = m_clock;
    const glm::ivec3 d = m_sim->fieldDims();
    const size_t bytes = (s_bub ? 2 : 1) * (size_t)d.x * d.y * d.z * sizeof(float);   // con la aireación detrás
    if (bytes != m_probeBytes) {
        if (RHI::valid(m_probeBuf)) dev->destroy(m_probeBuf);
        m_probeBuf = dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
        m_probeBytes = bytes;
    }
    m_probeDims = d;
    ctx->memoryBarrier();
    ctx->copyBuffer(m_sim->field(), m_probeBuf, 0, 0, bytes);
    ctx->memoryBarrier();
    m_probeFence = ctx->signalFence();
}

void LiquidPatch::updateEdgeGrid(const Frame& f) {
    RHI::Device* dev = RHI::device();
    if (!dev || !f.planets) return;
    const double width = m_nz * (double)m_dx, length = m_nx * (double)m_dx, zLen = (2 * m_tileN + 1) * width;
    const int gx = std::max(2, (int)std::ceil(length / kEdgeGridM) + 1), gz = std::max(2, (int)std::ceil(zLen / kEdgeGridM) + 1);
    const double sx = kEdgeGridM, sz = kEdgeGridM;   // UN paso en los dos ejes (el del dibujo); la rejilla cubre la zona y algo más
    if (gx != m_edgeNx || gz != m_edgeNz) { m_edgeNx = gx; m_edgeNz = gz; m_edgeH.assign((size_t)gx * gz, (float)m_depthM); }
    // Solo la banda del perímetro (`kEdgeFadeM` y un paso): dentro, el dibujo no mira la rejilla (el fundido vale 1).
    const double band = kEdgeFadeM + std::max(sx, sz);
    const glm::dvec3 base = m_origin + m_axisY * m_depthM - m_axisZ * (m_tileN * width);
    for (int b = 0; b < gz; ++b) for (int a = 0; a < gx; ++a) {
        const double x = a * sx, z = b * sz;
        if (std::min(std::min(x, std::abs(length - x)), std::min(z, std::abs(zLen - z))) > band) continue;
        const double out = f.planets->sampleWaterLevelOutsideOwner(base + m_axisX * x + m_axisZ * z);
        m_edgeH[(size_t)b * gx + a] = (std::isfinite(out) && out != Planet::PlanetarySystem::kNoWater) ? (float)(out - m_baseM) : (float)m_depthM;
    }
    const size_t bytes = m_edgeH.size() * sizeof(float);
    if (bytes != m_edgeBytes) {
        if (RHI::valid(m_edgeBuf)) dev->destroy(m_edgeBuf);
        m_edgeBuf = dev->createBuffer(RHI::BufferUsage::Storage, bytes, m_edgeH.data(), RHI::BufferMemory::Dynamic);
        m_edgeBytes = bytes;
    } else dev->updateBuffer(m_edgeBuf, 0, bytes, m_edgeH.data());
}

void LiquidPatch::draw(RHI::Context* ctx, const Frame& f) {
    if (!ctx || !m_active || !f.camera) return;
    HARUKA_PROFILE("liquid.draw"); HARUKA_GPU_SCOPE("liquid.draw");
    RHI::Device* dev = RHI::device();
    if (!dev) return;
    const glm::dvec3 cam(f.camera->position);
    Renderer::IsoSurface::DrawUBO u;
    const glm::mat4 view = f.camera->getViewMatrix();
    u.viewProj = f.camera->getProjectionMatrix(f.aspect) * glm::mat4(glm::mat3(view));
    u.originEye = glm::vec4(glm::vec3(m_origin - cam), 0.0f);
    u.axisX = glm::vec4(glm::vec3(m_axisX), 0.0f);
    u.axisY = glm::vec4(glm::vec3(m_axisY), 0.0f);
    u.axisZ = glm::vec4(glm::vec3(m_axisZ), 0.0f);
    static const bool s_debug = std::getenv("HARUKA_LIQUID_DEBUG") != nullptr;
    u.misc = glm::vec4((float)m_depthM, s_debug ? 1.0f : 0.0f, 0.0f, 0.0f);
    // LA FRANJA Y SUS COPIAS DE TRAVÉS (ver `kMaxTileSide`): la misma malla, desplazada un ancho cada vez. Las que quedan
    // enteras detrás de la cámara no se dibujan (su zona sigue siendo suya; ahí no mira nadie).
    const double width = m_nz * (double)m_dx, length = m_nx * (double)m_dx;
    const glm::dvec3 front(f.camera->getFront());
    const double radius = 0.5 * std::sqrt(width * width + length * length) + m_depthM;
    const int nUbo = (int)m_tileUbo.size();
    for (int t = -m_tileN; t <= m_tileN; ++t) {
        const glm::dvec3 off = m_axisZ * (t * width);
        const glm::dvec3 centre = m_origin + off + m_axisX * (0.5 * length) + m_axisZ * (0.5 * width) - cam;
        if (t != 0 && glm::dot(centre, front) < -radius) continue;
        const int slot = t + m_tileN;
        const RHI::BufferHandle ubo = (t == 0 || slot >= nUbo) ? m_drawUbo : m_tileUbo[(size_t)slot];
        if (t != 0 && slot >= nUbo) continue;
        u.originEye = glm::vec4(glm::vec3(m_origin + off - cam), 0.0f);
        // El borde suave, medido en la zona propia entera (en los ejes de ESTA copia).
        u.edge = glm::vec4((float)kEdgeFadeM, (float)m_depthM, 0.0f, 0.0f);
        u.edgeRect = glm::vec4(0.0f, (float)length, (float)((-m_tileN - t) * width), (float)((m_tileN + 1 - t) * width));
        // Y con la cota de FUERA (`updateEdgeGrid`), no con el reposo: la misma rejilla, con su origen en los ejes de esta copia.
        const bool edgeGrid = RHI::valid(m_edgeBuf) && m_edgeNx >= 2 && m_edgeNz >= 2;
        u.edgeField = edgeGrid ? glm::vec4(0.0f, (float)((-m_tileN - t) * width), (float)kEdgeGridM, 1.0f) : glm::vec4(0.0f);
        u.edgeDims = glm::vec4((float)m_edgeNx, (float)m_edgeNz, 0.0f, 0.0f);
        dev->updateBuffer(ubo, 0, sizeof(u), &u);
        m_iso.draw(ctx, m_pipe, ubo, edgeGrid ? m_edgeBuf : RHI::BufferHandle{});
    }
}

} // namespace Haruka::World::Water

#endif // HARUKA_MOD_FLUIDS
