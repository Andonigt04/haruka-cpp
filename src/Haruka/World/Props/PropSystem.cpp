#include "Haruka/World/Props/PropSystem.h"
#include "Haruka/World/Props/PieceMesh.h"   // la malla de un trozo
#include "Haruka/Settings/QualityBudget.h"   // la calidad como presupuesto de ms
#include "Haruka/Core/Modules.h"   // HARUKA_MOD_PHYSICS: without it the colliders compiled to nothing
#include "Haruka/Core/Jobs/JobSystem.h"

#include "Haruka/Core/Camera.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/World/WorldSystem.h"
#include "Haruka/World/Props/PropScatter.h"    // scatterPropsNear + IPropSphereField (scatter GLOBAL)
#include "Haruka/World/Props/PropCollider.h"   // colliders por PARTE derivados del esqueleto del arbol
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/World/Planet/Planet.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Renderer/FallbackTexture.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/Tools/ProcGraph/TreeMesh.h"
#include "Haruka/Tools/ProcGraph/PropMesh.h"
#include "Haruka/Tools/ProcGraph/ClumpMesh.h"           // bakeClumpMesh + kClumpFootprintM (cúmulos de lejanía)
#include "Haruka/Tools/ProcGraph/TreeTextures.h"   // TreeCombineRGBNode (bake de material per-pixel)
#include "Haruka/Tools/ProcGraph/ProcTexture.h"    // evaluateToRGBA / evaluateToNormalMap / createRHIFromRGBA

#include <limits>
#include <algorithm>
#include <map>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>   // memcpy: los bits de cellM en el brote GPU
#include <future>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>   // packSnorm3x10_1x2 / packUnorm4x8: PropVertex empaquetado
#include <glm/gtc/quaternion.hpp>   // glm::mat4_cast
#include <glm/gtx/quaternion.hpp>   // glm::rotation (up del prototipo → dir radial)
#include "Haruka/Core/Platform.h"   // HARUKA_PREFETCH (last: <windows.h> on Windows)

namespace Haruka::World::Props {

using Haruka::RHI::valid;
using Renderer::FallbackTex;
using Renderer::fallbackTexture;

namespace {

// `PropParams` (UBO binding 6) y `PropVertex` viven en PropGpu.h.
/// UBO del pase de sombras de props: matriz de luz + el mismo origen relativo.
struct PropShadowUBO {
    glm::mat4 lightSpace;
    glm::vec4 originRel;
};
static_assert(sizeof(PropShadowUBO) == 80, "PropShadowUBO std140 size mismatch");

} // namespace

// ── vida ──────────────────────────────────────────────────────────────────────────────────────

PropSystem::~PropSystem() { shutdown(); }

void PropSystem::shutdown() {
    if (m_solidsJob.valid()) m_solidsJob.wait();
    if (m_solidsRes) { Renderer::resources().release(m_solidsRes); m_solidsRes = 0; m_solidsVersion = 0; m_solidsAnchor = glm::dvec3(1e300); }
    m_volumes.shutdown();
    m_shadowUBO.reset(); m_instPSO.reset(); m_shadowPSO.reset(); m_coverPSO.reset(); m_coverFadePSO.reset();
    m_pieceGpu.clear(); m_pieceSrcMesh.clear();
    m_cover.shutdown();
    m_coverTried = false; m_coverDirty = true; m_coverProtoNames.clear();
    m_instancing.reset();
    PropSystemBase::shutdown();   // worker + mallas de prototipo + UBOs de parámetros
}

/// La instancia GPU de un prop: posición relativa a `origin` (le llega `originToCenter` = centro del
/// planeta − origen), giro = vertical local · yaw, escala uniforme. La construyen el worker del
/// scatter y `rebuildGpu`: una sola receta, o el prop se movería al pasar de una a otra.
static Renderer::InstanceDataFloat propInstance(const InstancedObject& io, const glm::dvec3& originToCenter,
                                                double planetR) {
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const glm::vec3 posF = glm::vec3(originToCenter + glm::dvec3(io.dir) * (planetR + (double)io.heightM));
    // ⚠️ El giro de yaw va sobre el eje LOCAL, no sobre `io.dir`: primero el yaw alrededor de +Y del
    // prototipo y DESPUÉS la vertical up→dir. Hacerlo al revés (yaw sobre `io.dir`) TUMBABA el
    // objeto tanto como lo giraba ("los arboles estan tumbados"). Es el mismo orden que tenía la
    // matriz: translate · rotation(up,dir) · rotate(yaw, up) · scale.
    // `io.up` (≠ 0) = apoyado en el plano del suelo (cúmulo de lejanía), no en la vertical. Misma
    // receta que `propInstanceBasis` (colliders).
    const glm::vec3 n = (glm::dot(io.up, io.up) > 0.0f) ? io.up : io.dir;
    const glm::quat q = glm::rotation(up, n) * glm::angleAxis(io.yaw, up);
    return Renderer::InstanceDataFloat::make(posF, q, glm::vec3(io.scale), io.tint,
                                             instanceBreakTag(io.breakMask, io.lodKind, io.lodLevel));
}

// Las instancias GPU, UNA vez por scatter. El origen es la camara en ese momento: las
// posiciones relativas caben en float con precision de mm (el scatter llega a 6 km) y el shader
// suma `originRel` (origen − camara actual), una resta en double por frame.
void PropSystem::rebuildGpu(const glm::dvec3& planetC, double planetR, Core::Camera* camera) {
    const auto& insts = m_registry.instances();
    m_origin = camera ? glm::dvec3(camera->position) : planetC;
    m_gpu.resize(insts.size());
    const glm::dvec3 originToCenter = planetC - m_origin;
    for (size_t i = 0; i < insts.size(); ++i) {
        const auto& io = insts[i];
        m_gpu[i] = propInstance(io, originToCenter, planetR);
    }
}

// ── scatter ───────────────────────────────────────────────────────────────────────────────────

// ── re-siembra (los huecos de PropSystemBase) ─────────────────────────────────────────────────

bool PropSystem::nestedOn() const {
    static const bool s_on = [] { const char* e = std::getenv("HARUKA_PROP_NESTED"); return !(e && e[0] == '0'); }();
    return s_on && m_pixPerRad > 0.0f;
}

void PropSystem::configureScatter(PropScatterParams& params) {
    params.maxProps = std::numeric_limits<int>::max();   // sin tope: cuántos caben lo dicen los ms (`propThinPx`)
    params.fadeInM  = kRingFadeM;
    // ⚠️ NO hay horizonte de cúmulos "por carga" NI "por autor" AQUÍ. La fusión sale del bioma/clima
    // (la capa sólo se coloca donde su ecología la acepta) + el NIVEL de celda del cubo (lo decide
    // shouldClumpFar dentro del scatter): el contenido de una celda es función de (celda, seed del
    // planeta, config) y nada más — reproducible entre jugadores y sincronizable al destruirse. La
    // dinámica del presupuesto se queda en la RENDERIZACIÓN (umbrales por píxel, cull), que no toca
    // lo que existe en el mundo.
    // Banda exterior por carga: el radio lo manda el controlador (`m_ringM`); las coronas se
    // estiran con el — celdas ~proporcionales al radio, asi la densidad por area no explota y el
    // recuento crece logaritmico (no cuadratico). Con m_ringM=6000 (arranque, piso) es EXACTAMENTE
    // el anillo historico {1000/12, 3000/40, 6000/120}: en reposo nada cambia.
    params.lods.clear();
    {
        struct B { float rad; float cell; };
        const std::vector<B> kBase = { {1000.0f, 12.0f}, {3000.0f, 40.0f}, {6000.0f, 120.0f} };
        for (const B& b : kBase)
            if (b.rad <= m_ringM) params.lods.push_back({ b.rad, b.cell, 0.30f });
        for (float rad = 9000.0f; rad <= m_ringM; rad += 3000.0f)
            params.lods.push_back({ rad, 120.0f * (rad / 6000.0f), 0.30f });   // ceil gruesa y creciente
        if (params.lods.empty()) params.lods.push_back({ m_ringM, 12.0f, 0.30f });
    }
    // ANIDADO POR PÍXELES: sustituye a las bandas de arriba (solo usa `lods[0]` = la celda fina).
    // Ver `PropPixelLod` y docs/history/2026-12-05-props-nested-pixel-lod.md
    if (nestedOn()) {
        params.pixelLod.pixPerRad = m_pixPerRad;
        params.pixelLod.marginM   = kNestedMarginM;
        params.pixelLod.rangeM    = m_ringM;
        // Al ralear más, primero se van fundiendo los que sobran y luego se siembra sin ellos.
        m_thinLaunch = m_thin.shown > 0.0f ? std::min(m_thin.want, m_thin.shown) : m_thin.want;
        params.pixelLod.thinPx    = m_thinLaunch;
        m_topLaunch = propNestedLod(params.pixelLod, params.radius, params.lods[0].cellM).lTop;
        m_launchPixPerRad = m_pixPerRad;
        m_rangeLaunchM    = m_ringM;
    }

}

PropSystem::ScatterJob PropSystem::makeJob(const ScatterContext& ctx) {
    // El worker construye ADEMÁS las InstancedObject finales (prototipo + yaw + estado) y sus
    // instancias GPU: se le pasan copias del nombre→índice y del estado roto. `m_state` la toca el
    // juego en el hilo de render; esta copia es la foto de lanzamiento, y `applyScatter` vuelve a
    // cuadrar el estado ACTUAL y el filtro de bocas al aplicar (no puede ir aquí: `surfaceCut` lee
    // el vox).
    const std::unordered_map<std::string, int> protoByName = ctx.protoByName;
    const std::unordered_map<uint32_t, StateDelta> stateSnap = m_state;
    const uint32_t planetSeed = ctx.planetSeed;
    const glm::dvec3 camPos = ctx.camPos, planetC = ctx.planetC;
    const double planetR = ctx.planetR;
    return [protoByName, stateSnap, planetSeed, camPos, planetC, planetR]
           (std::vector<ScatteredProp>&& placed) -> std::shared_ptr<ScatterOutput> {
        auto out = std::make_shared<PropOutput>();
        out->origin = camPos;
        // Transform phase, OFF the render thread: prototype by name, deterministic yaw and initial state, and
        // the GPU MATRICES — all against captured copies, never the registry or the GPU.
        // ⚠️ El filtro de BOCA no va aquí: `surfaceCut` lee el VOX VIVIENTE, que el hilo de
        // render está streameando/rehorneando; leerlo en paralelo es una raza. Se filtra al
        // aplicar, contra el vox actual.
        std::vector<InstancedObject>& objs = out->objs;
        objs.reserve(placed.size());
        for (const auto& sp : placed) {
            auto itP = protoByName.find(sp.mesh);
            if (itP == protoByName.end()) continue;

            InstancedObject io;
            io.prototype = itP->second;
            io.dir       = sp.dir;
            io.up        = sp.up;
            io.lodKind   = sp.lodKind;
            io.lodLevel  = sp.lodLevel;
            io.heightM   = sp.heightM;
            io.scale     = sp.scale;
            io.tint      = sp.tint;
            io.yaw = Haruka::Tools::ProcGraph::WhiteNode::hashFloat((int)sp.cellSeed, 500, 0, planetSeed) * 6.2831853f;
            io.seed  = sp.cellSeed;
            io.state = sp.state;
            auto itS = stateSnap.find(io.seed);
            if (itS != stateSnap.end()) {
                io.state     = itS->second.state;
                io.regrow    = itS->second.regrow;
                io.breakMask = itS->second.breakMask;
            }
            objs.push_back(io);
        }
        // La MITAD del coste del aplicar eran las ~200k matrices (rebuildGpu, ~30 ms). El worker
        // las construye CONTRA EL ORIGEN DE LANZAMIENTO (`camPos`); el pase de color compensa
        // cada frame con `originRel = m_origin - camD`, así que el origen no necesita ser la
        // cámara actual (ya se quedaba viejo entre re-siembras).
        std::vector<Renderer::InstanceDataFloat>& gpu = out->gpu;
        gpu.resize(objs.size());
        const glm::dvec3 originToCenter = planetC - camPos;   // origin = cámara de lanzamiento
        for (size_t i = 0; i < objs.size(); ++i) {
            const auto& io = objs[i];
            gpu[i] = propInstance(io, originToCenter, planetR);
        }
        return out;
    };
}

void PropSystem::applyScatter(std::shared_ptr<ScatterOutput> outBase, const ApplyContext& ctx) {
    PropOutput& res = static_cast<PropOutput&>(*outBase);
    m_rangeAppliedM = m_rangeLaunchM;   // lo que la GPU ya puede pesar (lo emitió este scatter)
    m_thin.seeded(m_thinLaunch); m_topApplied = m_topLaunch;
    const glm::dvec3 planetC = ctx.planetC;
    const double     planetR = ctx.planetR;
    Core::Camera*    camera  = ctx.camera;
    Physics::PhysicsEngine* physics = ctx.physics;
    const Planet::TerrestrialPlanet* planet = ctx.planet;
    const glm::dvec3 camPos = camera ? glm::dvec3(camera->position) : glm::dvec3(planetC);
    // El scatter regenera las instancias desde CERO: el estado marcado por el juego (destruido,
    // rama arrancada) se conserva por semilla en `m_state`, que sobrevive a que el prop salga del
    // radio. Se sincroniza primero lo que haya en el registro por si algo lo toco sin pasar por
    // `breakAt`, y luego el mapa manda.
    { HARUKA_PROFILE("re-siembra.sync");   // solo guarda los NO-Alive: barrido barato
      for (const auto& io : m_registry.instances()) {
          if (io.state == (uint32_t)InstancedObjectState::Alive && io.breakMask == 0u) continue;
          m_state[io.seed] = StateDelta{ io.seed, io.state, io.breakMask, io.regrow };
      }
    }
    // UN pase en el hilo de render: filtra las BOCAS contra el VOX VIVIENTE (pueden haber cambiado
    // durante el vuelo; por eso no puede ir al worker) y cuadra el estado ACTUAL (el worker usó un
    // snapshot de lanzamiento — lo roto a mitad de vuelo no resucita). `gpu` va en paralelo: la
    // matriz NO depende del estado (solo la `breakMask` del stream), así que se re-etiqueta aquí.
    std::vector<InstancedObject> objs;
    objs.reserve(res.objs.size());
    // BUFFER PERSISTENTE para `m_gpu`: un vector nuevo por aplicar era un mmap de ~17 MB por
    // re-siembra; en el primer barrido tras el apply sus páginas estaban aún frías (TLB/cache) y
    // `model[3]` se leía a ~112 ns/instancia (~20 ms) vs ~9 ns/instancia en régimen. Al reusar
    // la capacidad (solo se agranda si el anillo crece), las páginas quedan residentes y el
    // sweep se mantiene en ~2 ms incluso el frame que aplica.
    if (m_gpu.capacity() < res.gpu.size()) m_gpu.reserve(res.gpu.size());
    m_gpu.clear();
    size_t sobreBoca = 0;
    // ⚠️ EL FILTRO DE BOCA ES ~50 MS SI SE HACE POR INSTANCIA. `surfaceCut` paga el muestreo de
    // COTA del planeta (sampleHeight, ~0,4 µs) ANTES de mirar si hay chunk, y con ~130k props lo
    // único que importa es saber dónde el resultado puede ser ≠0. `surfaceCut` sólo puede recortar
    // donde el chunk del cinturón del probe tiene `d` (lo quitado: cuevas, trazos, edición) — si `d`
    // está vacío el chunk es todo roca y devuelve 0 por construcción. Un gate que admitiera
    // "cualquier chunk cargado" seguía pagando la muestra para todos los props del disco visible en
    // el spawn (~22 ms): la malla del terreno carga chunks en todas partes aunque sean roca maciza.
    // Se colecta una vez la lista de columnas con un chunk de HUECO y `surfaceCut` solo se llama en
    // las que existen; en el resto devuelve 0 por construcción (ver `VoxWorld::loadedCutColumns`).
    const std::unordered_set<Vox::VoxKey, Vox::VoxKeyHash> voxCols = planet->vox().loadedCutColumns();
    // EL FILTRO (boca + estado) EN PARALELO: es O(N) con dos lookups por instancia (~13 ms a 178k
    // en un hilo) pero SOLO LEE (`voxCols`, `m_state`, `res.gpu`) → se parte en K trozos y cada uno
    // acumula en buffers propios; el hilo de render concatena en orden sobre el nuevo anillo. La
    // generación de matrices GPU ya corre en el worker; esto es lo único del apply que queda aquí.
    const size_t N = res.objs.size();
    const size_t K = std::min<size_t>(8u, std::max<size_t>(1u, N / 20000u));
    std::atomic<size_t> aSobreBoca(0);
    auto filtroRango = [&](size_t b, size_t e) {
        std::vector<InstancedObject> lo; lo.reserve(e - b);
        std::vector<Renderer::InstanceDataFloat> li;       li.reserve(e - b);
        for (size_t i = b; i < e; ++i) {
            InstancedObject io = res.objs[i];
            if (!voxCols.empty()) {
                const Vox::VoxKey ck = planet->vox().columnAt(glm::dvec3(io.dir));
                if (voxCols.count(ck) != 0 && planet->vox().surfaceCut(glm::dvec3(io.dir)) > 0.5f) {
                    aSobreBoca.fetch_add(1, std::memory_order_relaxed); continue;
                }
            }
            // CRÁTERES: una explosión despeja lo que había dentro (tierra desnuda), y lo que quedara
            // estaría clavado a la cota de antes, flotando sobre el cuenco. Sin cráteres no cuesta:
            // `surfaceDeltaM` sale por un atómico.
            if (planet->vox().surfaceDeltaM(glm::dvec3(io.dir)) < -0.05f) { aSobreBoca.fetch_add(1, std::memory_order_relaxed); continue; }
            if (!m_state.empty()) {
                auto it = m_state.find(io.seed);
                if (it != m_state.end()) {
                    io.state     = it->second.state;
                    io.regrow    = it->second.regrow;
                    io.breakMask = it->second.breakMask;
                }
            }
            Renderer::InstanceDataFloat inst = res.gpu[i];
            inst.breakMask = instanceBreakTag(io.breakMask, io.lodKind, io.lodLevel);
            lo.push_back(std::move(io));
            li.push_back(inst);
        }
        return std::pair{ std::move(lo) , std::move(li) };
    };
    if (K > 1) {
        // `parallelFor` y no `submit` + esperar los futures: si esto corriera DENTRO de un trabajo del
        // pool, esperar a otros trabajos del mismo pool podría dejarlo sin nadie libre (todos
        // esperando). En `parallelFor` quien llama también trabaja. El orden de `parts` es el de los
        // tramos, así que el resultado sale en el mismo orden que antes.
        std::vector<std::pair<std::vector<InstancedObject>, std::vector<Renderer::InstanceDataFloat>>> parts(K);
        Haruka::Core::Jobs::jobs().parallelFor(0, K, [&](size_t ki) {
            const size_t b = N * ki / K, e = N * (ki + 1) / K;
            if (b < e) parts[ki] = filtroRango(b, e);
        }, Haruka::Core::Jobs::Priority::Frame);
        for (auto& pr : parts) {
            std::vector<InstancedObject>& lo = pr.first;
            std::vector<Renderer::InstanceDataFloat>& li = pr.second;
            m_gpu.insert(m_gpu.end(), li.begin(), li.end());   // `m_gpu` MANTIENE su capacidad persistente
            objs.insert(objs.end(), lo.begin(), lo.end());
        }
    } else {
        for (size_t i = 0; i < N; ++i) {
            InstancedObject io = res.objs[i];
            if (!voxCols.empty()) {
                const Vox::VoxKey ck = planet->vox().columnAt(glm::dvec3(io.dir));
                if (voxCols.count(ck) != 0 && planet->vox().surfaceCut(glm::dvec3(io.dir)) > 0.5f) { aSobreBoca.fetch_add(1, std::memory_order_relaxed); continue; }
            }
            if (planet->vox().surfaceDeltaM(glm::dvec3(io.dir)) < -0.05f) { aSobreBoca.fetch_add(1, std::memory_order_relaxed); continue; }   // cráteres (ver arriba)
            if (!m_state.empty()) {
                auto it = m_state.find(io.seed);
                if (it != m_state.end()) {
                    io.state     = it->second.state;
                    io.regrow    = it->second.regrow;
                    io.breakMask = it->second.breakMask;
                }
            }
            Renderer::InstanceDataFloat inst = res.gpu[i];
            inst.breakMask = instanceBreakTag(io.breakMask, io.lodKind, io.lodLevel);
            objs.push_back(io);
            m_gpu.push_back(inst);
        }
    }
    sobreBoca = aSobreBoca.load(std::memory_order_relaxed);
    m_origin = res.origin;                    // las matrices del worker son relativas a ESTE origen
    { HARUKA_PROFILE("re-siembra.filtro");
      m_registry.setInstances(std::move(objs));
    }
    if (sobreBoca > 0) HARUKA_LOGDIAG("Vox", "props retirados por estar sobre una boca: %zu", sobreBoca);

    // Los props COLISIONAN: se alimenta aqui porque el scatter es quien cambia el conjunto.
    { HARUKA_PROFILE("re-siembra.colliders");
      refreshColliders(planetC, planetR, camPos, physics);
    }
}

// ── pase de color ─────────────────────────────────────────────────────────────────────────────

void PropSystem::draw(RHI::Context* ctx, const DrawFrame& f, DrawStats& stats) {
    // `HARUKA_NOPROPS=1` salta el pase (A/B de atribucion de GPU: apagar pases y restar).
    if (propsDisabled() || !m_enabled || m_registry.prototypeCount() <= 0 || !ctx || !f.camera) return;
    RHI::Device* dev = RHI::device();
    if (!dev) return;
    setPushField(f.push.res > 0 ? f.pushTex : RHI::TextureHandle{});   // lo que pisa el suelo: todo prop lo lee (binding 21)
    drawCover(ctx, f, stats);   // la cubierta del suelo: su propio tiempo de GPU, antes del de los props
    HARUKA_PROFILE("scene.prop.instanced"); HARUKA_GPU_SCOPE("scene.prop.instanced");

    // ── ANIDADO: px/rad de la vista, alcance suave y los pesos que verá la GPU ──
    m_pixPerRad = (float)f.view.focalPx();
    // Zoom/resolución: los niveles emitidos ya no son los que piden los píxeles → re-sembrar.
    if (nestedOn() && m_launchPixPerRad > 0.0f &&
        std::abs(m_pixPerRad / m_launchPixPerRad - 1.0f) > 0.15f) m_rescatter = true;
    {
        const double dt = m_rangeClock < 0.0 ? 0.0 : std::max(0.0, f.diagClock - m_rangeClock);
        m_rangeClock = f.diagClock;
        const float target = std::min(m_ringM, m_rangeAppliedM);
        if (target < m_rangeShownM || m_rangeShownM <= 0.0f) m_rangeShownM = target;   // encoger: ya
        else m_rangeShownM = std::min(target, m_rangeShownM + kRangeEaseMps * (float)dt);
        const glm::dvec3 cam = glm::dvec3(f.camera->position);
        const double scale = Settings::foliageBudgetScale();
        // La GPU la lleva a su presupuesto el DETALLE de malla (abajo, con los mismos ms). Quitar props por ella solo toca cuando ese
        // mando ya no da más de sí; mientras le quede, «justo en el presupuesto» no es «no cabe» (los dos lazos se pisaban).
        const double gpuBudget = kPropBudgetMs * scale;
        const double gpuMs = m_loadDriven && m_propDetail > kThinBelowDetail ? std::min(m_propMsSmooth, 0.87 * gpuBudget) : m_propMsSmooth;
        const bool reseed = m_thin.step(dt, glm::length(cam - m_thinCam), m_propCpuMs, kPropCpuBudgetMs * scale, gpuMs, gpuBudget);
        m_thinCam = cam;
        if (reseed && !scattering()) m_rescatter = true;
    }
    PropNestedLod nl;
    float wholeD2[32], goneD2[32];   // por rango: hasta dónde está entero y dónde ya no está (m²)
    // Sin planeta conocido no hay niveles (dependen de su radio): bandas hasta que la re-siembra lo fije.
    const bool nested = nestedOn() && m_rangeAppliedM > 0.0f && m_planetR > 0.0 && m_thin.shown > 0.0f;
    if (nested) {
        PropPixelLod pl; pl.pixPerRad = m_pixPerRad;
        pl.rangeM = m_rangeShownM;
        pl.thinPx = m_thin.shown;
        nl = propNestedLod(pl, m_planetR, 12.0f);
        nl.lTop = std::max(nl.lTop, m_topApplied);   // los rangos más gruesos que este no se sembraron
        m_farRank = glm::vec4((float)nl.k, (float)nl.lFine, (float)nl.lTop, nl.range);
        for (int L = 0; L < 32; ++L) {
            const double whole = std::min(nl.wholeM(L), 0.9 * (double)nl.range), gone = std::min(nl.goneM(L), (double)nl.range);
            wholeD2[L] = (float)(whole * whole);
            goneD2[L]  = (float)(gone * gone);
        }
    }

    if (!valid(m_instPSO)) {
        const std::string vs = Renderer::Shader::baseDir() + "shaders/prop_inst.vert";
        const std::string fs = Renderer::Shader::baseDir() + "shaders/prop_inst.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath   = vs.c_str();
        pd.fragmentPath = fs.c_str();
        appendPropVertexLayout(pd.vertexLayout, /*withPart*/true);          // binding 0 = prototipo
        Renderer::GPUInstancing::appendInstanceLayout(pd.vertexLayout, 1);  // binding 1 = instancias
        pd.topology     = RHI::PrimitiveTopology::Triangles;
        pd.depth.test   = true;  pd.depth.write = true;
        pd.blend.enable = false;
        pd.cull         = RHI::CullMode::Back;
        m_instPSO = dev->createPipeline(pd);
    }
    if (!valid(m_instPSO)) return;

    // Viento del CLIMA (m/s, marco del observador) y reloj del balanceo: los de la base, los mismos
    // que mecen la hierba.
    const glm::vec3 windWorld = frameWind(f);
    const float     propTime  = frameTime();

    if (!m_instancing) { m_instancing = std::make_unique<Renderer::GPUInstancing>(); m_instancing->init(20000); }
    ctx->bindPipeline(m_instPSO);
    ctx->bindUniformBuffer(0, f.perFrameUBO);

    // Frustum culling con esfera contra los 4 planos laterales + CULL POR TAMAÑO EN PANTALLA
    // (sub-pixel) + LOD por RADIO EN PIXELES (no en metros: un prop grande conserva detalle mas
    // lejos, sin tablas por tipo, y sale de la misma division que el descarte sub-pixel). Los
    // umbrales los pone el controlador de carga (abajo): historicos 90 px -> nivel 0 (464 tris),
    // 25 px -> nivel 1 (130), resto -> nivel 2 (40), pero con holgura de GPU suben a nivel 0 todo
    // lo que no sea sub-pixel. El cull en sí es el de la base (`makeCull`), el mismo que la hierba.

    // ── LOD POR CARGA (no por distancia) ───────────────────────────────────────────────────────
    // En vez de tabla fija, el detalle lo decide la CARGA del pase: con holgura todo lo que no sea
    // sub-pixel se dibuja a nivel 0 (la distancia NO limita); si el pase se pasa del presupuesto,
    // los umbrales en px suben y pierde nivel PRIMERO lo mas pequeno en pantalla (= lo mas lejano),
    // que es lo que menos se nota. La distancia SOLO ordena el gasto; cuantos ms se gastan lo pone
    // este controlador sobre el scope del frame anterior.
    //
    // Senal: ms del scope `scene.prop.instanced` (solo Vulkan: `RHI::gpuScopes()` trae la medicion
    // resuelta del frame ANTERIOR; GL no tiene timestamps y vuelve vacia → nos quedamos en fijo).
    // Control: EMA (~1 s) + paso cada 0.5 s + zona muerta, para que no patalée (el popping global
    // del que huimos). Prioridad: SOBRE presupuesto → baja el detalle (pierde nivel primero lo mas
    // pequeno en pantalla = lo mas lejano; el tramo cercano esta protegido) y el radio solo se
    // recorta como ultimo recurso; HOLGURA → sube el detalle hasta 1.0 y, ya a tope, DIBUJA MAS:
    // extiende el radio (re-siembra con celdas mas gruesas, recuento log). Nunca se pasa del
    // presupuesto: es la definicion de "no saturar la GPU".
    // `HARUKA_PROP_LOAD=0` lo apaga (comportamiento historico) · `HARUKA_PROP_BUDGET_MS=<n>`
    // presupuesto del pase · `HARUKA_PROP_BUDGET_KI=<n>` paso por unidad de error ·
    // `HARUKA_PROP_DETAIL=<0..1000>` fuerza el detalle (A/B; 1000 = todo nivel 0) ·
    // `HARUKA_PROP_DETAIL_MIN=<permil>` suelo del detalle por debajo del historico (def. -1000):
    // cuando ni 90/25 px alcanza el presupuesto, baja mas (umbrales mas altos) hasta llegar ·
    // `HARUKA_PROP_RING=<m>` techo del radio (<=6000 = bloqueado al piso historico).
    static const bool   s_loadEnv    = [] { const char* e = std::getenv("HARUKA_PROP_LOAD");      return !(e && e[0] == '0'); }();
    // El presupuesto: `kPropBudgetMs` por la calidad del follaje (`Settings::foliageBudgetScale`); el entorno manda.
    static const double s_budgetEnv  = [] { const char* e = std::getenv("HARUKA_PROP_BUDGET_MS"); return e ? std::atof(e) : -1.0; }();
    const double s_budgetMs = s_budgetEnv > 0.0 ? s_budgetEnv : kPropBudgetMs * Settings::foliageBudgetScale();
    static const double s_loadKi     = [] { const char* e = std::getenv("HARUKA_PROP_BUDGET_KI"); return e ? std::atof(e) : kLoadKi; }();
    static const int    s_loadDetail = [] { const char* e = std::getenv("HARUKA_PROP_DETAIL");    return e ? std::atoi(e) : -1; }();
    static const float  s_detailMin  = [] { const char* e = std::getenv("HARUKA_PROP_DETAIL_MIN"); return e ? (float)std::atoi(e) / 1000.0f : kDetailMin; }();
    static const float  s_ringMax    = [] { const char* e = std::getenv("HARUKA_PROP_RING");      return e ? std::max(kRingFloorM, (float)std::atoi(e)) : kRingMaxM; }();
    static double       s_lastRingOp = -1e18;   // reloj diag del ultimo movimiento de radio
    if (s_loadEnv) {
        double propMs = 0.0;
        if (RHI::Device* dev = RHI::device())
            for (const auto& s : dev->gpuScopes())
                if (s.name == kPropScope || s.name == kPropFarScope) propMs += s.ms;
        if (propMs > 0.0) {
            m_loadDriven = true;
            // semilla: el primer muestreo ES el estado, y el detalle arranca en EQUILIBRIO
            // (budget/lectura) — no desde 1.0. "Todo a nivel 0" el primer frame cargado-de-GPU
            // seria un pico de triangulos de entrada que el controlador luego pagaría en popping,
            // justo lo que intentamos evitar con la rampa lenta.
            if (m_propMsSmooth <= 0.0) {
                m_propMsSmooth = propMs;
                m_propDetail   = (float)std::clamp(s_budgetMs / std::max(propMs, 1e-3), (double)s_detailMin, 1.0);
            } else {
                m_propMsSmooth += (propMs - m_propMsSmooth) * 0.05;          // tau≈1 s a 60 fps
            }
            if (f.diagClock - m_lastLoadStep >= kLoadStepS) {
                m_lastLoadStep = f.diagClock;
                const double err = (m_propMsSmooth - s_budgetMs) / s_budgetMs;   // >0 = sobre presupuesto
                if (err > 0.06) {
                    // SOBRE presupuesto → bajar el DETALLE: pierde nivel primero lo mas pequeno en
                    // pantalla (= lo mas lejano) y lo cercano esta protegido por la garantia
                    // LOD0. Es el mango de la GPU: el radio NO se recorta aqui — los props lejanos
                    // ya son sub-pixel (no se dibujan) y una re-siembra de recorte añadiria un
                    // refundido justo en el frame saturado. Solo como ULTIMO recurso (detalle ya en
                    // el suelo y aun sobre) se recorta el radio, lento, para aliviar el barrido.
                    m_propDetail = std::clamp(m_propDetail - (float)(s_loadKi * err), s_detailMin, 1.0f);
                    if (m_propDetail <= s_detailMin && m_ringM > kRingFloorM &&
                        f.diagClock - s_lastRingOp >= kRingPaceS) {
                        s_lastRingOp = f.diagClock;
                        m_rescatter  = true;
                        m_ringM      = std::max(kRingFloorM, m_ringM - kRingStepM);
                    }
                } else if (err < -0.06) {
                    // HOLGURA → sube el detalle hasta el maximo.
                    m_propDetail = std::clamp(m_propDetail - (float)(s_loadKi * err), s_detailMin, 1.0f);
                }
                // ── RADIO: DESACOPLADO DEL DETALLE ──
                // Las bandas lejanas son casi exclusivamente sub-pixel (el cull por tamaño ni las
                // dibuja) o LOD2 de 40 tris: coste GPU ~nulo. Que la GPU este saturada por el tramo
                // CERCANO (y el detalle bajando) NO debe negar "dibuja mas de lejos": el radio se
                // estira hasta su techo a su propio ritmo — el coste real del radio es CPU (barrido
                // O(N) + arena), y lo limite la cota `maxProps` del scatter. Solo se recorta como
                // ultimo recurso (arriba), cuando ni en el suelo de detalle se llega al presupuesto.
                if (m_ringM < s_ringMax && f.diagClock - s_lastRingOp >= kRingPaceS) {
                    s_lastRingOp = f.diagClock;
                    m_rescatter  = true;
                    m_ringM      = std::min(s_ringMax, m_ringM + kRingStepM);
                }
            }
        } else {
            m_loadDriven = false;   // sin medicion (GL): umbrales fijos de siempre
        }
    }
    if (s_loadDetail >= 0) m_propDetail = (float)s_loadDetail / 1000.0f;
    const float kLodPx0 = m_loadDriven ? (1.0f - m_propDetail) * 90.0f : 90.0f;
    const float kLodPx1 = m_loadDriven ? (1.0f - m_propDetail) * 25.0f : 25.0f;
    // /!\\ con detalle 1.0 los umbrales son 0 px: kLod0 = kPixPerM/0 = +inf y todo lo que paso el
    // cull sub-pixel (>1 px) cumple dist^2 <= radio^2 * inf → nivel 0. Ahi no hay division por cero
    // en el cull (el sub-pixel ya se descarto antes); solo flota a inf, que es exactamente el LOD0.
    static double s_lastLoadLog = -1e18;
    if (f.diagClock - s_lastLoadLog >= 2.0) {
        s_lastLoadLog = f.diagClock;
        HARUKA_LOGDIAG("PropLoad", "ms=%.2f (budget %.1f) detalle=%.2f umbral-px=%d/%d anillo=%dm%s",
                       m_propMsSmooth, s_budgetMs, m_loadDriven ? (double)m_propDetail : -1.0,
                       (int)std::lround(kLodPx0), (int)std::lround(kLodPx1),
                       (int)std::lround(m_ringM), m_loadDriven ? "" : " [fijo: sin timestamps]");
    }
    // Culling en ESPACIO AL CUADRADO: px = (radio/dist)/tanV*vpPx, y las comparaciones
    // (sub-pixel (1 px) y LOD) se reescriben como dist^2 comparado con (radio * k)^2. Con
    // 178k instancias en el registro, el `sqrt` del length y la division del px por instancia
    // eran el grueso del barrido (~22 ms en el frame tras la re-siembra).
    const Cull propCull = makeCull(f, kLodPx0, kLodPx1);

    const glm::dvec3 camD = glm::dvec3(f.camera->position);
    // Los props viven sobre un planeta: sin planeta activo no hay nada que dibujar (antes seguía con centro 0 y el
    // radio de la Tierra escrito a mano, y reconstruía las instancias con él).
    glm::dvec3 planetC(0.0); double planetR = 0.0;
    if (!(f.planets && f.planets->getActivePlanet(planetC, planetR)) || !(planetR > 0.0)) return;
    const int protoCount = m_registry.prototypeCount();
    const int kLods = PrototypeGpu::kLods;
    // Radio de cull por PROTOTIPO (a escala 1): constante por nombre (`propCullRadiusM`), así que es
    // reproducible entre jugadores — la roca aguanta hasta el borde del anillo, el cúmulo usa su
    // huella, y el árbol se queda en su ~1 px natural. Un barrido antes del bucle: protoCount ≈ decenas.
    std::vector<float> cullRadius((size_t)protoCount, 8.0f);
    std::vector<Cull::LodCost> lodCosts((size_t)protoCount);
    for (int pi = 0; pi < protoCount; ++pi) {
        cullRadius[(size_t)pi] = propCullRadiusM(m_registry.prototype(pi).name);
        const auto it = m_protoMesh.find(m_registry.prototype(pi).name);
        lodCosts[(size_t)pi] = lodCost(it != m_protoMesh.end() ? &it->second : nullptr);
    }

    // Buckets por (prototipo, nivel), reusados entre frames: UN barrido O(N) del registro (antes
    // era O(prototipos × instancias) y era el grueso de los 39 ms del pase).
    if ((int)m_buckets.size() != protoCount * kLods) {
        m_buckets.resize((size_t)(protoCount * kLods));
        m_aliveCounts.resize((size_t)protoCount);
        m_drawnCounts.resize((size_t)protoCount);
    }
    for (int pi = 0; pi < protoCount; ++pi) {
        for (int l = 0; l < kLods; ++l) m_buckets[(size_t)(pi * kLods + l)].clear();
        m_aliveCounts[(size_t)pi] = 0;
        m_drawnCounts[(size_t)pi] = 0;
    }

    // Snapshot de debug para la jerarquia del editor, cada 10 frames (~6 Hz): 40k entradas por
    // frame costaban ~5 ms y es una vista de debug.
    static int s_dbgFrame = 0;
    const bool snapshotDbg = m_debugEnabled && (++s_dbgFrame % 10 == 1);
    if (snapshotDbg) {
        m_scatterDebug.clear();
        m_scatterDebug.reserve((size_t)protoCount);
        for (int pi = 0; pi < protoCount; ++pi) {
            PropPrototypeDebug dbg; dbg.name = m_registry.prototype(pi).name;
            m_scatterDebug.push_back(std::move(dbg));
        }
    }

    const int bufCap = m_instancing->getMaxInstances();
    std::vector<int> aliveSeenPerProto((size_t)protoCount, 0);
    if (m_gpu.size() != m_registry.instances().size()) rebuildGpu(planetC, planetR, f.camera);
    // El arena de instancias se reserva UNA vez por frame con el tope del frame: el pase principal y el
    // de sombras comparten este instancer y cada uno sub-asigna lo suyo, o sea 2× el anillo como
    // tope duro. Sin margen, la acumulacion cruzaba el tope tras cada re-siembra y `upload` recreaba
    // el arena (hasta 157..671 ms). El +64k extra es relleno para que el segundo pase no roce el borde.
    // TOPE DURO ADAPTATIVO: se fija al MÁXIMO HISTÓRICO del anillo, no al tamaño del frame actual.
    // El primer frame no vale (el registro aún está vacío y congelar 2×0+256k hacía que el arena se
    // llenara al llegar el scatter y RECORTAR los props: "faltan las rocas y los árboles"). Cada
    // re-siembra que agranda el anillo mueve el tope hacia arriba — los reallocs solo pasan en
    // frames de gen (gigantescos de por sí); en juego estable el tope queda fijo y `upload` no
    // vuelve a llamar a vkAllocateMemory (~110 ms c/u en este portátil híbrido).
    const size_t ringNow = m_registry.instances().size();
    if (ringNow > m_arenaHiRing) { m_arenaHiRing = ringNow; m_instancing->setHardCap(m_arenaHiRing * 2 + 262144); }
    m_instancing->reserve(m_registry.instances().size() * 2 + 65536);
    const glm::vec3 originRel = glm::vec3(m_origin - camD);

    // DE MALLA A VOLUMEN, por píxeles: lo que mide menos de `PropVolumePass::kMaxPx` (su vóxel fino ya es medio píxel) lo
    // dibuja `drawFar`. `farK2[p]` = (tamaño · px por radián / kMaxPx)²: pasa a volumen si d² ≥ escala² · farK2.
    static const bool s_volOn = [] { const char* e = std::getenv("HARUKA_PROP_VOLUME"); return !(e && e[0] == '0'); }();
    m_farKeys.clear(); m_farInst.clear();
    std::vector<float> farK2((size_t)protoCount, 1e30f);
    std::vector<int>   farIx((size_t)protoCount, -1);
    if (s_volOn) {
        for (int pi = 0; pi < protoCount; ++pi) {
            const InstancedPrototype& proto = m_registry.prototype(pi);
            if (proto.name.empty() || m_volumes.has(proto.name)) continue;
            if (const PrototypeGpu* pg = prototypeGpu(proto)) m_volumes.add(proto.name, bakePrototypeMesh(proto, 1.0f), pg->mean);
        }
        m_volumes.update();
        for (int pi = 0; pi < protoCount; ++pi) {
            farIx[(size_t)pi] = m_volumes.index(m_registry.prototype(pi).name);
            const float k = m_volumes.sizeM(farIx[(size_t)pi]) * m_pixPerRad / PropVolumePass::kMaxPx;
            if (k > 0.0f) farK2[(size_t)pi] = k * k;
        }
    }

    // SONDA: cuanto cuesta el barrido (cullar + agrupar), medida cada 2 s.
    using PClock = std::chrono::steady_clock;
    const auto tSweep0 = PClock::now();
    size_t nSwept = 0, nKept = 0;
    const auto& insts = m_registry.instances();
    const size_t nInst = insts.size();
    for (uint32_t ii = 0; ii < (uint32_t)nInst; ++ii) {
        // Prefetch a 8 instancias de `m_gpu` y del registro: en el primer barrido tras el apply
        // las páginas están frías y la latencia de cada `model[3]`/`io` dominaba (~20 ms).
        if (ii + 8 < nInst) {
            HARUKA_PREFETCH(&m_gpu[ii + 8]);
            HARUKA_PREFETCH(&insts[ii + 8]);
        }
        const auto& io = insts[ii];
        ++nSwept;
        const int pi = io.prototype;
        if (pi < 0 || pi >= protoCount) continue;
        const bool alive = io.state == (uint32_t)InstancedObjectState::Alive;
        uint8_t cull = 0;
        if (alive) {
            ++m_aliveCounts[(size_t)pi];
            const glm::vec3 posF = m_gpu[ii].position + originRel;
            int lod = 0;
            // Peso CERO en la GPU (`lib/instance_lod.glsl`) = ni se envía: mismas cotas, al cuadrado.
            const float d2 = glm::dot(posF, posF);
            const bool ranked = nested && io.lodKind != 0;
            if (ranked && d2 >= goneD2[io.lodLevel & 31]) continue;
            cull = propCull(posF, io.scale * cullRadius[(size_t)pi], lod, lodCosts[(size_t)pi]);
            if (cull == 0) {
                ++nKept;
                // Por píxeles, o porque se está yendo: el volumen sabe ser transparente; la malla, no.
                const bool leaving = ranked && d2 > wholeD2[io.lodLevel & 31] && farK2[(size_t)pi] < 1e30f;
                // Al que le falta una rama va de malla: el volumen es del prop entero.
                if ((leaving || d2 >= io.scale * io.scale * farK2[(size_t)pi]) && io.breakMask == 0u) {
                    uint32_t db; std::memcpy(&db, &d2, 4);
                    m_farKeys.push_back(((uint64_t)db << 32) | ii);
                    ++m_drawnCounts[(size_t)pi];
                } else m_buckets[(size_t)(pi * kLods + lod)].push_back(ii);
            }
        }
        if (snapshotDbg) {
            PropPrototypeDebug& dbg = m_scatterDebug[(size_t)pi];
            ++dbg.totalInstances;
            PropInstanceDebug idbg;
            idbg.seed = io.seed; idbg.state = io.state; idbg.cullReason = cull;
            idbg.culled   = alive && cull != 0;
            idbg.rendered = alive && cull == 0 && aliveSeenPerProto[(size_t)pi] < bufCap;
            if (idbg.rendered) ++dbg.renderedInstances;
            if (alive && cull == 0) ++aliveSeenPerProto[(size_t)pi];
            dbg.instances.push_back(idbg);
        }
    }
    {
        static double s_lastLog = -1e9;
        const double ms = std::chrono::duration<double, std::milli>(PClock::now() - tSweep0).count();
        if (f.diagClock - s_lastLog > 2.0) {
            s_lastLog = f.diagClock;
            HARUKA_LOGDIAG("PropCost", "barrido+cull+matrices: %.2f ms para %zu instancias -> %zu dibujadas (%.0f ns/instancia)",
                           ms, nSwept, nKept, nSwept ? ms * 1e6 / (double)nSwept : 0.0);
        }
    }

    // LOS DE LEJOS, ordenados de lejos a cerca (se mezclan con lo de detrás): radix de 2 pasadas por los 22 bits altos de d²
    // (orden a ~0,05 % de la distancia). Los bits de un float positivo ordenan como el número.
    if (!m_farKeys.empty()) {
        HARUKA_PROFILE("prop.far.sort");
        m_farTmp.resize(m_farKeys.size());
        for (int shift : { 41, 52 }) {
            uint32_t at[2049] = {};
            for (const uint64_t k : m_farKeys) ++at[2048u - (uint32_t)((k >> shift) & 2047u)];
            for (int i = 1; i <= 2048; ++i) at[i] += at[i - 1];
            for (const uint64_t k : m_farKeys) m_farTmp[at[2047u - (uint32_t)((k >> shift) & 2047u)]++] = k;
            m_farKeys.swap(m_farTmp);
        }
        m_farInst.resize(m_farKeys.size());
        for (size_t i = 0; i < m_farKeys.size(); ++i) {
            const uint32_t ii = (uint32_t)m_farKeys[i];
            m_farInst[i] = m_gpu[ii];
            m_farInst[i].breakMask = PropVolumePass::tag(m_gpu[ii].breakMask, farIx[(size_t)insts[ii].prototype]);
        }
        m_farParams = makeParams(PrototypeGpu{}, windWorld, propTime, originRel, f);
        m_farParams.flags.x = m_pixPerRad;
        if (nested) {
            m_farParams.lodA = glm::vec4((float)nl.k, 0.0f, 0.0f, nl.range);
            m_farParams.lodB = glm::vec4((float)nl.lTop, 0.0f, 0.0f, 0.0f);
        }
    }

    for (int pi = 0; pi < protoCount; ++pi) {
        const InstancedPrototype& proto = m_registry.prototype(pi);
        if (proto.name.empty()) continue;
        const PrototypeGpu* pgp = prototypeGpu(proto);
        if (!pgp) continue;
        const PrototypeGpu& pg = *pgp;
        if (!valid(pg.vbo[0]) || pg.indexCount[0] == 0) continue;

        // Per-pixel REAL del prototipo: se marca ANTES del bucket vacio (un prototipo sin instancias
        // visibles este frame no deja de tener material per-pixel en la jerarquia del editor).
        if (snapshotDbg) m_scatterDebug[(size_t)pi].hasPerPixel = pg.mask != 0u;

        // Stats TOTALES (sin cull) con la malla de nivel 0: el numero contra el que comparar el LOD.
        const int aliveN = m_aliveCounts[(size_t)pi];
        stats.totalVertices  += (int)pg.vertexCount[0] * aliveN;
        stats.totalTriangles += (int)(pg.indexCount[0] / 3) * aliveN;
        ++stats.totalDrawCalls;

        PropParams pp = makeParams(pg, windWorld, propTime, originRel, f);
        if (nested) {
            pp.lodA = glm::vec4((float)nl.k, 0.0f, 0.0f, nl.range);
            pp.lodB = glm::vec4((float)nl.lTop, 0.0f, 0.0f, 0.0f);
        }

        // UN DRAW POR NIVEL: el instancing sigue intacto y lo que baja es la geometria por instancia.
        int drawnTotal = 0;
        for (int lod = 0; lod < kLods; ++lod) {
            auto& bucket = m_buckets[(size_t)(pi * kLods + lod)];
            if (bucket.empty()) continue;
            if (!valid(pg.vbo[lod]) || pg.indexCount[lod] == 0) continue;
            { HARUKA_PROFILE("prop.gather"); m_instancing->setInstancesGather(m_gpu.data(), bucket); }
            const int drawnN = m_instancing->getInstanceCount();
            drawnTotal += drawnN;
            stats.renderedVertices  += (int)pg.vertexCount[lod] * drawnN;
            stats.renderedTriangles += (int)(pg.indexCount[lod] / 3) * drawnN;

            ctx->bindPipeline(m_instPSO);   // re-bind (creacion perezosa de buffers)
            ctx->bindVertexBuffer(pg.vbo[lod], 0);
            ctx->bindIndexBuffer(pg.ebo[lod]);
            bindPrototypeMaterial(ctx, pg);
            const RHI::BufferHandle ppUbo = paramsUBO(dev, pi);
            if (valid(ppUbo)) {
                HARUKA_PROFILE("prop.ubo.update");
                dev->updateBuffer(ppUbo, 0, sizeof(pp), &pp);
                ctx->bindUniformBuffer(6, ppUbo);
            }
            { HARUKA_PROFILE("prop.upload+draw"); m_instancing->render(ctx, pg.indexCount[lod], 1); }
            ++stats.renderedDrawCalls;
        }
        m_drawnCounts[(size_t)pi] += drawnTotal;
    }

    // Diagnóstico no-diag (protegido por s_logProps cada ~2 s): tamaño REAL del registro y lotes
    // subidos. Despeja la duda del log del tope (¿el arena se queda corto o hay MÁS registro?).
    {
        static double s_lastLog2 = -1e9;
        if (f.diagClock - s_lastLog2 > 2.0) {
            s_lastLog2 = f.diagClock;
            size_t noVacios = 0;
            for (int li = 0; li < protoCount * kLods; ++li)
                if (!m_buckets[(size_t)li].empty()) ++noVacios;
            HARUKA_LOGI("PropInst",
                        "registro=%zu · raleo %.1f px · %.2f ms CPU (pico %.2f) · pico %.2f ms GPU (arena hi-ring=%zu) · protoCount=%d · buckets no vacios=%zu · lotes subidos=%d · arena %zu/%zu",
                        m_registry.instances().size(), (double)m_thin.shown, m_propCpuMs, m_thin.cpuPeakMs, m_thin.gpuPeakMs, m_arenaHiRing, protoCount, noVacios,
                        m_instancing->ringSize(), m_instancing->arenaUsed(), m_instancing->arenaCap());
        }
    }

    // Diagnostico cada 120 frames: por prototipo vivos / en bucket / dibujados, y la instancia de
    // nivel 0 mas cercana (distingue "esta a 300 m" de "mide 2 cm" de "esta bajo tierra").
    {
        static int s_diagFrame = 0;
        if (++s_diagFrame % 120 == 1 && Core::diagLogs()) {
            std::string line; char tmp[96];
            for (int di = 0; di < protoCount; ++di) {
                std::snprintf(tmp, sizeof(tmp), " p%d:%d/[%d+%d+%d]/%d", di, m_aliveCounts[(size_t)di],
                              (int)m_buckets[(size_t)(di * kLods + 0)].size(), (int)m_buckets[(size_t)(di * kLods + 1)].size(),
                              (int)m_buckets[(size_t)(di * kLods + 2)].size(), m_drawnCounts[(size_t)di]);
                line += tmp;
            }
            HARUKA_LOGDIAG("PropDiag", "protoCount=%d instances=%zu%s", protoCount, m_registry.instances().size(), line.c_str());
            for (int di = 0; di < protoCount; ++di) {
                const auto& b0 = m_buckets[(size_t)(di * kLods + 0)];
                if (b0.empty()) continue;
                float best = 1e30f; glm::vec3 bp(0.0f); float bs = 0.0f;
                for (const uint32_t bi : b0) {
                    const glm::vec3 pp3 = m_gpu[bi].position + originRel;
                    const float d = glm::length(pp3);
                    if (d < best) { best = d; bp = pp3; bs = m_gpu[bi].scale.x; }
                }
                auto itM = m_protoMesh.find(m_registry.prototype(di).name);
                HARUKA_LOGDIAG("PropDiag", "  %s: nivel0 mas cercano a %.1f m (cam-rel %.1f %.1f %.1f · escala %.2f) · vbo0 verts %u idx %u",
                    m_registry.prototype(di).name.c_str(), best, bp.x, bp.y, bp.z, bs,
                    itM != m_protoMesh.end() ? itM->second.vertexCount[0] : 0u,
                    itM != m_protoMesh.end() ? itM->second.indexCount[0] : 0u);
            }
        }
    }
    {
        const double ms = std::chrono::duration<double, std::milli>(PClock::now() - tSweep0).count();
        m_propCpuMs = m_propCpuMs <= 0.0 ? ms : m_propCpuMs + (std::min(ms, 4.0 * m_propCpuMs) - m_propCpuMs) * 0.05;
    }
    drawPieces(ctx, f, windWorld, propTime, camD, stats);
    if (valid(f.scenePSO)) ctx->bindPipeline(f.scenePSO);   // restaura el PSO de escena (el cierre lo asume)
}

void PropSystem::drawFar(RHI::Context* ctx, const DrawFrame& f, DrawStats& stats) {
    if (m_farInst.empty() || !m_instancing || !ctx) return;
    { HARUKA_PROFILE("scene.prop.far"); HARUKA_GPU_SCOPE("scene.prop.far");
      m_volumes.draw(ctx, *m_instancing, f.perFrameUBO, m_farParams, m_farInst); }
    ++stats.renderedDrawCalls;
    stats.renderedTriangles += (int)m_farInst.size() * 12;
    static double s_last = -1e9;
    if (f.diagClock - s_last > 2.0) {
        s_last = f.diagClock;
        HARUKA_LOGDIAG("PropVolume", "%zu instancias de lejos como volumen (%.1f MB)", m_farInst.size(), (double)m_volumes.gpuBytes() / 1048576.0);
    }
    m_farInst.clear();   // lo de este frame: si el siguiente no pasa por `draw`, no se repite
    if (valid(f.scenePSO)) ctx->bindPipeline(f.scenePSO);
}

// ── los trozos de lo que se rompe ─────────────────────────────────────────────────────────────

const PropSystem::PieceGpu* PropSystem::pieceGpu(const Piece& p) {
    if (auto it = m_pieceGpu.find(p.id); it != m_pieceGpu.end()) return &it->second;
    if (p.prototype < 0 || p.prototype >= m_registry.prototypeCount()) return nullptr;
    RHI::Device* dev = RHI::device();
    if (!dev) return nullptr;
    const auto& srcMesh = pieceSrcMesh(p.prototype);
    std::vector<int> keep; std::vector<ClipPlane> planes;
    if (p.kind == Piece::Kind::Wood) woodPieceClip(p.wood, keep, planes); else rockPieceClip(p.rock, planes);
    // La cara del corte: el color del material (la madera de dentro, la piedra de dentro).
    glm::vec3 cap(0.6f);
    if (const auto* mt = m_pieces.materials()) if (const auto* m = mt->get(p.material)) cap = glm::vec3(m->look.tint[0], m->look.tint[1], m->look.tint[2]);
    const auto tm = slicePieceMesh(srcMesh, p.meshScale, keep, planes, cap);
    PieceGpu g;
    if (!tm.indices.empty()) {
        const auto verts = propVertices(tm);
        g.vbo = dev->createBuffer(RHI::BufferUsage::Vertex, verts.size() * sizeof(PropVertex), verts.data());
        g.ebo = dev->createBuffer(RHI::BufferUsage::Index, tm.indices.size() * sizeof(unsigned int), tm.indices.data());
        g.indexCount = (uint32_t)tm.indices.size();
    }
    return &m_pieceGpu.emplace(p.id, std::move(g)).first->second;
}

const Haruka::Tools::ProcGraph::TreeMeshData& PropSystem::pieceSrcMesh(int proto) {
    auto src = m_pieceSrcMesh.find(proto);
    if (src == m_pieceSrcMesh.end()) src = m_pieceSrcMesh.emplace(proto, bakePrototypeMesh(m_registry.prototype(proto), 1.0f)).first;
    return src->second;
}

uint32_t PropSystem::pieceFromInstance(size_t idx, const glm::dvec3& planetC, double planetR, Materials::MaterialId woodMat,
                                       Materials::MaterialId rockMat, Core::Camera* camera, Physics::PhysicsEngine* physics) {
    const auto& insts = m_registry.instances();
    if (idx >= insts.size()) return 0;
    const InstancedObject io = insts[idx];
    if (io.prototype < 0 || io.prototype >= m_registry.prototypeCount()) return 0;
    const InstancedPrototype& proto = m_registry.prototype(io.prototype);
    if (isClumpProto(proto.name)) return 0;
    const PropShapeKind kind = propShapeKind(proto.name);

    // Su marco: el MISMO que el dibujo y los colliders (`propInstance` / `propInstanceBasis`), en doble.
    const glm::dvec3 origin = planetC + glm::dvec3(io.dir) * (planetR + (double)io.heightM);
    const glm::dvec3 upL(0.0, 1.0, 0.0);
    const glm::dvec3 n = glm::normalize(glm::dvec3(glm::dot(io.up, io.up) > 0.0f ? io.up : io.dir));
    const glm::dquat rot = glm::rotation(upL, n) * glm::angleAxis((double)io.yaw, upL);
    const double sc = (double)io.scale;
    const PieceSet::Look look{ io.prototype, glm::vec3(io.scale) };

    uint32_t id = 0;
    if (kind == PropShapeKind::Rock) {
        std::vector<glm::dvec3> pts;
        for (const auto& p : pieceSrcMesh(io.prototype).positions) pts.push_back(glm::dvec3(p) * sc);
        if (pts.size() < 4) return 0;
        id = m_pieces.addRock(Materials::convexFromPoints(pts), rockMat, origin, rot, glm::dvec3(0.0), glm::dvec3(0.0), look, /*anchored*/true);
    } else {
        // El esqueleto con el que se horneó la malla: cada parte es la del vértice (`partId`), las ya arrancadas no.
        const auto sk = propSkeleton(proto.name, proto.meshSeed);
        std::vector<glm::dvec3> a, b; std::vector<double> ra, rb; std::vector<int> ids;
        for (size_t i = 0; i < sk.parts.size(); ++i) {
            const auto& p = sk.parts[i];
            if (p.length() < 1e-4f) continue;
            if (i < 32 && (io.breakMask & (1u << i))) continue;
            a.push_back(glm::dvec3(p.a) * sc); b.push_back(glm::dvec3(p.b) * sc);
            ra.push_back(p.radiusA * sc); rb.push_back(p.radiusB * sc); ids.push_back((int)i);
        }
        if (a.empty() || ids[0] != 0) return 0;   // sin esqueleto (hierba) o sin tronco
        id = m_pieces.addWood(Materials::woodFromCones(a, b, ra, rb, /*rooted*/true, &ids), woodMat, origin, rot,
                              glm::dvec3(0.0), glm::dvec3(0.0), look);
    }
    if (!id) return 0;

    // Fuera del registro (y guardado como tal): desde ahora lo dibuja y lo choca su trozo.
    m_registry.setStateBySeed(io.seed, InstancedObjectState::Destroyed);
    StateDelta& st = m_state[io.seed];
    st.seed = io.seed; st.state = (uint32_t)InstancedObjectState::Destroyed;
    refreshColliders(planetC, planetR, camera ? glm::dvec3(camera->position) : glm::dvec3(0.0), physics);
    return id;
}

nlohmann::json PropSystem::savePieces() const {
    nlohmann::json out = nlohmann::json::array();
    const auto* mats = m_pieces.materials();
    auto v3 = [](const glm::dvec3& v) { return nlohmann::json::array({ v.x, v.y, v.z }); };
    for (const Piece& p : m_pieces.pieces()) {
        if (!p.body || !mats) continue;
        const auto* row = mats->get(p.material);
        if (!row) continue;
        const glm::dquat q = p.body->orientation;
        const glm::dvec3 origin = p.body->position - q * p.centroid;   // el marco del trozo (lo que pide `add*`)
        nlohmann::json e;
        e["k"] = p.kind == Piece::Kind::Wood ? "wood" : "rock";
        e["m"] = row->name;
        e["proto"] = (p.prototype >= 0 && p.prototype < m_registry.prototypeCount()) ? m_registry.prototype(p.prototype).name : "";
        e["sc"] = nlohmann::json::array({ p.meshScale.x, p.meshScale.y, p.meshScale.z });
        e["o"] = v3(origin);
        e["q"] = nlohmann::json::array({ q.w, q.x, q.y, q.z });
        e["v"] = v3(p.body->velocity);
        e["w"] = v3(p.body->angularVel);
        e["an"] = p.body->anchored;
        if (p.kind == Piece::Kind::Wood) {
            nlohmann::json segs = nlohmann::json::array();
            for (const auto& g : p.wood.segs)
                segs.push_back({ g.partId, g.parent, g.attachT, v3(g.a), v3(g.b), g.ra, g.rb, g.t0, g.t1, v3(g.faceA), v3(g.faceB) });
            nlohmann::json notches = nlohmann::json::array();
            for (const auto& n : p.wood.notches) notches.push_back({ n.partId, n.t, n.removedM3, v3(n.side) });
            e["segs"] = segs; e["notches"] = notches; e["rooted"] = p.wood.rooted;
        } else {
            nlohmann::json planes = nlohmann::json::array();
            for (const auto& pl : p.rock.planes) planes.push_back({ pl.x, pl.y, pl.z, pl.w });
            e["planes"] = planes; e["dmg"] = p.rock.damageJ;
        }
        out.push_back(std::move(e));
    }
    return out;
}

bool PropSystem::loadPieces(const nlohmann::json& j, Physics::PhysicsEngine* physics, const Materials::MaterialTable* mats) {
    if (!physics || !mats || !j.is_array()) return false;
    m_pieces.setPhysics(physics);
    m_pieces.setMaterials(mats);
    m_pieces.clear();
    sweepPieceGpu();
    auto v3 = [](const nlohmann::json& a) { return glm::dvec3(a.at(0).get<double>(), a.at(1).get<double>(), a.at(2).get<double>()); };
    for (const auto& e : j) {
        try {
            const Materials::MaterialId mat = mats->find(e.at("m").get<std::string>());
            if (mat == Materials::kNone) continue;   // la tabla ya no tiene ese material: el trozo no se puede rehacer
            PieceSet::Look look;
            look.prototype = findPrototype(e.value("proto", std::string()));
            const auto& sc = e.at("sc");
            look.meshScale = glm::vec3(sc.at(0).get<float>(), sc.at(1).get<float>(), sc.at(2).get<float>());
            const auto& qa = e.at("q");
            const glm::dquat q(qa.at(0).get<double>(), qa.at(1).get<double>(), qa.at(2).get<double>(), qa.at(3).get<double>());
            const glm::dvec3 o = v3(e.at("o")), v = v3(e.at("v")), w = v3(e.at("w"));
            if (e.at("k").get<std::string>() == "wood") {
                Materials::WoodPiece wp;
                wp.rooted = e.value("rooted", false);
                for (const auto& g : e.at("segs")) {
                    Materials::WoodSegment s;
                    s.partId = g.at(0).get<int>(); s.parent = g.at(1).get<int>(); s.attachT = g.at(2).get<double>();
                    s.a = v3(g.at(3)); s.b = v3(g.at(4)); s.ra = g.at(5).get<double>(); s.rb = g.at(6).get<double>();
                    s.t0 = g.at(7).get<double>(); s.t1 = g.at(8).get<double>();
                    if (g.size() > 10) { s.faceA = v3(g.at(9)); s.faceB = v3(g.at(10)); }
                    wp.segs.push_back(s);
                }
                for (const auto& n : e.at("notches"))
                    wp.notches.push_back({ n.at(0).get<int>(), n.at(1).get<double>(), n.at(2).get<double>(),
                                           n.size() > 3 ? v3(n.at(3)) : glm::dvec3(0.0) });
                m_pieces.addWood(wp, mat, o, q, v, w, look);
            } else {
                Materials::ConvexPiece cp;
                for (const auto& pl : e.at("planes"))
                    cp.planes.push_back(glm::dvec4(pl.at(0).get<double>(), pl.at(1).get<double>(), pl.at(2).get<double>(), pl.at(3).get<double>()));
                cp.damageJ = e.value("dmg", 0.0);
                m_pieces.addRock(cp, mat, o, q, v, w, look, e.value("an", false));
            }
        } catch (const std::exception&) {
            // Un trozo mal escrito no tumba la partida: se pierde ese, los demás vuelven.
        }
    }
    return true;
}

PropSystem::Strike PropSystem::strikeAt(const glm::dvec3& center, double radius, const glm::dvec3& dir, double energyJ,
                                        const std::string& tool, uint32_t seed, Materials::MaterialId woodMat,
                                        Materials::MaterialId rockMat, Core::Camera* camera, Planet::PlanetarySystem* planets,
                                        Physics::PhysicsEngine* physics, const Materials::MaterialTable* mats) {
    glm::dvec3 planetC(0.0); double planetR = 0.0;
    if (!planets || !planets->getActivePlanet(planetC, planetR)) return Strike{};
    return strikeAt(center, radius, dir, energyJ, tool, seed, woodMat, rockMat, planetC, planetR, camera, physics, mats);
}

PropSystem::Strike PropSystem::strikeAt(const glm::dvec3& center, double radius, const glm::dvec3& dir, double energyJ,
                                        const std::string& tool, uint32_t seed, Materials::MaterialId woodMat,
                                        Materials::MaterialId rockMat, const glm::dvec3& planetC, double planetR,
                                        Core::Camera* camera, Physics::PhysicsEngine* physics, const Materials::MaterialTable* mats) {
    Strike out;
    if (!physics || !mats || !(planetR > 0.0)) return out;
    m_pieces.setPhysics(physics);
    m_pieces.setMaterials(mats);

    // El prop sembrado más cercano (la misma prueba que la física: distancia a sus cajas).
    auto distToOBB = [](const PropWorldOBB& o, const glm::dvec3& p) {
        const glm::dvec3 d = p - o.center;
        glm::dvec3 l(glm::dot(d, glm::dvec3(o.rot[0])), glm::dot(d, glm::dvec3(o.rot[1])), glm::dot(d, glm::dvec3(o.rot[2])));
        return glm::length(l - glm::clamp(l, -o.halfExtents, o.halfExtents));
    };
    const int protoCount = m_registry.prototypeCount();
    double instD = radius; size_t instIdx = (size_t)-1;
    const auto& insts = m_registry.instances();
    for (size_t ii = 0; ii < insts.size(); ++ii) {
        const auto& io = insts[ii];
        if (io.state != (uint32_t)InstancedObjectState::Alive || io.prototype < 0 || io.prototype >= protoCount) continue;
        const glm::dvec3 wp = planetC + glm::dvec3(io.dir) * (planetR + (double)io.heightM);
        if (glm::length(wp - center) > radius + 12.0 * (double)io.scale) continue;
        const auto& proto = m_registry.prototype(io.prototype);
        const auto parts = propColliderParts(proto.name, proto.meshSeed);
        for (const auto& bx : propWorldColliders(parts, io.dir, io.heightM, io.scale, io.yaw, planetC, planetR, io.breakMask, io.up)) {
            if (!bx.breakable) continue;
            const double d = distToOBB(bx, center);
            if (d < instD) { instD = d; instIdx = ii; }
        }
    }
    glm::dvec3 pt; double pd = radius;
    uint32_t pid = m_pieces.nearest(center, radius, pt, pd);
    if (instIdx != (size_t)-1 && (!pid || instD < pd)) {
        if (!pieceFromInstance(instIdx, planetC, planetR, woodMat, rockMat, camera, physics)) return out;
        pid = m_pieces.nearest(center, radius + 1.0, pt, pd);   // ya es un trozo: su superficie exacta
    }
    if (!pid) return out;
    const Piece* p = m_pieces.find(pid);
    out.wood = p && p->kind == Piece::Kind::Wood;
    const PieceSet::HitOutcome h = m_pieces.hit(pt, dir, energyJ, tool, seed);
    out.hit = h.hit; out.broke = h.broke; out.piece = h.piece; out.created = h.created; out.point = pt; out.removedM3 = h.removedM3;
    return out;
}

void PropSystem::sweepPieceGpu() {
    for (auto it = m_pieceGpu.begin(); it != m_pieceGpu.end();) {
        if (m_pieces.find(it->first)) { ++it; continue; }
        it = m_pieceGpu.erase(it);
    }
}

void PropSystem::drawPieces(RHI::Context* ctx, const DrawFrame& f, const glm::vec3& wind, float time, const glm::dvec3& camD,
                            DrawStats& stats) {
    sweepPieceGpu();
    if (m_pieces.pieces().empty() || !m_instancing || !valid(m_instPSO)) return;
    RHI::Device* dev = RHI::device();
    HARUKA_PROFILE("scene.prop.pieces");
    const glm::vec3 originRel = glm::vec3(m_origin - camD);
    for (const Piece& p : m_pieces.pieces()) {
        if (!p.body || p.prototype < 0 || p.prototype >= m_registry.prototypeCount()) continue;
        const PrototypeGpu* pgp = prototypeGpu(m_registry.prototype(p.prototype));
        const PieceGpu* g = pieceGpu(p);
        if (!pgp || !g || g->indexCount == 0) continue;
        // El marco del trozo en el mundo sale de su CUERPO (la física es la verdad): origen = centro − giro·centroide.
        const glm::dvec3 origin = p.body->position - p.body->orientation * p.centroid;
        const glm::vec3 pos = glm::vec3(origin - m_origin);   // relativo al origen de las instancias, como las demás
        m_instancing->setInstances({ Renderer::InstanceDataFloat::make(pos, glm::quat(p.body->orientation), glm::vec3(1.0f), glm::vec3(1.0f), 0.0f) });
        PropParams pp = makeParams(*pgp, wind, time, originRel, f);
        // Un trozo es RÍGIDO y no está plantado: ni se dobla con lo que pisa ni sus hojas ondean sobre un pie.
        pp.bend = glm::vec4(0.0f);
        ctx->bindPipeline(m_instPSO);
        ctx->bindVertexBuffer(g->vbo, 0);
        ctx->bindIndexBuffer(g->ebo);
        bindPrototypeMaterial(ctx, *pgp);
        // Un UBO de parámetros por TROZO (en Vulkan el draw se ejecuta después: uno compartido leería el último).
        const RHI::BufferHandle ppUbo = paramsUBO(dev, m_registry.prototypeCount() + (int)(&p - m_pieces.pieces().data()));
        if (valid(ppUbo)) { dev->updateBuffer(ppUbo, 0, sizeof(pp), &pp); ctx->bindUniformBuffer(6, ppUbo); }
        m_instancing->render(ctx, g->indexCount, 1);
        stats.renderedTriangles += (int)(g->indexCount / 3);
        ++stats.renderedDrawCalls;
    }
}

// ── sombras ───────────────────────────────────────────────────────────────────────────────────

void PropSystem::drawShadows(RHI::Context* ctx, const glm::mat4& lightSpace, Core::Camera* camera,
                             Planet::PlanetarySystem* planets) {
    if (!ctx || !camera || !m_instancing) return;
    const int protoCount = m_registry.prototypeCount();
    if (protoCount <= 0 || m_registry.instances().empty()) return;
    RHI::Device* dev = RHI::device();
    if (!dev) return;

    // PSO de solo profundidad, con el MISMO layout de instancia que el pase de color.
    if (!valid(m_shadowPSO)) {
        const std::string vs = Renderer::Shader::baseDir() + "shaders/prop_depth_inst.vert";
        const std::string fs = Renderer::Shader::baseDir() + "shaders/depth_only.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath   = vs.c_str();
        pd.fragmentPath = fs.c_str();
        pd.vertexLayout.strides = { (uint32_t)sizeof(PropVertex) };
        pd.vertexLayout.attributes = {
            { 0, (uint32_t)offsetof(PropVertex, pos), RHI::Format::RGB32F, 0 },
            // La parte hace falta TAMBIEN aqui: sin ella una rama arrancada seguiria proyectando.
            { 11, (uint32_t)offsetof(PropVertex, partId), RHI::Format::R32F, 0 },
        };
        Renderer::GPUInstancing::appendInstanceLayout(pd.vertexLayout, 1);
        pd.topology     = RHI::PrimitiveTopology::Triangles;
        pd.depth.test   = true;  pd.depth.write = true;
        pd.blend.enable = false;
        // SIN back-face culling: un tronco de una sola capa dejaria de proyectar por la mitad.
        pd.cull         = RHI::CullMode::None;
        m_shadowPSO = dev->createPipeline(pd);
        HARUKA_LOGI("PropShadow", "pipeline de profundidad instanciada: %s",
                    valid(m_shadowPSO) ? "ok" : "FALLO (los props no proyectan sombra)");
    }
    if (!valid(m_shadowPSO)) return;

    glm::dvec3 planetC(0.0); double planetR = 0.0;
    if (!planets || !planets->getActivePlanet(planetC, planetR)) return;
    const glm::dvec3 camD = glm::dvec3(camera->position);
    if (m_gpu.size() != m_registry.instances().size()) rebuildGpu(planetC, planetR, camera);
    // Ídem del pase principal: el tope adaptativo se actualiza ANTES de cualquier reserva.
    const size_t ringNow = m_registry.instances().size();
    if (ringNow > m_arenaHiRing) { m_arenaHiRing = ringNow; m_instancing->setHardCap(m_arenaHiRing * 2 + 262144); }
    m_instancing->reserve(m_registry.instances().size() * 2 + 65536);
    const glm::vec3 originRel = glm::vec3(m_origin - camD);

    if (!valid(m_shadowUBO))
        m_shadowUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(PropShadowUBO), nullptr, RHI::BufferMemory::Dynamic);
    PropShadowUBO su; su.lightSpace = lightSpace; su.originRel = glm::vec4(originRel, 0.0f);
    dev->updateBuffer(m_shadowUBO, 0, sizeof(su), &su);

    // Caja de sombra ±42 m con margen 1,6×: un prop justo fuera puede proyectar dentro.
    const float kShadowBoxM = 42.0f * 1.6f;
    const float kBox2 = kShadowBoxM * kShadowBoxM;

    ctx->bindPipeline(m_shadowPSO);
    ctx->bindUniformBuffer(0, m_shadowUBO);

    m_shadowBuckets.resize((size_t)protoCount);
    for (auto& b : m_shadowBuckets) b.clear();
    const auto& insts = m_registry.instances();
    const size_t nInstS = insts.size();
    for (uint32_t ii = 0; ii < (uint32_t)nInstS; ++ii) {
        if (ii + 8 < nInstS) {
            HARUKA_PREFETCH(&m_gpu[ii + 8]);
            HARUKA_PREFETCH(&insts[ii + 8]);
        }
        const auto& io = insts[ii];
        if (io.prototype < 0 || io.prototype >= protoCount) continue;
        if (io.state != (uint32_t)InstancedObjectState::Alive) continue;
        const glm::vec3 posF = m_gpu[ii].position + originRel;
        if (glm::dot(posF, posF) > kBox2) continue;      // fuera de la caja de la luz
        m_shadowBuckets[(size_t)io.prototype].push_back(ii);
    }
    for (int pi = 0; pi < protoCount; ++pi) {
        const InstancedPrototype& proto = m_registry.prototype(pi);
        if (proto.name.empty()) continue;
        auto itMesh = m_protoMesh.find(proto.name);
        if (itMesh == m_protoMesh.end()) continue;      // malla aun sin hornear
        const PrototypeGpu& pg = itMesh->second;
        // LAS SOMBRAS USAN UN NIVEL FIJO, el intermedio: solo aporta la silueta y todo esta cerca.
        // El de un modelo de archivo pesa miles de triangulos: ahi, el ultimo.
        const int kShadowLod = pg.indexCount[1] / 3 > 2000 ? 2 : 1;
        const int sl = (pg.indexCount[kShadowLod] > 0 && valid(pg.vbo[kShadowLod])) ? kShadowLod : 0;
        if (pg.indexCount[sl] == 0 || !valid(pg.vbo[sl]) || !valid(pg.ebo[sl])) continue;
        const auto& bucket = m_shadowBuckets[(size_t)pi];
        if (bucket.empty()) continue;
        m_instancing->setInstancesGather(m_gpu.data(), bucket);
        ctx->bindVertexBuffer(pg.vbo[sl], 0);
        ctx->bindIndexBuffer(pg.ebo[sl]);
        m_instancing->render(ctx, pg.indexCount[sl], 1);
    }
    // Los trozos también proyectan, con su malla recortada (la caché es la del pase de color).
    for (const Piece& p : m_pieces.pieces()) {
        if (!p.body) continue;
        const glm::dvec3 origin = p.body->position - p.body->orientation * p.centroid;
        const glm::vec3 posF = glm::vec3(origin - camD);
        if (glm::dot(posF, posF) > kBox2) continue;
        const PieceGpu* g = pieceGpu(p);
        if (!g || g->indexCount == 0) continue;
        m_instancing->setInstances({ Renderer::InstanceDataFloat::make(glm::vec3(origin - m_origin), glm::quat(p.body->orientation),
                                                                       glm::vec3(1.0f), glm::vec3(1.0f), 0.0f) });
        ctx->bindVertexBuffer(g->vbo, 0);
        ctx->bindIndexBuffer(g->ebo);
        m_instancing->render(ctx, g->indexCount, 1);
    }
}

// ── estado y rotura ───────────────────────────────────────────────────────────────────────────

std::vector<PropSystem::StateDelta> PropSystem::serializeState() const {
    std::vector<StateDelta> out;
    out.reserve(m_state.size());
    for (const auto& [seed, st] : m_state) out.push_back(st);
    return out;
}

void PropSystem::restoreState(const std::vector<StateDelta>& deltas) {
    m_state.clear();
    for (const auto& d : deltas) m_state[d.seed] = d;
}

PropSystem::Hit PropSystem::breakAt(const glm::dvec3& center, double radius, Core::Camera* camera,
                                    Planet::PlanetarySystem* planets, Physics::PhysicsEngine* physics) {
    Hit best;
    if (!planets) return best;
    glm::dvec3 planetC(0.0); double planetR = 0.0;
    if (!planets->getActivePlanet(planetC, planetR)) return best;
    const int protoCount = m_registry.prototypeCount();
    if (protoCount == 0) return best;

    // Distancia de un punto a una caja orientada: la misma prueba que hace la fisica, no una
    // esfera envolvente (un tronco es mucho mas alto que ancho).
    auto distToOBB = [](const PropWorldOBB& o, const glm::dvec3& p) {
        const glm::dvec3 d = p - o.center;
        glm::dvec3 l(glm::dot(d, glm::dvec3(o.rot[0])), glm::dot(d, glm::dvec3(o.rot[1])), glm::dot(d, glm::dvec3(o.rot[2])));
        const glm::dvec3 c = glm::clamp(l, -o.halfExtents, o.halfExtents);
        return glm::length(l - c);
    };
    std::vector<std::vector<PropColliderPart>> protoParts((size_t)protoCount);
    for (int pi = 0; pi < protoCount; ++pi)
        protoParts[(size_t)pi] = propColliderParts(m_registry.prototype(pi).name, m_registry.prototype(pi).meshSeed);

    // El punto MAS CERCANO, no el primero que toque: rama y tronco se solapan en la axila.
    double bestD = radius;
    size_t bestIdx = (size_t)-1;
    const auto& insts = m_registry.instances();
    for (size_t ii = 0; ii < insts.size(); ++ii) {
        const auto& io = insts[ii];
        if (io.state != (uint32_t)InstancedObjectState::Alive) continue;
        if (io.prototype < 0 || io.prototype >= protoCount) continue;
        const glm::dvec3 wp = planetC + glm::dvec3(io.dir) * (planetR + (double)io.heightM);
        const double reach = radius + 12.0 * (double)io.scale;   // alto maximo razonable de un prop
        if (glm::length(wp - center) > reach) continue;
        const auto boxes = propWorldColliders(protoParts[(size_t)io.prototype], io.dir, io.heightM,
                                                              io.scale, io.yaw, planetC, planetR, io.breakMask, io.up);
        for (const auto& b : boxes) {
            if (!b.breakable) continue;
            const double d = distToOBB(b, center);
            if (d >= bestD) continue;
            bestD = d; bestIdx = ii;
            best.hit = true; best.seed = io.seed;
            best.prototype = m_registry.prototype(io.prototype).name;
            best.partId = b.partId; best.trunk = (b.partId == 0);
            best.lengthM = b.length; best.rBottomM = b.rBottom; best.rTopM = b.rTop;
            best.pos = b.center;
        }
    }
    if (!best.hit || bestIdx == (size_t)-1) return best;

    // El tronco se lleva el arbol entero; una rama solo pone su bit y el arbol sigue en pie.
    if (best.trunk) {
        m_registry.setStateBySeed(best.seed, InstancedObjectState::Destroyed);
    } else if (best.partId >= 0 && best.partId < 32) {
        m_registry.setBreakBitBySeed(best.seed, (uint32_t)best.partId);
        if (bestIdx < m_gpu.size()) m_gpu[bestIdx].breakMask = (float)m_registry.instances()[bestIdx].breakMask;
    }
    StateDelta& st = m_state[best.seed];
    st.seed = best.seed;
    if (best.trunk) st.state = (uint32_t)InstancedObjectState::Destroyed;
    else if (best.partId >= 0 && best.partId < 32) st.breakMask |= (1u << (uint32_t)best.partId);

    // Un prop DERRIBADO tumba la hierba a su alrededor: lo que cae aplasta donde cae. La hierba es
    // de OTRO sistema: aquí solo se avisa (`onGroundImpact`) y la app lo conecta.
    // Esto cubre arboles, rocas y cumulos al PARTIRSE en el sitio. Solo el derrumbe completo
    // (tronco, caja, cumulo): arrancar una rama no tumba nada al suelo.
    if (best.trunk) {
        const float sc = (bestIdx < insts.size()) ? insts[bestIdx].scale : 1.0f;
        // Un cumulo arrasa su huella; un arbol/roca, ~4 radios del fuste (lo que cae).
        const float r = isClumpProto(best.prototype)
                        ? std::min(35.0f, 13.0f * sc)
                        : std::min(8.0f, std::max(0.6f, (float)best.rBottomM * 4.0f));
        m_planetC = planetC; m_planetR = planetR;
        if (onGroundImpact) onGroundImpact(best.pos, r);
    }

    // Los colliders se rehacen ya: si no, seguirias chocando con la rama que acabas de arrancar.
    refreshColliders(planetC, planetR, camera ? glm::dvec3(camera->position) : glm::dvec3(0.0), physics);
    return best;
}

std::vector<PropSystem::NearPart> PropSystem::partsNear(const glm::dvec3& center, double radius,
                                                        Planet::PlanetarySystem* planets) const {
    std::vector<NearPart> out;
    if (!planets) return out;
    glm::dvec3 planetC(0.0); double planetR = 0.0;
    if (!planets->getActivePlanet(planetC, planetR)) return out;
    const int protoCount = m_registry.prototypeCount();
    if (protoCount == 0) return out;
    std::unordered_map<int, std::vector<PropColliderPart>> protoParts;
    const auto& insts = m_registry.instances();
    for (const auto& io : insts) {
        if (io.state != (uint32_t)InstancedObjectState::Alive) continue;
        if (io.prototype < 0 || io.prototype >= protoCount) continue;
        const glm::dvec3 wp = planetC + glm::dvec3(io.dir) * (planetR + (double)io.heightM);
        if (glm::length(wp - center) > radius + 12.0 * (double)io.scale) continue;
        auto it = protoParts.find(io.prototype);
        if (it == protoParts.end())
            it = protoParts.emplace(io.prototype, propColliderParts(
                     m_registry.prototype(io.prototype).name, m_registry.prototype(io.prototype).meshSeed)).first;
        for (const auto& b : propWorldColliders(it->second, io.dir, io.heightM, io.scale, io.yaw,
                                                                planetC, planetR, io.breakMask, io.up)) {
            if (!b.breakable) continue;
            NearPart np;
            np.seed = io.seed; np.prototype = m_registry.prototype(io.prototype).name;
            np.partId = b.partId; np.trunk = (b.partId == 0); np.box = b;
            out.push_back(std::move(np));
        }
    }
    return out;
}

bool PropSystem::breakPart(uint32_t seed, int partId, bool trunk, const glm::dvec3& pos,
                           const std::string& prototype, double rBottomM, Planet::PlanetarySystem* planets) {
    // Lo MISMO que hace `breakAt` al encontrar la parte, sin buscarla ni rehacer colliders.
    if (trunk) {
        m_registry.setStateBySeed(seed, InstancedObjectState::Destroyed);
    } else if (partId >= 0 && partId < 32) {
        m_registry.setBreakBitBySeed(seed, (uint32_t)partId);
        const auto& insts = m_registry.instances();
        for (size_t i = 0; i < insts.size() && i < m_gpu.size(); ++i)
            if (insts[i].seed == seed) { m_gpu[i].breakMask = (float)insts[i].breakMask; break; }
    } else {
        return false;
    }
    StateDelta& st = m_state[seed];
    st.seed = seed;
    if (trunk) st.state = (uint32_t)InstancedObjectState::Destroyed;
    else       st.breakMask |= (1u << (uint32_t)partId);
    if (trunk && planets) {
        glm::dvec3 pc(0.0); double pr = 0.0;
        if (planets->getActivePlanet(pc, pr)) {
            m_planetC = pc; m_planetR = pr;
            const float r = isClumpProto(prototype) ? 20.0f
                                                                    : std::min(8.0f, std::max(0.6f, (float)rBottomM * 4.0f));
            if (onGroundImpact) onGroundImpact(pos, r);
        }
    }
    return true;
}

void PropSystem::refreshCollidersAround(Core::Camera* camera, Planet::PlanetarySystem* planets,
                                        Physics::PhysicsEngine* physics) {
    glm::dvec3 pc(0.0); double pr = 0.0;
    if (!planets || !planets->getActivePlanet(pc, pr)) return;
    refreshColliders(pc, pr, camera ? glm::dvec3(camera->position) : glm::dvec3(0.0), physics);
}

// ── colliders ─────────────────────────────────────────────────────────────────────────────────

// MALLAS DE COLISION DE LOS PROTOTIPOS: la geometria REAL del prop, partida por parte, registrada
// UNA vez por (prototipo, parte). Cada parte es un cuerpo aparte, y la rota simplemente no se
// coloca. La COPA no genera colision (material 1 = follaje): se filtra por material, no por parte.
const std::vector<int>& PropSystem::meshShapesFor(int protoIdx, Physics::PhysicsEngine* phys) {
    auto it = m_meshShapes.find(protoIdx);
    if (it != m_meshShapes.end()) return it->second;
    std::vector<int>& ids = m_meshShapes[protoIdx];
#ifdef HARUKA_MOD_PHYSICS
    if (!phys || protoIdx < 0 || protoIdx >= m_registry.prototypeCount()) return ids;
    const auto& proto = m_registry.prototype(protoIdx);
    // A DETALLE MAXIMO: la colision no depende del LOD. Un modelo de archivo, con su nivel 1: el mismo tronco y las mismas
    // ramas sin las ramitas, que son miles de triangulos con los que nadie choca.
    const Haruka::Tools::ProcGraph::TreeMeshData tm = bakePrototypeMesh(proto, PropModel::find(proto.name) ? 0.6f : 1.0f);
    if (tm.positions.empty() || tm.indices.empty()) return ids;

    int maxPart = 0;
    for (unsigned char p : tm.partId) maxPart = std::max(maxPart, (int)p);
    const int nParts = tm.partId.empty() ? 1 : (maxPart + 1);
    ids.assign((size_t)nParts, -1);

    std::vector<float> verts; std::vector<uint32_t> idx;
    for (int part = 0; part < nParts; ++part) {
        verts.clear(); idx.clear();
        std::vector<int> remap(tm.positions.size(), -1);
        for (size_t t = 0; t + 2 < tm.indices.size(); t += 3) {
            const unsigned i0 = tm.indices[t], i1 = tm.indices[t + 1], i2 = tm.indices[t + 2];
            if (!tm.partId.empty() && (int)tm.partId[i0] != part) continue;
            if (!tm.materialId.empty() && tm.materialId[i0] != 0) continue;   // solo corteza
            for (unsigned vi : { i0, i1, i2 }) {
                if (remap[vi] < 0) {
                    remap[vi] = (int)(verts.size() / 3);
                    verts.push_back(tm.positions[vi].x); verts.push_back(tm.positions[vi].y); verts.push_back(tm.positions[vi].z);
                }
                idx.push_back((uint32_t)remap[vi]);
            }
        }
        if (idx.size() < 3) continue;
        ids[(size_t)part] = phys->registerPropMesh(verts.data(), verts.size() / 3, idx.data(), idx.size());
        // Copia en CPU para el alambre: los mismos triangulos, en el mismo marco local.
        auto& cpu = m_meshCpu[protoIdx];
        if ((int)cpu.size() <= part) cpu.resize((size_t)part + 1);
        cpu[(size_t)part].clear();
        cpu[(size_t)part].reserve(idx.size());
        for (uint32_t vi : idx) cpu[(size_t)part].push_back(glm::vec3(verts[vi * 3 + 0], verts[vi * 3 + 1], verts[vi * 3 + 2]));
    }
    HARUKA_LOGD("PropCollider", "malla de colision '%s': %d parte(s) registradas", proto.name.c_str(), (int)ids.size());
#else
    (void)phys; (void)protoIdx;
#endif
    return ids;
}

void PropSystem::refreshColliders(const glm::dvec3& planetC, double planetR, const glm::dvec3& camPos,
                                  Physics::PhysicsEngine* phys) {
#ifdef HARUKA_MOD_PHYSICS
    if (!phys) return;
    // ⚠️ RADIO ACOTADO: cada `addPropOBB` sube `m_staticsVersion` y Jolt recrea todos los cuerpos
    // estaticos. El radio tiene que superar la deriva entre refrescos del scatter (30 m) + margen.
    constexpr double kColliderRadiusM = 96.0;
    const double r2 = kColliderRadiusM * kColliderRadiusM;

    const int protoCount = m_registry.prototypeCount();
    std::vector<std::vector<Haruka::World::Props::PropColliderPart>> protoParts((size_t)protoCount);
    for (int pi = 0; pi < protoCount; ++pi) {
        const auto& proto = m_registry.prototype(pi);
        protoParts[(size_t)pi] = Haruka::World::Props::propColliderParts(proto.name, proto.meshSeed);
    }

    const auto t0 = std::chrono::steady_clock::now();
    phys->clearPropOBBs();
    phys->clearPropCones();
    phys->clearPropMeshInstances();
    size_t nProps = 0, nBoxes = 0;
    std::vector<size_t> perProtoProps((size_t)protoCount, 0), perProtoBoxes((size_t)protoCount, 0);
    // `HARUKA_PROP_BOXES=1` vuelve a las primitivas (caja/cono) por si hace falta comparar.
    static const bool s_forcePrims = [] { const char* e = std::getenv("HARUKA_PROP_BOXES"); return e && e[0] == '1'; }();
    for (const auto& io : m_registry.instances()) {
        if (io.state != (uint32_t)InstancedObjectState::Alive) continue;   // tocon: no estorba
        if (io.prototype < 0 || io.prototype >= protoCount) continue;
        const glm::dvec3 wp = planetC + glm::dvec3(io.dir) * (planetR + (double)io.heightM);
        const glm::dvec3 d  = wp - camPos;
        if (glm::dot(d, d) > r2) continue;
        ++nProps;
        const auto boxes = Haruka::World::Props::propWorldColliders(protoParts[(size_t)io.prototype], io.dir, io.heightM,
                                                              io.scale, io.yaw, planetC, planetR, io.breakMask, io.up);
        perProtoProps[(size_t)io.prototype]++;
        for (const auto& b : boxes) {
            // LA MALLA REAL DEL PROP, no primitivas: con caja o cono queda holgura o se atraviesa.
            const std::vector<int>& shapeIds = meshShapesFor(io.prototype, phys);
            const int partIdx = (b.partId >= 0) ? b.partId : 0;
            const int shapeId = (!s_forcePrims && partIdx < (int)shapeIds.size()) ? shapeIds[(size_t)partIdx] : -1;
            if (shapeId >= 0) {
                // La malla esta en el marco local sin escalar y con la base en el origen; la base de
                // rotacion es la MISMA que usa el render (`propInstanceBasis`).
                phys->addPropMeshInstance(shapeId, wp, Haruka::World::Props::propInstanceBasis(io.dir, io.yaw, io.up), (double)io.scale);
            } else if (b.isCone && !s_forcePrims) {
                phys->addPropCone(b.center, b.halfExtents.y, b.rTop, b.rBottom, b.rot);
            } else {
                phys->addPropOBB(b.center, b.halfExtents, b.rot);
            }
            ++nBoxes;
            perProtoBoxes[(size_t)io.prototype]++;
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    static uint32_t s_refreshN = 0;
    ++s_refreshN;
    // Sonda de ESCALA (una vez): el tamaño del collider contra el de la malla dibujada.
    {
        static bool s_once = false;
        if (!s_once) {
            for (const auto& io : m_registry.instances()) {
                if (io.prototype < 0 || io.prototype >= protoCount) continue;
                if (m_registry.prototype(io.prototype).name.find("tree") == std::string::npos) continue;
                const auto& pp = protoParts[(size_t)io.prototype];
                if (pp.empty()) break;
                s_once = true;
                HARUKA_LOGD("PropCollider", "ESCALA: io.scale=%.3f · tronco malla r=%.3f h=%.3f -> collider r=%.3f halfH=%.3f (x%.2f)",
                            io.scale, pp[0].radiusA, pp[0].length, pp[0].radiusA * io.scale, pp[0].half.y * io.scale, io.scale);
                break;
            }
        }
    }
    std::string desglose;
    for (int pi = 0; pi < protoCount; ++pi)
        desglose += " · " + m_registry.prototype(pi).name + "=" + std::to_string(perProtoProps[(size_t)pi]) + "props/" +
                    std::to_string(perProtoBoxes[(size_t)pi]) + "cajas";
    HARUKA_LOGD("PropCollider", "#%u · %zu props -> %zu cajas (%.2f ms)%s", s_refreshN, nProps, nBoxes, ms, desglose.c_str());
#else
    (void)planetC; (void)planetR; (void)camPos; (void)phys;
#endif
}

// ── la cubierta del suelo ─────────────────────────────────────────────────────────────────────

void PropSystem::onLayerTable(const PropLayerTable& table, uint32_t seed) {
    // Los tipos: cada capa de cubierta (`isMassLayer`) por cada uno de sus prototipos (variantes × semillas), que se
    // reparten sus elementos. Se registran aquí, con la semilla de malla de siempre, para que `prototypeGpu` los hornee.
    std::vector<GroundCover::Kind> want;
    std::string sig = std::to_string(seed);
    for (size_t li = 0; li < table.layers.size(); ++li) {
        const PropLayer& L = table.layers[li];
        if (!isMassLayer(L)) continue;
        const std::vector<std::string> names = L.prototypeNames();
        for (size_t v = 0; v < names.size(); ++v) {
            ensurePrototype(names[v]);
            GroundCover::Kind k;
            k.layer = L; k.layerIndex = (int)li; k.variant = (uint32_t)v; k.variants = (uint32_t)names.size();
            want.push_back(std::move(k));
            sig += "|" + names[v];
        }
        // La firma lleva la capa entera: cambiar una banda en el editor re-crea los tipos.
        PropLayerTable one; one.layers.push_back(L);
        sig += one.toJSON().dump();
    }
    for (const PropLayer& L : table.layers) if (!isMassLayer(L)) { PropLayerTable one; one.layers.push_back(L); sig += one.toJSON().dump(); }
    if (sig == m_coverSig) return;
    m_coverSig = sig; m_coverSeed = seed;
    m_coverWant = std::move(want);
    m_farLayers = table.layers;
    m_coverDirty = true;
}

// LO SÓLIDO CERCANO, para la siembra en GPU. Se rehace cuando cambia el mundo o la cámara se aleja del ancla; mientras, vale el
// anterior: lleva su propia ancla.
void PropSystem::syncSolids(const glm::dvec3& cam, const glm::dvec3& up, double reachM, GroundCover::Frame& cf) {
    if (!m_solids) return;
    const std::shared_ptr<const SolidFootprints::Snapshot> s = m_solids->snapshot();
    constexpr double kStepM = 32.0;
    const double half = std::clamp(std::exp2(std::ceil(std::log2(std::max(reachM + kStepM + 8.0, 1.0)))), 128.0, 1024.0);
    const bool busy = m_solidsJob.valid() && m_solidsJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    if (!busy && s->version != 0 && (s->version != m_solidsVersion || half > m_solidsHalfM || glm::length(cam - m_solidsAnchor) > kStepM)) {
        if (!m_solidsRes) m_solidsRes = Renderer::resources().create("solids", false);
        m_solidsVersion = s->version; m_solidsHalfM = half; m_solidsAnchor = cam;
        m_solidsJob = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [s, cam, up, half, id = m_solidsRes] {
            auto pack = std::make_shared<SolidsPack>();
            pack->anchor = cam;
            SolidFootprints::packGpu(*s, cam, up, half, pack->words);
            Renderer::resources().publish<SolidsPack>(id, pack, [](const void* cpu) {
                const SolidsPack& p = *static_cast<const SolidsPack*>(cpu);
                Renderer::GpuSet set;
                if (RHI::Device* dev = RHI::device())
                    set.buffers = { dev->createBuffer(RHI::BufferUsage::Storage, p.words.size() * 4u, p.words.data(), RHI::BufferMemory::Static) };
                set.meta = std::make_shared<const glm::dvec3>(p.anchor);
                return set;
            });
        });
    }
    if (const Renderer::GpuSet* g = m_solidsRes ? Renderer::resources().gpu(m_solidsRes) : nullptr; g && !g->buffers.empty() && g->meta) {
        cf.solids = g->buffers[0];
        cf.solidsAnchor = *g->metaAs<glm::dvec3>();
    }
}

void PropSystem::prepareCover(RHI::Context* ctx, const CoverFrame& f) {
    static const bool s_on = [] { const char* e = std::getenv("HARUKA_COVER"); return !(e && e[0] == '0'); }();
    if (!s_on || propsDisabled() || !m_enabled || !ctx || !f.camera || !f.planets) return;
    const Planet::TerrestrialPlanet* planet = f.planets->activeTerrestrial();
    RHI::Device* dev = RHI::device();
    if (!planet || !dev) return;
    if (!m_coverTried) {
        m_coverTried = true;
        GroundCover::Config cc;
        if (const char* e = std::getenv("HARUKA_COVER_DENSITY")) cc.elemPerM2 = std::clamp((float)std::atof(e), 0.5f, 400.0f);
        m_cover.init(dev, cc);
    }
    if (!m_cover.ready()) return;
    if (m_coverDirty) {
        m_coverDirty = false;
        m_coverProtoNames.clear();
        for (const GroundCover::Kind& k : m_coverWant) m_coverProtoNames.push_back(k.layer.prototypeNames()[k.variant]);
        m_cover.setKinds(m_coverWant, m_coverSeed);
        measureFarLook();
    }
    HARUKA_PROFILE("props.cubierta");
    m_coverClock += std::max(f.dt, 0.0f);
    m_coverMovedM += glm::length(glm::dvec3(f.camera->position) - m_coverCam); m_coverCam = f.camera->position;

    const glm::dvec3 cam(f.camera->position);
    const glm::dvec3 up = glm::normalize(cam - planet->config().position);
    PxLod px; px.focalPx = (float)f.view.focalPx();
    px.widthM = m_cover.config().widthM; px.thrPx = m_cover.thrPx(); px.tallM = m_cover.config().tallM;
    Planet::GroundView gv;
    const bool ground = planet->groundView(cam, (double)pxReachM(px) + 8.0, gv);
    // LA CUBIERTA DE LEJOS: la misma regla y la misma ley de píxeles que esta siembra, para que el terreno pinte justo lo
    // que las instancias dejan de cubrir. Se da aunque no se siembre (desde el aire se ve el prado de lejos igual).
    {
        Terrain::FarCoverUBO& fc = m_farCover;
        fc = Terrain::FarCoverUBO{};
        fc.px = glm::vec4(px.focalPx, px.widthM, px.thrPx, px.tallM);
        int n = 0;
        std::string map;
        for (const FarLook& fl : m_farLook) {
            if (n >= Terrain::FarCoverUBO::kMaxKinds) break;
            const PropLayer& L = m_farLayers[(size_t)fl.layer];
            const CoverLayerGpu g = makeCoverLayer(L, m_coverSeed, fl.layer);
            Terrain::FarCoverKind& e = fc.kinds[n];
            if (!L.densityMap.empty()) {
                if (map.empty()) map = L.densityMap;
                if (map != L.densityMap) continue;   // un solo mapa a la vez: avisado al medir
                e.law.y = 1.0f; e.law.z = L.mapForcesBiome ? 1.0f : 0.0f;
            }
            e.bandA = g.bandA; e.bandB = g.bandB; e.bandC = g.bandC; e.ids = g.ids; e.ids.x &= fl.biomes; e.look = fl.look; e.mat = fl.mat;
            // Lo del LECHO (aguanta cualquier hondura) no se pinta de lejos: lo tapa el agua.
            if (fl.ranked && L.waterMaxM >= PropLayer::kAnyWaterM) e.ids.w = glm::floatBitsToUint(-PropLayer::kWetShoreM);
            e.law.x = fl.ranked ? 1.0f : 0.0f;
            e.law.w = fl.ranked ? 0.0f : m_cover.config().elemPerM2;
            e.dens = glm::vec4(L.density * fl.share, L.buryM, 1.0f / fl.share, fl.ranked && L.claimRadius > 0.0f ? 1.0f : 0.0f);
            ++n;
        }
        fc.rank = m_farRank;
        {
            using Planet::Biome;
            for (int b = 0; b < (int)Biome::COUNT; ++b) if (Planet::biomeAcceptsForestMap((Biome)b)) fc.forest.x |= 1u << b;
            fc.forest.y = 1u << (int)Planet::forestBiomeForTemp(0.0f);
            fc.forest.z = 1u << (int)Planet::forestBiomeForTemp(15.0f);
            fc.forest.w = 1u << (int)Planet::forestBiomeForTemp(30.0f);
        }
        fc.misc = glm::vec4((float)planet->radius(), ground ? gv.seaLevelM : 0.0f, (float)n, n > 0 ? 1.0f : 0.0f);
        if (Planet::TerrestrialPlanet* tpm = f.planets->activeTerrestrialMut()) tpm->setFarCover(n > 0 ? &m_farCover : nullptr, map);
    }
    if (!ground || m_cover.kindCount() == 0) return;   // bajo el agua o en el aire: nada que sembrar

    GroundCover::Frame cf;
    cf.view = f.view;
    cf.groundM = planet->sampleHeight(up);
    cf.ground = &gv;
    cf.now = m_coverClock;
    syncSolids(cam, up, (double)pxReachM(px), cf);
    m_cover.dispatch(ctx, cf, [&](size_t i, int lod) -> uint32_t {
        const int pi = i < m_coverProtoNames.size() ? findPrototype(m_coverProtoNames[i]) : -1;
        const PrototypeGpu* pg = pi >= 0 ? prototypeGpu(m_registry.prototype(pi)) : nullptr;
        return pg ? pg->indexCount[lod] : 0u;
    });
}

// EL ASPECTO DE LEJOS de cada capa de la cubierta, MEDIDO de su malla (no a ojo): el color medio de sus vértices
// pesado por superficie, y cuánta hoja hay por m² de suelo a densidad 1 = candidatos/m² × superficie de UNA cara de
// la mata (las briznas llevan las dos) × escala² (la de la cubierta por la media de la capa). Las variantes de una
// capa se reparten los candidatos: se promedian.
void PropSystem::measureFarLook() {
    m_farLook.clear();
    struct Acc { glm::dvec4 look{0.0}, mat{0.0}; int n = 0; };
    std::map<int, Acc> acc;
    for (size_t i = 0; i < m_cover.kindCount() && i < m_coverProtoNames.size(); ++i) {
        const GroundCover::Kind& k = m_cover.kind(i);
        const int pi = findPrototype(m_coverProtoNames[i]);
        if (pi < 0) continue;
        const PropLook lk = measurePropLook(bakePrototypeMesh(m_registry.prototype(pi), 1.0f));
        if (lk.area <= 0.0f) continue;
        const PrototypeGpu* pg = prototypeGpu(m_registry.prototype(pi));   // el material con que se dibuja la mata
        const PropMeanMaterial mm = pg ? pg->mean : PropMeanMaterial{};
        const double s = (double)m_cover.config().baseScale * 0.5 * ((double)k.layer.scaleMin + (double)k.layer.scaleMax);
        const double leaf = (double)m_cover.config().elemPerM2 * (0.5 * lk.area) * s * s;
        auto& e = acc[k.layerIndex];
        e.look += glm::dvec4(glm::dvec3(lk.color * mm.albedo), leaf); e.n += 1;
        e.mat += glm::dvec4(lk.ny, mm.metallic, mm.roughness, mm.ao);
    }
    // ÁRBOLES, ARBUSTOS, ROCAS…: por capa y variante (cada una con sus biomas). Lo que tapa uno es su SILUETA, y la ley del
    // manto pide hoja por m² e inclinación: se dan las que proyectan justo esa silueta desde arriba y de lado.
    const double cellM2 = [&] {
        const PropNestedLod nl = propNestedLod(PropPixelLod{ 1.0f }, std::max(m_planetR, 1.0), 12.0f);
        return 4.0 * 3.14159265358979 * m_planetR * m_planetR / 6.0 / std::exp2(2.0 * nl.lFine);
    }();
    std::string map0;
    for (size_t li = 0; li < m_farLayers.size() && m_planetR > 0.0; ++li) {
        const PropLayer& L = m_farLayers[li];
        if (isMassLayer(L) || L.mesh.empty() || !L.zones.empty()) continue;
        if (!L.densityMap.empty()) {
            if (map0.empty()) map0 = L.densityMap;
            if (map0 != L.densityMap) HARUKA_LOGW("PropSystem", "capa '%s': el terreno solo pinta de lejos con UN mapa de densidad (%s)", L.name.c_str(), map0.c_str());
        }
        std::vector<PropVariant> vars = L.variants;
        if (vars.empty()) { PropVariant v; v.mesh = L.mesh; v.seeds = L.seeds; vars.push_back(v); }
        for (const PropVariant& v : vars) {
            if (v.mesh.empty() || v.weight <= 0.0f) continue;
            FarLook fl; fl.layer = (int)li; fl.ranked = true; fl.biomes = 0u;
            double share = 0.0; int nb = 0;
            for (int b = 0; b < (int)Planet::Biome::COUNT; ++b) {
                const std::string key = Planet::biomeKey((Planet::Biome)b);
                if (!v.allowed({}, {}, key)) continue;
                double sum = 0.0;
                for (const PropVariant& o : vars) if (!o.mesh.empty() && o.weight > 0.0f && o.allowed({}, {}, key)) sum += o.weight;
                fl.biomes |= 1u << b; share += v.weight / sum; ++nb;
            }
            if (nb == 0) continue;
            fl.share = (float)(share / nb);
            const int seeds = std::max(1, v.seeds), nm = std::min(seeds, 2);   // dos mallas bastan: son la misma especie
            const double s2 = ((double)L.scaleMin * L.scaleMin + (double)L.scaleMin * L.scaleMax + (double)L.scaleMax * L.scaleMax) / 3.0;
            double top = 0.0, side = 0.0; glm::dvec3 col(0.0), mt(0.0); int got = 0;
            for (int k = 0; k < nm; ++k) {
                const int pi = findPrototype(propProtoName(v.mesh, k, seeds));
                if (pi < 0) continue;
                const Tools::ProcGraph::TreeMeshData mesh = bakePrototypeMesh(m_registry.prototype(pi), 1.0f);
                const PropLook lk = measurePropLook(mesh);
                if (lk.area <= 0.0f) continue;
                const PropSilhouette si = measurePropSilhouette(mesh);
                const PrototypeGpu* pg = prototypeGpu(m_registry.prototype(pi));
                const PropMeanMaterial mm = pg ? pg->mean : PropMeanMaterial{};
                top += si.top; side += si.side; col += glm::dvec3(lk.color * mm.albedo); mt += glm::dvec3(mm.metallic, mm.roughness, mm.ao); ++got;
            }
            if (got == 0) continue;
            const double per = s2 * std::max(1, L.perCell) / cellM2 / got;
            const double a = side * per / 0.6366198, c = top * per, leaf = std::sqrt(a * a + c * c);
            fl.look = glm::vec4(glm::vec3(col / (double)got), (float)leaf);
            fl.mat  = glm::vec4((float)(c / std::max(leaf, 1e-9)), glm::vec3(mt / (double)got));
            m_farLook.push_back(fl);
            HARUKA_LOGI("PropSystem", "de lejos: capa '%s' · %s · silueta %.1f m² arriba, %.1f de lado · parte %.2f · color (%.2f, %.2f, %.2f)",
                        L.name.c_str(), v.mesh.c_str(), top / got, side / got, fl.share, fl.look.r, fl.look.g, fl.look.b);
        }
    }
    // Lo más alto primero (el terreno las apila en este orden): árboles, y la hierba al final.
    for (const auto& [li, e] : acc) { FarLook fl; fl.layer = li; fl.look = glm::vec4(e.look / (double)e.n); fl.mat = glm::vec4(e.mat / (double)e.n); m_farLook.push_back(fl); }
    if (m_farLook.size() > (size_t)Terrain::FarCoverUBO::kMaxKinds)
        HARUKA_LOGW("PropSystem", "%zu tipos de lejos y el terreno pinta %d: los últimos no se pintan", m_farLook.size(), Terrain::FarCoverUBO::kMaxKinds);
    for (const FarLook& fl : m_farLook)
        if (!fl.ranked) HARUKA_LOGI("PropSystem", "cubierta de lejos: capa %d · color (%.2f, %.2f, %.2f) · %.2f m² de hoja por m² a densidad 1",
                    fl.layer, fl.look.r, fl.look.g, fl.look.b, fl.look.w);
}

void PropSystem::drawCover(RHI::Context* ctx, const DrawFrame& f, DrawStats& stats) {
    if (!m_cover.ready() || m_cover.kindCount() == 0) return;
    RHI::Device* dev = RHI::device();
    if (!dev) return;
    // El lazo de detalle: lo que costó la cubierta entera (compute + dibujo) el último frame medido.
    {
        double ms = 0.0;
        for (const auto& s : dev->gpuScopes())
            if (s.name == "ground.cover" || s.name == "scene.ground.cover") ms += s.ms;
        m_cover.feedGpuMs(ms, m_coverClock, m_coverMovedM);
        m_coverMovedM = 0.0;
    }
    bool any = false;
    for (size_t i = 0; i < m_cover.kindCount(); ++i) any = any || m_cover.hasWork(i);
    if (!any) return;
    HARUKA_PROFILE("scene.ground.cover"); HARUKA_GPU_SCOPE("scene.ground.cover");
    if (!valid(m_coverPSO)) {
        const std::string vs = Renderer::Shader::baseDir() + "shaders/prop_inst.vert";
        const std::string fs = Renderer::Shader::baseDir() + "shaders/prop_inst.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath   = vs.c_str();
        pd.fragmentPath = fs.c_str();
        appendPropVertexLayout(pd.vertexLayout, /*withPart*/true);          // binding 0 = prototipo
        Renderer::GPUInstancing::appendInstanceLayout(pd.vertexLayout, 1);  // binding 1 = lo que escribió el compute
        pd.topology     = RHI::PrimitiveTopology::Triangles;
        pd.depth.test   = true;  pd.depth.write = true;
        pd.blend.enable = false;
        pd.cull         = RHI::CullMode::Back;
        m_coverPSO = dev->createPipeline(pd);
        pd.blend.enable = true; pd.blend.mode = RHI::BlendMode::Alpha;
        m_coverFadePSO = dev->createPipeline(pd);
        if (!valid(m_coverPSO) || !valid(m_coverFadePSO)) { HARUKA_LOGE("PropSystem", "no se pudo crear el pipeline de la cubierta"); return; }
    }
    uint64_t drawn = 0;
    // Dos vueltas: lo opaco (niveles 0 y 1) de todos los tipos y, encima, el último nivel con mezcla.
    for (int turn = 0; turn < 2; ++turn) {
    ctx->bindPipeline(turn == 0 ? m_coverPSO : m_coverFadePSO);
    ctx->bindUniformBuffer(0, f.perFrameUBO);
    for (size_t i = 0; i < m_cover.kindCount(); ++i) {
        if (!m_cover.hasWork(i) || i >= m_coverProtoNames.size()) continue;
        const int pi = findPrototype(m_coverProtoNames[i]);
        const PrototypeGpu* pg = pi >= 0 ? prototypeGpu(m_registry.prototype(pi)) : nullptr;
        if (!pg) continue;
        // Las instancias van relativas a la cámara de ESTE frame (el compute corrió en `prepareCover`).
        const RHI::BufferHandle ubo = paramsUBO(dev, pi);
        if (turn == 0 && valid(ubo)) {
            const PropParams pp = makeParams(*pg, frameWind(f), frameTime(), glm::vec3(0.0f), f);
            dev->updateBuffer(ubo, 0, sizeof(pp), &pp);
        }
        if (valid(ubo)) ctx->bindUniformBuffer(6, ubo);
        bindPrototypeMaterial(ctx, *pg);
        // Un dibujo por NIVEL DE MALLA (como el resto de los props): su malla, su trozo de instancias y su comando.
        for (int lod = turn == 0 ? 0 : GroundCover::kLods - 1; lod < (turn == 0 ? GroundCover::kLods - 1 : GroundCover::kLods); ++lod) {
            if (!valid(pg->vbo[lod]) || pg->indexCount[lod] == 0) continue;
            ctx->bindVertexBuffer(pg->vbo[lod], 0);
            ctx->bindVertexBuffer(m_cover.instances(i), 1, m_cover.instanceOffset(lod));
            ctx->bindIndexBuffer(pg->ebo[lod]);
            ctx->drawIndexedIndirect(m_cover.command(i), 1, 20u, GroundCover::commandOffset(lod));
            ++stats.renderedDrawCalls;
            const uint64_t n = m_cover.lastCount(i, lod);   // lectura atrasada: solo para las cifras
            drawn += n;
            stats.renderedVertices  += (int)std::min<uint64_t>((uint64_t)pg->vertexCount[lod] * n, 0x7fffffff);
            stats.renderedTriangles += (int)std::min<uint64_t>((uint64_t)pg->indexCount[lod] / 3u * n, 0x7fffffff);
        }
    }
    }
    if (valid(f.scenePSO)) ctx->bindPipeline(f.scenePSO);

    static double s_lastLog = -1e9;
    if (f.diagClock - s_lastLog > 2.0) {
        s_lastLog = f.diagClock;
        HARUKA_LOGDIAG("PropSystem", "cubierta: %.2f ms GPU · detalle %.2f (%.2f px) · alcance %.0f m · %u grupos · %llu hilos · %llu instancias en %zu tipos",
                       m_cover.gpuMs(), m_cover.detail(), m_cover.thrPx(), m_cover.reachM(), m_cover.lastGroups(),
                       (unsigned long long)m_cover.lastThreads(), (unsigned long long)drawn, m_cover.kindCount());
    }
}

} // namespace Haruka::World::Props
