#include "Haruka/Core/Modules.h"   // HARUKA_MOD_FLUIDS: sin el módulo no hay HOS
#include "Haruka/Settings/QualityBudget.h"   // la calidad como presupuesto de ms
#include "Haruka/World/Water/OpenSea.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>

#include "Haruka/Core/AssetPaths.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Physics/Fluid/AirOnWater.h"
#include "Haruka/Physics/Fluid/HosOcean.h"
#include "Haruka/Physics/Fluid/SeaLadder.h"
#include "Haruka/Physics/Fluid/SwellForcing.h"
#include "Haruka/World/Water/PlanetSwell.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/GpuHosOcean.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/World/WeatherSystem.h"
#endif

namespace Haruka::World::Water {

namespace {
constexpr double kPi = 3.141592653589793;
// std140 (todo vec4): ver `lib/open_sea.glsl`.
struct ParamsUBO {
    float anchor[4];          // xyz = ancla relativa al ojo · w = 1 encendido
    float t1[4], t2[4];       // el marco tangente del ancla
    float rot[4];             // x = cos, y = sin del giro trozo ← ancla · z = np · w = —
    float range[4];           // — (eran las bandas activas y el mapa de viento, hasta 04-11)
    float band[OpenSea::kBands][4];    // x = lado del trozo L · yz = desplazamiento del trozo (m) · w = viento U
    float bandK[OpenSea::kBands][4];   // x = largo de onda del pico (m) · y = np de la banda · z = niveles de la escalera
    // Cada nivel de la escalera: [0] = cos, sin del giro nivel ← trozo · desplazamiento (m, en el nivel);
    // [1] = lados Lx, Ly (m) · M (puntos de su malla de dibujo) · dónde empieza en el buffer de la CPU (floats).
    float lvl[OpenSea::kBands * OpenSea::kLevels * 2][4];
};
static_assert(sizeof(ParamsUBO) == 80 + 32 * OpenSea::kBands + 32 * OpenSea::kBands * OpenSea::kLevels,
              "OpenSeaParams descuadrado (std140)");

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
double smoothstep(double a, double b, double x) { const double t = std::clamp((x - a) / (b - a), 0.0, 1.0); return t * t * (3.0 - 2.0 * t); }
std::string stateFile() {
    if (const char* e = std::getenv("HARUKA_HOS_STATE")) return e;
    const std::string root = Core::AssetPaths::projectRoot();
    for (const std::string& p : { (root.empty() ? std::string("bakes/") : root + "bakes/") + "hos_sea.bin",
                                  Renderer::Shader::baseDir() + "water/hos_sea.bin" })
        if (FILE* f = std::fopen(p.c_str(), "rb")) { std::fclose(f); return p; }
    return {};
}
}

struct OpenSea::LadderPending {
    bool state = false, wind = false; std::vector<std::complex<double>> eh, ph; double ts = 0.0; glm::dvec2 U{ 0.0 };
    std::vector<float> swellE;   ///< el oleaje que llega (marco del trozo): con él, el trabajo rehace las tasas del mar de fondo
};

struct OpenSea::Band {
    std::unique_ptr<Renderer::GpuHosOcean> gpu;
    double U = 0.0, L = 0.0, lambdaP = 0.0, clock = 0.0, h = 0.0;   ///< clock: hora de la banda − hora del mundo
    glm::dvec2 off{ 0.0 };   ///< desplazamiento del trozo (m, en el marco del trozo)
    glm::dvec2 windDir{ 1.0, 0.0 };   ///< la dirección del viento que lleva su física (marco del trozo)
    int np = 0;                       ///< el lado de su rellenada (su cota en puntos)
    int resizeTo = 0;                 ///< la malla a la que pasa (0 = ninguna); `asked` = estado pedido a la GPU
    bool asked = false;
    /// El trozo tiene que doblarse (`needsDoublingOf` sobre el estado que vuelve de la GPU, con un subpaso a medias):
    /// se hace con el siguiente estado, como un cambio de malla. `doubleTimes`: cuántas veces de una (A/B 17-11,
    /// `HARUKA_SEA_DOUBLE_AT_ONCE=1`; ver `updateSwell`).
    bool doubling = false;
    int  doubleTimes = 1;
    double stateSeaT = -1e300, stateSeaT0 = 0.0;   ///< la hora del mar del último estado pedido · la del arranque
#ifdef HARUKA_MOD_FLUIDS
    // LA ESCALERA (ver la cabecera): el espejo del grueso, la escalera sobre él, y lo que se dibuja de cada nivel.
    std::unique_ptr<Physics::Fluid::HosOcean> mirror;
    std::unique_ptr<Physics::Fluid::SeaLadder> ladder;
    double mirrorT = -1e300, growT = -1e300;   ///< la última vuelta del estado (reloj del mundo) · el último nivel nuevo
    glm::dvec2 wrap{ 0.0 };   ///< lo que el recentrado ha quitado a `off` (los niveles no son periódicos con el trozo)
    struct Lvl { double c = 1.0, s = 0.0, cx = 0.0, cy = 0.0, Lx = 1.0, Ly = 1.0, cell = 1.0; int M = 0; size_t base = 0; };
    std::array<Lvl, OpenSea::kLevels> lvl{};
    int nLvl = 0;
    // EL TRABAJO DE FONDO (ver `driveLadder`): mientras corre, solo él toca `mirror` y `ladder`. Su foto (`snapJob`)
    // pasa a `snap` al acabar; lo que llega mientras tanto espera aquí.
    struct SnapMode { int ii = 0, jj = 0; std::complex<double> eh, ph; double om = 0.0, kt = 0.0; };
    struct SnapLvl { int N = 0; double Lx = 1.0, Ly = 1.0, C = 1.0, S = 0.0; glm::dvec2 c{ 0.0 }; std::vector<SnapMode> modes; };
    struct Snap { double time = 0.0; std::vector<SnapLvl> lv; };
    Snap snap, snapJob;
    uint64_t rateVer = ~0ull;   ///< las tasas del espejo que ya tiene la GPU (`pushRates`)
    /// Las tasas del MAR DE FONDO (`SwellForcing`, del espejo, en el trabajo) y si son nuevas para la GPU.
    std::vector<double> swA, swB;
    bool swNew = false;
    Physics::Fluid::SwellForcingStats swStats;
    std::array<Physics::Fluid::HosOcean::Fft2, OpenSea::kLevels> fft{};   ///< la de la malla de dibujo de cada nivel
    std::future<void> job;
    bool pendState = false, pendWind = false;
    std::vector<std::complex<double>> pendEh, pendPh;
    double pendTs = 0.0;
    glm::dvec2 pendU{ 0.0 };
#endif
};

OpenSea::OpenSea() = default;
#ifdef HARUKA_MOD_FLUIDS
OpenSea::~OpenSea() { shutdown(); }

bool OpenSea::enabled() {
    // Encendido por defecto desde el 14-11; `HARUKA_WATER_HOS=0` lo apaga para comparar.
    static const bool on = [] { const char* e = std::getenv("HARUKA_WATER_HOS"); return !(e && e[0] == '0'); }();
    return on;
}
bool OpenSea::oneState() {
    static const bool on = [] { const char* e = std::getenv("HARUKA_WATER_ONE_STATE"); return e && e[0] == '1'; }();
    return on;
}

void OpenSea::shutdown() {
    for (auto& b : m_band) if (b && b->job.valid()) b->job.wait();   // el trabajo de la escalera usa la banda
    for (auto& b : m_band) b.reset();
    if (m_dev) {
        for (int i = 0; i < kRing; ++i) {
            if (RHI::valid(m_rbFence[i]) && m_ctx) m_ctx->deleteFence(m_rbFence[i]);
            m_rbFence[i] = {};
            if (RHI::valid(m_rb[i])) { m_dev->destroy(m_rb[i]); m_rb[i] = {}; }
        }
        for (RHI::BufferHandle* h : { &m_paramsUBO, &m_surface, &m_windBuf })
            if (RHI::valid(*h)) { m_dev->destroy(*h); *h = {}; }
    }
    m_dev = nullptr; m_ctx = nullptr; m_ready = false; m_anchored = false;
}

// ── EL ARRANQUE ──────────────────────────────────────────────────────────────────────────────────────
glm::dvec2 OpenSea::cameraWind(const Frame& f) const {
    const glm::dvec3 up = glm::normalize(f.cameraPos - f.planetCenter);
    // `HARUKA_HOS_WIND=<m/s>`: para capturas, la velocidad fija (la dirección sigue siendo la del clima).
    static const double s_forced = [] { const char* e = std::getenv("HARUKA_HOS_WIND"); return e ? std::atof(e) : -1.0; }();
    glm::dvec3 Uw = f.weather ? f.weather->windAt(up) : glm::dvec3(0.0);
    if (s_forced >= 0.0) {
        const double l = glm::length(Uw);
        Uw = (l > 1e-6 ? Uw / l : m_t1) * s_forced;
    }
    const glm::dvec2 ua(glm::dot(Uw, m_t1), glm::dot(Uw, m_t2));
    return { m_rotC * ua.x - m_rotS * ua.y, m_rotS * ua.x + m_rotC * ua.y };
}

glm::dvec2 OpenSea::cameraWindAt(const Frame& f, double tWorld) {
    if (!m_wx || !f.weather || std::abs(tWorld - f.time) < 1.0) return cameraWind(f);
    // La copia del clima, a esa hora (si alguien ha cambiado el ritmo del clima, se vuelve a copiar).
    if (m_wx->timeScale() != f.weather->timeScale() || m_wx->seed() != f.weather->seed()) *m_wx = *f.weather;
    m_wx->setTime(tWorld);
    Frame g = f;
    g.weather = m_wx.get();
    return cameraWind(g);
}

void OpenSea::driveWind(Band& B, const glm::dvec2& Uc) {
    // Si gira más de `kWindTurnDeg` o cambia más de `kWindSpeedRel`, la física lo toma (entre subpasos).
    Renderer::GpuHosOcean& g = *B.gpu;
    const double UcL = glm::length(Uc);
    const bool turn = UcL > 0.3 && glm::dot(Uc / UcL, B.windDir) < std::cos(kWindTurnDeg * kPi / 180.0);
    const bool speed = std::abs(UcL - B.U) > kWindSpeedRel * std::max(B.U, 0.5);
    if (!(turn || speed) || g.inSubstep() || B.asked) return;
    if (UcL > 0.3) B.windDir = Uc / UcL;
    B.U = UcL;
    g.setWind(B.windDir * B.U, Physics::Fluid::AirOnWater::kShelter, Physics::Fluid::AirOnWater::kPhillips);
    B.pendU = B.windDir * B.U; B.pendWind = true;   // al espejo y a la escalera, en su trabajo
}

bool OpenSea::init(RHI::Device* dev, const Frame& f) {
    const std::string path = stateFile();
    using Hos = Physics::Fluid::HosOcean;
    auto hp = std::make_unique<Hos>();   // queda como el ESPEJO del mar (la escalera lo ve)
    Hos& h = *hp;
    if (path.empty() || !h.load(path.c_str())) {
        HARUKA_LOGW("MarAbierto", "sin estado arrancado (HARUKA_HOS_STATE o bakes/hos_sea.bin): no hay mar de viento");
        return false;
    }
    const double U0 = glm::length(h.wind());
    if (!(U0 > 0.5)) return false;
    // La malla: la del estado (256: con 128 no quedaba ninguna ola de menos de 5-20 m y el mar se veía liso, Andoni
    // 27-10), o menos con `HARUKA_HOS_N`; luego la mueve el lazo de ms.
    int nTarget = 256;
    if (const char* e = std::getenv("HARUKA_HOS_N")) nTarget = std::max(16, std::atoi(e));
    m_nMax = nTarget;
    if (const char* e = std::getenv("HARUKA_HOS_BUDGET_MS")) m_budgetMs = std::max(0.05, std::atof(e));
    m_dev = dev;
    m_nLive = nTarget;
    // EL PASADO (ver `kReplayHours`): el mar empieza horas antes, al viento de entonces.
    double replayH = kReplayHours;
    if (const char* e = std::getenv("HARUKA_SEA_REPLAY_H")) replayH = std::max(0.0, std::atof(e));
    if (const char* e = std::getenv("HARUKA_SEA_REPLAY_N")) m_replayN = std::max(16, std::atoi(e));
    if (const char* e = std::getenv("HARUKA_SEA_REPLAY_SUBSTEPS")) m_replaySub = std::max(1, std::atoi(e));
    if (!f.weather) replayH = 0.0;
    if (replayH > 0.0) m_wx = std::make_unique<WeatherSystem>(*f.weather);
    const double tStart = f.time - replayH * 3600.0;
    // El trozo en el mundo, y el giro trozo ← ancla: que el viento del estado arrancado vaya hacia donde soplaba aquí
    // al empezar.
    reanchor(f);
    {
        const glm::dvec3 up = glm::normalize(f.cameraPos - f.planetCenter);
        if (m_wx) m_wx->setTime(tStart);
        const WeatherSystem* wx = m_wx ? m_wx.get() : f.weather;
        const glm::dvec3 Uw = wx ? wx->windAt(up) : glm::dvec3(0.0);
        const double thCam = std::atan2(glm::dot(Uw, m_t2), glm::dot(Uw, m_t1));
        const glm::dvec2 wb = h.wind();
        const double rot = std::atan2(wb.y, wb.x) - thCam;
        m_rotC = std::cos(rot); m_rotS = std::sin(rot);
    }
    while (h.n() > (replayH > 0.0 ? std::min(nTarget, m_replayN) : nTarget)) h.coarsen();
    // AL VIENTO DE ENTONCES (por Froude, exacto), con su dirección y su velocidad de verdad desde aquí.
    const glm::dvec2 Ucam = cameraWindAt(f, tStart);
    const double Us = std::max(glm::length(Ucam), kMinStartU);
    h.froudeScale(Us / U0);
    auto band = std::make_unique<Band>();
    band->U = Us;
    band->windDir = glm::length(Ucam) > 0.3 ? glm::normalize(Ucam) : h.wind() / glm::length(h.wind());
    h.setWind(band->windDir * glm::length(Ucam), Physics::Fluid::AirOnWater::kShelter, Physics::Fluid::AirOnWater::kPhillips);
    band->U = glm::length(Ucam);
    band->gpu = std::make_unique<Renderer::GpuHosOcean>();
    if (!band->gpu->init(dev)) return false;
    band->clock = h.time() - tStart;   // la hora del mar − la del mundo: el mar va `replayH` por detrás
    band->stateSeaT0 = h.time();
    m_live = !(replayH > 0.0);
    m_replayWall = 0.0;
    band->mirror = std::move(hp);
    band->mirrorT = f.time;
    m_band[0] = std::move(band);
    rebuildBand(*m_band[0], *m_band[0]->mirror, true);
    if (!m_band[0]->np) return false;
    // El hueco: el de la malla más fina que puede servir el lazo de ms (la rellenada de m_nMax).
    m_np = std::max(m_band[0]->np, m_band[0]->np * std::max(1, std::max(m_nMax, m_nLive) / std::max(1, m_band[0]->gpu->n())));
    const size_t bytes = (size_t)kBands * 2 * m_np * m_np * 8;   // η y el caudal (vec2 cada uno)
    std::vector<uint8_t> z(bytes, 0);
    m_surface = dev->createBuffer(RHI::BufferUsage::Storage, bytes, z.data(), RHI::BufferMemory::Static);
    for (int i = 0; i < kRing; ++i) m_rb[i] = dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
    m_paramsUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    {   // Las cotas de los niveles de la escalera, a su malla de dibujo más grande.
        const size_t lvlMax = (size_t)kBands * kLevels * (kUp * kLevelNMax) * (kUp * kLevelNMax);
        std::vector<float> z0(lvlMax, 0.0f);
        m_windBuf = dev->createBuffer(RHI::BufferUsage::Storage, z0.size() * 4, z0.data(), RHI::BufferMemory::Dynamic);
    }
    m_eta.assign((size_t)kBands * m_np * m_np, 0.0f);
    m_q.assign((size_t)kBands * m_np * m_np * 2, 0.0f);
    m_time0 = f.time; m_center = f.planetCenter;
    HARUKA_LOGI("MarAbierto", "un mar vivo desde %s (arrancado a %.1f m/s) · empieza %.1f h antes a %.1f m/s (viento entonces %.1f) · malla %d (rellenada %d) · trozo %.0f m",
                path.c_str(), U0, replayH, Us, glm::length(Ucam), m_band[0]->gpu->n(), m_np, m_band[0]->L);
    return true;
}

void OpenSea::rebuildBand(Band& B, Physics::Fluid::HosOcean& h, bool newDomain) {
    // Todo lo que depende del trozo y de la malla, desde el estado `h` (que ya lleva su viento).
    if (B.job.valid()) B.job.wait();   // el trabajo de la escalera usa el espejo y la escalera
    if (!B.gpu->load(h)) { B.np = 0; return; }
    B.L = h.length();
    B.h = 1.9 / h.maxOmega();
    B.np = B.gpu->paddedN();
    B.rateVer = ~0ull;   // la banda nueva no lleva las tasas: se vuelven a dar (`pushRates`)
    B.swA.clear(); B.swB.clear(); B.swNew = true;   // las del mar de fondo eran de otros k: fuera hasta el próximo cálculo
    // El largo de onda del pico, del espectro.
    {
        const auto sp = h.spectrum();
        const int n = h.n();
        double best = -1.0; int bi = 1, bj = 0;
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
            const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
            if (ii == 0 && jj == 0) continue;
            if (sp[(size_t)j * n + i] > best) { best = sp[(size_t)j * n + i]; bi = ii; bj = jj; }
        }
        B.lambdaP = B.L / std::hypot((double)bi, (double)bj);
    }
    // `h` ES el espejo (no se copia: la FFT de un HosOcean apunta a su reparto de hilos). Con OTRO TROZO (doblado, o el
    // primero), la escalera desde cero: sus niveles salen del espectro del padre y su marco de las coordenadas del
    // trozo. Con otra malla en el mismo trozo las olas que ve son las mismas: sigue.
    B.pendState = B.pendWind = false; B.pendEh.clear(); B.pendPh.clear();
    if (!newDomain) return;
    B.ladder.reset();
    B.snap = {}; B.snapJob = {};
    B.nLvl = 0; B.growT = -1e300;
}

// ── EL TROZO EN EL MUNDO ─────────────────────────────────────────────────────────────────────────────
void OpenSea::reanchor(const Frame& f) {
    const glm::dvec3 up = glm::normalize(f.cameraPos - f.planetCenter);
    const glm::dvec3 B = f.planetCenter + up * f.planetRadius;
    if (m_anchored) {
        // El mar sigue igual bajo la cámara: el desplazamiento de cada banda = su coordenada de B ahora.
        const glm::dvec2 a(glm::dot(B - m_anchor, m_t1), glm::dot(B - m_anchor, m_t2));
        const glm::dvec2 ra(m_rotC * a.x - m_rotS * a.y, m_rotS * a.x + m_rotC * a.y);
        for (auto& b : m_band) {
            if (!b) continue;
            glm::dvec2 q = ra + b->off;
            const glm::dvec2 cut = b->L * glm::floor(q / b->L);
            q -= cut;
            b->off = q;
            b->wrap += cut;   // los niveles siguen donde estaban (ver `bakeLevels`)
        }
    }
    m_anchor = B;
    m_t1 = glm::normalize(std::abs(up.y) < 0.99 ? glm::cross(up, glm::dvec3(0, 1, 0)) : glm::cross(up, glm::dvec3(1, 0, 0)));
    m_t2 = glm::cross(up, m_t1);
    m_anchored = true;
}

bool OpenSea::swellReady() const { return !m_swell || m_swell->ready(); }

double OpenSea::colOwn(double colCellM, double depthM, double lambdaM) {
    if (!(colCellM > 0.0) || !(depthM > 0.0)) return 0.0;   // sin columnas (o seco) aquí: todo es del mar abierto
    const double lam = std::max(lambdaM, 1e-3);
    return 1.0 - smoothstep(0.125, 0.25, colCellM / lam);
}

double OpenSea::elevationAt(const glm::dvec3& worldPos, double colCellM, double depthM) const {
    if (!m_ready || !m_anchored || !m_live) return 0.0;   // poniéndose al día: aún no hay mar que nadar
    const glm::dvec2 a(glm::dot(worldPos - m_anchor, m_t1), glm::dot(worldPos - m_anchor, m_t2));
    const glm::dvec2 ra(m_rotC * a.x - m_rotS * a.y, m_rotS * a.x + m_rotC * a.y);
    const Band& B = *m_band[0];
    const int np = B.np;
    const glm::dvec2 q = (ra + B.off) / B.L * (double)np - 0.5;
    const double ix = std::floor(q.x), iy = std::floor(q.y), u = q.x - ix, v = q.y - iy;
    const float* e = m_eta.data();
    auto at = [&](long x, long y) { x = ((x % np) + np) % np; y = ((y % np) + np) % np; return (double)e[(size_t)y * np + x]; };
    const long x0 = (long)ix, y0 = (long)iy;
    const double coarse = (at(x0, y0) * (1 - u) + at(x0 + 1, y0) * u) * (1 - v) + (at(x0, y0 + 1) * (1 - u) + at(x0 + 1, y0 + 1) * u) * v;
    if (oneState()) return drawWeight(colCellM, depthM, B.lambdaP) >= 0.5 ? coarse : 0.0;
    // Los niveles de la escalera, enteros (la colisión; el dibujo los deja donde el píxel no los resuelve).
    double fix = 0.0;
    if (PlanetSwell::fixedAnalytic()) {   // el montaje de test analítico, con el mismo reparto de dueño (ver `fixedAnalyticAt`)
        glm::dvec3 q(0.0);
        fixedAnalyticAt(worldPos, depthM, fix, q);
        fix *= drawWeight(colCellM, depthM, fixedLambdaP());
    }
    return drawWeight(colCellM, depthM, B.lambdaP) * coarse + levelsEta(0, ra + B.off, 0.0) + fix;
}

OpenSea::ElevDebug OpenSea::elevationDebug(const glm::dvec3& worldPos, double colCellM, double depthM) const {
    ElevDebug d;
    d.live = m_ready && m_anchored && m_live;
    d.swellLp = m_swellLp; d.swellHs = m_swellHs;
    if (!d.live) return d;
    const State st = stateAt(worldPos);
    d.coarse = st.eta; d.lambdaP = st.lambdaP;
    d.drawW = drawWeight(colCellM, depthM, m_band[0]->lambdaP);
    const glm::dvec2 a(glm::dot(worldPos - m_anchor, m_t1), glm::dot(worldPos - m_anchor, m_t2));
    const glm::dvec2 ra(m_rotC * a.x - m_rotS * a.y, m_rotS * a.x + m_rotC * a.y);
    d.levels = levelsEta(0, ra + m_band[0]->off, 0.0);
    return d;
}

bool OpenSea::swellSpectrumAt(const glm::dvec3& dir, std::vector<float>& E, Physics::Fluid::SpectralGrid& grid) const {
    if (!m_swell || !m_swell->ready()) return false;
    grid = m_swell->grid();
    return m_swell->spectrumAt(dir, E);
}

OpenSea::State OpenSea::stateAt(const glm::dvec3& worldPos) const {
    State st;
    if (!m_ready || !m_anchored || !m_live) return st;
    const glm::dvec2 a(glm::dot(worldPos - m_anchor, m_t1), glm::dot(worldPos - m_anchor, m_t2));
    const glm::dvec2 ra(m_rotC * a.x - m_rotS * a.y, m_rotS * a.x + m_rotC * a.y);
    glm::dvec2 qTile(0.0);
    const Band& B = *m_band[0];
    const int np = B.np;
    const glm::dvec2 q = (ra + B.off) / B.L * (double)np - 0.5;
    const double ix = std::floor(q.x), iy = std::floor(q.y), u = q.x - ix, v = q.y - iy;
    const float* e = m_eta.data();
    const float* qq = m_q.data();
    // Potencia de 2 (lo normal: la rellenada de la FFT): con máscara, que en complemento a 2 es lo mismo.
    const bool pow2 = (np & (np - 1)) == 0;
    auto wrap = [np, pow2](long x) { return pow2 ? (x & (long)(np - 1)) : ((x % np) + np) % np; };
    auto idx = [&](long x, long y) { return (size_t)wrap(y) * np + (size_t)wrap(x); };
    const long x0 = (long)ix, y0 = (long)iy;
    const size_t c00 = idx(x0, y0), c10 = idx(x0 + 1, y0), c01 = idx(x0, y0 + 1), c11 = idx(x0 + 1, y0 + 1);
    const double k00 = (1 - u) * (1 - v), k10 = u * (1 - v), k01 = (1 - u) * v, k11 = u * v;
    st.eta = e[c00] * k00 + e[c10] * k10 + e[c01] * k01 + e[c11] * k11;
    for (int d = 0; d < 2; ++d)
        qTile[d] = qq[2 * c00 + d] * k00 + qq[2 * c10 + d] * k10 + qq[2 * c01 + d] * k01 + qq[2 * c11 + d] * k11;
    // Del marco del trozo al del ancla (el giro al revés) y al mundo.
    const glm::dvec2 qa(m_rotC * qTile.x + m_rotS * qTile.y, -m_rotS * qTile.x + m_rotC * qTile.y);
    st.Q = qa.x * m_t1 + qa.y * m_t2;
    st.lambdaP = B.lambdaP;
    st.valid = true;
    if (PlanetSwell::fixedAnalytic()) {   // el montaje de test analítico (ver `fixedAnalyticAt`)
        double e = 0.0; glm::dvec3 q(0.0);
        fixedAnalyticAt(worldPos, -1.0, e, q);
        st.eta += e; st.Q += q; st.lambdaP = std::max(st.lambdaP, fixedLambdaP());
    }
    return st;
}

double OpenSea::fixedLambdaP() const {
    const double T = PlanetSwell::fixedPeakPeriod();
    return T > 0.0 ? 9.81 * T * T / (2.0 * kPi) : 0.0;
}

void OpenSea::fixedAnalyticAt(const glm::dvec3& p, double depthM, double& eta, glm::dvec3& Q) const {
    eta = 0.0; Q = glm::dvec3(0.0);
    const auto& waves = PlanetSwell::fixedWaves();
    if (waves.empty()) return;
    double h = depthM;
    if (!(h > 0.0)) h = m_bedFn ? m_seaLevelM - m_bedFn(glm::normalize(p - m_center)) : 1e4;
    h = std::max(h, 0.05);
    const glm::dvec2 x(glm::dot(p - m_anchor, m_fixE), glm::dot(p - m_anchor, m_fixN));
    const double g = 9.81;
    for (const auto& w : waves) {
        // k con el calado (Fenton, explícita) y el asomeramiento √(cg∞/cg) — como `lib/sea_waves.glsl`.
        const double k0 = w.omega * w.omega / g, k = k0 / std::pow(std::tanh(std::pow(k0 * h, 0.75)), 2.0 / 3.0);
        const double kh = std::min(k * h, 20.0), cg = 0.5 * (w.omega / k) * (1.0 + 2.0 * kh / std::sinh(2.0 * kh));
        const double A = w.a * std::min(std::sqrt((0.5 * g / w.omega) / std::max(cg, 1e-4)), 2.0);
        const double c = std::cos(k * glm::dot(w.dir, x) - w.omega * m_now + w.phase);
        eta += A * c;
        Q += (A * (w.omega / k) * c) * (w.dir.x * m_fixE + w.dir.y * m_fixN);
    }
}

double OpenSea::seaWind() const { return m_ready ? m_band[0]->U : 0.0; }
int OpenSea::activeBands() const { return m_ready ? kBands : 0; }
double OpenSea::bandLength(int b) const { return m_ready && b >= 0 && b < kBands ? m_band[b]->L : 0.0; }

// ── CADA FRAME ───────────────────────────────────────────────────────────────────────────────────────
void OpenSea::update(const Frame& f) {
    if (m_failed || !f.ctx) return;
    ++m_frameNo;
    RHI::Device* dev = RHI::device();
    if (!m_ready) {
        if (!dev || !init(dev, f)) { m_failed = true; shutdown(); return; }
        m_ready = true;
    }
    m_ctx = f.ctx;
    m_center = f.planetCenter;
    m_now = f.time;
    m_bedFn = f.bed; m_seaLevelM = f.seaLevelM;
    {   // el marco de las ondas del montaje de test (este y norte junto a la cámara)
        const glm::dvec3 up = glm::normalize(f.cameraPos - f.planetCenter);
        glm::dvec3 east = glm::cross(glm::dvec3(0, 1, 0), up);
        east = glm::length(east) > 1e-9 ? glm::normalize(east) : m_t1;
        m_fixE = east; m_fixN = glm::cross(up, east);
    }
    updateSwell(f);
    {   // Recentrar cuando el punto de la superficie bajo la cámara se aleja del ancla.
        const glm::dvec3 below = f.planetCenter + glm::normalize(f.cameraPos - f.planetCenter) * f.planetRadius;
        if (glm::length(below - m_anchor) > kReanchorM) reanchor(f);
    }
    const glm::dvec3 up = glm::normalize(f.cameraPos - f.planetCenter);
    // EL VIENTO DE LA FÍSICA DEL MAR: el del clima junto a la cámara, velocidad y dirección (marco del trozo).
    const glm::dvec2 Uc = cameraWind(f);
    const double UcL = glm::length(Uc);

    const size_t gridBytes = (size_t)m_np * m_np * 8, bandBytes = 2 * gridBytes;
    double ladderS = 0.0;
    m_lvl.clear();   // las cotas de los niveles, seguidas, banda a banda (`bakeLevels`)
    for (int b = 0; b < kBands; ++b) {
        Band& B = *m_band[b];
        Renderer::GpuHosOcean& g = *B.gpu;
        g.refreshRates();
        const double t = f.time + B.clock;               // la hora del mar que toca ver ahora
        const bool behind = g.time() < t - kCatchUpS;    // la física va por detrás (al llegar, o tras una pausa)
        // EL ESTADO DE VUELTA: para el espejo de la escalera (cada `kMirrorS`; en el pasado, cada `kReplayStateS` de
        // mar) y para REHACER el mar (el lazo de ms cambia la malla; o el trozo se dobla porque el mar ha crecido):
        // acabar el subpaso en curso, pedir el estado, y rehacer la banda con él. Una petición a la vez.
        const bool rebuild = B.resizeTo || B.doubling;
        const bool due = behind ? g.time() - B.stateSeaT >= kReplayStateS : f.time - B.mirrorT >= kMirrorS;
        if (!B.asked && !g.inSubstep() && (rebuild || due)) {
            B.asked = g.requestState(f.ctx);
            if (B.asked) B.stateSeaT = g.time();
        } else if (B.asked) {
            std::vector<std::complex<double>> eh, ph; double ts = 0.0;
            const int r = g.pollState(f.ctx, eh, ph, ts);
            if (r == 1) {
                B.asked = false;
                B.mirrorT = f.time;
                // ¿Ha crecido el mar más que su trozo? (la regla del arranque; amainando no pasa nunca).
                // ⚠️ Si el estado es sobre todo MAR DE FONDO (ya puesto, ver `initSwellModes`), mandan sus reglas: le bastan
                // `kSwellHoldWaves` olas y el trozo no pasa de `kSwellMaxL` (`updateSwell`). Con la del viento (N/16 olas: 16 en
                // malla 256) el trozo seguía doblándose tras ponerlo, hasta 4,5-6,7 km (17-11, `OpenSeaStartup`).
                // Por VARIANZA, no por pico: el modo más alto de la malla cae a ola más larga que λp del espectro (E(kx,ky) =
                // E(k,θ)/k, y con ruido): 155-232 m para λp 107 m (19-11), así que comparar picos nunca acertaba.
                double var = 0.0;
                for (size_t c = 1; c < eh.size(); ++c) var += std::norm(eh[c]);
                const double swellVar = (m_swellHs / 4.0) * (m_swellHs / 4.0);
                const bool swellPeak = b == 0 && m_swellHs > kSwellMinHs && m_swellLp > 0.0 && swellVar >= 0.5 * var;
                const bool tooFine = kPi * g.n() / B.L * 4.0 * std::sqrt(var) > kKhLimit;   // la validez de la serie manda siempre
                const bool grow = !B.resizeTo && (!swellPeak || tooFine) &&
                                  Physics::Fluid::HosOcean::needsDoublingOf(eh, g.n(), B.L, g.n() / kDoublePeakDiv, kKhLimit);
                if ((rebuild || grow) && !g.inSubstep()) {
                    const int n0 = g.n(); const double L0 = B.L;
                    const bool twice = B.doubling || grow;
                    resizeBand(B, eh, ph, ts, B.resizeTo ? B.resizeTo : g.n(), twice ? (B.doubling ? std::max(1, B.doubleTimes) : 1) : 0);
                    if (twice) HARUKA_LOGI("MarAbierto", "el mar ha crecido: trozo %.0f -> %.0f m (malla %d -> %d) · ola de pico %.1f m · viento %.1f m/s%s",
                                           L0, B.L, n0, g.n(), B.lambdaP, B.U, behind ? " (en el pasado)" : "");
                    B.doubling = false; B.doubleTimes = 1;
                } else {
                    if (grow) B.doubling = true;   // con un subpaso a medias: con el siguiente estado
                    if (m_live) { B.pendEh = std::move(eh); B.pendPh = std::move(ph); B.pendTs = ts; B.pendState = true; }   // al espejo
                }
            } else if (r < 0) B.asked = false;
        }
        if (behind) {
            // EL PASADO: subpasos enteros, muchos por frame, con el viento que hubo a la hora del mar (uno por frame:
            // el viento de la GPU no se cambia entre pases de un mismo frame).
            if (!g.inSubstep()) driveWind(B, cameraWindAt(f, g.time() - B.clock));
            for (int k = 0; k < m_replaySub && !B.asked && !B.resizeTo && !B.doubling; ++k) {
                if (!g.inSubstep()) {
                    if (g.time() >= t - kCatchUpS || g.time() - B.stateSeaT >= kReplayStateS) break;
                    g.beginSubstep(B.h);
                }
                g.recordPasses(f.ctx, g.passesLeft());
            }
            m_replayWall += f.dt;
        } else {
            if (!m_live) {   // AL DÍA: se dibuja, y a la malla del juego (afinar es exacto; `resizeBand` mira la validez)
                m_live = true;
                HARUKA_LOGI("MarAbierto", "el mar esta al dia: %.1f h de su pasado en %.1f s de juego (%.1f h saltadas por no caber; malla %d, trozo %.0f m, viento %.1f m/s)",
                            (g.time() - B.stateSeaT0) / 3600.0, m_replayWall, m_replayCutS / 3600.0, g.n(), B.L, B.U);
                if (g.n() != m_nLive) B.resizeTo = m_nLive;
            }
            driveWind(B, Uc);
            // A GOTEO: la física un paso por delante de lo que se ve; el subpaso en curso tiene que acabar antes
            // de que la hora llegue al estado de ahora.
            if (!B.resizeTo && !B.doubling && !g.inSubstep() && g.time() < t + B.h) g.beginSubstep(B.h);
            if (g.inSubstep()) {
                const int framesLeft = std::max(1, (int)std::floor((g.time() - t) / std::max(f.dt, 1e-3)));
                g.recordPasses(f.ctx, (g.passesLeft() + framesLeft - 1) / framesLeft);
            }
        }
        const double tShow = t;
        g.display(f.ctx, tShow, m_surface, (size_t)b * bandBytes);
        const auto c0 = std::chrono::steady_clock::now();
        if (m_live) { driveLadder(B, b, tShow); bakeLevels(B, tShow); }
        ladderS += std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count();
    }
    m_ladderMs = 1e3 * ladderS;   // lo que paga el frame (el trabajo de fondo, aparte)

    // La vuelta a la CPU (la colisión), sin esperar: la más vieja del anillo que ya acabó.
    for (int k = 0; k < kRing; ++k) {
        const int i = (m_rbHead + k) % kRing;
        if (!RHI::valid(m_rbFence[i]) || !f.ctx->waitFence(m_rbFence[i], 0)) continue;
        f.ctx->deleteFence(m_rbFence[i]); m_rbFence[i] = {};
        if (const float* p = (const float*)dev->mappedData(m_rb[i])) {
            const size_t NP = (size_t)m_np * m_np;   // el hueco; la banda ocupa np_b² η y detrás np_b² caudal
            for (int b = 0; b < kBands; ++b) {
                const size_t nb = (size_t)m_band[b]->np * m_band[b]->np;
                const float* src = p + (size_t)b * NP * 4;
                float* dst = m_eta.data() + (size_t)b * NP;
                for (size_t c = 0; c < nb; ++c) dst[c] = src[2 * c];
                std::copy(src + 2 * nb, src + 4 * nb, m_q.begin() + (long)((size_t)b * NP * 2));
            }
        }
    }
    if (!RHI::valid(m_rbFence[m_rbHead])) {
        // Solo lo que usa cada banda (η y caudal de SU malla), no el hueco entero: con el hueco de 512² eran ~8 MB
        // por frame fuera la malla que fuera (el coste fijo que el lazo de ms no podía bajar, 27-10).
        for (int b = 0; b < kBands; ++b)
            f.ctx->copyBuffer(m_surface, m_rb[m_rbHead], (size_t)b * bandBytes, (size_t)b * bandBytes,
                              (size_t)m_band[b]->np * m_band[b]->np * 16);
        m_rbFence[m_rbHead] = f.ctx->signalFence();
        m_rbHead = (m_rbHead + 1) % kRing;
    }
    writeParams(f);
    lodLoop(f);
    // Las cotas de la escalera, CADA frame: en Vulkan un buffer Dynamic lleva una copia por frame en vuelo, y subido
    // solo al cambiar, las otras copias se quedaban viejas (lo mismo que pasaba con el mapa de viento, 27-10).
    if (!m_lvl.empty()) m_dev->updateBuffer(m_windBuf, 0, m_lvl.size() * 4, m_lvl.data());

    if (f.time - m_logT > 5.0) {
        m_logT = f.time;
        // La cota que ve la colisión alrededor de la cámara (con fondo hondo): RMS y máximo de 64 puntos.
        double s2 = 0.0, mx = 0.0;
        for (int k = 0; k < 64; ++k) {
            const glm::dvec3 p = f.planetCenter + up * f.planetRadius + (double)(k % 8) * 3.1 * m_t1 + (double)(k / 8) * 2.7 * m_t2;
            const double e = stateAt(p).eta;
            s2 += e * e; mx = std::max(mx, std::abs(e));
        }
        const Band& B0 = *m_band[0];
        HARUKA_LOGI("MarAbierto", "viento aqui %.1f m/s (el del mar %.1f) · trozo %.0f m, malla %d, ola de pico %.1f m · "
                    "%.2f ms de GPU (presupuesto %.2f) · cota junto a la camara rms %.3f m, max %.3f m · escalera %d niveles, %.2f ms CPU, %s",
                    UcL, B0.U, B0.L, B0.gpu->n(), B0.lambdaP,
                    m_lastAvgMs, m_budgetMs, std::sqrt(s2 / 64.0), mx, ladderLevels(0), m_ladderMs,
                    B0.gpu->bandRatesOn() ? "tasas al grueso" : "sin tasas al grueso");
        if (m_swell)
            HARUKA_LOGI("MarAbierto", "mar de fondo: %s · Hs %.2f m, T %.1f s, ola de %.0f m, hacia %.0f° desde el este · en el trozo: "
                        "cabe Hs %.2f, el estado tiene %.2f · %d olas con tasa (espejo N %d, GPU N %d)",
                        m_swell->ready() ? "listo" : "arrancando", m_swellHs, m_swellTp, m_swellLp, m_swellDirDeg,
                        m_swellTargetHs, m_swellStateHs, m_swellForced, B0.mirror ? B0.mirror->n() : 0, B0.gpu->n());
    }
}

void OpenSea::lodLoop(const Frame& f) {
    for (const auto& sc : m_dev->gpuScopes())
        if (sc.name == "agua.marAbierto") { m_winMs += sc.ms; ++m_winN; }
    m_winT += f.dt;
    if (m_winT < kLodWindowS) return;
    const double avg = m_winN > 0 ? m_winMs / m_winN : -1.0;   // GL no tiene timestamps: sin medida, quieto
    m_winMs = 0.0; m_winN = 0; m_winT = 0.0;
    if (avg < 0.0) return;
    m_lastAvgMs = avg;
    if (!m_live) {
        // PONIÉNDOSE AL DÍA (ver `kReplayHours`): cuántos subpasos por frame, por el presupuesto de la carga.
        m_replaySub = std::clamp((int)std::lround(m_replaySub * kReplayBudgetMs / std::max(avg, 1e-3)), 4, 512);
        // ¿CABE lo que falta en lo que queda de carga? (ver `kReplayWallS`). Ritmo = mar avanzado en la ventana.
        Band& B = *m_band[0];
        const double seaNow = B.gpu->time();
        if (m_replaySeaT0 >= 0.0 && seaNow > m_replaySeaT0) {
            const double rate = (seaNow - m_replaySeaT0) / kLodWindowS;            // s de mar por s de juego
            const double left = (f.time + B.clock) - seaNow;                         // lo que falta
            const double wallLeft = std::max(kReplayWallS - m_replayWall, kLodWindowS);
            if (left > rate * wallLeft * 1.05) {
                const double cut = left - rate * wallLeft;
                for (int b = 0; b < kBands; ++b) m_band[b]->clock -= cut;           // la hora del mundo salta `cut`
                m_replayCutS += cut;
                HARUKA_LOGI("MarAbierto", "el pasado no cabe en %.0f s de carga: a %.0f s de mar por segundo, se saltan %.1f h "
                            "del medio (quedan %.1f h; trozo %.0f m, viento %.1f m/s)",
                            kReplayWallS, rate, cut / 3600.0, (left - cut) / 3600.0, B.L, B.U);
            }
        }
        m_replaySeaT0 = seaNow;
        return;
    }
    if (f.time - m_lastResize < kLodCooldownS) return;
    for (int b = 0; b < kBands; ++b) if (m_band[b]->resizeTo || m_band[b]->doubling) return;   // uno a la vez
    // La banda más cara es la de menos viento (trozo pequeño: su ola más corta va deprisa y pide subpasos
    // cortos); la que más se ve, la de más viento.
    // El presupuesto: el de siempre por la calidad del agua (`Settings::waterBudgetScale`); `HARUKA_HOS_BUDGET_MS` manda.
    static const bool s_budgetEnv = std::getenv("HARUKA_HOS_BUDGET_MS") != nullptr;
    if (!s_budgetEnv) m_budgetMs = kHosBudgetMs * Settings::waterBudgetScale();
    if (avg > 1.15 * m_budgetMs) {
        for (int b = 0; b < kBands; ++b) {
            const int n = m_band[b]->gpu->n();
            if (n > kMinN) { m_band[b]->resizeTo = n / 2; m_lastResize = f.time;
                HARUKA_LOGI("MarAbierto", "lazo de ms: %.2f ms de GPU (presupuesto %.2f) · malla %d -> %d", avg, m_budgetMs, n, n / 2);
                return; }
        }
    } else if (avg * kUpCost < m_budgetMs) {
        // Solo si la malla doble CABE: con un mar, 128 (0,36 ms) ↔ 256 (1,3 ms) con presupuesto 1 no tenía punto
        // quieto y saltaba cada 3 s (medido en el juego 04-11), rehaciendo el mar cada vez.
        for (int b = kBands - 1; b >= 0; --b) {
            const int n = m_band[b]->gpu->n();
            if (n < m_nMax) { m_band[b]->resizeTo = n * 2; m_lastResize = f.time;
                HARUKA_LOGI("MarAbierto", "lazo de ms: %.2f ms de GPU (presupuesto %.2f) · malla %d -> %d", avg, m_budgetMs, n, n * 2);
                return; }
        }
    }
}

void OpenSea::resizeBand(Band& B, std::vector<std::complex<double>>& eh, std::vector<std::complex<double>>& ph, double t, int n,
                         int doublings) {
    const bool twice = doublings > 0;
    // El mar rehecho con su propio estado (de la GPU), sobre el ESPEJO (ver `rebuildBand`): engrosado o afinado EXACTO
    // en los modos que quedan, y si `twice`, con el trozo doblado (el campo de L es periódico en 2L: no se mueve).
    if (B.job.valid()) B.job.wait();
    auto& h = *B.mirror;
    const int n0 = (int)std::lround(std::sqrt((double)eh.size()));
    while (h.n() > n0) h.coarsen();
    while (h.n() < n0) h.refine();
    h.setSpectralState(eh, ph, t, false);
    h.setWind(B.windDir * B.U, Physics::Fluid::AirOnWater::kShelter, Physics::Fluid::AirOnWater::kPhillips);
    while (h.n() > n) h.coarsen();
    while (h.n() < n) h.refine();
    for (int d = 0; d < doublings; ++d) {
        h.doubleDomain();
        // Los modos nuevos (el campo de L es periódico en 2L) son CERO exacto: una tasa no los mueve. La semilla de un
        // mar que nunca es un espejo, para que el mar de fondo (o el viento) los pueda levantar.
        Physics::Fluid::seedQuietModes(h, 1e-6, 0x5EA5EEDull ^ (uint64_t)std::lround(h.length()));
    }
    // EL MAR DE FONDO QUE YA HABÍA LLEGADO (ver `initSwellModes`): cada vez que la banda se rehace (al doblarse para
    // que quepa, o la primera vez que el oleaje está listo), las olas con menos energía que la que llega la toman.
    if (m_swell && m_swell->ready() && !m_swellE.empty() && m_swellHs > kSwellMinHs) {
        std::vector<double> dA, dB;
        const auto pre = Physics::Fluid::swellRates(m_swell->grid(), m_swellE.data(), h, kSwellTauMinS, dA, dB);
        double var0 = 0.0;
        for (size_t c = 1; c < h.etaHat().size(); ++c) var0 += std::norm(h.etaHat()[c]);
        const int put = Physics::Fluid::initSwellModes(m_swell->grid(), m_swellE.data(), h, 0x5E11ull ^ (uint64_t)m_frameNo);
        const auto post = Physics::Fluid::swellRates(m_swell->grid(), m_swellE.data(), h, kSwellTauMinS, dA, dB);
        double var = 0.0;
        for (size_t c = 1; c < h.etaHat().size(); ++c) var += std::norm(h.etaHat()[c]);
        HARUKA_LOGI("MarAbierto", "mar de fondo en el estado: %d olas puestas (trozo %.0f m, malla %d) · Hs %.2f -> %.2f m · "
                    "en la banda: cabe %.2f, tenia %.2f, tiene %.2f · llega %.2f",
                    put, h.length(), h.n(), 4.0 * std::sqrt(var0), 4.0 * std::sqrt(var), pre.targetHs, pre.stateHs, post.stateHs, m_swellHs);
        m_swellKicked = true;
    }
    // LA VALIDEZ: ninguna malla con k_máx·Hs > kKhLimit (la serie de orden 3 diverge en la escala de la malla:
    // medido, revienta). Afinar un mar grande hasta la malla del juego puede pasarse: se queda en la que vale.
    {
        double var = 0.0;
        const auto& ehh = h.etaHat();
        for (size_t c = 1; c < ehh.size(); ++c) var += std::norm(ehh[c]);
        const double hs = 4.0 * std::sqrt(var);
        while (h.n() > 16 && kPi * h.n() / h.length() * hs > kKhLimit) h.coarsen();
    }
    B.resizeTo = 0; B.asked = false;
    rebuildBand(B, h, twice);
}

// ── LA ESCALERA DE LUPAS (F4) ────────────────────────────────────────────────────────────────────────
void OpenSea::feedMirror(Band& B, const std::vector<std::complex<double>>& eh, const std::vector<std::complex<double>>& ph,
                         double ts) {
    // El estado de verdad (de la GPU, a su hora `ts`) al espejo, llevado a la hora de la escalera (lineal: solo lo
    // que da el marco; lo demás solo se mira en energía, que lo lineal no cambia). Sin FFT: el espejo no dibuja.
    auto& m = *B.mirror;
    const int n = (int)std::lround(std::sqrt((double)eh.size()));
    while (m.n() > n) m.coarsen();
    while (m.n() < n) m.refine();
    const double tm = m.time();
    m.setSpectralState(eh, ph, ts, false);
    const double kc = B.ladder && B.ladder->levels() ? B.ladder->level(0).frameKMax() * (1.0 + 1e-9) : 0.0;
    m.carryLinear(tm - ts, kc);
}

void OpenSea::driveLadder(Band& B, int b, double t) {
    if (B.job.valid()) {
        if (B.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        B.job.get();
        std::swap(B.snap, B.snapJob);
        pushRates(B);   // la escalera está parada: se puede leer el espejo
    }
    // Va un paso por delante de lo que se ve: hasta que lo que se ve no lo alcanza, nada.
    if (B.ladder && B.ladder->levels() && B.mirror->time() > t) return;
    const double target = t + kLadderDt;
    // Lo pendiente se lo lleva el trabajo (el frame sigue escribiendo en `pend*` mientras corre).
    auto pend = std::make_shared<LadderPending>();
    pend->state = B.pendState; pend->wind = B.pendWind;
    pend->eh = std::move(B.pendEh); pend->ph = std::move(B.pendPh); pend->ts = B.pendTs; pend->U = B.pendU;
    B.pendState = B.pendWind = false; B.pendEh.clear(); B.pendPh.clear();
    if (!m_swellE.empty() && m_now - m_swellT >= kSwellEveryS) { pend->swellE = m_swellE; m_swellT = m_now; }
    B.job = Core::Jobs::jobs().submit(Core::Jobs::Priority::Background,
                                      [this, &B, b, target, pend] { ladderJob(B, b, target, *pend); });
}

void OpenSea::pushRates(Band& B) {
    // F4b: lo que el nivel 0 dejó en el espejo (su banda y sus tasas, `FineSea::exchange`) al grueso de la GPU, y las
    // del MAR DE FONDO (`SwellForcing`), solo si cambió algo. Las dos van en las MISMAS tasas por ola: donde la
    // escalera da una (su banda, lo corto), manda ella; en el resto, el mar de fondo. Con otra malla en la GPU que en
    // el espejo (justo tras el lazo de ms), ninguna: si no, el grueso apagaría sus fuentes sin recibir las de fuera.
    const auto& m = *B.mirror;
    const bool ladderNew = m.bandRatesVersion() != B.rateVer;
    if (!ladderNew && !B.swNew) return;
    B.rateVer = m.bandRatesVersion();
    B.swNew = false;
    auto& g = *B.gpu;
    const size_t NN = (size_t)g.n() * g.n();
    if (m.n() != g.n()) { g.setForeignBand(0.0, 0.0); g.setBandRates({}, {}); return; }
    std::vector<double> ra, rb;
    double lo = 0.0, hi = 0.0;
    if (m.bandRatesA().size() == NN) { ra = m.bandRatesA(); rb = m.bandRatesB(); m.foreignBand(lo, hi); }
    if (B.swA.size() == NN) {
        if (ra.empty()) { ra.assign(NN, 0.0); rb.assign(NN, 0.0); }
        for (size_t c = 0; c < NN; ++c) {
            if (ra[c] == 0.0) ra[c] = B.swA[c];
            if (rb[c] == 0.0) rb[c] = B.swB[c];
        }
    }
    if (ra.empty()) { g.setForeignBand(0.0, 0.0); g.setBandRates({}, {}); return; }
    g.setBandRates(ra, rb);
    g.setForeignBand(lo, hi);
}

void OpenSea::updateSwell(const Frame& f) {
    // EL OLEAJE DEL PLANETA: arranca (días de pasado, de fondo) con el lecho del planeta como océano, y se mantiene al
    // día con el reloj del CLIMA (el del mundo; el del mar es otro).
    if (!f.bed || !f.weather) return;
    if (!m_swell) {
        m_swell = std::make_unique<PlanetSwell>();
        PlanetSwell::Config c;
        c.radius = f.planetRadius;
        m_swell->init(c, PlanetSwell::oceanFromBed(f.bed));
        m_swell->setParallel([](size_t n, const std::function<void(size_t)>& fn) {
            Core::Jobs::jobs().parallelFor(0, n, fn, Core::Jobs::Priority::Background);
        });
    }
    m_swell->update(*f.weather, f.weather->time());
    // El montaje de test ANALÍTICO: el mar abierto no lleva el mar de fondo (lo dan las ondas de `fixedAnalyticAt` en las consultas);
    // el espectro sigue sirviéndose a los niveles del líquido (`swellSpectrumAt`), como en el juego.
    if (PlanetSwell::fixedAnalytic()) return;
    if (!m_swell->ready() || !m_live || !m_band[0]) return;
    if (f.time - m_swellT < kSwellEveryS && !m_swellE.empty()) return;
    // El espectro que llega a la cámara, del marco del planeta (θ desde el ESTE) al del trozo: el este y el norte de
    // aquí, llevados al trozo como el viento (`cameraWind`). Si el norte no queda a +90° del este, el trozo es de la
    // otra mano y el espectro va en espejo.
    const glm::dvec3 up = glm::normalize(f.cameraPos - f.planetCenter);
    glm::dvec3 east = glm::cross(glm::dvec3(0, 1, 0), up);
    east = glm::length(east) > 1e-9 ? glm::normalize(east) : m_t1;
    const glm::dvec3 north = glm::cross(up, east);
    auto toPatch = [&](const glm::dvec3& v) {
        const glm::dvec2 a(glm::dot(v, m_t1), glm::dot(v, m_t2));
        return glm::dvec2(m_rotC * a.x - m_rotS * a.y, m_rotS * a.x + m_rotC * a.y);
    };
    const glm::dvec2 ep = toPatch(east), np = toPatch(north);
    const double ae = std::atan2(ep.y, ep.x);
    const bool mirror = (ep.x * np.y - ep.y * np.x) < 0.0;
    std::vector<float> Ew;
    if (!m_swell->spectrumAt(up, Ew)) return;
    const auto& grid = m_swell->grid();
    m_swellE.assign(Ew.size(), 0.0f);
    Physics::Fluid::rotateSpectrum(grid, Ew.data(), mirror ? ae : -ae, m_swellE.data(), mirror ? -1 : 1);
    const auto st = m_swell->statsAt(up);
    m_swellHs = st.Hs; m_swellTp = st.fp > 0.0 ? 1.0 / st.fp : 0.0; m_swellDirDeg = st.meanDir * 180.0 / kPi;
    m_swellLp = Physics::Fluid::spectrumPeakWavelength(grid, m_swellE.data());
    m_swellTargetHs = m_band[0]->swStats.targetHs; m_swellStateHs = m_band[0]->swStats.stateHs;
    m_swellForced = m_band[0]->swStats.forced;
    // La primera vez que hay oleaje y el trozo ya le vale: un rehecho de la banda con su misma malla, para ponerlo.
    if (!m_swellKicked && m_swellHs > kSwellMinHs && !m_band[0]->doubling && !m_band[0]->resizeTo &&
        m_band[0]->L >= kSwellHoldWaves * m_swellLp) {
        m_band[0]->resizeTo = m_band[0]->gpu->n();
        m_swellKicked = true;
    }
    // QUE QUEPA: el trozo se dobla (exacto, como cuando el mar crece) hasta tener `kSwellHoldWaves` olas de pico.
    Band& B = *m_band[0];
    if (m_swellHs > kSwellMinHs && m_swellLp > 0.0 && B.L < kSwellHoldWaves * m_swellLp && B.L * 2.0 <= kSwellMaxL &&
        !B.doubling && !B.resizeTo) {
        // DE UNA (17-11, de serie): todas las veces que hagan falta en el mismo rehecho (en el juego, de 7 a
        // 1670 m eran 8 rehechos de uno en uno, ~21 s de arranque; hubo un cuelgue de GPU con esto: `OpenSeaStartup` lo mide).
        // DE SERIE (17-11). Se apagó un rato porque en la costa salía la mitad de ola que de uno en uno: era al revés, de uno en
        // uno el estado acababa con ×1,6 de mar de fondo (cada doblez lo volvía a meter encima; arreglado en `initSwellModes`,
        // por casillas del espectro). De una: estado/cabe 1,06 (`OpenSeaStartup`); de uno en uno aún 1,46 (los cambios de malla
        // del lazo de ms lo vuelven a meter con mallas gruesas). `HARUKA_SEA_DOUBLE_AT_ONCE=0` = de uno en uno.
        static const bool s_atOnce = !(std::getenv("HARUKA_SEA_DOUBLE_AT_ONCE") && std::getenv("HARUKA_SEA_DOUBLE_AT_ONCE")[0] == '0');
        int times = 1; double L = 2.0 * B.L;
        while (s_atOnce && L < kSwellHoldWaves * m_swellLp && L * 2.0 <= kSwellMaxL) { L *= 2.0; ++times; }
        B.doubling = true; B.doubleTimes = times;
        HARUKA_LOGI("MarAbierto", "mar de fondo Hs %.2f m, ola de %.0f m (T %.1f s): el trozo de %.0f m se dobla %d vez/veces para que quepa",
                    m_swellHs, m_swellLp, m_swellTp, B.L, times);
    }
}

void OpenSea::ladderJob(Band& B, int b, double target, const LadderPending& pend) {
    using Physics::Fluid::SeaLadder;
    auto& m = *B.mirror;
    if (!B.ladder) {
        B.ladder = std::make_unique<SeaLadder>();
        SeaLadder::Params lp;   // los de las carreras (31-10): N ≤ 32, orden 3, F3 con τ 20 s, saturación
        lp.level.fine.n = kLevelNMax; lp.level.fine.order = 3; lp.level.exchangeS = 20.0;
        lp.level.measureCascade = false;   // nadie la lee aquí
        lp.coarseRates = true;             // F4b: el grueso de la GPU las toma (`pushRates`)
        lp.exchangeEveryS = kExchangeS;
        lp.maxLevels = kLevels;
        B.ladder->init(m, lp);
    }
    SeaLadder& lad = *B.ladder;
    // Lo que llegó mientras el trabajo de antes corría.
    if (pend.state) feedMirror(B, pend.eh, pend.ph, pend.ts);
    if (pend.wind) lad.setWind(pend.U);
    // CRECE con CAOS (Andoni 30-10: "se puede crear caos"): sin él un nivel tarda minutos en levantar sus olas.
    if (lad.canGrow() && m.time() - B.growT >= (lad.levels() ? kGrowS : 0.0)) {
        lad.addLevel(0x5EA0ull + (uint64_t)b * 16 + (uint64_t)lad.levels() + 1, 1.0);
        B.growT = m.time();
    }
    if (lad.levels()) {
        // Hasta `target` a pasos de kLadderDt; si se quedó muy atrás (una pausa), el espejo salta y la escalera da un
        // paso (sus olas no saben de horas: solo del marco).
        const double kc = lad.level(0).frameKMax() * (1.0 + 1e-9);
        auto carry = [kc](Physics::Fluid::HosOcean& c, double h) { c.carryLinear(h, kc); };
        if (target - m.time() > 4.0 * kLadderDt) m.carryLinear(target - m.time() - kLadderDt, kc);
        while (target - m.time() > 1e-6) lad.step(std::min(kLadderDt, target - m.time()), carry);
    } else if (target > m.time()) m.carryLinear(target - m.time(), 0.0);   // sin niveles: solo la hora
    // EL MAR DE FONDO: las tasas que llevan las olas del espejo (= el estado de la GPU, a la hora de la escalera) a la
    // energía que trae el oleaje. Aquí, en el trabajo: es quien puede leer el espejo (y no se paga en el frame).
    if (!pend.swellE.empty() && m_swell) {
        B.swStats = Physics::Fluid::swellRates(m_swell->grid(), pend.swellE.data(), m, kSwellTauMinS, B.swA, B.swB);
        B.swNew = true;
    }
    snapLadder(B);
}

void OpenSea::snapLadder(Band& B) {
    // Lo SUYO de cada nivel (`ownedBand`: cada escala en un dueño) con lo que hace falta para llevarlo a otra hora, y
    // dónde está en el trozo: q_nivel = Rᵀ·(q_padre − p), encadenado desde el trozo de la banda.
    const auto& lad = *B.ladder;
    Band::Snap& S = B.snapJob;
    S.time = B.mirror->time();
    S.lv.resize((size_t)std::min(lad.levels(), kLevels));
    double C = 1.0, Sn = 0.0;   // el giro acumulado nivel ← trozo
    glm::dvec2 c(0.0);          // q_nivel = R_totᵀ·q_trozo − c
    for (int l = 0; l < (int)S.lv.size(); ++l) {
        const auto& fs = lad.level(l);
        const auto& o = fs.sea();
        const glm::dvec2 a = fs.axis(), p = fs.position();
        const glm::dvec2 cp = c + p;   // c_l = R_lᵀ·(c_{l−1} + p_l); R_tot = R_tot·R_l
        c = glm::dvec2(a.x * cp.x + a.y * cp.y, -a.y * cp.x + a.x * cp.y);
        const double C2 = C * a.x - Sn * a.y, S2 = Sn * a.x + C * a.y;
        C = C2; Sn = S2;
        Band::SnapLvl& L = S.lv[(size_t)l];
        L.N = o.n(); L.Lx = o.lengthX(); L.Ly = o.lengthY(); L.C = C; L.S = Sn; L.c = c;
        double kLo, kHi;
        lad.ownedBand(l, kLo, kHi);
        L.modes.clear();
        const int N = L.N;
        const auto& eh = o.etaHat();
        const auto& ph = o.phiHat();
        for (int j = 0; j < N; ++j) for (int i = 0; i < N; ++i) {
            if (i == N / 2 || j == N / 2) continue;
            const size_t ci = (size_t)j * N + i;
            const double k = o.modeK(ci);
            if (!(k > kLo && k <= kHi)) continue;
            L.modes.push_back({ i < N / 2 ? i : i - N, j < N / 2 ? j : j - N, eh[ci], ph[ci], o.modeOmega(ci), o.modeKt(ci) });
        }
    }
}

void OpenSea::bakeLevels(Band& B, double t) {
    // La foto llevada a `t` con la parte lineal, en una malla de kUp·N puntos: sus coeficientes rellenos de ceros y
    // una FFT inversa (el mismo campo, interpolado exacto en Fourier), y su sitio con lo que quitó el recentrado.
    B.nLvl = 0;
    const Band::Snap& S = B.snap;
    const double tau = t - S.time;
    std::vector<std::complex<double>> a;
    for (int l = 0; l < (int)S.lv.size(); ++l) {
        const Band::SnapLvl& L = S.lv[(size_t)l];
        const int N = L.N, M = kUp * N;
        auto& fft = B.fft[(size_t)l];
        if (fft.n != M) fft.init(M);
        a.assign((size_t)M * M, 0.0);
        for (const Band::SnapMode& md : L.modes) {
            const double cs = std::cos(md.om * tau), sn = std::sin(md.om * tau);
            a[(size_t)(md.jj < 0 ? md.jj + M : md.jj) * M + (size_t)(md.ii < 0 ? md.ii + M : md.ii)] =
                cs * md.eh + (md.om > 0.0 ? md.kt / md.om * sn : 0.0) * md.ph;
        }
        fft.inverse(a);
        const size_t base = m_lvl.size();
        m_lvl.resize(base + (size_t)M * M);
        for (size_t c = 0; c < a.size(); ++c) m_lvl[base + c] = (float)a[c].real();
        // q sin cortar = q + wrap; el desplazamiento reducido a su lado (el nivel es periódico).
        glm::dvec2 cc = L.c - glm::dvec2(L.C * B.wrap.x + L.S * B.wrap.y, -L.S * B.wrap.x + L.C * B.wrap.y);
        cc.x -= L.Lx * std::floor(cc.x / L.Lx); cc.y -= L.Ly * std::floor(cc.y / L.Ly);
        Band::Lvl& D = B.lvl[(size_t)l];
        D.c = L.C; D.s = L.S; D.cx = cc.x; D.cy = cc.y; D.Lx = L.Lx; D.Ly = L.Ly; D.cell = L.Lx / N; D.M = M; D.base = base;
        B.nLvl = l + 1;
    }
}

double OpenSea::levelsEta(int b, const glm::dvec2& q, double footM) const {
    // Como `harukaOpenSeaLevels` en `lib/open_sea.glsl`.
    const Band& B = *m_band[b];
    double eta = 0.0;
    for (int l = 0; l < B.nLvl; ++l) {
        const Band::Lvl& L = B.lvl[(size_t)l];
        const double w = footM > 0.0 ? smoothstep(0.5, 1.0, L.cell / footM) : 1.0;
        if (!(w > 0.0)) continue;
        const glm::dvec2 ql(L.c * q.x + L.s * q.y - L.cx, -L.s * q.x + L.c * q.y - L.cy);
        const double fx = ql.x / L.Lx * L.M, fy = ql.y / L.Ly * L.M;
        const double ix = std::floor(fx), iy = std::floor(fy), u = fx - ix, v = fy - iy;
        const long M = L.M;
        auto at = [&](long x, long y) { x = ((x % M) + M) % M; y = ((y % M) + M) % M; return (double)m_lvl[L.base + (size_t)(y * M + x)]; };
        const long x0 = (long)ix, y0 = (long)iy;
        eta += w * ((at(x0, y0) * (1 - u) + at(x0 + 1, y0) * u) * (1 - v) + (at(x0, y0 + 1) * (1 - u) + at(x0 + 1, y0 + 1) * u) * v);
    }
    return eta;
}

int OpenSea::ladderLevels(int b) const {
    return m_ready && b >= 0 && b < kBands && m_band[b]->ladder ? m_band[b]->ladder->levels() : 0;
}

void OpenSea::writeParams(const Frame& f) {
    ParamsUBO p{};
    const glm::dvec3 a = m_anchor - f.cameraPos;
    p.anchor[0] = (float)a.x; p.anchor[1] = (float)a.y; p.anchor[2] = (float)a.z; p.anchor[3] = m_live ? 1.0f : 0.0f;   // al día
    p.range[0] = oneState() ? 1.0f : 0.0f;
    for (int i = 0; i < 3; ++i) { p.t1[i] = (float)m_t1[i]; p.t2[i] = (float)m_t2[i]; }
    p.rot[0] = (float)m_rotC; p.rot[1] = (float)m_rotS; p.rot[2] = (float)m_np;

    for (int b = 0; b < kBands; ++b) {
        const Band& B = *m_band[b];
        p.band[b][0] = (float)B.L; p.band[b][1] = (float)B.off.x; p.band[b][2] = (float)B.off.y; p.band[b][3] = (float)B.U;
        p.bandK[b][0] = (float)B.lambdaP; p.bandK[b][1] = (float)B.np; p.bandK[b][2] = (float)B.nLvl;
        for (int l = 0; l < B.nLvl; ++l) {
            const Band::Lvl& L = B.lvl[(size_t)l];
            float* v0 = p.lvl[(b * kLevels + l) * 2];
            float* v1 = p.lvl[(b * kLevels + l) * 2 + 1];
            v0[0] = (float)L.c; v0[1] = (float)L.s; v0[2] = (float)L.cx; v0[3] = (float)L.cy;
            v1[0] = (float)L.Lx; v1[1] = (float)L.Ly; v1[2] = (float)L.M; v1[3] = (float)L.base;
        }
    }
    m_dev->updateBuffer(m_paramsUBO, 0, sizeof(p), &p);
}

#else   // sin el módulo de fluidos: no hay mar abierto

OpenSea::~OpenSea() {}
bool OpenSea::enabled() { return false; }
bool OpenSea::oneState() { return false; }
void OpenSea::shutdown() {}
void OpenSea::update(const Frame&) {}
void OpenSea::updateSwell(const Frame&) {}
double OpenSea::elevationAt(const glm::dvec3&, double, double) const { return 0.0; }
OpenSea::ElevDebug OpenSea::elevationDebug(const glm::dvec3&, double, double) const { return {}; }
double OpenSea::seaWind() const { return 0.0; }
OpenSea::State OpenSea::stateAt(const glm::dvec3&) const { return {}; }
bool OpenSea::swellSpectrumAt(const glm::dvec3&, std::vector<float>&, Physics::Fluid::SpectralGrid&) const { return false; }
bool OpenSea::swellReady() const { return true; }
double OpenSea::colOwn(double, double, double) { return 1.0; }
int OpenSea::activeBands() const { return 0; }
double OpenSea::bandLength(int) const { return 0.0; }
int OpenSea::ladderLevels(int) const { return 0; }

#endif

} // namespace Haruka::World::Water
