#include "Haruka/Core/Modules.h"   // HARUKA_MOD_FLUIDS: sin el módulo no hay columnas
#include "Haruka/Settings/QualityBudget.h"   // la calidad como presupuesto de ms
#include "Haruka/World/Water/PlanetWater.h"
#include "Haruka/World/Planet/SkyEphemeris.h"   // planetSpinVector: Coriolis
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>

#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Renderer/GpuWaterColumns.h"
#include "Haruka/World/Planet/Planet.h"
#include "Haruka/World/WeatherSystem.h"
#include "Haruka/World/Water/WaterFill.h"
#include "Haruka/World/ViewCull.h"
#include "Haruka/World/Terrain/CubeSphere.h"

namespace Haruka::World::Water {

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
uint64_t viewKey(uint8_t face, uint8_t level, uint32_t x, uint32_t y) {
    Physics::Fluid::WaterColumns::TileKey k; k.face = face; k.level = level; k.x = x; k.y = y;
    return k.packed();
}
// ¿Es `a` antecesor de `b` (o la misma)?
bool covers(const Physics::Fluid::WaterColumns::TileKey& a, const Physics::Fluid::WaterColumns::TileKey& b) {
    if (a.face != b.face || a.level > b.level) return false;
    const int sh = b.level - a.level;
    return (b.x >> sh) == a.x && (b.y >> sh) == a.y;
}
Physics::Fluid::WaterColumns::TileKey unpack(uint64_t p) {
    Physics::Fluid::WaterColumns::TileKey k;
    k.face = (uint8_t)(p >> 61); k.level = (uint8_t)((p >> 56) & 31u);
    k.x = (uint32_t)((p >> 28) & 0xFFFFFFFu); k.y = (uint32_t)(p & 0xFFFFFFFu);
    return k;
}
} // namespace

PlanetWater::~PlanetWater() { reset(); }

// EL MAR NUEVO ES EL DE SIEMPRE (Andoni, 14-11: "instala el mar de manera definitiva"): columnas, su paso
// en la GPU y el mar abierto HOS van ENCENDIDOS por defecto. `=0` los apaga solo para comparar con el agua
// vieja; no es un modo de juego. (Antes iban apagados y había que pedirlos con `=1`: quien no los ponía
// veía el agua vieja y creía que el mar nuevo no tenía olas.)
bool PlanetWater::enabled() {
    static const bool on = [] { const char* e = std::getenv("HARUKA_WATER_COLUMNS"); return !(e && e[0] == '0'); }();
    return on;
}

bool PlanetWater::gpuEnabled() {
    static const bool on = [] { const char* e = std::getenv("HARUKA_WATER_GPU"); return !(e && e[0] == '0'); }();
    return on;
}

int PlanetWater::maxTiles() { return Settings::waterIsReference() ? kMaxTilesReference : kMaxTiles; }

namespace {
/// El presupuesto de las columnas: `kBudgetMs` por la calidad del agua (`Settings::waterBudgetScale`: Medio ×1).
/// `HARUKA_WATER_BUDGET_MS`: para medir otro en el juego sin recompilar (manda sobre el ajuste).
double waterBudgetMs() {
    static const double env = [] { const char* e = std::getenv("HARUKA_WATER_BUDGET_MS"); return e ? std::atof(e) : -1.0; }();
    return env > 0.0 ? env : PlanetWater::kBudgetMs * Settings::waterColumnsBudgetScale();
}
} // namespace

Props::LoadController PlanetWater::makeLod(double now) {
    Props::LoadController l;
    l.budgetMs = waterBudgetMs(); l.stepS = 2.0; l.deadband = 0.2; l.ki = 0.15;
    // En Referencia el lazo puede llevar el orden por tiempo de viaje (`kPhysTravelS` · detalle) hasta el horizonte: ~5 km a
    // √(g·5 m) son ~700 s, más que los 480 que deja `kDetailMax`.
    l.detailMin = kDetailMin; l.detailMax = Settings::waterIsReference() ? 20.0f : kDetailMax; l.detail = 1.0f;
    // Arranca en detalle 1 (los píxeles de siempre) y desde ahí integra. ⚠️ NO con su arranque en
    // equilibrio: la primera medida podía ser la de un frame CON paso (~6× la media por frame) y dejaba
    // el agua gruesa de entrada.
    l.seeded = true; l.msSmooth = l.budgetMs; l.lastStep = now;
    return l;
}

void PlanetWater::releaseGpu() {
    if (!m_gpu) return;
    // Lo que esté en vuelo se olvida: el agua se queda en el paso de antes (pierde ese dt, no volumen).
    if (m_cols.stepInFlight()) m_cols.abandonStep();
    m_cols.setAsyncStep({});
    m_gpu.reset();
    m_ctx = nullptr;
}

void PlanetWater::reset() {
    releaseGpu();
    if (m_baseJob.valid()) m_baseJob.wait();
    for (auto& j : m_jobs) if (j.geo.valid()) j.geo.wait();
    m_jobs.clear();
    m_baseJob = {};
    m_views.clear(); m_leafVer.clear(); m_top.clear(); m_mergeRefused.clear(); m_splitAt.clear(); m_physDrop = 0;
    m_cols = Columns{};
    m_ready = false; m_planet = nullptr; m_acc = 0.0;
}

#ifdef HARUKA_MOD_FLUIDS

void PlanetWater::build(const Frame& f) {
    m_planet = f.planet; m_center = f.planetCenter; m_R = f.planetRadius;
    // Nivel más fino: el que deja la celda en `kMinCellM`.
    m_maxLevel = kBaseLevel;
    // `HARUKA_WATER_MIN_CELL=<m>`: para MEDIR otra celda mínima en el juego sin recompilar (01-11).
    static const double s_minCell = [] { const char* e = std::getenv("HARUKA_WATER_MIN_CELL"); return e ? std::max(0.25, std::atof(e)) : kMinCellM; }();
    while (m_maxLevel < 24 && 1.5707963267948966 * m_R / (Columns::kTile * std::ldexp(1.0, m_maxLevel + 1)) >= s_minCell)
        ++m_maxLevel;
    const Planet::TerrestrialPlanet* P = f.planet;
    // EL LECHO: el suelo que se pisa (el campo + los cráteres), a la escala de la celda. Es la misma
    // función con la que se construye el suelo de Jolt, y como ella se puede llamar desde los hilos
    // del pool.
    Columns::BedFn bed = [P](const glm::dvec3& dir, double cellM) {
        return P->sampleHeight(dir, (float)cellM) + (double)P->vox().surfaceDeltaM(dir);
    };
    // EL AGUA INICIAL: la que el mundo trae al crearse — el mar bajo su nivel y los lagos del relleno
    // de cuencas. Es la regla que dibujaba el pase de agua, así que al cambiar de fuente no se mueve
    // nada; a partir de aquí manda la física.
    // ⚠️ EL MAR, A LA COTA DE LA MAREA DE AHORA, no a 0: con la marea a −0,56 m todas las costas del
    // planeta empezaban 56 cm por encima de su mar y se ponían a vaciarse a la vez (medido: 470
    // teselas despiertas, 90-160 ms por paso).
    const double sea0 = f.seaLevelM;
    Columns::LevelFn level = [P, sea0](const glm::dvec3& dir) {
        const float lk = P->lakeLevelAt(dir);
        return std::max(sea0, lk > WATER_FILL_DRY * 0.5f ? (double)lk : sea0);
    };
    m_cols.init(m_R, bed, level);
    // El paso, repartido por el pool (mismo resultado que en serie: ver `WaterColumns::setParallel`).
    m_cols.setParallel([](size_t n, const std::function<void(size_t)>& fn) {
        Core::Jobs::jobs().parallelFor(0, n, fn, Core::Jobs::Priority::Frame);
    });
    // El tope de una vez (más las 4 de una partición en vuelo): que partir no realoje nada.
    m_cols.reserveTiles(maxTiles() + 4 * kMaxJobs);
    // El planeta entero a nivel de base, muestreado en el pool (son ~100 000 lechos).
    const double R = m_R;
    m_baseJob = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [R, bed]() {
        std::vector<Columns::TileGeom> out;
        const uint32_t n = 1u << kBaseLevel;
        for (uint8_t face = 0; face < 6; ++face)
            for (uint32_t y = 0; y < n; ++y) for (uint32_t x = 0; x < n; ++x) {
                Columns::TileKey k; k.face = face; k.level = kBaseLevel; k.x = x; k.y = y;
                out.push_back(Columns::buildGeom(k, R, bed));
            }
        return out;
    });
    HARUKA_LOGI("Agua", "columnas: planeta R=%.0f km, niveles %d..%d (celda %.0f km .. %.1f m)",
                m_R / 1000.0, kBaseLevel, m_maxLevel,
                1.5707963267948966 * m_R / (Columns::kTile * std::ldexp(1.0, kBaseLevel)) / 1000.0,
                1.5707963267948966 * m_R / (Columns::kTile * std::ldexp(1.0, m_maxLevel)));
}

void PlanetWater::startGpu() {
    RHI::Device* dev = RHI::device();
    if (m_gpu || !dev || !gpuEnabled()) return;
    auto g = std::make_unique<Renderer::GpuWaterColumns>();
    if (!g->init(dev)) { HARUKA_LOGW("Agua", "columnas: no se pudo crear el paso en la GPU; sigue la CPU"); return; }
    m_gpu = std::move(g);
    Renderer::GpuWaterColumns* gpu = m_gpu.get();
    Columns::AsyncStep a;
    a.launch = [this, gpu](Columns::ExternalStepView& v, double h, int k) {
        if (!m_ctx) return false;
        HARUKA_GPU_SCOPE("agua.columnas");
        const bool ok = gpu->launch(m_ctx, v, h, k);
        if (ok) ++m_launches;
        return ok;
    };
    a.collect = [this, gpu](Columns::ExternalStepView& v, bool wait) {
        switch (gpu->collect(m_ctx, v, wait)) {
            case Renderer::GpuWaterColumns::Poll::Done:    ++m_collects; return 1;
            case Renderer::GpuWaterColumns::Poll::Pending: return wait ? -1 : 0;
            default:                                       return -1;
        }
    };
    m_cols.setAsyncStep(std::move(a));
    HARUKA_LOGI("Agua", "columnas: el paso va en la GPU, en el frame (HARUKA_WATER_GPU=0 lo lleva a la CPU)");
}

void PlanetWater::update(const Frame& f) {
    if (!f.planet || !(f.planetRadius > 0.0)) return;
    m_ctx = f.ctx;
    if (f.planet != m_planet || glm::length(f.planetCenter - m_center) > 1.0) {
        if (m_planet) reset();
        build(f);
    }
    m_center = f.planetCenter;
    if (!m_ready) {
        if (!m_baseJob.valid() ||
            m_baseJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        for (const auto& g : m_baseJob.get()) m_cols.addTile(g);
        m_sea = f.seaLevelM;
        m_cols.setOpenSea(m_sea, kOpenSeaBelowM);
        // `HARUKA_WATER_NH=0`: sin presión no hidrostática (para medir cuánto cuesta).
        if (const char* e = std::getenv("HARUKA_WATER_NH"); e && e[0] == '0') m_cols.setNonHydrostatic(false);
        if (const char* e = std::getenv("HARUKA_WATER_MANNING")) m_cols.setManning((float)std::atof(e));   // medir: el rozamiento del lecho
        if (const char* e = std::getenv("HARUKA_WATER_NHTOL")) m_cols.setNhTolerance(std::atof(e));   // medir: ¿el solve NH corto?
        // Es AGUA: su espuma (la aireación del frente que rompe; ver `WaterColumns::setAeration`). Ganancia por segundo de
        // rotura y vida media de la espuma de mar (unos segundos: las burbujas suben y revientan).
        m_cols.setAeration(1.5f, 4.0f);
        // EL MARCO GIRA con el planeta: Coriolis (la misma Ω que `PhysicsEngine::frameRotation` por defecto).
        m_cols.setFrameRotation(World::Planet::planetSpinVector());
        // EN REPOSO desde el principio: el mar libre a la marea de AHORA y ningún lago por encima de
        // su borde en el lecho grueso (ver `WaterColumns::settle`).
        const double cut = m_cols.settle();
        const int slept = m_cols.sleepQuietTiles();
        HARUKA_LOGI("Agua", "columnas en reposo: %.3g m3 por encima de su desague, fuera · %d de %d teselas ya dormidas",
                    cut, slept, m_cols.tileCount());
        // Las que NO se duermen tras el reposo, y por qué (solo con HARUKA_WATER_DIAG=1).
        if (const char* e = std::getenv("HARUKA_WATER_DIAG"); e && e[0] == '1')
            for (const auto& r : m_cols.whyAwake(0.0, 40))
                HARUKA_LOGI("Agua", "  tras el reposo, despierta: tesela %d/%d/%u/%u %s · u %.2e m/s · dH %.2e m · h %.3f|%.3f · lecho %.2f|%.2f · oceano %d|%d",
                            r.key.face, r.key.level, r.key.x, r.key.y, r.border ? "borde" : "interior",
                            r.u, r.dH, r.ha, r.hb, r.ba, r.bb, (int)r.oceanA, (int)r.oceanB);
        m_ready = true;
        m_lod = makeLod(m_clock);
        m_lodMs = 0.0; m_lodFrames = 0; m_lodT = 0.0;
        // Los trazos de antes ya están en el lecho que se acaba de muestrear.
        std::vector<Vox::VoxWorld::GroundEdit> none;
        m_planet->vox().groundEditsSince(UINT64_MAX, none, &m_editSeq);
        HARUKA_LOGI("Agua", "columnas listas: %d teselas, %d celdas, %.3g m3",
                    m_cols.tileCount(), m_cols.cellCount(), m_cols.totalVolume());
        // EL VIENTO DEL CLIMA (Andoni 2026-10-25, punto 3): el de `PlanetarySystem`, el mismo que mueve
        // las nubes. Tras el reposo: el aire empieza a empujar un mar quieto.
        if (const WeatherSystem* w = f.weather)
            m_cols.setWindField([w](const glm::dvec3* d, int n, glm::dvec3* o) { w->windAtMany(d, n, o); });
    }
    // EN LA GPU (M4): primero se recoge lo lanzado frames atrás, SIN esperar. Mientras siga en vuelo no se
    // toca el estado (partir, unir, cavar, marea, viento): se hace el primer frame libre.
    using Clk = std::chrono::steady_clock;
    auto msSince = [](Clk::time_point a) { return std::chrono::duration<double, std::milli>(Clk::now() - a).count(); };
    if (f.ctx) startGpu();
    double cpuMs = 0.0;
    if (m_cols.stepInFlight()) { const auto tf = Clk::now(); m_cols.finishStep(false); cpuMs += msSince(tf); }
    const bool busy = m_cols.stepInFlight();
    if (busy) ++m_skippedFrames;

    if (!busy) {
        // El tiempo se mueve: el viento de unas pocas teselas por frame, en rueda (ver `refreshWind`).
        if (f.weather) m_cols.refreshWind(kWindTilesPerFrame);

        // LA MAREA: el depósito del mar abierto sigue al nivel del mar; la costa responde por la física.
        // A saltos de `kTideStepM`: cada salto despierta TODAS las costas del planeta un rato; a 1 mm eran
        // costas despiertas siempre.
        if (std::abs(f.seaLevelM - m_sea) >= kTideStepM) { m_sea = f.seaLevelM; m_cols.setOpenSea(m_sea, kOpenSeaBelowM); }

        pullGroundEdits();
        for (const auto& e : m_editQueue) m_cols.editBed(e.first, e.second);
        m_editQueue.clear();
        const auto ta = Clk::now();
        applyJobs();
        m_winApplyMs = std::max(m_winApplyMs, msSince(ta));
    }
    {
        const auto tc = std::chrono::steady_clock::now();
        // EN EL ARRANQUE (`f.warmS`) la resolución se congela: los pasos largos cuestan más por frame y el lazo de ms unía
        // justo la banda donde entra el mar (medido: de 17 a 35 m, y no entraba nada durante todo el arranque).
        if (!(f.warmS > 0.0)) chooseResolution(f);
        m_winChooseMs = std::max(m_winChooseMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tc).count());
    }

    // EL PASO, fijo. Lo dormido no cuesta.
    // Si un paso se come el presupuesto, no se da el siguiente en este frame: el agua va un poco más
    // lenta un rato, pero el frame no entra en espiral.
    m_acc = std::min(m_acc + std::max(f.dt, 0.0), kStepS * kMaxCatchUp + std::max(f.warmS, 0.0));
    const auto t0 = Clk::now();
    if (m_gpu) {
        // UN paso por lanzamiento, con todo lo acumulado (en múltiplos de kStepS): los subpasos los pone
        // el CFL igual. El siguiente, cuando se recoja este.
        if (!busy && m_acc >= kStepS) {
            const double n = std::floor(m_acc / kStepS);
            m_cols.step(n * kStepS); m_acc -= n * kStepS;
        }
    } else {
        while (m_acc >= kStepS) {
            m_cols.step(kStepS); m_acc -= kStepS;
            if (msSince(t0) > kStepBudgetMs) { m_acc = 0.0; break; }
        }
    }
    m_stepMs = cpuMs + msSince(t0);
    // Lo que costó en la GPU (timestamps del último frame acabado; GL no los tiene → solo la CPU).
    if (m_gpu)
        if (RHI::Device* dev = RHI::device())
            for (const auto& sc : dev->gpuScopes()) {
                if (sc.name == "agua.columnas") m_gpuWinMs += sc.ms;
                else if (sc.name == "agua.columnas.nh") m_gpuNhWinMs += sc.ms;
            }
    // EL LAZO DE MS: la media POR FRAME de cada ventana de kLodWindowS (también los frames sin paso).
    // ⚠️ No frame a frame: el coste llega a picos (un paso cada kStepS) y la media exponencial,
    // muestreada siempre en la misma fase del pico, leía de más (medido en `columns_lod_loop`: se
    // asentaba un 27 % por debajo). Sin sitio para más teselas, el detalle no sube (tope duro).
    m_clock += std::max(f.dt, 0.0);
    m_lodMs += m_stepMs; ++m_lodFrames; m_lodT += std::max(f.dt, 0.0);
    if (m_lodT >= kLodWindowS) {
        // CPU + GPU: los dos son tiempo del frame.
        m_lod.budgetMs = waterBudgetMs();   // el ajuste de calidad, en caliente
        if (!(f.warmS > 0.0)) {   // el arranque no cuenta para el lazo (sus pasos largos no son el coste de jugar)
            m_lod.update(std::max((m_lodMs + m_gpuWinMs) / m_lodFrames, 1e-6), m_clock, m_cols.tileCount() + 3 > maxTiles());
            m_lastGpuMsPerFrame = m_gpuWinMs / m_lodFrames;
            m_lastGpuNhMsPerFrame = m_gpuNhWinMs / m_lodFrames;
        }
        m_lodMs = 0.0; m_lodFrames = 0; m_lodT = 0.0; m_gpuWinMs = 0.0; m_gpuNhWinMs = 0.0;
    }
    if (m_stepMs > m_winStepMs) { m_winStepMs = m_stepMs; m_winSub = m_cols.lastSubsteps(); m_winLinks = m_cols.lastActiveLinks(); m_winProf = m_cols.lastProfile(); m_winRelaxCells = m_cols.lastRelaxCells(); m_winRelaxTiles = m_cols.lastRelaxTiles(); m_winNhIt = m_cols.lastNhIterations(); m_winNhRes = m_cols.lastNhResidual(); }

    {
        const auto ti = std::chrono::steady_clock::now();
        invalidateViews();
        m_winInvMs = std::max(m_winInvMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ti).count());
    }
    m_viewMsLeft = kViewBudgetMs;
    m_newReserveMs = std::min(kViewBudgetMs, (double)m_newStarved * m_newViewMs);
    m_newStarved = 0;
    // Lo que el agua dice bajo la cámara, cada 5 s: para poder juzgar una captura con números.
    m_logT += f.dt;
    if (m_logT >= 5.0) {
        m_logT = 0.0;
        const glm::dvec3 rel = f.cameraPos - m_center;
        const glm::dvec3 dir = rel / std::max(glm::length(rel), 1e-9);
        int lvl = -1;
        for (const auto& k : m_cols.leaves()) {
            Tools::PlanetFace face; double lx, ly;
            World::Terrain::dirToCubeFaceClosed(dir, face, lx, ly);
            const double n = std::ldexp(1.0, k.level);
            if ((uint8_t)face == k.face && (uint32_t)((lx + 1) * 0.5 * n) == k.x && (uint32_t)((ly + 1) * 0.5 * n) == k.y) { lvl = k.level; break; }
        }
        HARUKA_LOGI("Agua", "columnas bajo la camara: cota %.2f m · lecho %.2f m · calado %.2f m · tesela nivel %d · "
                    "%d teselas (%d despiertas) · %zu vistas · peor paso %.2f ms (%d subpasos, %d tuberias) · "
                    "[enlaces %.1f · relajar %.1f (%d celdas en %d teselas) · activas %.1f · subpasos %.1f · despertar %.1f · dormir %.1f ms] · "
                    "no hidrostatico %d iteraciones (residuo %.1e; montar %.1f · resolver %.1f ms) · particion %.2f ms · elegir %.2f ms · invalidar %.2f ms · mar %.2f m · "
                    "detalle %.2f (media %.2f ms/frame, presupuesto %.1f) · partidas %d · unidas %d · fisica esperando %d teselas",
                    m_cols.renderSurfaceAt(dir), m_cols.bedAt(dir), m_cols.depthAt(dir), lvl,
                    m_cols.tileCount(), m_cols.awakeTiles(), m_views.size(), m_winStepMs, m_winSub, m_winLinks,
                    m_winProf.rebuildMs, m_winProf.relaxMs, m_winRelaxCells, m_winRelaxTiles, m_winProf.collectMs, m_winProf.substepMs, m_winProf.wakeMs, m_winProf.sleepMs,
                    m_winNhIt, m_winNhRes, m_winProf.nhSetupMs, m_winProf.nhSolveMs, m_winApplyMs, m_winChooseMs, m_winInvMs, m_sea,
                    (double)m_lod.detail, m_lod.msSmooth, waterBudgetMs(), m_winSplits, m_winMerges, m_physDrop);
        m_winSplits = m_winMerges = 0;
        HARUKA_LOGI("Agua", "  rompiendo: %d celdas · espuma (aireacion) mayor %.2f", m_cols.lastBreakingCells(), m_cols.maxAeration());
        if (m_gpu)
            HARUKA_LOGI("Agua", "  en la GPU: %d lanzados · %d recogidos · %d frames esperando · GPU %.2f ms/frame (no hidrostatico %.2f, %d teselas fuera por no hacer nada) · "
                        "lanzar %.2f ms · recoger %.2f ms · subida %.0f KB (el ultimo) · presupuesto no hidrostatico %d vueltas",
                        m_launches, m_collects, m_skippedFrames, m_lastGpuMsPerFrame, m_lastGpuNhMsPerFrame, m_cols.nhSkippedTiles(),
                        m_gpu->launchMs(), m_gpu->collectMs(), m_gpu->lastUploadBytes() / 1024.0, m_gpu->nhBudget());
        m_launches = m_collects = m_skippedFrames = 0;
        // Las que no se duermen nunca, y por qué (solo con HARUKA_WATER_DIAG=1).
        static const bool s_diag = [] { const char* e = std::getenv("HARUKA_WATER_DIAG"); return e && e[0] == '1'; }();
        if (s_diag) {
            // EL RESUMEN de TODAS las despiertas: por nivel, y por la causa (un desnivel grande, uno de
            // marea —con celda de océano fijada—, o solo corriente/olas).
            int byLevel[27] = {}, big = 0, tide = 0, flow = 0, n = 0;
            for (const auto& r : m_cols.whyAwake(0.0, 100000)) {
                ++n; ++byLevel[r.key.level];
                if (r.dH > 1.0) ++big; else if (r.oceanA || r.oceanB) ++tide; else ++flow;
            }
            std::string lv;
            for (int L = 0; L < 27; ++L) if (byLevel[L]) lv += " n" + std::to_string(L) + ":" + std::to_string(byLevel[L]);
            HARUKA_LOGI("Agua", "  despiertas %d ·%s · desnivel > 1 m %d · marea %d · corriente/olas %d · correcciones del mar %d (mayor %.3f m)",
                        n, lv.c_str(), big, tide, flow, m_cols.holdCount(), m_cols.holdMax());
        }
        if (s_diag)
            for (const auto& r : m_cols.whyAwake(30.0, 8))
                HARUKA_LOGI("Agua", "  despierta %.0f s: tesela %d/%d/%u/%u %s · u %.2e m/s · dH %.2e m · h %.3f|%.3f · lecho %.2f|%.2f · fijo %d|%d",
                            r.awakeS, r.key.face, r.key.level, r.key.x, r.key.y, r.border ? "borde" : "interior",
                            r.u, r.dH, r.ha, r.hb, r.ba, r.bb, (int)r.oceanA, (int)r.oceanB);
        m_winStepMs = m_winApplyMs = m_winChooseMs = m_winInvMs = 0.0; m_winSub = m_winLinks = 0; m_winProf = {};
    }
    ++m_frame;
    if ((m_frame & 63u) == 0)
    {
        for (auto it = m_views.begin(); it != m_views.end();)
            it = (m_frame - it->second.usedFrame > (uint64_t)kViewKeepFrames) ? m_views.erase(it) : std::next(it);
        for (auto it = m_top.begin(); it != m_top.end();)   // las hojas que ya no están
            it = m_leafVer.count(it->first) ? std::next(it) : m_top.erase(it);
    }
}

double PlanetWater::tileTop(const Columns::TileKey& k) {
    // Lo más alto del agua de la hoja, guardado por versión: solo se recalcula si su agua cambió.
    uint64_t ver = 0;
    auto it = m_top.find(k.packed());
    const uint64_t* known = nullptr;
    if (it != m_top.end()) known = &it->second.ver;
    // Versión actual sin recorrer las celdas: la de la última `invalidateViews`.
    auto lv = m_leafVer.find(k.packed());
    if (known && lv != m_leafVer.end() && *known == lv->second) return it->second.top;
    const double top = m_cols.tileMaxSurface(k, &ver);
    TopCache& c = m_top[k.packed()];
    c.ver = ver; c.top = std::isfinite(top) ? top : 0.0;
    return c.top;
}

bool PlanetWater::tileVisible(const Frame& f, const Columns::TileKey& k) {
    if (!f.view) return true;
    Terrain::NodeId n; n.face = (Tools::PlanetFace)k.face; n.level = k.level; n.i = k.x; n.j = k.y;
    // Lo más alto: el agua de la hoja, o el nivel del mar (una hoja seca se puede mojar). La envolvente
    // cubre de ahí al lecho más hondo del océano: es conservadora, nunca deja fuera lo que asoma.
    const double top = std::max(tileTop(k), m_sea);
    const double bound = std::max(std::abs(top), 11000.0);
    return f.view->node(n, m_R, m_center, top, bound) == ViewCull::Hidden::No;
}

int PlanetWater::physicsLevel(const Columns::TileKey& k, double seaLambdaM) {
    // Donde las columnas son el DUEÑO del oleaje (kh < 3: donde el mar abierto deja de valer; dueño `OpenSea::colOwn`) tienen que
    // poder llevarlo: celda ≤ λ_local/8 (una malla lleva lo que tiene 4-8 celdas por largo). λ_local sale de la dispersión
    // lineal en el fondo de aquí con el periodo del pico del mar abierto: en la costa la ola se acorta y pide celda más fina.
    // Cinco muestras de la tesela (centro y cuartos); la más exigente manda. 0 = no hace falta (seca, honda o sin mar).
    if (!(seaLambdaM > 0.0)) return 0;
    const bool s_reference = Settings::waterIsReference();
    const double g = 9.81, k0 = 2.0 * 3.141592653589793 / seaLambdaM;
    double cellReq = 1e30;
    const double at[5][2] = { { 16, 16 }, { 8, 8 }, { 24, 8 }, { 8, 24 }, { 24, 24 } };
    for (const auto& a : at) {
        const double h = m_cols.depthAt(Columns::cellCenterDir(k, a[0], a[1]));
        if (!(h > 0.05)) continue;
        double kk = k0;
        for (int it = 0; it < 12; ++it) kk = k0 / std::tanh(std::max(kk * h, 1e-6));   // ω² = g·k·tanh(k·h), ω² = g·k0
        if (kk * h >= 3.0) continue;                                                    // honda: la lleva el mar abierto
        // En REFERENCIA, la más fina que hay (`Settings::waterIsReference`), aunque la ola no la pida.
        cellReq = std::min(cellReq, s_reference ? 0.0 : 2.0 * 3.141592653589793 / kk / 8.0);
    }
    (void)g;
    if (cellReq > 1e29) return 0;
    const double base = 1.5707963267948966 * m_R / (double)Columns::kTile;              // la celda del nivel 0
    if (cellReq <= 0.0) return m_maxLevel;
    return std::clamp((int)std::ceil(std::log2(base / cellReq)), 0, m_maxLevel);
}

void PlanetWater::chooseResolution(const Frame& f) {
    if ((int)m_jobs.size() >= kMaxJobs) return;
    const glm::dvec3 cam = f.cameraPos;
    const double alt = std::max(1.0, glm::length(cam - m_center) - m_R);
    const double rpp = std::max(f.radPerPx, 1e-9);
    auto cellPx = [&](const Columns::TileKey& k) {
        const glm::dvec3 c = Columns::cellCenterDir(k, Columns::kTile * 0.5, Columns::kTile * 0.5);
        const double half = glm::length(Columns::cellCenterDir(k, 0, 0) - c) * m_R;
        const double dist = std::max(alt, glm::length(cam - (m_center + c * m_R)) - half);
        const double cell = 1.5707963267948966 * m_R / (Columns::kTile * std::ldexp(1.0, k.level));
        return cell / (dist * rpp);
    };
    auto pending = [&](const Columns::TileKey& k) {
        for (const auto& j : m_jobs) if (covers(j.key, k) || covers(k, j.key)) return true;
        return false;
    };
    auto submitMerge = [&](const Columns::TileKey& p) {
        const double R = m_R;
        const Columns::BedFn bed = m_cols.bedFn();
        Job j; j.split = false; j.key = p;
        j.geo = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [p, R, bed]() {
            return std::vector<Columns::TileGeom>{ Columns::buildGeom(p, R, bed) };
        });
        m_jobs.push_back(std::move(j));
    };
    // ¿Ya se intentó unir `p` y `merge` se negó, sin que sus hijas hayan cambiado desde entonces?
    auto refused = [&](const Columns::TileKey& p) {
        auto it = m_mergeRefused.find(p.packed());
        if (it == m_mergeRefused.end()) return false;
        if (it->second.version == m_cols.groupVersion(p)) return true;
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - it->second.at).count() < kMergeRetryS) return true;
        m_mergeRefused.erase(it);   // cambiaron (y ha pasado un rato): se puede volver a intentar
        return false;
    };
    // Las cuatro hermanas hoja de `p`, ¿están todas?
    auto fullGroup = [&](const Columns::TileKey& p) {
        for (int q = 0; q < 4; ++q) {
            Columns::TileKey s; s.face = p.face; s.level = (uint8_t)(p.level + 1);
            s.x = p.x * 2 + (q & 1); s.y = p.y * 2 + (q >> 1);
            if (!m_cols.hasTile(s)) return false;
        }
        return true;
    };
    const std::vector<Columns::TileKey> leaves = m_cols.leaves();
    const double detail = std::max((double)m_lod.detail, 1e-3);
    const double splitPx = kSplitPx / detail, mergePx = kMergePx / detail;
    // LA PARTICIÓN POR FÍSICA (ver `physicsLevel`): unas pocas hojas por frame, en rueda, y las nuevas primero. Con el
    // detalle del lazo de ms bajo, se conforma con menos (cada mitad de detalle, un nivel menos): el ms manda.
    {
        int done = 0;
        for (const auto& k : leaves)
            if (done < kPhysTilesPerFrame && !m_physNeed.count(k.packed())) { m_physNeed[k.packed()] = { physicsLevel(k, f.seaLambdaM), f.seaLambdaM, m_cols.depthAt(Columns::cellCenterDir(k, 16, 16)) }; ++done; }
        for (; done < kPhysTilesPerFrame && !leaves.empty(); ++done) {
            const auto& k = leaves[m_physCursor++ % leaves.size()];
            m_physNeed[k.packed()] = { physicsLevel(k, f.seaLambdaM), f.seaLambdaM, m_cols.depthAt(Columns::cellCenterDir(k, 16, 16)) };
        }
        if (m_physNeed.size() > 4 * leaves.size() + 256) {   // las que ya no son hoja
            std::unordered_map<uint64_t, PhysNeed> keep;
            for (const auto& k : leaves) if (auto it = m_physNeed.find(k.packed()); it != m_physNeed.end()) keep.emplace(*it);
            m_physNeed.swap(keep);
        }
    }
    // EL ORDEN DE LA FÍSICA (ver `kPhysTravelS`): lo que tarda la ola desde la tesela hasta la cámara.
    const double physT = kPhysTravelS * detail;
    auto travelS = [&](const Columns::TileKey& k, const PhysNeed& pn) {
        const glm::dvec3 c = m_center + Columns::cellCenterDir(k, 16, 16) * m_R;
        return glm::length(cam - c) / std::sqrt(9.81 * std::max(pn.depth, 0.5));
    };
    static const bool s_physOff = [] { const char* e = std::getenv("HARUKA_WATER_PHYS_SPLIT"); return e && e[0] == '0'; }();   // A/B
    // El nivel que pide la física para `k` si cae dentro de `tMax` s de viaje (y su tiempo en `tOut`); si no, 0.
    auto physLevelT = [&](const Columns::TileKey& k, double tMax, double* tOut) {
        if (s_physOff) return 0;
        const auto it = m_physNeed.find(k.packed());
        if (it == m_physNeed.end() || it->second.level <= 0) return 0;
        const double t = travelS(k, it->second);
        if (tOut) *tOut = t;
        return t <= tMax ? it->second.level : 0;
    };
    m_physDrop = 0;
    for (const auto& k : leaves) if (const auto it = m_physNeed.find(k.packed()); it != m_physNeed.end() && it->second.level > (int)k.level && travelS(k, it->second) > physT) ++m_physDrop;   // log: las que esperan
    // PARTIR: por PÍXELES (la que más ocupa) o por FÍSICA (la que más niveles le faltan para llevar el oleaje), solo si
    // SE VE. La física NO mira los píxeles de la tesela (15-11, opción A): la banda por donde entra el mar (kh 2-3, a
    // ~1,6 km) ocupa pocos píxeles pero alimenta la orilla que sí se ve; con el filtro se quedaba en 17 m y apenas
    // entraba ola (flujo 0,9 frente a 7 con 10 m). Cuáles primero, por tiempo de viaje hasta la cámara; cuántas, el ms
    // (`kPhysTravelS` · detalle).
    const Columns::TileKey* best = nullptr; double bestScore = 1.0;
    for (const auto& k : leaves) {
        if (k.level >= m_maxLevel) continue;
        const double px = cellPx(k);
        double score = px / splitPx;
        double t = 0.0;
        const int need = physLevelT(k, physT, &t);
        if (need > (int)k.level) score = std::max(score, 1.0 + (double)(need - (int)k.level) + (1.0 - t / std::max(physT, 1e-6)));
        if (score > bestScore && !pending(k) && tileVisible(f, k)) { bestScore = score; best = &k; }
    }
    if (best && m_cols.tileCount() + 3 > maxTiles()) {
        // SIN SITIO: se une lo oculto más fino (lo que más ocupa y nada aporta a lo que se ve).
        const Columns::TileKey* victim = nullptr;
        for (const auto& k : leaves) {
            if (k.level <= kBaseLevel || (k.x & 1) || (k.y & 1)) continue;
            Columns::TileKey p; p.face = k.face; p.level = (uint8_t)(k.level - 1); p.x = k.x >> 1; p.y = k.y >> 1;
            if (pending(p) || !fullGroup(p) || refused(p) || tileVisible(f, p)) continue;
            if (!victim || k.level > victim->level) victim = &k;
        }
        if (victim) {
            Columns::TileKey p; p.face = victim->face; p.level = (uint8_t)(victim->level - 1);
            p.x = victim->x >> 1; p.y = victim->y >> 1;
            submitMerge(p);
            if ((int)m_jobs.size() >= kMaxJobs) return;
        }
        best = nullptr;   // la partición espera a que haya sitio
    }
    if (best) {
        const Columns::TileKey k = *best;
        const double R = m_R;
        const Columns::BedFn bed = m_cols.bedFn();
        Job j; j.split = true; j.key = k;
        j.geo = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [k, R, bed]() {
            std::vector<Columns::TileGeom> g;
            for (int q = 0; q < 4; ++q) {
                Columns::TileKey ck; ck.face = k.face; ck.level = (uint8_t)(k.level + 1);
                ck.x = k.x * 2 + (q & 1); ck.y = k.y * 2 + (q >> 1);
                g.push_back(Columns::buildGeom(ck, R, bed));
            }
            return g;
        });
        m_jobs.push_back(std::move(j));
        if ((int)m_jobs.size() >= kMaxJobs) return;
    }
    // UNIR: cuatro hermanas hoja cuya madre ya no haría falta por píxeles. (Lo oculto se queda como
    // está mientras haya sitio: girar la cámara no debe partir y unir lo mismo una y otra vez.)
    for (const auto& k : leaves) {
        if (k.level <= kBaseLevel || (k.x & 1) || (k.y & 1)) continue;   // una vez por grupo (la de x,y pares)
        Columns::TileKey p; p.face = k.face; p.level = (uint8_t)(k.level - 1); p.x = k.x >> 1; p.y = k.y >> 1;
        if (!fullGroup(p) || pending(p) || cellPx(p) >= mergePx || refused(p)) continue;
        static const double s_hold = std::getenv("HARUKA_WATER_FINE_HOLD") ? std::atof(std::getenv("HARUKA_WATER_FINE_HOLD")) : kFineHoldS;   // A/B
        if (const auto it = m_splitAt.find(p.packed()); it != m_splitAt.end() && m_clock - it->second < s_hold) continue;   // histéresis
        // ...ni la física: si alguna hija lleva oleaje que la madre no podría llevar (sin mirar píxeles: ver PARTIR).
        bool physKeep = false;
        for (int q = 0; q < 4 && !physKeep; ++q) {
            Columns::TileKey s; s.face = p.face; s.level = (uint8_t)(p.level + 1); s.x = p.x * 2 + (q & 1); s.y = p.y * 2 + (q >> 1);
            physKeep = physLevelT(s, 1.25 * physT, nullptr) > (int)p.level;
        }
        if (physKeep) continue;
        submitMerge(p);
        if ((int)m_jobs.size() >= kMaxJobs) return;
    }
}

void PlanetWater::applyJobs() {
    for (size_t i = 0; i < m_jobs.size();) {
        Job& j = m_jobs[i];
        if (j.geo.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++i; continue; }
        std::vector<Columns::TileGeom> g = j.geo.get();
        // La geometría se calculó contra el árbol de entonces: si ya no encaja, se descarta.
        if (j.split) {
            if (g.size() == 4 && m_cols.hasTile(j.key) && m_cols.split(j.key, g.data())) { m_splitAt[j.key.packed()] = m_clock; ++m_winSplits; m_lastResChange = m_clock; }
        }
        else if (g.size() == 1) {
            if (m_cols.merge(j.key, g[0])) { m_splitAt.erase(j.key.packed()); ++m_winMerges; m_lastResChange = m_clock; }
            else {
                const uint64_t v = m_cols.groupVersion(j.key);   // 0: ya no están las cuatro
                if (v) m_mergeRefused[j.key.packed()] = Refused{ v, std::chrono::steady_clock::now() };
            }
        }
        m_jobs.erase(m_jobs.begin() + (long)i);
    }
}

void PlanetWater::invalidateViews() {
    // Qué hojas cambiaron desde el frame anterior, y fuera las vistas que las tocan (las de sus
    // antecesores y descendientes). Las hojas que desaparecen (unidas o partidas) también cuentan.
    m_cols.tileVersions(m_scratchVer);
    std::vector<Columns::TileKey> changed;
    std::unordered_map<uint64_t, uint64_t> now; now.reserve(m_scratchVer.size());
    for (const auto& [key, ver] : m_scratchVer) {
        now[key] = ver;
        auto it = m_leafVer.find(key);
        if (it == m_leafVer.end() || it->second != ver) changed.push_back(unpack(key));
    }
    for (const auto& [key, ver] : m_leafVer) if (!now.count(key)) changed.push_back(unpack(key));
    m_leafVer.swap(now);
    if (changed.empty() || m_views.empty()) return;
    for (auto& [vk, v] : m_views) {
        if (v.stale) continue;
        const Columns::TileKey n = unpack(vk);
        for (const auto& c : changed) if (covers(c, n) || covers(n, c)) { v.stale = true; break; }
    }
}

const float* PlanetWater::view(uint8_t face, uint8_t level, uint32_t x, uint32_t y, uint64_t* version, bool* wet,
                               float* maxSurface, const uint32_t** cellsHalf) {
    if (!m_ready) return nullptr;
    View& v = m_views[viewKey(face, level, x, y)];
    v.usedFrame = m_frame;
    // Rehacer cuesta (hasta ~1 ms en un nodo más grueso que el agua): lo que quepa en el presupuesto
    // del frame. Una vista vieja sigue siendo agua válida —la de hace unos frames— hasta que le toca.
    // Una que FALTA puede gastar todo lo que quede; un refresco, solo lo que pase de la reserva (ver m_newReserveMs).
    const bool fresh = v.s.empty();
    if (v.stale && m_viewMsLeft > (fresh ? 0.0 : m_newReserveMs)) {
        const auto t0 = std::chrono::steady_clock::now();
        constexpr int kN = Columns::kView * Columns::kView;
        v.s.resize((size_t)kN);
        float cm[kN], ae[kN];
        Columns::TileKey k; k.face = face; k.level = level; k.x = x; k.y = y;
        v.ver = m_cols.renderView(k, v.s.data(), kDry, cm, ae);
        v.cells.resize((size_t)kViewCellWords);
        for (int i = 0; i < kN; ++i) v.cells[(size_t)i] = glm::packHalf2x16(glm::vec2(cm[i], ae[i]));
        v.wet = false; v.maxS = kDry;
        for (float s : v.s) if (s > kDry * 0.5f) { v.wet = true; v.maxS = std::max(v.maxS, s); }
        v.stale = false;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_viewMsLeft -= ms;
        if (fresh) m_newViewMs += 0.1 * (ms - m_newViewMs);
    } else if (v.stale && fresh) ++m_newStarved;
    if (v.s.empty()) return nullptr;
    if (version) *version = v.ver;
    if (wet) *wet = v.wet;
    if (maxSurface) *maxSurface = v.maxS;
    if (cellsHalf) *cellsHalf = v.cells.data();
    return v.s.data();
}

double PlanetWater::cellSizeAt(const glm::dvec3& worldPos) const {
    if (!m_ready) return 0.0;
    const glm::dvec3 rel = worldPos - m_center;
    const double l = glm::length(rel);
    if (!(l > 1e-6) || !std::isfinite(l)) return 0.0;
    return m_cols.cellSizeAt(rel / l);
}

double PlanetWater::cellSizeAt(const glm::dvec3& worldPos, double* depth) const {
    *depth = 0.0;
    if (!m_ready) return 0.0;
    const glm::dvec3 rel = worldPos - m_center;
    const double l = glm::length(rel);
    if (!(l > 1e-6) || !std::isfinite(l)) return 0.0;
    return m_cols.cellSizeAt(rel / l, depth);
}

double PlanetWater::surfaceAt(const glm::dvec3& worldPos) const {
    if (!m_ready) return kNaN;
    const glm::dvec3 rel = worldPos - m_center;
    const double l = glm::length(rel);
    if (!(l > 1e-6) || !std::isfinite(l)) return kNaN;
    return m_cols.renderSurfaceAt(rel / l);
}

double PlanetWater::frictionFloorAt(const glm::dvec3& worldPos, double* meanSpeed) const {
    if (meanSpeed) *meanSpeed = 0.0;
    if (!m_ready) return 0.0;
    const glm::dvec3 rel = worldPos - m_center;
    const double l = glm::length(rel);
    if (!(l > 1e-6) || !std::isfinite(l)) return 0.0;
    return m_cols.frictionFloorAt(rel / l, meanSpeed);
}

double PlanetWater::depthAt(const glm::dvec3& worldPos) const {
    if (!m_ready) return 0.0;
    const glm::dvec3 rel = worldPos - m_center;
    const double l = glm::length(rel);
    if (!(l > 1e-6) || !std::isfinite(l)) return 0.0;
    return m_cols.depthAt(rel / l);
}

glm::dvec3 PlanetWater::velocityAt(const glm::dvec3& worldPos) const {
    if (!m_ready) return glm::dvec3(0.0);
    const glm::dvec3 rel = worldPos - m_center;
    const double l = glm::length(rel);
    if (!(l > 1e-6) || !std::isfinite(l)) return glm::dvec3(0.0);
    return m_cols.velocityAt(rel / l);
}

void PlanetWater::pullGroundEdits() {
    // CAVAR: cada trazo del vox (del jugador, de la red, un cráter, deshacer) rehace el lecho de las
    // celdas que toca, y el agua de alrededor corre a llenar el hoyo o sale por la brecha.
    std::vector<Vox::VoxWorld::GroundEdit> edits;
    uint64_t latest = m_editSeq; bool lost = false;
    m_planet->vox().groundEditsSince(m_editSeq, edits, &latest, &lost);
    if (lost) HARUKA_LOGW("Agua", "columnas: se perdieron cambios de suelo (%llu sin leer); el lecho puede ir atrasado ahí",
                          (unsigned long long)(latest - m_editSeq));
    for (const auto& e : edits) if (glm::length(e.pos) > 1e-6) m_cols.editBed(e.pos, e.reachM);
    m_editSeq = latest;
}

void PlanetWater::groundEdited(const glm::dvec3& worldPos, double radiusM) {
    if (!m_ready) return;
    const glm::dvec3 rel = worldPos - m_center;
    if (!(glm::length(rel) > 1e-6)) return;
    // Con un paso en vuelo, al primer frame libre (cavar ahora obligaría a esperar a la GPU).
    if (m_cols.stepInFlight()) { m_editQueue.emplace_back(rel, radiusM); return; }
    m_cols.editBed(rel, radiusM);
}

#else   // sin el módulo de fluidos: no hay agua dinámica

void PlanetWater::build(const Frame&) {}
void PlanetWater::update(const Frame&) {}
void PlanetWater::chooseResolution(const Frame&) {}
void PlanetWater::applyJobs() {}
void PlanetWater::invalidateViews() {}
const float* PlanetWater::view(uint8_t, uint8_t, uint32_t, uint32_t, uint64_t*, bool*, float*, const uint32_t**) { return nullptr; }
double PlanetWater::cellSizeAt(const glm::dvec3&) const { return 0.0; }
double PlanetWater::cellSizeAt(const glm::dvec3&, double* depth) const { *depth = 0.0; return 0.0; }
double PlanetWater::surfaceAt(const glm::dvec3&) const { return kNaN; }
double PlanetWater::depthAt(const glm::dvec3&) const { return 0.0; }
glm::dvec3 PlanetWater::velocityAt(const glm::dvec3&) const { return glm::dvec3(0.0); }
void PlanetWater::groundEdited(const glm::dvec3&, double) {}
void PlanetWater::startGpu() {}

#endif

} // namespace Haruka::World::Water
