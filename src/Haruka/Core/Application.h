#pragma once

/**
 * @file Application.h
 * @brief `Haruka::Core::Application`: el dueño del proceso, la ventana y el frame.
 *
 * Application es el objeto que `main()` construye y del que cuelga todo lo demás:
 * la @ref Haruka::Core::Window, el @ref Haruka::RHI::Device, la escena activa, la
 * cámara, el @ref Haruka::World::WorldSystem, el @ref Haruka::World::Planet::PlanetarySystem, el
 * @ref PhysicsEngine y los recursos del renderer. Es también quien decide el
 * backend gráfico y quien corre el bucle principal.
 *
 * La implementación está partida en cuatro traducciones porque son cuatro
 * responsabilidades con ritmos distintos:
 *
 * | Fichero | Qué vive ahí |
 * |---------|--------------|
 * | `Application.cpp`         | ciclo de vida: arranque, carga de escena, ajustes, bucle |
 * | `ApplicationRender.cpp`  | el frame: cola de render y todos los pases |
 * | `ApplicationAssets.cpp`  | cachés de mallas, texturas y materiales |
 * | `ApplicationNetwork.cpp` | puente con el servidor autoritativo (DGS) |
 *
 * @note La clase es grande y sus métodos también. Para leer uno concreto no hace
 * falta seguirlo a mano: en su página de documentación, el botón
 * *Flujo de ejecución* despliega lo que llama, por qué ramas pasa y qué variables
 * escribe, sacado del AST del compilador (@ref guia_docs).
 */

#include <SDL3/SDL.h>
#include "Haruka/Core/Export.h"
#include <cstdint>
#include <string>
#include <memory>
#include <vector>
#include <functional>
#include <chrono>
#include <future>     // el horneado del cielo corre en un hilo (134 ms medidos: 8 frames)
#include <algorithm>
#include <cstdlib>   // getenv/atof: HARUKA_RAIN (ver m_rainOverride)
#include <unordered_set>
#include <unordered_map>

#ifdef HARUKA_NETWORK
    #include "include/dgs/client.h"
    #include "Haruka/Network/EntitySync.h"
    #include "Haruka/Network/DebugClient.h"
#endif

#include "Haruka/Tools/MathTypes.h"
#include "Haruka/Core/Modules.h"      // HARUKA_MOD_* (gating de subsistemas opcionales)
#include "Haruka/World/WorldSystem.h"
#include "Haruka/World/WorldSystemProvider.h"  // adaptador IWorldProvider (cliente) para la física
#include "Haruka/Core/Window.h"
#include "Haruka/Core/Camera.h"
#include "Haruka/Renderer/CloudPass.h"   // el pase volumetrico de nubes (modulo)
#include "Haruka/Renderer/DepthPyramid.h"   // la oclusión (Hi-Z) del recorte único
#include "Haruka/Renderer/PostPass.h"    // el post-proceso (modulo)
#include "Haruka/Renderer/CollisionWire.h"   // alambre de la malla de colision (modulo)
#include "Haruka/Renderer/DebugLines.h"      // líneas de depuración genéricas (--debug-client)
#include "Haruka/Renderer/SkyPass.h"         // cielo + clima del frame (modulo)
#include "Haruka/Renderer/ScenePass.h"       // objetos de la escena + construccion (modulo)
#include "Haruka/Renderer/SkyLight.h"       // la luz del frame por fisica (binding 31)
#include "Haruka/Renderer/FrameLights.h"     // sol, luna, ambiente del cielo (modulo)
#include "Haruka/World/Vox/VoxSystem.h"      // cuevas → Jolt y anillo del suelo cercano (modulo)
#include "Haruka/Renderer/ShadowPass.h"      // sombra del sol + mascara cenital (modulo)
#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Core/Modules.h"               // HARUKA_MOD_FLUIDS
#include "Haruka/World/Water/LiquidSea.h"     // el mar entero como niveles de líquido (`HARUKA_WATER_LEVELS=1`, apagado de serie)
#endif
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Core/Scene/SceneManager.h"
#include "Haruka/Core/Scene/SceneRenderPolicy.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/Renderer/Shadow.h"
#include "Haruka/Renderer/HDR.h"
#include "Haruka/Renderer/Bloom.h"
#include "Haruka/World/Planet/Planet.h"        // TerrestrialPlanet::RenderStats (panel de performance)
#include "Haruka/Tools/Profiler.h"
#include "Haruka/Renderer/SSAO.h"
#include "Haruka/Renderer/IBL.h"
#include "Haruka/Renderer/PointShadow.h"
#include "Haruka/Renderer/PrecipitationRenderer.h"  // lluvia/nieve EN EL MUNDO (con depth)
#include "Haruka/Renderer/GroundField.h"   // lo que pisa el suelo (empuje: dobla toda planta)
#include "Haruka/World/Lightning.h"                 // los rayos: canal, descargas, trueno
#include "Haruka/World/SceneBodies.h"   // colisión y bisagras de los objetos de la escena que las declaran
#include "Haruka/World/GroundLayer.h"                // la capa granular en sí (GL-free)
#include "Haruka/Renderer/RenderTarget.h"
#include "Haruka/Renderer/SimpleMesh.h"
#include "Haruka/Renderer/GPUInstancing.h"
#include "Haruka/Renderer/CascadedShadow.h"
#ifdef HARUKA_MOD_FLUIDS
#endif
#include "Haruka/Tools/ErrorReporter.h"
#include "Haruka/IO/AssetStreamer.h"
#include "Haruka/Tools/DebugOverlay.h"
#include "Haruka/Physics/RaycastSimple.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Core/Scene/SceneLoader.h"
#include "Haruka/Core/GameInterface.h"
#include "Haruka/World/Props/InstancedObject.h"
#include "Haruka/World/Props/PropSystem.h"

namespace Haruka { namespace Renderer { class MotorInstance; } }
namespace Haruka { namespace Renderer { class Model; class RenderTarget; } }
namespace Haruka::Core::Components { class MaterialComponent; }

namespace Haruka { namespace Core {

struct RenderFrame;   // lo que comparten los pases del frame (ApplicationRender.cpp)

// Los props son un modulo (World/Props/PropSystem.h); estos nombres siguen valiendo para el editor.
using PropInstanceDebug  = World::Props::PropInstanceDebug;
using PropPrototypeDebug = World::Props::PropPrototypeDebug;

/**
 * @brief Haruka runtime application orchestrator.
 *
 * Responsibilities:
 * - initialize render/scene systems
 * - render frames for the active scene
 * - maintain camera and global render state
 *
 * Non-responsibilities:
 * - window creation/ownership in editor-driven embedding mode
 * - high-level editor UI orchestration
 */
class Application {
public:
    Application();
    ~Application();
    
    /** @name Accessors */
    ///@{
    Camera* getCamera() { return _camera.get(); }
    Scene::SceneManager* getCurrentScene() { return _currentScene; }
    Physics::RaycastSimple* getRaycastSystem() { return _raycastSystem.get(); }
    World::Planet::PlanetarySystem* getPlanetarySystem() { return _planetarySystem.get(); }
    /** @brief El host de fluidos del motor (ríos/lagos + splash). Es el ÚNICO dueño de la sim de
     *  aguas someras: el juego le pide la suya en vez de crear otra. Puede ser null antes del
     *  primer frame de render. */
#ifdef HARUKA_MOD_FLUIDS
    /// El líquido (mar, lagos, lluvia y manantiales: `World/Water/LiquidSea`).
    World::Water::LiquidSea& liquidSea() { return m_liquidSea; }
#endif
    /** @brief Vista de depuración del terreno (0=normal, 1=elevación, 2=zonas, 3=bioma,
     *  4=temperatura, 5=humedad, 6=capas, 10+i=máscara de capa i). La usa el editor. */
    void setPlanetDebugView(int view) {
        if (_planetarySystem) _planetarySystem->setDebugView(view);
    }
    /** @brief Nombres de las capas de textura del terreno (para el selector de capas del editor). */
    std::vector<std::string> getPlanetTerrainLayerNames() const {
        if (_planetarySystem) return _planetarySystem->activeTerrainLayerNames();
        return {};
    }
    /** @brief Nombres de las CAPAS DE PROPS (para pintar el área de spawn de cada capa). */
    std::vector<std::string> getPlanetPropLayerNames() const {
        if (_planetarySystem) return _planetarySystem->activePropLayerNames();
        return {};
    }
    /** @brief Regenera el planeta `name` leyendo SU surfaceConfig actual de la escena.
     *  Camino del editor: cambias parámetros en el inspector y el planeta se reconstruye. */
    void regeneratePlanet(const std::string& name) {
        if (_planetarySystem && _currentScene) {
            _planetarySystem->updatePlanetFromScene(*_currentScene, name);
        }
    }
    /** @brief Fuerza la lluvia (0..1) para pruebas; <0 vuelve al modo AUTO (según el clima). */
    void setRainOverride(float r) { m_rainOverride = r; }
    /// LINTERNA en la cámara (consola `luz linterna`): solo se pinta en este cliente.
    void setLocalLamp(bool on) { m_localLamp = on; }
    bool localLamp() const { return m_localLamp; }
    /**
     * @brief VISTA DE EDICIÓN DEL TERRENO (IDE). Para ver la ROCA mientras se esculpe:
     *   · `weather = false`: sin nubes, sin lluvia ni nieve, cielo despejado y aire limpio.
     *   · `water = false`:   sin mar, lagos ni fluidos dibujados (el campo y la física no cambian:
     *     el agua sigue existiendo, sólo no se pinta).
     *   · `seaTint = true`:  el terreno teñido por su COTA SOBRE EL NIVEL DEL MAR — verde→marrón→
     *     blanco sobre 0, azul bajo 0 (donde habrá agua), línea de costa en 0 e isolíneas.
     * No se guarda en la escena: es cómo se mira, no cómo es el mundo.
     */
    struct EditView { bool weather = true; bool water = true; bool seaTint = false; };
    void setEditView(const EditView& v) { m_editView = v; }
    const EditView& editView() const { return m_editView; }

    // ── PROPS DEL MUNDO: el modulo es `World::PropSystem`; esto solo reenvia (la API que usa
    //    Survival no cambia). Ver World/Props/PropSystem.h.
    void setPropScatterEnabled(bool enabled) { m_props.setEnabled(enabled); }
    bool isPropScatterEnabled() const { return m_props.enabled(); }
    using PropHit = World::Props::PropSystem::Hit;
    /** @brief Rompe la parte de prop mas cercana al golpe. La dispara el JUEGO (el hachazo). */
    PropHit breakPropAt(const glm::dvec3& center, double radius);
    using PropStrike = World::Props::PropSystem::Strike;
    /** @brief UN GOLPE con capacidad sobre el prop o trozo más cercano (`PropSystem::strikeAt`): `energyJ` julios con la
     *  herramienta `tool`. Qué material es la madera y qué la roca lo dice el juego desde su tabla (`materials().find`). */
    PropStrike strikeProp(const glm::dvec3& center, double radius, const glm::dvec3& dir, double energyJ, const std::string& tool,
                          uint32_t seed, World::Materials::MaterialId woodMat, World::Materials::MaterialId rockMat) {
        return m_props.strikeAt(center, radius, dir, energyJ, tool, seed, woodMat, rockMat, _camera.get(),
                                _planetarySystem.get(), getPhysicsEngineOrNull(), &m_materials);
    }
    /** @brief Partes de props cerca, sin romperlas; y romper una concreta sin rehacer colliders (ver
     *  `PropSystem::partsNear/breakPart`). Tras romper varias, `refreshPropColliders()` una vez. */
    std::vector<World::Props::PropSystem::NearPart> propPartsNear(const glm::dvec3& center, double radius) const {
        return m_props.partsNear(center, radius, _planetarySystem.get());
    }
    bool breakPropPart(const World::Props::PropSystem::NearPart& p) {
        return m_props.breakPart(p.seed, p.partId, p.trunk, p.box.center, p.prototype, p.box.rBottom,
                                 _planetarySystem.get());
    }
    void refreshPropColliders() {
        m_props.refreshCollidersAround(_camera.get(), _planetarySystem.get(), getPhysicsEngineOrNull());
    }
    const World::Props::InstancedObjectRegistry& propRegistry() const { return m_props.registry(); }
    World::Props::PropSystem& props() { return m_props; }
    /// La vista de ESTE frame: cámara, cono, rad/px y recortes. La hace el render una vez; quien
    /// recorte algo la lee de aquí en vez de montarse la suya (ver `World/ViewCull.h`).
    const World::ViewCull& frameView() const { return m_frameView; }


    using PropStateDelta = World::Props::PropSystem::StateDelta;
    /** @brief Todo lo que el jugador ha roto, para guardarlo en la partida (ver PropSystem). */
    std::vector<PropStateDelta> serializePropState() const { return m_props.serializeState(); }
    void restorePropState(const std::vector<PropStateDelta>& deltas) { m_props.restoreState(deltas); }
    /// Los trozos sueltos (troncos talados, piedras partidas) para la partida: ver `PropSystem::savePieces/loadPieces`.
    nlohmann::json savePropPieces() const { return m_props.savePieces(); }
    bool loadPropPieces(const nlohmann::json& j) { return m_props.loadPieces(j, getPhysicsEngineOrNull(), &m_materials); }
    void setPropDebugEnabled(bool enabled) { m_props.setDebugEnabled(enabled); }
    bool isPropDebugEnabled() const { return m_props.debugEnabled(); }
    const std::vector<PropPrototypeDebug>& getPropScatterDebug() const { return m_props.scatterDebug(); }

    /** @brief LA CAPA GRANULAR (nieve/arena/barro): aquí se registran las HUELLAS. Cualquier cosa con
     *  collider puede pisar — el jugador por zancada, una criatura, una rueda; el motor solo necesita
     *  dónde y con qué huella. Ver `GroundLayer` para por qué esto NO pasa por `DeformationField`. */
    World::GroundLayer& getGroundLayer() { return m_groundLayer; }
    /** @brief LA TABLA DE MATERIALES del mundo (docs/guides/MATERIALES.md). La carga el juego (sus datos); la capa
     *  granular y quien pregunte de qué está hecho el suelo la leen de aquí. Vacía hasta que el juego la carga. */
    World::Materials::MaterialTable& materials() { return m_materials; }
    /// LO QUE UN JUGADOR LE HACE AL SUELO (prender fuego, echar material) en `worldPos`. Offline, al campo local;
    /// conectado, como `ACTION_INTERACT` a la zona, que lo juzga y lo simula (Network/FieldEvent.h). `kind` =
    /// `Network::FieldHeat` (amount °C) o `FieldDeposit` (amount m del `material`). true = aplicado o enviado.
    bool groundEvent(const glm::dvec3& worldPos, uint8_t kind, World::Materials::MaterialId material, float amount);
    const World::Materials::MaterialTable& materials() const { return m_materials; }
    /** @brief PUENTE hasta el campo de suelo (docs/guides/MATERIALES.md, paso 3): qué materiales de la tabla son la capa
     *  de nieve del clima y la del suelo árido (`PlanetarySystem::groundCoverAt`). Se guarda y se aplica también a cada
     *  sistema planetario que se cree después (cambiar de escena lo rehace). */
    void setCoverMaterials(World::GroundMaterial snow, World::GroundMaterial arid);
    /** @brief EL CAMPO DE SUELO (`World/Materials/GroundField.h`): lo que hay encima del terreno, con la tabla de
     *  `materials()`. El juego lo configura con su bloque `ground` (`configureGround`); el cielo es una copia del clima
     *  del planeta puesta a la hora de cada paso, y el clima fijo el muestreador del terreno. Avanza cada frame con un
     *  presupuesto de ms (`m_groundBudgetMs`). */
    void configureGround(const World::Materials::GroundField::Config& c);
    World::Materials::GroundField& groundField() { return m_groundField; }
    /** @brief Espesor de NIEVE acumulada [0,1] aquí y ahora. El juego lo usa para decidir si una
     *  pisada deja marca, cuánto te hundes y cuánto frena. */
    float getSnowAccum() const { return m_sky.weather().snowAccum; }
    /** @brief (27-11) Los rayos junto al jugador: `lightning().recent()` = los que han caído este frame (daño, fuego). */
    const World::Lightning& lightning() const { return m_lightning; }
    /** @brief Agua acumulada en el suelo [0,1] (mojado; baja el agarre). */
    float getGroundWetness() const { return m_sky.weather().groundWetness; }
#ifdef HARUKA_MOD_PHYSICS
    Physics::PhysicsEngine* getPhysicsEngine() { return _physicsEngine.get(); }
    Physics::PhysicsEngine* getPhysicsEngineOrNull() { return _physicsEngine.get(); }
#else
    Haruka::PhysicsEngine* getPhysicsEngineOrNull() { return nullptr; }
#endif

    /** @brief AABB de un modelo (lo carga/cachea si hace falta). Para colisión de props
     *  colocados: caja ajustada al modelo. Devuelve false si no se pudo. */
    bool getModelBounds(const std::string& path, glm::vec3& outMin, glm::vec3& outMax);

    /** @brief Modelo cargado (carga PEREZOSA como getModelBounds), o nullptr. Da acceso a sus mallas
     *  —cuyos vértices están también en CPU— para que el juego pueda construir geometría a partir de un
     *  `.glb` sin pasar por el pipeline de render. Lo usa el PREVIEW 3D del inventario. */
    Haruka::Renderer::Model* getModel(const std::string& path);

    /**
     * @brief Radio de la esfera que ENVUELVE al objeto, en metros de mundo.
     *
     * Existe para que un editor pueda encuadrar cualquier objeto sin saber qué es: el IDE trata todo
     * como `SceneObject` genérico y no sabe que un planeta mide 6371 km mientras un prop mide 40 cm.
     * Esa diferencia —de siete órdenes de magnitud— la resuelve el motor, que sí lo sabe:
     *
     *  1. Planeta (por nombre, en `PlanetarySystem`) → su radio real.
     *  2. Modelo `.glb`/`.obj` → media diagonal de su AABB local × la escala del objeto.
     *  3. Lo demás (primitivas, luces, spawns) → las primitivas son unitarias y centradas en el
     *     origen, así que media diagonal del cubo unidad × la escala.
     *
     * Nunca devuelve 0: encuadrar con radio 0 pondría la cámara EXACTAMENTE sobre el objeto.
     */
    double getObjectBoundingRadius(const Scene::SceneObject& obj);

    /**
     * @brief Identificador GL de una textura de material, cargándola y cacheándola si hace falta.
     *
     * Es la MISMA caché que usa el pase de escena, no una copia: la miniatura que enseña el editor
     * y lo que se ve sobre el objeto salen del mismo píxel. Con una caché propia, el IDE podría
     * enseñar un PNG que el render no encontró (o al revés) y nadie lo notaría.
     * Devuelve 0 si la ruta no se pudo cargar (el fallo también se cachea).
     */
    unsigned int getMaterialTextureGL(const std::string& path);

    /**
     * @brief Dibuja una ESFERA con ese material en el target dado. Preview de material del editor.
     *
     * Vive en el motor porque el sombreado es suyo: los PSO, el UBO per-frame y `final.frag` no son
     * públicos, y una preview pintada con otro shader mentiría — enseñaría un material que no es el
     * que verás en la escena. Iluminación fija de tres cuartos para que dos materiales se puedan
     * comparar entre sí sin que la hora del día del mundo cambie el resultado.
     */
    void renderMaterialPreview(const Components::MaterialComponent& material,
                               Haruka::Renderer::RenderTarget& target);
    World::WorldSystem* getWorldSystem() { return _worldSystem.get(); }
    ///@}

    /** @brief Sets the render quality preset. */
    static void setRenderQualityPreset(int preset) { s_renderQualityPreset = std::clamp(preset, 0, 3); }
    static int getRenderQualityPreset() { return s_renderQualityPreset; }
    static void setRenderFeatureHDR(bool enabled) { s_enableHDR = enabled; }
    static bool getRenderFeatureHDR() { return s_enableHDR; }
    static void setRenderFeatureBloom(bool enabled) { s_enableBloom = enabled; }
    static bool getRenderFeatureBloom() { return s_enableBloom; }
    static void setRenderFeatureSSAO(bool enabled) { s_enableSSAO = enabled; }
    static bool getRenderFeatureSSAO() { return s_enableSSAO; }
    static void setRenderFeatureIBL(bool enabled) { s_enableIBL = enabled; }
    static bool getRenderFeatureIBL() { return s_enableIBL; }
    static void setRenderFeatureShadows(bool enabled) { s_enableShadows = enabled; }
    static bool getRenderFeatureShadows() { return s_enableShadows; }

    /** @brief Reads GraphicsSettings from SettingsManager and applies to all engine systems. */
    void applyGraphicsSettings();

    /** @brief Sets the maximum distance for a render layer. */
    static void setLayerMaxDistance(int layer, float distance) {
        if (layer < 1 || layer > 5) return;
        s_layerMaxDistance[layer] = std::max(0.0f, distance);
    }
    /** @brief Gets the maximum distance for a render layer. */
    static float getLayerMaxDistance(int layer) {
        if (layer < 1 || layer > 5) return 0.0f;
        return s_layerMaxDistance[layer];
    }
    
    int getRenderedVertices()      const { return _iRenderedVertices; }
    int getRenderedTriangles()     const { return _iRenderedTriangles; }
    int getRenderedDrawCalls()     const { return _iRenderedDrawCalls; }
    int getTotalVertices()         const { return _iTotalVertices; }
    int getTotalTriangles()        const { return _iTotalTriangles; }
    int getTotalDrawCalls()        const { return _iTotalDrawCalls; }
    /// Duración REAL del último frame en ms, SIN el recorte de 100 ms del bucle (Application.cpp).
    /// Para medidores (F5, sonda, `HARUKA_FRAMELOG`): la física sigue usando `deltaTime` recortado.
    float getFrameTimeMs()         const { return _lastFrameTimeMs; }

    // Stats de geometría del TERRENO del último frame (malla base + clipmap + agua), para el
    // panel de performance del editor. Sustituye al "Chunk Streaming" legacy (no existe streaming
    // por chunks: el planeta es malla fija + clipmap, así que el panel muestra el desglose real).
    World::Planet::TerrestrialPlanet::RenderStats getTerrainStats() const { return m_terrainStats; }

    /** @brief Árbol CPU del ÚLTIMO FRAME del hilo de render (ms inclusivos por etapa, anidado):
     *  renderFrameContent → scene.objects.draw, scene.prop.instanced, simple_planet.draw →
     *  planet.base/clipmap/water.draw, etc. Los scopes son THREAD-LOCAL; este getter devuelve el
     *  árbol del hilo que llama (el del editor = el de render, ya que el imgui corre dentro del
     *  frame). Se añade `Haruka::Profiler::get().add()` con el tiempo GPU cuando exista. */
    const std::vector<Tools::Profiler::Node>& profilerNodes() const {
        return Tools::Profiler::get().nodes();
    }
    /** @brief Terrain height (metres above reference sphere) at a world position. */
    double getTerrainHeightAt(const glm::dvec3& worldPos) const {
        return _planetarySystem ? _planetarySystem->sampleTerrainHeight(worldPos) : 0.0;
    }
    /**
     * @brief DÓNDE ESTÁ UN PUNTO, para los paneles de depuración: lat/lon y cotas sobre el nivel del
     * mar. Misma convención que `SURVIVAL_SPAWN=lat,lon` (lat = asin(dir.y), lon = atan2(dir.z,
     * dir.x)), así que unas coordenadas leídas aquí sirven para aparecer en ese sitio. El nivel del
     * mar es el radio del planeta: el campo ya está desplazado para que lo sea.
     * ⚠️ `underWater` mira solo el MAR; un lago por encima del nivel del mar no cuenta.
     */
    struct SurfaceProbe {
        bool   ok = false;            ///< false = no hay planeta activo
        double latDeg = 0.0, lonDeg = 0.0;
        double altSeaM = 0.0;         ///< cota del punto sobre el nivel del mar
        double groundSeaM = 0.0;      ///< cota del SUELO de esa vertical sobre el nivel del mar
        double aboveGroundM = 0.0;    ///< altSeaM − groundSeaM
        bool   underWater = false;    ///< el suelo queda bajo el nivel del mar
    };
    SurfaceProbe probeSurface(const glm::dvec3& worldPos) const {
        SurfaceProbe p;
        glm::dvec3 pc; double pr = 0.0;
        if (!_planetarySystem || !_planetarySystem->getActivePlanet(pc, pr) || pr <= 0.0) return p;
        const glm::dvec3 rel = worldPos - pc;
        const double r = glm::length(rel);
        if (r < 1e-9) return p;
        const glm::dvec3 dir = rel / r;
        p.ok = true;
        p.latDeg = glm::degrees(std::asin(glm::clamp(dir.y, -1.0, 1.0)));
        p.lonDeg = glm::degrees(std::atan2(dir.z, dir.x));
        p.altSeaM = r - pr;
        p.groundSeaM = getTerrainHeightAt(pc + dir * (pr + 100000.0));   // muy por encima: la vertical
        p.aboveGroundM = p.altSeaM - p.groundSeaM;
        p.underWater = p.groundSeaM < 0.0;
        return p;
    }
    /** @brief ¿Está el SUELO recortado aquí (boca de cueva, lo picado)? Si sí, la altura del
     *  heightfield NO es suelo: debajo hay aire y el jugador puede estar más abajo que ella.
     * ⚠️ The player must check this before "snapping to the ground" as a safety net: otherwise inside a
     * pit the script pushes them to the heightfield every frame and they float over the opening. */
    bool isTerrainCutAt(const glm::dvec3& worldPos) const {
        if (!_planetarySystem) return false;
        const auto s = _planetarySystem->terrainSampler(worldPos);
        return s && s.surfaceCutAt(worldPos);
    }
    /** @brief ¿Está este punto en ESPACIO EXCAVADO (cueva, lo picado)? Si sí, estar por debajo de la
     *  cota del heightfield es normal —hay techo encima— y no un cuerpo hundido.
     *  ⚠️ `isTerrainCutAt` solo cubre la BOCA (donde la superficie está recortada). Bajo el techo de
     *  una cueva la superficie NO está recortada, y la red de seguridad del jugador, que solo miraba
     *  eso, lo subía a la superficie en cuanto pasaba de la boca (Andoni lo vio). */
    bool isInCarvedAirAt(const glm::dvec3& worldPos) const {
        if (!_planetarySystem) return false;
        const auto s = _planetarySystem->terrainSampler(worldPos);
        return s && s.inCarvedAirAt(worldPos);
    }

    /** @brief Altura DEL SUELO DEL JUEGO en una dirección planet-local (km): la MISMA superficie que
     *  pisa el jugador (el SimplePlanet/TerrestrialPlanet, como `sampleTerrainHeight`). La
     *  ReferenceSurface (esfera lisa en esta rama) solo se usa como fallback. Segura desde un hilo
     *  worker (`sampleHeight` lee solo `m_heightCPU` inmutable). Devuelve false si no hay suelo. */
    bool groundHeightKmAtDir(const glm::dvec3& dir, float& outElevKm) const {
        if (!_planetarySystem) return false;
        return _planetarySystem->groundHeightKmAtDir(dir, outElevKm);
    }
    /** @brief Igual, con la dirección en float. ⚠️ PIERDE PRECISIÓN: en la Tierra un float solo
     *  resuelve ~0.5 m de posición, así que sobre pendiente real son centímetros de altura — la misma
     *  pérdida que costó 6.4 cm cuando `meshHeightKmAt` tomaba `vec3`. Usar la de `dvec3` siempre que
     *  se pueda. */
    bool groundHeightKmAtDir(const glm::vec3& dir, float& outElevKm) const {
        return groundHeightKmAtDir(glm::dvec3(dir), outElevKm);
    }

    /// Dynamic terrain editing: delegate to PlanetarySystem.
    void editTerrain(const glm::dvec3& worldPos, double radius, double step, bool dig) {
        if (_planetarySystem) _planetarySystem->editTerrain(worldPos, radius, step, dig);
    }
    /// Cráter (cuenco) del tamaño pedido: explosiones. Ver `PlanetarySystem::craterTerrain`.
    void craterTerrain(const glm::dvec3& worldPos, double radiusM, double depthM) {
        if (_planetarySystem) _planetarySystem->craterTerrain(worldPos, radiusM, depthM);
    }
    /// Digs or fills a ball and returns the m³ that really changed. See `PlanetarySystem::carveTerrain`.
    double carveTerrain(const glm::dvec3& worldPos, double radiusM, bool dig) {
        return _planetarySystem ? _planetarySystem->carveTerrain(worldPos, radiusM, dig) : 0.0;
    }
    /// Identity with which the last ground edit was shared, 0 = only here. See `PlanetarySystem::lastGroundStrokeId`.
    uint64_t lastGroundStrokeId() const { return _planetarySystem ? _planetarySystem->lastGroundStrokeId() : 0; }
    /// m³ of rock (`solid`) or air in a ball, now: what `carveTerrain` would change. See `VoxWorld::volumeIn`.
    double terrainVolume(const glm::dvec3& worldPos, double radiusM, bool solid) const {
        const auto* tp = _planetarySystem ? _planetarySystem->activeTerrestrial() : nullptr;
        return tp ? tp->vox().volumeIn(worldPos - tp->position(), radiusM, solid) : 0.0;
    }
    /// Flatten terrain to target height.
    /** @brief EL CAMPO del mundo en un punto: > 0 roca, < 0 aire (m). Es `min(terreno, cueva)`:
     *  el heightfield más todo lo picado/construido. Lo que apunta el pico se busca contra ESTO,
     *  no contra la altura del heightfield — si no, desde dentro de una cueva no se puede picar. */
    double worldFieldAt(const glm::dvec3& worldPos) const {
        if (!_planetarySystem) return 1e9;
        const auto* tp = _planetarySystem->activeTerrestrial();
        if (!tp) return 1e9;
        return (double)tp->vox().density(worldPos - tp->position());
    }
    /** @brief Rayo contra el campo del mundo (la misma marcha que usa el editor: `VoxWorld::raycast`).
     *  Coordenadas de mundo. `fine`: contra el campo analítico, que ve los hoyos menores que el vóxel (alcances cortos).
     *  @return false sin planeta, desde dentro de la roca, o sin impacto. */
    bool worldRaycast(const glm::dvec3& o, const glm::dvec3& dir, double maxM, glm::dvec3& outHit, bool fine = false) const {
        if (!_planetarySystem) return false;
        const auto* tp = _planetarySystem->activeTerrestrial();
        if (!tp) return false;
        glm::dvec3 h;
        if (!tp->vox().raycast(o - tp->position(), dir, maxM, h, fine)) return false;
        outHit = h + tp->position();
        return true;
    }
    /** @brief Carpeta de la PARTIDA para lo que el jugador cambia del mundo (trazos, cuevas
     *  colocadas). Sin ella, lo picado se pierde al salir. La fija el juego al cargar/crear la
     *  partida. Idempotente. */
    void setWorldEditsDir(const std::string& dir) {
        if (_planetarySystem)
            if (auto* tp = _planetarySystem->activeTerrestrialMut()) tp->setVoxEditsDir(dir);
        m_worldEditsDir = dir;
    }
    const std::string& worldEditsDir() const { return m_worldEditsDir; }
    /** @brief Guarda los trazos del campo (llamar al guardar la partida). */
    bool saveWorldEdits() {
        if (!_planetarySystem) return false;
        auto* tp = _planetarySystem->activeTerrestrialMut();
        return tp && tp->vox().saveEdits();
    }
    void levelTerrain(const glm::dvec3& worldPos, double radius, double targetHeight) {
        if (_planetarySystem) _planetarySystem->levelTerrain(worldPos, radius, targetHeight);
    }

    /// The m³ that `levelTerrain` would cut and fill. See `PlanetarySystem::levelVolume`.
    void levelVolume(const glm::dvec3& worldPos, double radius, double targetHeight, double& cutM3, double& fillM3) const {
        cutM3 = fillM3 = 0.0;
        if (_planetarySystem) _planetarySystem->levelVolume(worldPos, radius, targetHeight, cutM3, fillM3);
    }

    /** @brief Cota del agua (m sobre el radio del planeta), o `PlanetarySystem::kNoWater` si aquí
     *  no hay agua. Ver PlanetarySystem::sampleWaterLevel — un hoyo cavado en tierra NO es mar. */
    double getWaterLevelAt(const glm::dvec3& worldPos) const {
        return _planetarySystem ? _planetarySystem->sampleWaterLevel(worldPos)
                                : World::Planet::PlanetarySystem::kNoWater;
    }

    /** @brief Mean sea surface for the nearest planet. Returns false if none. */
    bool getSeaSurfaceAt(const glm::dvec3& worldPos, glm::dvec3& outCenter, double& outSeaRadius) const {
        return _planetarySystem ? _planetarySystem->getSeaSurface(worldPos, outCenter, outSeaRadius) : false;
    }

    /** @brief Current framebuffer height in pixels (editor viewport or window). */
    int getWindowHeight() const {
        if (m_editorViewportH > 0) return m_editorViewportH;
        return _window ? (int)_window->getHeight() : 0;
    }

    /** @brief Current framebuffer width in pixels (editor viewport or window). */
    int getWindowWidth() const {
        if (m_editorViewportW > 0) return m_editorViewportW;
        return _window ? (int)_window->getWidth() : 0;
    }

    Renderer::CascadedShadowMap* getCascadedShadowMap() { return _cascadedShadow.get(); }
    Renderer::Shader* getCascadedShadowShader() { return _cascadeShadowShader.get(); }

    void setImGuiRenderCallback(std::function<void()> cb) { _imguiCallback = std::move(cb); }

    /** @brief Requests a clean (no-HUD) PNG screenshot of the next rendered frame.
     *  Empty path → screenshots/shot_<timestamp>.png. Standalone runtime only. */
    void requestScreenshot(const std::string& path = "");
    
    /**
     * @brief Callback invoked by `MotorInstance` when active scene changes.
     * @note Performs internal copy into owned scene storage.
     */
    void onSceneChanged(Scene::SceneManager* scene) {
        _currentScene = scene;
    }
    /**
     * @brief Callback invoked by `MotorInstance` when viewport camera changes.
     * @note Copies camera state into local owned camera instance.
     */
    void onCameraChanged(Camera* cam) {
        if (!cam) {
            _camera.reset();
            return;
        }
        _camera = std::make_unique<Camera>(cam->position);
        _camera->orientation = cam->orientation;
        _camera->zoom = cam->zoom;
        _camera->speed = cam->speed;
        _camera->sensitivity = cam->sensitivity;
    }

#ifdef HARUKA_NETWORK
    /// Lo que este jugador dice de si mismo, en UNA llamada. `data` es el payload del juego (vida,
    /// inventario, lo que sea); `size = 0` significa "sin cambios", no "vacio".
    void sendPlayerState(uint32_t uuid, const Tools::WorldPos& pos, const Tools::Rotation& rot,
                         const uint8_t* data = nullptr, uint16_t size = 0);
    /// ⚠️ WITHOUT THIS THE PLAYER IS CAPPED AT ~20 m/s AND NOBODY IS TOLD. The zone's S1 filter allows
    /// `maxSpeed * dt + 1 m` between updates and believes the most recent packet, and a transform that
    /// declares nothing declares zero — leaving the 1 m of slack as the only thing letting anyone move.
    /// At 20 Hz that is 72 km/h; a sprint, a vehicle or a descent is silently discarded by the server,
    /// which from the client looks exactly like packet loss. Call it whenever the movement mode changes.




    /// The cluster's world clock (see `Haruka::Network::hasWorldTime`). When there is one, the
    /// planetary simulation is DRIVEN by it instead of accumulating the local frame delta, which is
    /// what puts every player in the same day and the same storm.
    /// Pide al cluster colocar una pieza (ver `Haruka::Network::sendPlacePiece`).
    /// @return el `requestId` con el que reconocer el veredicto, o 0 si no se pudo pedir.
    uint32_t sendPlacePiece(uint32_t actor, uint16_t typeId,
                        const Tools::WorldPos& pos, const glm::dquat& orient);
    /// Pide al cluster tirar un objeto al mundo (ver `Haruka::Network::sendDropItem`).
    /// @return el `requestId` con el que reconocer el veredicto, o 0 si no se pudo pedir.
    uint32_t sendDropItem(uint32_t actor, const Tools::WorldPos& pos, const std::string& kind);
    /// Una acción sobre objetos que YA existen (JOIN/SPLIT/CONTROL/RELEASE, DGS group.h): `target` y,
    /// si la acción la lleva, la otra entidad. El actor es esta sesión. Devuelve el requestId.
    uint32_t sendEntityAction(uint16_t action, uint32_t target, uint32_t other);
    /// Los veredictos de acciones que han llegado desde la ultima vez. Un juego que coloca al
    /// instante necesita esto para poder DESHACERLO cuando el servidor dice que no.
    std::vector<DGS::ActionAck> pollActionResults();
    uint32_t networkSessionUuid() const;
    bool   networkHasWorldTime() const;
    /// Lo que pasa por el cable + RTT al head (ver DGS::Client::stats). Para el panel de depuracion.
    struct NetLinkStats { uint64_t txBytes = 0, rxBytes = 0; float headMs = -1, headMinMs = -1, headAvgMs = -1, headMaxMs = -1;
                          float zoneMs = -1, zoneMinMs = -1, zoneAvgMs = -1, zoneMaxMs = -1; uint32_t pingsLost = 0; std::string zone; };
    NetLinkStats networkLinkStats();
    /// Jugadores / npcs / objetos del mundo que el feed tiene ahora en la escena.
    struct NetCounts { int players = 0, npcs = 0, worldObjects = 0; };
    NetCounts networkEntityCounts() const { const auto c = m_entitySync.counts(); return { c.players, c.npcs, c.worldObjects }; }
    double networkWorldTimeSeconds() const;

    /// Which uuid is US, so the world feed does not spawn a second copy of the local player: the zone
    /// broadcasts the sender's own entity back along with everyone else's. Set it before connecting.
#ifdef HARUKA_NETWORK
    void setLocalPlayerUuid(uint32_t uuid) { m_entitySync.setLocalUuid(uuid); }
#else
    void setLocalPlayerUuid(uint32_t) {}
#endif

    /// "Este objeto del mundo YA LO TENGO YO": el juego lo colocó al pedirlo, con su física, y el
    /// Without this there are TWO — yours, which falls and rolls, and the server's, fixed where you asked
    /// and without physics (the still copy is the one that shows).
    /// Se llama con el uuid que trae el acuse de la acción; si la entidad ya había llegado antes
    /// que el acuse, retira la copia que se creó.
#ifdef HARUKA_NETWORK
    /// Asks the cluster to destroy a world object, and stops showing it meanwhile.
    uint32_t sendRemoveObject(uint32_t uuid);
    /// Edits of the ground (`lastGroundStrokeId`) that the server refused, already taken back here.
    std::vector<uint64_t> takeRejectedGround() { return m_digSync.takeRejected(); }
    std::vector<Network::PlacedPiece> pollPlacedPieces() { return m_entitySync.pollPieces(); }
    void adoptWorldObject(uint32_t uuid) { m_entitySync.adoptWorldObject(uuid, _currentScene); }
#endif

    /// The engine's opaque per-entity payload (an inventory, typically). The wire carries `dataSize`,
    /// so an empty one costs nothing; there was simply no way to reach it from a game.

    /// `channel` decides which wire it takes, because it decides who may hear it: `CHAT_LOCAL` goes
    /// over the UDP link to the ZONE and is filtered by the same interest radius as the world itself;
    /// guild and global go to the social node. Defaults to global.
    void sendPlayerChat(uint32_t uuid, const std::string& username, const std::string& text,
                        uint8_t channel = DGS::CHAT_GLOBAL);
    std::vector<DGS::ChatMessage> pollPlayerChats();
    /// THE SOCIAL PLANE (DGS social_graph.h / law.h): friends, guilds, contracts. A request is a
    /// question to the social node (returns its id, 0 = no network); `pollSocial` is everything it
    /// sent back that is not chat — replies, notices, deltas, guild names, contracts, templates.
    uint32_t sendSocialRequest(const DGS::Social::Request& r) { return m_dgs.isConnected() ? m_dgs.sendSocialRequest(r) : 0u; }
    std::vector<DGS::Packet> pollSocial() { return m_dgs.pollSocial(); }
    /// Lo que el personaje solo OYE (DGS perception.h): puntos anónimos, el último conjunto entero.
    std::vector<DGS::SoundPoint> networkSoundPoints() { return m_dgs.soundPoints(); }
    bool connectDGS(const std::string& headHost, int headPort,
                    const std::string& email,    const std::string& password,
                    const std::string& apiHost = "", int apiPort = 0);
    /// The cluster client itself, for what a GAME says to its own cluster (`setProfile`, before `connectDGS`)
    /// and the engine has no opinion about: such things get no function or parameter of their own here.
    DGS::Client& dgs() { return m_dgs; }
    bool isNetworkConnected() const;
    int  getGhostCount()      const;
    /// ⚠️ "DOES THE ZONE HEAR ME?" (see `EntitySync::selfEchoAgeS`): age in seconds of the last echo the
    /// zone returned of YOUR transform; -1 until one arrives. The debug panel shows it as "zone hears you".
    double networkSelfEchoAgeS() const { return m_entitySync.selfEchoAgeS(); }
#endif

    /** @brief Attaches a game interface — run() will call onInit/onUpdate/onShutdown automatically. */
    void setGameInterface(GameInterface* gi) { _gameInterface = gi; }

    /** @brief Starts runtime using a scene path bootstrap. */
    void run(const std::string& startScenePath, bool headless = false);
    /// EL CLIENTE DE DEPURACIÓN (`--debug-client [host[:port]]`, Network/DebugClient.h): si está en
    /// `argv`, arranca el motor SIN juego y sin escena, mostrando el clúster DGS como cajas y puntos,
    /// y devuelve true cuando se cierra. Si no se pidió, devuelve false y no hace nada. El `main` de
    /// un juego lo llama primero: `if (app.runDebugClientIfRequested(argc, argv)) return 0;`.
    bool runDebugClientIfRequested(int argc, char** argv);
    /** @brief Initializes systems from a scene instance. */
    void init(Scene::SceneManager& scene);
    /** @brief Recreates all size-dependent FBOs when the viewport is resized. */
    void recreateFBOs(int newWidth, int newHeight);
    /** @brief Sets the viewport-owned FBO that the editor render path writes into.
     *  Must be called after recreateRenderTarget() on the viewport side. */
    void setEditorTarget(Renderer::RenderTarget* rt) { _editorTarget = rt; }
    /** @brief Sets the render size used in editor mode (when no Window exists). */
    void setEditorViewportSize(int w, int h);
    /** @brief Scans current scene and initialises PlanetarySystem with planet objects. */
    void initPlanetarySystem();
    /** @brief Loads scene data from disk path. */
    void loadScene(const std::string& scenePath);
    /** @brief Builds the render queue with frustum culling and LOD management. */
    void buildRenderQueue();
    /** @brief Renders one frame and updates timing state. */
    /// Drena lo que el cluster ha mandado y lo convierte en objetos de la escena (ver la nota larga
    /// en la definicion). Es SIMULACION, no render: el bucle del juego la llama antes de dibujar.
    void renderFrame();
    /** @brief Frame rendering body (logic-only path). */
    void renderFrameContent();   // LA LISTA de pases (ver ApplicationRender.cpp)
    // Los pases, en el orden de la lista. Cada uno con su trozo; `RenderFrame` con lo compartido.
    void frameBegin(RenderFrame& f);
    void passCompute(RenderFrame& f);
    void passSky(RenderFrame& f);
    void passSceneSetup(RenderFrame& f);
    void passSceneObjects(RenderFrame& f);
    void passProps(RenderFrame& f);
    void passPlanetUpdate(RenderFrame& f);
    void passShadows(RenderFrame& f);
    void passPlanet(RenderFrame& f);
    void passGameWorld(RenderFrame& f);
    void passPrecipitation(RenderFrame& f);
    void passLightning(RenderFrame& f);
    void passFluid(RenderFrame& f);
    void passClouds(RenderFrame& f);
    void frameEnd(RenderFrame& f);
    /** @brief Releases allocated runtime resources. */
    void cleanup();

private:
    friend class Haruka::Renderer::MotorInstance;
    
#ifdef HARUKA_NETWORK
    DGS::Client m_dgs;
    /// Las entidades remotas en la escena (crear/mover/caducar): Network/EntitySync.h.
    Haruka::Network::EntitySync m_entitySync;
    Haruka::Network::DigSync    m_digSync;          ///< the dug ground, shared
    std::vector<DGS::ActionAck> m_gameAcks;         ///< verdicts that are the game's (not of digging)
    uint64_t                    m_groundEpoch = 0;  ///< `VoxWorld::strokesEpoch` the received digging was applied on
    /// Once per frame, before drawing: entities, dug ground, verdicts.
    void syncNetwork();
    std::vector<Scene::SceneObject> m_ghostObjects;
    std::unique_ptr<Haruka::Network::DebugClient> m_debugClient;   ///< --debug-client (null = juego normal)
    /// Regenera el planeta hogar con la descripción del world_node (ApplicationNetwork.cpp).
    void applyWorldInfo();
    uint64_t m_worldInfoApplied = 0;   ///< `WorldInfo::version` ya aplicada (0 = ninguna)

    enum class LoginState { Idle, Show, Connecting, Failed, Done };
    LoginState  m_loginState   = LoginState::Idle;
    std::string m_loginEmail;
    std::string m_loginUsername;
    std::string m_loginError;

    void renderLoginScreen();
#endif

    /** @brief The main application window. */
    std::unique_ptr<Haruka::Core::Window> _window = nullptr;
    /** @brief RHI device (backend gráfico). Se crea tras la Window; declarado después para
     *  destruirse ANTES que la Window (libera el contexto GL mientras la ventana aún existe). */
    std::unique_ptr<Haruka::RHI::Device> _device = nullptr;
    /** @brief The currently active scene. */
    Scene::SceneManager* _currentScene = nullptr;
    /** @brief The owned scene instance. */
    std::unique_ptr<Scene::SceneManager> _ownedScene;
    /** @brief The active camera instance. */
    std::unique_ptr<Camera> _camera;
    
    /** @brief The main shader instance. */
    /** @brief Cielo atmosférico de fondo (pase 3 migrado a PSO/Context). Sin VBO ni VAO propios:
     *  el triángulo fullscreen sale de gl_VertexID y el VAO (vacío) lo aporta el pipeline. */
    /// EL CIELO Y EL CLIMA DEL FRAME (Renderer/SkyPass.h): lluvia, nieve, viento, mojado, aire.
    Haruka::Renderer::SkyPass   m_sky;
    /// LA LUZ DEL FRAME POR FISICA (Sol, Luna, aire, exposicion): Renderer/SkyLight.h, binding 31.
    Haruka::Renderer::SkyLight  m_skyLight;
    EditView                    m_editView;   ///< ver setEditView
    bool                        m_localLamp = false;
    float                       m_rainOverride = [] {
        const char* e = std::getenv("HARUKA_RAIN");
        return (e && e[0]) ? std::max(-1.0f, std::min(1.0f, (float)std::atof(e))) : -1.0f;
    }();
    /** @brief Lluvia/nieve como GEOMETRÍA en el pase de escena (con depth), no como filtro de pantalla. */
    Renderer::PrecipitationRenderer m_precip;
    /// LO QUE PISA EL SUELO: todo cuerpo de la física que lo toca estampa su peso (`World/Props/PlantBend.h`) y todo
    /// prop lo lee y se dobla con su física. Se rellena en `passCompute` (`updatePushField`), antes de los props.
    Renderer::GroundField m_pushField;
    bool m_pushFieldInit = false;
    /// LAS HUELLAS que se dibujan: la lista de `m_groundLayer` repintada cada frame alrededor de la cámara (30 m, 3 cm por téxel).
    Renderer::GroundField m_markField;
    bool m_markFieldInit = false, m_markFieldEmpty = true;
    void updateGroundMarks(RHI::Context* ctx);   ///< huellas: de la lista a la ventana que lee el terreno
    void updatePushField(RHI::Context* ctx);
    World::Lightning m_lightning;   ///< (27-11) los rayos junto al jugador: canal, descargas, trueno (`World/Lightning.h`)

    /** @brief MÁSCARA DE EXPOSICIÓN AL CIELO: un shadow map con la "luz" en el CÉNIT → dice qué
     *  tienes ENCIMA. El depth de la escena descarta lo que tiene algo DELANTE; esto descarta lo que
     *  está bajo cubierto, que es otra pregunta y necesita su propio pase. */
    /// SOMBRA DEL SOL + MASCARA CENITAL (Renderer/ShadowPass.h).
    Haruka::Renderer::ShadowPass m_shadows;
    /** @brief Agua acumulada en el suelo [0,1]. Se INTEGRA (subir rápido, secar lento) → el suelo
     *  sigue mojado tras la lluvia. Es, de hecho, el canal "mojado" de la capa granular. */
    /** @brief Las HUELLAS: la lista (GL-free, compartible con el servidor). Se pintan con el campo
     *  genérico de suelo (`ground_field.frag`: hundido + reborde, aditivo). */
    World::Materials::MaterialTable m_materials;   // ANTES que la capa: la capa guarda un puntero a ella
    World::GroundLayer         m_groundLayer{ &m_materials };
    World::GroundMaterial      m_coverSnow = World::Materials::kNone, m_coverArid = World::Materials::kNone;
    World::Materials::GroundField m_groundField;
    World::Materials::GroundField::Config m_groundGiven;   ///< la del juego, para aplicarla cuando haya planeta
    bool m_groundWasGiven = false;
    float  m_groundBudgetMs = 0.5f;     ///< ms por frame para avanzar el campo de suelo (lazo cerrado sobre `m_groundSteps`)
    size_t m_groundSteps = 256;         ///< pasos-de-celda por frame que caben en ese presupuesto (se ajusta solo)
    void advanceGround();
    /// ¿Manda este proceso en el campo? Offline sí; conectado a una zona, no: la simula el nodo y aquí se aplica lo que
    /// manda (`PKT_FIELD_STATE`).
    bool groundAuthority();
    bool m_groundWasAuthority = true;   ///< para vaciar el campo al conectarse (ver `GroundField::clearCells`)
    float  m_groundCellPx = 24.0f;      ///< se materializan las celdas que ocupan al menos estos píxeles; más lejos, la estimación
    std::vector<uint32_t> m_groundPacked;   ///< el campo empaquetado para el terreno (`GroundField::packGpu`)
    uint64_t m_groundPackedVersion = ~0ull;
    /// Las paredes del campo volumétrico → cuerpos de Jolt. Por frame, sólo lo que cambió de revisión.
    /// Las paredes del campo volumetrico → Jolt, y el anillo del suelo cercano: World/Vox/VoxSystem.h.
    World::Vox::VoxSystem m_vox;
    /// The physics the scene's objects declare (`components.collider` / `components.hinge`): World/SceneBodies.h.
    World::SceneBodies m_sceneBodies;
    void syncSceneBodies() {
        if (!_camera) return;
#ifdef HARUKA_MOD_PHYSICS
        m_sceneBodies.sync(_currentScene, getPhysicsEngineOrNull(), glm::dvec3(_camera->position));
#else
        m_sceneBodies.sync(_currentScene, nullptr, glm::dvec3(_camera->position));
#endif
    }
    /// What the scene's included files bring (a city: tens of thousands of objects), read and built on the job pool
    /// while the scene already runs (`SceneLoader::parseIncludes`): added here, on the main thread, once ready, and
    /// their terrain shapes go to their planet then. Defined in Application.cpp.
    void syncSceneIncludes();
public:
    const World::SceneBodies& sceneBodies() const { return m_sceneBodies; }
private:
    void syncVoxColliders() { World::Vox::VoxSystem::Frame vf; vf.camera = _camera.get(); vf.planets = _planetarySystem.get(); vf.physics = getPhysicsEngineOrNull(); m_vox.syncColliders(vf); }
    std::string m_worldEditsDir;
    /** @brief The lamp shader instance. */
    std::unique_ptr<Renderer::Shader> _lampShader;
    /** @brief The shadow shader instance. */
    /** @brief The HDR shader instance. */
    std::unique_ptr<Renderer::HDR> _hdr;
    /** @brief The bloom shader instance. */
    std::unique_ptr<Renderer::Bloom> _bloom;
    /** @brief The SSAO shader instance. */
    std::unique_ptr<Renderer::SSAO> _ssao;
    /** @brief Offscreen HDR scene target for the standalone post-processing stack
     *  (render-scale source + bloom/fxaa input). Sized to renderScale*window. */
    /// EL POST-PROCESO (target a escala de render, bloom, composite FXAA+upscale): Renderer/PostPass.h.
    Haruka::Renderer::PostPass m_post;
    bool m_postActive = false;             // `m_post.active()` de este frame (lo leen varios pases)
    // Bloom ping-pong targets (own FBOs — the Bloom class isn't ping-pong shaped).
    // === MIGRADO A PSO (primer pase de la ruta Vulkan) ===
    // Los draws van por el Context del RHI (beginRenderPass/bindPipeline/bindVertexBuffer/
    // bindUniformBuffer/bindTexture/draw) en vez de glUseProgram+glBindVertexArray+glDrawArrays.
    // Los uniforms SUELTOS (threshold/horizontal) — que NO existen en Vulkan — viven ahora en el
    // UBO BloomParams (binding 2). Ver assets/shaders/bloom_extract.frag / bloom_blur.frag.
    // (F1) COPIA de la profundidad de la escena, para que el pase de AGUA la muestree y sepa cuánta
    // agua atraviesa el rayo (reversed-Z: dist = near / z). Es una copia y no el propio depth de la
    // escena porque leer una textura ATADA al FBO activo es un feedback loop (comportamiento
    // indefinido). El blit cuesta poco y la GPU está ociosa.
    Haruka::RHI::RenderPassHandle m_sceneDepthCopy;
    int m_depthCopyW = 0, m_depthCopyH = 0;

    /// ⚠️ UN UBO POR DRAW, NO UNO COMPARTIDO. En OpenGL cada draw se ejecuta al vuelo y reescribir
    /// el mismo buffer entre draws funciona; en Vulkan los comandos se GRABAN y todos acaban leyendo
    /// el ULTIMO valor escrito. El bloom hace 1 + 2xN draws con parametros distintos, asi que en
    /// Vulkan el extract se quedaba con `threshold = 0` —la escena ENTERA entraba al bloom— y el
    /// desenfoque horizontal se volvia vertical. Medido: el frame salia **1,48x mas claro** que en GL,
    /// y con el bloom apagado los dos backends daban la MISMA imagen hasta la decima.
    // Present/composite (pase 2 migrado): FXAA + bloom + upscale a pantalla.
    /** @brief Bright-pass + separable blur of a scene color texture. Toma y devuelve HANDLES RHI
     *  (no ids GL): toda la cadena bloom→composite dibuja por el Context (ruta PSO). Handle
     *  inválido = los pipelines no se pudieron crear → componer sin bloom. */
    /** @brief The IBL shader instance. */
    std::unique_ptr<Renderer::IBL> _ibl;
    /** @brief The point shadow shader instance. */
    std::unique_ptr<Renderer::PointShadow> _pointShadow;
    /** @brief The GPU instancing instance. */
    /** @brief The cascaded shadow map instance. */
    std::unique_ptr<Renderer::CascadedShadowMap> _cascadedShadow;
    /** @brief The raycast system instance. */
    std::unique_ptr<Physics::RaycastSimple> _raycastSystem;
    /** @brief The world system instance. */
    std::unique_ptr<World::WorldSystem> _worldSystem;
    /** @brief The planetary system instance. */
    std::unique_ptr<World::Planet::PlanetarySystem> _planetarySystem;
#ifdef HARUKA_MOD_FLUIDS
    /** @brief Hito 2: host del stack de fluido (ríos/lagos/splash) frente al jugador. */
#endif
    /** @brief The physics engine instance. */
#ifdef HARUKA_MOD_PHYSICS
    std::unique_ptr<Physics::PhysicsEngine>      _physicsEngine;
    std::unique_ptr<World::WorldSystemProvider> _worldProvider; // adaptador mundo→física (vive con el motor)
#endif
    // Editor viewport target — set explicitly by viewport, bypasses MotorInstance singleton split.
    Renderer::RenderTarget* _editorTarget = nullptr;
    // Editor viewport size (used when no _window exists).
    int m_editorViewportW = 0;
    int m_editorViewportH = 0;
    /** @brief True when running with --headless (no visible window, no ImGui). */
    bool m_headless = false;
    /** @brief True cuando el impl de ImGui GL está activo (solo backend OpenGL). Con Vulkan no hay
     *         impl (fase 7 → ImGui_ImplVulkan) y no se pinta la UI; la escena 3D es RHI y sí corre. */
    bool m_imguiGL = false;
    /** @brief True cuando el impl de ImGui Vulkan está activo (fase 7: ImGui_ImplVulkan). La UI se
     *         graba en el command buffer del frame ANTES de presentar (VKDevice::drawImgui). */
    bool m_imguiVK = false;
    /** @brief Factor físico/lógico del swapchain (DPI). Si > 1, el viewport de ImGui y el atlas de
     *         fuentes se escalan a esa resolución (texto nítido); DisplaySize se mantiene lógico. */
    float m_imguiFbScale = 1.0f;

    // Resets to 0 on each init(); renderFrameContent logs the first 5 frames per init.
    int _diagFramesLeft = 0;

    // Render targets
    
    // Primitives (LOD spheres for celestial bodies)
    std::unique_ptr<Renderer::Mesh> sphereLOD[4];
    
    // Shaders (cached to avoid recreation every frame)
    std::unique_ptr<Renderer::Shader> _geomShader;
    std::unique_ptr<Renderer::Shader> _ssaoShader;
    std::unique_ptr<Renderer::Shader> _lightShader;
    // (_compositeShader eliminado: el present dibuja por PSO/Context — m_presentPSO.)
    std::unique_ptr<Renderer::Shader> _flatShader;
    std::unique_ptr<Renderer::Shader> _cascadeShadowShader;
    // Pase de ESCENA (objetos) migrado a PSO/Context. Dos variantes de fragment (final/preview)
    // → el pipeline se recrea si cambia useFinalLook.

    // Preview de MATERIAL del editor: siempre el look final, sin depender de los ajustes de render
    // del usuario (ver renderMaterialPreview).
    Haruka::RHI::OwnedPipeline m_matPreviewPSO;

    // Pase INSTANCIADO de piezas de construcción: mismo Vertex (binding 0) + stream de instancia
    // (binding 1). Un draw por modelo. Ver ApplicationRender.cpp (recolección + dibujo).

    /// LOS PROPS DEL MUNDO (scatter, registro, pase instanciado, sombras, colliders, rotura).
    World::Props::PropSystem  m_props;
    World::ViewCull m_frameView;         ///< ver frameView()
#ifdef HARUKA_MOD_FLUIDS
    World::Water::LiquidSea   m_liquidSea;   ///< el mar como niveles anidados de líquido (de serie desde el 27-11)
    World::Water::LiquidSea::Frame liquidFrame(int viewW, int viewH);
#endif
    /// LAS NUBES VOLUMETRICAS (horneado del cielo, marcha reducida, composicion): Renderer/CloudPass.h.
    Haruka::Renderer::CloudPass     m_clouds;
    /// LO QUE TAPA LA ESCENA (Hi-Z) para el recorte por oclusión de `m_frameView` (Renderer/DepthPyramid.h).
    Haruka::Renderer::DepthPyramid  m_depthPyramid;
    bool m_depthPyramidInit = false;
    /// Perspectiva aérea del frame (lib/aerial.glsl): x = 1/L (por metro) · y = día. Sale del clima
    /// en la cámara al montar el cielo y va al terreno, a los props y a las nubes: un solo aire.

    /// TEXTURA DE RELLENO 1x1 blanca para los slots de material que un objeto NO tiene.
    /// ⚠️ No es cosmética: en OpenGL un sampler sin atar lee negro y el guard `hasTex()` del shader
    /// lo hace inofensivo, pero en Vulkan el descriptor queda INDEFINIDO y muestrearlo da basura —
    /// los props salían GRISES en vez de con su color. Se ata algo válido a TODOS los slots que el
    /// shader declara; el shader sigue ignorándolos por la máscara.

    /// PropParams (binding 6), UNO POR PROTOTIPO.


    /// ALAMBRE DE LA MALLA DE COLISION (diagnostico): Renderer/CollisionWire.h.
    Haruka::Renderer::CollisionWire m_wire;
    /// Líneas de depuración del --debug-client (Renderer/DebugLines.h) y su frame: SOLO líneas, sin
    /// planeta, cielo, agua ni nubes (ApplicationRender.cpp).
    Haruka::Renderer::DebugLines m_debugLines;
    void renderDebugClientFrame();
public:
    /** @brief Activa el alambre de la malla de colisión (F-tecla del juego / editor). */
    void setCollisionWireframe(bool on) { m_wire.setEnabled(on, getPhysicsEngineOrNull()); }
    bool isCollisionWireframe() const { return m_wire.enabled(); }
private:


    // ImGui injection callback (set by editor viewport)
    std::function<void()> _imguiCallback;

    // Optional game interface — used by standalone runtime (not editor)
    GameInterface* _gameInterface = nullptr;
    bool m_cleanedUp = false;

    // Screenshot: captured at the end of the 3D pass (before ImGui) for a clean
    // world frame with no HUD. See requestScreenshot() / captureScreenshotIfPending().
    bool m_screenshotPending = false;
    std::string m_screenshotPath;
    void captureScreenshotIfPending(int width, int height);

    float _exposure = 1.0f;

    /** @brief Timing state for frame time and FPS calculation. Updated in renderFrame(). */
    std::chrono::time_point<std::chrono::high_resolution_clock> _frameStart;
    float _lastFrameTimeMs = 0.0f;
    float _lastFps         = 0.0f;
    uint64_t _fpsFrameCount  = 0;
    double   _fpsLastTime    = 0.0;

    /** @brief The time elapsed since the last frame. */
    float deltaTime = 0.0f;

    /** @brief Reloj de los diagnósticos periódicos del render (segundos acumulados). Es ESTADO DE
     *  LA APLICACIÓN, no una estática de función: dos Application (editor + juego, o un test) tienen
     *  cada una su frame y su cadencia de log. */
    double m_diagClock   = 0.0;
    
    /** @brief The vertex array object for the screen quad. */
    Haruka::RHI::OwnedBuffer m_uboPerFrameH;
    /// LAS LUCES DEL FRAME: Renderer/FrameLights.h.
    Haruka::Renderer::FrameLights m_lights;
    /// EL PASE DE ESCENA (objetos + construccion instanciada): Renderer/ScenePass.h.
    Haruka::Renderer::ScenePass m_scene;
    /** @brief Sets up the screen quad for post-processing. */

    /** @brief The render quality preset. */
    // Defined in Application.cpp, not `inline static` (Windows: one copy, in the engine — Core/Export.h).
    HARUKA_API static int s_renderQualityPreset; // 0=Low,1=Medium,2=High,3=Ultra (default 2)
    HARUKA_API static bool s_enableHDR;
    HARUKA_API static bool s_enableBloom;
    HARUKA_API static bool s_enableSSAO;
    HARUKA_API static bool s_enableIBL;
    HARUKA_API static bool s_enableShadows;

    HARUKA_API static float s_layerMaxDistance[6];   // per layer, in Application.cpp

    /** @brief Statistics for rendered geometry. */
    // Cached static render queue (rebuilt only when the scene object set changes).
    // Parte ESTÁTICA de la cola (todo menos los fantasmas de red, que se añaden y quitan por frame)
    // y qué objetos ya están clasificados: la reconstrucción INCREMENTAL de `syncSceneRenderQueue`.
    Scene::RenderQueueState m_renderQueue;
    size_t m_renderQueueObjCount = (size_t)-1;
    bool   m_renderQueueDirty = true;

    int _iRenderedVertices      = 0;
    int _iRenderedTriangles     = 0;
    int _iRenderedDrawCalls     = 0;
    int _iTotalVertices         = 0;
    int _iTotalTriangles        = 0;
    int _iTotalDrawCalls        = 0;

    // Último desglose de geometría del terreno (lo rellena el render tras el pase del planeta).
    World::Planet::TerrestrialPlanet::RenderStats m_terrainStats;
};

}} // namespace Haruka::Core

                 // back-compat alias (migration)
