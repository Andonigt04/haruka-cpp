/**
 * @file ApplicationRender.cpp
 * @brief Application — el frame.
 *
 * Todo lo que ocurre entre dos `SwapBuffers`: construir la cola de render, los
 * pases de sombra en cascada, el G-buffer, la iluminación diferida, el terreno,
 * las islas, los props, el agua, las nubes volumétricas, el post-proceso y el
 * temporizador de GPU. El ciclo de vida está en `Application.cpp` y las cachés de
 * assets en `ApplicationAssets.cpp`.
 *
 * `renderFrameContent()` es la función más grande del motor. No se lee de arriba
 * abajo: su árbol de ejecución (@ref guia_docs) enseña los pases como una
 * lista plegable, y el nivel *Pasos grandes* deja a la vista las condiciones que
 * activan cada uno.
 *
 * La cola de render solo se reconstruye cuando la escena ha cambiado
 * (`m_renderQueueDirty`); el resto de frames se reutiliza tal cual.
 */
// glm/gtx/* (usado por glm::rotation del pase de props) exige la macro en GLM moderno.
#define GLM_ENABLE_EXPERIMENTAL

#include <chrono>
#include <cmath>
#include <cstdlib>   // getenv: HARUKA_COLLISION_WIRE
#include "Application.h"
#include "Haruka/Renderer/ParticleSystem.h"
#include "Haruka/Core/Modules.h"
#include "Haruka/World/Water/WaterFill.h"   // WATER_FILL_DRY: el centinela del mapa de lagos
#include "ApplicationInternal.h"
#include "Haruka/RHI/RHIContext.h"   // ruta PSO: comandos de dibujo del frame (bloom migrado)

#include <algorithm>
#include "Haruka/World/Props/PlantBend.h"   // quién pisa el suelo y con cuánto peso

#include "Haruka/Core/Logger.h"
#include "Haruka/Core/ProgressHook.h"

#include <SDL3/SDL.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>   // glm::mat4_cast (orientar el prototipo al suelo, pase de props)
#include <glm/gtx/quaternion.hpp>   // glm::rotation (eje→cuaternión: up del prototipo → dir radial)

#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/Renderer/SkyLight.h"
#include "Haruka/World/Terrain/TerrainLOD.h"   // TERRAIN_COLLIDE_UNIFORM_M (radio del alambre de colision)
#include "Haruka/Core/Components/MeshRendererComponent.h"
#include "Haruka/Core/Components/MaterialComponent.h"
#include "Haruka/Renderer/Model.h"
#include "Haruka/Renderer/SimpleMesh.h"
#include "Haruka/Renderer/FallbackTexture.h"
#include "Haruka/Renderer/SceneUBO.h"        // PerFrameUBOData / PerObjectUBOData / MaterialTexBit
#include "Haruka/Tools/ObjectTypes.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/RHI/RHIGPUScope.h"   // HARUKA_GPU_SCOPE: el gemelo de HARUKA_PROFILE para la GPU
#include "Haruka/Settings/SettingsManager.h"
#include "Haruka/IO/ImageWriter.h"
#include "Haruka/Core/AssetPaths.h"
#include "Haruka/World/Props/PropScatter.h"   // scatterPropsNear + IPropSphereField (scatter GLOBAL de props)
#include "Haruka/World/Props/PropCollider.h"  // colliders por PARTE derivados del esqueleto del árbol
#include "Haruka/Tools/ProcGraph/TreeMesh.h"
#include "Haruka/Tools/ProcGraph/PropMesh.h"
#include "Haruka/Tools/ProcGraph/TreeTextures.h"   // TreeCombineRGBNode (bake de material per-pixel de props)
#include "Haruka/Tools/ProcGraph/ProcTexture.h"    // evaluateToRGBA / evaluateToNormalMap / createRHIFromRGBA

#include "Haruka/UI/WorldPanels.h"   // paneles interactivos en el mundo (mesas, máquinas)
#include <vector>
#include <string>
#include <unordered_map>
#include <utility>
#include <ctime>
#include <cstdio>
#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Renderer/ResourceStore.h"
#include <cstring>
#include <iostream>
#include "Haruka/Core/Platform.h"   // last: <windows.h> on Windows

namespace Haruka {
 namespace Core {

using AppInternal::g_sceneRenderQueue;

// (PerFrameUBOData / PerObjectUBOData / MaterialTexBit viven en Renderer/SceneUBO.h.)
using Haruka::Renderer::PerFrameUBOData;
using Haruka::Renderer::PerObjectUBOData;
using Haruka::Renderer::kTexAlbedo; using Haruka::Renderer::kTexNormal; using Haruka::Renderer::kTexMetallic;
using Haruka::Renderer::kTexRoughness; using Haruka::Renderer::kTexAO;
namespace {
// (BloomParams/PresentParams viven en Renderer/PostPass.cpp.)



// (ConstParams / ConstInstGroup y el material de grupo viven en Renderer/ScenePass.cpp.)

// UBO del pase de LLUVIA (binding 5). x=tiempo · y=lluvia[0,1] · z=aspecto · w=inclinación(viento).
struct RainParams { glm::vec4 p; };
static_assert(sizeof(RainParams) == 16, "RainParams std140 size mismatch");

// (SkyParams vive en Renderer/SkyPass.cpp.)

// (El UBO, las constantes y los mandos del pase de nubes viven en Renderer/CloudPass.cpp.)
} // namespace

void Application::buildRenderQueue() {
    HARUKA_PROFILE("buildRenderQueue");

    if (!_currentScene) { g_sceneRenderQueue.clear(); return; }

    // Cache the STATIC scene classification (kind/lod per object), which only
    // changes when the object set changes — not every frame. The expensive part
    // is the per-object string lowercasing + substring matching; transforms are
    // read live from the shared_ptr at draw time, so movement still updates.
    const auto& objects = _currentScene->getAllObjects();
    if (m_renderQueueDirty || objects.size() != m_renderQueueObjCount) {
        Scene::syncSceneRenderQueue(objects, g_sceneRenderQueue, m_renderQueue);
        m_renderQueueObjCount = objects.size();
        m_renderQueueDirty    = false;
    } else {
        // Quita solo lo que se añadió el frame anterior (fantasmas de red). Sin copias ni realloc.
        g_sceneRenderQueue.resize(m_renderQueue.staticCount);
    }

#ifdef HARUKA_NETWORK
    m_ghostObjects.clear();
    for (const auto& ghost : m_dgs.pollGhosts()) {
        // Ground dug on the other side of a zone border.
        const int32_t ghostChunk[3] = { ghost.chunkX, ghost.chunkY, ghost.chunkZ };
        if (m_digSync.receive(ghostChunk, ghost.data, std::min<size_t>(ghost.dataSize, sizeof(ghost.data)))) continue;
        Haruka::Core::Scene::SceneObject obj;
        obj.name = "ghost_" + std::to_string(ghost.uuid);
        obj.type = "Character";
        obj.position = Haruka::Tools::WorldPos(
            ghost.chunkX * Haruka::Tools::Units::KM + ghost.pos[0],
            ghost.chunkY * Haruka::Tools::Units::KM + ghost.pos[1],
            ghost.chunkZ * Haruka::Tools::Units::KM + ghost.pos[2]
        );
        m_ghostObjects.push_back(std::move(obj));
    }
    for (const auto& obj : m_ghostObjects) {
        g_sceneRenderQueue.push_back({ &obj, Scene::RenderKind::Primitive, Tools::PrimitiveType::CHARACTER });
    }
#endif

    _iTotalDrawCalls = static_cast<int>(g_sceneRenderQueue.size());
    _iRenderedDrawCalls = _iTotalDrawCalls;
}


// Lo que los pases del frame comparten (ver `renderFrameContent`: la lista).
struct RenderFrame {
    uint32_t width = 0, height = 0;          ///< del target de escena (ventana, o viewport del editor)
    int      renderW = 0, renderH = 0;       ///< con la escala de render (= width/height sin post)
    RHI::RenderPassHandle sceneTargetPass{}; ///< invalido = backbuffer
    glm::vec3 skyColor{0.0f};
    bool      sceneOk = false;               ///< hay escena y camara
    float     aspect  = 1.0f;
    RHI::Context*  sceneCtx = nullptr;       ///< el contexto del pase de escena
    PerFrameUBOData frameData{};
    // TOTAL = geometria que el frame podia dibujar ANTES de culling; RENDERED = lo que entro.
    int renderedDrawCalls = 0, renderedVertices = 0, renderedTriangles = 0;
    int totalDrawCalls = 0,    totalVertices = 0,    totalTriangles = 0;
};

namespace {
/// Presupuesto de subidas CPU->GPU por frame, común a todos los recursos. El vox tenía 5 ms para
/// remallar Y subir; el remallado sigue con su presupuesto y esto acota solo la subida.
constexpr double kUploadBudgetMs = 4.0;
}

void Application::renderFrameContent() {
    HARUKA_PROFILE("renderFrameContent");
    AppInternal::beginModelUploadFrame();
    // LOS ANILLOS DE INSTANCIAS EMPIEZAN DE CERO CADA FRAME *AQUÍ*, no en `renderFrame()`: el bucle
    // del juego (`Application::run`) llama a `renderFrameContent()` directo y a `renderFrame()` nunca
    // (es la ruta del editor). Hubo el mismo bug con `EntitySync`: el ring de props/scene se
    // acumulaba, el arena de instancias se llenaba y `upload` cortaba todo lote posterior → en
    // pantalla no salía ni un prop, con el log lleno de `tope duro`.
#ifdef HARUKA_NETWORK
    if (m_debugClient) { renderDebugClientFrame(); return; }   // --debug-client: solo líneas
#endif
    m_scene.beginFrame();
    m_props.beginFrame();
    // SERVICIOS CENTRALES, al empezar el frame: lo que los trabajos de fondo dejaron para el hilo
    // principal, y la GPU que ya no está en ningún frame en vuelo.
    Haruka::Core::Jobs::jobs().drainMain();
    syncSceneIncludes();   // el editor entra por aquí: lo que los ficheros incluidos traen del pool
    Haruka::Renderer::resources().beginFrame();
    // LA LISTA DE PASES. Cada uno es una funcion con SU trozo del frame (`RenderFrame` lleva lo que
    // comparten: tamaño, target, contexto de escena, UBO por frame, contadores). El orden es el que
    // era; los `// ⚠️` de cada pase explican por que no puede moverse.
    RenderFrame f;
    frameBegin(f);            // tamaño, post, mecanica celeste, near, scatter de props, clear
    passCompute(f);           // compute del terreno: ANTES de abrir ningun render pass (Vulkan)
    passSky(f);               // fondo: cielo + clima + sol + aire del frame
    passSceneSetup(f);        // UBO por frame, luces, fisica, tonemapping, diagnostico de emisores
    passSceneObjects(f);      // objetos de la escena + piezas de construccion instanciadas
    passProps(f);             // props del mundo (modulo) y cierre del pase de escena
    passPlanetUpdate(f);      // LOD/stream del planeta + reloj del cluster
    // Subidas pendientes del almacén CPU<->GPU, con UN presupuesto para todos. Va AQUÍ: después de
    // los updates que publican (el vox remalla dentro de `passPlanetUpdate`) y antes de los pases
    // que dibujan, así una malla publicada este frame se ve en este frame, como antes.
    { HARUKA_PROFILE("resources.upload"); Haruka::Renderer::resources().processUploads(kUploadBudgetMs); }
    // LOS PANELES DEL MUNDO pintan SU textura aquí: el pase de escena ya se cerró (passProps) y el del
    // planeta aún no se abrió, y en Vulkan no se abre un render pass dentro de otro (UI/WorldPanels.h).
    if (f.sceneOk && _camera) { HARUKA_PROFILE("worldPanels.paint");
        UI::WorldPanels::get().renderTargets(glm::dvec3(_camera->position), deltaTime); }
    passShadows(f);           // mapa de sombras del sol + mascara cenital + suelo mojado
    passPlanet(f);            // terreno + agua + alambre de colision + stats del terreno
    _iRenderedDrawCalls = f.renderedDrawCalls; _iRenderedVertices = f.renderedVertices; _iRenderedTriangles = f.renderedTriangles;
    // Sin escena: el total es la cola (lo que HABIA que dibujar), como antes.
    _iTotalDrawCalls    = f.sceneOk ? f.totalDrawCalls : (int)g_sceneRenderQueue.size();
    _iTotalVertices     = f.totalVertices;      _iTotalTriangles    = f.totalTriangles;
    passGameWorld(f);         // hook del juego (onRenderWorld)
    passPrecipitation(f);     // lluvia/nieve como geometria, con el depth de la escena aun atado
    passLightning(f);         // los rayos (canal en partículas aditivas, trueno) y las partículas genéricas
    passFluid(f);             // el líquido (mar, lagos, lluvia: `LiquidSea`)
    passClouds(f);            // nubes volumetricas (modulo): despues de toda la geometria
    // LA VISTA BAJO EL AGUA (21-11): con el ojo por debajo de la cota del agua de ahí (la que se nada: el líquido fino donde manda,
    // el mar del planeta fuera), el post-proceso funde lo que se ve hacia el color del agua desde dentro con la distancia
    // (`PostPass::setMedium`): el agua absorbe 0,055 por metro (la misma que la superficie vista desde abajo, `lib/ocean_shade.glsl`) y
    // su color es el del agua iluminada por el Sol y el cielo de ahora, menos lo que se come la columna sobre el ojo.
    {
        bool under = false; float col[3] = { 0, 0, 0 };
        glm::dvec3 pc; double R = 0.0;
        if (_camera && _planetarySystem && _planetarySystem->getActivePlanet(pc, R) && R > 0.0) {
            const glm::dvec3 cam(_camera->position);
            const double camY = glm::length(cam - pc) - R;
            const double lvl = _planetarySystem->sampleWaterLevel(cam);
            if (lvl != World::Planet::PlanetarySystem::kNoWater && std::isfinite(lvl) && camY < lvl - 0.02) {
                under = true;
                const auto& L = m_skyLight.data();
                const glm::dvec3 up = glm::normalize(cam - pc);
                const double sunUp = std::max(glm::dot(up, glm::dvec3(L.sunDir)), 0.0);
                const glm::dvec3 E = glm::dvec3(L.ambientUp) + glm::dvec3(L.sunGround) * sunUp;
                const glm::dvec3 body = glm::dvec3(0.00018, 0.0099, 0.055) * 1.15 * E * std::exp(-(lvl - camY) * 0.055);
                const glm::dvec3 disp = Haruka::Renderer::skyDisplay(body);
                col[0] = (float)disp.x; col[1] = (float)disp.y; col[2] = (float)disp.z;
            }
        }
        const float aspect = f.renderH > 0 ? (float)f.renderW / (float)f.renderH : 1.0f;
        m_post.setMedium(under, 0.055f, col, _camera ? _camera->getNearPlane() : 0.1f,
                         _camera ? std::tan(glm::radians(_camera->zoom) * 0.5f) : 1.0f, aspect);
    }
    m_post.composite((int)f.width, (int)f.height);   // FXAA + bloom + upscale al backbuffer
    frameEnd(f);              // backbuffer para el editor, captura limpia, ImGui
}

// EL FRAME DEL --debug-client: limpiar, las líneas que dice el clúster, componer, UI. Ni planeta, ni
// cielo, ni agua, ni nubes, ni sombras: es una vista de OPERADOR, arranca al instante y lo que se ve es
// solo lo que dice el feed (Network/DebugClient.h).
void Application::renderDebugClientFrame() {
#ifdef HARUKA_NETWORK
    Haruka::Core::Jobs::jobs().drainMain();
    Haruka::Renderer::resources().beginFrame();
    RenderFrame f;
    frameBegin(f);   // tamaño + CLEAR (sin mundo: el gris azulado de kNoWorldClear)
    RHI::Device* dev = RHI::device();
    if (dev && _camera) {
        RHI::Context* ctx = dev->beginFrame();
        RHI::ClearValues keep; keep.clearColor = false; keep.clearDepth = false;
        ctx->beginRenderPass(f.sceneTargetPass, keep);
        if (!RHI::valid(f.sceneTargetPass)) ctx->setViewport(0, 0, (int)f.width, (int)f.height);
        m_debugClient->build(m_debugLines, *_camera);
        const float aspect = f.height > 0 ? (float)f.width / (float)f.height : 1.0f;
        m_debugLines.draw(ctx, _camera->getProjectionMatrix(aspect) * glm::mat4(glm::mat3(_camera->getViewMatrix())));
        ctx->endRenderPass();
    }
    m_post.composite((int)f.width, (int)f.height);
    frameEnd(f);
#endif
}

void Application::frameBegin(RenderFrame& f) {
    // Editor path calls this externally (no standalone loop) → reset here.
    // Standalone loop resets at its own frame boundary so game.onUpdate is measured.
    if (_editorTarget) Tools::Profiler::get().newFrame();

    // ── AUDITORÍA DE RENDIMIENTO (`HARUKA_PROFILE_DUMP=segundos`) ───────────────────────────────
    //
    // El panel del HUD colapsa todo lo que baja de 0,5 ms ("+8 < 0.5 ms"), y para auditar eso es
    // justo lo que hay que ver: un scope de 0,3 ms que entra 200 veces por frame no sale en el panel
    // y es medio frame. Esto vuelca el árbol ENTERO al log, con tiempo propio (inclusivo menos
    // hijos), que es lo que señala al culpable en vez de al que lo contiene.
    //
    // Al log y no al HUD porque una auditoría se compara entre corridas, y para eso hace falta texto
    // que se pueda diffear, no una ventana que hay que fotografiar.
    {
        static const double s_dumpEvery = [] {
            const char* e = std::getenv("HARUKA_PROFILE_DUMP");
            return e ? atof(e) : 0.0;
        }();
        if (s_dumpEvery > 0.0) {
            static double s_last = -1e9;
            static int    s_frames = 0;
            ++s_frames;
            if (m_diagClock - s_last > s_dumpEvery) {
                s_last = m_diagClock;
                HARUKA_LOGI("Perf", "arbol del frame (media de %d frames):\n%s", s_frames,
                            Tools::Profiler::get().dumpTree(1).c_str());
                s_frames = 0;
            }
        }
    }

    // ⚠️ CON TARGET DEL EDITOR, EL TAMAÑO ES EL DEL VIEWPORT, no el de la ventana. En el editor la
    // ventana existe (headless, 1280x720 de fábrica) y el viewport de ImGui mide lo que mida el
    // panel: con el aspecto de la ventana la imagen salía ESTIRADA en el panel y el rayo del ratón
    // (calculado con el aspecto del panel) no caía donde se veía el cursor ("no apunta bien por la
    // resolución/escala").
    const bool editorSized = _editorTarget && m_editorViewportW > 0 && m_editorViewportH > 0;
    const uint32_t width  = editorSized ? static_cast<uint32_t>(m_editorViewportW) : (_window ? _window->getWidth()  : static_cast<uint32_t>(m_editorViewportW));
    const uint32_t height = editorSized ? static_cast<uint32_t>(m_editorViewportH) : (_window ? _window->getHeight() : static_cast<uint32_t>(m_editorViewportH));

    // GPU timer disabled during RHI migration

    // --- Standalone post-processing target ---------------------------------
    // Route the 3D scene through an offscreen HDR target when any screen-space
    // effect or non-1.0 render scale is active. With everything off this stays
    // false → the scene renders straight to the screen exactly as before.
    // POST-PROCESO (Renderer/PostPass.h): decide si la escena va a un target a escala de render.
    m_postActive = m_post.begin((int)width, (int)height, _editorTarget != nullptr);
    const int renderW = m_postActive ? m_post.renderW() : (int)width;
    const int renderH = m_postActive ? m_post.renderH() : (int)height;
    f.width = width; f.height = height; f.renderW = renderW; f.renderH = renderH;
    // Mecánica celeste: el WorldSystem usa el planeta REAL (su PlanetarySystem propio
    // está vacío). Le pasamos centro/radio del planeta activo y avanzamos día/noche +
    // luna + marea + viento cada frame (WorldSystem::update no se llama).
    if (_worldSystem && _planetarySystem) {
        glm::dvec3 pc; double pr;
        if (_planetarySystem->getActivePlanet(pc, pr))
            _worldSystem->setActivePlanet(pc, pr);
        // El cielo va con el reloj COMPARTIDO (el mismo en todos los clientes), no con dt sumados.
        _worldSystem->setSimulationTime(_planetarySystem->simulationTime());
        { HARUKA_PROFILE("world.advanceCelestial");
          _worldSystem->advanceCelestial(deltaTime > 0.0f ? (double)deltaTime : 0.016); }
        // Y la MAREA del mar con el Sol y la Luna reales (GM de verdad): ver `setSkyTidalBodies`.
        {
            std::vector<World::Planet::TerrestrialPlanet::MassiveBody> sky;
            if (glm::length(_worldSystem->sunFromPlanet()) > 0.0)
                sky.push_back({ _worldSystem->sunFromPlanet(), World::Planet::kGmSun });
            if (glm::length(_worldSystem->moonFromPlanet()) > 0.0)
                sky.push_back({ _worldSystem->moonFromPlanet(), World::Planet::kGmMoon });
            _planetarySystem->setSkyTidalBodies(std::move(sky));
        }
    }

    // NEAR PLANE: lo fija lo MÁS CERCANO que hay que ver (el objeto en la mano, a ~0,45 m), nunca la altitud.
    // ⚠️ Crecía con la altitud por encima de 30 km ("el objeto de la mano desaparece si pasas de cierta altura",
    // 12-12; el 12-08 fue lo mismo a 2 km): a 30 022 m ya recortaba el objeto. Se justificaba por el z-fight
    // agua↔lecho desde órbita, pero con Z INVERTIDA infinita en D32F la profundidad es n/z y su resolución en
    // metros (z·2⁻²⁴) NO depende de n: a 400 km, 22 valores entre el agua y el lecho 1 m debajo con near 0,1 y
    // 22 con near 200 (`near_plane_altitude`). Inflarlo solo recortaba.
    if (_camera) _camera->setNearPlane(0.1f);

    // Props del mundo: refresca el scatter global si la cámara cruzó un tramo (caché por posición).
    // Debe correr ANTES del render pass de escena, donde el pase instanciado lee el registro.
    { HARUKA_PROFILE("prop.scatter(re-siembra)");
      m_props.setSolids(&m_sceneBodies.footprints());
      m_props.refreshScatter(_camera.get(), _planetarySystem.get(), getPhysicsEngineOrNull()); }

    // Cielo atmosférico: color por elevación solar + altitud (azul de día → cálido al
    // amanecer/atardecer → oscuro de noche → negro en el espacio). Fallback oscuro.
    // ⚠️ SIN PLANETA ACTIVO EL CIELO NO ES "OSCURO": ES QUE NO HAY CIELO.
    //
    // `getSkyColor` devuelve ~0,005 cuando no hay planeta —lo correcto para el espacio— y el frame se
    // limpiaba con eso. En el editor, o con la escena vacía, el resultado es un viewport casi negro
    // que parece roto: no distingues "no hay nada que dibujar" de "el render ha fallado".
    //
    // Ahora el fondo neutro es EXPLÍCITO y solo se usa cuando de verdad no hay mundo del que sacar
    // un cielo. Con planeta activo no cambia nada.
    constexpr glm::vec3 kNoWorldClear(0.12f, 0.13f, 0.15f);   // gris azulado declarado, no un cielo
    glm::vec3 sky = kNoWorldClear;
    if (_worldSystem && _camera && _worldSystem->hasActivePlanet()) {
        HARUKA_PROFILE("world.getSkyColor");
        sky = _worldSystem->getSkyColor(glm::dvec3(_camera->position));
    }
    RHI::Device* frameDev = RHI::device();
    RHI::Context* frameCtx = nullptr;
    { HARUKA_PROFILE("rhi.beginFrame"); frameCtx = frameDev ? frameDev->beginFrame() : nullptr; }
    RHI::RenderPassHandle sceneTargetPass;
    if (_editorTarget) {
        sceneTargetPass = _editorTarget->getPass();
    } else if (m_postActive) {
        sceneTargetPass = m_post.scenePass();
    }

    // FRAME CLEAR, unconditional and in ONE place (not in the sky pass, which only runs with an active
    // planet): with reversed-Z (GREATER) an uncleared depth buffer rejects everything from the second
    // frame on. The sky, when it runs, reopens this pass WITHOUT clear and paints on top.
    // See docs/history/2026-08-02-editor-black-viewport-no-clear.md
    if (frameCtx) {
        HARUKA_PROFILE("frame.clear(pass)"); HARUKA_GPU_SCOPE("frame.clear(pass)");
        RHI::ClearValues frameClear;
        frameClear.clearColor = true;
        frameClear.color[0] = sky.r; frameClear.color[1] = sky.g; frameClear.color[2] = sky.b;
        frameClear.color[3] = 1.0f;
        frameClear.clearDepth = true; frameClear.depth = 0.0f;   // reversed-Z: lejos = 0
        frameCtx->beginRenderPass(sceneTargetPass, frameClear);
        if (!RHI::valid(sceneTargetPass))            // el pass a pantalla NO fija viewport
            frameCtx->setViewport(0, 0, (int)width, (int)height);
        frameCtx->endRenderPass();
    }
    f.sceneTargetPass = sceneTargetPass;
    f.skyColor = sky;
    f.sceneOk  = _currentScene && _camera;
}

void Application::passCompute(RenderFrame& f) {
    (void)f;
    // ── TRABAJO DE COMPUTE, ANTES DE ABRIR NINGÚN RENDER PASS ───────────────────────────────────
    //
    // ⚠️ The order is MANDATORY: `vkCmdDispatch` inside a render pass instance is ILLEGAL in Vulkan (legal
    // in OpenGL). It loses the device mid-frame (black screen), while a RenderDoc replay of the draws looks
    // fine because it runs them in isolation.
    if (_camera && _planetarySystem) {
        HARUKA_PROFILE("frame.compute.prepare"); HARUKA_GPU_SCOPE("frame.compute.prepare");
        uint32_t vpW = 0, vpH = 0;
        if (RHI::Device* d = RHI::device()) d->framebufferSize(vpW, vpH);
        if (_editorTarget && m_editorViewportW > 0 && m_editorViewportH > 0) { vpW = (uint32_t)m_editorViewportW; vpH = (uint32_t)m_editorViewportH; }   // el viewport del IDE, no la ventana headless

        // ⚠️ EL ASPECTO SALE DEL FRAMEBUFFER REAL, NO DE `_camera->aspectRatio`.
        //
        // El cono que envuelve al frustum lo decide la ESQUINA: atan(tan(fovY/2)·sqrt(1+aspect²)).
        // Con 60° y 16:9 son 49,7°; con aspecto 1,0 son 39,2°. Los diez grados de diferencia son
        // exactamente las esquinas del cuadro, y recortarlas se ve como "chunks cortados antes de
        // que acabe la pantalla".
        //
        // `Camera::aspectRatio` vale 1.0f de fábrica y solo lo escribe el callback de resize
        // (Application.cpp), así que hasta el primer resize puede no valer lo que se está dibujando.
        // El tamaño del framebuffer sí es lo que se dibuja — y en esta máquina además NO coincide con
        // el de la ventana (el compositor escala; ver [[vulkan-is-opengl-assumed]]).
        const double vpAspect = (vpW > 0 && vpH > 0) ? (double)vpW / (double)vpH
                                                     : (double)_camera->aspectRatio;
        // LA VISTA DEL FRAME: UNA, y de aquí la leen todos los recortes (ver `World/ViewCull.h`).
        m_frameView = World::ViewCull::make(
            glm::dvec3(_camera->position), glm::dvec3(glm::normalize(_camera->getFront())),
            glm::radians((double)_camera->zoom), vpAspect,
            (vpH > 0) ? (double)vpH : 1080.0,
            glm::dvec3(glm::normalize(_camera->getUp())));
        // LA OCLUSIÓN (Hi-Z, Renderer/DepthPyramid.h): lo que tapaba la escena hace uno o dos frames, con su vista. Todos
        // los recortes la leen por `m_frameView.sphereOccluded`. `HARUKA_OCCLUSION=0` la apaga (A/B).
        {
            static const bool s_occOff = [] { const char* e = std::getenv("HARUKA_OCCLUSION"); return e && e[0] == '0'; }();
            RHI::Device* d = RHI::device();
            if (!s_occOff && d && !m_depthPyramidInit) { m_depthPyramidInit = true; m_depthPyramid.init(d); }
            m_frameView.occ = (!s_occOff && d) ? m_depthPyramid.latest(d->beginFrame()) : nullptr;
        }
        { HARUKA_GPU_SCOPE("compute.planets"); _planetarySystem->prepareSimplePlanets(m_frameView); }

        // LO QUE PISA EL SUELO, antes que la cubierta y los props que lo leen (un pase propio, fuera de todo render pass).
        if (RHI::Device* d = RHI::device()) { updatePushField(d->beginFrame()); updateGroundMarks(d->beginFrame()); }

        // LA CUBIERTA DEL SUELO (las capas finas de la tabla, sembradas en la GPU sobre el campo de suelo). Aquí y no
        // en el pase de escena por lo mismo que lo de arriba (un dispatch dentro de un render pass es ilegal en Vulkan),
        // y DESPUÉS de `prepare`: siembra sobre los nodos que este frame se dibujan.
        {
            World::Props::PropSystem::CoverFrame cf;
            cf.camera = _camera.get(); cf.planets = _planetarySystem.get();
            cf.view = m_frameView;
            cf.dt = deltaTime > 0.0f ? (float)deltaTime : 0.016f;
            if (RHI::Device* d = RHI::device()) { HARUKA_GPU_SCOPE("compute.cover"); m_props.prepareCover(d->beginFrame(), cf); }
        }

        // EL LÍQUIDO 3D: colocar, empujar (viento, cuerpos), avanzar y extraer su superficie. Compute,
        // así que aquí y no en el pase de escena.
#ifdef HARUKA_MOD_FLUIDS
        // EL MAR COMO NIVELES DE LÍQUIDO (de serie desde el 27-11; `HARUKA_WATER_LEVELS=0` o el ajuste `Liquid=0` lo apagan: queda solo el
        // agua del planeta). La franja `LiquidPatch` ya no existe.
        if (World::Water::LiquidSea::enabled() && Settings::SettingsManager::get().graphics().liquid) {
            if (RHI::Device* d = RHI::device()) { HARUKA_GPU_SCOPE("compute.liquid"); m_liquidSea.prepare(d->beginFrame(), liquidFrame(vpW, vpH)); }
        } else {
            m_liquidSea.disable();   // devuelve el agua al planeta
        }
#endif

        // LOS CÚMULOS DE MALLA: giro con el viento + siembra en la GPU (Renderer/CloudPass.h). Aquí
        // por lo mismo que la hierba: es un compute y no puede ir dentro de un render pass.
        if (m_editView.weather) {
            Haruka::Renderer::CloudPass::ClumpFrame cf;
            cf.camera = _camera.get(); cf.planets = _planetarySystem.get();
            cf.windVec = m_sky.weather().windVec;
            cf.view = m_frameView;
            if (RHI::Device* d = RHI::device()) { HARUKA_GPU_SCOPE("compute.clumps"); m_clouds.prepareClumps(d->beginFrame(), cf); }
        }
    }
}

// LAS HUELLAS. La lista (`World::GroundLayer`) dice dónde, cuánto y de qué material; aquí se repinta entera cada frame en una
// ventana SIN memoria: así cada material se borra a su ritmo (arena 35 s, nieve 180 s) y recentrar no arrastra nada.
void Application::updateGroundMarks(RHI::Context* ctx) {
    glm::dvec3 pc(0.0); double pr = 0.0;
    if (!ctx || !_camera || !_planetarySystem) return;
    World::Terrain::GroundMarks marks;   // vacío = sin marcas
    const double now = _planetarySystem->simulationTime();
    m_groundLayer.update(now);           // fuera las caducadas
    if (!_planetarySystem->getActivePlanet(pc, pr) || !(pr > 0.0)) return;
    if (m_groundLayer.size() == 0) { m_markFieldEmpty = true; _planetarySystem->setGroundMarks(marks); return; }
    if (!m_markFieldInit) {
        m_markFieldInit = true;
        Renderer::GroundField::Config c;
        c.res = 1024; c.texelM = 0.03f; c.pushRecoverS = 0.0f; c.markRecoverS = 0.0f; c.soft = 0.45f; c.rimGain = 1.0f;
        if (!m_markField.init(RHI::device(), c)) HARUKA_LOGW("Suelo", "la ventana de huellas no arrancó: no se verán");
    }
    if (!m_markField.ready()) return;
    const glm::dvec3 cam(_camera->position);
    // Las más cercanas que caben en un frame.
    const double reach = 0.5 * 1024 * 0.03 * 1.4142;
    std::vector<std::pair<double, const World::GroundLayer::Stamp*>> near;
    for (const auto& s : m_groundLayer.stamps()) {
        const glm::dvec3 d = s.pos - cam; const double d2 = glm::dot(d, d);
        if (d2 < reach * reach) near.push_back({ d2, &s });
    }
    const size_t n = std::min(near.size(), (size_t)Renderer::GroundField::kMaxStamps);
    std::partial_sort(near.begin(), near.begin() + (long)n, near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < n; ++i) {
        const auto& s = *near[i].second;
        // La marca va en METROS de hondo: lo que cede ese material (`sinkM`) por lo fuerte que se pisó y lo que queda de ella.
        const float depthM = m_groundLayer.fade(s, now) * m_groundLayer.sinkDepthFor(s.material);
        m_markField.stamp(s.pos, s.radius, s.forward, 0.0f, depthM / World::Terrain::GroundMarks::kFullDepthM, s.aspect);
    }
    if (n > 0 || !m_markFieldEmpty) m_markField.update(ctx, cam, glm::normalize(cam - pc), 0.0f);
    m_markFieldEmpty = n == 0;
    if (n > 0) {
        const Renderer::GroundField::View v = m_markField.view();
        marks.tex = m_markField.texture(); marks.anchor = v.anchor; marks.east = v.east; marks.north = v.north;
        marks.res = v.res; marks.sideM = v.texelM * (float)v.res;
    }
    _planetarySystem->setGroundMarks(marks);
}

void Application::updatePushField(RHI::Context* ctx) {
    // `HARUKA_PUSH=0` lo apaga (A/B).
    static const bool s_off = [] { const char* e = std::getenv("HARUKA_PUSH"); return e && e[0] == '0'; }();
    glm::dvec3 pc(0.0); double pr = 0.0;
    if (s_off || !ctx || !_camera || !_planetarySystem || !_planetarySystem->getActivePlanet(pc, pr) || !(pr > 0.0)) return;
    if (!m_pushFieldInit) {
        m_pushFieldInit = true;
        Renderer::GroundField::Config c;   // 512 × 0,25 m = 128 m alrededor de la cámara; olvido con τ = 5 s
        if (!m_pushField.init(RHI::device(), c)) std::fprintf(stderr, "[Push] el campo de empuje no arrancó: las plantas no se doblarán al pisarlas\n");
    }
    if (!m_pushField.ready()) return;
    const glm::dvec3 cam(_camera->position);
    const glm::dvec3 up = glm::normalize(cam - pc);
    // TODO CUERPO QUE TOQUE EL SUELO, sin lista de "pisadores": personaje, criatura, rueda, piedra. Su peso con la
    // gravedad de ese punto (`PhysicsEngine::gravityAt`), su huella y hacia dónde va. Los del campo (≤ 64 m), los más
    // cercanos primero si hay más de los que caben en un frame.
    if (Physics::PhysicsEngine* ph = getPhysicsEngineOrNull()) {
        struct Cand { double d2; World::Props::GroundPush p; };
        std::vector<Cand> cands;
        const double reach = 0.5 * 512 * 0.25 + 4.0;
        for (const auto& b : ph->getBodies()) {
            if (!b || b->anchored || b->radius <= 0.0 || !b->hullPanels.empty()) continue;   // un casco flota: no pisa
            const double d2 = glm::dot(b->position - cam, b->position - cam);
            if (d2 > reach * reach) continue;
            const glm::dvec3 bu = glm::normalize(b->position - pc);
            const double ground = _planetarySystem->sampleTerrainHeight(b->position);
            if (!std::isfinite(ground)) continue;
            World::Props::GroundPush gp;
            const bool touches = World::Props::groundPushFromBody(
                (int)b->shape, b->isCharacter, b->radius, b->characterRadius, b->halfExtents, b->orientation,
                b->position, b->velocity, b->mass, bu, glm::length(ph->gravityAt(b->position)), ground,
                [&](const glm::dvec3& p) { return glm::length(p - pc) - pr; }, gp);
            if (touches) cands.push_back({ d2, gp });
        }
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.d2 < b.d2; });
        for (const Cand& c : cands) {
            if (m_pushField.pendingStamps() >= (size_t)Renderer::GroundField::kMaxStamps) break;
            m_pushField.stamp(c.p.pos, c.p.radiusM, c.p.velocity, c.p.forceN * 1e-3f, 0.0f);
        }
    }
    m_pushField.update(ctx, cam, up, deltaTime > 0.0f ? (float)deltaTime : 0.016f);
}

#ifdef HARUKA_MOD_FLUIDS
World::Water::LiquidSea::Frame Application::liquidFrame(int viewW, int viewH) {
    World::Water::LiquidSea::Frame lf;
    lf.camera = _camera.get(); lf.planets = _planetarySystem.get(); lf.physics = getPhysicsEngineOrNull();
    lf.wind = m_sky.weather().windVec;
    lf.dt = deltaTime > 0.0f ? (float)deltaTime : 0.016f;
    lf.rain = m_sky.weather().rainAmount;
    lf.viewH = viewH > 0 ? viewH : 1080;
    lf.aspect = (viewW > 0 && viewH > 0) ? (float)viewW / (float)viewH : _camera->aspectRatio;
    return lf;
}
#endif

void Application::passSky(RenderFrame& f) {
    // LA LUZ DEL FRAME, antes que nada que la lea: el cielo es el primero. Sol y Luna son los objetos
    // de la escena (su posicion la pone `WorldSystem` con las efemerides); el resto es fisica.
    {
        Haruka::Renderer::SkyLight::Input li;
        li.eye = glm::dvec3(_camera->position);
        li.dtS = deltaTime > 0.0f ? (double)deltaTime : 0.016;
        glm::dvec3 pc(0.0); double pr = 0.0;
        if (_planetarySystem && _planetarySystem->getActivePlanet(pc, pr)) { li.planetCenter = pc; li.planetRadius = pr; }
        if (_worldSystem) {
            for (const auto& b : _worldSystem->getBodies())
                if (b.type == Tools::ObjectType::STAR) {
                    li.hasSun = true; li.sunPos = b.worldPos; li.sunRadius = b.radius;
                    // `luz dia`: el Sol de render (a su misma distancia, en otra dirección); la simulación no se entera.
                    if (_worldSystem->localDaylight())
                        li.sunPos = li.eye + glm::dvec3(_worldSystem->renderSunDirection(li.eye)) * glm::length(b.worldPos - li.eye);
                    break;
                }
        }
        if (_currentScene)
            if (auto moon = _currentScene->getObject("Moon")) {
                li.hasMoon = true; li.moonPos = glm::dvec3(moon->position);
                li.moonRadius = std::max({ moon->scale.x, moon->scale.y, moon->scale.z });
            }
        static const double s_fixedExp = std::getenv("HARUKA_EXPOSURE") ? std::atof(std::getenv("HARUKA_EXPOSURE")) : -1.0;
        m_skyLight.setFixedExposure(s_fixedExp);
        if (_planetarySystem) li.flashWm2 = _planetarySystem->lightningFlashAt(li.eye);   // (27-11) los rayos
        li.lampOn = m_localLamp;
        li.lampDir = glm::dvec3(_camera->getFront());
        m_skyLight.update(li);
        if (RHI::Device* dev = RHI::device()) m_skyLight.bind(dev->beginFrame());
    }
    Haruka::Renderer::SkyPass::Frame sf;
    sf.camera = _camera.get(); sf.planets = _planetarySystem.get(); sf.world = _worldSystem.get();
    sf.sceneTargetPass = f.sceneTargetPass; sf.renderW = f.renderW; sf.renderH = f.renderH;
    sf.width = f.width; sf.height = f.height; sf.rainOverride = m_rainOverride;
    sf.clearWeather = !m_editView.weather;   // vista de edicion: cielo despejado
    m_sky.draw(sf);
}


void Application::passSceneSetup(RenderFrame& f) {
    if (!f.sceneOk) return;
    RHI::Device* uboDev = RHI::device();
    f.aspect = (f.height > 0u) ? static_cast<float>(f.width) / static_cast<float>(f.height) : 1.0f;
    f.frameData = PerFrameUBOData{};
    HARUKA_PROFILE("scene.setup(UBOs+shaders+luces)");
    // Lazy-create UBOs (dinámicos; el update por frame sigue con glBufferSubData/glBindBufferBase).
    if (!RHI::valid(m_uboPerFrameH)) {
        m_uboPerFrameH = uboDev->createBuffer(RHI::BufferUsage::Uniform, sizeof(PerFrameUBOData), nullptr, RHI::BufferMemory::Dynamic);
    }

    const bool useFinalLook = getRenderFeatureHDR() || getRenderFeatureBloom()
                            || getRenderFeatureSSAO() || getRenderFeatureIBL()
                            || getRenderFeatureShadows();
    // (Los programas de planet.* y water.* los poseen ahora los PSO del TerrainRenderer y del
    //  WaterRenderer — cada pase ata su propio pipeline; ya no hay Shader suelto que bindear.)

    const glm::vec3  cameraOrigin = glm::vec3(_camera->position);
    // ⚠️ PHYSICS BEFORE THE SCENE IS GATHERED: `ScenePass::prepare` (below) reads the objects' transforms, so the bodies
    // must already be where this frame draws them.
    // Viento atmosférico → arrastre aerodinámico de la física (por cuerpo, barato).
    if (_physicsEngine && _worldSystem)
        _physicsEngine->setWind(_worldSystem->getWind(glm::dvec3(cameraOrigin)));
    // Avanza el motor de física con TIMESTEP FIJO (determinista). Hoy solo procesa cuerpos
    // DINÁMICOS (el jugador aún es kinemático → no afecta); lo activa de verdad la Fase 2.
    if (_physicsEngine) {
        // Sonda: cuánto del frame se va en física. Sin esto, "Jolt cuesta poco/mucho" era una
        // opinión — y decisiones como el job system de UN hilo (determinismo para el DGS) solo se
        // pueden juzgar sabiendo qué se paga por ellas. Ver HARUKA_FRAMELOG en Application.cpp.
        const auto tPhys0 = std::chrono::steady_clock::now();
        _physicsEngine->advance(deltaTime > 0.0f ? (double)deltaTime : 0.016);
        physicsFrameMs() = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tPhys0).count();
    }

    // El PASE DE ESCENA (Renderer/ScenePass.h): GATHER first, OUTSIDE any render pass (the GPU cluster cull is a dispatch,
    // illegal inside one in Vulkan; the sky closed its pass), then the pipeline, the pass without clear and the UBOs.
    f.sceneCtx = uboDev->beginFrame();
    {
        Haruka::Renderer::ScenePass::Frame sf;
        sf.camera = _camera.get(); sf.planets = _planetarySystem.get(); sf.perFrameUBO = m_uboPerFrameH;
        sf.sceneTargetPass = f.sceneTargetPass; sf.width = f.width; sf.height = f.height;
        sf.view = m_frameView;
        m_scene.prepare(f.sceneCtx, sf, g_sceneRenderQueue, m_depthPyramidInit ? &m_depthPyramid : nullptr);
        m_scene.begin(f.sceneCtx, sf, useFinalLook);
    }

    // Upload per-frame UBO

    f.frameData.view            = glm::mat4(glm::mat3(_camera->getViewMatrix()));
    f.frameData.projection      = _camera->getProjectionMatrix(f.aspect);
    f.frameData.cameraPos       = cameraOrigin;
    // LAS LUCES DEL FRAME (sol, luna, ambiente del cielo) las pone `Renderer::FrameLights` (Renderer/FrameLights.h).
    Haruka::Renderer::FrameLights::Frame lf;
    lf.camera = _camera.get(); lf.world = _worldSystem.get(); lf.planets = _planetarySystem.get(); lf.scene = _currentScene;
    lf.cameraOrigin = cameraOrigin; lf.heightPx = (int)f.height; lf.diagClock = m_diagClock;
    lf.sky = &m_skyLight.data();
    m_lights.fill(f.frameData, lf);
    // Only advertise a feature if its GPU resources are actually allocated.
    // Enabling a flag without the corresponding FBO/texture bound causes
    // undefined behaviour in final.frag (samples from empty texture units).
    // ── EL TONEMAPPING NO PUEDE DEPENDER DEL ORDEN DE ARRANQUE ─────────────────────────────
    //
    // ⚠️ `prop_inst.frag` decides INSIDE the shader whether to tonemap (`enableHDR`), and without it it
    // CLAMPS to white. `enableHDR` needs `_hdr`, which `onResize` creates — and the editor viewport never
    // goes through it. So it is created here if missing (idempotent). See docs/history/2026-09-21-props-burnt-white-editor.md
    // Se crea aquí si falta. Es idempotente y no cuesta nada cuando ya existe.
    // El AJUSTE manda: el panel lo cambia en caliente y esto lo aplica al frame siguiente.
    setRenderFeatureHDR(Settings::SettingsManager::get().graphics().hdr);
    if (getRenderFeatureHDR() && !_hdr && f.width > 0 && f.height > 0)
        _hdr = std::make_unique<Renderer::HDR>((unsigned)f.width, (unsigned)f.height);
    {
        static bool s_logged = false;
        if (!s_logged) {
            s_logged = true;
            HARUKA_LOGI("Render", "tonemapping de props: %s (feature=%d, buffer=%s)",
                        (getRenderFeatureHDR() && _hdr) ? "ACTIVO" : "APAGADO -> clamp a blanco",
                        (int)getRenderFeatureHDR(), _hdr ? "si" : "NO");
        }
    }
    f.frameData.enableHDR       = (int)(getRenderFeatureHDR()     && _hdr    != nullptr);
    f.frameData.enableBloom     = (int)(getRenderFeatureBloom()   && _bloom  != nullptr);
    f.frameData.enableSSAO      = (int)(getRenderFeatureSSAO()    && _ssao   != nullptr);
    f.frameData.enableIBL       = (int)(getRenderFeatureIBL()     && _ibl    != nullptr);
    f.frameData.enableShadows   = (int)(getRenderFeatureShadows() && m_shadows.shadowReady());

    uboDev->updateBuffer(m_uboPerFrameH, 0, sizeof(PerFrameUBOData), &f.frameData);

    m_diagClock += (deltaTime > 0.0f ? (double)deltaTime : 0.016);
    { Haruka::Renderer::FrameLights::Frame lf;
      lf.camera = _camera.get(); lf.world = _worldSystem.get(); lf.planets = _planetarySystem.get(); lf.scene = _currentScene;
      lf.cameraOrigin = cameraOrigin; lf.heightPx = (int)f.height; lf.diagClock = m_diagClock;
      m_lights.starDiagnostics(f.frameData, lf); }
}

void Application::passSceneObjects(RenderFrame& f) {
    if (!f.sceneOk) return;
    Haruka::Renderer::ScenePass::Frame sf;
    sf.camera = _camera.get(); sf.planets = _planetarySystem.get(); sf.perFrameUBO = m_uboPerFrameH;
    sf.sceneTargetPass = f.sceneTargetPass; sf.width = f.width; sf.height = f.height;
    sf.view = m_frameView;
    Haruka::Renderer::ScenePass::DrawStats st;
    m_scene.drawObjects(f.sceneCtx, sf, g_sceneRenderQueue, st);
    f.renderedDrawCalls += st.renderedDrawCalls; f.renderedVertices += st.renderedVertices; f.renderedTriangles += st.renderedTriangles;
    f.totalDrawCalls += st.totalDrawCalls; f.totalVertices += st.totalVertices; f.totalTriangles += st.totalTriangles;
}


void Application::passProps(RenderFrame& f) {
    if (!f.sceneOk) return;
    // --- Pase INSTANCIADO de PROPS del mundo (mismo render pass/depth que la escena) -------
    // El modulo (World/Props/PropSystem.h) hace scatter, cull, LOD y draw; aqui solo se le
    // pasa lo que es del frame.
    if (RHI::valid(m_scene.pso())) {
        World::Props::PropSystem::DrawFrame pf;
        pf.camera = _camera.get(); pf.planets = _planetarySystem.get(); pf.world = _worldSystem.get();
        pf.perFrameUBO = m_uboPerFrameH; pf.scenePSO = m_scene.pso();
        pf.view = m_frameView; pf.aerial = m_sky.weather().aerial; pf.diagClock = m_diagClock;
        pf.push = m_pushField.view(); pf.pushTex = m_pushField.texture();
        { const auto& wx = m_sky.weather();   // el clima que dobla y blanquea la vegetación
          pf.weather = glm::vec4(wx.snowAccum, wx.groundWetness, wx.rainAmount, wx.snowAmount); }
        World::Props::PropSystem::DrawStats ps;
        m_props.draw(f.sceneCtx, pf, ps);
        // Los cúmulos de malla: geometría opaca de la escena, con su depth (Renderer/CloudPass.h).
        m_clouds.drawClumps(f.sceneCtx, m_uboPerFrameH, m_scene.pso(), 0.0f);   // sin balanceo: una nube no es una hoja
        f.renderedDrawCalls += ps.renderedDrawCalls; f.renderedVertices += ps.renderedVertices; f.renderedTriangles += ps.renderedTriangles;
        f.totalDrawCalls += ps.totalDrawCalls; f.totalVertices += ps.totalVertices; f.totalTriangles += ps.totalTriangles;
    }
    if (RHI::valid(m_scene.pso())) f.sceneCtx->endRenderPass();
}

void Application::passPlanetUpdate(RenderFrame& f) {
    if (!f.sceneOk || !_planetarySystem) return;
    (void)f;
    {
        HARUKA_PROFILE("planetary.update(LOD+stream)");
        _planetarySystem->syncFromScene(*_currentScene);
#ifdef HARUKA_NETWORK
        // Primero QUÉ mundo (seed/radio/ritmo del clima del world_node), luego CUÁNDO (el reloj).
        applyWorldInfo();
        // ⚠️ THE SUN IS NOT AN ENTITY, so replicating positions never put two players in the
        // same day. Everything time-shaped in this world is an analytic function of the
        // simulation clock — the planets' orbits, and therefore sunrise; the weather fronts;
        // the tide — and that clock was a LOCAL accumulator starting at zero. Two players who
        // launched five minutes apart were five minutes apart in the world.
        //
        // One number fixes all of it, so it is handed over every frame rather than nudged:
        // an accumulator cannot stay in step across a stall or a loading screen, and the whole
        // point is that both machines compute the same `t`.
        if (m_dgs.hasWorldTime())
            _planetarySystem->setWorldClock(m_dgs.worldTimeSeconds());
        // LA AUTORIDAD DEL AGUA (20-11, punto 15): con sesión de red, la física flota en el estado del mar determinista (el mismo en
        // el servidor y en cada cliente); el líquido fino queda para la vista y la predicción local.
        _planetarySystem->setWaterAuthoritySeaState(m_dgs.isConnected());
#endif
        _planetarySystem->update(deltaTime > 0.0f ? deltaTime : 0.016, glm::dvec3(_camera->position));
        advanceGround();   // el campo de suelo, al reloj del mundo y con su presupuesto de ms
    }
}

void Application::passShadows(RenderFrame& f) {
    if (!f.sceneOk || !_planetarySystem) return;
    Haruka::Renderer::ShadowPass::Frame sf;
    sf.camera = _camera.get(); sf.planets = _planetarySystem.get(); sf.props = &m_props;
    sf.onRenderShadow = _gameInterface ? _gameInterface->onRenderShadow : nullptr;
    sf.sunDirection = f.frameData.sunDirection;
    const auto& wx = m_sky.weather();
    const Haruka::Renderer::ShadowPass::WeatherView wv{ wx.rainAmount, wx.snowAmount, wx.groundWetness, wx.snowAccum };
    sf.weather = &wv;
    m_shadows.draw(f.sceneCtx, sf);
}


void Application::passPlanet(RenderFrame& f) {
    if (!f.sceneOk || !_planetarySystem) return;
    // Restore scene framebuffer + viewport before drawing SimplePlanet/game objects
    // (shadow/sky-mask passes changed both and GL's endRenderPass is a no-op).
    {
        RHI::ClearValues restore; restore.clearColor = false; restore.clearDepth = false;
        f.sceneCtx->beginRenderPass(f.sceneTargetPass, restore);
        if (!RHI::valid(f.sceneTargetPass))
            f.sceneCtx->setViewport(0, 0, (int)f.width, (int)f.height);
    }

    // Vista de edicion (IDE): agua visible y tinte por cota. Cada frame porque un planeta nuevo (al
    // abrir otra escena) nace con los valores por defecto.
    _planetarySystem->setEditView(m_editView.water, m_editView.seaTint ? 15 : -1);

    // --- SimplePlanet terrain rendering ---
    {
        HARUKA_PROFILE("simple_planet.draw"); HARUKA_GPU_SCOPE("simple_planet.draw");
        const float aspectC = (f.height > 0u) ? (float)f.width / (float)f.height : 1.0f;
        const glm::mat4 projC    = _camera->getProjectionMatrix(aspectC);
        const glm::mat4 viewC    = _camera->getViewMatrix();
        // El suelo cercano que viene de la FÍSICA se entrega ANTES de dibujar: el planeta lo
        // pinta con su propio material (mismo `biome.frag`, mismos bindings), así que lo
        // único distinto respecto al clipmap es de dónde salen los vértices.
        { World::Vox::VoxSystem::Frame vf; vf.camera = _camera.get(); vf.planets = _planetarySystem.get(); vf.physics = getPhysicsEngineOrNull();
          m_vox.updateNearGroundRing(vf); }
        for (size_t i = 0; i < _planetarySystem->getSimplePlanetCount(); ++i) {
            const auto& sp = _planetarySystem->getSimplePlanet(i);
            _planetarySystem->renderSimplePlanet(sp.name,
                glm::dvec3(_camera->position), projC, viewC);
        }
        // ALAMBRE DE LA MALLA DE COLISIÓN, justo DESPUÉS del terreno y con su misma
        // profundidad: así el alambre queda oculto por el relieve donde pasa por debajo y
        // visible donde pasa por encima. Es lo que hace la comparación legible.
        // La vista va SIN traslación porque los vértices ya llegan relativos a la cámara.
        {
            Haruka::Renderer::CollisionWire::Frame wf;
            wf.camera = _camera.get(); wf.planets = _planetarySystem.get(); wf.physics = getPhysicsEngineOrNull();
            wf.meshShapes = &m_props.meshShapes(); wf.meshCpu = &m_props.meshCpu();
            m_wire.draw(f.sceneCtx, projC * glm::mat4(glm::mat3(viewC)), wf);
        }
    }

    // LOS PROPS DE LEJOS, tras el terreno y el agua: sus bordes se mezclan con lo que tapan.
    if (RHI::valid(m_scene.pso())) {
        World::Props::PropSystem::DrawFrame pf;
        pf.camera = _camera.get(); pf.planets = _planetarySystem.get();
        pf.perFrameUBO = m_uboPerFrameH; pf.scenePSO = m_scene.pso(); pf.diagClock = m_diagClock;
        World::Props::PropSystem::DrawStats ps;
        m_props.drawFar(f.sceneCtx, pf, ps);
        f.renderedDrawCalls += ps.renderedDrawCalls; f.renderedTriangles += ps.renderedTriangles;
    }

    // Stats del TERRENO (malla base + clipmap + agua): se suman a los contadores del frame
    // y se guardan para el panel. TOTAL == RENDERED aquí (el planeta dibuja todo lo que
    // tiene; solo el agua culla las caras tras el planeta, que es lo que refleja el desglose).
    m_terrainStats = _planetarySystem->getTerrainRenderStats();
    f.totalDrawCalls  += m_terrainStats.drawCalls;
    f.totalVertices   += (int)(m_terrainStats.baseVertices + m_terrainStats.clipVertices);
    f.totalTriangles  += (int)(m_terrainStats.baseTriangles + m_terrainStats.clipTriangles);
    f.renderedDrawCalls += m_terrainStats.drawCalls;
    f.renderedVertices  += (int)(m_terrainStats.baseVertices + m_terrainStats.clipVertices);
    f.renderedTriangles += (int)(m_terrainStats.baseTriangles + m_terrainStats.clipTriangles);
}

void Application::passGameWorld(RenderFrame& f) {
    if (_gameInterface && _gameInterface->onRenderWorld && _camera) {
        const float      aspectG = (f.height > 0u) ? static_cast<float>(f.width) / static_cast<float>(f.height) : 1.0f;
        const glm::mat4  view    = _camera->getViewMatrix();
        const glm::mat4  proj    = _camera->getProjectionMatrix(aspectG);
        const glm::vec3  camPos  = glm::vec3(_camera->position);
        // ⚠️ Slot 0 is RE-BOUND here with the frame UBO: earlier passes leave THEIRS in slot 0, and what the
        // game draws in this hook reads `view`/`projection` from `binding = 0` without binding anything.
        // See docs/history/2026-10-10-game-hook-foreign-ubo.md
        if (RHI::Device* dev = RHI::device(); dev && RHI::valid(m_uboPerFrameH))
            dev->beginFrame()->bindUniformBuffer(0, m_uboPerFrameH);
        _gameInterface->onRenderWorld(view, proj, camPos);
    }
    // Los planos de los paneles del mundo: con el UBO de frame atado (el juego no lo cambia) y el depth
    // de la escena, cámara-relativos como el resto.
    if (_camera) {
        if (RHI::Device* dev = RHI::device(); dev && RHI::valid(m_uboPerFrameH))
            dev->beginFrame()->bindUniformBuffer(0, m_uboPerFrameH);
        UI::WorldPanels::get().draw(glm::dvec3(_camera->position));
    }
}

void Application::passLightning(RenderFrame& f) {
    // (27-11) LOS RAYOS: los nuevos del clima junto al jugador, sus descargas y sus truenos (`World::Lightning`); y las PARTÍCULAS
    // genéricas (`Renderer::ParticleSystem`, aditivas, con el depth de la escena aún atado: el canal se esconde tras las montañas).
    (void)f;
    if (!_planetarySystem || !_camera) return;
    const glm::dvec3 cam(_camera->position);
    glm::dvec3 up(0, 1, 0), pc; double pr;
    if (_planetarySystem->getActivePlanet(pc, pr)) up = glm::normalize(cam - pc);
    if (m_editView.weather) { HARUKA_PROFILE("lightning.update"); m_lightning.update(*_planetarySystem, cam); }
    auto& parts = Renderer::ParticleSystem::get();
    parts.update(deltaTime > 0.0f ? (double)deltaTime : 0.016, up);
    { HARUKA_PROFILE("particles.draw"); HARUKA_GPU_SCOPE("particles.draw"); parts.render(cam); }
}

void Application::passPrecipitation(RenderFrame& f) {
    // --- PRECIPITACIÓN (lluvia / nieve) — EN EL MUNDO, no sobre la imagen ---------------------
    // Va AQUÍ y no al final del frame a propósito: este es el último punto en el que el target de
    // escena y su DEPTH siguen bindeados. Dibujada después del composite, la gota no tendría contra
    // qué probarse y volveríamos al filtro de pantalla que se acaba de quitar.
    if (!m_editView.weather) return;   // vista de edicion: sin clima
    if (m_sky.weather().rainAmount > 0.01f || m_sky.weather().snowAmount > 0.01f) {
        HARUKA_PROFILE("precip.draw"); HARUKA_GPU_SCOPE("precip.draw");
        const glm::dvec3 camD = glm::dvec3(_camera->position);
        glm::dvec3 upD(0, 1, 0);
        // Altura de la BASE DE LA NUBE respecto a la cámara. Sin planeta activo no hay cota de la que
        // colgar la nube, así que se deja sin techo (el valor por defecto de Params).
        float cloudBaseRelCam = 1e9f;
        if (_planetarySystem) {
            glm::dvec3 pc; double pr;
            if (_planetarySystem->getActivePlanet(pc, pr)) {
                const glm::dvec3 r = camD - pc; const double rl = glm::length(r);
                if (rl > 1e-9) upD = r / rl;
                // `cloudBaseM` es cota sobre el nivel del mar, igual que la que consume el pase
                // volumétrico (`CloudParams::slab.x`): se le resta la de la cámara para dejarla en la
                // MISMA referencia que usa el shader de gotas (altura sobre la cámara).
                const World::WeatherSample wxP = _planetarySystem->weatherAt(camD);
                cloudBaseRelCam = (float)(wxP.cloudBaseM - (rl - pr));
            }
        }
        Renderer::PrecipitationRenderer::Params pp;
        pp.cloudBaseRelCamM = cloudBaseRelCam;
        pp.cameraPos   = camD;
        pp.up          = glm::vec3(upD);
        pp.lookDir     = _camera->getFront();
        pp.wind        = m_sky.weather().windVec;
        pp.sunColor    = _worldSystem ? _worldSystem->getDominantLightColor(camD) : glm::vec3(1.0f);
        pp.snow        = (m_sky.weather().snowAmount > 0.01f);
        pp.amount      = pp.snow ? m_sky.weather().snowAmount : m_sky.weather().rainAmount;
        // TODO (fase C): `skyVisibility` saldrá de la máscara cenital — hoy 1.0, así que bajo un
        // tejado la gota que está ENTRE el tejado y tu cara sigue viéndose (el depth solo descarta
        // lo que tiene algo DELANTE). Es lo único de "no llueve bajo cubierto" que falta.
        pp.skyVisibility = 1.0f;
        pp.timeSeconds = _planetarySystem ? _planetarySystem->simulationTime() : 0.0;
        pp.viewportHeightPx = f.renderH;
        if (m_shadows.skyMaskOn()) {             // fase C: cada gota mira si tiene algo ENCIMA
            pp.skyMask  = m_shadows.skyMaskTexture();
            pp.skySpace = m_shadows.skySpace();
        }
        m_precip.render(pp);

    }
}

void Application::passFluid(RenderFrame& f) {
#ifdef HARUKA_MOD_FLUIDS
    if (!m_editView.water) return;     // vista de edicion: sin agua
    // EL LÍQUIDO 3D: aquí, tras el terreno y el agua (`passPlanet`), con el target de escena y su
    // depth aún atados. En `passProps` lo pisaba el terreno, que va después y no lo veía: el líquido
    // es transparente y no escribe profundidad.
    if (World::Water::LiquidSea::enabled() && Settings::SettingsManager::get().graphics().liquid)
        if (RHI::Device* d = RHI::device()) m_liquidSea.draw(d->beginFrame(), liquidFrame((int)f.renderW, (int)f.renderH));
    // (Ríos, charcos y salpicaduras eran `FluidHost` — aguas someras + partículas PBF — por `FluidBridge`: quitados el 27-11. La lluvia,
    // los manantiales y las salpicaduras los lleva el líquido.)
#else
    (void)f;
#endif
}


void Application::passClouds(RenderFrame& f) {
    if (!m_editView.weather) return;   // vista de edicion: sin clima
    // --- NUBES VOLUMÉTRICAS ------------------------------------------------
    //
    // ⚠️ HERE, AFTER ALL GEOMETRY, with the scene depth by hand: the cloud is a body you can travel
    // through (if the camera is inside, the ray starts inside and visibility loss comes from the
    // integration), not a backdrop drawn in the sky pass that any object covers and has no interior.
    // --- LA PIRÁMIDE DE OCLUSIÓN (Renderer/DepthPyramid.h): con TODA la geometría ya en la profundidad y fuera de pase.
    // La leerán los recortes de un frame próximo (`m_frameView.occ`).
    if (m_depthPyramidInit && _camera && f.renderW > 0 && f.renderH > 0) {
        HARUKA_GPU_SCOPE("frame.occlusion.pyramid");
        if (RHI::Device* d = RHI::device()) {
            const glm::mat4 proj = _camera->getProjectionMatrix((float)f.renderW / (float)f.renderH);
            const glm::mat4 vpRot = proj * glm::mat4(glm::mat3(_camera->getViewMatrix()));
            m_depthPyramid.build(d->beginFrame(), f.sceneTargetPass, f.renderW, f.renderH, m_frameView, vpRot,
                                 (double)_camera->getNearPlane());
        }
        static int s_occLogN = 0;
        if (++s_occLogN % 300 == 0) {
            const uint64_t t = World::g_occlusionTested.exchange(0), c = World::g_occlusionCulled.exchange(0);
            HARUKA_LOGI("Oclusion", "ultimos 300 frames: %llu esferas mirando la oclusion, %llu tapadas (%.0f %%)",
                        (unsigned long long)t, (unsigned long long)c, t ? 100.0 * (double)c / (double)t : 0.0);
        }
    }
    // --- NUBES VOLUMÉTRICAS: el modulo (Renderer/CloudPass.h) hornea, marcha y compone ---------
    {
        Haruka::Renderer::CloudPass::Frame cf;
        cf.camera = _camera.get(); cf.planets = _planetarySystem.get(); cf.world = _worldSystem.get();
        cf.sceneTargetPass = f.sceneTargetPass;
        cf.width  = f.renderW;
        cf.height = f.renderH;
        cf.rainOverride = m_rainOverride; cf.windVec = m_sky.weather().windVec; cf.aerial = m_sky.weather().aerial;
#ifdef HARUKA_MOD_FLUIDS
        cf.dynamicWaterM3 = m_liquidSea.dynamicWaterM3();
#endif
        m_clouds.draw(cf);
    }
}

void Application::frameEnd(RenderFrame& f) {
    // Devolver la PANTALLA como framebuffer atado antes de salir. En GL `endRenderPass` es un
    // no-op, así que al terminar la escena sigue atado el FBO del último pase — con `_editorTarget`,
    // el RenderTarget del viewport. Quien nos llama (el IDE) dibuja su ImGui justo después dando por
    // hecho que el framebuffer es la pantalla: sin esto, el UI ENTERO se pinta dentro del target del
    // viewport y el backbuffer no lo escribe nadie, así que la ventana alterna entre dos buffers
    // viejos → parpadea entera.
    // El VIEWPORT lo deja el llamante: en modo editor `_window` es null y `width`/`height` son los
    // del viewport, no los de la ventana — fijarlo aquí sería adivinar. El IDE lo hace con el tamaño
    // real justo antes de su `glClear`.
    if (_editorTarget) {
        if (RHI::Device* dev = RHI::device()) {
            RHI::Context* ctx = dev->beginFrame();
            RHI::ClearValues keep; keep.clearColor = false; keep.clearDepth = false;
            ctx->beginRenderPass(RHI::RenderPassHandle{}, keep);   // id 0 = backbuffer (pantalla)
            ctx->endRenderPass();
        }
    }

    // Clean screenshot (no HUD): capture here, after the 3D scene is composited to
    // the screen but BEFORE ImGui draws over it.
    if (!_editorTarget) captureScreenshotIfPending((int)f.width, (int)f.height);

    if (_imguiCallback) {
        _imguiCallback();
    }

    // GPU timer disabled during RHI migration
}


// World PROPS (scatter, instanced pass, shadows, colliders) are `World::PropSystem`
// (World/Props/PropSystem.h).

// (El alambre de la malla de colision es `Renderer::CollisionWire`; las cuevas y el anillo del suelo
//  cercano, `World::VoxSystem`.)

Application::PropHit Application::breakPropAt(const glm::dvec3& center, double radius) {
    return m_props.breakAt(center, radius, _camera.get(), _planetarySystem.get(), getPhysicsEngineOrNull());
}

unsigned int Application::getMaterialTextureGL(const std::string& path) {
    RHI::TextureHandle tex = AppInternal::getOrLoadMaterialTexture(path);
    if (!RHI::valid(tex)) return 0;
    RHI::Device* dev = RHI::device();
    return dev ? dev->nativeTexture(tex) : 0;
}

void Application::renderMaterialPreview(const Components::MaterialComponent& material,
                                        Haruka::Renderer::RenderTarget& target) {
    RHI::Device* dev = RHI::device();
    if (!dev || !RHI::valid(target.getPass())) return;

    // PSO propio, no el de la escena: `m_scenePSO` alterna entre final.frag y preview.frag según los
    // ajustes de render del usuario, y una preview que cambia de aspecto al tocar un ajuste global
    // no sirve para juzgar un material. Éste se queda SIEMPRE en el look final.
    if (!RHI::valid(m_matPreviewPSO)) {
        const std::string vsPath = Renderer::Shader::baseDir() + "shaders/simple.vert";
        const std::string fsPath = Renderer::Shader::baseDir() + "shaders/final.frag";
        using V = Haruka::Renderer::Vertex;
        RHI::PipelineDesc pd;
        pd.vertexPath           = vsPath.c_str();
        pd.fragmentPath         = fsPath.c_str();
        pd.vertexLayout.strides = { (uint32_t)(sizeof(V)) };
        pd.vertexLayout.attributes = {
            { 0, (uint32_t)offsetof(V, Position),  RHI::Format::RGB32F },
            { 1, (uint32_t)offsetof(V, Normal),    RHI::Format::RGB32F },
            { 2, (uint32_t)offsetof(V, TexCoords), RHI::Format::RG32F  },
            { 3, (uint32_t)offsetof(V, Tangent),   RHI::Format::RGB32F },
            { 4, (uint32_t)offsetof(V, Bitangent), RHI::Format::RGB32F },
        };
        pd.topology     = RHI::PrimitiveTopology::Triangles;
        pd.depth.test   = true;  pd.depth.write = true;
        pd.blend.enable = false;
        pd.cull         = RHI::CullMode::Back;
        m_matPreviewPSO = dev->createPipeline(pd);
    }
    if (!RHI::valid(m_matPreviewPSO)) return;
    if (!RHI::valid(m_uboPerFrameH))
        m_uboPerFrameH = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(PerFrameUBOData), nullptr, RHI::BufferMemory::Dynamic);
    const RHI::BufferHandle perObjectUBO = m_scene.perObjectUBO();

    Renderer::Mesh* sphere = AppInternal::getPrimitiveMesh(Tools::PrimitiveType::SPHERE);
    if (!sphere) return;

    // Cámara e iluminación FIJAS: dos materiales solo se pueden comparar si se miran igual. La luz
    // de tres cuartos (arriba-izquierda-delante) es la que enseña a la vez el lado iluminado, el
    // terminador y el rim — que es donde se lee un material.
    // The primitive sphere has radius 1 and the FOV is 35°: at distance d it subtends asin(1/d), which must
    // fit in the 17.5° half-angle. 4.0 → 14.5°, with air around it.
    const float kDist = 4.0f;
    PerFrameUBOData f{};
    f.view       = glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0, 0, kDist), glm::vec3(0), glm::vec3(0, 1, 0))));
    f.projection = glm::perspective(glm::radians(35.0f), 1.0f, 0.05f, 100.0f);
    f.cameraPos  = glm::vec3(0, 0, kDist);
    f.sunDirection    = glm::normalize(glm::vec3(-0.45f, 0.65f, 0.62f));
    f.sunLightColor   = glm::vec3(1.0f, 0.97f, 0.92f);
    f.ambientStrength = 0.25f;
    f.enableHDR = 1; f.enableBloom = 0; f.enableSSAO = 0; f.enableIBL = 0; f.enableShadows = 0;
    f.moonDirection = glm::vec3(0, 1, 0); f.moonIntensity = 0.0f;
    f.moonLightColor = glm::vec3(0.0f);
    dev->updateBuffer(m_uboPerFrameH, 0, sizeof(f), &f);

    PerObjectUBOData o{};
    o.model = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -kDist));  // la view solo lleva rotación
    o.baseColorAndPlanetRadius = glm::vec4(material.albedo, 1.0f);
    o.planetCenterAndFlag      = glm::vec4(0.0f);
    o.materialEmission         = glm::vec4(material.emission, 0.0f);

    RHI::Context* ctx = dev->beginFrame();
    RHI::ClearValues clear;
    clear.clearColor = true;
    clear.color[0] = 0.09f; clear.color[1] = 0.10f; clear.color[2] = 0.12f; clear.color[3] = 1.0f;
    clear.clearDepth = true; clear.depth = 0.0f;   // reversed-Z
    ctx->beginRenderPass(target.getPass(), clear);
    ctx->bindPipeline(m_matPreviewPSO);

    int texMask = 0;
    auto bindSlot = [&](const char* key, uint32_t unit, int bit) {
        auto it = material.textures.find(key);
        if (it == material.textures.end() || it->second.empty()) return;
        RHI::TextureHandle tex = AppInternal::getOrLoadMaterialTexture(it->second);
        if (!RHI::valid(tex)) return;
        ctx->bindTexture(unit, tex);
        texMask |= bit;
    };
    bindSlot("albedo",    0, kTexAlbedo);
    bindSlot("normal",    1, kTexNormal);
    bindSlot("metallic",  2, kTexMetallic);
    bindSlot("roughness", 3, kTexRoughness);
    bindSlot("ao",        4, kTexAO);
    o.materialPBR = glm::vec4(material.metallic, material.roughness, material.ao, (float)texMask);
    dev->updateBuffer(perObjectUBO, 0, sizeof(o), &o);

    ctx->bindUniformBuffer(0, m_uboPerFrameH);
    ctx->bindUniformBuffer(1, perObjectUBO);
    sphere->drawRHI(*ctx);
    ctx->endRenderPass();

    // Devolver la pantalla: en GL el fin de pase no desata nada y quien llama (el editor) dibuja
    // su ImGui a continuación. Misma razón que en renderFrameContent.
    RHI::ClearValues keep; keep.clearColor = false; keep.clearDepth = false;
    ctx->beginRenderPass(RHI::RenderPassHandle{}, keep);
    ctx->endRenderPass();
}

// (Las entidades remotas en la escena son `Network::EntitySync`: Network/EntitySync.h.)

void Application::renderFrame() {
    auto now = std::chrono::high_resolution_clock::now();
    const std::chrono::duration<float> elapsed = now - _frameStart;
    _frameStart = now;

    deltaTime = elapsed.count();
    _lastFrameTimeMs = deltaTime * 1000.0f;

#ifdef HARUKA_NETWORK
    syncNetwork();
#endif

    // In standalone mode (run()), the main loop handles swap + FPS.
    // In editor mode (no _window), renderFrame() is called externally
    // and the editor manages the swap.
    buildRenderQueue();
    renderFrameContent();

    if (!_window) return; // editor path — caller handles swap

    if (RHI::device())
        RHI::device()->endFrame();

    _fpsFrameCount++;
    _fpsLastTime += deltaTime;
    if (_fpsLastTime >= 1.0) {
        _lastFps      = static_cast<float>(_fpsFrameCount / _fpsLastTime);
        _fpsFrameCount = 0;
        _fpsLastTime   = 0.0;
    }
}

void Application::requestScreenshot(const std::string& path) {
    m_screenshotPath    = path;
    m_screenshotPending = true;
}

void Application::captureScreenshotIfPending(int width, int height) {
    if (!m_screenshotPending || width <= 0 || height <= 0) return;
    m_screenshotPending = false;

    // ⚠️ THE SIZE COMES FROM THE REAL FRAMEBUFFER, NOT THE WINDOW: SDL's logical size and the
    // framebuffer's need not match (compositor scaling, HiDPI, a swapchain created at another size).
    // See docs/history/2026-08-29-capture-before-present-vulkan.md
    if (RHI::Device* dev = RHI::device()) {
        uint32_t fbw = 0, fbh = 0;
        dev->framebufferSize(fbw, fbh);
        if (fbw > 0 && fbh > 0) { width = (int)fbw; height = (int)fbh; }
    }

    // Read the composited back buffer (RGBA8), then flip rows (GL is bottom-up).
    std::vector<unsigned char> buf((size_t)width * height * 4);
    if (RHI::Device* dev = RHI::device()) {
        dev->readPixels(0, 0, width, height, RHI::Format::RGBA8, buf.data());
    }

    // ⚠️ THE FLIP IS OPENGL ONLY: GL's origin is BOTTOM-left; Vulkan images are top-down already.
    const bool flipRows = !RHI::device() || RHI::device()->backend() == RHI::Backend::OpenGL;
    std::vector<unsigned char> flipped((size_t)width * height * 4);
    const size_t stride = (size_t)width * 4;
    if (flipRows) {
        for (int y = 0; y < height; ++y)
            std::memcpy(&flipped[(size_t)y * stride], &buf[(size_t)(height - 1 - y) * stride], stride);
    } else {
        flipped = buf;
    }

    std::string path = m_screenshotPath;
    if (path.empty()) {
        std::time_t t = std::time(nullptr);
        const std::tm tm = Haruka::Platform::localTime(t);
        char name[64];
        std::strftime(name, sizeof(name), "screenshots/shot_%Y%m%d_%H%M%S.png", &tm);
        path = name;
    }

    if (IO::writePNG(path, width, height, 4, flipped.data()))
        std::cout << "[Application] Screenshot saved: " << path << std::endl;
    else
        std::cerr << "[Application] Screenshot FAILED: " << path << std::endl;
}


}} // namespace Haruka::Core
