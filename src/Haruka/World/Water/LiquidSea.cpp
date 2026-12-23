#include "Haruka/Core/Modules.h"   // HARUKA_MOD_FLUIDS
#include "Haruka/World/Water/DrawnWater.h"
#include "Haruka/World/Water/LiquidSea.h"

#ifdef HARUKA_MOD_FLUIDS

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#include "Haruka/Core/Camera.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Settings/QualityBudget.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/World/Water/OpenSea.h"
#include "Haruka/World/Water/SeaState.h"

namespace Haruka::World::Water {

namespace {
constexpr double kRhoAirCd = 1.225 * 1.3e-3;   ///< ρ_aire · C_d del esfuerzo del viento 
constexpr double kPi = 3.14159265358979323846;
using Physics::Fluid::LiquidLevels;
using Physics::Fluid::SubcellSea;
}

bool LiquidSea::enabled() {
    static const bool s_on = [] {
        const char* e = std::getenv("HARUKA_WATER_LEVELS");
        const bool on = !(e && e[0] == '0');   // de serie desde el 27-11
        std::fprintf(stderr, "[LiquidSea] HARUKA_WATER_LEVELS=%s -> el mar como niveles de liquido %s\n", e ? e : "(sin poner)",
                     on ? "ENCENDIDO" : "apagado (solo el agua del planeta)");
        return on;
    }();
    return s_on;
}

bool LiquidSea::ensureGpu() {
    if (m_gpuReady) return true;
    RHI::Device* dev = RHI::device();
    if (!dev) return false;
    const std::string base = Renderer::Shader::baseDir();
    const std::string vs = base + "shaders/iso_mesh.vert", fs = base + "shaders/water_surface.frag";
    RHI::PipelineDesc pd;
    pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
    pd.blend.enable = true;
    // ⚠️ ESCRIBE PROFUNDIDAD (21-11, Andoni: "las nubes siempre aparecen como por encima de todo"): las nubes volumétricas y la lluvia
    // van DESPUÉS y se componen contra el depth; sin él, una nube detrás del agua se pintaba encima. Lo de debajo ya está dibujado y se
    // ve por la mezcla. Lo mismo que el agua del planeta desde el 25-10 (`TerrainNodeRenderer`, pipeline de agua). Sin recorte de caras:
    // la de abajo es el agua vista desde dentro.
    pd.depth.test = true; pd.depth.write = true;
    pd.cull = RHI::CullMode::None;
    m_pipe = dev->createPipeline(pd);
    // LOS NIVELES INTEGRADOS como REJILLA DE ALTURAS (27-11, `heightfield_mesh.vert`): el mismo material, sin campo ni extracción.
    const std::string vsH = base + "shaders/heightfield_mesh.vert";
    pd.vertexPath = vsH.c_str();
    m_hfPipe = dev->createPipeline(pd);
    m_gpuReady = RHI::valid(m_pipe) && RHI::valid(m_hfPipe);
    return m_gpuReady;
}

void LiquidSea::disable() {
    if (m_ownerPlanets) m_ownerPlanets->setWaterOwner({});
    m_ownerPlanets = nullptr;
    if (m_drawnId) Renderer::resources().release(m_drawnId);
    m_drawnId = 0; m_drawnMap.reset();
    m_levels.shutdown();
}

void LiquidSea::shutdown() {
    disable();
    m_iso.clear();
    m_drawUbo.clear(); m_subcellBuf.clear(); m_subcellCount.clear();
    m_pipe.reset(); m_hfPipe.reset(); m_zeroSeaUbo.reset(); m_gpuReady = false;
}

glm::dvec3 LiquidSea::worldAt(double xs, double zs, double y) const {
    const glm::dvec3 p = m_tangent + m_axisX * xs + m_axisZ * zs;
    return m_center + glm::normalize(p - m_center) * (m_radius + y);
}

bool LiquidSea::rebuild(const Frame& f) {
    glm::dvec3 pc; double R = 0.0;
    if (!f.planets || !f.planets->getActivePlanet(pc, R) || R <= 0.0) return false;
    const glm::dvec3 cam(f.camera->position);
    const glm::dvec3 up = glm::normalize(cam - pc);
    const double rest = (double)f.planets->oceanState().seaLevelM;
    // EL MARCO: plano tangente bajo el ojo, sobre el radio del planeta; cotas RADIALES.
    m_center = pc; m_radius = R; m_rest = rest;
    m_tangent = pc + up * R;
    const glm::dvec3 ref = std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    m_axisX = glm::normalize(glm::cross(ref, up)); m_axisY = up; m_axisZ = glm::cross(m_axisX, up);
    // LA RAÍZ hasta el HORIZONTE desde el ojo: lo que se ve del mar es simulado (opción b).
    const double h = std::max(glm::length(cam - pc) - R - rest, 2.0);
    const double horizon = std::clamp(std::sqrt(2.0 * R * h), kMinHorizonM, kMaxHorizonM);
    const double side = 2.0 * horizon;
    // La celda de la raíz: la del horizonte entre las columnas que caben, redondeada a la más fina por 2^n (niveles alineados).
    const double dxRaw = side / kRootCells;
    const int n = std::max(0, (int)std::ceil(std::log2(dxRaw / kFinestDx)));
    const double dxRoot = kFinestDx * std::pow(2.0, n);
    const int maxLevels = std::clamp(n + 1, 1, kMaxLevelsCap);
    const int nRoot = std::max(16, (int)std::ceil(side / dxRoot));
    m_rootSide = nRoot * dxRoot;
    const auto* tp = f.planets->activeTerrestrial();
    double lambda = 0.0;
    if (tp && tp->openSea().ready()) {
        const OpenSea::State st = tp->openSea().stateAt(m_tangent + up * rest);
        if (st.valid) lambda = st.lambdaP;
    }
    const auto sampler = f.planets->terrainSampler(m_tangent + up * rest);
    if (!sampler) return false;

    LiquidLevels::Config c;
    c.dxRoot = dxRoot; c.nxRoot = nRoot; c.nzRoot = nRoot; c.maxLevels = maxLevels;
    c.restY = rest; c.headroomM = 3.0;
    c.depthM = std::clamp(lambda > 0.0 ? 0.5 * lambda : 50.0, 8.0, 200.0);   // ~λ/2: lo que la ola mueve; debajo, celda alta
    c.bandCells = 4; c.tallBand = 24; c.maxNy = 64;
    // THE ROOT up to the horizon, fully INTEGRATED (cheap, seen and swum even where water is thinner than a
    // cell); and any level with less than 3 cells of depth too. Fine 3D levels where physics asks (breaking,
    // bodies, the wave).
    c.integratedRoot = true; c.integratedShallow = true;
    // La banda de la RAÍZ, ~2λ del oleaje (absorbe lo que no casa con el estado del mar), sin pasar de 1/4 del lado.
    c.rootBandM = std::min(2.0 * (lambda > 0.0 ? lambda : 50.0), 0.25 * nRoot * dxRoot);
    c.budgetMs = kBudgetMs * Settings::waterBudgetScale();
    c.rootOriginSea = glm::dvec2(-0.5 * m_rootSide, -0.5 * m_rootSide);
    c.base.pressureIters = 4; c.base.pressureMgCycles = 3;
    c.base.aerationShear = WaterMaterial::kAerationShear; c.base.aerationGain = WaterMaterial::kAerationGain;
    c.base.aerationSpray = WaterMaterial::kAerationSpray; c.base.aerationLife = WaterMaterial::kAerationLife;
    c.base.aerationSprayV = WaterMaterial::kAerationSprayV;
    if (f.physics) {
        c.base.gravity = (float)glm::length(f.physics->gravityAt(m_tangent + up * rest));
        const glm::dvec3 om = f.physics->frameRotation();
        c.base.frameRotation = glm::vec3(glm::dot(om, m_axisX), glm::dot(om, up), glm::dot(om, m_axisZ));
    }
    // EL LECHO: la cota RADIAL del suelo bajo cada columna (el punto de la esfera bajo ella): la curvatura ya dentro.
    const glm::dvec3 center = pc, tangent = m_tangent, ax = m_axisX, az = m_axisZ;
    const double Rr = R, rr = rest;
    c.bedY = [sampler, center, tangent, ax, az, Rr, rr](double xs, double zs) {
        const glm::dvec3 p = tangent + ax * xs + az * zs;
        const glm::dvec3 q = center + glm::normalize(p - center) * (Rr + rr);
        return sampler.heightAt(q, 1.0f);
    };
    // (LAKES are not the liquid's: they are baked still water the planet draws and swims. `Config::waterY`
    // is unused.)
    // El dueño del agua de antes se retira ANTES de rehacer los niveles (el planeta vuelve a mandar ahí hasta que la raíz nueva tenga
    // superficie, `publishOwner`).
    if (m_ownerPlanets) { m_ownerPlanets->setWaterOwner({}); m_ownerPlanets = nullptr; }
    if (!m_levels.init(RHI::device(), c)) return false;
    HARUKA_LOGI("LiquidSea", "colocado: raiz %.0f m de lado (%d x %d columnas de %.2f m), %d niveles hasta %.2f m · horizonte %.0f m desde %.1f m",
                m_rootSide, nRoot, nRoot, dxRoot, maxLevels, dxRoot / std::pow(2.0, maxLevels - 1), horizon, h);
    m_lastPlan = -1e9; m_lastSubcell = -1e9;
    m_timeBase = f.planets->simulationTime();   // el reloj de la parte sub-celda (float en la GPU: desde aquí, no desde el día 0)
    return true;
}

void LiquidSea::feedRoot(const Frame& f) {
    const LiquidLevels::View v = m_levels.view(0);
    if (!v.sim) return;
    const auto& c = v.sim->config();
    const int band = (int)std::ceil(std::max(m_levels.config().rootBandM, m_levels.config().bandCells * v.dx) / v.dx) + 1;
    std::vector<float> eta((size_t)c.nx * c.nz, (float)(m_rest - v.y0));
    m_prevLevel.assign(eta.size(), std::numeric_limits<double>::quiet_NaN());
    std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
    const auto* tp = f.planets->activeTerrestrial();
    const bool sea = tp && tp->openSea().ready();   // (27-11: el mar de fuera es el mar abierto; columnas o no)
    double sum = 0.0; int n = 0;
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        if (i >= band && i < c.nx - band && k >= band && k < c.nz - band) continue;   // solo su borde: lo que entra
        const double xs = v.originSea.x + (i + 0.5) * v.dx, zs = v.originSea.y + (k + 0.5) * v.dx;
        const glm::dvec3 p = worldAt(xs, zs, m_rest);
        const double level = f.planets->sampleWaterLevelOutsideOwner(p);
        if (level == Planet::PlanetarySystem::kNoWater || !std::isfinite(level)) continue;
        // Only the SEA: a LAKE is the planet's (baked still water). Lake = water over a BED above sea level
        // (not by height: the sea's height carries its waves). See docs/history/2026-11-27-liquid-sea-changes.md
        {
            const size_t q0 = (size_t)k * c.nx + i;
            const double bedCommon = q0 < c.bed.size() ? (double)c.bed[q0] + v.y0 : -1e30;
            if (bedCommon > m_rest && level > m_rest + 0.25) continue;
        }
        // La velocidad de FUERA: la del mar abierto (abajo). (`sampleWaterVelocity` aquí, dentro de la zona del dueño, devolvía la del
        // propio líquido: se realimentaba. Fuera ya no hay corriente de columnas, se quitaron el 27-11.)
        glm::dvec3 u(0.0);
        if (sea) {
            // El caudal del mar abierto en la superficie .
            const OpenSea::State st = tp->openSea().stateAt(p);
            if (st.valid && st.lambdaP > 0.0) {
                const double kp = 2.0 * kPi / st.lambdaP;
                const double hd = std::max(tp->seaDepthAt(p), 0.1);
                u += st.Q * (kp / std::tanh(kp * hd));
            }
        }
        const size_t q = (size_t)k * c.nx + i;
        eta[q] = (float)(level - v.y0);
        // La VERTICAL en la superficie, del ritmo de la cota (la banda la impone: a 0 frenaba la ola que entra, `ApicFluidWaveMaker`).
        const float w = (m_prevEta.size() == eta.size() && f.dt > 0.0f && std::isfinite(m_prevEta[q])) ? (float)((level - m_prevEta[q]) / f.dt) : 0.0f;
        vel[q] = glm::vec3((float)glm::dot(u, m_axisX), std::clamp(w, -5.0f, 5.0f), (float)glm::dot(u, m_axisZ));
        m_prevLevel[q] = level;
        sum += level; ++n;
    }
    m_levels.setRootColumns(eta, vel, n ? sum / n : m_rest);
    m_prevEta = m_prevLevel;
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
    static double s_next = 0.0;
    if (s_trace && m_clock > s_next) {   // lo que entra por el borde de la raíz: las cotas de fuera respecto al reposo
        s_next = m_clock + 5.0;
        double lo = 1e30, hi = -1e30;
        for (const double l : m_prevLevel) if (std::isfinite(l)) { lo = std::min(lo, l - m_rest); hi = std::max(hi, l - m_rest); }
        HARUKA_LOGI("LiquidSea", "traza borde: %d columnas de fuera · cota respecto al reposo media %+.3f m, min %+.3f, max %+.3f",
                    n, n ? sum / n - m_rest : 0.0, lo, hi);
    }
}

void LiquidSea::planLevels(RHI::Context* ctx, const Frame& f) {
    const LiquidLevels::View root = m_levels.view(0);
    if (!root.sim) return;
    const auto* tp = f.planets->activeTerrestrial();
    const bool sea = tp && tp->openSea().ready();   // (27-11: el mar de fuera es el mar abierto; columnas o no)
    const double dxFinest = m_levels.config().dxRoot / std::pow(2.0, m_levels.config().maxLevels - 1);
    const double g = std::max((double)root.sim->config().gravity, 1.0);
    std::vector<LiquidLevels::Need> needs;
    // LO QUE PIDE EL MAR, por física: la ola de cada sitio (amplitud del caudal: a = |Q|·k/ω), el fondo, la rotura.
    const double step = m_rootSide / kNeedSamples;
    for (int b = 0; b < kNeedSamples && sea; ++b) for (int a = 0; a < kNeedSamples; ++a) {
        const double xs = root.rect.x0 + (a + 0.5) * step, zs = root.rect.z0 + (b + 0.5) * step;
        const glm::dvec3 p = worldAt(xs, zs, m_rest);
        const OpenSea::State st = tp->openSea().stateAt(p);
        if (!st.valid || st.lambdaP <= 0.0) continue;
        LiquidLevels::Local l;
        l.lambda = st.lambdaP;
        l.depth = tp->seaDepthAt(p);
        if (l.depth <= 0.0) continue;   // tierra
        const double k = 2.0 * kPi / l.lambda, om = std::sqrt(g * k * std::tanh(k * std::max(l.depth, 0.05)));
        l.amp = glm::length(st.Q) * k / std::max(om, 1e-6);
        l.breaking = 2.0 * l.amp >= kBreakIndex * l.depth;
        const double want = LiquidLevels::neededDx(l, dxFinest);
        if (want >= m_levels.config().dxRoot) continue;
        needs.push_back({ glm::dvec2(xs, zs), 0.75 * step, want, l.breaking ? 3 : 1 });
    }
    // Y LO QUE PIDE LA PROPIA AGUA (niveles integrados): las columnas que su nivel no resuelve (rompe o se empina con poco fondo para su celda).
    // Del líquido, no del estado del mar: la rotura que sale de la física también pide su celda, esté donde esté.
    { HARUKA_PROFILE("liquidsea.plan.gpuNeeds"); for (const auto& n : m_levels.gpuNeeds()) needs.push_back(n); }
    // Y LOS CUERPOS en el agua: su celda, a su alrededor.
    if (f.physics) {
        for (const auto& bd : f.physics->getBodies()) {
            if (!bd || bd->anchored || bd->radius <= 0.0) continue;
            if (!bd->hullPanels.empty()) continue;   // (28-11: un barco no pide celdas por su radio envolvente: ver `forces`)
            const glm::dvec3 rel = bd->position - m_tangent;
            const double xs = glm::dot(rel, m_axisX), zs = glm::dot(rel, m_axisZ);
            if (xs < root.rect.x0 || xs > root.rect.x1 || zs < root.rect.z0 || zs > root.rect.z1) continue;
            const double y = glm::length(bd->position - m_center) - m_radius;
            const double lvl = f.planets->sampleWaterLevelOutsideOwner(bd->position);
            if (!std::isfinite(lvl) || std::abs(y - lvl) > bd->radius + 2.0) continue;   // no está en el agua
            LiquidLevels::Local l; l.bodyRadius = bd->radius;
            needs.push_back({ glm::dvec2(xs, zs), 2.0 * bd->radius + 2.0, LiquidLevels::neededDx(l, dxFinest), 5 });
        }
    }
    // Y LOS CASCOS (05-12): la celda que los resuelve (su calado y su manga), en su planta y un poco más (la ola de proa, la estela).
    for (const auto& n : m_hullNeeds) {
        LiquidLevels::Need q = n;
        q.wantDx = std::max(q.wantDx, dxFinest);
        needs.push_back(q);
    }
    HARUKA_PROFILE("liquidsea.plan.replan");
    // THE REAL FRAME: the liquid runs in real time, so its per-frame cost grows with the frame's duration
    // (a fixed 1/60 makes the plan believe it fits).
    m_levels.replan(ctx, needs, m_frameDtAvg);   // con histéresis: ni va y viene ni recorta por una medida suelta
}

void LiquidSea::addSource(const glm::dvec3& worldPos, double radiusM, double rateMPerS) {
    if (m_sources.size() >= 4) m_sources.erase(m_sources.begin());
    m_sources.push_back({ worldPos, radiusM, rateMPerS });
}

void LiquidSea::weatherMap(const Frame& f, float rainAtEye) {
    // EL CLIMA POR SITIO sobre la raíz (27-11, Andoni): llueve BAJO LA NUBE, no bajo el ojo — antes un solo valor, el de la cámara, en
    // todo el líquido (10-40 km). Un mapa de 16×16 sobre el rectángulo de la raíz (celdas de ~1-2,5 km: la escala del clima), rehecho cada
    // 2 s o cuando la raíz se mueve. Por celda: lluvia y nieve del clima, lo que traga el suelo y la temperatura.
    //   EL SUELO: conductividad saturada de un franco (3,4e-6 m/s) a una arena (5,8e-5 m/s) según lo árido (lo mismo que decide la arena
    //   en `groundCoverAt`), POR LA MISMA ESCALA DE JUEGO que la lluvia (×36: un aguacero a escala real llena un charco en horas). Helado
    //   (< 0 °C), nada. La roca (la pendiente) la pone el paso, que ve el lecho fino.
    const LiquidLevels::View root = m_levels.view(0);
    if (!f.planets || !root.sim) { m_levels.setWeatherMap({}, 0, glm::dvec2(0.0), 0.0); return; }
    const glm::dvec2 o = root.originSea;
    if (m_clock - m_lastWeatherMap < 2.0 && o == m_wxOrigin) return;
    m_lastWeatherMap = m_clock; m_wxOrigin = o;
    constexpr int n = Physics::Fluid::ApicFluid::kWeatherMapSide;
    constexpr float kRainFull = 1.0e-3f, kGameScale = 36.0f, kKsLoam = 3.4e-6f, kKsSand = 5.8e-5f;
    const auto& c = root.sim->config();
    const double cell = std::max(c.nx, c.nz) * root.dx / n;
    // EL TEMPORAL FORZADO (consola `rain`, `HARUKA_RAIN`): lo que el ojo recibe por encima de su clima, en todo el mapa.
    const glm::dvec3 cam = f.camera ? glm::dvec3(f.camera->position) : m_tangent;
    const float forced = std::max(rainAtEye - f.planets->weatherAt(cam).rainAmount() * kRainFull, 0.0f);
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<glm::vec4> cells((size_t)n * n);
    for (int k = 0; k < n; ++k)
        for (int i = 0; i < n; ++i) {
            const glm::dvec3 p = worldAt(o.x + (i + 0.5) * cell, o.y + (k + 0.5) * cell, m_rest);
            const WeatherSample wx = f.planets->weatherAt(p);
            const Terrain::TerrainSample ts = f.planets->sampleSurface(p);
            const float arid = 1.0f - glm::smoothstep(0.08f, 0.26f, ts.humidity);
            const float ks = wx.tempC < 0.0f ? 0.0f : kGameScale * glm::mix(kKsLoam, kKsSand, arid);
            cells[(size_t)k * n + i] = glm::vec4(wx.rainAmount() * kRainFull + forced, wx.snowAmount() * kRainFull, ks, wx.tempC);
        }
    m_levels.setWeatherMap(cells, n, o, cell);
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
    if (s_trace) {
        float rMin = 1e9f, rMax = 0.0f, kMin = 1e9f, kMax = 0.0f;
        for (const auto& w : cells) { rMin = std::min(rMin, w.x); rMax = std::max(rMax, w.x); kMin = std::min(kMin, w.z); kMax = std::max(kMax, w.z); }
        HARUKA_LOGI("LiquidSea", "traza clima: mapa %dx%d de %.0f m en %.2f ms · lluvia %.2e..%.2e m/s · suelo traga %.2e..%.2e m/s",
                    n, n, cell, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), rMin, rMax, kMin, kMax);
    }
}

void LiquidSea::waterCycle(const Frame& f) {
    // LA LLUVIA Y LA EVAPORACIÓN (lo que hacía `FluidBridge` con el parche de `ShallowWaterSim`, mismas cuentas de juego): 1 mm/s de lámina
    // a intensidad plena (36× un aguacero: a escala real un charco tarda horas), y evapora con la temperatura y el sol (1e-5 m/s a 25 °C a
    // cielo abierto, por la velocidad del ciclo). Solo en tierra (`ApicFluid::setSources`): el mar no sube con un aguacero.
    constexpr float kRainFullIntensityMPerSec = 1.0e-3f;
    const float rain = f.rain > 0.01f ? f.rain * kRainFullIntensityMPerSec : 0.0f;
    float evap = 0.0f;
    const glm::dvec3 cam = f.camera ? glm::dvec3(f.camera->position) : m_tangent;
    if (f.planets) {
        const WeatherSample wx = f.planets->weatherAt(cam);
        const float fT = glm::clamp((wx.tempC + 5.0f) / 35.0f, 0.0f, 1.5f);
        const float sun = 1.0f - 0.8f * glm::clamp(wx.cloudCover, 0.0f, 1.0f);
        evap = 1.0e-5f * fT * sun * (float)WeatherSystem::cycleSpeed();
    }
    std::vector<glm::vec4> src;
    for (const auto& s : m_sources) {
        const glm::dvec3 rel = s.pos - m_tangent;
        src.push_back(glm::vec4((float)glm::dot(rel, m_axisX), (float)glm::dot(rel, m_axisZ), (float)s.radius, (float)s.rate));
    }
    m_levels.setSources(rain, evap, src);
    weatherMap(f, rain);
    // THE climate's VORTICES over water: tornadoes and waterspouts (spell ones are only drawn, see `WeatherSystem::Vortex::game`).
    // El giro, en el marco de los niveles: el del aire es `cross(arriba, radial)·spin`; el shader gira de +x hacia −z con signo +.
    if (f.planets) {
        std::vector<glm::vec4> vs;
        const double hand = glm::dot(glm::cross(m_axisY, m_axisX), m_axisZ);
        for (const auto& v : f.planets->activeVortices()) {
            if (v.game || v.windMS <= 0.0f) continue;
            const glm::dvec3 rel = (m_center + v.dir * (m_radius + m_rest)) - m_tangent;
            vs.push_back(glm::vec4((float)glm::dot(rel, m_axisX), (float)glm::dot(rel, m_axisZ), (float)v.coreRadiusM,
                                   (float)(-hand * (double)v.spin) * v.windMS));
        }
        m_levels.setVortices(vs, (float)WeatherSystem::kVortexReachCores);
    }
    // EL AGUA SOBRE TIERRA en la raíz (su última lectura) y lo evaporado este frame, que vuelve al clima como vapor junto al ojo.
    const LiquidLevels::View root = m_levels.view(0);
    if (!root.sim || !root.surface || root.surface->empty()) return;
    const auto& c = root.sim->config();
    const double cellA = root.dx * root.dx, restL = m_rest - root.y0;
    double vol = 0.0, wetA = 0.0;
    for (size_t q = 0; q < root.surface->size() && q < c.bed.size(); ++q) {
        if ((double)c.bed[q] <= restL) continue;
        const double h = (double)(*root.surface)[q] - (double)c.bed[q];
        if (h > 0.01) { vol += h * cellA; wetA += cellA; }
    }
    m_dynamicM3 = vol;
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
    static double s_next = 0.0;
    if (s_trace && m_clock > s_next) {
        s_next = m_clock + 5.0;
        int land = 0; double hMax = 0.0;
        for (size_t q = 0; q < root.surface->size() && q < c.bed.size(); ++q)
            if ((double)c.bed[q] > restL) { ++land; hMax = std::max(hMax, (double)(*root.surface)[q] - (double)c.bed[q]); }
        HARUKA_LOGI("LiquidSea", "traza ciclo: lluvia %.2e m/s · evaporacion %.2e m/s · %d columnas de tierra en la raiz · lamina max %.3f m · agua en tierra %.0f m3",
                    rain, evap, land, hMax, vol);
        std::string per;
        for (int li = 0; li < m_levels.levelCount(); ++li) {
            const LiquidLevels::View v = m_levels.view(li);
            if (!v.sim || !v.surface || v.surface->empty()) continue;
            const auto& lc = v.sim->config();
            const double rl = m_rest - v.y0;
            double lv = 0.0, lh = 0.0;
            for (size_t q = 0; q < v.surface->size() && q < lc.bed.size(); ++q) {
                if ((double)lc.bed[q] <= rl) continue;
                const double h = (double)(*v.surface)[q] - (double)lc.bed[q];
                if (h > 0.01) { lv += h * v.dx * v.dx; lh = std::max(lh, h); }
            }
            char b[96]; std::snprintf(b, sizeof b, " L%d(%.1fm %s):%.2e/%.1f", li, v.dx, v.integrated ? "int" : "3D", lv, lh);
            per += b;
        }
        HARUKA_LOGI("LiquidSea", "traza ciclo por nivel (m3 en tierra / lamina max):%s", per.c_str());
        // La columna MÁS HONDA de cada nivel (sobre tierra): dónde (marco del mar, respecto al ojo), su lecho y su cota sobre el reposo, y el
        // lecho de su padre ahí — para ver de dónde sale el agua honda.
        const glm::dvec3 rel = cam - m_tangent;
        const glm::dvec2 eye(glm::dot(rel, m_axisX), glm::dot(rel, m_axisZ));
        for (int li = 0; li < m_levels.levelCount(); ++li) {
            const LiquidLevels::View v = m_levels.view(li);
            if (!v.sim || !v.surface || v.surface->empty()) continue;
            const auto& lc = v.sim->config();
            const double rl = m_rest - v.y0;
            double best = 0.0; size_t bq = 0; int deep = 0;
            for (size_t q = 0; q < v.surface->size() && q < lc.bed.size(); ++q) {
                if ((double)lc.bed[q] <= rl) continue;
                const double h = (double)(*v.surface)[q] - (double)lc.bed[q];
                if (h > 2.0) ++deep;
                if (h > best) { best = h; bq = q; }
            }
            if (best < 1.0) continue;
            const int bi = (int)(bq % lc.nx), bk = (int)(bq / lc.nx);
            const double xs = v.originSea.x + (bi + 0.5) * v.dx, zs = v.originSea.y + (bk + 0.5) * v.dx;
            double pBed = std::numeric_limits<double>::quiet_NaN();
            if (v.parent >= 0) {
                const LiquidLevels::View P = m_levels.view(v.parent);
                const auto& pc = P.sim->config();
                const int pi = std::clamp((int)((xs - P.originSea.x) / P.dx), 0, pc.nx - 1), pk = std::clamp((int)((zs - P.originSea.y) / P.dx), 0, pc.nz - 1);
                pBed = (double)pc.bed[(size_t)pk * pc.nx + pi] + P.y0 - m_rest;
            }
            int wetN = 0; double minNb = 1e30;   // las 4 vecinas: ¿cuenco cerrado?
            const int nb[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
            for (auto& d : nb) {
                const int ni = bi + d[0], nk = bk + d[1];
                if (ni < 0 || nk < 0 || ni >= lc.nx || nk >= lc.nz) continue;
                const size_t nq = (size_t)nk * lc.nx + ni;
                minNb = std::min(minNb, (double)lc.bed[nq] + v.y0 - m_rest);
                if ((*v.surface)[nq] > lc.bed[nq] + 0.01f) ++wetN;
            }
            const glm::dvec3 pw = worldAt(xs, zs, m_rest);
            const auto* tpp = f.planets->activeTerrestrial();
            const double seaD = tpp ? tpp->seaDepthAt(pw) : std::numeric_limits<double>::quiet_NaN();
            const double outL = f.planets->sampleWaterLevelOutsideOwner(pw);
            HARUKA_LOGI("LiquidSea", "traza honda L%d: %.1f m en (%+.0f, %+.0f) m del ojo · lecho %+.1f m · cota %+.1f m sobre el reposo · lecho del padre %+.1f m · vecinas mojadas %d, lecho mas bajo %+.1f m · %d columnas > 2 m · planeta: mar %.2f m de hondo, agua de fuera %+.2f m",
                        li, best, xs - eye.x, zs - eye.y, (double)lc.bed[bq] + v.y0 - m_rest, (double)(*v.surface)[bq] + v.y0 - m_rest, pBed, wetN, minNb, deep,
                        seaD, (outL == Planet::PlanetarySystem::kNoWater || !std::isfinite(outL)) ? -999.0 : outL - m_rest);
        }
    }
    const double evapM3 = (double)evap * (double)f.dt * wetA;
    if (evapM3 > 0.0 && f.planets) {
        glm::dvec3 pc; double pr;
        if (f.planets->getActivePlanet(pc, pr)) f.planets->weatherMut().addMoisture(cam - pc, evapM3);
    }
}

void LiquidSea::forces(const Frame& f) {
    const glm::dvec3 w(f.wind);
    const glm::dvec2 U(glm::dot(w, m_axisX), glm::dot(w, m_axisZ));
    const glm::vec2 stress = glm::vec2(kRhoAirCd * glm::length(U) * U / 1000.0);   // τ/ρ_agua
    std::vector<Physics::Fluid::ApicFluid::Sphere> spheres;
    if (f.physics) {
        for (const auto& b : f.physics->getBodies()) {
            if (!b || b->anchored || b->radius <= 0.0) continue;
            // A BODY WITH A HULL (a ship, floating by pressure on its plating, `RigidBody::hullPanels`) is NOT a
            // sphere: its bounding radius would dig a crater for the ship itself. Pending: the liquid feeling it by
            // its hull. See docs/history/2026-11-27-liquid-sea-changes.md
            if (!b->hullPanels.empty()) continue;
            const glm::dvec3 rel = b->position - m_tangent;
            const glm::vec3 c((float)glm::dot(rel, m_axisX), (float)(glm::length(b->position - m_center) - m_radius), (float)glm::dot(rel, m_axisZ));
            if (std::abs(c.x) > 0.5 * m_rootSide || std::abs(c.z) > 0.5 * m_rootSide) continue;
            spheres.push_back({ c, (float)b->radius, glm::vec3((float)glm::dot(b->velocity, m_axisX), (float)glm::dot(b->velocity, m_axisY),
                                                                (float)glm::dot(b->velocity, m_axisZ)) });
            if ((int)spheres.size() >= Physics::Fluid::ApicFluid::kMaxSpheres) break;
        }
    }
    // LOS CASCOS (05-12): cada cuerpo con casco entra en el líquido como SÓLIDO rígido (su mapa, `HullSolid.h`), y el líquido que lo resuelve
    // le devuelve su presión (`publishOwner` → `IWorldProvider::waterPressureAt`). La celda que lo resuelve: 2 por calado y 4 por manga; se
    // pide esa (`m_hullNeeds`; la mitad no cabía en 5-7,5 ms a 46 m de fondo y no llegaba ni esa: 05-12), y el presupuesto decide.
    std::vector<LiquidLevels::HullSea> hulls;
    m_hullNeeds.clear();
    for (auto& [k, c] : m_hullMaps) c.seen = false;
    if (f.physics) {
        const glm::dmat3 seaAxes(m_axisX, m_axisY, m_axisZ);   // columnas: los ejes del mar en el mundo
        const glm::dmat3 toSea = glm::transpose(seaAxes);
        for (const auto& b : f.physics->getBodies()) {
            if (!b || b->anchored || b->hull.empty() || b->hullPanels.empty()) continue;
            if ((int)hulls.size() >= Physics::Fluid::ApicFluid::kMaxHulls) break;
            HullCache& hc = m_hullMaps[b.get()];
            hc.seen = true;
            if (!hc.map || hc.segments != b->hull.size()) {
                hc.map = std::make_shared<Physics::Fluid::HullSolidMap>(Physics::Fluid::buildHullSolidMap(b->hull));
                hc.segments = b->hull.size();
            }
            const Physics::Fluid::HullSolidMap& m = *hc.map;
            if (m.empty()) continue;
            const glm::dvec3 rel = b->position - m_tangent;
            const glm::dvec3 ps(glm::dot(rel, m_axisX), glm::length(b->position - m_center) - m_radius, glm::dot(rel, m_axisZ));
            if (std::abs(ps.x) > 0.5 * m_rootSide || std::abs(ps.z) > 0.5 * m_rootSide) continue;
            const glm::dmat3 rs = toSea * glm::mat3_cast(glm::normalize(b->orientation));
            const glm::dquat qs = glm::normalize(glm::quat_cast(rs));
            // La QUILLA frente al agua de aquí: el calado de ahora (el de reposo si aún no hay agua leída).
            const double keel = ps.y + (rs * glm::dvec3(0.0, m.bottomY, 0.0)).y;
            const double water = f.planets ? f.planets->sampleWaterLevel(b->position) : m_rest;
            const double draft = std::clamp((std::isfinite(water) && water > -1e20 ? water : m_rest) - keel, 0.1, 50.0);
            const double resolve = std::min(0.5 * draft, 0.25 * (double)m.beam);
            LiquidLevels::HullSea h;
            h.solid.position = glm::vec3(ps);
            h.solid.rotation = glm::vec4((float)qs.x, (float)qs.y, (float)qs.z, (float)qs.w);
            h.solid.velocity = glm::vec3(toSea * b->velocity);
            h.solid.angularVel = glm::vec3(toSea * b->angularVel);
            h.solid.mapOrigin = m.origin; h.solid.cell = m.cell; h.solid.nx = m.nx; h.solid.nz = m.nz; h.solid.map = &hc.map->texels;
            h.resolveDx = resolve;
            // Su planta en xz del mar: las 4 esquinas del mapa giradas.
            glm::dvec2 lo(1e30), hi(-1e30);
            for (int c = 0; c < 4; ++c) {
                const glm::dvec3 corner(m.origin.x + ((c & 1) ? m.nx * m.cell : 0.0), 0.0, m.origin.y + ((c & 2) ? m.nz * m.cell : 0.0));
                const glm::dvec3 w = ps + rs * corner;
                lo = glm::min(lo, glm::dvec2(w.x, w.z)); hi = glm::max(hi, glm::dvec2(w.x, w.z));
            }
            h.footMin = lo; h.footMax = hi;
            hulls.push_back(h);
            const double reach = 0.5 * glm::length(hi - lo) + std::max(0.5 * (double)m.length, 4.0);   // + la ola de proa y la estela
            m_hullNeeds.push_back({ 0.5 * (lo + hi), reach, resolve, 6 });
        }
    }
    for (auto it = m_hullMaps.begin(); it != m_hullMaps.end();) it = it->second.seen ? std::next(it) : m_hullMaps.erase(it);
    m_levels.setForcing(stress, spheres, hulls);
    // LA MAREA del propio líquido (el potencial de `oceanTideAt`).
    if (const auto* tp = f.planets->activeTerrestrial()) {
        const auto& bodies = tp->tidalBodies();
        if (!bodies.empty()) {
            std::vector<glm::dvec3> pos; std::vector<double> gm;
            for (const auto& bd : bodies) { pos.push_back(bd.posCenter); gm.push_back(bd.gm); }
            const double g = m_levels.view(0).sim ? (double)m_levels.view(0).sim->config().gravity : 9.81;
            const glm::dvec3 a = tideAccelAt(m_axisY, m_radius, pos.data(), gm.data(), (int)bodies.size(), g);
            m_levels.setBodyAccel(glm::vec3((float)glm::dot(a, m_axisX), (float)glm::dot(a, m_axisY), (float)glm::dot(a, m_axisZ)));
        }
    }
}

void LiquidSea::updateSubcell(const Frame& f) {
    RHI::Device* dev = RHI::device();
    const auto* tp = f.planets->activeTerrestrial();
    if (!dev || !tp) return;
    std::vector<float> E; Physics::Fluid::SpectralGrid grid;
    const bool have = tp->openSea().swellSpectrumAt(m_axisY, E, grid);
    // Este y norte en el punto de tangencia (el espectro va desde el ESTE, antihorario): al marco de los niveles.
    const glm::dvec3 pole(0, 1, 0);
    glm::dvec3 east = glm::cross(pole, m_axisY);
    east = glm::length(east) > 1e-9 ? glm::normalize(east) : m_axisX;
    const glm::dvec3 north = glm::cross(m_axisY, east);
    const double depth = tp->seaDepthAt(m_tangent + m_axisY * m_rest);
    // UNA LISTA, la de lo que la RAÍZ no resuelve (λ < 20·dx de la raíz). De ella: cada nivel con padre pone por su borde, COMO FÍSICA, su
    // octava (`LiquidLevels::setSeaWaves`, λ en [8·dx, 8·dx del padre)); y el dibujo y la cota que se nada suman en cada nivel solo lo que
    // ningún nivel lleva ahí (λ < 8·dx: `uploadSubcell`, `publishOwner`). (21-11, Andoni: "olas y rollos iguales o mejores en
    // funcionamiento": la lista entera solo como dibujo daba olas que no asomeraban ni rompían.)
    const double cutoff = SubcellSea::cutoffLambda(m_levels.config().dxRoot);
    std::vector<Physics::Fluid::SubcellWave> waves;
    if (have) waves = SubcellSea::build(grid, E.data(), cutoff, depth, 0x5ea5eedull);
    for (auto& w : waves) {
        const glm::dvec3 kw = east * (double)w.kx + north * (double)w.kz;
        w.kx = (float)glm::dot(kw, m_axisX); w.kz = (float)glm::dot(kw, m_axisZ);
    }
    m_subcellWaves = waves;
    m_subcellPacked.clear();
    SubcellSea::pack(waves, m_subcellPacked);
}

void LiquidSea::uploadSubcell() {
    // Cada frame (los niveles cambian de índice al replanificar): por nivel, las olas que NINGÚN nivel lleva en su sitio (λ < 8·dx).
    RHI::Device* dev = RHI::device();
    if (!dev) return;
    const int n = m_levels.levelCount();
    m_subcellBuf.resize((size_t)n); m_subcellCount.resize((size_t)n, 0); m_subcellCut.resize((size_t)n, glm::vec2(0.0f));
    std::vector<Physics::Fluid::SubcellWave> mine;
    std::vector<glm::vec4> packed;
    for (int i = 0; i < n; ++i) {
        const LiquidLevels::View v = m_levels.view(i);
        if (!v.sim) continue;
        // LA COSTURA (27-11, Andoni: "los bordes se ven de cerca"): un hijo sube la lista de su PADRE (que contiene la suya) y dibuja, en la
        // banda de su borde, las olas del padre con la celda del padre → las suyas (λ < su corte) con su celda, con el mismo peso que funde
        // su cota con la del padre (`levelSurfaceFinish`). Antes cada nivel sumaba solo las suyas: en el borde el hijo = cota del padre +
        // las cortas, el padre = su cota + las medianas — un escalón del tamaño de esa octava, y por la rendija el agua de debajo (oscura).
        const double ownCut = LiquidLevels::physicalCutoff(v.dx, v.integrated);
        const LiquidLevels::View P = v.parent >= 0 ? m_levels.view(v.parent) : LiquidLevels::View{};
        const double cut = P.sim ? LiquidLevels::physicalCutoff(P.dx, P.integrated) : ownCut;
        m_subcellCut[(size_t)i] = glm::vec2((float)ownCut, P.sim ? (float)P.dx : 0.0f);
        mine.clear();
        for (const auto& w : m_subcellWaves)
            if (2.0 * 3.14159265358979 / std::max((double)std::hypot(w.kx, w.kz), 1e-9) < cut) mine.push_back(w);
        packed.clear();
        SubcellSea::pack(mine, packed);
        packed.resize((size_t)SubcellSea::kMaxWaves * 2, glm::vec4(0.0f));
        if (!RHI::valid(m_subcellBuf[(size_t)i]))
            m_subcellBuf[(size_t)i] = dev->createBuffer(RHI::BufferUsage::Storage, packed.size() * sizeof(glm::vec4), packed.data(), RHI::BufferMemory::Dynamic);
        else dev->updateBuffer(m_subcellBuf[(size_t)i], 0, packed.size() * sizeof(glm::vec4), packed.data());
        m_subcellCount[(size_t)i] = (int)mine.size();
    }
}

void LiquidSea::publishOwner(const Frame& f) {
    // UN SOLO AGUA EN CADA SITIO: la zona de la raíz es suya; la cota que se nada es la del nivel más fino que tenga el punto.
    // ⚠️ WATER IS VISIBLE ON THE WHOLE PLANET: the planet's water pass draws it everywhere EXCEPT the owned
    // zone, so the zone is not taken until the root has a read surface.
    if (!m_levels.view(0).surface || m_levels.view(0).surface->empty()) return;
    // LA FOTO es AUTÓNOMA (21-11, SIGSEGV en el juego): copia de lo que hace falta de cada nivel, sin punteros a sus `ApicFluid`. Con
    // punteros, al recolocar el mar los niveles se destruían y el dueño viejo seguía publicado hasta que la raíz nueva tuviera superficie:
    // el sonido del juego preguntaba la cota a un nivel ya borrado.
    struct LevelSnap { Physics::Fluid::LiquidLevels::Rect rect; glm::dvec2 origin; double dx = 0.0, y0 = 0.0; int nx = 0, ny = 0, nz = 0; bool integrated = false;
                       std::vector<float> pres; std::vector<uint32_t> types;   // (05-12) con cascos: su presión leída (Pa) y el tipo de celda
                       std::vector<float> bed;   // el lecho por columna: sin agua encima, la cota no vale (manda lo de fuera)
                       std::vector<float> surf, vel; };
    struct Snap { glm::dvec3 tangent, ax, az; std::vector<LevelSnap> levels; };
    auto s = std::make_shared<Snap>();
    s->tangent = m_tangent; s->ax = m_axisX; s->az = m_axisZ;
    for (int i = 0; i < m_levels.levelCount(); ++i) {
        const LiquidLevels::View v = m_levels.view(i);
        if (!v.sim) continue;
        LevelSnap L;
        L.rect = v.rect; L.origin = v.originSea; L.dx = v.dx; L.y0 = v.y0; L.nx = v.sim->config().nx; L.nz = v.sim->config().nz; L.integrated = v.integrated;
        // La cota que se NADA es la que se ve (la del dibujo); sin ella aún, la de la física.
        if (v.drawSurface && !v.drawSurface->empty()) L.surf = *v.drawSurface; else if (v.surface) L.surf = *v.surface;
        L.bed = v.sim->config().bed;
        if (v.velocity) L.vel = *v.velocity;
        L.ny = v.sim->config().ny;
        if (v.pressure && v.cellTypes && v.hulls && !v.hulls->empty() && v.pressure->size() == (size_t)L.nx * L.ny * L.nz
            && v.cellTypes->size() == v.pressure->size()) { L.pres = *v.pressure; L.types = *v.cellTypes; }
        s->levels.push_back(std::move(L));
    }
    const LiquidLevels::View root = m_levels.view(0);
    Planet::PlanetarySystem::WaterOwner o;
    o.origin = m_tangent + m_axisX * root.rect.x0 + m_axisZ * root.rect.z0 + m_axisY * m_rest;
    o.axisX = m_axisX; o.axisZ = m_axisZ; o.lengthX = root.rect.w(); o.lengthZ = root.rect.h();
    // DÓNDE DIBUJA de verdad cada nivel, del más fino al más grueso: fuera de ahí el agua la pone el pase del terreno.
    {
        std::vector<int> order;
        for (int i = 0; i < m_levels.levelCount(); ++i) order.push_back(i);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return m_levels.view(a).depth > m_levels.view(b).depth; });
        DrawnWater drawn;
        for (int i : order) {
            const LiquidLevels::View v = m_levels.view(i);
            if (!v.ready || !v.drawMask) continue;   // sin dibujar aún: manda su padre
            const auto& c = v.sim->config();
            // En 3D la malla sale del campo, también donde la cota no vale (una cresta que rompe): su rectángulo entero.
            drawn.add((float)(v.originSea.x - root.rect.x0 + 0.5 * v.dx), (float)(v.originSea.y - root.rect.z0 + 0.5 * v.dx), (float)v.dx, c.nx, c.nz,
                      v.parent >= 0 ? 0.5f : 0.0f, v.integrated ? *v.drawMask : std::vector<float>((size_t)c.nx * c.nz, 1.0f));
        }
        // Una versión nueva solo si cambia: la orilla se mueve despacio y la zona, a saltos.
        auto map = std::make_shared<DrawnWaterMap>(DrawnWaterMap{ drawn.packed(), o.origin });
        if (!m_drawnId) m_drawnId = Renderer::resources().create("agua_dibujada", false);
        if (!m_drawnMap || m_drawnMap->words != map->words || m_drawnMap->origin != map->origin) {
            m_drawnMap = map;
            Renderer::resources().publish<DrawnWaterMap>(m_drawnId, map, [](const void* cpu) {
                const auto& m = *static_cast<const DrawnWaterMap*>(cpu);
                Renderer::GpuSet g;
                g.buffers.push_back(RHI::device()->createBuffer(RHI::BufferUsage::Storage, m.words.size() * sizeof(uint32_t), m.words.data(), RHI::BufferMemory::Static));
                g.meta = std::make_shared<const glm::dvec3>(m.origin);
                return g;
            });
        }
        o.drawn = m_drawnId;
    }
    // El nivel más fino que tiene el punto (los finos van detrás) y los 4 centros de columna de alrededor con sus pesos: BILINEAL, como la
    // superficie que se dibuja (`iso_mesh.vert`). Con la columna más cercana, la cota del nadador (ojos a 12 cm) saltaba media ola respecto a
    // lo que se veía y la cresta dibujada le pasaba por encima.
    struct Bil { size_t li = 0; size_t q[4]{}; double w[4]{}; };
    auto find = [](const Snap& sn, const glm::dvec3& p, bool vel, Bil& b) {
        const glm::dvec3 rel = p - sn.tangent;
        const double xs = glm::dot(rel, sn.ax), zs = glm::dot(rel, sn.az);
        for (int i = (int)sn.levels.size() - 1; i >= 0; --i) {
            const LevelSnap& L = sn.levels[(size_t)i];
            const size_t need = (size_t)L.nx * L.nz * (vel ? 2 : 1);
            if ((vel ? L.vel.size() : L.surf.size()) < need || xs < L.rect.x0 || xs > L.rect.x1 || zs < L.rect.z0 || zs > L.rect.z1) continue;
            const double gx = std::clamp((xs - L.origin.x) / L.dx - 0.5, 0.0, (double)L.nx - 1.0), gz = std::clamp((zs - L.origin.y) / L.dx - 0.5, 0.0, (double)L.nz - 1.0);
            const int i0 = std::min((int)gx, std::max(L.nx - 2, 0)), k0 = std::min((int)gz, std::max(L.nz - 2, 0));
            const int i1 = std::min(i0 + 1, L.nx - 1), k1 = std::min(k0 + 1, L.nz - 1);
            const double fx = gx - i0, fz = gz - k0;
            b.li = (size_t)i;
            b.q[0] = (size_t)k0 * L.nx + i0; b.q[1] = (size_t)k0 * L.nx + i1; b.q[2] = (size_t)k1 * L.nx + i0; b.q[3] = (size_t)k1 * L.nx + i1;
            b.w[0] = (1 - fx) * (1 - fz); b.w[1] = fx * (1 - fz); b.w[2] = (1 - fx) * fz; b.w[3] = fx * fz;
            return true;
        }
        return false;
    };
    // + LAS OLAS SUB-CELDA que el dibujo desplaza (`iso_mesh.vert`): con el mismo apagado por la malla del nivel (λ de 2 a 4 celdas), así
    // el nadador y los cuerpos se mecen con lo que se ve, como con el agua de siempre.
    const auto subWaves = std::make_shared<std::vector<Physics::Fluid::SubcellWave>>(m_subcellWaves);
    const double subT = m_worldTime - m_timeBase;
    o.level = [s, find, subWaves, subT](const glm::dvec3& p) {
        Bil b;
        if (!find(*s, p, false, b)) return std::numeric_limits<double>::quiet_NaN();
        const LevelSnap& L = s->levels[b.li];
        // SOLO LAS COLUMNAS CON AGUA (27-11, como el dibujo `wetBilinear`): una sin agua lleva de cota de dibujo `lecho − 2·celda` ("no pone
        // nada"); mezclada, el nadador "flotaba" cientos de metros bajo tierra. Sin ninguna con agua: NaN — manda lo de fuera (lago, mar).
        double e = 0.0, wsum = 0.0;
        for (int c = 0; c < 4; ++c) {
            const bool wet = L.bed.size() <= b.q[c] || (double)L.surf[b.q[c]] > (double)L.bed[b.q[c]] + 0.01;
            if (wet) { e += b.w[c] * (double)L.surf[b.q[c]]; wsum += b.w[c]; }
        }
        if (wsum <= 1e-9) return std::numeric_limits<double>::quiet_NaN();
        e /= wsum;
        const glm::dvec3 rel = p - s->tangent;
        const double xs = glm::dot(rel, s->ax), zs = glm::dot(rel, s->az);
        double hs = 0.0;
        for (const auto& w : *subWaves) {
            const double lam = 2.0 * 3.14159265358979 / std::max((double)std::hypot(w.kx, w.kz), 1e-9);
            if (lam >= Physics::Fluid::LiquidLevels::physicalCutoff(L.dx, L.integrated)) continue;   // esa la lleva la física del nivel (en `surf`)
            const double t = std::clamp((lam - 2.0 * L.dx) / (2.0 * L.dx), 0.0, 1.0), fade = t * t * (3.0 - 2.0 * t);
            hs += (double)w.amp * std::cos((double)w.kx * xs + (double)w.kz * zs - (double)w.omega * subT + (double)w.phase) * fade;
        }
        return L.y0 + e + hs;
    };
    // LA CORRIENTE en la superficie (un nivel integrado: su caudal entre su fondo; uno 3D, sus caras bajo la superficie).
    o.velocity = [s, find](const glm::dvec3& p) {
        Bil b;
        if (!find(*s, p, true, b)) return glm::dvec3(std::numeric_limits<double>::quiet_NaN());
        const LevelSnap& L = s->levels[b.li];
        double ux = 0.0, uz = 0.0; for (int c = 0; c < 4; ++c) { ux += b.w[c] * (double)L.vel[2 * b.q[c]]; uz += b.w[c] * (double)L.vel[2 * b.q[c] + 1]; }
        return s->ax * ux + s->az * uz;
    };
    // (05-12) LA PRESIÓN sobre la piel de un casco: del nivel MÁS FINO con presión leída que tenga todas sus caras (el que lo resuelve con
    // más detalle; los cascos solo van a los que lo resuelven, ver `forces`). Ninguno: false — el cuerpo flota con la cota.
    const glm::dvec3 cen = m_center; const double rad = m_radius;
    o.pressure = [s, cen, rad](const glm::dvec3* p, const glm::dvec3* n, size_t count, double* out) {
        if (count == 0) return false;
        double x0 = 1e30, x1 = -1e30, z0 = 1e30, z1 = -1e30;
        for (size_t i = 0; i < count; ++i) {
            const glm::dvec3 rel = p[i] - s->tangent;
            const double xs = glm::dot(rel, s->ax), zs = glm::dot(rel, s->az);
            x0 = std::min(x0, xs); x1 = std::max(x1, xs); z0 = std::min(z0, zs); z1 = std::max(z1, zs);
        }
        for (int li = (int)s->levels.size() - 1; li >= 0; --li) {
            const LevelSnap& L = s->levels[(size_t)li];
            if (L.pres.empty() || x0 < L.rect.x0 || x1 > L.rect.x1 || z0 < L.rect.z0 || z1 > L.rect.z1) continue;
            Physics::Fluid::PressureGrid g;
            g.nx = L.nx; g.ny = L.ny; g.nz = L.nz; g.dx = (float)L.dx; g.pa = L.pres.data(); g.types = L.types.data();
            const glm::dvec3 ay = glm::normalize(glm::cross(s->az, s->ax));   // la vertical del mar
            for (size_t i = 0; i < count; ++i) {
                const glm::dvec3 rel = p[i] - s->tangent;
                const glm::dvec3 q(glm::dot(rel, s->ax) - L.origin.x, glm::length(p[i] - cen) - rad - L.y0, glm::dot(rel, s->az) - L.origin.y);
                const glm::dvec3 nl(glm::dot(n[i], s->ax), glm::dot(n[i], ay), glm::dot(n[i], s->az));
                out[i] = Physics::Fluid::sampleLiquidPressure(g, q, nl);
            }
            return true;
        }
        return false;
    };
    f.planets->setWaterOwner(o);
    m_ownerPlanets = f.planets;
}

void LiquidSea::prepare(RHI::Context* ctx, const Frame& f) {
    if (!ctx || !f.camera || !f.planets) return;
    HARUKA_PROFILE("liquidsea.prepare");
    if (!ensureGpu()) return;
    m_clock += f.dt;
    if (f.dt > 0.0f) m_frameDtAvg += (std::clamp((double)f.dt, 1.0 / 240.0, 0.1) - m_frameDtAvg) * 0.05;   // ~20 frames
    m_worldTime = f.planets->simulationTime();
    // NO DURANTE EL ARRANQUE DEL AGUA : el mar de aquí aún no es el de verdad.
    if (const auto* tp = f.planets->activeTerrestrial(); !tp || !tp->waterAtPace()) { if (active()) disable(); return; }
    // RECOLOCAR: el ojo se apartó del centro, o su altura cambió tanto que el horizonte es otro.
    const glm::dvec3 cam(f.camera->position);
    bool want = !active();
    if (!want) {
        const glm::dvec3 rel = cam - m_tangent;
        const double off = std::hypot(glm::dot(rel, m_axisX), glm::dot(rel, m_axisZ));
        const double h = std::max(glm::length(cam - m_center) - m_radius - m_rest, 2.0);
        const double horizon = std::clamp(std::sqrt(2.0 * m_radius * h), kMinHorizonM, kMaxHorizonM);
        want = off > kRecentreFrac * m_rootSide || horizon > 0.75 * m_rootSide || horizon < 0.2 * m_rootSide;
    }
    if (want && !rebuild(f)) return;
    if (!active()) return;

    { HARUKA_PROFILE("liquidsea.feedRoot"); feedRoot(f); }
    forces(f);
    waterCycle(f);
    if (m_clock - m_lastPlan > kPlanEveryS) { HARUKA_PROFILE("liquidsea.plan"); planLevels(ctx, f); m_lastPlan = m_clock; }
    if (m_clock - m_lastSubcell > 2.0) { HARUKA_PROFILE("liquidsea.subcell"); updateSubcell(f); m_lastSubcell = m_clock; }
    m_levels.setSeaWaves(m_subcellPacked, (int)m_subcellWaves.size(), m_worldTime - m_timeBase,
                         m_levels.view(0).sim ? (double)m_levels.view(0).sim->config().gravity : 9.81);
    { HARUKA_PROFILE("liquidsea.step"); m_levels.step(ctx, f.dt); }
    uploadSubcell();

    // LA SUPERFICIE DE CADA NIVEL, y la rejilla del borde de cada hijo (se funde con la cota de su padre).
    RHI::Device* dev = RHI::device();
    const int n = m_levels.levelCount();
    // Each INDEX's mesh, with capacity for the level it holds TODAY (on replanning levels change index). It
    // grows with the level (whose size the budget already limits) up to a MEMORY cap (6 M, ~190 MB); if
    // still full, the log warns (`pollCount` ≥ capacity). See docs/history/2026-11-27-liquid-sea-changes.md
    auto isoCap = [](const LiquidLevels::View& v) {
        return (uint32_t)std::clamp((long)v.sim->config().nx * v.sim->config().nz * 12L, 30000L, 6000000L) / 3u * 3u;
    };
    while ((int)m_iso.size() < n) m_iso.push_back(std::make_unique<Renderer::IsoSurface>());
    for (int i = 0; i < n; ++i) {
        const LiquidLevels::View v = m_levels.view(i);
        if (!v.sim || v.integrated) continue;   // (los integrados no extraen malla)
        const uint32_t cap = isoCap(v);
        if (m_iso[(size_t)i]->capacity() < cap && !m_iso[(size_t)i]->init(dev, cap)) return;
    }
    m_drawUbo.resize((size_t)n);
    for (int i = 0; i < n; ++i) {
        const LiquidLevels::View v = m_levels.view(i);
        if (!v.sim) continue;
        Physics::Fluid::ApicFluid* sim = m_levels.level(i);
        if (!RHI::valid(m_drawUbo[(size_t)i]))
            m_drawUbo[(size_t)i] = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(Renderer::IsoSurface::DrawUBO), nullptr, RHI::BufferMemory::Dynamic);
        if (v.integrated) continue;   // una rejilla de alturas: sin campo ni extracción (`heightfield_mesh.vert`)
        HARUKA_GPU_SCOPE(LiquidLevels::drawScopeName(v.depth));   // el dibujo también es del presupuesto
        sim->buildField(ctx);
        Renderer::IsoSurface::Grid g;
        g.nodes = sim->fieldDims(); g.periodicZ = false; g.cell = sim->config().dx; g.iso = 0.5f;
        g.openSides = true; g.openBottom = true; g.attributeOffset = sim->aerationOffset();
        m_iso[(size_t)i]->extract(ctx, sim->field(), g);
    }
    // `HARUKA_LIQUID_TRACE=1` (diagnóstico): cada 5 s, por nivel, la cota media leída (y común), las columnas secas y los vértices de su malla.
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
    if (s_trace && m_clock - m_lastTrace > 5.0) {
        m_lastTrace = m_clock;
        {   // el OJO frente a la superficie justo ahí (la línea de flotación)
            const glm::dvec3 cam(f.camera->position);
            const double camY = glm::length(cam - m_center) - m_radius;
            const double lvl = f.planets->sampleWaterLevel(cam);
            HARUKA_LOGI("LiquidSea", "traza coste: %.2f ms de GPU por frame (medido, ventana de 30) · presupuesto %.2f ms", m_levels.lastMs(), m_levels.config().budgetMs);
            HARUKA_LOGI("LiquidSea", "traza ojo: %.2f m sobre el reposo · el agua ahí %+.2f m · el ojo %+.2f m sobre la superficie", camY - m_rest,
                        std::isfinite(lvl) ? lvl - m_rest : 0.0, std::isfinite(lvl) ? camY - lvl : 0.0);
        }
        // (05-12) LOS CASCOS: cuáles flotan por la presión del líquido y la celda que piden.
        if (f.physics) for (const auto& b : f.physics->getBodies())
            if (b && !b->hull.empty() && !b->hullPanels.empty())
                HARUKA_LOGI("LiquidSea", "traza casco %s: %s · %zu paneles", b->name.c_str(),
                            b->waterByPressure ? "flota por la PRESIÓN del líquido" : "flota por la cota (el líquido no lo resuelve aquí)", b->hullPanels.size());
        for (const auto& hn : m_hullNeeds) HARUKA_LOGI("LiquidSea", "traza casco pide celda %.3f m en %.0f m", hn.wantDx, hn.radius);
        for (int i = 0; i < n; ++i) {
            const LiquidLevels::View v = m_levels.view(i);
            if (!v.sim) continue;
            double sum = 0.0; int dry = 0, cnt = 0;
            if (v.surface) for (size_t q = 0; q < v.surface->size(); ++q) {
                sum += (*v.surface)[q]; ++cnt;
                if ((*v.surface)[q] < v.sim->config().bed[q] + 0.05f) ++dry;
            }
            const int64_t verts = i < (int)m_iso.size() ? m_iso[(size_t)i]->pollCount(ctx) : -1;
            if (verts >= 0 && i < (int)m_iso.size() && (uint64_t)verts >= m_iso[(size_t)i]->capacity())
                HARUKA_LOGW("LiquidSea", "nivel %d: la malla LLENA (%lld vértices de %u): falta agua por dibujar", i, (long long)verts, m_iso[(size_t)i]->capacity());
            HARUKA_LOGI("LiquidSea", "traza nivel %d (%.2f m, %s): cota media %+.3f m (%d columnas leídas, %d secas) · vértices %lld · agujeros %zu · cascos %zu (presión %zu celdas)",
                        i, v.dx, v.integrated ? "int" : "3D", cnt ? sum / cnt + v.y0 - m_rest : 0.0, cnt, dry, (long long)verts, v.holes.size(),
                        v.hulls ? v.hulls->size() : (size_t)0, v.pressure ? v.pressure->size() : (size_t)0);
        }
    }
    { HARUKA_PROFILE("liquidsea.publishOwner"); publishOwner(f); }
}

RHI::BufferHandle LiquidSea::zeroSeaUbo(RHI::Device* dev) {
    if (!RHI::valid(m_zeroSeaUbo) && dev) {
        const std::vector<uint8_t> z(4096, 0);
        m_zeroSeaUbo = dev->createBuffer(RHI::BufferUsage::Uniform, z.size(), z.data(), RHI::BufferMemory::Static);
    }
    return m_zeroSeaUbo;
}

void LiquidSea::draw(RHI::Context* ctx, const Frame& f) {
    if (!ctx || !active() || !f.camera || !m_gpuReady) return;
    HARUKA_PROFILE("liquidsea.draw"); HARUKA_GPU_SCOPE("liquidsea.draw");
    RHI::Device* dev = RHI::device();
    const glm::dvec3 cam(f.camera->position);
    const glm::mat4 view = f.camera->getViewMatrix();
    static const bool s_debug = std::getenv("HARUKA_LIQUID_DEBUG") != nullptr;
    // `HARUKA_LIQUID_ONLY=<n>` (diagnóstico): dibujar solo el nivel n (0 = la raíz) — para saber de quién es un defecto del dibujo.
    static const int s_only = std::getenv("HARUKA_LIQUID_ONLY") ? std::atoi(std::getenv("HARUKA_LIQUID_ONLY")) : -1;
    const int n = std::min<int>(m_levels.levelCount(), (int)m_iso.size());
    // EL OJO, ¿fuera o bajo el agua? (la cota que se nada en la cámara): el material distingue así la espalda de una ola en el borde de una
    // malla de lo que es mirar el agua desde dentro (`water_surface.frag`, `uMisc.w`).
    float eyeState = 1.0f;
    if (f.planets) {
        const double lvl = f.planets->sampleWaterLevel(cam);
        if (std::isfinite(lvl) && lvl > -1e20 && (glm::length(cam - m_center) - m_radius) < lvl) eyeState = 2.0f;
    }
    // EL MAR ABIERTO para el material (el grano que cada nivel no resuelve, el mismo que pinta el mar de fuera).
    Renderer::IsoSurface::Binding sea[3];
    {
        const auto* tp = f.planets ? f.planets->activeTerrestrial() : nullptr;
        if (tp && tp->openSea().ready()) { const auto sb = tp->openSea().binding(); WaterMaterial::seaBindings(sb.params, sb.surface, sb.wind, sea); }
        else WaterMaterial::seaBindings({}, {}, {}, sea);
    }
    // La disposición, al log cuando cambia (diagnóstico de lo que se ve): celda, forma y rectángulo de cada nivel.
    if (n != m_loggedLevels) {
        m_loggedLevels = n;
        for (int i = 0; i < n; ++i) {
            const LiquidLevels::View v = m_levels.view(i);
            if (!v.sim) continue;
            const auto& c = v.sim->config();
            HARUKA_LOGI("LiquidSea", "nivel %d: celda %.2f m · %s · %d x %d x %d · padre %d · x [%.0f, %.0f] z [%.0f, %.0f] · y0 %.2f", i, v.dx,
                        v.integrated ? "INTEGRADO" : "3D", c.nx, c.ny, c.nz, v.parent, v.rect.x0, v.rect.x1, v.rect.z0, v.rect.z1, v.y0);
        }
    }
    // CHILDREN FIRST: they write depth, and in the strip where they overlap their parent (one child cell,
    // see `LiquidLevels::view`) the parent stays behind — one sheet, not two translucent ones.
    std::vector<int> order;
    for (int i = 0; i < n; ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return m_levels.view(a).depth > m_levels.view(b).depth; });
    for (int i : order) {
        const LiquidLevels::View v = m_levels.view(i);
        if (!v.sim || i >= (int)m_drawUbo.size() || !RHI::valid(m_drawUbo[(size_t)i])) continue;
        if (s_only >= 0 && i != s_only) continue;
        // A LEVEL THAT HAS NOT STEPPED YET IS NOT DRAWN: its field before the first step is not water. Its
        // parent keeps covering its place until then (`LiquidLevels::view`, holes only for ready children).
        if (!v.ready) continue;
        Renderer::IsoSurface::DrawUBO u;
        u.viewProj = f.camera->getProjectionMatrix(f.aspect) * glm::mat4(glm::mat3(view));
        // Su esquina en el plano tangente (la curvatura la baja el vertex: r²/2R desde el punto de tangencia, `misc.z`).
        u.originEye = glm::vec4(glm::vec3(m_tangent + m_axisX * v.originSea.x + m_axisZ * v.originSea.y + m_axisY * v.y0 - cam), 0.0f);
        u.axisX = glm::vec4(glm::vec3(m_axisX), 0.0f); u.axisY = glm::vec4(glm::vec3(m_axisY), 0.0f); u.axisZ = glm::vec4(glm::vec3(m_axisZ), 0.0f);
        u.misc = glm::vec4(10.0f, s_debug ? 1.0f : 0.0f, (float)(0.5 / m_radius), eyeState);
        const auto& c = v.sim->config();
        // THE SEAM WITH THE PARENT: the child's border blends with the parent's surface read AS IS on the GPU
        // (its surface buffer: the drawn height if integrated, the height if 3D), bilinear between column
        // centres — what the parent paints. Only once the parent has stepped (non-empty surface).
        const LiquidLevels::View P = v.parent >= 0 ? m_levels.view(v.parent) : LiquidLevels::View{};
        const bool edgeGrid = P.sim && P.surface && !P.surface->empty();
        const auto* pc = edgeGrid ? &P.sim->config() : nullptr;
        const double band = m_levels.config().bandCells * v.dx;
        // (z, w: las olas sub-celda del borde — λ de corte propio y celda del padre, `uploadSubcell`)
        const glm::vec2 scut = i < (int)m_subcellCut.size() ? m_subcellCut[(size_t)i] : glm::vec2(0.0f);
        u.edge = glm::vec4((float)band, (float)(m_rest - v.y0), scut.x, scut.y);   // la raíz se funde con el reposo; un hijo, con su padre
        u.edgeRect = glm::vec4(0.0f, (float)(c.nx * v.dx), 0.0f, (float)(c.nz * v.dx));
        u.edgeField = edgeGrid ? glm::vec4((float)(P.originSea.x + 0.5 * P.dx - v.originSea.x), (float)(P.originSea.y + 0.5 * P.dx - v.originSea.y),
                                           (float)P.dx, 2.0f) : glm::vec4(0.0f);   // (2: con la máscara del padre detrás: solo su agua)
        u.edgeDims = edgeGrid ? glm::vec4((float)pc->nx, (float)pc->nz,
                                          (float)(Physics::Fluid::ApicFluid::kPartDrawEta * pc->nx * pc->nz), (float)(P.y0 - v.y0))
                              : glm::vec4(0.0f);
        const int nw = i < (int)m_subcellCount.size() ? m_subcellCount[(size_t)i] : 0;
        u.subcell = glm::vec4((float)nw, (float)(m_worldTime - m_timeBase), (float)v.originSea.x, (float)v.originSea.y);
        for (size_t h = 0; h < 4; ++h) u.holes[h] = h < v.holes.size() ? v.holes[h] : glm::vec4(0.0f);
        // LA COTA DEL DIBUJO, en TODOS los niveles (integrados: sus columnas mojadas; 3D: donde el agua es suave, `S_DRAWMASK`): la
        // superficie va a ella, del buffer de superficie del líquido tal cual (en la GPU). Lo que se ve = lo que se nada = lo que ve el borde.
        u.level = glm::vec4((float)c.nx, (float)c.nz, (float)v.dx, 1.0f);
        dev->updateBuffer(m_drawUbo[(size_t)i], 0, sizeof(u), &u);
        HARUKA_GPU_SCOPE(LiquidLevels::drawScopeName(v.depth));
        const RHI::BufferHandle edgeBuf = edgeGrid ? P.sim->surface() : RHI::BufferHandle{};
        const RHI::BufferHandle subBuf = nw > 0 && i < (int)m_subcellBuf.size() ? m_subcellBuf[(size_t)i].get() : RHI::BufferHandle{};
        if (v.integrated) {
            // LA REJILLA DE ALTURAS: dos triángulos por cuadro entre centros de columna (los cuadros sin agua, fuera de la vista).
            ctx->bindPipeline(m_hfPipe);
            ctx->bindUniformBuffer(0, m_drawUbo[(size_t)i]);
            ctx->bindStorageBuffer(5, RHI::valid(edgeBuf) ? edgeBuf : v.sim->surface());
            ctx->bindStorageBuffer(6, RHI::valid(subBuf) ? subBuf : v.sim->surface());
            ctx->bindStorageBuffer(7, v.sim->surface());
            for (const auto& b : sea) {
                if (!RHI::valid(b.buffer)) continue;
                if (b.uniform) ctx->bindUniformBuffer(b.slot, b.buffer); else ctx->bindStorageBuffer(b.slot, b.buffer);
            }
            if (!RHI::valid(sea[0].buffer)) { ctx->bindUniformBuffer(27, zeroSeaUbo(dev)); ctx->bindStorageBuffer(22, v.sim->surface()); ctx->bindStorageBuffer(23, v.sim->surface()); }
            ctx->draw((uint32_t)((c.nx - 1) * (c.nz - 1) * 6));
            continue;
        }
        if (i >= (int)m_iso.size()) continue;
        m_iso[(size_t)i]->draw(ctx, m_pipe, m_drawUbo[(size_t)i], edgeBuf, subBuf, v.sim->surface(), sea, 3);
    }
}

} // namespace Haruka::World::Water

#endif // HARUKA_MOD_FLUIDS
