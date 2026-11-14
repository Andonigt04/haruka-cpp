#include "Haruka/Core/Modules.h"   // HARUKA_MOD_FLUIDS: el solver es del módulo de fluidos
#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/World/Water/LiquidPatch.h"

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
constexpr int    kPressureIt  = 40;
constexpr int    kMaxSubsteps = 2;       ///< más lento de lo que pide el frame → el agua va a cámara lenta
constexpr double kRebuildEvery = 2.0;    ///< s entre re-siembras, como mucho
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
        if (RHI::valid(m_probeBuf)) dev->destroy(m_probeBuf);
        if (RHI::valid(m_surfBuf)) dev->destroy(m_surfBuf);
    }
    m_pipe = {}; m_drawUbo = {}; m_probeBuf = {}; m_probeBytes = 0; m_probeFence = {};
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
                v += st.Q * (Water::OpenSea::drawWeight(tp->planetWater().cellSizeAt(p), st.lambdaP) * kp / std::tanh(kp * h));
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

bool LiquidPatch::rebuild(const Frame& f, float dx, int nCells) {
    m_active = false;
    glm::dvec3 pc; double R = 0.0;
    if (!f.planets || !f.planets->getActivePlanet(pc, R) || R <= 0.0) return false;
    const glm::dvec3 cam(f.camera->position);
    const glm::dvec3 up = glm::normalize(cam - pc);
    // El NIVEL DE REPOSO: un lago horneado bajo la cámara (su lámina, > 0), o el mar CON SU MAREA.
    // Con la cota 0 fija, en marea baja el parche era un bloque de agua 0,5 m sobre la arena seca.
    const auto s = f.planets->sampleSurface(cam);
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
    const int n = std::clamp((int)std::ceil(wantLength / dx), 16, 400);
    const int nz = std::clamp(nCells / (n * ny), kMinWidthCells, 400);
    const double side = n * (double)dx, width = nz * (double)dx;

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
    const glm::dvec3 along = glm::length(slope) > 2e-3 * 2.0 * probe ? slope : wind;
    const glm::dvec3 X = glm::length(along) > 1e-6 ? glm::normalize(along) : X0;
    const glm::dvec3 Z = glm::cross(X, up);
    const glm::dvec3 origin = foot - X * (side * 0.5) - Z * (width * 0.5) - up * depth;

    Physics::Fluid::ApicFluid::Config c;
    c.nx = n; c.nz = nz; c.ny = ny; c.dx = dx;
    c.dt = std::min(1.0f / 60.0f, 0.5f * dx / 3.0f);            // CFL 0,5 con ~3 m/s de agua
    c.pressureIters = kPressureIt;
    // LA GRAVEDAD DE LA FÍSICA (`IEnvironment`), la misma que mueve los cuerpos que flotan aquí; no un
    // 9,81 propio. El parche es pequeño: vale la del centro, y su vertical ya es `up`.
    if (f.physics) c.gravity = (float)glm::length(f.physics->gravityAt(foot));
    c.periodicZ = true;
    c.fillLevel = (float)depth;
    c.bed.assign((size_t)n * nz, 0.0f);
    // Se siembra con la cota del mar de ahora, no plano: si no, cada borde entra de golpe en un agua que no es la suya.
    m_origin = origin; m_axisX = X; m_axisY = up; m_axisZ = Z;
    m_dx = dx; m_depthM = depth; m_nx = n; m_ny = ny; m_nz = nz;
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

    static const double budgetMs = [] { const char* e = std::getenv("HARUKA_LIQUID_BUDGET_MS"); return e ? std::atof(e) : kBudgetMs; }();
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

    // ¿Recolocar? Lejos del centro, o el tamaño que se pide difiere bastante del que hay.
    bool want = !m_active;
    if (m_active) {
        const glm::dvec3 center = m_origin + m_axisX * (0.5 * m_dx * m_nx) + m_axisZ * (0.5 * m_dx * m_nz) + m_axisY * m_depthM;
        const glm::dvec3 d = cam - center;
        const double horiz = glm::length(d - m_axisY * glm::dot(d, m_axisY));
        // La franja no tiene que contener a la cámara: se mira desde fuera. Se recoloca al irse más de medio largo.
        const double side = m_dx * m_nx;
        want = horiz > 0.5 * side
            || std::abs(dxWant - m_dx) > 0.25f * m_dx
            || cellsWant > m_cells * 1.25 || cellsWant < m_cells * 0.8;
    }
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
            spheres.push_back({ glm::vec3(l), (float)r,
                                glm::vec3((float)glm::dot(b->velocity, m_axisX), (float)glm::dot(b->velocity, m_axisY),
                                          (float)glm::dot(b->velocity, m_axisZ)) });
            if ((int)spheres.size() >= Physics::Fluid::ApicFluid::kMaxSpheres) break;
        }
    }
    m_sim->setForcing(windAccel, spheres);
    // EL MAR, POR EL BORDE. Su vertical en la superficie sale de cómo cambia su cota, en una ventana de `kInflowRateS`:
    // la cota del mar llega a saltos (su lectura de la GPU), y entre dos frames un salto de 1 cm serían metros por segundo.
    { HARUKA_PROFILE("liquid.inflow");
      sampleSea(f, false);
      if (m_inPrevClock < 0.0) m_inPrevClock = m_clock;
      const double since = m_clock - m_inPrevClock;
      if (since >= kInflowRateS) {
          m_inRate.resize(m_inEta.size());
          for (size_t c = 0; c < m_inEta.size(); ++c) m_inRate[c] = (m_inEta[c] - m_inEtaPrev[c]) / (float)since;
          m_inEtaPrev = m_inEta; m_inPrevClock = m_clock;
      }
      if (m_inRate.size() == m_inEta.size())
          for (size_t c = 0; c < m_inEta.size(); ++c) m_inVel[c].y = m_inRate[c];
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
      m_iso.extract(ctx, m_sim->field(), g); }
    probeCurl(ctx);
    publishOwner(ctx, f);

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
        HARUKA_LOGDIAG("Liquido", "%.2f ms GPU (media, presupuesto %.1f) · celda %.2f m · %d celdas · %d partículas · %d esferas · %d pasos · superficie %lld vértices (de una lectura anterior)",
                       m_msSmooth, kBudgetMs, m_dx, m_cells, m_sim->particleCount(), (int)spheres.size(), steps, (long long)verts);
    }
}

void LiquidPatch::publishOwner(RHI::Context* ctx, const Frame& f) {
    RHI::Device* dev = RHI::device();
    const glm::dvec3 origin = m_origin + m_axisY * m_depthM;
    if (!m_owner || m_owner->nx != m_nx || m_owner->nz != m_nz || m_owner->origin != origin) {
        // Franja nueva: su zona es suya desde ya; hasta la primera lectura, la cota de siempre (`level` da NaN).
        m_owner = std::make_shared<OwnerState>();
        m_owner->nx = m_nx; m_owner->nz = m_nz; m_owner->dx = m_dx; m_owner->baseM = m_baseM;
        m_owner->origin = origin; m_owner->axisX = m_axisX; m_owner->axisZ = m_axisZ;
        Planet::PlanetarySystem::WaterOwner o;
        o.origin = origin; o.axisX = m_axisX; o.axisZ = m_axisZ;
        o.lengthX = m_nx * (double)m_dx; o.lengthZ = m_nz * (double)m_dx;
        o.level = [s = m_owner](const glm::dvec3& p) {
            if (s->eta.empty()) return std::numeric_limits<double>::quiet_NaN();
            const glm::dvec3 d = p - s->origin;
            const int i = std::clamp((int)(glm::dot(d, s->axisX) / s->dx), 0, s->nx - 1);
            const int k = std::clamp((int)(glm::dot(d, s->axisZ) / s->dx), 0, s->nz - 1);
            return s->baseM + (double)s->eta[(size_t)k * s->nx + i];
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
    if (!s_dir) return;
    RHI::Device* dev = RHI::device();
    if (RHI::valid(m_probeFence)) {
        if (!ctx->waitFence(m_probeFence, 0)) return;
        ctx->deleteFence(m_probeFence); m_probeFence = {};
        const float* field = (const float*)dev->mappedData(m_probeBuf);
        if (!field) return;
        // El tubo, igual que en el banco: en una columna, aire (≥ 2 celdas) con agua (≥ 2 celdas) encima y agua debajo.
        const glm::ivec3 d = m_probeDims;
        const auto wet = [&](int i, int j, int k) { return field[((size_t)k * d.y + j) * d.x + i] > 0.5f; };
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
    if (m_clock - m_probeLast < 0.1) return;
    m_probeLast = m_clock;
    const glm::ivec3 d = m_sim->fieldDims();
    const size_t bytes = (size_t)d.x * d.y * d.z * sizeof(float);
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
    dev->updateBuffer(m_drawUbo, 0, sizeof(u), &u);
    m_iso.draw(ctx, m_pipe, m_drawUbo);
}

} // namespace Haruka::World::Water

#endif // HARUKA_MOD_FLUIDS
