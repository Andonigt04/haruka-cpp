/**
 * @file PlanetarySystem.cpp
 * @brief `PlanetarySystem`: los planetas, sus órbitas y todo lo que se le puede
 *        preguntar a una superficie.
 *
 * Este sistema es la **autoridad sobre el terreno**. Cuando la física quiere
 * saber a qué altura está el suelo, cuando el jugador cava, cuando el agua
 * necesita su nivel o cuando el clima pide su muestra, la respuesta sale de aquí
 * y no de la malla que se está dibujando. Esa es la razón de que existan
 * `sampleTerrainHeight()`, `sampleSurface()`, `sampleWaterLevel()`,
 * `getSeaSurface()`, `weatherAt()` y `groundCoverAt()`: son el contrato de
 * @ref Haruka::Physics::IWorldProvider visto desde el lado del mundo.
 *
 * Los bloques del fichero:
 *
 * - **Órbitas** — `updateOrbits()`, `setPlanetOrbit()`, `validateOrbits()`.
 * - **Escena** — `buildFromScene()` / `syncFromScene()` / `updatePlanetFromScene()`:
 *   el planeta se construye a sí mismo desde su configuración.
 * - **Muestreo** — las funciones de arriba, y `groundHeightKmAtDir()` para la
 *   consulta por dirección.
 * - **Edición** — `editTerrain()` y `levelTerrain()`, que escriben en el mapa de
 *   alturas del autor (`editHeightsInRadius`, indexado por `dirToHeightKey`).
 * - **Planetas simples** — los cuerpos lejanos que solo necesitan una esfera.
 *
 * Las cifras de LOD no se escriben aquí: vienen de `core/planet/terrain_lod.h`,
 * que es el único sitio donde viven y el gemelo declarado de los shaders.
 * El oleaje también tiene gemelo (`core/planet/ocean_wave.h`), para que la física
 * y el render vean literalmente la misma ola.
 */
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/World/Terrain/TerrainPadObject.h"
#include "Haruka/World/Terrain/CubeSphere.h"
#include "Haruka/World/Terrain/TerrainGrid.h"
#include "Haruka/World/Terrain/TerrainLOD.h"   // terrainTriM: el piso del campo cercano, no un literal
#include "Haruka/World/Water/WaterFill.h"   // WATER_FILL_DRY: el centinela del mapa de lagos
#include "Haruka/World/Planet/Geology.h"       // GeologyConfig (addSimplePlanet/rebuildSimplePlanet)
#include "Haruka/World/Water/SeaState.h"   // gemelo CPU del oleaje: la física ve la MISMA ola
#include "Haruka/Renderer/PrimitiveShapes.h"
#include "Haruka/Core/Components/MeshRendererComponent.h"
#include "Haruka/World/Props/PropLayer.h"           // PropLayerTable (propLayers del surfaceConfig)
#include "Haruka/Tools/Profiler.h"   // HARUKA_PROFILE (sub-scopes de planetary.update: lod.recompute / lod.stream)

#include <chrono>
#include <glm/gtc/constants.hpp>   // two_pi (levelTerrain)
#include <algorithm>
#include <functional>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <random>
#include <filesystem>
#include "Haruka/Core/AssetPaths.h"
#include <system_error>
#include "Haruka/Core/Logger.h"
#include <utility>
#include <unordered_map>
#include <unordered_set>

namespace Haruka::World::Planet {

// ── PlanetarySystem: el orquestador fino ──────────────────────────────────
// Cada planeta (TerrestrialPlanet) se crea a sí mismo desde su config: interpreta su biomePalette,
// sus materiales, sus mapas de zona/elevación, calcula su nivel del mar, construye su malla y
// sube sus texturas. Lo que queda aquí es lo que es del SISTEMA y no de un planeta suelto: la
// lista de cuerpos con sus órbitas (cadena de padres), el clima del mundo, la superficie de
// referencia de la física, las alturas editadas por el jugador, y la selección/delegación por
// nombre hacia los planetas.

PlanetarySystem::PlanetarySystem() {}
PlanetarySystem::~PlanetarySystem() {
    TerrestrialPlanet::cleanupStatics();
}

void PlanetarySystem::init() {}

// Paso de la retícula de deformaciones. Era `ReferenceSurface::latticeStep`; se queda aquí porque es
// lo ÚNICO de esa clase que hacía algo — el resto calculaba cero.
static double terrainLatticeStep(int refLod, int chunkSize) {
    return 2.0 / (double(1u << refLod) * (double)chunkSize);
}

// Retícula de las deformaciones: los mismos valores que usaban `editTerrain` y la difunta
// `ensureReferenceSurface`, ahora en un solo sitio.
static constexpr int kEditRefLod    = 4;
static constexpr int kEditChunkSize = 24;

uint64_t PlanetarySystem::dirToHeightKey(const glm::dvec3& dir, int refLod, int chunkSize) {
    Tools::PlanetFace f;
    double lx, ly;
    Terrain::dirToCubeFace(dir, f, lx, ly);
    const double step = terrainLatticeStep(refLod, chunkSize);
    const int64_t k = (int64_t)std::floor((lx + 1.0) / step);
    const int64_t l = (int64_t)std::floor((ly + 1.0) / step);
    return ((uint64_t)((int)f & 0x7))
         | ((uint64_t)((uint64_t)k & 0x1FFFFFFF) << 3)
         | ((uint64_t)((uint64_t)l & 0x1FFFFFFF) << 32);
}

void PlanetarySystem::editHeightsInRadius(std::unordered_map<uint64_t, float>& edits,
                                           const glm::dvec3& center, double radius,
                                           const std::vector<Planet>& planets,
                                           int refLod, int chunkSize,
                                           std::function<float(float)> modifyFn)
{
    if (planets.empty()) return;
    // Find nearest planet
    const Planet* planet = nullptr;
    double bestDist = 1e300;
    for (const auto& p : planets) {
        double d = glm::length(p.position - center);
        if (d < bestDist) { bestDist = d; planet = &p; }
    }
    if (!planet) return;

    const glm::dvec3 local = center - planet->position;
    const double localLen = glm::length(local);
    if (localLen < 1e-9) return;
    const glm::dvec3 centerDir = local / localLen;

    // Compute face-local bounds for the brush
    Tools::PlanetFace cf; double clx, cly;
    Terrain::dirToCubeFace(centerDir, cf, clx, cly);
    const double step = terrainLatticeStep(refLod, chunkSize);
    // Radius in face-local units
    const double radiusLocal = radius / planet->radius;
    const int brushK = std::max(1, (int)std::ceil(radiusLocal / step));
    const int64_t ck = (int64_t)std::floor((clx + 1.0) / step);
    const int64_t cl = (int64_t)std::floor((cly + 1.0) / step);

    for (int dk = -brushK; dk <= brushK; ++dk) {
        for (int dl = -brushK; dl <= brushK; ++dl) {
            const int64_t k = ck + dk, l = cl + dl;
            // Face-local position of this grid point
            const double lx2 = (double)k * step * 2.0 - 1.0 + step;
            const double ly2 = (double)l * step * 2.0 - 1.0 + step;
            if (lx2 < -1.0 || lx2 > 1.0 || ly2 < -1.0 || ly2 > 1.0) continue;
            const glm::dvec3 worldDir = Terrain::cubeFaceToDir(cf, lx2, ly2);
            const glm::dvec3 worldPt = planet->position + worldDir * planet->radius;
            const double dist = glm::length(worldPt - center);
            if (dist > radius) continue;

            const uint64_t key = dirToHeightKey(worldDir, refLod, chunkSize);
            // Falloff from center (linear)
            float falloff = 1.0f - (float)(dist / radius);
            edits[key] = modifyFn((edits.count(key) ? edits[key] : 0.0f));
        }
    }
}

void PlanetarySystem::editTerrain(const glm::dvec3& worldPos, double radius, double step, bool dig) {
    // ⚠️ UNA SOLA FORMA DE TOCAR EL MUNDO. Esto era el camino INERTE de los deltas de altura (ver
    // `warnDeformationInert`: la malla cambiaba, el bake no, y el jugador no veía nada). Ahora es un
    // TRAZO en el campo volumétrico —el mismo que rasteriza las cuevas—: picar abre aire, construir
    // pone roca; suelo, malla, colisión y agua lo leen del mismo sitio. `step` (m) es cuánto se
    // hunde el centro de la esfera bajo el punto: una palada de 4 m con radio 6 deja un hoyo de 4.
    if (auto* tp = activeTerrestrialMut()) {
        glm::dvec3 pc; double pr = 0.0;
        if (getActivePlanet(pc, pr) && pr > 0.0) {
            const glm::dvec3 rel = worldPos - pc;
            const double len = glm::length(rel);
            if (len > 1e-9) {
                const glm::dvec3 up = rel / len;
                // El centro de la esfera va `step` por debajo (picar) o por encima (construir) del
                // punto apuntado, para que la mitad de la bola no se pierda en el aire.
                const glm::dvec3 c = worldPos + up * (dig ? -step : step) * 0.5;
                shareAndApply({ dig ? GroundStroke::Op::Remove : GroundStroke::Op::Add, c, (float)radius, 0.0f });
                return;
            }
        }
    }
    // Sin planeta activo con campo: el camino viejo, que avisa de que no hace nada visible.
    const int refLod = 4;
    const int chunkSize = 24;
    const double sign = dig ? -1.0 : 1.0;
    editHeightsInRadius(m_heightEdits, worldPos, radius, m_planets, refLod, chunkSize,
                        [&](float existing) { return existing + (float)(sign * step); });
    rebuildPlanetMeshes();
}

void PlanetarySystem::shareAndApply(GroundStroke s) {
    m_lastGroundId = m_groundShare ? m_groundShare(s) : 0;
    applyGroundStroke(s, m_lastGroundId, /*mine*/true);
}

void PlanetarySystem::craterTerrain(const glm::dvec3& worldPos, double radiusM, double depthM) {
    if (radiusM <= 0.0 || depthM <= 0.0) return;
    auto* tp = activeTerrestrialMut();
    glm::dvec3 pc; double pr = 0.0;
    if (!tp || !getActivePlanet(pc, pr) || pr <= 0.0) return;
    shareAndApply({ GroundStroke::Op::Crater, worldPos, (float)radiusM, (float)depthM });
    HARUKA_LOGDIAG("Vox", "crater r=%.2f m, hondo %.2f m", radiusM, depthM);
}

double PlanetarySystem::carveTerrain(const glm::dvec3& worldPos, double radiusM, bool dig) {
    auto* tp = activeTerrestrialMut();
    glm::dvec3 pc; double pr = 0.0;
    if (!tp || radiusM <= 0.0 || !getActivePlanet(pc, pr) || pr <= 0.0) return 0.0;
    const double m3 = tp->vox().volumeIn(worldPos - pc, radiusM, dig);   // BEFORE: rock to take out, or air to fill
    if (m3 <= 0.0) return 0.0;
    shareAndApply({ dig ? GroundStroke::Op::Remove : GroundStroke::Op::Add, worldPos, (float)radiusM, 0.0f });
    return m3;
}

// Allanar = una PLATAFORMA (`Terrain::TerrainPads`): un octógono de `radius` a `targetHeight` (m sobre
// el radio base, la misma cota que `sampleHeight`) que se funde con el terreno en `radius/2`. La leen el
// render (pase de nodos) y la física (`sampleHeight`) del mismo buffer; ya no pasa por la malla que el
// bake tapaba. Cada llamada es un grupo nuevo: lo último manda.
static Terrain::TerrainPad levelPad(const glm::dvec3& dir, double radius, double targetHeight) {
    Terrain::TerrainPad pad;
    pad.center = dir;
    Terrain::tangentFrame(pad.center, pad.east, pad.north);
    pad.count = 8;
    for (int i = 0; i < 8; ++i) {
        const double a = (double)i * glm::two_pi<double>() / 8.0;
        pad.poly[i] = glm::dvec2(std::cos(a), std::sin(a)) * radius;
    }
    pad.heightM = targetHeight;
    pad.marginM = std::max(radius * 0.5, 1.0);
    return pad;
}

bool PlanetarySystem::applyGroundStroke(const GroundStroke& s, uint64_t id, bool mine) {
    TerrestrialPlanet* tp = activeTerrestrialMut();
    glm::dvec3 pc; double pr = 0.0;
    if (!tp || !getActivePlanet(pc, pr) || pr <= 0.0 || !(s.radiusM > 0.0f)) return false;
    const glm::dvec3 rel = s.pos - pc;
    if (!(glm::length(rel) > 1e-9)) return false;
    if (s.op == GroundStroke::Op::Level) {
        if (m_levelPlanet != tp) { m_levelPlanet = tp; m_levelGroups.clear(); }
        if (id && m_levelGroups.count(id)) return false;
        const int g = tp->terrainPads().addGroup({ levelPad(glm::normalize(rel), s.radiusM, s.amountM) });
        if (id) m_levelGroups[id] = g;
        return true;
    }
    Vox::VoxWorld::Brush b;
    b.op = (Vox::VoxWorld::Brush::Op)s.op;
    b.radiusM = s.radiusM;
    if (s.op == GroundStroke::Op::Crater) b.amountM = s.amountM;
    if (id) return tp->vox().strokeShared(rel, b, id, mine);
    tp->vox().stroke(rel, b);
    return true;
}

bool PlanetarySystem::retractGroundStroke(uint64_t id) {
    TerrestrialPlanet* tp = activeTerrestrialMut();
    if (!tp || !id) return false;
    if (auto it = m_levelGroups.find(id); it != m_levelGroups.end() && m_levelPlanet == tp) {
        tp->terrainPads().removeGroup(it->second);
        m_levelGroups.erase(it);
        return true;
    }
    return tp->vox().retract(id);
}

void PlanetarySystem::levelTerrain(const glm::dvec3& worldPos, double radius, double targetHeight) {
    TerrestrialPlanet* tp = activeTerrestrialMut();
    glm::dvec3 pc; double pr = 0.0;
    if (!tp || !getActivePlanet(pc, pr) || pr <= 0.0 || radius <= 0.0) return;
    const glm::dvec3 rel = worldPos - pc;
    const double len = glm::length(rel);
    if (!(len > 1e-9)) return;
    shareAndApply({ GroundStroke::Op::Level, worldPos, (float)radius, (float)targetHeight });
    HARUKA_LOGDIAG("Terrain", "allanado r=%.1f m a %.2f m (%zu plataformas)", radius, targetHeight,
                   tp->terrainPads().padCount());
}

void PlanetarySystem::levelVolume(const glm::dvec3& worldPos, double radius, double targetHeight, double& cutM3, double& fillM3) const {
    cutM3 = fillM3 = 0.0;
    glm::dvec3 pc; double pr = 0.0;
    if (!getActivePlanet(pc, pr) || pr <= 0.0 || radius <= 0.0) return;
    const glm::dvec3 rel = worldPos - pc;
    const double len = glm::length(rel);
    if (!(len > 1e-9)) return;
    const Terrain::TerrainPad pad = levelPad(rel / len, radius, targetHeight);
    Terrain::TerrainPads one;   // the same platform, alone, over the ground there is now
    one.setRadius(pr);
    one.addGroup({ pad });
    constexpr int n = 16;
    const double side = radius + pad.marginM, h = 2.0 * side / n;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const glm::dvec3 dir = glm::normalize(pad.center * pr + pad.east * ((x + 0.5) * h - side) + pad.north * ((y + 0.5) * h - side));
            const float now = (float)sampleTerrainHeight(pc + dir * (pr + targetHeight));
            const double dv = ((double)one.apply(dir, pr, now) - (double)now) * h * h;
            (dv > 0.0 ? fillM3 : cutM3) += std::fabs(dv);
        }
}

// ⚠️ LA DEFORMACIÓN DEL TERRENO NO LLEGA A LA SUPERFICIE. Aviso una vez, porque fallar en silencio
// es lo peor: el jugador cava, no pasa nada, y no hay forma de saber por qué.
//
// La cadena está rota en el paso 3:
//   1. `editTerrain` guarda el desnivel en `m_heightEdits`.                        ✅
//   2. `rebuildWithEdits` reconstruye la malla con `base + edits`.                  ✅
//   3. Pero NO rehornea el bake (`bakeHeightMap` solo lo llaman `build`/`rebuild`). ❌
//   4. Y el bake es quien manda: los dos tess eval leen `baseH` de `uHeightTex`, y
//      `sampleHeight` (la física) lee `m_heightCPU`. Las alturas de los VÉRTICES solo
//      se usan de respaldo cuando NO hay bake.
//
// Es deuda de la fase 2b: el bake pasó a ser la fuente de verdad y este camino se quedó atrás.
//
// Y no se arregla rehorneando: el bake cuesta ~2 s y se cachea por hash en disco — imposible por
// palada. Lo que hace falta es una CAPA DE DEFORMACIÓN aparte (textura dispersa de deltas) que
// muestreen los DOS lados encima del bake, con su gemelo GLSL, igual que el resto del §5.
static void warnDeformationInert() {
    static bool warned = false;
    if (warned) return;
    warned = true;
    HARUKA_LOGW("Terrain",
        "la deformacion del terreno NO tiene efecto: las ediciones van a la malla, pero la altura la "
        "manda el bake (uHeightTex / m_heightCPU) y ese no se rehornea. Hace falta una capa de "
        "deformacion muestreada por render y fisica, no un rebuild de la malla.");
}

void PlanetarySystem::rebuildPlanetMeshes() {
    warnDeformationInert();
    const int refLod = 4;
    const int chunkSize = 24;
    // Cada planeta reconstruye SU malla sobre la base con la que la construyó (la guarda en
    // `m_baseHeightFn`), sumándole las ediciones del jugador. No hay que re-derivar geología ni
    // mapas aquí: eso es del planeta, y este método solo le pasa el desfase.
    for (auto& p : m_simplePlanets) {
        auto editFn = [&](const glm::dvec3& dir) -> float {
            const uint64_t key = dirToHeightKey(dir, refLod, chunkSize);
            auto it = m_heightEdits.find(key);
            return it != m_heightEdits.end() ? it->second : 0.0f;
        };
        p->rebuildWithEdits(editFn);
    }
}

void PlanetarySystem::update(double dt, const glm::dvec3& cameraPos) {
    m_simulationTime += dt;

    // The cluster's clock replaces the local accumulator when there is one (see `setWorldClock`). It
    // goes BEFORE the `HARUKA_SIM_TIME` override below, not after, so the freeze still wins: that env
    // var exists to hold the world still for a back-to-back render comparison, and a comparison a
    // server could move is not a comparison.
    if (m_worldClock >= 0.0) m_simulationTime = m_worldClock;

    // ⚠️ `HARUKA_SIM_TIME=<segundos>` CONGELA EL RELOJ DE SIMULACION. No es para jugar: es la segunda
    // mitad de lo que hace comparables dos capturas. `HARUKA_DAY_ANGLE` fija el Sol, pero el clima,
    // las nubes y la marea van con ESTE reloj, que se acumula con el `dt` — asi que dos backends con
    // ritmos distintos llegan al mismo segundo de reloj de pared con distinto tiempo simulado.
    //
    // Sin esto, el mismo careo GL<->Vulkan daba **0,40 % a hora 1,6 y 49 % a hora 1,5**: dos angulos
    // casi iguales con resultados opuestos. Esa contradiccion no era de los backends, era de aqui.
    { static const double s_fixed = [] {
          const char* e = std::getenv("HARUKA_SIM_TIME");
          return e ? std::atof(e) : -1.0; }();
      if (s_fixed >= 0.0) m_simulationTime = s_fixed; }

    // ⚠️ UN SOLO dt PARA TODO EL FRAME. El terreno lo necesita para repartir su presupuesto de
    // streaming por SEGUNDO (ver `TerrainNodeRenderer::prepare`), y tiene que ser exactamente el
    // mismo número que mueve las órbitas, el clima y la física — no un reloj propio del renderer.
    if (auto* tpm = activeTerrestrialMut()) tpm->setFrameDelta(dt);

    // CLIMA: la seed del planeta activo siembra los frentes (idempotente) y el reloj del MUNDO los
    // mueve. Va con `m_simulationTime` y no con un steady_clock a propósito: es el mismo número que
    // usan las órbitas, y es el que el servidor puede replicar para ver la misma tormenta.
    {
        uint32_t pseed = 42; double pradius = 0.0;
        for (const auto& p : m_planets)
            if (p.isHome) { pseed = p.seed; pradius = p.radius; break; }
        m_weather.configure(pseed, pradius);
        m_weather.setTime(m_simulationTime);
    }

    // 1. Mover los planetas en sus órbitas
    { HARUKA_PROFILE("lod.orbits"); updateOrbits(dt); }
    { HARUKA_PROFILE("simple.orbits"); updateSimpleOrbits(dt); }

    // 2. EL ESTADO DEL MAR del frame. Va DESPUÉS de las órbitas porque la marea depende de dónde
    //    están la luna y el sol AHORA. Se calcula una vez, se publica a la GPU y lo lee la física:
    //    un solo cálculo, dos consumidores. Ver `OceanState`.
    { HARUKA_PROFILE("ocean.state"); updateOceanState(cameraPos); }
}

void PlanetarySystem::updateOceanState(const glm::dvec3& cameraPos) {
    glm::dvec3 pc; double pr = 0.0;
    if (!getActivePlanet(pc, pr) || pr <= 0.0) { m_oceanState = Water::oceanDefaultState(); return; }
    const glm::dvec3 rel = cameraPos - pc;
    const double len = glm::length(rel);
    const glm::dvec3 dir = (len > 1e-9) ? rel / len : glm::dvec3(0, 1, 0);

    // ── LA MAREA ────────────────────────────────────────────────────────────────────────────────
    // ⚠️ SE EVALÚA EN UN SOLO PUNTO (bajo la cámara) y se usa como ESCALAR para todo el mar visible.
    // No es pereza: el término P₂ varía a escala del PLANETA. Sobre el alcance del clipmap (16 km)
    // el coseno cambia 16/6371 = 0,0025, y como `d(3c²−1)/dc ≤ 6`, la marea se mueve ~1,5 % de su
    // amplitud de un extremo al otro de lo que se ve — centímetros. Modelarla por vértice costaría
    // los cuerpos en un UBO y una evaluación por vértice para eso.
    double tideM = 0.0;
    if (const auto* tp = activeTerrestrial()) {
        const auto& bodies = tp->tidalBodies();
        if (!bodies.empty()) {
            std::vector<glm::dvec3> pos; std::vector<double> gm;
            pos.reserve(bodies.size()); gm.reserve(bodies.size());
            for (const auto& b : bodies) { pos.push_back(b.posCenter); gm.push_back(b.gm); }
            tideM = Water::oceanTideAt(dir, pr, pos.data(), gm.data(), (int)bodies.size());
        }
    }

    // ── LA COTA DEL MAR: la marea, y nada más ──────────────────────────────────────────────────
    // Las olas escritas (trenes de Gerstner levantados por el viento filtrado, la mar de fondo del clima y el ancla
    // de su fase) se borraron el 14-11: las olas las pone la física (columnas + mar abierto, que leen el viento del
    // clima por su cuenta).
    m_oceanState.seaLevelM = (float)tideM;
    {   static int s_lastTideCm = -100000;
        const int cm = (int)std::lround(tideM * 100.0);
        if (std::abs(cm - s_lastTideCm) >= 10) { s_lastTideCm = cm; HARUKA_LOGI("Mar", "marea %.2f m", tideM); }
    }
    const WeatherSample ws = weatherAt(cameraPos);
    const float speed = glm::length(ws.wind);

    // ── TIEMPO ADVERSO: lo que hay y lo que viene ───────────────────────────────────────────────
    //
    // ⚠️ SIN ESTE LOG, «no hay tornados» y «los tornados no se dibujan» se ven exactamente igual
    // desde fuera — que es el par de síntomas que ya costó una sesión entera con el mar. Aquí sale
    // el escalón de severidad cuando CAMBIA y el embudo más cercano cuando hay alguno, con su
    // distancia: si el número dice que el más cercano está a 4000 km, el problema no es el render.
    {
        const float sev = WeatherSystem::severityAt(ws);
        const auto  cls = WeatherSystem::severityClass(sev);
        static int s_lastClass = -1;
        if ((int)cls != s_lastClass) {
            s_lastClass = (int)cls;
            HARUKA_LOGI("Clima", "%s (severidad %.2f) · viento %.1f m/s · nube %.0f-%.0f m · precip %.2f",
                        WeatherSystem::severityName(cls), sev, speed,
                        ws.cloudBaseM, ws.cloudTopM, ws.precip);
        }

        const auto& vs = activeVortices();
        static size_t s_lastN = (size_t)-1;
        if (vs.size() != s_lastN) {
            s_lastN = vs.size();
            double bestKm = -1.0; const WeatherSystem::Vortex* best = nullptr;
            for (const auto& v : vs) {
                const double km = std::acos(glm::clamp(glm::dot(dir, v.dir), -1.0, 1.0)) * pr / 1000.0;
                if (!best || km < bestKm) { bestKm = km; best = &v; }
            }
            if (best)
                HARUKA_LOGI("Clima", "%zu embudo(s) a menos de %.0f km · el mas cercano: %s a %.1f km, "
                            "%.0f m/s, nucleo %.0f m, edad %.0f%%",
                            vs.size(), WeatherSystem::kVortexSearchM / 1000.0,
                            best->overWater ? "TROMBA MARINA" : "TORNADO", bestKm,
                            (double)best->windMS, best->coreRadiusM, best->age01 * 100.0f);
            else
                HARUKA_LOGI("Clima", "sin embudos en %.0f km a la redonda",
                            WeatherSystem::kVortexSearchM / 1000.0);
        }
    }

    // Publicarlo a quien lo DIBUJA. La física lo lee de `oceanState()`, no de otra derivación.
    if (auto* tpm = activeTerrestrialMut()) tpm->setOceanState(m_oceanState);
}

void PlanetarySystem::updateOrbits(double /*dt*/) {
    // ÓRBITA KEPLER ANALÍTICA: la posición es función del TIEMPO ABSOLUTO (m_simulationTime), no una
    // integración incremental → SIN deriva ni inestabilidad (la órbita cierra exacta cada periodo).
    // Resolvemos la CADENA DE PADRES RECURSIVAMENTE (memoizada) → el orden en m_planets da igual y
    // funciona multinivel: Luna orbita Tierra que orbita Sol, sin lag. `done` marca lo ya resuelto
    // este frame (y corta ciclos: un padre en su propio linaje usa la posición actual).
    const size_t n = m_planets.size();
    std::vector<char> done(n, 0);
    std::function<glm::dvec3(size_t)> resolve = [&](size_t i) -> glm::dvec3 {
        Planet& p = m_planets[i];
        if (done[i]) return glm::dvec3(p.position);
        done[i] = 1;
        if (p.orbitParent >= 0 && (size_t)p.orbitParent < n && p.orbitPeriod > 0.0 && (size_t)p.orbitParent != i) {
            const glm::dvec3 focus = resolve((size_t)p.orbitParent);
            // La posición sale de los ELEMENTOS evaluados en `t`, no de una base congelada: la elipse
            // precesa dentro de su plano y el plano gira, así que la órbita nunca se repite. Sigue
            // siendo función de `t` (O(1), sin deriva, idéntica en todos los clientes del DGS).
            p.position = focus + orbitPositionAt(p.orbit, m_simulationTime);
        }
        return glm::dvec3(p.position);
    };
    for (size_t i = 0; i < n; ++i) resolve(i);
}

bool PlanetarySystem::setPlanetOrbit(const std::string& planetName, const std::string& parentName,
                                     double period, double ecc) {
    int pi = -1, par = -1;
    for (size_t k = 0; k < m_planets.size(); ++k) {
        if (m_planets[k].name == planetName) pi  = (int)k;
        if (m_planets[k].name == parentName) par = (int)k;
    }
    if (pi < 0) return false;
    Planet& pl = m_planets[(size_t)pi];
    if (parentName.empty() || period <= 0.0 || par < 0 || par == pi) {
        pl.orbitParent = -1; pl.orbitPeriod = 0.0; return true;
    }
    const glm::dvec3 focus = m_planets[(size_t)par].position;
    glm::dvec3 rel = glm::dvec3(pl.position) - focus;
    double dist = glm::length(rel);
    if (dist < 1e-6) return false;
    const double e = glm::clamp(ecc, 0.0, 0.9);
    // El cuerpo está AHORA en su periastro: la base se ancla a su posición actual y de ahí salen los
    // elementos. `orbitElementsFromBasis` es la inversa exacta de la base, así que esto no cambia la
    // órbita inicial — solo la deja expresada en elementos, que es lo que permite que precese.
    const glm::dvec3 u = rel / dist;
    const glm::dvec3 axis = (std::abs(u.y) < 0.95) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 v = glm::normalize(glm::cross(axis, u));
    pl.orbitParent = par;
    pl.orbit = OrbitElements{};
    pl.orbit.a = dist / std::max(1.0 - e, 1e-3);
    pl.orbit.e = e;
    pl.orbit.period = period;
    pl.orbit.meanAnom0 = -2.0 * 3.14159265358979323846 * (m_simulationTime / period);
    orbitElementsFromBasis(u, v, pl.orbit.incRad, pl.orbit.nodeRad, pl.orbit.argPRad);
    defaultPrecession(pl.seed, pl.orbit);
    pl.orbitA = pl.orbit.a; pl.orbitEcc = pl.orbit.e;
    pl.orbitPeriod = pl.orbit.period; pl.orbitPhase = pl.orbit.meanAnom0;
    return true;
}

// Malla de Luna: esfera base (unidad) + desplazamiento de cráteres deterministas
// (cuenca + borde elevado) y ruido fino; normales recalculadas de la malla
// deformada para que los cráteres tengan sombreado real. El SceneObject la escala.
static void buildCrateredMoonMesh(std::vector<glm::vec3>& verts,
                                  std::vector<glm::vec3>& norms,
                                  std::vector<glm::vec3>& cols,
                                  std::vector<unsigned int>& idx) {
    std::vector<glm::vec3> base, bn;
    Renderer::PrimitiveShapes::createSphereLOD(1.0f, 72, 54, base, bn, idx);

    struct Crater { glm::vec3 dir; float ang; float depth; };
    std::vector<Crater> craters;
    uint32_t s = 0xC0FFEEu;
    auto rnd = [&]() { s = s * 1664525u + 1013904223u; return float(s >> 8) * (1.0f / 16777216.0f); };
    for (int i = 0; i < 48; ++i) {
        glm::vec3 d = glm::normalize(glm::vec3(rnd() * 2 - 1, rnd() * 2 - 1, rnd() * 2 - 1));
        float ang   = glm::mix(0.04f, 0.30f, rnd() * rnd());
        float depth = ang * glm::mix(0.25f, 0.55f, rnd());
        craters.push_back({ d, ang, depth });
    }

    verts.resize(base.size());
    cols.resize(base.size());
    for (size_t i = 0; i < base.size(); ++i) {
        glm::vec3 v = glm::normalize(base[i]);
        float disp  = 0.012f * std::sin(v.x * 40.0f) * std::sin(v.y * 37.0f) * std::sin(v.z * 41.0f);
        float shade = 1.0f;
        for (const auto& c : craters) {
            float a = std::acos(glm::clamp(glm::dot(v, c.dir), -1.0f, 1.0f));
            if (a < c.ang) {
                float t    = a / c.ang;
                float bowl = -c.depth * (1.0f - t * t);
                float rim  = c.depth * 0.5f * std::exp(-((t - 0.92f) * (t - 0.92f)) / 0.004f);
                disp  += bowl + rim;
                shade *= glm::mix(0.80f, 1.0f, t);
            }
        }
        verts[i] = v * (1.0f + disp);
        float g  = glm::clamp((0.56f + 0.10f * std::sin(v.y * 19.0f)) * shade, 0.15f, 0.95f);
        cols[i]  = glm::vec3(g, g, g * 1.03f);
    }

    norms.assign(verts.size(), glm::vec3(0.0f));
    for (size_t t = 0; t + 2 < idx.size(); t += 3) {
        unsigned a = idx[t], b = idx[t + 1], c = idx[t + 2];
        glm::vec3 fn = glm::cross(verts[b] - verts[a], verts[c] - verts[a]);
        norms[a] += fn; norms[b] += fn; norms[c] += fn;
    }
    for (auto& n : norms) n = (glm::length(n) > 1e-6f) ? glm::normalize(n) : glm::vec3(0, 1, 0);
}

namespace {

// Interpreta un SceneObject como un TerrestrialPlanetConfig: identidad (nombre, posición, radio,
// seed) + surface (tiling, texRes, landFraction, mapas, rango de elevación) + el surfaceConfig
// crudo (`raw`), que el planeta reinterpreta en su `build()` (biomePalette, materials, …).
// Es la MISMA interpretación para `buildFromScene` (crear) y `updatePlanetFromScene` (regenerar
// tras editarlo en el editor): un planeta se ve igual la primera vez que después de cambiarlo.
TerrestrialPlanetConfig planetConfigFromObject(const Core::Scene::SceneObject& obj) {
    TerrestrialPlanetConfig cfg;
    cfg.name     = obj.name;
    cfg.position = obj.position;
    cfg.radius   = std::max({obj.scale.x, obj.scale.y, obj.scale.z});
    cfg.seed     = obj.surfaceConfig.value("seed", 0u);
    cfg.surface.tiling       = obj.surfaceConfig.value("tiling", 100.0f);
    cfg.surface.texRes       = obj.surfaceConfig.value("texRes", 512);
    cfg.surface.macroRes     = obj.surfaceConfig.value("macroRes", 2048);
    cfg.surface.landFraction = obj.surfaceConfig.value("landFraction", 0.29f);
    cfg.surface.zoneMap      = obj.surfaceConfig.value("zoneMap", std::string());
    cfg.surface.elevationMap = obj.surfaceConfig.value("elevationMap", std::string());
    if (obj.surfaceConfig.contains("elevationRange") &&
        obj.surfaceConfig["elevationRange"].is_array() &&
        obj.surfaceConfig["elevationRange"].size() >= 2) {
        cfg.surface.elevationRange = glm::vec2(obj.surfaceConfig["elevationRange"][0],
                                               obj.surfaceConfig["elevationRange"][1]);
    }
    cfg.raw     = obj.surfaceConfig;
    cfg.faceRes = obj.surfaceConfig.value("faceRes", 256);
    return cfg;
}

} // namespace

Vox::CaveDef caveDefFromSceneObject(const Core::Scene::SceneObject& obj, const glm::dvec3& planetPos) {
    Vox::CaveDef d;
    const auto& pr = obj.properties;
    d.name = obj.name;
    d.centerDir = glm::normalize(obj.position - planetPos);
    d.radiusM = pr.value("radiusM", 300.0f); d.depthM = pr.value("depthM", 150.0f);
    if (pr.contains("mouth") && pr["mouth"].is_array() && pr["mouth"].size() >= 3)
        d.mouth = glm::vec3(pr["mouth"][0].get<float>(), pr["mouth"][1].get<float>(), pr["mouth"][2].get<float>());
    d.planta = pr.value("planta", std::string()); d.perfil = pr.value("perfil", std::string());
    // The layers (`[{"ceiling": "...png", "floor": "...png"}, ...]`): when present, they ARE the cave.
    if (pr.contains("layers") && pr["layers"].is_array())
        for (const auto& l : pr["layers"])
            if (l.is_object()) d.layers.push_back({ l.value("ceiling", std::string()), l.value("floor", std::string()) });
    d.draftSeed = pr.value("draftSeed", 0u);
    return d;
}

Vox::IslandDef islandDefFromSceneObject(const Core::Scene::SceneObject& obj, const glm::dvec3& planetPos) {
    Vox::IslandDef d;
    const auto& pr = obj.properties;
    d.name = obj.name;
    d.centerDir = glm::normalize(obj.position - planetPos);
    d.radiusM = pr.value("radiusM", 260.0f); d.topM = pr.value("topM", 30.0f);
    d.rootM = pr.value("rootM", 110.0f); d.altitudeM = pr.value("altitudeM", 200.0f);
    d.planta = pr.value("planta", std::string()); d.cima = pr.value("cima", std::string());
    d.raiz = pr.value("raiz", std::string());
    d.draftSeed = pr.value("draftSeed", 0u);
    return d;
}

bool sameCaveDef(const Vox::CaveDef& a, const Vox::CaveDef& b) {
    return a.name == b.name && glm::length(a.centerDir - b.centerDir) < 1e-9 && a.radiusM == b.radiusM &&
           a.depthM == b.depthM && a.mouth == b.mouth && a.planta == b.planta && a.perfil == b.perfil && a.layers == b.layers &&
           a.draftSeed == b.draftSeed;
}
bool sameIslandDef(const Vox::IslandDef& a, const Vox::IslandDef& b) {
    return a.name == b.name && glm::length(a.centerDir - b.centerDir) < 1e-9 && a.radiusM == b.radiusM && a.topM == b.topM &&
           a.rootM == b.rootM && a.altitudeM == b.altitudeM && a.planta == b.planta && a.cima == b.cima && a.raiz == b.raiz && a.draftSeed == b.draftSeed;
}

// FORMAS DEL TERRENO de la escena: objetos `TerrainPad` (un polígono convexo en su plano, la cota del suelo dentro y el
// talud fuera; `Terrain::padFromProperties`). Las que aún no tenía, en el ORDEN de la escena (la posterior manda donde las
// dos pesan 1), un grupo nuevo por planeta: así entran también las que trae un fichero incluido al llegar del pool
// (`SceneManager::pumpIncludes`), detrás de las de antes. El render y la física allanan desde el mismo buffer.
size_t PlanetarySystem::addSceneShapes(Core::Scene::SceneManager& scene) {
    std::vector<std::pair<TerrestrialPlanet*, std::vector<Terrain::TerrainPad>>> padsOf;
    std::vector<std::pair<TerrestrialPlanet*, std::vector<Terrain::ReliefStroke>>> reliefOf;   // crestas, valles y cortados
    size_t added = 0;
    for (const auto& objPtr : scene.getObjectsMutable()) {
        if (!objPtr || (objPtr->type != "TerrainPad" && objPtr->type != "TerrainRelief") || !objPtr->properties.is_object()) continue;
        if (!m_shapeUids.insert(objPtr->uid).second) continue;   // ya puesta
        const auto& obj = *objPtr;
        TerrestrialPlanet* tp = nullptr;
        double best = 1e300;
        for (auto& p : m_simplePlanets) {   // the nearest in radii (as caves and islands)
            if (!p) continue;
            const double d = glm::length(obj.position - p->position()) / std::max(p->radius(), 1.0);
            if (d < best) { best = d; tp = p.get(); }
        }
        if (!tp) continue;
        const glm::dquat q = obj.useOrientation ? obj.orientation : glm::dquat(1.0, 0.0, 0.0, 0.0);
        if (obj.type == "TerrainRelief") {
            auto it = std::find_if(reliefOf.begin(), reliefOf.end(), [&](const auto& e) { return e.first == tp; });
            if (it == reliefOf.end()) { reliefOf.push_back({ tp, {} }); it = reliefOf.end() - 1; }
            if (Terrain::reliefFromProperties(obj.position, q, tp->position(), (double)(float)tp->radius(), obj.properties, it->second)) ++added;
            else HARUKA_LOGW("PlanetarySystem", "TerrainRelief '%s': 'kind' ridge|valley|cliff y dos o más puntos [x, z, h] en 'points'", obj.name.c_str());
            continue;
        }
        // The same decoding a server without the engine uses (`Terrain::padsFromSceneFile`).
        // `surface` (what lies on it: a road's paving, a house's floor) by name in the materials table, if there is one.
        const Terrain::TerrainPad pad = Terrain::padFromProperties(obj.position, q, tp->position(), obj.properties,
            [&](const std::string& name) -> uint16_t {
                const Materials::MaterialId id = m_materials ? m_materials->find(name) : (Materials::MaterialId)0;
                if (!id) HARUKA_LOGW("PlanetarySystem", "TerrainPad '%s': superficie '%s' no está en la tabla de materiales", obj.name.c_str(), name.c_str());
                return (uint16_t)id;
            });
        if (pad.count < 3) { HARUKA_LOGW("PlanetarySystem", "TerrainPad '%s': 3..%d esquinas en 'polygon'", obj.name.c_str(), Terrain::TerrainPad::kMaxVerts); continue; }
        auto it = std::find_if(padsOf.begin(), padsOf.end(), [&](const auto& e) { return e.first == tp; });
        if (it == padsOf.end()) { padsOf.push_back({ tp, {} }); it = padsOf.end() - 1; }
        it->second.push_back(pad);
        ++added;
    }
    for (auto& [tp, strokes] : reliefOf) {   // debajo de las plataformas, sea cual sea el orden en que lleguen
        HARUKA_LOGI("PlanetarySystem", "'%s': %zu tramos de relieve de la escena", tp->name().c_str(), strokes.size());
        if (!strokes.empty()) tp->terrainPads().addRelief(std::move(strokes));
    }
    for (auto& [tp, pads] : padsOf) {
        HARUKA_LOGI("PlanetarySystem", "'%s': %zu formas del terreno de la escena", tp->name().c_str(), pads.size());
        tp->terrainPads().addGroup(std::move(pads));
    }
    return added;
}

void PlanetarySystem::buildFromScene(Core::Scene::SceneManager& scene) {
    struct OrbitIntent { size_t planetIdx; std::string parent; double period, ecc; };
    std::vector<OrbitIntent> orbitIntents;
    for (auto& objPtr : scene.getObjectsMutable()) {
        if (!objPtr) continue;
        auto& obj = *objPtr;

        // PLANETA: if the object has a surface config, create a Planet entry
        if (obj.surfaceConfig.is_object() && !obj.surfaceConfig.empty()) {
            Planet planet;
            planet.name     = obj.name;
            planet.position = obj.position;
            planet.radius   = std::max({obj.scale.x, obj.scale.y, obj.scale.z});
            planet.isHome   = obj.flags.originShiftingTarget;
            planet.seed     = obj.surfaceConfig.value("seed", 0u);
            // Copy surface config (tiling, texRes only)
            planet.surface.tiling = obj.surfaceConfig.value("tiling", 100.0f);
            planet.surface.texRes = obj.surfaceConfig.value("texRes", 512);
            planet.surface.landFraction = obj.surfaceConfig.value("landFraction", 0.29f);
            planet.surface.zoneMap = obj.surfaceConfig.value("zoneMap", std::string());
            planet.surface.elevationMap = obj.surfaceConfig.value("elevationMap", std::string());
            if (obj.surfaceConfig.contains("elevationRange") &&
                obj.surfaceConfig["elevationRange"].is_array() &&
                obj.surfaceConfig["elevationRange"].size() >= 2) {
                planet.surface.elevationRange = glm::vec2(obj.surfaceConfig["elevationRange"][0],
                                                          obj.surfaceConfig["elevationRange"][1]);
            }

            m_planets.push_back(planet);

            // EL PLANETA SE CREA A SÍ MISMO: recibe su identidad + el surfaceConfig crudo y él solo
            // interpreta biomePalette, materials, mapas de zona/elevación, nivel del mar, malla y
            // texturas. El sistema solo le pasa la config y lo guarda.
            auto cfg = planetConfigFromObject(obj);
            auto p = std::make_unique<TerrestrialPlanet>();
            p->build(cfg);
            m_simplePlanets.push_back(std::move(p));

            // ¿Orbita?
            std::string op = obj.getProperty<std::string>("orbitParent", std::string{});
            double per = (double)obj.getProperty<float>("orbitPeriod", 0.0f);
            if (!op.empty() && per > 0.0)
                orbitIntents.push_back({ m_planets.size() - 1, op, per,
                                         (double)obj.getProperty<float>("orbitEcc", 0.0f) });
        }

        // Procedural mesh (e.g. cratered moon)
        if (!obj.meshRenderer &&
            obj.getProperty<std::string>("proceduralMesh", std::string{}) == "cratered_moon") {
            auto mrc = std::make_shared<Core::Components::MeshRendererComponent>();
            std::vector<glm::vec3> v, n, c; std::vector<unsigned int> idx;
            buildCrateredMoonMesh(v, n, c, idx);
            mrc->setMesh(v, n, c, idx);
            obj.meshRenderer = mrc;
            HARUKA_LOGI("PlanetarySystem", "Procedural mesh attached to celestial body '%s'", obj.name.c_str());
        }
    }

    // LO QUE TRAEN LOS FICHEROS INCLUIDOS, AQUÍ: el pool los ha leído mientras se construía el planeta, así que casi nunca se
    // espera. ⚠️ Si las formas del terreno llegan un frame después, lo que se coloca al cargar usa el suelo de antes: el jugador
    // salía 2 400 m por debajo de una montaña dibujada y el campo de suelo se quedaba con su clima, sin nieve (23-12).
    scene.pumpIncludes(true);
    // FORMAS DEL TERRENO de la escena (ver `addSceneShapes`), antes que cuevas e islas: se colocan sobre el suelo ya formado.
    m_shapeUids.clear();
    addSceneShapes(scene);

    // CUEVAS E ISLAS DE LA ESCENA: entradas `Cave` / `Island` con su posición en el mundo y sus
    // mapas como assets. Van al planeta más cercano a su posición (sin semilla: ver `CaveDef`).
    // Y la carpeta de trazos del diseñador: `surface.voxEdits` del planeta.
    {
        auto nearestPlanet = [&](const glm::dvec3& pos) -> TerrestrialPlanet* {
            TerrestrialPlanet* best = nullptr; double bestD = 1e300;
            for (auto& sp : m_simplePlanets) {
                const double d = glm::length(pos - sp->position()) / std::max(sp->radius(), 1.0);
                if (d < bestD) { bestD = d; best = sp.get(); }
            }
            return best;
        };
        for (auto& objPtr : scene.getObjectsMutable()) {
            if (!objPtr) continue;
            const auto& obj = *objPtr;
            if (obj.type != "Cave" && obj.type != "Island") continue;
            TerrestrialPlanet* tp = nearestPlanet(obj.position);
            if (!tp) continue;
            if (obj.type == "Cave") tp->addSceneCave(caveDefFromSceneObject(obj, tp->position()));
            else                    tp->addSceneIsland(islandDefFromSceneObject(obj, tp->position()));
        }
        for (auto& objPtr : scene.getObjectsMutable()) {
            if (!objPtr || !objPtr->surfaceConfig.is_object()) continue;
            std::string edits = objPtr->surfaceConfig.value("voxEdits", std::string());
            if (edits.empty()) continue;
            // ⚠️ RELATIVA AL PROYECTO, no al directorio de trabajo. La escena dice "assets/vox/earth/"
            // y eso se usaba tal cual: en el juego (lanzado desde Survival/) caía bien, pero el IDE se
            // lanza desde haruka/ y los trazos del diseñador acababan en haruka/assets/vox/earth/vox/
            // — fuera del proyecto, donde el juego no los lee nunca.
            if (std::filesystem::path(edits).is_relative() && !Core::AssetPaths::projectRoot().empty())
                edits = Core::AssetPaths::projectRoot() + edits;
            for (auto& sp : m_simplePlanets) if (sp->name() == objPtr->name) sp->setVoxDesignerDir(edits);
        }
    }

    // Resolve orbits — la cadena de padres es del SISTEMA: el planeta guarda su órbita y el sistema
    // se la entrega ya resuelta (índice de padre + elementos orbitales).
    for (const auto& oi : orbitIntents) {
        int parentIdx = -1;
        for (size_t k = 0; k < m_planets.size(); ++k)
            if (m_planets[k].name == oi.parent) { parentIdx = (int)k; break; }
        if (parentIdx < 0 || parentIdx == (int)oi.planetIdx) continue;
        Planet& pl = m_planets[oi.planetIdx];
        const glm::dvec3 focus = m_planets[(size_t)parentIdx].position;
        glm::dvec3 rel = glm::dvec3(pl.position) - focus;
        double dist = glm::length(rel);
        if (dist < 1e-6) continue;
        const double e = glm::clamp(oi.ecc, 0.0, 0.9);
        const glm::dvec3 u = rel / dist;
        const glm::dvec3 axis = (std::abs(u.y) < 0.95) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
        const glm::dvec3 v = glm::normalize(glm::cross(axis, u));
        pl.orbitParent = parentIdx;
        pl.orbit = OrbitElements{};
        pl.orbit.a = dist / std::max(1.0 - e, 1e-3);
        pl.orbit.e = e;
        pl.orbit.period = oi.period;
        orbitElementsFromBasis(u, v, pl.orbit.incRad, pl.orbit.nodeRad, pl.orbit.argPRad);
        defaultPrecession(pl.seed, pl.orbit);
        pl.orbitA = pl.orbit.a; pl.orbitEcc = pl.orbit.e;
        pl.orbitPeriod = pl.orbit.period; pl.orbitPhase = pl.orbit.meanAnom0;
        HARUKA_LOGI("Orbit", "'%s' orbita '%s': a=%.3e e=%.2f T=%.1fs · precesion: apsides 1 vuelta/%.0f "
                    "orbitas, nodos 1/%.0f",
                pl.name.c_str(), oi.parent.c_str(), pl.orbit.a, e, pl.orbit.period,
                pl.orbit.apsidalCycles, std::abs(pl.orbit.nodalCycles));
        // Sync orbit al SimplePlanet (el planeta renderizable se mueve igual que el cuerpo físico).
        // Se pasan los ELEMENTOS, no la base: si se reconvirtieran a (u,v) y de vuelta, el planeta
        // renderizado precesaría con otras tasas que el cuerpo físico y los dos se separarían.
        for (auto& sp : m_simplePlanets) {
            if (sp->config().name == pl.name) {
                sp->setOrbit(pl.orbitParent, pl.orbit);
                break;
            }
        }
    }
    // El sistema recién resuelto se AUDITA: que no pueda haber colisiones no se espera, se comprueba.
    validateOrbits();

    HARUKA_LOGI("Scene", "planetas añadidos a m_planets: %zu", m_planets.size());
    for (const auto& p : m_planets)
        HARUKA_LOGI("Scene", "  - '%s' r=%.0f", p.name.c_str(), p.radius);

    // PROPS: el scatter GLOBAL (Application::refreshPropScatter → scatterPropsNear) coloca las
    // instancias por CELDA MUNDIAL alrededor del jugador, determinista y vía GPUInstancing. El
    // parche ecuatorial provisional (placePropsForPlanet → SceneObjects) quedó OBSULETO: duplicaba
    // los props en el mundo con un ancla fija y se renderizaban por la ruta normal, fuera del pase
    // instanciado. Los props de la escena solo salen del scatter global.
}

void PlanetarySystem::updatePlanetFromScene(Core::Scene::SceneManager& scene, const std::string& name) {
    const auto obj = scene.getObject(name);
    if (!obj || !obj->surfaceConfig.is_object() || obj->surfaceConfig.empty()) {
        HARUKA_LOGW("SimplePlanet", "updatePlanetFromScene: '%s' sin surfaceConfig en la escena", name.c_str());
        return;
    }
    const auto cfg = planetConfigFromObject(*obj);

    // Refresca la entrada de `m_planets` (el orquestador lee de ahí seed/radio/órbita).
    for (auto& pl : m_planets) {
        if (pl.name != name) continue;
        pl.seed     = cfg.seed;
        pl.position = cfg.position;
        pl.radius   = cfg.radius;
        pl.surface.tiling         = cfg.surface.tiling;
        pl.surface.texRes         = cfg.surface.texRes;
        pl.surface.macroRes       = cfg.surface.macroRes;
        pl.surface.landFraction   = cfg.surface.landFraction;
        pl.surface.zoneMap        = cfg.surface.zoneMap;
        pl.surface.elevationMap   = cfg.surface.elevationMap;
        pl.surface.elevationRange = cfg.surface.elevationRange;
        break;
    }

    // El planeta se reconstruye a sí mismo con la config nueva (interpreta todo de nuevo).
    for (auto& sp : m_simplePlanets) {
        if (sp->config().name != name) continue;
        sp->build(cfg);
        HARUKA_LOGI("SimplePlanet", "'%s': regenerado desde la escena", name.c_str());
        // Los PROPS los recoloca el scatter global (refreshPropScatter), determinista por celda
        // mundial; el parche ecuatorial provisional quedó obsoleto (ver buildFromScene).
        return;
    }
    HARUKA_LOGW("SimplePlanet", "updatePlanetFromScene: '%s' no es un SimplePlanet activo", name.c_str());
}

void PlanetarySystem::setDebugView(int view) {
    for (auto& p : m_simplePlanets) p->setDebugView(view);
}

int PlanetarySystem::debugView() const {
    if (m_simplePlanets.empty()) return 0;
    return m_simplePlanets.front()->debugView();
}

std::vector<std::string> PlanetarySystem::activeTerrainLayerNames() const {
    std::vector<std::string> names;
    if (m_simplePlanets.empty()) return names;
    // TODOS los materiales, en orden: el índice es la POSICIÓN en `surface.materials`, que es
    // exactamente el valor de debug (10+i). Incluye agua/hielo, que no tienen textura pero sí zona
    // y color — aislarlos es cómo se ve dónde manda cada material.
    for (const auto& m : m_simplePlanets.front()->terrainMaterials().materials)
        names.push_back(m.name);
    return names;
}

std::vector<std::string> PlanetarySystem::activePropLayerNames() const {
    std::vector<std::string> names;
    if (m_simplePlanets.empty()) return names;
    // TODAS las capas, en orden de prioridad: el índice es la POSICIÓN en `propLayers`, que es
    // exactamente el valor de debug (40+i). Así el editor pinta el área de spawn de cada capa.
    for (const auto& L : m_simplePlanets.front()->propLayers().layers) {
        if (L.mesh.empty()) continue;   // capa informativa: no instala nada, no se lista
        names.push_back(L.name.empty() ? L.mesh : L.name);
    }
    return names;
}

TerrestrialPlanet::RenderStats PlanetarySystem::getTerrainRenderStats() const {
    TerrestrialPlanet::RenderStats sum;
    for (const auto& sp : m_simplePlanets) {
        if (!sp) continue;
        const auto& s = sp->lastRenderStats();
        sum.baseVertices  += s.baseVertices;  sum.baseTriangles  += s.baseTriangles;
        sum.clipVertices  += s.clipVertices;  sum.clipTriangles  += s.clipTriangles;
        sum.drawCalls     += s.drawCalls;
    }
    return sum;
}

void PlanetarySystem::syncFromScene(const Core::Scene::SceneManager& scene) {
    HARUKA_PROFILE("lod.sync");
    for (auto& planet : m_planets) {
        auto obj = scene.getObject(planet.name);
        if (!obj) continue;
        planet.position = obj->position;
        planet.radius   = std::max({obj->scale.x, obj->scale.y, obj->scale.z});
    }
    // Sync positions to SimplePlanets too
    for (auto& sp : m_simplePlanets) {
        auto obj = scene.getObject(sp->config().name);
        if (!obj) continue;
        sp->setPosition(obj->position);
    }
}

bool PlanetarySystem::getActivePlanet(glm::dvec3& center, double& radius) const {
    if (m_planets.empty()) return false;
    for (const auto& planet : m_planets) {
        if (planet.isHome) {
            center = glm::dvec3(planet.position);
            radius = planet.radius;
            return true;
        }
    }
    const auto& planet = m_planets.front();
    center = glm::dvec3(planet.position);
    radius = planet.radius;
    return true;
}

bool PlanetarySystem::getSeaSurface(const glm::dvec3& worldPos, glm::dvec3& outCenter, double& outSeaRadius) const {
    if (m_planets.empty()) return false;
    const Planet* nearest = nullptr;
    double bestDist = 1e300;
    for (const auto& p : m_planets) {
        double d = glm::length(p.position - worldPos);
        if (d < bestDist) { bestDist = d; nearest = &p; }
    }
    if (!nearest) return false;
    outCenter    = nearest->position;
    outSeaRadius = nearest->radius;
    return true;
}

WeatherSample PlanetarySystem::weatherAt(const glm::dvec3& worldPos) const {
    glm::dvec3 pc; double pr;
    if (!getActivePlanet(pc, pr)) return WeatherSample{};

    glm::dvec3 dir = worldPos - pc;
    const double len = glm::length(dir);
    if (len < 1e-9) return WeatherSample{};
    dir /= len;

    constexpr double kFieldRefreshM = 500.0;
    if (glm::length(worldPos - m_weatherFieldPos) > kFieldRefreshM) {
        const Terrain::TerrainSample ts = sampleSurface(worldPos);
        m_weatherFieldTempC = ts.tempC;
        m_weatherFieldHumid = ts.humidity;
        m_weatherFieldGroundM = std::max(ts.elevKm, 0.0f) * 1000.0f;
        m_weatherFieldSea   = (ts.waterType == Terrain::WaterType::Ocean) ? 1.0f : 0.0f;
        m_weatherFieldPos   = worldPos;
    }
    // Humedad EFECTIVA: la del bioma + el vapor del ciclo del agua (lo evaporado que aún no ha llovido).
    // Con la cota del suelo: la base es un nivel de condensacion SOBRE EL SUELO (sobre una meseta de
    // 1 000 m una base de 950 m dejaba la nube dentro del terreno).
    return m_weather.sampleAt(dir, m_weatherFieldTempC, m_weather.effectiveHumidity(dir, m_weatherFieldHumid), m_weatherFieldGroundM,
                              m_weatherFieldSea);
}

int PlanetarySystem::lightningStrikes(double t0, double t1, double radiusM, std::vector<WeatherSystem::Strike>& out) const {
    out.clear();
    glm::dvec3 pc; double pr;
    if (!getActivePlanet(pc, pr)) return 0;
    glm::dvec3 obs = m_weatherFieldPos - pc;
    const double ol = glm::length(obs);
    if (ol < 1e-9) return 0;
    obs /= ol;
    struct Ctx { const PlanetarySystem* self; glm::dvec3 center; double radius; } ctx{ this, pc, pr };
    WeatherSystem::Strike buf[64];
    const int n = m_weather.lightningStrikes(obs, radiusM, pr, t0, t1, buf, 64,
        [](const glm::dvec3& dir, void* user, float& tempC, float& humidity, bool& overWater) {
            const Ctx* c = (const Ctx*)user;
            const Haruka::World::Terrain::TerrainSample ts = c->self->sampleSurface(c->center + dir * c->radius);
            tempC = ts.tempC; humidity = ts.humidity; overWater = (ts.waterType == Terrain::WaterType::Ocean);
        }, &ctx);
    out.assign(buf, buf + n);
    // ESCOTILLA DE DEPURACIÓN (como `HARUKA_VORTEX_DEBUG`): `HARUKA_LIGHTNING_DEBUG="<periodo s>[,<metros>]"` planta un rayo nube-tierra
    // de 30 kA cada periodo a esa distancia al este del observador (500 m por defecto), haga el tiempo que haga. Solo para mirar.
    static const glm::dvec2 s_dbg = [] {
        const char* e = std::getenv("HARUKA_LIGHTNING_DEBUG");
        if (!e) return glm::dvec2(0.0);
        double p = 0.0, m = 500.0;
        std::sscanf(e, "%lf,%lf", &p, &m);
        return glm::dvec2(p, m);
    }();
    if (s_dbg.x > 0.0) {
        glm::dvec3 east = glm::cross(glm::dvec3(0, 1, 0), obs);
        if (glm::length(east) < 1e-6) east = glm::cross(glm::dvec3(1, 0, 0), obs);
        east = glm::normalize(east);
        const double ang = s_dbg.y / pr;
        for (int64_t k = (int64_t)std::ceil(t0 / s_dbg.x); (double)k * s_dbg.x < t1; ++k) {
            WeatherSystem::Strike s;
            s.dir = glm::normalize(obs * std::cos(ang) + east * std::sin(ang));
            s.timeS = (double)k * s_dbg.x; s.peakKA = 30.0f; s.ground = true; s.id = 0xDEB0000u + (uint32_t)k;
            out.push_back(s);
        }
    }
    return (int)out.size();
}

double PlanetarySystem::lightningFlashAt(const glm::dvec3& eye) const {
    glm::dvec3 pc; double pr;
    if (!getActivePlanet(pc, pr)) return 0.0;
    const double now = m_weather.time();
    // Los rayos de una ranura no cambian (son puros): la lista se rehace al cambiar de ranura, con la ventana hasta su final.
    const int64_t slot = (int64_t)std::floor(now / WeatherSystem::kStrikeSlotS);
    if (slot != m_flashSlot) {
        m_flashSlot = slot;
        lightningStrikes(now - 1.5, (double)(slot + 1) * WeatherSystem::kStrikeSlotS, 30000.0, m_flashStrikes);
    }
    const auto& st = m_flashStrikes;
    if (st.empty()) return 0.0;
    // ~10⁶ J de luz visible por descarga (lo medido), repartidos en el destello de τ: 1,7·10⁷ W a 30 kA.
    constexpr double kTau = 0.06, kP0 = 1.0e6 / kTau, kPi4 = 4.0 * 3.141592653589793;
    double E = 0.0;
    for (const auto& s : st) {
        const double age = now - s.timeS;
        if (age < 0.0) continue;
        const glm::dvec3 mid = pc + s.dir * (pr + 750.0);   // media altura de la nube madre
        const double d2 = std::max(glm::dot(mid - eye, mid - eye), 100.0 * 100.0);
        E += kP0 * ((double)s.peakKA / 30.0) * std::exp(-age / kTau) / (kPi4 * d2) * (s.ground ? 1.0 : 0.5);
    }
    return E;
}

const std::vector<WeatherSystem::Vortex>& PlanetarySystem::activeVortices() const {
    // Puro ⇒ el mismo instante y el mismo sitio dan el mismo resultado. La caché no es estado, es no
    // repetir trabajo: en un frame lo preguntan el jugador, los props, la lluvia y el render.
    if (m_vortexCacheTime == m_weather.time()) return m_vortexCache;
    m_vortexCacheTime = m_weather.time();
    m_vortexCache.clear();

    glm::dvec3 pc; double pr;
    if (!getActivePlanet(pc, pr)) return m_vortexCache;
    // Alrededor de DÓNDE. El campo del clima cubre el planeta entero, pero los embudos se consultan
    // por vecindad (ver `kVortexCellRad`): se busca alrededor del último punto donde alguien
    // preguntó por el clima, que es el jugador.
    glm::dvec3 obs = m_weatherFieldPos - pc;
    const double ol = glm::length(obs);
    if (ol < 1e-9) return m_vortexCache;
    obs /= ol;

    // La sonda: las condiciones DEBAJO de cada hueco, no las del jugador. Es lo que hace que el
    // tornado salga donde hay energía y la tromba donde hay mar.
    struct Ctx { const PlanetarySystem* self; glm::dvec3 center; double radius; } ctx{ this, pc, pr };
    WeatherSystem::Vortex buf[WeatherSystem::kMaxVortices];
    const int n = m_weather.activeVortices(obs, WeatherSystem::kVortexSearchM, pr,
        buf, WeatherSystem::kMaxVortices,
        [](const glm::dvec3& dir, void* user, float& tempC, float& humidity, bool& overWater) {
            const Ctx* c = (const Ctx*)user;
            const Haruka::World::Terrain::TerrainSample ts = c->self->sampleSurface(c->center + dir * c->radius);
            tempC     = ts.tempC;
            humidity  = ts.humidity;
            // ⚠️ NO `landMask` (la puerta del continente, que aqui vale 1 en todo el planeta): el
            // mar es la cota bajo el nivel del mar, que es lo que `sampleSurface` ya decide.
            overWater = (ts.waterType == Terrain::WaterType::Ocean);
        }, &ctx);

    m_vortexCache.assign(buf, buf + n);

    // ── ESCOTILLA DE DEPURACIÓN: un tornado a la carta ──────────────────────────────────────────
    // `HARUKA_VORTEX_DEBUG=<metros>` planta un embudo a esa distancia del observador, hacia el
    // este, pase lo que pase con el clima. Existe porque la frecuencia real medida es del 2 % del
    // tiempo a 30 km en el cinturón húmedo y 0 % en la media del mundo: sin esto, comprobar el
    // render o el arrastre del jugador es esperar horas. NO afecta a nada si la variable no está.
    static const double s_debugM = [] {
        const char* e = std::getenv("HARUKA_VORTEX_DEBUG");
        return e ? std::atof(e) : 0.0;
    }();
    if (s_debugM != 0.0) {                      // negativo = TROMBA (sin polvo) a esa distancia
        glm::dvec3 east = glm::cross(glm::dvec3(0, 1, 0), obs);
        if (glm::length(east) < 1e-6) east = glm::cross(glm::dvec3(1, 0, 0), obs);
        east = glm::normalize(east);
        const double ang = std::fabs(s_debugM) / pr;
        WeatherSystem::Vortex v;
        v.dir         = glm::normalize(obs * std::cos(ang) + east * std::sin(ang));
        v.travel      = east;
        v.travelMS    = 0.0f;                   // quieto, para poder mirarlo
        v.coreRadiusM = 120.0;
        v.windMS      = 85.0f;
        v.spin        = 1.0f;
        v.age01       = 0.5f;
        // Hasta la base de la nube que HAY, o la manga acabaría en el aire con un hueco encima.
        v.topM        = weatherAt(m_weatherFieldPos).cloudBaseM;
        v.overWater   = (s_debugM < 0.0);
        v.cell        = 0xDEB06u;
        v.id          = 0xDEB06u;
        m_vortexCache.push_back(v);
    }
    // Y LOS DEL JUEGO (tornados conjurados): la misma lista, así todo el que pregunta por tornados
    // —viento, nubes, el clima que lee la magia— los trata igual que a uno del clima.
    m_vortexCache.insert(m_vortexCache.end(), m_gameVortices.begin(), m_gameVortices.end());
    return m_vortexCache;
}

glm::dvec3 PlanetarySystem::windAt(const glm::dvec3& worldPos, float altAboveGroundM) const {
    glm::dvec3 pc; double pr;
    if (!getActivePlanet(pc, pr)) return glm::dvec3(0.0);
    glm::dvec3 dir = worldPos - pc;
    const double len = glm::length(dir);
    if (len < 1e-9) return glm::dvec3(0.0);
    dir /= len;

    glm::dvec3 w = glm::dvec3(weatherAt(worldPos).wind);
    for (const auto& v : activeVortices())
        w += WeatherSystem::vortexWindAt(v, dir, pr, altAboveGroundM);
    for (const auto& j : m_gameJets) w += jetWindAt(j, worldPos);
    return w;
}

glm::dvec3 PlanetarySystem::jetWindAt(const AirJet& j, const glm::dvec3& p) {
    if (j.speed <= 0.0 || j.radius <= 0.0) return glm::dvec3(0.0);
    const glm::dvec3 d = p - j.origin;
    const double s = glm::dot(d, j.dir);                 // recorrido a lo largo del chorro
    if (s < -j.radius || s > j.length) return glm::dvec3(0.0);
    const double sAhead = std::max(0.0, s);
    const double R = j.radius + 0.2 * sAhead;            // se abre ~11°
    const double U = j.speed * j.radius / R;             // el momento se reparte en más aire
    const double r = glm::length(d - j.dir * s);
    const double prof = std::exp(-2.0 * (r / R) * (r / R));
    const double fade = s > 0.8 * j.length ? (j.length - s) / (0.2 * j.length) : 1.0;   // sin corte seco
    return j.dir * (U * prof * std::max(0.0, fade));
}

float PlanetarySystem::severityAt(const glm::dvec3& worldPos) const {
    return WeatherSystem::severityAt(weatherAt(worldPos));
}

Materials::GroundField::ClimateSample PlanetarySystem::groundClimateAt(const glm::dvec3& dir) const {
    Materials::GroundField::ClimateSample c;
    glm::dvec3 pc; double pr;
    if (!getActivePlanet(pc, pr)) return c;
    const Terrain::TerrainSample ts = sampleSurface(pc + glm::normalize(dir) * pr);
    c.tempC = ts.tempC; c.humidity = ts.humidity;
    c.groundM = std::max(ts.elevKm, 0.0f) * 1000.0f;
    c.water = ts.waterType == Terrain::WaterType::Ocean ? 1.0f : 0.0f;
    return c;
}

PlanetarySystem::GroundCover PlanetarySystem::groundCoverAt(const glm::dvec3& worldPos,
                                                           float snowAccum) const {
    GroundCover c;
    if (m_groundField && m_groundField->configured()) {
        // Lo que hay ENCIMA lo dice el campo. Leer un sitio lo MATERIALIZA (y a sus vecinas, para interpolar): el campo
        // vive donde alguien lo pisa o lo mira, no en un anillo fijo. Solo si este proceso MANDA en el campo: conectado,
        // manda el nodo de la zona y aquí solo se lee lo recibido (y, donde no hay nada, la estimación de partida).
        glm::dvec3 pc; double pr;
        if (getActivePlanet(pc, pr)) {
            const glm::dvec3 dir = glm::normalize(worldPos - pc);
            const int64_t step = m_groundField->stepAt(m_simulationTime);
            const double cellRad = 2.0 / double(1u << m_groundField->config().cellLevel);   // ~ tamaño de celda en la cara
            const glm::dvec3 e = glm::normalize(glm::cross(dir, std::fabs(dir.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
            const glm::dvec3 n = glm::cross(dir, e);
            if (m_groundAuthority) for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx)
                m_groundField->touch(m_groundField->cellOf(dir + (e * double(dx) + n * double(dy)) * cellRad), step);
            const auto cov = m_groundField->coverAt(dir);
            if (cov.material != Materials::kNone && cov.amount > 0.0f) { c.material = cov.material; c.amount = cov.amount; return c; }
        }
    } else if (snowAccum > 0.05f && m_coverSnow != Materials::kNone) { c.material = m_coverSnow; c.amount = snowAccum; return c; }
    if (m_coverArid == Materials::kNone) return c;

    constexpr double kFieldRefreshM = 500.0;
    if (glm::length(worldPos - m_weatherFieldPos) > kFieldRefreshM) {
        const Terrain::TerrainSample ts = sampleSurface(worldPos);
        m_weatherFieldTempC = ts.tempC;
        m_weatherFieldHumid = ts.humidity;
        // ⚠️ Comparte el caché con `weatherAt`: al mover la posición sin la cota y el mar, `weatherAt` se quedaba
        // con el suelo de otro sitio (la base de la nube sobre la meseta equivocada).
        m_weatherFieldGroundM = std::max(ts.elevKm, 0.0f) * 1000.0f;
        m_weatherFieldSea   = (ts.waterType == Terrain::WaterType::Ocean) ? 1.0f : 0.0f;
        m_weatherFieldPos   = worldPos;
    }
    const float arid = 1.0f - glm::smoothstep(0.08f, 0.26f, m_weatherFieldHumid);
    // LA PLAYA: la misma franja de cota que pinta el terreno (`shoreF`, lib/terrain_shade.glsl). Sin ella la arena de la orilla
    // se veía y no se pisaba: ni hundía ni dejaba huella.
    const float h = (float)sampleTerrainHeight(worldPos);
    const float shore = glm::smoothstep(-30.0f, -2.0f, h) * (1.0f - glm::smoothstep(0.0f, 12.0f, h));
    const float sand = std::max(arid, shore);
    if (sand > 0.15f) { c.material = m_coverArid; c.amount = sand; }
    return c;
}

/**
 * The ground and the water as physics sees them: what the game asks to swim, float or drown, and what
 * makes `OceanWave.h` (the CPU twin of the waves) reachable. See docs/history/2026-08-24-physics-water-stub.md
 *
 * Las dos decisiones de esta función, y por qué son ésas:
 *
 *  · LA COTA sale de `sampleTerrainHeight`, no de un muestreo propio. Es el contrato del suelo de
 *    todo el motor (el mismo que pisa Jolt y que dibuja el clipmap). Un segundo muestreador aquí
 *    sería otra superficie más que mantener de acuerdo — el error que este repo ya ha pagado dos
 *    veces (el terreno, y las tres aguas del render).
 *
 *  · DÓNDE HAY MAR es `elevKm < 0`, que es LITERALMENTE la regla del shader: `ocean.frag` calcula
 *    `depth = level − baseH` y descarta el fragmento con `depth <= 0`. Si la física usara cualquier
 *    otro criterio, la orilla que se ve y la que se nada serían dos líneas distintas. El bake ya
 *    viene desplazado para que el nivel del mar sea la cota 0, así que no hay constante que elegir.
 */
Terrain::TerrainSample PlanetarySystem::sampleSurface(const glm::dvec3& worldPos) const {
    Terrain::TerrainSample s;
    glm::dvec3 pc; double pr = 0.0;
    if (!getActivePlanet(pc, pr) || pr <= 0.0) return s;
    const glm::dvec3 rel = worldPos - pc;
    const double     len = glm::length(rel);
    if (len < 1e-9) return s;
    const glm::dvec3 dir = rel / len;

    // EL SUELO, de la fuente única. (No puede recursar: el fallback de `sampleTerrainHeight` que
    // llamaba aquí se cortó — ver la nota de su `return` final.)
    s.elevKm = (float)(sampleTerrainHeight(worldPos) / 1000.0);
    s.normal = glm::vec3(dir);   // radial: la normal analítica del relieve es cosa del sampler v2

    // EL AGUA, con la regla del shader. El océano está en la cota 0; un lago NO se decide aquí — lo
    // publica la simulación de aguas someras y lo compone `HybridWater::waterLevelAlongUp`, que es
    // quien sabe de láminas locales. Meter lagos aquí sería una tercera respuesta a "¿hay agua?".
    // El nivel NO es 0 fijo: la marea sube y baja la lámina, y con ella la línea de costa. Es el
    // mismo `seaLevelM` que se subió a la GPU, así que la orilla que se nada y la que se ve son una.
    const float seaKm = m_oceanState.seaLevelM / 1000.0f;
    // (Las columnas del planeta, que aquí eran la respuesta entera, se quitaron el 27-11: el mar a la marea y los lagos horneados.)
    if (s.elevKm < seaKm) {
        s.waterType    = Terrain::WaterType::Ocean;
        s.waterLevelKm = seaKm;
    } else if (const auto* tpw = activeTerrestrial()) {
        // ── AND THE LAKES, decided here too ───────────────────────────────────────────────────────
        // `bakeWaterMap` fills the WHOLE planet's basins once, so a lake is a pure function of position like
        // the ocean and lives in the same place (no third answer to "is there water?"). The shallow-water
        // simulation is for DYNAMIC water (rain, flow), not for where still water lies.
        // The DRAWN level (the shore band included): where you see a lake you can swim in it.
        const float lakeM = tpw->lakeDrawnLevelAt(dir);
        if (lakeM > Water::WATER_FILL_DRY && s.elevKm * 1000.0f < lakeM) {
            s.waterType    = Terrain::WaterType::Lake;
            s.waterLevelKm = lakeM / 1000.0f;
        }
    }

    // EL CLIMA, del campo horneado del planeta — el MISMO con el que se pintaron los biomas y se
    // repartieron los props. Sin esto `groundCoverAt` recibía los valores por defecto (15 °C, 0.5 de
    // humedad) y su `arid` salía 0 siempre: la capa de arena nunca se activaba en ningún punto.
    if (const auto* tp = activeTerrestrial()) {
        const FieldSample f = tp->fieldSampleAt(glm::vec3(dir));
        s.tempC    = f.tempC;
        s.humidity = f.humidity;
    }
    return s;
}

void PlanetarySystem::setWaterOwner(const WaterOwner& o) {
    m_waterOwner = o;
    if (TerrestrialPlanet* tp = activeTerrestrialMut()) tp->setWaterOwnerRect(o);
}

double PlanetarySystem::sampleWaterLevel(const glm::dvec3& worldPos) const {
    // En red manda el estado del mar determinista (`setWaterAuthoritySeaState`): el líquido fino es de cada cliente.
    if (m_waterOwner.lengthX > 0.0 && m_waterOwner.level && !m_waterAuthoritySea) {
        const glm::dvec3 d = worldPos - m_waterOwner.origin;
        const double x = glm::dot(d, m_waterOwner.axisX), z = glm::dot(d, m_waterOwner.axisZ);
        if (x >= 0.0 && x <= m_waterOwner.lengthX && z >= 0.0 && z <= m_waterOwner.lengthZ) {
            const double level = m_waterOwner.level(worldPos);
            if (std::isfinite(level)) return level;
        }
    }
    return sampleWaterLevelOutsideOwner(worldPos);
}

double PlanetarySystem::sampleWaterLevelOutsideOwner(const glm::dvec3& worldPos) const {
    const Terrain::TerrainSample s = sampleSurface(worldPos);
    if (s.waterType == Terrain::WaterType::None) {
        // (El agua dinámica — lluvia, cauces, charcos — es del líquido `LiquidSea`, el dueño de su zona: `sampleWaterLevel`. Aquí, seco.)
        return kNoWater;
    }
    const double levelM = double(s.waterLevelKm) * 1000.0;
    // EL MAR (27-11, sin columnas: el líquido `LiquidSea` lleva el mar bajo la cámara y su borde; fuera, el mar abierto): su cota a la
    // marea + el MAR ABIERTO entero (celda 0 = todo suyo, `OpenSea::colOwn`), con el fondo del terreno. Lo mismo que dibuja el pase.
    if (const auto* tps = activeTerrestrial(); tps && tps->openSea().ready() && s.waterType == Terrain::WaterType::Ocean)
        return levelM + tps->openSea().elevationAt(worldPos, 0.0, std::max(levelM - double(s.elevKm) * 1000.0, 0.0));
    // Lo demás (lagos): el agua QUIETA a su cota.
    return levelM;
}

double PlanetarySystem::sampleWaterDepth(const glm::dvec3& worldPos) const {
    const Terrain::TerrainSample s = sampleSurface(worldPos);
    if (s.waterType == Terrain::WaterType::None) return 0.0;
    return std::max(0.0, (double(s.waterLevelKm) - double(s.elevKm)) * 1000.0);
}

glm::dvec3 PlanetarySystem::sampleWaterVelocity(const glm::dvec3& worldPos) const {
    // LA CORRIENTE DEL DUEÑO (el líquido fino, `LiquidSea`), como la cota: lo que se ve es lo que empuja — salvo en red, donde manda el
    // estado del mar determinista (`setWaterAuthoritySeaState`: el mismo en el servidor y en cada cliente).
    if (m_waterOwner.lengthX > 0.0 && m_waterOwner.velocity && !m_waterAuthoritySea) {
        const glm::dvec3 d = worldPos - m_waterOwner.origin;
        const double x = glm::dot(d, m_waterOwner.axisX), z = glm::dot(d, m_waterOwner.axisZ);
        if (x >= 0.0 && x <= m_waterOwner.lengthX && z >= 0.0 && z <= m_waterOwner.lengthZ) {
            const glm::dvec3 v = m_waterOwner.velocity(worldPos);
            if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) return v;
        }
    }
    const Terrain::TerrainSample s = sampleSurface(worldPos);
    if (s.waterType == Terrain::WaterType::None) return glm::dvec3(0.0);
    const double levelM = double(s.waterLevelKm) * 1000.0;
    const double depth  = levelM - double(s.elevKm) * 1000.0;
    if (depth <= 0.0) return glm::dvec3(0.0);
    return glm::dvec3(0.0);   // fuera del líquido: sin corriente (las columnas, que la llevaban, se quitaron el 27-11)
}

bool PlanetarySystem::sampleWaterPressure(const glm::dvec3* p, const glm::dvec3* n, size_t count, double* outPa) const {
    // Como la cota y la corriente: del dueño (el líquido fino), salvo en red (ahí manda el estado del mar determinista, que no ve cuerpos).
    if (count == 0 || !(m_waterOwner.lengthX > 0.0) || !m_waterOwner.pressure || m_waterAuthoritySea) return false;
    return m_waterOwner.pressure(p, n, count, outPa);
}

float PlanetarySystem::sampleWaterFoam(const glm::dvec3&) const {
    // Sin espuma escrita (se fue con el Gerstner, 14-11; el render tampoco la pinta): la de la física
    // (resaltos, roturas) está por exponer.
    return 0.0f;
}

double PlanetarySystem::sampleTerrainHeight(const glm::dvec3& worldPos) const {
    // Sin `triM` explícito = campo cercano: el piso de `terrainTriM`, que es el lado real del quad
    // del clipmap. Un literal aquí volvería a desalinear la física del render en silencio.
    return sampleTerrainHeight(worldPos, Terrain::terrainTriM(0.0));
}

PlanetarySystem::TerrainSampler PlanetarySystem::terrainSampler(const glm::dvec3& nearWorldPos) const {
    // SimplePlanet: the ground comes from ITS base lattice + the detail shared with the GPU, before the
    // reference surface (which hangs from `sampleTerrainV2`, a stub returning 0 in this branch).
    // (1) The ACTIVE planet by name. ⚠️ The name crosses TWO lists (`m_planets`, the bodies, and
    // `m_simplePlanets`, the renderables): if they do not match exactly, say so — never fall back to the
    // smooth sphere silently.
    const std::string& activeName = getActivePlanetName();
    for (const auto& sp : m_simplePlanets)
        if (sp && sp->config().name == activeName) return { sp.get(), sp->config().position };

    // (2) Si el nombre no casó, el suelo es el del SimplePlanet MÁS CERCANO — que es el que se está
    // pisando y el que se está dibujando. Antes se pasaba directo a `ReferenceSurface`, o sea a
    // devolver 0: la física caminaba sobre una esfera lisa mientras el render pintaba relieve. Un
    // planeta renderizable a mano es infinitamente mejor suelo que el nivel del mar.
    const TerrestrialPlanet* best = nullptr;
    double bestD = 1e300;
    for (const auto& sp : m_simplePlanets) {
        if (!sp) continue;
        const double d = glm::length(nearWorldPos - sp->config().position) - sp->config().radius;
        if (d < bestD) { bestD = d; best = sp.get(); }
    }
    if (best) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            HARUKA_LOGW("Terrain",
                "el planeta activo ('%s') no casa con ningun SimplePlanet: la fisica usa el mas "
                "cercano ('%s'). Revisa que los nombres de m_planets y m_simplePlanets coincidan.",
                activeName.c_str(), best->config().name.c_str());
        }
        return { best, best->config().position };
    }
    return {};
}

double PlanetarySystem::sampleTerrainHeight(const glm::dvec3& worldPos, float minFeatureM) const {
    // ⚠️ LA RESOLUCIÓN DEL PLANETA ESTÁ EN `terrainSampler`, NO AQUÍ. Antes vivía en el cuerpo de esta
    // función, y esta función es EL CAMINO CALIENTE: la malla de colisión la llama 235 564 veces por
    // reconstrucción y cada llamada repetía lo mismo — dos bucles sobre los vectores de planetas y una
    // comparación de `std::string` — para obtener un puntero que no cambia entre muestras. Sacarlo a un
    // objeto reutilizable permite al llamador masivo resolverlo UNA vez (ver
    // `WorldSystemProvider::terrainHeightFieldRings`) sin que existan dos definiciones de "qué planeta
    // es el suelo": ésta delega en la misma.
    if (const TerrainSampler s = terrainSampler(worldPos)) return s.heightAt(worldPos, minFeatureM);

    const Planet* nearest = nullptr; double best = 1e300;
    for (const auto& p : m_planets) {
        const double d = glm::length(p.position - worldPos);
        if (d < best) { best = d; nearest = &p; }
    }

    if (nearest && nearest->name == getActivePlanetName()) {
        const glm::dvec3 rel = worldPos - nearest->position;
        const double len = glm::length(rel);
        if (len > 1e-9) {
                    // Sin SimplePlanet no hay superficie muestreable: la base es el nivel del mar. Antes
            // esto pasaba por `ReferenceSurface`, que devolvía exactamente lo mismo (cero) tras un
            // snapshot atómico y una caché de 1 M entradas con mutex.
            double baseM = 0.0;
            // Apply deformation edits
            const glm::dvec3 dir = rel / len;
            const uint64_t key = dirToHeightKey(dir, kEditRefLod, kEditChunkSize);
            auto it = m_heightEdits.find(key);
            if (it != m_heightEdits.end()) baseM += it->second;
            return baseM;
        }
    }
    // ⚠️ AQUÍ SE LLAMABA A `sampleSurface`, Y AHORA SERÍA RECURSIÓN INFINITA: desde que `sampleSurface`
    // saca su cota de esta misma función (que es lo correcto — una sola fuente de suelo), el par se
    // llamaría hasta desbordar la pila. No es un apaño: llegar hasta aquí significa que NO hay ningún
    // muestreador de superficie (ni SimplePlanet, ni planeta activo que case), y en ese caso
    // `sampleSurface` tampoco podía devolver otra cosa que su `elevKm` por defecto, que es 0. El
    // resultado es idéntico; lo que desaparece es el ciclo.
    return 0.0;
}

bool PlanetarySystem::groundHeightKmAtDir(const glm::dvec3& dir, float& outElevKm) const {
    const double len = glm::length(dir);
    if (!(len > 1e-9)) return false;
    const glm::dvec3 d = dir / len;

    // EL SUELO REAL: el SimplePlanet (TerrestrialPlanet) es el que pinta la malla y pisa la física
    // (`sampleTerrainHeight` lo consulta antes que la referencia). La ReferenceSurface en esta rama
    // es un stub que devuelve 0 (esfera lisa) — anclar los props ahí era la causa de que flotaran.
    // `sampleHeight` lee solo `m_heightCPU` (inmutable tras el bake) → seguro desde el hilo async.
    for (const auto& sp : m_simplePlanets) {
        if (!sp || sp->config().name != getActivePlanetName()) continue;
        outElevKm = (float)(sp->sampleHeight(d) / 1000.0);
        return true;
    }

    // Sin SimplePlanet no hay altura que dar, y **devolver false es lo correcto**. Antes se
    // preguntaba a `ReferenceSurface`, que contestaba 0 siempre: el llamante recibía `true` con
    // "estás al nivel del mar" en cualquier punto del planeta — y ancló los props ahí, que es por lo
    // que flotaban. Un "no lo sé" honesto es mejor que un cero que parece un dato.
    return false;
}

const std::string& PlanetarySystem::getActivePlanetName() const {
    static const std::string kNone;   // para el caso sin planetas: referencia válida y estable
    for (const auto& p : m_planets)
        if (p.isHome) return p.name;
    return m_planets.empty() ? kNone : m_planets.front().name;
}

const TerrestrialPlanet* PlanetarySystem::activeTerrestrial() const {
    const std::string name = getActivePlanetName();
    for (const auto& sp : m_simplePlanets)
        if (sp && sp->config().name == name) return sp.get();
    // Sin planeta declarado en la escena: si hay un solo SimplePlanet, es el que pinta el mundo.
    return m_simplePlanets.size() == 1 ? m_simplePlanets.front().get() : nullptr;
}

bool PlanetarySystem::getActivePlanetParams(Terrain::WorldGenParams& out, double& outRadius) const {
    if (m_planets.empty()) return false;
    const Planet* home = nullptr;
    for (const auto& p : m_planets) {
        if (p.isHome) { home = &p; break; }
        if (!home) home = &p;
    }
    if (!home) return false;
    uint32_t seed = home->seed ? home->seed : static_cast<uint32_t>(std::hash<std::string>{}(home->name));
    out = Terrain::deriveWorldParams(seed, home->radius);
    outRadius = home->radius;
    return true;
}

// ── SimplePlanet API: delega en los TerrestrialPlanet ──────────────────────

void PlanetarySystem::addSimplePlanet(const SimplePlanet& orbit,
                                      const GeologyConfig& geo,
                                      const Terrain::TerrainGridConfig& grid) {
    try {
        auto p = std::make_unique<TerrestrialPlanet>();
        TerrestrialPlanetConfig cfg = orbit;   // SimplePlanet ES TerrestrialPlanetConfig
        // El llamador legado aporta semilla/resolución por `geo`/`grid`; los respeta si los trae.
        if (geo.seed != 0) cfg.seed = geo.seed;
        if (grid.faceRes > 0) cfg.faceRes = grid.faceRes;
        p->build(cfg);
        m_simplePlanets.push_back(std::move(p));

        // ⚠️ ESTA VÍA CREA MEDIO PLANETA. `buildFromScene` empuja a las DOS listas a la vez
        // (`m_planets` = el cuerpo con masa y órbita, `m_simplePlanets` = lo renderizable); esta
        // solo empuja a la segunda. El resultado se DIBUJA entero —terreno, mar, props— pero no
        // existe para nada más: sin gravedad, sin física, y `getActivePlanetName()` no lo ve, así
        // que `sampleTerrainHeight` nunca lo muestrea. Es decir, un planeta al que no se puede ir
        // y sobre el que no se puede caminar. Si eso no es lo que se quería, el planeta va en la
        // escena (con `surfaceConfig`), no por aquí.
        bool hasBody = false;
        for (const auto& b : m_planets) if (b.name == orbit.name) { hasBody = true; break; }
        if (!hasBody) {
            HARUKA_LOGW("SimplePlanet",
                "'%s' se DIBUJA pero no tiene cuerpo en m_planets: sin gravedad ni fisica, y la "
                "fisica del terreno no lo muestrea. Declaralo en la escena si debe ser pisable.",
                orbit.name.c_str());
        }
    } catch (const std::exception& e) {
        HARUKA_LOGE("SimplePlanet", "addSimplePlanet('%s') EXCEPTION: %s", orbit.name.c_str(), e.what());
    } catch (...) {
        HARUKA_LOGE("SimplePlanet", "addSimplePlanet('%s') UNKNOWN EXCEPTION", orbit.name.c_str());
    }
}

void PlanetarySystem::rebuildSimplePlanet(const std::string& name,
                                           const GeologyConfig& geo,
                                           const Terrain::TerrainGridConfig& grid) {
    for (auto& p : m_simplePlanets) {
        if (p->config().name != name) continue;
        // El planeta regenera su geología y reconstruye malla + texturas; el sistema solo le pasa
        // la nueva semilla y la resolución.
        p->rebuild(geo, grid.faceRes);
        return;
    }
}

void PlanetarySystem::generateSimpleLOD(const std::string&, int) {
    // Single-mesh planets have no LOD — mesh is built once at full resolution.
}

// Trabajo de COMPUTE de todos los planetas, para hacerlo FUERA del render pass de la escena.
// Ver `TerrestrialPlanet::prepare`: un dispatch dentro de un render pass es ilegal en Vulkan.
void PlanetarySystem::prepareSimplePlanets(const glm::dvec3& cameraPos, const glm::dvec3& viewDir,
                                           double fovYRad, double aspect, double viewportH,
                                           const glm::dvec3& viewUp) {
    prepareSimplePlanets(ViewCull::make(cameraPos, viewDir, fovYRad, aspect, viewportH, viewUp));
}

void PlanetarySystem::prepareSimplePlanets(const ViewCull& view) {
    for (auto& p : m_simplePlanets) { p->setWeatherSource(&m_weather); p->prepare(view); }
}

void PlanetarySystem::renderSimplePlanet(const std::string& name,
                                          const glm::dvec3& cameraPos,
                                          const glm::mat4& proj,
                                          const glm::mat4& view) {
    for (auto& p : m_simplePlanets) {
        if (p->config().name != name) continue;
        p->render(cameraPos, proj, view);
        return;
    }
}

const PlanetarySystem::SimplePlanet& PlanetarySystem::getSimplePlanet(size_t i) const {
    return m_simplePlanets[i]->config();
}

void PlanetarySystem::setSunLight(const glm::vec3& dir, const glm::vec3& color,
                                  const glm::vec3& ambientColor) {
    for (auto& p : m_simplePlanets) p->setSunLight(dir, color, ambientColor);
}

void PlanetarySystem::setAerial(const glm::vec4& a) {
    for (auto& p : m_simplePlanets) p->setAerial(a);
}

void PlanetarySystem::setSkyAmbientSH(const glm::vec3 (&coef)[9]) {
    for (auto& p : m_simplePlanets) p->setSkyAmbientSH(coef);
}

void PlanetarySystem::setGroundWet(float wet, float snow, Haruka::RHI::TextureHandle skyMask,
                                   const glm::mat4& skySpace) {
    for (auto& p : m_simplePlanets) p->setGroundWet(wet, snow, skyMask, skySpace);
}

int PlanetarySystem::validateOrbits() const {
    // ── LA AUDITORÍA DEL SISTEMA ────────────────────────────────────────────────────────────────
    //
    // "Que no choquen" no es una esperanza que se comprueba jugando: con elementos precesantes el
    // radio de cada cuerpo vive SIEMPRE en [a(1−eMax), a(1+eMax)], un intervalo fijo y conocido antes
    // de arrancar. Así que se puede DEMOSTRAR aquí, una vez, para todo t. Con integración N-cuerpos
    // ese intervalo no existe y esta función no se podría escribir.
    //
    // Se auditan dos cosas distintas y hacen falta las dos: que las órbitas no se cruzen (geometría)
    // y que estén lo bastante separadas para no perturbarse hasta cruzarse (dinámica).
    int problems = 0;
    // Se agrupa por PADRE: comparar la órbita de una luna con la de un planeta de otro sol no dice
    // nada (los semiejes están medidos respecto a focos distintos).
    for (size_t parent = 0; parent < m_planets.size(); ++parent) {
        std::vector<size_t> kids;
        for (size_t i = 0; i < m_planets.size(); ++i)
            if (m_planets[i].orbitParent == (int)parent && m_planets[i].orbit.period > 0.0)
                kids.push_back(i);
        if (kids.size() < 2) continue;
        // Ordenar por semieje: solo hay que comparar VECINOS. Si el vecino inmediato está separado,
        // los de más allá también (los intervalos son disjuntos y crecientes).
        std::sort(kids.begin(), kids.end(), [&](size_t a, size_t b) {
            return m_planets[a].orbit.a < m_planets[b].orbit.a;
        });
        const double centralMass = bodyMassFromRadius(m_planets[parent].radius);
        for (size_t k = 0; k + 1 < kids.size(); ++k) {
            const Planet& in  = m_planets[kids[k]];
            const Planet& out = m_planets[kids[k + 1]];
            if (!orbitsSeparated(in.orbit, out.orbit)) {
                HARUKA_LOGW("Orbit", "'%s' y '%s' PUEDEN CRUZARSE: apoapsis max %.4e >= periapsis min "
                            "%.4e (con e maxima %.3f y %.3f). Sube el semieje de '%s' o baja su "
                            "excentricidad.",
                            in.name.c_str(), out.name.c_str(), in.orbit.apoapsisMax(),
                            out.orbit.periapsisMin(), in.orbit.eMax(), out.orbit.eMax(),
                            out.name.c_str());
                ++problems;
                continue;   // sin separación geométrica, el criterio de Hill no aporta nada
            }
            const double delta = mutualHillSeparation(
                in.orbit.a,  bodyMassFromRadius(in.radius),
                out.orbit.a, bodyMassFromRadius(out.radius), centralMass);
            // Δ > 10 sobrevive escalas de gigaaños; por debajo de 3.5 los pares se cruzan. Entre
            // ambos hay una zona gris: se avisa, no se rechaza, porque la precesión de este sistema
            // es una función acotada y no puede llevarlos a cruzarse (eso ya lo garantiza el test de
            // arriba). El aviso es para el AUTOR del sistema: un Δ bajo se ve raro, muy apretado.
            if (delta < 10.0) {
                HARUKA_LOGW("Orbit", "'%s' y '%s' estan a %.1f radios de Hill mutuos (se recomienda "
                            ">10). No pueden chocar, pero el par queda muy apretado.",
                            in.name.c_str(), out.name.c_str(), delta);
                ++problems;
            }
        }
    }
    if (problems == 0 && m_planets.size() > 1)
        HARUKA_LOGI("Orbit", "sistema auditado: ninguna pareja puede cruzarse para ningun t");
    return problems;
}

void PlanetarySystem::updateSimpleOrbits(double /*dt*/) {
    const size_t n = m_simplePlanets.size();
    if (n == 0) return;
    // Actualiza el reloj del clima de cada planeta (misma fuente que el del mundo).
    for (auto& p : m_simplePlanets)
        p->setWeatherTime(m_simulationTime);
    // Misma resolución de cadena de padres que `updateOrbits`, sobre la config de cada planeta.
    std::vector<char> done(n, 0);
    std::function<glm::dvec3(size_t)> resolve = [&](size_t i) -> glm::dvec3 {
        auto& p = *m_simplePlanets[i];
        const auto& cfg = p.config();
        if (done[i]) return p.position();
        done[i] = 1;
        if (cfg.orbitParent >= 0 && (size_t)cfg.orbitParent < n && cfg.orbitPeriod > 0.0) {
            const glm::dvec3 focus = resolve((size_t)cfg.orbitParent);
            // MISMA función que `updateOrbits`. Antes eran dos copias del resolvedor de Kepler, y con
            // la precesión serían dos copias que además tienen que precesar igual: el planeta que se
            // dibuja y el cuerpo que orbita se habrían separado en cuanto una de las dos cambiara.
            p.setPosition(focus + orbitPositionAt(cfg.orbit, m_simulationTime));
        }
        return p.position();
    };
    for (size_t i = 0; i < n; ++i) resolve(i);

    // MAR DINÁMICO POR MASA (Hito 1): instantánea de los cuerpos masivos del sistema orbital
    // (m_planets: soles/planetas/lunas) que atraen y mueven el océano de cada planeta de agua.
    // Planet no expone masa: proxy por densidad uniforme a partir del radio ⇒ GM ≈ G·ρ·(4/3)π·r³.
    // Sin m_planets no hay cuerpos → setTidalBodies({}) deja el mar neutro (mismo que antes).
    if (!m_planets.empty() || m_simplePlanets.size() > 1 || !m_skyTidal.empty()) {
        using MB = TerrestrialPlanet::MassiveBody;
        const double den = 3000.0;              // kg/m³ proxy planetario
        // Candidatos masivos = cuerpos orbitales (m_planets: soles) + el resto de planetas/lunas
        // de agua (m_simplePlanets). Cada uno se convierte a GM por proxy de radio y densidad.
        std::vector<MB> cand;
        std::vector<glm::dvec3> candPos;
        cand.reserve(m_planets.size() + m_simplePlanets.size());
        for (const auto& b : m_planets) {
            const double gm = G * den * (4.0 / 3.0) * 3.14159265358979323846
                              * b.radius * b.radius * b.radius;
            cand.push_back({ b.position, gm });
        }
        for (auto& b : m_simplePlanets) {
            cand.push_back({ b->position(), G * den * (4.0 / 3.0) * 3.14159265358979323846
                                              * b->radius() * b->radius() * b->radius() });
        }
        for (auto& p : m_simplePlanets) {
            const glm::dvec3 self = p->position();
            std::vector<MB> rel;
            rel.reserve(cand.size());
            for (const auto& b : cand) rel.push_back({ b.posCenter - self, b.gm });
            // El propio planeta se EXCLUYE (su campo es uniforme en su superficie → sin marea) y
            // nos quedamos con las 8 atracciones más influyentes (las más cercanas).
            std::sort(rel.begin(), rel.end(), [](const MB& a, const MB& b) {
                return glm::length(a.posCenter) < glm::length(b.posCenter);
            });
            std::vector<MB> nearest;
            nearest.reserve(8);
            for (const auto& b : rel) {
                if (glm::length(b.posCenter) > p->radius()) nearest.push_back(b);
                if ((int)nearest.size() >= 8) break;
            }
            // El Sol y la Luna del cielo (`setSkyTidalBodies`), que son del planeta ACTIVO.
            if (p.get() == activeTerrestrial())
                nearest.insert(nearest.end(), m_skyTidal.begin(), m_skyTidal.end());
            p->setTidalBodies(std::move(nearest));
        }
    }
}

} // namespace Haruka::World::Planet
