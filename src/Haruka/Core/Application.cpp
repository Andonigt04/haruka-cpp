/**
 * @file Application.cpp
 * @brief Application — ciclo de vida y orquestación.
 *
 * Construcción y destrucción, carga de escena, arranque del sistema planetario,
 * aplicación de los ajustes gráficos, (re)creación de los FBO y el bucle
 * principal. El trabajo por frame vive en `ApplicationRender.cpp`, las cachés de
 * assets en `ApplicationAssets.cpp` y el puente de red en
 * `ApplicationNetwork.cpp`.
 *
 * Dos detalles del arranque que no se ven leyendo las llamadas:
 *
 * - Las variables de offload de GPU (`__NV_PRIME_RENDER_OFFLOAD`, `DRI_PRIME`) se
 *   ponen **antes** de crear el contexto. Después no tienen ningún efecto.
 * - El backend sale del ajuste gráfico, y `HARUKA_BACKEND=vulkan|opengl` lo fuerza
 *   sin tocar el ajuste guardado.
 */
#include "Haruka/Network/FieldEvent.h"
#include "Haruka/UI/WorldPanels.h"
#include "Application.h"
#include "Haruka/Core/Modules.h"
#include "ApplicationInternal.h"

#include "Haruka/RHI/RHIContext.h"

#include <iostream>
#include <algorithm>
#include <cstdio>     // fprintf — volcado HARUKA_PROF_LOG a stderr (visible con nivel INFO+)
#include <cstdlib>   // setenv/getenv — offload PRIME antes de crear el contexto GL
#include <cmath>
#include <csignal>
#include <atomic>
#include <thread>
#include <chrono>
#include <filesystem>
#include <cstring>

#include "Haruka/Core/Logger.h"
#include "Haruka/Core/BuildInfo.h"
#include "Haruka/Core/ProgressHook.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_opengl3.h>
#if __has_include(<vulkan/vulkan.h>)   // the Vulkan backend is optional (no SDK, no backend)
#  include <imgui_impl_vulkan.h>
#  define HARUKA_RHI_HAS_VULKAN 1
#endif

#include "Haruka/Renderer/MotorInstance.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/Renderer/Texture.h"
#include "Haruka/Core/Scene/SceneLoader.h"
#include "Haruka/Tools/ErrorReporter.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/Settings/SettingsManager.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Renderer/ResourceStore.h"
#include "Haruka/Core/Platform.h"   // last: <windows.h> on Windows

namespace Haruka { namespace Core {

int  Application::s_renderQualityPreset = 2;
bool Application::s_enableHDR = true;
bool Application::s_enableBloom = true;
bool Application::s_enableSSAO = true;
bool Application::s_enableIBL = true;
bool Application::s_enableShadows = true;
float Application::s_layerMaxDistance[6] = {
    0.0f,
    1.0e9f,  // layer 1: always
    1200.0f, // layer 2: lowest details
    3500.0f, // layer 3: medium details / clouds
    900.0f,  // layer 4: buildings
    300.0f   // layer 5: small props
};

static std::atomic<bool> g_sigintReceived{false};
static void handleSigint(int) { g_sigintReceived.store(true); }

Application::Application() : _window(nullptr) {
    _frameStart = std::chrono::high_resolution_clock::now();
    // Lo PRIMERO del log: sin saber contra que build se probo, un reporte de fallo no se puede
    // confirmar ni descartar. Va aqui y no tras la inicializacion porque si el arranque revienta es
    // cuando mas falta hace saber que binario reviento.
    HARUKA_LOGI("Haruka", "Haruka %s", buildString().c_str());
}

Application::~Application() {
    cleanup();
}

// Resolve a map reference to an actual file. Accepts a full path (used as-is) or
// a bare name/path without extension. Dev: prefer the readable .scene; release:
// fall back to the packed .hmap. So Init.cpp can ask for "scenes/main" and it
// works in both modes.
static std::string resolveScenePath(const std::string& ref) {
    namespace fs = std::filesystem;
    if (ref.empty()) return ref;
    // Already a concrete file that exists → use it.
    if (fs::exists(ref)) return ref;
    // Has an explicit extension we recognise but doesn't exist → try the sibling.
    auto tryExt = [&](const std::string& base) -> std::string {
        if (fs::exists(base + ".scene")) return base + ".scene"; // dev first
        if (fs::exists(base + ".hmap"))  return base + ".hmap";  // release
        return {};
    };
    // Strip a known extension to get the base name.
    std::string base = ref;
    for (const char* e : { ".scene", ".hmap" }) {
        size_t n = std::strlen(e);
        if (base.size() >= n && base.compare(base.size()-n, n, e) == 0) {
            base = base.substr(0, base.size()-n); break;
        }
    }
    std::string found = tryExt(base);
    return found.empty() ? ref : found;
}

void Application::loadScene(const std::string& scenePathRef) {
    _ownedScene = std::make_unique<Scene::SceneManager>();
    Scene::SceneLoader loader(*_ownedScene);

    const std::string scenePath = resolveScenePath(scenePathRef);
    if (!scenePath.empty() && loader.loadFromFile(scenePath)) {
        _currentScene = _ownedScene.get();
        if (_worldSystem) _worldSystem->syncFromScene(*_currentScene);
        initPlanetarySystem();
        std::cout << "[Application] Scene loaded: " << scenePath << std::endl;
        return;
    }

    _currentScene = _ownedScene.get();
    if (_worldSystem) _worldSystem->syncFromScene(*_currentScene);
    initPlanetarySystem();
    std::cout << "[Application] Using empty scene" << std::endl;
}

void Application::setEditorViewportSize(int w, int h) {
    m_editorViewportW = w;
    m_editorViewportH = h;
}

void Application::setCoverMaterials(World::GroundMaterial snow, World::GroundMaterial arid) {
    m_coverSnow = snow; m_coverArid = arid;
    if (_planetarySystem) _planetarySystem->setCoverMaterials(snow, arid);
}

void Application::configureGround(const World::Materials::GroundField::Config& c) {
    // Se guarda lo que pidió el juego: si aún no hay planeta, el campo queda SIN configurar (su radio es 0) y
    // `initPlanetarySystem` lo vuelve a aplicar cuando lo hay. Antes se quedaba con el radio de la Tierra.
    m_groundGiven = c; m_groundWasGiven = true;
    // El CIELO del campo: el clima del planeta, copiado y puesto a la hora de cada paso (función pura de semilla y
    // reloj: lo mismo que haría el nodo del dgs). Una copia por hilo para no tocar el clima que se dibuja.
    auto sky = [this](const glm::dvec3& dir, double t, const World::Materials::GroundField::ClimateSample& cl) {
        World::Materials::GroundField::SkySample s; s.tempC = cl.tempC;
        if (!_planetarySystem) return s;
        thread_local World::WeatherSystem w; thread_local uint32_t seed = 0; thread_local double at = -1e300;
        const World::WeatherSystem& src = _planetarySystem->weather();
        if (seed != src.seed() || !seed) { w = src; seed = src.seed(); at = -1e300; }
        if (t != at) { w.setTime(t); at = t; }
        const World::WeatherSample x = w.sampleAt(dir, cl.tempC, cl.humidity, cl.groundM, cl.water);
        s.tempC = x.tempC; s.snow = x.snowAmount(); s.rain = x.rainAmount();
        s.wind = x.wind;
        return s;
    };
    auto climate = [this](const glm::dvec3& dir) {
        return _planetarySystem ? _planetarySystem->groundClimateAt(dir) : World::Materials::GroundField::ClimateSample{};
    };
    World::Materials::GroundField::Config cfg = c;
    glm::dvec3 pc; double pr;
    if (_planetarySystem && _planetarySystem->getActivePlanet(pc, pr)) cfg.planetRadiusM = pr;   // tamaño de celda: pendientes
    m_groundField.configure(cfg, &m_materials, sky, climate);
    if (_planetarySystem) _planetarySystem->setGroundField(m_groundField.configured() ? &m_groundField : nullptr);
}

bool Application::groundAuthority() {
#ifdef HARUKA_NETWORK
    return !m_dgs.isConnected();
#else
    return true;
#endif
}

bool Application::groundEvent(const glm::dvec3& worldPos, uint8_t kind, World::Materials::MaterialId material, float amount) {
    if (!m_groundField.configured() || !_planetarySystem || !(amount > 0.0f)) return false;
    Network::FieldEvent e; e.magic = Network::kFieldEventMagic; e.kind = kind; e.material = material; e.amount = amount;
    if (kind != Network::FieldHeat && kind != Network::FieldDeposit) return false;
#ifdef HARUKA_NETWORK
    if (!groundAuthority()) {
        const double km = Haruka::Tools::Units::KM;
        const int32_t cx = (int32_t)std::floor(worldPos.x / km), cy = (int32_t)std::floor(worldPos.y / km), cz = (int32_t)std::floor(worldPos.z / km);
        const float local[3] = { (float)(worldPos.x - cx * km), (float)(worldPos.y - cy * km), (float)(worldPos.z - cz * km) };
        return m_dgs.sendAction(m_dgs.sessionId(), DGS::ACTION_INTERACT, 0, cx, cy, cz, local, 0, (const uint8_t*)&e, (uint16_t)sizeof e) != 0;
    }
#endif
    glm::dvec3 pc; double pr;
    if (!_planetarySystem->getActivePlanet(pc, pr)) return false;
    const uint64_t cell = m_groundField.cellOf(worldPos - pc);
    m_groundField.touch(cell, m_groundField.fieldStep() >= 0 ? m_groundField.fieldStep()
                                                              : m_groundField.stepAt(_planetarySystem->simulationTime()));
    if (kind == Network::FieldHeat) m_groundField.addHeat(cell, std::min(amount, Network::kFieldMaxHeatC));
    else                            m_groundField.deposit(cell, material, std::min(amount, Network::kFieldMaxDepositM));
    return true;
}

void Application::advanceGround() {
    if (!m_groundField.configured() || !_planetarySystem) return;
    const bool authority = groundAuthority();
    _planetarySystem->setGroundAuthority(authority);
    if (m_groundWasAuthority && !authority) m_groundField.clearCells();   // al conectarse: lo de la zona, no lo de aquí
    m_groundWasAuthority = authority;
#ifdef HARUKA_NETWORK
    // CONECTADO: el campo lo simula el nodo de la zona. Aquí solo se aplica lo que manda, sin dar pasos ni crear celdas.
    if (!authority) {
        size_t bad = 0;
        for (const auto& blob : m_dgs.takeFieldState()) if (!m_groundField.merge(blob.data(), blob.size())) ++bad;
        static size_t s_said = 0;
        if (bad && s_said++ < 4)
            HARUKA_LOGW("Suelo", "%zu trozos del campo rechazados: ¿la tabla de materiales del servidor es otra? (huella %016llx)",
                        bad, (unsigned long long)m_materials.fingerprint());
        if (m_groundField.version() != m_groundPackedVersion) { m_groundField.packGpu(m_groundPacked); m_groundPackedVersion = m_groundField.version(); }
        _planetarySystem->setGroundCoverData(&m_groundPacked);
        return;
    }
#endif
    // PRESUPUESTO EN MS, en lazo cerrado: cuántos pasos-de-celda caben se ajusta con lo medido. Lo que no cabe sigue
    // el frame siguiente desde donde quedó (el resultado no cambia: cada paso usa el cielo de su instante).
    const auto t0 = std::chrono::steady_clock::now();
    // 1) LO QUE SE VE: se materializan las celdas que ocupan al menos `m_groundCellPx` píxeles (decide el tamaño en
    //    pantalla, no un radio fijo). Más lejos el shader usa la estimación de partida, que es lo que tendría la celda
    //    al crearse. De cerca hacia fuera; las nuevas cuestan una muestra del terreno, así que paran a medio presupuesto.
    //    ⚠️ En red solo debe materializar quien manda (paso 5 de docs/guides/MATERIALES.md).
    glm::dvec3 pc; double pr;
    if (_camera && _planetarySystem->getActivePlanet(pc, pr)) {
        const glm::dvec3 cam(_camera->position);
        const glm::dvec3 up = glm::normalize(cam - pc);
        const double alt = std::max(glm::length(cam - pc) - pr, 0.0);
        const double cellM = pr * 1.5707963267948966 / double(1u << m_groundField.config().cellLevel);
        const double maxD = cellM / (std::max((double)m_groundCellPx, 1.0) * std::max(m_frameView.radPerPx, 1e-9));
        if (maxD > alt) {
            const int rings = std::min(96, (int)std::ceil(std::sqrt(maxD * maxD - alt * alt) / cellM));
            const glm::dvec3 e = glm::normalize(glm::cross(up, std::fabs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
            const glm::dvec3 n = glm::cross(up, e);
            const int64_t step = m_groundField.stepAt(_planetarySystem->simulationTime());
            const double k = cellM / pr;
            const size_t before = m_groundField.size();
            for (int r = 0; r <= rings; ++r) {
                for (int y = -r; y <= r; ++y) for (int x = -r; x <= r; ++x) {
                    if (std::max(std::abs(x), std::abs(y)) != r) continue;   // solo el borde del cuadrado r
                    m_groundField.touch(m_groundField.cellOf(up + (e * double(x) + n * double(y)) * k), step);
                }
                if (m_groundField.size() != before &&
                    std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count() > m_groundBudgetMs * 0.5f) break;
            }
        }
    }
    // 2) Avanzar con lo que quede del presupuesto.
    m_groundField.advance(_planetarySystem->simulationTime(), m_groundSteps);
    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (ms > m_groundBudgetMs * 1.2f && m_groundSteps > 16) m_groundSteps = m_groundSteps * 3 / 4;
    else if (ms < m_groundBudgetMs * 0.6f && m_groundSteps < (1u << 20)) m_groundSteps = m_groundSteps * 5 / 4 + 1;
    // 3) Para el terreno: se reempaqueta solo si algo cambió (la subida a la GPU es cada frame, en el renderizador).
    if (m_groundField.version() != m_groundPackedVersion) {
        m_groundField.packGpu(m_groundPacked);
        m_groundPackedVersion = m_groundField.version();
    }
    _planetarySystem->setGroundCoverData(&m_groundPacked);
}

void Application::initPlanetarySystem() {
    if (!_currentScene) return;

    _planetarySystem = std::make_unique<World::Planet::PlanetarySystem>();
    _planetarySystem->setMaterialTable(&m_materials);
    _planetarySystem->setCoverMaterials(m_coverSnow, m_coverArid);
    _planetarySystem->setGroundField(m_groundField.configured() ? &m_groundField : nullptr);
    _planetarySystem->init();
    if (m_groundWasGiven) configureGround(m_groundGiven);   // ahora sí hay planeta: su radio, no uno supuesto

    // Wire up planetary physics: la física solo conoce IWorldProvider (sin GL). Aquí se le inyecta
    // el adaptador CLIENTE sobre WorldSystem (gravedad + mar) + PlanetarySystem (altura del terreno).
#ifdef HARUKA_MOD_PHYSICS
    if (_physicsEngine) {
        _worldProvider = std::make_unique<World::WorldSystemProvider>(
            _worldSystem.get(), _planetarySystem.get());
        _physicsEngine->setWorldProvider(_worldProvider.get());
    }
#endif

    // Toda la interpretación escena→cuerpos celestes (planetas con terreno + cuerpos
    // con malla procedural como la Luna) vive en PlanetarySystem.
    _planetarySystem->buildFromScene(*_currentScene);
}

void Application::syncSceneIncludes() {
    if (!_currentScene) return;
    if (_currentScene->pumpIncludes() > 0 && _planetarySystem) _planetarySystem->addSceneShapes(*_currentScene);
}

void Application::applyGraphicsSettings() {
    const auto& g = Settings::SettingsManager::get().graphics();

    setRenderFeatureBloom(g.bloom);
    setRenderFeatureSSAO(g.ssao);
    setRenderFeatureShadows(g.shadowQuality != Haruka::Settings::ShadowQuality::Off);
    setRenderQualityPreset(static_cast<int>(g.shadowQuality)); // 0=Off/Low..3=High

    if (_camera)
        _camera->zoom = g.fov;

    if (_window) {
        SDL_GL_SetSwapInterval(g.vsync ? 1 : 0);   // solo ata a GL; Vulkan tiene su propio camino (abajo)
        // Vulkan does NOT obey SDL_GL_SetSwapInterval: the device (re)creates the swapchain when the
        // desired mode changes. `vsync=true` = MAILBOX (adaptive, no FIFO coupling to vblanks),
        // `false` = IMMEDIATE. See docs/history/2026-09-23-vulkan-vsync-ignored.md
        if (RHI::Device* dev = RHI::device())
            dev->setVsync(g.vsync);
        // Monitor objetivo: se resuelve por NOMBRE aqui y ahora (un indice de SDL no es estable al
        // reordenar monitores; un nombre desenchufado devuelve 0 → "auto" → el monitor de la ventana).
        // Se mueve la ventana antes de fullscreen en `setWindowMode`, o SDL llenaria el monitor
        // equivocado (la ventana todavia estaria en el anterior).
        const SDL_DisplayID selDisp = Haruka::Core::Window::displayForName(g.monitorName);
        _window->setWindowMode(static_cast<int>(g.windowMode), selDisp); // windowed / borderless / fullscreen

        // ── RESOLUCION ──────────────────────────────────────────────────────────────────────────
        //
        // ⚠️ EL DEFECTO ES LA NATIVA DEL MONITOR, y se resuelve AQUI porque antes no se puede:
        // `SDL_Init(SDL_INIT_VIDEO)` ocurre dentro de `Window::init`, despues de cargar el ini. Un
        // 0x0 guardado significa "primer arranque", no "auto": en cuanto se rellena, el ajuste es un
        // numero concreto y el combo lo enseña como cualquier otro.
        // `::SDL_Window`, con el `::`: dentro de `Haruka::Core` hay una declaracion adelantada del
        // mismo nombre y sin el prefijo se resuelve a esa, no al tipo real de SDL.
        if (::SDL_Window* w = _window->getNativeWindow()) {
            // `g` es const aqui (esta funcion solo APLICA ajustes). Resolver el defecto es lo unico
            // que los escribe, y va por el accesor mutable a proposito, para que se vea.
            auto& gw = Settings::SettingsManager::get().graphics();
            if (g.resolutionW <= 0 || g.resolutionH <= 0) {
                // Nativa del monitor ELEGIDO (no de donde este la ventana en ese momento): si el
                // usuario apunto a otro monitor, el "primer arranque" se resuelve contra el suyo.
                const SDL_DisplayID disp = selDisp ? selDisp : SDL_GetDisplayForWindow(w);
                if (const SDL_DisplayMode* dm = SDL_GetDesktopDisplayMode(disp)) {
                    gw.resolutionW = dm->w;
                    gw.resolutionH = dm->h;
                    HARUKA_LOGI("Settings", "resolucion sin fijar -> la del monitor: %dx%d",
                                dm->w, dm->h);
                }
            }
            // En pantalla completa manda el modo de video, no el tamaño de ventana: cambiarlo ahi
            // pelearia con SDL y dejaria la ventana de un tamaño y el swapchain de otro.
            if (g.windowMode != Haruka::Settings::WindowMode::Fullscreen &&
                gw.resolutionW > 0 && gw.resolutionH > 0) {
                int cw = 0, ch = 0;
                SDL_GetWindowSize(w, &cw, &ch);
                if (cw != gw.resolutionW || ch != gw.resolutionH)
                    SDL_SetWindowSize(w, gw.resolutionW, gw.resolutionH);
            }
        }
    }

    // Texture quality → anisotropic filtering + mip LOD bias. Low trades sharpness
    // for fill-rate (positive bias = blurrier mips); Ultra = max anisotropy, sharp.
    // Applies to textures loaded after this call (see Texture::setQuality).
    switch (g.textureQuality) {
        case Haruka::Settings::TextureQuality::Low:    Renderer::Texture::setQuality(1.0f,  +1.0f); break;
        case Haruka::Settings::TextureQuality::Medium: Renderer::Texture::setQuality(4.0f,   0.0f); break;
        case Haruka::Settings::TextureQuality::High:   Renderer::Texture::setQuality(8.0f,   0.0f); break;
        case Haruka::Settings::TextureQuality::Ultra:  Renderer::Texture::setQuality(16.0f, -0.5f); break;
    }
}

void Application::init(Scene::SceneManager& scene) {
    _currentScene = &scene;
    applyGraphicsSettings();

    if (!_worldSystem) {
        _worldSystem = std::make_unique<World::WorldSystem>();
        _worldSystem->init();
    }
    _worldSystem->syncFromScene(scene);

#ifdef HARUKA_MOD_PHYSICS
    if (!_physicsEngine) {
        _physicsEngine = std::make_unique<Physics::PhysicsEngine>();
        // Las tareas de fondo de la física (la malla del suelo) van al pool CENTRAL. La física no
        // puede llamarlo sola: es una biblioteca aparte que también usa el servidor sin el motor.
        _physicsEngine->setTaskRunner([](std::function<void()> task, bool urgent) {
            Haruka::Core::Jobs::jobs().submit(urgent ? Haruka::Core::Jobs::Priority::Frame : Haruka::Core::Jobs::Priority::Streaming,
                                        std::move(task));
        });
    }
#endif

    if (!_camera) {
        glm::vec3 camStart(0.0f, 0.0f, 5.0f);
        for (const auto& objPtr : scene.getAllObjects()) {
            if (!objPtr || objPtr->type != "Camera") continue;
            camStart = glm::vec3(objPtr->position);
            break;
        }
        _camera = std::make_unique<Camera>(camStart);
    }

    // SISTEMA PLANETARIO. Estaba solo en loadScene(), así que quien entra por init() —el EDITOR, que
    // trae su propia SceneManager— se quedaba con `_planetarySystem` nulo. Y de él cuelga casi todo
    // lo que se ve: el pase de CIELO, el terreno y los SimplePlanet están todos dentro de
    // `if (_planetarySystem)`. Con una escena que tuviera un planeta, el viewport del IDE no
    // mostraba NADA y no había error que lo dijera. El IDE no puede llamarlo él: no sabe qué es un
    // planeta a propósito — la interpretación escena→cuerpos celestes es del motor.
    initPlanetarySystem();

    Renderer::MotorInstance::getInstance().setApplication(this);
    Renderer::MotorInstance::getInstance().setScene(_currentScene);
    Renderer::MotorInstance::getInstance().setCamera(_camera.get());
}

void Application::recreateFBOs(int newWidth, int newHeight) {
    _window->setWidth(newWidth);
    _window->setHeight(newHeight);

    uint32_t width = _window->getWidth();
    uint32_t height = _window->getHeight();

    // 1. Update the viewport via RHI
    if (RHI::Device* dev = RHI::device())
        if (auto* c = dev->beginFrame())        // beginFrame() puede devolver null (VK: sin swapchain/imagen aún)
            c->setViewport(0, 0, (int)width, (int)height);

    // 3. Recreate lighting + post-processing buffers
    _hdr = std::make_unique<Renderer::HDR>(width, height);
    _bloom = std::make_unique<Renderer::Bloom>(width, height);

    // 4. Recreate SSAO (needs the new size for its noise and samples)
    if (_ssao) {
        _ssao = std::make_unique<Renderer::SSAO>(width, height);
    }

    // 5. Update the camera projection matrix
    if (_camera) {
        _camera->setAspectRatio((float)width / (float)height);
    }
}

void Application::cleanup() {
    if (m_cleanedUp) return;
    m_cleanedUp = true;

    AppInternal::g_sceneRenderQueue.clear();

#ifdef HARUKA_NETWORK
    m_dgs.disconnect();
#endif

    Renderer::MotorInstance::getInstance().clear();

    _currentScene = nullptr;
    _ownedScene.reset();

    UI::WorldPanels::get().shutdown();   // contextos de ImGui y GPU de los paneles del mundo
    // ⚠️ PROPS BEFORE THE PLANET: their reseed thread reads the planet (density maps, height) and
    // `shutdown` waits for it. The device is still alive here, so releasing their GPU is fine too.
    // See docs/history/2026-07-17-shutdown-order.md
    m_props.shutdown();

    // ⚠️ THE LIQUID HANDS THE WATER BACK BEFORE THE PLANET IS DESTROYED (`setWaterOwner({})`).
    // `disable` is idempotent; its buffers go further down.
    m_liquidSea.disable();
#ifdef HARUKA_MOD_PHYSICS
    _physicsEngine.reset();
#endif
    _planetarySystem.reset();
    _worldSystem.reset();
    _raycastSystem.reset();

    m_uboPerFrameH.reset(); m_matPreviewPSO.reset();

    // Release ALL GL-owned resources before the context is destroyed.
    // Members not explicitly reset here would run their destructors AFTER
    // _window->shutdown() destroys the GL context, corrupting the heap.
    _lampShader.reset();
    _geomShader.reset();
    _ssaoShader.reset();
    _lightShader.reset();
    _flatShader.reset();
    _cascadeShadowShader.reset();
    m_post.shutdown();    // bloom + present + target de escena (Renderer/PostPass.h)
    m_markField.shutdown(); m_markFieldInit = false;
    m_pushField.shutdown(); m_pushFieldInit = false;   // el campo de empuje, con el RHI vivo
    m_depthPyramid.shutdown(); m_depthPyramidInit = false;   // la oclusión (Hi-Z): sus recursos GPU, con el RHI vivo

    // Render-pipeline objects with GL resources in their destructors
    _hdr.reset();
    _bloom.reset();
    _ssao.reset();
    _ibl.reset();
    _pointShadow.reset();
    m_scene.shutdown();
    m_props.shutdown();   // (ya hecho antes del planeta; idempotente)
    m_clouds.shutdown();  // idem las nubes (y espera al horneado del cielo si esta en vuelo)
#ifdef HARUKA_MOD_FLUIDS
    m_liquidSea.shutdown();  // el líquido: sus buffers son del device, que se destruye abajo
#endif
    m_wire.shutdown();
    m_sky.shutdown();
    m_skyLight.shutdown();
    _cascadedShadow.reset();

    // Render targets (own FBOs / textures)

    // Primitive meshes (own VAOs / VBOs)
    for (auto& lod : sphereLOD) lod.reset();

    // Free GL-owning caches (model cache + primitive meshes created on demand)
    AppInternal::cleanupGLStatics();

    // RHI SHUTDOWN — order matters:
    //  1) setDevice(nullptr): later resource destructors (Mesh/Texture call device()->destroy()) become
    //     no-ops instead of calling a virtual on a dead device (the pool sweep below frees their objects).
    //  2) _device.reset() HERE, not in ~Application(): the GL context must still be alive for glDelete*.
    // The CPU<->GPU store is emptied with the device STILL ALIVE. See docs/history/2026-07-17-shutdown-order.md
    Haruka::Renderer::resources().clear();
    Haruka::RHI::setDevice(nullptr);
    _device.reset();

    if (_window) {
        _window->shutdown();
    }

    if (SDL_WasInit(SDL_INIT_VIDEO)) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
}

bool Application::runDebugClientIfRequested(int argc, char** argv) {
    bool asked = false;
    for (int i = 1; i < argc; ++i) if (std::strcmp(argv[i], "--debug-client") == 0) asked = true;
    if (!asked) return false;
#ifdef HARUKA_NETWORK
    Haruka::Network::DebugClientConfig cfg;
    Haruka::Network::debugClientFromArgs(argc, argv, cfg);
    HARUKA_LOGI("DebugClient", "observando el clúster en %s:%d (token %s, chunk %.0f m)",
                cfg.headHost.c_str(), cfg.headPort, cfg.token.empty() ? "SIN FIJAR" : "fijado", cfg.chunkSize);
    m_debugClient = std::make_unique<Haruka::Network::DebugClient>(cfg);
    _gameInterface = nullptr;   // sin juego: es una vista del clúster, no una partida
    run("");                    // escena vacía: sin planeta que generar
    m_debugClient.reset();
#else
    std::fprintf(stderr, "--debug-client: este motor se compiló sin HARUKA_NETWORK (cmake -DHARUKA_NETWORK=ON)\n");
#endif
    return true;
}

void Application::run(const std::string& startScenePath, bool headless) {
    m_headless = headless;
    uint32_t _width = 1280;
    uint32_t _height = 720;

    // Asset root for STANDALONE games (the IDE sets it explicitly with Shader::setBaseDir, it does not
    // use Application::run). Without it `shaderIncludeDir()` is EMPTY and the planet shaders' #includes
    // ("lib/terrain_material.glsl") do not resolve. Only if nobody set it already (a game may set its
    // own root BEFORE run()).
    if (Haruka::Renderer::Shader::baseDir().empty()) {
        const std::filesystem::path exeDir = Haruka::Platform::executablePath().parent_path();
        if (!exeDir.empty()) {
            Haruka::Renderer::Shader::setBaseDir((exeDir / "assets/").string().c_str());
        } else {
            Haruka::Renderer::Shader::setBaseDir("assets/");
        }
    }

    // ImGui window + settings ANTES de crear la ventana y el device: el backend RHI se elige por el
    // setting persistente RenderBackend (settings → imgui.ini). Hace falta conocer el backend ANTES
    // de crear la ventana para elegir su flag: GL (SDL_WINDOW_OPENGL) o Vulkan (SDL_WINDOW_VULKAN).
    // SettingsManager::init lee ese ini vía ImGui, así que el contexto ImGui se crea aquí (el init
    // del RENDERER de ImGui —GL— va tras el device, que es lo que depende del contexto GL real).
    bool useVulkan = false;
    if (!m_headless) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::StyleColorsDark();
        // ⚠️ VARIOS JUEGOS EN LA MISMA MAQUINA: `HARUKA_INI=<ruta>` da a cada instancia su PROPIO
        // imgui.ini. Sin él, los ajustes (resolucion, backend, bindings) de una instancia pisan a los
        // de la otra en el mismo archivo y se pisan entre si al guardar. Con él, cada ventana tiene
        // su config y las cierras sin romperle la resolucion a la vecina.
        const char* iniPath = std::getenv("HARUKA_INI");
        Settings::SettingsManager::get().init(iniPath && *iniPath ? iniPath : "imgui.ini");   // → m_graphics.renderBackend
        useVulkan = Settings::SettingsManager::get().graphics().renderBackend
                    == Haruka::Settings::RenderBackend::Vulkan;

        // `HARUKA_BACKEND=vulkan|opengl` fuerza el backend para ESTA ejecución sin tocar los
        // ajustes. Existe para poder COMPARAR los dos backends sin editar `imgui.ini` y acordarse
        // de deshacerlo.
        //
        // ⚠️ APPLIED HERE, BEFORE CREATING THE WINDOW, and that position is mandatory: the window type
        // (`SDL_WINDOW_VULKAN` vs `SDL_WINDOW_OPENGL`) comes from `useVulkan`. See docs/history/2026-08-17-backend-override-after-window.md
        if (const char* be = std::getenv("HARUKA_BACKEND")) {
            if (!std::strcmp(be, "vulkan") || !std::strcmp(be, "vk")) {
                useVulkan = true;
                HARUKA_LOGI("RHI", "HARUKA_BACKEND=vulkan -> backend forzado (el ajuste no se toca)");
            } else if (!std::strcmp(be, "opengl") || !std::strcmp(be, "gl")) {
                useVulkan = false;
                HARUKA_LOGI("RHI", "HARUKA_BACKEND=opengl -> backend forzado (el ajuste no se toca)");
            } else {
                HARUKA_LOGW("RHI", "HARUKA_BACKEND='%s' no reconocido (usa 'vulkan' u 'opengl')", be);
            }
        }

        // ── ELEGIR GPU TAMBIÉN EN OPENGL: offload PRIME ─────────────────────────────────────────
        //
        // OpenGL no permite elegir adaptador desde la API, pero SÍ desde el entorno — y tiene que
        // estar puesto ANTES de que se cree el contexto, porque el driver lo lee al inicializarse.
        // Este hueco (ajustes ya cargados, ventana todavía no) es el único sitio donde cabe.
        //
        // Sin esto, en un portátil híbrido el juego corre siempre en la integrada y el desplegable
        // de tarjeta gráfica no puede hacer nada: se elige la dedicada y no pasa nada.
        //
        // Solo se toca el entorno si el usuario eligió explícitamente: sin elección no se fuerza
        // nada y manda la configuración del sistema, que es lo que espera quien no lo ha tocado.
        // Y NO se pisa una variable que ya venga puesta desde fuera — quien arranca con
        // `__NV_PRIME_RENDER_OFFLOAD=1` a mano está diciendo algo más específico que el ajuste.
        // ── LA GPU "AUTOMATICA" SE RESUELVE A UN NOMBRE, NO ES UNA ENTRADA DEL COMBO ────────────
        //
        // ⚠️ SAME RULE AS THE RESOLUTION: the setting is always a concrete card and the combo lists only
        // real cards, so the player can see which GPU they play on. Resolved BEFORE creating the device so
        // the value written is THE ONE USED, with the automatic rule: the dedicated card if any.
        {
            auto& gw = Settings::SettingsManager::get().graphics();
            const auto ads = Haruka::RHI::Device::enumerateAdapters(
                useVulkan ? Haruka::RHI::Backend::Vulkan : Haruka::RHI::Backend::OpenGL, nullptr);
            // Tambien se re-resuelve si el nombre guardado ya no existe: al cambiar de maquina o de
            // drivers, dejar el combo enseñando una tarjeta que no esta seria peor que no enseñar
            // nada, porque parece elegida y no lo esta.
            bool present = false;
            if (!gw.preferredGpus.empty() && !gw.preferredGpus[0].empty())
                for (const auto& a : ads)
                    if (a.name == gw.preferredGpus[0]) { present = true; break; }
            if (!present && !ads.empty()) {
                size_t pick = 0;
                for (size_t i = 0; i < ads.size(); ++i) if (ads[i].discrete) { pick = i; break; }
                if (gw.preferredGpus.empty()) gw.preferredGpus.emplace_back();
                gw.preferredGpus[0] = ads[pick].name;
                HARUKA_LOGD("RHI", "GPU sin fijar -> la que elegiria la automatica: '%s'%s",
                            ads[pick].name.c_str(), ads[pick].discrete ? " [dedicada]" : "");
            }
        }

        const auto& gpus = Settings::SettingsManager::get().graphics().preferredGpus;
        if (!useVulkan && !gpus.empty() && !gpus[0].empty()) {
            std::string want = gpus[0];
            std::transform(want.begin(), want.end(), want.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
            const bool isNvidia = want.find("nvidia")  != std::string::npos
                               || want.find("geforce") != std::string::npos
                               || want.find("rtx")     != std::string::npos
                               || want.find("gtx")     != std::string::npos;
            if (isNvidia) {
                // Offload PRIME de NVIDIA, tal como lo documenta el propio driver.
                Haruka::Platform::setEnvDefault("__NV_PRIME_RENDER_OFFLOAD", "1");
                Haruka::Platform::setEnvDefault("__GLX_VENDOR_LIBRARY_NAME", "nvidia");
                HARUKA_LOGI("RHI", "GPU '%s': activado offload PRIME de NVIDIA para el contexto GL",
                            gpus[0].c_str());
            } else if (!std::getenv("DRI_PRIME")) {
                // Mesa (AMD/Intel): DRI_PRIME=1 pide la NO predeterminada. Es lo único que Mesa
                // ofrece sin conocer el id PCI, así que solo se pone si NO se pidió una NVIDIA.
                Haruka::Platform::setEnvDefault("DRI_PRIME", "1");
                HARUKA_LOGI("RHI", "GPU '%s': DRI_PRIME=1 para el contexto GL", gpus[0].c_str());
            }
        }
    }

    _window = std::make_unique<Haruka::Core::Window>(
        Haruka::Core::WindowProps("Survival", _width, _height, "assets/icons/icon.png")
    );
    if (m_headless) {
        if (!_window->initHeadless()) {
            HARUKA_MOTOR_ERROR(Tools::ErrorCode::WINDOW_CREATION_FAILED, "Failed to initialize headless Window system.");
            return;
        }
    } else if (!_window->init(useVulkan)) {
        HARUKA_MOTOR_ERROR(Tools::ErrorCode::WINDOW_CREATION_FAILED, "Failed to initialize Window system.");
        return;
    }

    // RHI: crea el device sobre la ventana. Con backend GL la Window/GLDevice crea el contexto GL
    // correspondiente; con Vulkan la ventana es Vulkan-only (SDL_WINDOW_VULKAN) y el VKDevice crea
    // surface/swapchain. Lo publicamos como device global para que los wrappers (Texture, …) lo usen.
    //
    // El backend se elige por el setting ya cargado arriba. Cambiarlo REQUIERE REINICIAR (el
    // device se crea aquí, una vez). Vulkan cae a OpenGL si no está o si falla al inicializar.
    const auto& gfx = Settings::SettingsManager::get().graphics();
    // Sigue a `useVulkan` (ya con el override aplicado), NO al ajuste: la ventana se creó con ese
    // criterio y device y ventana tienen que ser del mismo backend.
    const Haruka::RHI::Backend requestedBackend =
        useVulkan ? Haruka::RHI::Backend::Vulkan : Haruka::RHI::Backend::OpenGL;

    // La GPU preferida sale del mismo ajuste, y viaja como LISTA de nombres (ver
    // `GraphicsSettings::preferredGpus`). Vacía = automática. En OpenGL se ignora: la API no permite
    // elegir adaptador, y el panel de ajustes lo dice en vez de fingir que sí.
    _device = Haruka::RHI::Device::create(requestedBackend, _window->getNativeWindow(),
                                          gfx.preferredGpus);
    if (!gfx.preferredGpus.empty() && !gfx.preferredGpus[0].empty())
        HARUKA_LOGD("RHI", "GPU preferida por ajuste: '%s'%s", gfx.preferredGpus[0].c_str(),
                    requestedBackend == Haruka::RHI::Backend::OpenGL
                        ? " (IGNORADA: OpenGL no permite elegir adaptador)" : "");
    Haruka::RHI::setDevice(_device.get());

    // ── QUE LA VENTANA NO PAREZCA MUERTA MIENTRAS SE HORNEA EL PLANETA ──────────────────────────
    //
    // Crear o cargar un mundo con caché fría son ~21 s en el HILO PRINCIPAL (medido: bioma 14,8 s,
    // altura 2,7 s, escribir los PNG 3,4 s). Sin nadie vaciando la cola de SDL el compositor deja
    // de recibir respuesta y marca la ventana como "no responde" — el usuario lo describía como
    // "se queda congelada al darle a cargar o crear mundo". Este enganche solo RESPONDE al sistema:
    // no repinta (eso exige una pantalla de carga de verdad) y no acelera nada.
    //
    // Se guarda el id del hilo que instala: `reportProgress` solo debe llegar aquí desde el hilo
    // principal, y comprobarlo es más barato que descubrir un cuelgue de SDL desde un trabajador.
    if (!m_headless) {
        const std::thread::id mainThread = std::this_thread::get_id();
        progressHook() = [mainThread](const char* stage, float frac) {
            if (std::this_thread::get_id() != mainThread) return;
            SDL_PumpEvents();
            // El log va MUY espaciado a propósito: es una señal de vida para quien mira la consola,
            // no una barra de progreso. Una línea por segundo y por etapa.
            static std::chrono::steady_clock::time_point last{};
            const auto now = std::chrono::steady_clock::now();
            if (now - last > std::chrono::seconds(1)) {
                last = now;
                if (frac >= 0.0f) HARUKA_LOGI("Bake", "%s: %.0f %%", stage, frac * 100.0f);
                else              HARUKA_LOGI("Bake", "%s...", stage);
            }
        };
    }

    // ── QUÉ GPUs VE EL SISTEMA ──────────────────────────────────────────────────────────────────
    //
    // Se lista al arrancar y no solo al abrir el panel: "mi tarjeta no sale en la lista" es una
    // pregunta que se contesta con esta línea en el log, sin tener que reproducir nada ni abrir la
    // UI. Marca cuál es dedicada y cuál coincide con lo elegido.
    if (!m_headless) {
        const auto adapters = Haruka::RHI::Device::enumerateAdapters(
            requestedBackend, _window->getNativeWindow());
        for (size_t i = 0; i < adapters.size(); ++i)
            HARUKA_LOGD("RHI", "  GPU detectada [%zu] %s%s", i, adapters[i].name.c_str(),
                        adapters[i].discrete ? "  [dedicada]" : "");
        if (adapters.size() <= 1)
            HARUKA_LOGD("RHI", "  (solo una GPU listada: sin Vulkan disponible no se pueden "
                               "enumerar adaptadores y solo se ve la que ya usa el contexto)");
    }

    // Log del backend ACTIVO vs SOLICITADO → deja claro si corre directo o cayó al fallback.
    if (_device) {
        auto beName = [](Haruka::RHI::Backend b) {
            return b == Haruka::RHI::Backend::OpenGL ? "OpenGL" : "Vulkan";
        };
        if (_device->backend() == requestedBackend)
            HARUKA_LOGI("RHI", "Backend activo: %s (solicitado, sin fallback).", beName(_device->backend()));
        else
            HARUKA_LOGW("RHI", "Backend activo: %s (FALLBACK desde %s).",
                        beName(_device->backend()), beName(requestedBackend));
    } else {
        HARUKA_LOGW("RHI", "No hay device — el motor correrá por las rutas GL directas de compatibilidad.");
    }

    // ImGui — renderer GPU. OpenGL → impl GL (necesita un contexto GL real). Vulkan → ImGui_ImplVulkan
    // (fase 7): el device lo inicia (render pass/framebuffers propios + backend de ImGui) y la UI se
    // graba en el command buffer del frame ANTES de presentar (ver VKDevice::endFrame/drawImgui).
    if (!m_headless && _device && _device->backend() == Haruka::RHI::Backend::OpenGL) {
        ImGui_ImplSDL3_InitForOpenGL(_window->getNativeWindow(), SDL_GL_GetCurrentContext());
        ImGui_ImplOpenGL3_Init("#version 450");
        m_imguiGL = true;
    } else if (!m_headless && _device && _device->backend() == Haruka::RHI::Backend::Vulkan) {
        ImGui_ImplSDL3_InitForVulkan(_window->getNativeWindow());
        m_imguiVK = _device->initUi();
        if (!m_imguiVK)
            HARUKA_LOGW("RHI", "initUi() Vulkan falló — la UI no se dibujará.");
    } else {
        HARUKA_LOGW("RHI", "ImGui sin renderer backend inicializado para este modo.");
    }

    loadScene(startScenePath);
    init(*_currentScene);

    if (_gameInterface && _gameInterface->onInit) {
        _gameInterface->onInit(_currentScene);
    }

    // Re-apply graphics settings after game code has loaded its .ini
    applyGraphicsSettings();

    std::signal(SIGINT,  handleSigint);
    std::signal(SIGTERM, handleSigint);

    // `HARUKA_SHOT_AFTER=<segundos>[,ruta.png]`: espera a que el mundo esté cargado, captura un
    // frame limpio (sin HUD) y SALE. Existe para poder COMPARAR backends: el arranque en frío ronda
    // el minuto y el backend solo se elige al inicio, así que sin esto "¿se ve igual en Vulkan que
    // en OpenGL?" no es una pregunta que se pueda contestar con una medida — solo de memoria.
    // Junto con `HARUKA_BACKEND` da dos PNG comparables del mismo escenario.
    double shotAfterS = -1.0;
    std::string shotPath;
    if (const char* sa = std::getenv("HARUKA_SHOT_AFTER")) {
        const std::string s(sa);
        const size_t comma = s.find(',');
        shotAfterS = std::atof(s.substr(0, comma).c_str());
        if (comma != std::string::npos) shotPath = s.substr(comma + 1);
        HARUKA_LOGI("Shot", "HARUKA_SHOT_AFTER=%.1f s -> captura y salida%s%s",
                    shotAfterS, shotPath.empty() ? "" : " -> ", shotPath.c_str());
    }
    const auto shotT0 = std::chrono::steady_clock::now();
    bool shotRequested = false, shotDone = false;

    bool running = true;
    while (running) {
        if (g_sigintReceived.load()) { running = false; continue; }

        if (shotAfterS > 0.0) {
            const double elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - shotT0).count();
            // Dos fases: primero se PIDE la captura, y solo se sale en la vuelta SIGUIENTE — la
            // captura ocurre dentro del render del frame, así que salir en la misma iteración
            // dejaría el PNG a medias o sin escribir.
            if (!shotRequested && elapsed >= shotAfterS) {
                requestScreenshot(shotPath);
                shotRequested = true;
            } else if (shotRequested && !shotDone) {
                shotDone = true;
            } else if (shotDone) {
                HARUKA_LOGI("Shot", "captura hecha, saliendo");
                running = false;
                continue;
            }
        }

        auto now = std::chrono::high_resolution_clock::now();
        deltaTime        = std::chrono::duration<float>(now - _frameStart).count();
        // ⚠️ TWO dt: `_lastFrameTimeMs` is stored UNCLAMPED (it is the MEASUREMENT, for the F5 overlay,
        // `HARUKA_FRAMELOG` and the probe) and `deltaTime` is clamped (it is the SIMULATION: a network stall
        // must not explode the physics). Clamping first would hide real hitches >100 ms from the meter.
        _lastFrameTimeMs = deltaTime * 1000.0f;
        deltaTime        = std::min(deltaTime, 0.1f); // cap: network stalls can't explode physics
        _frameStart      = now;

        // ── SONDA DE TIEMPO DE FRAME (HARUKA_FRAMELOG=1) ────────────────────────────────────────
        //
        // El overlay muestra el frame actual, que es lo que sirve jugando. Pero para comparar DOS
        // versiones de un shader hace falta un número estable y sin nadie mirando la pantalla, y no
        // había ninguno: cualquier afirmación de "esto cuesta poco" salía de la intuición. Media y
        // PERCENTIL 95 sobre una ventana de 3 s — el p95 es el que delata un coste que solo aparece
        // en ciertos ángulos, que es justo como se comporta el terreno.
        static const bool s_frameLog = std::getenv("HARUKA_FRAMELOG") != nullptr;
        if (s_frameLog) {
            static std::vector<float> win;
            static auto t0 = std::chrono::steady_clock::now();
            win.push_back(_lastFrameTimeMs);
            if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(3)) {
                std::vector<float> srt = win;
                std::sort(srt.begin(), srt.end());
                double sum = 0.0;
                for (float v : srt) sum += v;
                HARUKA_LOGI("Perf", "%zu frames en 3 s · media %.2f ms · p95 %.2f ms · peor %.2f ms"
                            " · fisica (ultimo frame) %.2f ms",
                            srt.size(), sum / (double)srt.size(),
                            srt[(size_t)((double)srt.size() * 0.95)], srt.back(),
                            physicsFrameMs());
                // EL ORQUESTADOR, en el juego de verdad: sin esto el log callaba igual si funcionaba
                // que si no. Lo que promete es que un trabajo de FRAME no espera detrás de los de
                // fondo: `espera max` por prioridad es la cifra que lo comprueba.
                {
                    auto& js = Haruka::Core::Jobs::jobs();
                    const Haruka::Core::Jobs::JobStats st = js.stats();
                    static uint64_t s_prev[Haruka::Core::Jobs::kPriorityCount] = {};
                    uint64_t d[Haruka::Core::Jobs::kPriorityCount];
                    for (int p = 0; p < Haruka::Core::Jobs::kPriorityCount; ++p) { d[p] = st.executed[p] - s_prev[p]; s_prev[p] = st.executed[p]; }
                    static uint64_t s_prevHelpers = 0;
                    const uint64_t dh = st.helpers - s_prevHelpers; s_prevHelpers = st.helpers;
                    HARUKA_LOGI("Jobs", "pool %u hilos (+%u dedicados) · hechos frame/stream/fondo %llu/%llu/%llu"
                                " · en cola %zu/%zu/%zu · espera max %.2f/%.2f/%.2f ms · pico %u a la vez"
                                " · ayudantes de parallelFor %llu (espera max %.2f ms)",
                                st.workers, st.dedicated,
                                (unsigned long long)d[0], (unsigned long long)d[1], (unsigned long long)d[2],
                                st.queued[0], st.queued[1], st.queued[2],
                                st.maxWaitMs[0], st.maxWaitMs[1], st.maxWaitMs[2], st.peakActive,
                                (unsigned long long)dh, st.helperMaxWaitMs);
                    js.resetWindow();
                    const Haruka::Renderer::ResourceStats rs = Haruka::Renderer::resources().stats();
                    static uint64_t s_up = 0, s_del = 0;
                    HARUKA_LOGI("Jobs", "recursos %zu · subidas %llu · pendientes %zu · por destruir %zu · destruidos %llu",
                                rs.resources, (unsigned long long)(rs.uploads - s_up), rs.pendingUploads,
                                rs.graveyard, (unsigned long long)(rs.destroyed - s_del));
                    s_up = rs.uploads; s_del = rs.destroyed;
                }
                win.clear();
                t0 = std::chrono::steady_clock::now();
            }
        }

        uint32_t lastWidth  = _window->getWidth();
        uint32_t lastHeight = _window->getHeight();

        // Headless: no window events, just yield
        if (m_headless) {
            SDL_DelayNS(16666666); // ~60 fps pacing
        } else {
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                bool consumed = false;
                if (_gameInterface && _gameInterface->onEvent)
                    consumed = _gameInterface->onEvent(&event);
                if (!consumed && (m_imguiGL || m_imguiVK))
                    ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT) running = false;
#ifdef HARUKA_NETWORK
                if (m_debugClient && event.type == SDL_EVENT_MOUSE_WHEEL && !ImGui::GetIO().WantCaptureMouse)
                    m_debugClient->onScroll(event.wheel.y);
#endif
                if (event.type == SDL_EVENT_WINDOW_RESIZED) {
                    // ⚠️ EN PÍXELES, NO EN UNIDADES LÓGICAS. `event.window.data1/2` traen el tamaño
                    // LÓGICO, y con escalado del compositor (Wayland fraccional, HiDPI) no coincide
                    // con el del framebuffer. El swapchain de Vulkan se crea con el tamaño en
                    // PÍXELES, así que el motor acababa creyendo 1920x1080 con un swapchain de
                    // 1280x720: `renderArea` mayor que el framebuffer (inválido) y capturas
                    // repetidas en horizontal. Medido en una captura de RenderDoc.
                    int pw = event.window.data1, ph = event.window.data2;
                    SDL_GetWindowSizeInPixels(_window->getNativeWindow(), &pw, &ph);
                    if (pw <= 0 || ph <= 0) { pw = event.window.data1; ph = event.window.data2; }
                    _window->setWidth((uint32_t)pw);
                    _window->setHeight((uint32_t)ph);
                    m_editorViewportW = pw;
                    m_editorViewportH = ph;
                    if (RHI::Device* dev = RHI::device())
                        if (auto* c = dev->beginFrame())
                            c->setViewport(0, 0, pw, ph);
                }
            }
        }

        if (_window->getWidth() != lastWidth || _window->getHeight() != lastHeight)
            recreateFBOs(_window->getWidth(), _window->getHeight());

        // Snapshot last frame's profiler sections at the TRUE frame boundary so
        // the game update (physics: PBF/XPBD/shallow-water) is measured too.
        Tools::Profiler::get().newFrame();

        // HARUKA_PROF_LOG=N → vuelca el árbol del profiler a stderr cada N frames. Permite medir
        // el coste de un cambio sin depender de leer el panel en una captura.
        // ⚠️ Sale por `fprintf(stderr,...)`, NO por HARUKA_LOGD: con el nivel por defecto (INFO+) el
        // árbol usaba LOGD y se descartaba en silencio — "no se ve nada" en vez de "no hay árbol".
        //
        // HARUKA_PROF_SPIKE_MS=X → vuelca el árbol COMPLETO solo cuando el frame supera X ms. Es la
        // forma de cazar un tiron sin tener que acertar con el frame: el volcado periódico muestra el
        // estado medio, que es justo lo que un pico no es. El árbol total (no solo el de >0,5 ms del
        // HUD) dice QUÉ scope se comió los 150-200 ms del pico.
        if (const char* sp = getenv("HARUKA_PROF_SPIKE_MS")) {
            const float thr = (float)std::atof(sp);
            if (thr > 0.0f && _lastFrameTimeMs >= thr) {
                static int spikeN = 0;
                fprintf(stderr, "[Profiler] — SPIKE frame %d · %6.1f ms (umbral %.0f) —\n",
                        ++spikeN, _lastFrameTimeMs, thr);
                fprintf(stderr, "%s", Tools::Profiler::get().dumpTree().c_str());
            }
        }
        if (const char* pl = getenv("HARUKA_PROF_LOG")) {
            static int period = std::max(1, atoi(pl));
            static int frame  = 0;
            if (++frame % period == 0) {
                const auto& nodes = Tools::Profiler::get().nodes();
                fprintf(stderr, "[Profiler] --- frame %d ---\n", frame);
                for (size_t i = 1; i < nodes.size(); ++i)
                    fprintf(stderr, "[Profiler] %*s%-24s %7.2f ms  x%d\n", (nodes[i].depth - 1) * 2, "",
                            nodes[i].name.c_str(), nodes[i].ms, nodes[i].count);
            }
        }

        // Start ImGui frame. ImGui::NewFrame() define el SCOPE del frame (el juego llama ImGui::Begin en
        // sus menús: sin NewFrame aborta). Los impl*_NewFrame y el dibujo existen según backend:
        // GL → impl GL; Vulkan → ImGui_ImplVulkan (la escena 3D es RHI y corre igual).
        if (!m_headless) {
            if (m_imguiGL) {
                ImGui_ImplOpenGL3_NewFrame();
                ImGui_ImplSDL3_NewFrame();
            } else if (m_imguiVK) {
                ImGui_ImplSDL3_NewFrame();               // fija io.DisplaySize (lógico) para el ratón
                // Escala real = extent físico del swapchain / DisplaySize lógico. Es el único par que
                // usa ImGui_ImplVulkan (viewport = DisplaySize * FramebufferScale) → con esto la UI
                // cubre EXACTO el framebuffer. Se recalcula por-frame (resize / cambio de monitor).
                {
                    ImGuiIO& io = ImGui::GetIO();
                    uint32_t fbw = 0, fbh = 0;
                    if (_device) _device->framebufferSize(fbw, fbh);
                    if (fbw && fbh && io.DisplaySize.x > 1.f && io.DisplaySize.y > 1.f) {
                        const float sx = (float)fbw / io.DisplaySize.x;
                        const float sy = (float)fbh / io.DisplaySize.y;
                        io.DisplayFramebufferScale = ImVec2(sx, sy);
                        // Re-rasterizamos el atlas de fuentes a la resolución física (fuente escalada +
                        // FontGlobalScale compensado) para que el texto salga NÍTIDO y del tamaño lógico
                        // esperado. Solo la primera vez (o si cambia de forma significativa).
                        const float sc = std::max(sx, sy);
                        if (std::fabs(sc - m_imguiFbScale) > 0.05f) {
                            m_imguiFbScale = sc;
                            ImFontConfig cfg;
                            cfg.SizePixels = 13.0f * sc;
                            cfg.OversampleH = 3; cfg.OversampleV = 3;
                            io.Fonts->Clear();
                            io.Fonts->AddFontDefault(&cfg);
                            io.FontGlobalScale = 1.0f / sc;
                        }
                    }
                }
#if defined(HARUKA_RHI_HAS_VULKAN)
                ImGui_ImplVulkan_NewFrame();   // construye el atlas (ya a la resolución correcta)
#endif
            } else {
                ImGuiIO& io = ImGui::GetIO();
                io.DisplaySize = ImVec2((float)_window->getWidth(), (float)_window->getHeight());
                io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
                // Sin backend de render (backend de respaldo/editor): construimos el atlas CPU-side con
                // un texID ficticio para que NewFrame() no aborte; la UI no se pinta.
                if (ImFontAtlas* atlas = io.Fonts) {
                    if (!atlas->IsBuilt()) {
                        atlas->Build();
                        atlas->SetTexID((ImTextureID)(intptr_t)1);
                    }
                }
            }

            // ── SONDA DEL ESCALADO DE LA UI (`HARUKA_UI_SCALE_LOG=1`) ───────────────────────────
            //
            // "ImGui no es nitido, creo que es por el escalado en pantalla completa" es una hipotesis
            // que no se puede confirmar mirando: hay TRES tamanos distintos en juego y el texto sale
            // borroso en cuanto dos no casan.
            //   · ventana LOGICA        — lo que reporta SDL
            //   · framebuffer FISICO    — lo que tiene el swapchain de verdad
            //   · DisplaySize x FramebufferScale — el rectangulo que ImGui cree que esta pintando
            // Si el atlas se rasterizo para una escala y se dibuja a otra, el texto es un bitmap
            // ESTIRADO: nitidez perdida sin que nada falle. Se imprime solo cuando algo CAMBIA, para
            // poder pasar a pantalla completa y ver que se movio.
            if (const char* ul = getenv("HARUKA_UI_SCALE_LOG")) {
                if (ul[0] == '1' && !m_headless) {
                    ImGuiIO& io = ImGui::GetIO();
                    uint32_t fbw = 0, fbh = 0;
                    if (_device) _device->framebufferSize(fbw, fbh);
                    static float lw = -1, lh = -1, lsx = -1, lsy = -1;
                    static uint32_t lfw = 0, lfh = 0;
                    const bool moved = (io.DisplaySize.x != lw || io.DisplaySize.y != lh ||
                                        io.DisplayFramebufferScale.x != lsx ||
                                        io.DisplayFramebufferScale.y != lsy ||
                                        fbw != lfw || fbh != lfh);
                    if (moved) {
                        lw = io.DisplaySize.x; lh = io.DisplaySize.y;
                        lsx = io.DisplayFramebufferScale.x; lsy = io.DisplayFramebufferScale.y;
                        lfw = fbw; lfh = fbh;
                        int atlasW = 0, atlasH = 0;
                        if (io.Fonts) io.Fonts->GetTexDataAsRGBA32(nullptr, &atlasW, &atlasH);
                        const float uiW = io.DisplaySize.x * io.DisplayFramebufferScale.x;
                        const float uiH = io.DisplaySize.y * io.DisplayFramebufferScale.y;
                        // ⚠️ Y LO QUE DICE SDL, QUE ES LA FUENTE DE VERDAD. El motor puede estar
                        // devolviendo el tamano PEDIDO (el de los ajustes) en vez del REAL que dio el
                        // compositor: si esos dos no casan, todo lo demas hereda el error.
                        int sw = 0, sh = 0, spw = 0, sph = 0;
                        if (auto* wnd = _window->getNativeWindow()) {
                            SDL_GetWindowSize(reinterpret_cast<::SDL_Window*>(wnd), &sw, &sh);
                            SDL_GetWindowSizeInPixels(reinterpret_cast<::SDL_Window*>(wnd), &spw, &sph);
                        }
                        HARUKA_LOGI("UIScale", "SDL: ventana logica %dx%d · en PIXELES %dx%d", sw, sh, spw, sph);
                        HARUKA_LOGI("UIScale",
                            "ventana %ux%u · framebuffer %ux%u · DisplaySize %.0fx%.0f · "
                            "FramebufferScale %.3fx%.3f -> la UI pinta %.0fx%.0f%s · atlas %dx%d px "
                            "· FontGlobalScale %.3f",
                            _window->getWidth(), _window->getHeight(), fbw, fbh,
                            io.DisplaySize.x, io.DisplaySize.y,
                            io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y, uiW, uiH,
                            (fbw && (std::fabs(uiW - (float)fbw) > 1.0f ||
                                     std::fabs(uiH - (float)fbh) > 1.0f))
                                ? "  (!) NO COINCIDE con el framebuffer: el texto se ESTIRA" : "",
                            atlasW, atlasH, io.FontGlobalScale);
                    }
                }
            }
            ImGui::NewFrame();
        }

        if (_gameInterface && _gameInterface->onUpdate) {
            HARUKA_PROFILE("game.onUpdate");
            _gameInterface->onUpdate(_window->getNativeWindow(), deltaTime);
        }
#ifdef HARUKA_NETWORK
        if (m_debugClient && _camera && !m_headless) {
            const ImGuiIO& io = ImGui::GetIO();
            m_debugClient->update(deltaTime, _window->getNativeWindow(), *_camera, io.WantCaptureMouse, io.WantCaptureKeyboard);
            m_debugClient->drawUi();
        }
#endif

        // Sync game camera → engine camera so renderFrameContent uses up-to-date matrices
        if (_gameInterface && _gameInterface->getCamera) {
            Camera* gameCam = _gameInterface->getCamera();
            if (gameCam && _camera)
                *_camera = *gameCam;
        }

        // ── CAMARA FIJA PARA CAPTURAS (`HARUKA_CAM_PITCH=<grados>`) ─────────────────────────────
        //
        // ⚠️ EXISTE PORQUE CONGELAR SOLO LA HORA NO BASTA. Con `HARUKA_DAY_ANGLE` dos ejecuciones
        // comparten el Sol, pero NO adonde mira la camara — y entonces una region fija de la pantalla
        // no significa nada. Me mordio tres veces el mismo dia: una medida cayo sobre la barra de
        // objetos, otra sobre el fondo entre arboles, y la tercera sobre el CIELO entero (el pase de
        // terreno cubria el 0,3 % del cuadro y yo creia estar midiendo el suelo). Las tres dieron
        // numeros creibles y falsos.
        //
        // El angulo es respecto al HORIZONTE LOCAL, no global: sobre una esfera un pitch absoluto no
        // quiere decir nada. Se conserva el rumbo que tenga la camara y solo se fija la inclinacion:
        // 0 = al horizonte · -90 = al nadir (el suelo llena el cuadro) · +90 = al cenit.
        {
            static const double s_pitch = [] {
                const char* e = std::getenv("HARUKA_CAM_PITCH");
                return e ? std::atof(e) : 1e9;   // 1e9 = sin fijar
            }();
            if (s_pitch < 1e8 && _camera) {
                glm::dvec3 pc(0.0);
                bool haveP = false;
#ifdef HARUKA_MOD_PLANETS
                if (_planetarySystem)
                    if (const auto* tp = _planetarySystem->activeTerrestrial()) {
                        pc = tp->position(); haveP = true;
                    }
#endif
                const glm::dvec3 pos = glm::dvec3(_camera->position);
                const glm::dvec3 up  = haveP ? glm::normalize(pos - pc) : glm::dvec3(0, 1, 0);
                glm::dvec3 fwd = glm::dvec3(_camera->getFront());
                // rumbo = la parte de `fwd` tangente al planeta; si mira justo al cenit, uno cualquiera
                glm::dvec3 head = fwd - up * glm::dot(fwd, up);
                if (glm::length(head) < 1e-6) {
                    head = glm::cross(up, glm::dvec3(0, 1, 0));
                    if (glm::length(head) < 1e-6) head = glm::cross(up, glm::dvec3(1, 0, 0));
                }
                head = glm::normalize(head);
                const double a = glm::radians(s_pitch);
                const glm::dvec3 dir = glm::normalize(head * std::cos(a) + up * std::sin(a));
                // ⚠️ `dir`, NO `-dir`. `glm::quatLookAt(d, up)` ya devuelve la orientacion cuyo
                // FRENTE (el -Z de la camara) es `d`; negarlo invertia el pitch. Medido: con el signo
                // mal, "mirar 60 grados abajo" daba 40 % de terreno en el cuadro y "mirar 5 grados
                // arriba" daba 100 % — al reves de lo que tiene que pasar.
                _camera->orientation = Tools::Rotation(glm::quatLookAt(dir, up));
                static bool s_said = false;
                if (!s_said) { s_said = true;
                    HARUKA_LOGI("Camera", "pitch FIJADO a %.1f grados sobre el horizonte local "
                                "(HARUKA_CAM_PITCH) - para que dos capturas miren al MISMO sitio",
                                s_pitch); }
            }
        }

        // 3D render pass (calls onRenderWorld inside renderFrameContent)
        buildRenderQueue();
        // ⚠️ BEFORE DRAWING, AND HERE, BECAUSE THE GAME DOES NOT CALL `renderFrame()` (that is the editor's
        // path; the game loop is this one). See docs/history/2026-09-21-entity-sync-dead-in-game.md
#ifdef HARUKA_NETWORK
        syncNetwork();
#endif
        syncVoxColliders();
        syncSceneIncludes();
        syncSceneBodies();

        renderFrameContent();

        // ImGui composite — Render() siempre (cierra el scope del frame del menú del juego); el DIBUJO
        // (RenderDrawData) solo existe con impl GL activo (Vulkan: fase 7 → ImGui_ImplVulkan).
        if (!m_headless) {
            ImGui::Render();
            if (m_imguiGL)
                ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            else if (m_imguiVK) {
                // Fase 7: adjuntamos el draw data de la UI al context activo del frame. El device lo
                // graba y presenta en endFrame() (drawImgui); beginFrame() es idempotente (mismo cmd).
                if (RHI::Context* c = _device->beginFrame())
                    c->setUiDrawData(ImGui::GetDrawData());
            }
        }


        // DEBUG TEMPORAL: HARUKA_SHOT=<ruta.ppm> vuelca el framebuffer tras N segundos (HARUKA_SHOT_SEC,
        // por defecto 900) y sale. Para inspeccionar lo que se renderiza sin capturar la pantalla.

        // ⚠️ MEDIR EL SWAP no es cosmético: es donde se hace visible el coste de la GPU. La CPU solo
        // ENCOLA los draws (por eso `simple_planet.draw` marca <0,5 ms aunque el terreno cueste
        // decenas de ms de GPU); el bloqueo real aparece aquí, cuando el driver espera a que la GPU
        // termine o a que llegue el vsync. Sin este scope, un frame limitado por GPU parece tiempo
        // "perdido" dentro del render y se acaba optimizando el sitio equivocado.
        if (RHI::device()) {
            HARUKA_PROFILE("present.swap(espera GPU/vsync)");
            RHI::device()->endFrame();
        }
        // Tiempos de GPU del frame recién presentado, con la misma cadencia que HARUKA_PROF_LOG.
        // Es la otra mitad del perfil: lo que la CPU encola en 0,3 ms puede costar 30 en la GPU.
        // ⚠️ Goes to fprintf(stderr), so the GPU tree is visible whatever the log level.
        if (RHI::device()) {
            static const int gpuPeriod = [] { const char* pl = getenv("HARUKA_PROF_LOG"); return pl ? std::max(1, atoi(pl)) : 0; }();
            static int gpuFrame = 0;
            // HARUKA_GPU_SPIKE_MS=X (13-12): the tree only of the frames whose GPU passes X ms — the GPU half of
            // HARUKA_PROF_SPIKE_MS (a frame where the CPU waits in `rhi.beginFrame` is one the GPU took long on).
            static const double gpuSpikeMs = [] { const char* e = getenv("HARUKA_GPU_SPIKE_MS"); return e ? atof(e) : 0.0; }();
            ++gpuFrame;
            double total = 0.0;
            if (gpuSpikeMs > 0.0 || (gpuPeriod > 0 && gpuFrame % gpuPeriod == 0))
                for (const auto& sc : RHI::device()->gpuScopes()) if (sc.depth == 0) total += sc.ms;
            if ((gpuPeriod > 0 && gpuFrame % gpuPeriod == 0) || (gpuSpikeMs > 0.0 && total >= gpuSpikeMs)) {
                const auto& scopes = RHI::device()->gpuScopes();
                fprintf(stderr, "[GpuProf] --- frame %d · GPU %.2f ms en tramos de nivel 0 (%zu tramos) ---\n",
                        gpuFrame, total, scopes.size());
                for (const auto& sc : scopes)
                    fprintf(stderr, "[GpuProf] %*s%-36s %7.2f ms\n", sc.depth * 2, "", sc.name.c_str(), sc.ms);
            }
        }

        // ── MEMORIA (HARUKA_MEM_LOG=N: cada N frames) ──────────────────────────────────────
        // Andoni: "gasta demasiada RAM y no se por que". Sin numeros por fase no hay causa: aqui va
        // el RSS del proceso (y su pico) con lo que el motor sabe que tiene vivo — instancias de
        // props, malla de colision, texturas del horneado. Lo que no cuadre con esa suma es lo
        // que hay que buscar (driver de la GPU, terreno, audio...).
        {
            static const int memPeriod = [] { const char* e = getenv("HARUKA_MEM_LOG"); return e ? std::max(1, atoi(e)) : 0; }();
            static int memFrame = 0;
            if (memPeriod > 0 && ++memFrame % memPeriod == 0) {
                long rssKb = 0, hwmKb = 0, dataKb = 0;
                if (FILE* f = fopen("/proc/self/status", "r")) {
                    char line[256];
                    while (fgets(line, sizeof line, f)) {
                        if      (!strncmp(line, "VmRSS:", 6))  rssKb  = atol(line + 6);
                        else if (!strncmp(line, "VmHWM:", 6))  hwmKb  = atol(line + 6);
                        else if (!strncmp(line, "VmData:", 7)) dataKb = atol(line + 7);
                    }
                    fclose(f);
                }
                HARUKA_LOGI("Mem", "frame %d · RSS %.0f MB (pico %.0f MB) · VmData %.0f MB · props: %zu instancias, %.1f MB en CPU · GPU inst. arena %.1f MB",
                            memFrame, rssKb / 1024.0, hwmKb / 1024.0, dataKb / 1024.0,
                            m_props.registry().instances().size(), m_props.hostBytes() / 1048576.0,
                            m_scene.hostBytes() / 1048576.0);
            }
        }

        // ── LA CAPTURA VA DESPUES DEL PRESENT ────────────────────────────────────────────────
        //
        // ⚠️ `readPixels` copies the last PRESENTED swapchain image: GL reads BEFORE the swap (its back buffer
        // is undefined after) and Vulkan AFTER — the rule the RHI bench documents. See docs/history/2026-08-29-capture-before-present-vulkan.md
        if (const char* shot = getenv("HARUKA_SHOT")) {
            static bool taken = false;
            const int secs = getenv("HARUKA_SHOT_SEC") ? atoi(getenv("HARUKA_SHOT_SEC")) : 70;
            if (!taken && SDL_GetTicks() > (uint64_t)secs * 1000) {
                taken = true;
                int w = (int)_window->getWidth(), h = (int)_window->getHeight();
                std::vector<unsigned char> px((size_t)w * h * 4);
                if (RHI::Device* dev = RHI::device()) {
                    dev->readPixels(0, 0, w, h, RHI::Format::RGBA8, px.data());
                }
                if (FILE* f = fopen(shot, "wb")) {
                    fprintf(f, "P6\n%d %d\n255\n", w, h);
                    // Convert RGBA → RGB for PPM output
                    std::vector<unsigned char> rgb((size_t)w * h * 3);
                    for (int y = 0; y < h; ++y)
                        for (int x = 0; x < w; ++x) {
                            size_t src = (size_t)y * w * 4 + (size_t)x * 4;
                            size_t dst = (size_t)y * w * 3 + (size_t)x * 3;
                            rgb[dst] = px[src]; rgb[dst+1] = px[src+1]; rgb[dst+2] = px[src+2];
                        }
                    // ⚠️ EL ORDEN DE LAS FILAS DEPENDE DEL BACKEND. `readPixels` devuelve OpenGL
                    // de ABAJO ARRIBA y Vulkan de ARRIBA ABAJO; volcar siempre invertido —como se
                    // hacia— deja la captura de Vulkan boca abajo, y con ella cualquier comparacion.
                    const bool vkOrder = RHI::device() &&
                                         RHI::device()->backend() == RHI::Backend::Vulkan;
                    for (int i2 = 0; i2 < h; ++i2) {
                        const int y = vkOrder ? i2 : (h - 1 - i2);
                        fwrite(&rgb[(size_t)y * w * 3], 1, (size_t)w * 3, f);
                    }
                    fclose(f);
                    HARUKA_LOGI("Shot", "escrito %s (%dx%d)", shot, w, h);
                }
                running = false;
            }
        }

        // Frame-rate cap (battery/heat on laptops; 0 = uncapped). With vsync on,
        // swapBuffers already blocks to refresh — this only caps below that.
        int maxFps = Settings::SettingsManager::get().graphics().maxFps;
        // `HARUKA_MAX_FPS=<n>` (0 = sin tope): para MEDIR el coste de GPU sin el tope de los ajustes (no los toca).
        static const int s_maxFpsEnv = [] { const char* e = std::getenv("HARUKA_MAX_FPS"); return e ? std::atoi(e) : -1; }();
        if (s_maxFpsEnv >= 0) maxFps = s_maxFpsEnv;
        if (maxFps > 0) {
            const double targetNs = 1.0e9 / (double)maxFps;
            const double workNs = std::chrono::duration<double, std::nano>(
                std::chrono::high_resolution_clock::now() - _frameStart).count();
            if (workNs < targetNs)
                SDL_DelayNS((Uint64)(targetNs - workNs));
        }

        // FPS tracking
        _fpsFrameCount++;
        _fpsLastTime += deltaTime;
        if (_fpsLastTime >= 1.0) {
            _lastFps      = static_cast<float>(_fpsFrameCount / _fpsLastTime);
            _fpsFrameCount = 0;
            _fpsLastTime   = 0.0;
        }
    }

    if (_gameInterface && _gameInterface->onShutdown)
        _gameInterface->onShutdown();

    if (m_imguiGL) {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
    } else if (m_imguiVK) {
        // El renderer de ImGui_ImplVulkan lo apaga el propio device en su destructor (necesita la
        // cola/device; corre tras este run() al destruirse _device). Aquí solo la plataforma SDL3.
        // ⚠️ But the SDL3 platform destroys ImGui's windows and with them THEIR vertex buffers, and with
        // frames in flight the last frame still uses them (VUID-vkDestroyBuffer-00922): wait for the GPU first.
        if (RHI::Device* dev = RHI::device()) dev->waitIdle();
        ImGui_ImplSDL3_Shutdown();
    }
    if (!m_headless && !m_imguiVK) {
        // Con Vulkan el context se destruye al final del proceso (tras el dtormr del device), para que
        // ImGui_ImplVulkan_Shutdown (device dtor) corra con el context aún vivo.
        ImGui::DestroyContext();
    }
}


}} // namespace Haruka::Core
