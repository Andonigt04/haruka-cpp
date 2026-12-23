/**
 * @file PlanetarySystem.h
 * @brief Planetas, órbitas, terreno, clima y render SimplePlanet.
 *
 * @par API Status — FROZEN
 * Breaking changes will not be made without a major version bump.
 */
#pragma once

#include <unordered_set>
#include <memory>
#include <vector>
#include <string>
#include <unordered_map>
#include <functional>
#include <cmath>
#include <nlohmann/json.hpp>
#include "Haruka/Tools/MathTypes.h"
#include "Haruka/World/Planet/Planet.h"                            // TerrestrialPlanet (el planeta se crea a sí mismo)
#include "Haruka/Core/Scene/SceneManager.h"
#include "Haruka/World/Terrain/TerrainSample.h"     // WorldGenParams
#include "Haruka/World/WeatherSystem.h"              // WeatherSystem
#include "Haruka/World/GroundStroke.h"               // an edit of the ground, as it is shared
#include "Haruka/World/GroundLayer.h"                // GroundMaterial
#include "Haruka/World/Materials/GroundField.h"      // el campo de suelo que lee groundCoverAt
#include "Haruka/World/Vox/CaveSystem.h"
#include "Haruka/World/Vox/IslandSystem.h"
#include "Haruka/World/Planet/Orbit.h"                // OrbitElements (Kepler con elementos precesantes)
#include "Haruka/Tools/PlanetaryTypes.h"           // PlanetFace (GL-free)
#include "Haruka/RHI/RHITypes.h"

namespace Haruka::Core::Scene { struct SceneObject; }
namespace Haruka::World::Planet {
    /** @brief Una entrada `"type": "Cave"` de la escena → su definición (centro relativo al planeta
     *  en `planetPos`). Es LA interpretación, la misma para el juego al cargar y para el editor al
     *  sincronizar; si divergieran, lo que se pinta no sería lo que se juega. */
    Vox::CaveDef   caveDefFromSceneObject(const Core::Scene::SceneObject& obj, const glm::dvec3& planetPos);
    Vox::IslandDef islandDefFromSceneObject(const Core::Scene::SceneObject& obj, const glm::dvec3& planetPos);
    /** @brief ¿Definen lo mismo? (nombre, centro a 1e-9, tamaños, mapas). */
    bool sameCaveDef(const Vox::CaveDef& a, const Vox::CaveDef& b);
    bool sameIslandDef(const Vox::IslandDef& a, const Vox::IslandDef& b);
    struct GeologyConfig;
} // namespace Haruka::World::Planet
namespace Haruka::World::Terrain {
    struct TerrainGridConfig;
} // namespace Haruka::World::Terrain


namespace Haruka::World::Planet {

/**
 * @brief Sistema planetario: órbitas, terreno, clima y renderizado simple.
 *
 * Gestiona la lista de planetas (con órbitas Kepler analíticas), el terreno
 * muestreable (ReferenceSurface + altura editada), el clima global (WeatherSystem),
 * y los planetas "SimplePlanet" para testing/rendering con texturas procedurales.
 */
class PlanetarySystem {
public:
    PlanetarySystem();
    ~PlanetarySystem();

    /** @brief Configuración de superficie: tiling de textura y resolución procedural. */
    struct SurfaceConfig {
        float       tiling = 100.0f;
        int         texRes = 512;   // biome map procedural texture resolution (width); height = width/2
        int         macroRes = 2048; // macro-variation texture resolution (width); height = width/2
        /**
         * @brief Fracción de la superficie por ENCIMA del nivel del mar [0,1].
         *
         * El nivel del mar se DERIVA de esto (cuantil de la distribución de alturas), no al revés.
         * Así "cuánta tierra tiene el planeta" es un número que se declara y se cumple, en vez de
         * lo que salga del reparto de placas de esa semilla. 0.29 = la Tierra.
         */
        float       landFraction = 0.29f;
        /**
         * @brief Mapa EQUIRECTANGULAR de zonas (PNG con colores planos), o vacío.
         *
         * Cada color corresponde al `zone` de un material de `materials`. Cuando existe, decide
         * qué material hay en cada punto y qué está bajo el agua — y entonces `landFraction` deja
         * de usarse: el mar lo dibuja el mapa, no una estadística.
         */
        std::string zoneMap;

        /**
         * @brief Mapa EQUIRECTANGULAR de ELEVACIÓN (PNG en gris), o vacío.
         *
         * El canal rojo, 0..255, se mapea linealmente a `elevationRange` en metros. Sustituye al
         * relieve de las placas, que es casi BINARIO —fondo oceánico o meseta continental— y por eso
         * no puede tener cordilleras: casi toda la tierra acaba a la misma cota.
         *
         * A 4096² son ~9,8 km por téxel. Suena basto y no lo es para este uso: la malla base tiene
         * un vértice cada 39 km, así que el mapa es 4× más fino que lo que puede representar. El
         * relieve por debajo de eso lo pone el detalle procedural.
         */
        std::string elevationMap;
        /** @brief Metros a los que corresponden el 0 y el 255 del mapa. */
        glm::vec2   elevationRange = glm::vec2(-4000.0f, 4000.0f);
    };

    /** @brief Planeta con órbita Kepler analítica. */
    struct Planet {
        std::string name;
        Tools::WorldPos position;
        double radius;
        SurfaceConfig surface;              // texture-driven surface config
        bool isHome = false;                // planeta del jugador (flags.originShiftingTarget)
        uint32_t seed = 0;                  // semilla auto-generada para generación determinista

        // --- ÓRBITA (Kepler ANALÍTICO): posición = función del tiempo → ESTABLE (sin deriva de
        // integración) y depurable. orbitParent = índice del cuerpo central (Sol) en m_planets, o -1
        // (estático). Plano orbital = base ortonormal (u,v); foco en el cuerpo padre. ---
        int    orbitParent = -1;          // índice del cuerpo central en m_planets (-1 = estático)
        // ⚠️ La FUENTE DE VERDAD del plano orbital son los ELEMENTOS, no una base (u,v) guardada.
        // Con la base congelada al cargar la escena la órbita no puede precesar, y sin precesión es
        // exactamente periódica: la misma elipse para siempre, que es lo que se lee como "rail".
        // Ver core/planet/orbit.h. `orbitA/Ecc/Period/Phase` siguen aquí porque son parte de los
        // elementos y hay API pública que los expone.
        double orbitA      = 0.0;         // semi-eje mayor (m)
        double orbitEcc    = 0.0;         // excentricidad MEDIA [0,1) (0 = círculo)
        double orbitPeriod = 0.0;         // periodo (s); <=0 = no orbita
        double orbitPhase  = 0.0;         // anomalía media en t=0 (rad)
        OrbitElements orbit;   // elementos completos + tasas de precesión
    };

    void init();
    /** @brief Actualiza órbitas, clima, y SimplePlanets. @param dt Delta time en segundos. */
    void update(double dt, const glm::dvec3& cameraPos);

    /** @brief Configura órbita Kepler para un planeta. @return false si no encuentra planetName. */
    bool setPlanetOrbit(const std::string& planetName, const std::string& parentName,
                        double periodSeconds, double ecc = 0.0);

    /** @brief Obtiene centro y radio del planeta activo (el más cercano a la cámara). */
    bool getActivePlanet(glm::dvec3& center, double& radius) const;
    /** @brief Overload de compatibilidad (ignora reliefStrength). */
    bool getActivePlanet(glm::dvec3& center, double& radius, float& /*reliefStrength*/) const {
        return getActivePlanet(center, radius);
    }
    /** @brief Nombre del planeta activo. */
    /** @brief Nombre del planeta activo, por REFERENCIA.
     *
     *  ⚠️ Devolvía `std::string` por VALOR, y está en el camino caliente: `sampleTerrainHeight` lo
     *  llama para elegir el planeta, y el solver de partículas del fluido llama a `sampleTerrainHeight`
     *  ~1600 veces por frame (400 partículas × 3 iteraciones de densidad). Una asignación de heap por
     *  muestreo de terreno, para comparar un nombre que no cambia. */
    const std::string& getActivePlanetName() const;

    /** @brief TerrestrialPlanet del planeta activo (el que da el campo ecológico + cota de props).
     *  Busca por NOMBRE (m_planets y m_simplePlanets no comparten índice cuando el planeta se
     *  añadió por `addSimplePlanet`). nullptr si no hay planeta con superficie. */
    const TerrestrialPlanet* activeTerrestrial() const;
    /** @brief VISTA DE EDICIÓN a todos los planetas con superficie: agua visible o no, y la vista de
     *  depuración del terreno (15 = cota sobre el nivel del mar; −1 = la del entorno). */
    void setEditView(bool waterVisible, int terrainDebugView) {
        for (auto& p : m_simplePlanets) { p->setWaterVisible(waterVisible); p->setTerrainDebugView(terrainDebugView); }
    }
    /** @brief Igual, MUTABLE: hace falta para entregarle al planeta activo el suelo cercano que
     *  monta la física (`setNearGroundRing`). Delega en la versión const — una sola búsqueda. */
    TerrestrialPlanet* activeTerrestrialMut() {
        return const_cast<TerrestrialPlanet*>(activeTerrestrial());
    }

    /** @brief Parámetros de generación del planeta activo. */
    bool getActivePlanetParams(Terrain::WorldGenParams& out, double& outRadius) const;

    /** @brief Constante para "sin agua". */
    static constexpr double kNoWater = -1e30;
    /** @brief Nivel del agua en un punto del mundo (kNoWater si no hay).
     *
     *  Incluye LA OLA: el gemelo CPU (`core/planet/ocean_wave.h`) evaluado con el mismo reloj que el
     *  shader, así que la cota que devuelve es la de la superficie que se está viendo, no la del mar
     *  en reposo. */
    double sampleWaterLevel(const glm::dvec3& worldPos) const;
    /// La misma cota sin mirar la zona con dueño (`setWaterOwner`): lo que ese dueño lee por su borde.
    double sampleWaterLevelOutsideOwner(const glm::dvec3& worldPos) const;

    /** @brief UN SOLO AGUA EN CADA SITIO: dentro de este rectángulo manda otro fluido (el líquido 3D). No se dibuja el
     *  agua de siempre y la cota que se nada es `level(posición)`; si `level` da NaN (aún sin dato), la de siempre.
     *  `lengthX` = 0 lo quita. */
    /// `velocity` (21-11, `LiquidSea`): la corriente en la superficie del dueño (mundo, m/s); vacía = la del estado del mar.
    struct WaterOwner : TerrestrialPlanet::WaterOwnerRect {
        std::function<double(const glm::dvec3&)> level;
        std::function<glm::dvec3(const glm::dvec3&)> velocity;
        /// (05-12) LA PRESIÓN del líquido sobre la piel de un cuerpo que él resuelve (ver `IWorldProvider::waterPressureAt`).
        std::function<bool(const glm::dvec3*, const glm::dvec3*, size_t, double*)> pressure;
    };
    void setWaterOwner(const WaterOwner& o);
    /** @brief QUIÉN DECIDE EL AGUA para la física (20-11, punto 15, decidido con Andoni). `true`: el ESTADO DEL MAR determinista
     *  (función pura del reloj del mundo, el mismo en el servidor y en cada cliente): `sampleWaterLevel` no mira la zona con dueño
     *  (el líquido fino, que no es determinista entre máquinas: es lo que se VE y la predicción local). Lo pone la aplicación cuando
     *  hay sesión de red; sin red, `false` (se nada lo que se ve). */
    void setWaterAuthoritySeaState(bool on) { m_waterAuthoritySea = on; }
    bool waterAuthoritySeaState() const { return m_waterAuthoritySea; }

    /** @brief Profundidad de la columna de agua en un punto (m; 0 si no hay agua).
     *
     *  Es la del mar EN REPOSO (nivel − suelo), que es la que gobierna el bajío y la rompiente — la
     *  misma que el shader le pasa a `harukaShoalAmp`. No es "cuánto me cubre": para eso está la
     *  diferencia entre `sampleWaterLevel` y tu propia cota. */
    double sampleWaterDepth(const glm::dvec3& worldPos) const;

    /** @brief EL ESTADO DEL MAR vigente: la cota de la lámina (con la marea). La MISMA que se subió a la GPU este
     *  frame (`TerrestrialPlanet::setOceanState`) y la que toman las columnas. */
    const Water::OceanState& oceanState() const { return m_oceanState; }

    /** @brief VELOCIDAD del agua en la superficie (m/s, marco del mundo). Cero si no hay agua.
     *
     *  El movimiento orbital de la ola de Gerstner — lo que EMPUJA a un cuerpo flotante en vez de solo
     *  mecerlo. Ver `Haruka::World::Water::oceanWaveVelocity` para la derivación y sus límites (es la
     *  velocidad en la superficie; no decae con la inmersión). */
    glm::dvec3 sampleWaterVelocity(const glm::dvec3& worldPos) const;
    /** @brief (05-12) La PRESIÓN del líquido (Pa) en cada cara de una piel (`p`, normal `n` hacia el agua), si el líquido con dueño resuelve
     *  ese cuerpo. false = no (fuera de su zona, en red con el estado del mar determinista, o con celdas que no lo resuelven): el cuerpo flota
     *  con la cota. Ver `IWorldProvider::waterPressureAt`. */
    bool sampleWaterPressure(const glm::dvec3* p, const glm::dvec3* n, size_t count, double* outPa) const;
    /// Espuma (0..1) en la superficie del agua. Gemela de `sampleWaterVelocity`; ver `oceanFoam`.
    float      sampleWaterFoam(const glm::dvec3& worldPos) const;

    /** @brief Cobertura de suelo en un punto: un material de la tabla (`World/Materials/MaterialTable.h`) y cuánto. */
    struct GroundCover {
        GroundMaterial material = Materials::kNone;
        float                  amount   = 0.0f;
    };
    GroundCover groundCoverAt(const glm::dvec3& worldPos, float snowAccum) const;
    /** @brief PUENTE hasta que exista el campo de suelo (docs/guides/MATERIALES.md, paso 3): qué fila de la tabla es la
     *  capa que deja la nieve del clima y cuál la del suelo árido. Lo dice el juego: el motor no conoce los nombres.
     *  kNone (por defecto) = esa capa no existe. */
    void setCoverMaterials(GroundMaterial snow, GroundMaterial arid) { m_coverSnow = snow; m_coverArid = arid; }
    /** @brief EL CAMPO DE SUELO (`World/Materials/GroundField.h`): si está, `groundCoverAt` lee de él lo que hay encima
     *  (nieve que cae y se funde, ceniza…) en vez del escalar global de nieve. Quien lo posee (la app) lo pone aquí. */
    void setGroundField(Materials::GroundField* f) { m_groundField = f; }
    /// La tabla de materiales (la del juego): da el id de la `surface` de cada forma del terreno de la escena.
    void setMaterialTable(const Materials::MaterialTable* t) { m_materials = t; }
    const Materials::MaterialTable* materialTable() const { return m_materials; }
    /// ¿Manda este proceso en el campo? (false = conectado: lo simula el nodo de la zona y aquí solo se lee)
    void setGroundAuthority(bool a) { m_groundAuthority = a; }
    /// El campo empaquetado para la GPU, al planeta activo (el del campo). Vive en quien lo empaqueta.
    void setGroundCoverData(const std::vector<uint32_t>* packed) { if (auto* t = activeTerrestrialMut()) t->setGroundCover(packed); }
    /// Las huellas y rodadas que pinta el terreno este frame (Terrain/GroundMarks.h).
    void setGroundMarks(const Terrain::GroundMarks& m) { if (auto* t = activeTerrestrialMut()) t->setGroundMarks(m); }
    /// El clima FIJO de un sitio para el campo de suelo (temperatura media y humedad del muestreador del terreno).
    Materials::GroundField::ClimateSample groundClimateAt(const glm::dvec3& dir) const;

    const std::vector<Planet>& getPlanets() const { return m_planets; }
          std::vector<Planet>& getPlanets()       { return m_planets; }

    /** @brief Sincroniza desde SceneManager (carga/reloading). */
    void syncFromScene(const Core::Scene::SceneManager& scene);
    /** @brief Construye planetas desde los objetos de escena con surfaceConfig. */
    void buildFromScene(Core::Scene::SceneManager& scene);
    /** @brief The scene's terrain shapes (`TerrainPad` objects) not yet on their planet: a new group with them. For the
     *  ones a scene file includes, which arrive from the job pool after the scene (`SceneManager::pumpIncludes`). */
    size_t addSceneShapes(Core::Scene::SceneManager& scene);
    /**
     * @brief Regenera UN planeta leyendo SU surfaceConfig actual del SceneManager.
     *
     * Camino del editor: cambias seed/landFraction/mapas en el objeto y este método lo relee
     * (misma interpretación que `buildFromScene`) y reconstruye ese TerrestrialPlanet. Si la
     * escena aún no tiene objeto con ese nombre, no hace nada.
     */
    void updatePlanetFromScene(Core::Scene::SceneManager& scene, const std::string& name);

    /** @brief Vista de depuración para TODOS los planetas renderizables (ver TerrestrialPlanet::setDebugView). */
    void setDebugView(int view);
    /** @brief Vista de depuración del planeta activo. */
    int  debugView() const;

    /**
     * @brief Nombres de las CAPAS de textura del planeta activo, en orden de capa.
     *
     * Solo los materiales con albedo (textura) son una capa del array de terreno; los que no
     * (hielo, sal, agua…) no aparecen. El editor los lista en el selector de capas para revelar
     * cómo se aplica cada textura. Vacío si no hay planeta.
     */
    std::vector<std::string> activeTerrainLayerNames() const;

    /**
     * @brief Nombres de las CAPAS DE PROPS del planeta activo, en orden de prioridad.
     *
     * Las lista el editor en el selector de vista para pintar el ÁREA DE SPAWN de cada capa
     * (dónde instalaría esa capa sus objetos: bandas de clima/forma × densityMap). Vacío si el
     * planeta no declara `propLayers`.
     */
    std::vector<std::string> activePropLayerNames() const;

    /**
     * @brief Stats de geometría del último frame, sumadas sobre TODOS los SimplePlanets.
     * Lo consume el panel de performance del editor (sustituye al "Chunk Streaming" legacy).
     */
    TerrestrialPlanet::RenderStats getTerrainRenderStats() const;

    double simulationTime() const { return m_simulationTime; }

    /// LOS CUERPOS DEL CIELO para la marea del planeta ACTIVO: el Sol y la Luna de `SkyEphemeris.h`,
    /// con su GM real, relativos al centro del planeta. Los pone `WorldSystem` cada frame. Sin ellos
    /// el mar solo veia los cuerpos de `m_planets` (planetas con superficie: ni Sol ni Luna) y la
    /// marea salia 0,00 m.
    void setSkyTidalBodies(std::vector<TerrestrialPlanet::MassiveBody> bodies) { m_skyTidal = std::move(bodies); }

    /// ⚠️ THE WORLD'S CLOCK, WHEN THERE IS ONE — and this is a SET, not an offset, on purpose.
    ///
    /// `m_simulationTime` starts at zero and accumulates the local frame delta, and everything the
    /// world does with time reads it: `orbitPositionAt(orbit, t)` places the planets (so the sun rises
    /// off this number), the weather fronts move on it, and so does the tide. Two clients therefore
    /// had two worlds — one at noon and one at midnight, in different storms — and no amount of
    /// replicating positions would have fixed that, because the sun is not an entity.
    ///
    /// Accumulating a delta cannot stay in step: a stall, a paused frame or a loading screen loses
    /// time that never comes back. So when the cluster hands out a clock, the simulation is not
    /// nudged towards it, it IS it: assigned every frame from the server's anchor. Passing a negative
    /// value gives the clock back to the local accumulator, which is what an offline game keeps using.
    void setWorldClock(double seconds) { m_worldClock = seconds; }
    const WeatherSystem& weather() const { return m_weather; }
    WeatherSystem& weatherMut() { return m_weather; }
    WeatherSystem&       weatherMutable() { return m_weather; }

    /** @brief Muestra de clima (temp, humedad, precipitación) en un punto. */
    WeatherSample weatherAt(const glm::dvec3& worldPos) const;

    /**
     * @brief Los VÓRTICES vivos ahora (tornados y trombas), con las condiciones REALES del terreno.
     *
     * Aquí es donde el clima deja de mirar una temperatura y una humedad globales: cada hueco de
     * embudo se juzga con el campo que hay DEBAJO DE ÉL —`sampleSurface` en su propia dirección—, y
     * el `landMask` de ese punto decide si sale un tornado o una tromba marina. Es la diferencia
     * entre «el jugador está en un sitio húmedo, luego hay tornados en todo el planeta» y «hay
     * tornados sobre la selva y trombas sobre el mar», que es lo que se quería.
     *
     * Se cachea por instante de simulación: el sistema es puro, así que dos llamadas en el mismo
     * frame dan lo mismo y no hace falta repetir 28 muestreos de terreno.
     */
    const std::vector<WeatherSystem::Vortex>& activeVortices() const;
    /** /** @brief LOS RAYOS que caen entre `t0` y `t1` (s del reloj del clima, `weather().time()`) a menos de `radiusM` de donde se
     *  pregunta por el clima (el jugador): puros, con la tormenta de cada punto (ver `WeatherSystem::lightningStrikes`). Para el juego
     *  (daño, fuego, el trueno: llega a d/343 s) y para la luz. */
    int lightningStrikes(double t0, double t1, double radiusM, std::vector<WeatherSystem::Strike>& out) const;
    /** @brief La irradiancia (W/m²) que los rayos de ahora mismo dan en `eye`: potencia visible del canal (proporcional
     *  a la corriente: ~10⁶ J por descarga) que se apaga en ~60 ms, en 4π·d² desde media altura de la nube; los de dentro, a la mitad. */
    double lightningFlashAt(const glm::dvec3& eye) const;
private:
    mutable int64_t m_flashSlot = INT64_MIN;                       ///< `lightningFlashAt`: la ranura de la lista guardada
    mutable std::vector<WeatherSystem::Strike> m_flashStrikes;
public:
    /** @brief Vórtices que pone el JUEGO (un tornado conjurado). Funcionan IGUAL que los del clima:
     *  entran en `activeVortices()` y por tanto en `windAt()` (arrastran y levantan a quien sufre el
     *  viento) y en el embudo del pase de nubes. El juego los reenvía cada frame (vacía = ninguno).
     *  ⚠️ El DGS recalcula el clima PURO y no los conoce: con un servidor validando, el hechizo que
     *  los crea tiene que replicarse o el arrastre se leerá como trampa. */
    void setGameVortices(std::vector<WeatherSystem::Vortex> v) {
        m_gameVortices = std::move(v);
        m_vortexCacheTime = -1e300;   // cambian cada frame: la caché de `activeVortices` no vale
    }
    const std::vector<WeatherSystem::Vortex>& gameVortices() const { return m_gameVortices; }

    /**
     * @brief UN CHORRO DE AIRE que pone el juego: aire lanzado desde `origin` hacia `dir`.
     *
     * Existe para que lo que EMPUJA AIRE lo empuje de verdad: una criatura de 500 t que se sostiene
     * batiendo (o con magia de viento) tiene que lanzar hacia abajo un aire que el mundo SUFRA — por
     * la tercera ley, la fuerza que la sostiene es el momento de ese aire (F = ρ·A·U²). Sin esto la
     * fuerza salía de la nada y debajo del dragón no pasaba nada.
     *
     * Se abre como un chorro turbulento redondo: el radio crece un 20 % de lo recorrido y la velocidad
     * del eje cae en proporción (el momento se conserva, repartido en más aire). Perfil gaussiano de
     * lado. Llega hasta `length` metros; `windAt` lo suma como a un vórtice.
     */
    struct AirJet {
        glm::dvec3 origin{0.0};
        glm::dvec3 dir{0.0, -1.0, 0.0};   ///< hacia dónde va el aire (unitario)
        double     speed  = 0.0;          ///< m/s a la salida
        double     radius = 1.0;          ///< m a la salida
        double     length = 100.0;        ///< alcance (m)
    };
    /** @brief Los chorros del JUEGO para este frame (vacía = ninguno). Se reenvían cada frame. */
    void setGameJets(std::vector<AirJet> j) { m_gameJets = std::move(j); }
    const std::vector<AirJet>& gameJets() const { return m_gameJets; }
    /** @brief Viento (m/s) de UN chorro en un punto. Pública para quien quiera medirlo. */
    static glm::dvec3 jetWindAt(const AirJet& j, const glm::dvec3& p);

    /**
     * @brief VIENTO TOTAL en un punto (m/s, marco local del planeta como `WeatherSample::wind`):
     *        el de fondo MÁS el de cada vórtice que alcance.
     *
     * ⚠️ Es el único sitio del que debe salir el viento para quien lo SUFRE (el jugador, un prop
     * suelto, la lluvia inclinada, el agua). `weatherAt(...).wind` es sólo el fondo: usarlo
     * directamente significa que un tornado no mueve nada, que es como estaba el sistema antes de
     * existir los vórtices. El motivo de que haya dos funciones y no una es que el mar SÍ quiere el
     * fondo a secas —un tornado no levanta un oleaje de 20 km de fetch— y mezclarlos ahí daría un
     * mar entero desatado por un embudo de 100 m.
     *
     * @param altAboveGroundM altura sobre el suelo: el vórtice muere en su nube madre y succiona
     *        sólo en la capa de abajo, así que sin este dato el campo no se puede evaluar.
     */
    glm::dvec3 windAt(const glm::dvec3& worldPos, float altAboveGroundM) const;

    /** @brief Severidad [0,1] del tiempo en un punto y su escalón. Para avisos, IA y refugio. */
    float severityAt(const glm::dvec3& worldPos) const;

    /**
     * @brief FUENTE DE SUELO ya resuelta: el planeta que manda aquí + su centro, sin más búsquedas.
     *
     * ⚠️ EXISTE POR EL CAMINO CALIENTE. `sampleTerrainHeight` se llama **235 564 veces** por cada
     * reconstrucción de la malla de colisión, y resolver "qué planeta es el suelo" dentro de cada
     * llamada significaba repetir, por muestra, dos bucles sobre los vectores de planetas y una
     * comparación de `std::string` — para un puntero idéntico en las 235 564.
     *
     * Un llamador masivo lo resuelve UNA vez y luego llama a `heightAt`. Y no hay dos verdades sobre
     * qué planeta es el suelo: `sampleTerrainHeight` delega en esta misma resolución, así que el
     * camino masivo y el puntual no pueden separarse.
     *
     * @param nearWorldPos punto de referencia SOLO para el desempate por cercanía cuando el nombre del
     *        planeta activo no casa con ningún SimplePlanet (el camino (2), con aviso). En el camino
     *        normal —el nombre casa— no se usa, que es lo que permite resolverlo fuera del bucle.
     */
    struct TerrainSampler {
        const TerrestrialPlanet* planet = nullptr;
        glm::dvec3 center{0.0};
        explicit operator bool() const { return planet != nullptr; }
        /** @brief Cota del terreno (m sobre el radio). MISMAS cuentas que hacía `sampleTerrainHeight`. */
        double heightAt(const glm::dvec3& worldPos, float minFeatureM) const {
            const glm::dvec3 rel = worldPos - center;
            const double len = glm::length(rel);
            // ⚠️ `!(len > …)` y no `len <= …`: con una posición NO FINITA (un cuerpo que la física ha
            // roto) la comparación es falsa y el NaN llegaba a `sampleHeightField`, que indexa con él y
            // revienta el proceso. Un cuerpo roto es un fallo de quien lo empuja, no motivo para caerse.
            if (!(len > 1e-9) || !std::isfinite(len)) return 0.0;
            // + los CRÁTERES (`VoxWorld::surfaceDeltaM`): el suelo que se pisa baja con el hoyo, a
            // la resolución de quien muestree (el anillo cercano, 0,5 m), no a la del vóxel (4 m).
            return planet->sampleHeight(rel / len, minFeatureM) + (double)planet->vox().surfaceDeltaM(rel / len);
        }
        /** @brief ¿Está el suelo RECORTADO aquí (boca de cueva, lo picado)? Es la misma función que
         *  usa el shader del terreno para no dibujarlo: lo que no se ve tampoco se pisa. */
        bool surfaceCutAt(const glm::dvec3& worldPos) const {
            const glm::dvec3 rel = worldPos - center;
            const double len = glm::length(rel);
            if (!(len > 1e-9)) return false;
            // + where a FINE BRICK replaces the ground (a decimetre hole: its own mesh, ground
            // included, is what is stood on there — the 0.5 m heightfield cannot open it).
            return planet->vox().surfaceCut(rel / len) > 0.5f ||
                   planet->voxRenderer().fineBricks().replacesGroundAt(planet->vox(), rel);
        }
        /** @brief ¿Es este punto ESPACIO EXCAVADO (dentro de una cueva o de lo picado)? Solo el canal
         *  de lo QUITADO, sin el terreno: fuera de cuevas vale roca, así que en el suelo normal es
         *  siempre false. Es lo que distingue "estoy bajo la superficie porque me he hundido" de
         *  "estoy bajo la superficie porque estoy en una cueva con techo". */
        bool inCarvedAirAt(const glm::dvec3& worldPos) const {
            return planet->vox().caveDensity(worldPos - center) < 0.0f;
        }
    };
    TerrainSampler terrainSampler(const glm::dvec3& nearWorldPos) const;

    double sampleTerrainHeight(const glm::dvec3& worldPos) const;
    double sampleTerrainHeight(const glm::dvec3& worldPos, float minFeatureM) const;
    bool groundHeightKmAtDir(const glm::dvec3& dir, float& outElevKm) const;

    /// EVERY EDIT BELOW GOES THROUGH HERE when there is somebody to share it with (the network). Empty = only this machine.
    void setGroundShare(GroundShare share) { m_groundShare = std::move(share); }
    /// Does what `s` says. `id` != 0: an edit that other machines have too, done once however often it arrives.
    /// `mine`: given by this player. @return false if it was already there (or there is no planet).
    bool applyGroundStroke(const GroundStroke& s, uint64_t id, bool mine);
    /// Takes back the edit with that `id`. @return false if it is not here.
    bool retractGroundStroke(uint64_t id);
    /// Identity of the last edit made here, 0 if it was not shared.
    uint64_t lastGroundStrokeId() const { return m_lastGroundId; }

    /// Dynamic terrain editing: add/subtract height within a radius (meters)
    void editTerrain(const glm::dvec3& worldPos, double radius, double step, bool dig);
    /** @brief Un CRÁTER (cuenco) de `radiusM` y `depthM` centrado en `worldPos` (sobre el suelo):
     *  explosiones, impactos. Del tamaño pedido desde decímetros; ver `VoxWorld::surfaceDeltaM`. */
    void craterTerrain(const glm::dvec3& worldPos, double radiusM, double depthM);
    /** @brief THE MEASURED EDIT: removes (`dig`) or puts ground in a ball of `radiusM` at `worldPos` and returns the m³
     *  that really changed (what was already air, or already rock, does not count). For whoever has to account for the
     *  material. Nothing to change = no stroke is recorded, returns 0. */
    double carveTerrain(const glm::dvec3& worldPos, double radiusM, bool dig);
    /// Flatten terrain to a target height (meters) within a radius
    void levelTerrain(const glm::dvec3& worldPos, double radius, double targetHeight);
    /** @brief What that `levelTerrain` would move, in m³: ground it takes away (`cutM3`) and ground it puts (`fillM3`),
     *  the blend around it included. It asks the same platform, without placing it. */
    void levelVolume(const glm::dvec3& worldPos, double radius, double targetHeight, double& cutM3, double& fillM3) const;

    /** @brief Muestrea la superficie (altura, normal, material) en un punto del mundo. */
    Terrain::TerrainSample sampleSurface(const glm::dvec3& worldPos) const;
    bool getSeaSurface(const glm::dvec3& worldPos, glm::dvec3& outCenter, double& outSeaRadius) const;

    // ── SimplePlanet ──────────────────────────────────────────────────────
    /**
     * @brief Planeta de terreno simple (una malla, texturas procedurales).
     *
     * Alias de `Haruka::World::Planet::TerrestrialPlanetConfig` — la identidad + config cruda con la que
     * un planeta SE CREA A SÍ MISMO. La API pública (getSimplePlanet/renderSimplePlanet) no cambia:
     * el nombre y el radio que leían los consumidores siguen ahí, y `seed`/`raw`/`faceRes` son
     * campos extra que la escena puede (o no) rellenar.
     */
    using SimplePlanet = TerrestrialPlanetConfig;

    /**
     * @brief Añade un SimplePlanet para rendering.
     * @param orbit Configuración orbital y de superficie.
     * @param geo   Configuración geológica (placas, erosión).
     * @param grid  Configuración de la malla (faceRes, etc.).
     */
    void addSimplePlanet(const SimplePlanet& orbit,
                         const GeologyConfig& geo,
                         const Terrain::TerrainGridConfig& grid);

    /**
     * @brief Reconstruye el terreno de un SimplePlanet (nueva semilla).
     */
    void rebuildSimplePlanet(const std::string& name,
                             const GeologyConfig& geo,
                             const Terrain::TerrainGridConfig& grid);

    /**
     * @brief Renderiza un SimplePlanet (pipelines RHI con shaders inline).
     */
    /** @brief Lanza el trabajo de COMPUTE de los planetas (culling de parches). DEBE llamarse
     *  ANTES de abrir el render pass de la escena: `vkCmdDispatch` dentro de un render pass es
     *  ilegal en Vulkan y cerraba el programa. Ver `TerrestrialPlanet::prepare`. */
    void prepareSimplePlanets(const glm::dvec3& cameraPos,
                              const glm::dvec3& viewDir = glm::dvec3(0,0,-1),
                              double fovYRad = 0.7854, double aspect = 1.777,
                              double viewportH = 1080.0,
                              const glm::dvec3& viewUp = glm::dvec3(0.0));
    /// Con la vista del frame (`ViewCull`): la hace `ApplicationRender` una vez y la usan todos.
    void prepareSimplePlanets(const ViewCull& view);

    void renderSimplePlanet(const std::string& name, const glm::dvec3& cameraPos,
                            const glm::mat4& proj, const glm::mat4& view);

    /**
     * @brief Propaga la luz del sol a todos los SimplePlanet.
     *
     * La llama el orquestador cada frame con la luz real de la escena (WorldSystem); sin ella los
     * planetas iluminaban con una dirección fija y el terreno no respondía al sol del cielo.
     */
    void setSunLight(const glm::vec3& dir, const glm::vec3& color, const glm::vec3& ambientColor);
    /// Perspectiva aérea del frame (ver TerrestrialPlanet::setAerial): a todos los planetas.
    void setAerial(const glm::vec4& a);
    /** @brief Reparte los 9 coeficientes SH del cielo a todos los planetas. */
    void setSkyAmbientSH(const glm::vec3 (&coef)[9]);

    /** @brief Reparte a los planetas el estado de SUELO MOJADO/NEVADO y la máscara cenital con la que
     *  se recorta (la misma que usa la lluvia para saber si una gota está bajo cubierto).
     *  Ver `TerrestrialPlanet::setGroundWet`. */
    void setGroundWet(float wet, float snow, Haruka::RHI::TextureHandle skyMask,
                      const glm::mat4& skySpace);

    size_t getSimplePlanetCount() const { return m_simplePlanets.size(); }
    /** @brief Config del SimplePlanet por índice. */
    const SimplePlanet& getSimplePlanet(size_t i) const;

    /** @brief Genera chunks LOD @param name Nombre del planeta. @param lod Nivel LOD. */
    void generateSimpleLOD(const std::string& name, int lod);

private:
    WaterOwner m_waterOwner;                                    ///< ver `setWaterOwner`
    bool m_waterAuthoritySea = false;                           ///< ver `setWaterAuthoritySeaState`
    std::vector<Planet> m_planets;
    std::vector<std::unique_ptr<TerrestrialPlanet>> m_simplePlanets;
    std::unordered_set<uint64_t> m_shapeUids;   ///< `TerrainPad` and `TerrainRelief` objects already on their planet (ver addSceneShapes)
    double m_simulationTime = 0.0;
    double m_worldClock     = -1.0;   // < 0 = no cluster clock, accumulate locally (see setWorldClock)
    /// Estado del mar del frame. Lo calcula `updateOceanState`, lo suben los shaders y lo lee la
    /// física — UNA derivación, dos consumidores.
    Water::OceanState m_oceanState = Water::oceanDefaultState();
    std::vector<TerrestrialPlanet::MassiveBody> m_skyTidal;   ///< ver `setSkyTidalBodies`

    // EL SUELO DEL JUEGO (ver sampleTerrainHeight)
    // ⚠️ AQUÍ VIVÍA `ReferenceSurface`: 12 KB de máquina —snapshot atómico, caché de 1 M entradas con
    // mutex, bilineal sobre retícula cube-sphere— cuyo `cornerM` acababa en `return 0.0`. Calculaba
    // CERO, y los dos llamantes reales la esquivaban con un comentario que lo decía. Colgaba de
    // `sampleTerrainV2`, que en esta rama es un stub.
    //
    // Lo único que se conserva es el paso de retícula (`terrainLatticeStep`, en el .cpp), porque la
    // clave de las deformaciones lo usa. Y esa vía es inerte de todas formas: ver `warnDeformationInert`.

    // Alturas editadas (deformación dinámica del terreno)
    // Key = hash de la dirección del punto, Value = offset en metros sobre la altura base
    void shareAndApply(GroundStroke s);
    GroundShare m_groundShare;
    uint64_t    m_lastGroundId = 0;
    std::unordered_map<uint64_t, int> m_levelGroups;   ///< shared levellings: id → its group of `TerrainPads`
    const void* m_levelPlanet = nullptr;               ///< …of this planet
    mutable std::unordered_map<uint64_t, float> m_heightEdits;
    /// Computes a spatial key for a direction (face + grid coords at reference resolution)
    static uint64_t dirToHeightKey(const glm::dvec3& dir, int refLod, int chunkSize);
    void rebuildPlanetMeshes();
    static void editHeightsInRadius(std::unordered_map<uint64_t, float>& edits,
                                    const glm::dvec3& center, double radius,
                                    const std::vector<Planet>& planets,
                                    int refLod, int chunkSize,
                                    std::function<float(float)> modifyFn);

    // CLIMA del mundo + caché del clima del CAMPO
    mutable WeatherSystem m_weather;
    mutable glm::dvec3            m_weatherFieldPos{1e300};
    mutable float                 m_weatherFieldTempC = 15.0f;
    mutable float                 m_weatherFieldHumid = 0.5f;
    mutable float                 m_weatherFieldSea   = 0.0f;   ///< 1 = océano bajo el punto (convección sin ciclo diario)
    mutable float m_weatherFieldGroundM = 0.0f;   // cota del suelo bajo la muestra (m)
    // Caché de vórtices POR INSTANTE. No es estado del clima (que sigue siendo puro): es memoria de
    // la última evaluación, porque juzgar los 28 huecos cuesta 28 muestreos de terreno y en un frame
    // lo preguntan el jugador, los props, la lluvia y el render.
    mutable std::vector<WeatherSystem::Vortex> m_vortexCache;
    std::vector<WeatherSystem::Vortex> m_gameVortices;   // del juego (hechizos): se suman a los del clima
    std::vector<AirJet> m_gameJets;   // del juego: aire que empuja una criatura (ver AirJet)
    mutable double                m_vortexCacheTime = -1e300;
    const double G = 6.67430e-11;

    void updateOrbits(double dt);
    /** @brief Recalcula el estado del mar (viento + marea) y lo publica al planeta que lo dibuja. */
    void updateOceanState(const glm::dvec3& cameraPos);
    void updateSimpleOrbits(double dt);
public:
    /**
     * @brief Audita el sistema: ¿puede alguna pareja de órbitas cruzarse en algún instante?
     *
     * Con elementos precesantes `a` es constante y `e` está acotada, así que el radio de cada cuerpo
     * vive siempre en un intervalo fijo y la respuesta se puede DEMOSTRAR una vez para todo t (ver
     * core/planet/orbit.h). Se llama sola al resolver las órbitas de la escena.
     *
     * @return nº de problemas encontrados (0 = sistema limpio). Cada uno se registra con su causa.
     */
    int validateOrbits() const;
private:
    GroundMaterial m_coverSnow = Materials::kNone, m_coverArid = Materials::kNone;   // ver setCoverMaterials
    Materials::GroundField* m_groundField = nullptr;                                  // ver setGroundField
    const Materials::MaterialTable* m_materials = nullptr;                            // ver setMaterialTable
    bool m_groundAuthority = true;
};

} // namespace Haruka::World::Planet