#pragma once
/**
 * @file World/Water/LiquidSea.h
 * @brief EL MAR ENTERO COMO UN SOLO LÍQUIDO (20-11, Andoni opción b: "sin columnas", niveles de más de 2 m hasta el horizonte):
 *        `Physics::Fluid::LiquidLevels` anclado al planeta bajo la cámara, con la parte sub-celda del estado del mar en el dibujo.
 *
 * DE SERIE desde el 27-11 (Andoni: nueva por defecto, quitar la antigua; `HARUKA_WATER_LEVELS=0` o `Liquid=0` lo apagan): la franja
 * `LiquidPatch` ya no existe. Un solo agua en cada sitio: su zona es suya (`PlanetarySystem::setWaterOwner`); fuera, el agua del planeta.
 *
 *   · LA RAÍZ llega al HORIZONTE desde el ojo (√(2·R·h)), con la celda que deje el presupuesto; su borde lo da el ESTADO DEL MAR
 *     (la cota y la velocidad de fuera, `sampleWaterLevelOutsideOwner` / `sampleWaterVelocity` / `OpenSea`), y su nivel medio, el suyo.
 *   · LOS FINOS, por FÍSICA (`LiquidLevels::neededDx`): la ola local y sus armónicos, la rotura (H/h ≥ 0,78), el fondo que nota
 *     la ola, los cuerpos. Nunca por distancia.
 *   · LA CURVATURA: el marco es el plano tangente bajo la cámara; las cotas son RADIALES (sobre el radio del planeta), así que el
 *     agua en reposo es plana en él, y el dibujo baja cada punto r²/2R (`iso_mesh.vert`, `DrawUBO::misc.z`).
 *   · LA MAREA sale del propio líquido (`tideAccelAt`, el mismo potencial que `oceanTideAt`).
 *   · LA AUTORIDAD en red es el estado del mar (`PlanetarySystem::setWaterAuthoritySeaState`): esto es lo que se VE.
 */
#include "Haruka/RHI/RHIOwned.h"
#include <memory>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/LiquidLevels.h"
#include "Haruka/Physics/Fluid/HullSolid.h"
#include "Haruka/Physics/Fluid/SubcellSea.h"
#include "Haruka/Renderer/IsoSurface.h"
#include "Haruka/Renderer/ResourceStore.h"
#include "Haruka/World/Water/DrawnWater.h"
#include "Haruka/World/Water/WaterMaterial.h"

namespace Haruka { namespace Core { class Camera; } }
namespace Haruka::World::Planet { class PlanetarySystem; }
namespace Haruka::Physics { class PhysicsEngine; }

namespace Haruka::World::Water {

class LiquidSea {
public:
    /// Lo que necesita de cada frame.
    struct Frame {
        Core::Camera*            camera  = nullptr;
        Planet::PlanetarySystem* planets = nullptr;
        Physics::PhysicsEngine*  physics = nullptr;   ///< cuerpos = esferas sólidas (puede ser null)
        glm::vec3 wind{ 0.0f };                       ///< viento del clima (m/s, marco del planeta)
        float dt = 0.016f;
        int   viewH = 1080;
        float aspect = 16.0f / 9.0f;
        float rain = 0.0f;                            ///< lluvia del clima, 0..1 (`SkyPass::weather().rainAmount`)
    };
    /// ¿Encendido? De serie SÍ desde el 27-11 (Andoni); `HARUKA_WATER_LEVELS=0` lo apaga (se anuncia en el log la primera vez).
    static bool enabled();

    static constexpr double kFinestDx = 0.12;          ///< la celda más fina (rompiente, cuerpos, orilla)
    static constexpr int    kRootCells = 96;           ///< columnas de la raíz por lado (la celda sale del horizonte)
    static constexpr int    kMaxLevelsCap = Physics::Fluid::LiquidLevels::kMaxDepths;   ///< see docs/history/2026-11-27-liquid-levels-changes.md (depths)
    static constexpr double kMinHorizonM = 200.0;      ///< la raíz no baja de aquí (ojo casi en el agua)
    static constexpr double kMaxHorizonM = 20000.0;    ///< ni pasa de aquí (desde muy alto, el mar del estado)
    static constexpr double kRecentreFrac = 0.25;      ///< se recoloca cuando el ojo se aparta esto del lado de la raíz
    static constexpr double kPlanEveryS = 1.0;         ///< cada cuánto se rehace la disposición de los finos
    static constexpr int    kNeedSamples = 24;         ///< muestras por lado de la raíz para lo que pide la física
    static constexpr double kBreakIndex = 0.78;        ///< H/h a partir del que rompe (McCowan; en pendiente lo afina quien sepa)
    static constexpr double kBudgetMs = 5.0;           ///< GPU por frame (la calidad lo escala)

    ~LiquidSea() { shutdown(); }
    void prepare(RHI::Context* ctx, const Frame& f);
    void draw(RHI::Context* ctx, const Frame& f);
    void shutdown();
    void disable();
    bool active() const { return m_levels.ready(); }
    /// UNA FUENTE de agua en el mundo (un manantial: `ritmo` m/s de lámina dentro de `radio` m; < 0 sumidero). Lo que hacía
    /// `ShallowWaterSim::addSpringWorld`. Hasta 4 a la vez (la más vieja se va). Se mantiene hasta `clearSources`.
    void addSource(const glm::dvec3& worldPos, double radiusM, double rateMPerS);
    void clearSources() { m_sources.clear(); }
    /// El agua que hay sobre TIERRA en la raíz (m³, lo que dejó la lluvia): para el registro del ciclo del agua (`CloudPass`).
    double dynamicWaterM3() const { return m_dynamicM3; }

private:
    bool ensureGpu();
    bool rebuild(const Frame& f);
    void feedRoot(const Frame& f);
    void planLevels(RHI::Context* ctx, const Frame& f);
    void forces(const Frame& f);
    /// (05-12) LOS CASCOS en el líquido: el mapa de cada cuerpo con casco (se construye una vez por casco) y lo que pidieron este frame
    /// (su celda, para `planLevels`). Ver `Physics/Fluid/HullSolid.h`.
    struct HullCache { std::shared_ptr<Physics::Fluid::HullSolidMap> map; size_t segments = 0; bool seen = false; };
    std::unordered_map<const void*, HullCache> m_hullMaps;
    std::vector<Physics::Fluid::LiquidLevels::Need> m_hullNeeds;
    struct WorldSource { glm::dvec3 pos; double radius, rate; };
    std::vector<WorldSource> m_sources;
    double m_dynamicM3 = 0.0;
    /// La lluvia, la evaporación y las fuentes a los niveles; lo evaporado vuelve al clima como vapor y se mide el agua sobre tierra.
    void waterCycle(const Frame& f);
    /// El clima POR SITIO sobre la raíz (lluvia, nieve, suelo, temperatura) a los niveles (`LiquidLevels::setWeatherMap`).
    void weatherMap(const Frame& f, float rainAtEye);
    void updateSubcell(const Frame& f);
    void publishOwner(const Frame& f);
    glm::dvec3 worldAt(double xs, double zs, double y) const;   ///< marco del mar (y radial) → mundo

    Physics::Fluid::LiquidLevels m_levels;
    std::vector<std::unique_ptr<Renderer::IsoSurface>> m_iso;
    std::vector<RHI::OwnedBuffer> m_drawUbo, m_subcellBuf;
    std::vector<int> m_subcellCount;
    std::vector<glm::vec2> m_subcellCut;   ///< por nivel: (λ de corte propio, celda del padre; 0 = raíz) — ver `uploadSubcell`
    std::vector<Physics::Fluid::SubcellWave> m_subcellWaves;
    std::vector<glm::vec4> m_subcellPacked;                     ///< la misma lista empaquetada (las olas que entran por los bordes)
    void uploadSubcell();   ///< las olas sub-celda (las mismas en todos los niveles), para la cota que se nada
    RHI::OwnedPipeline m_pipe{};
    RHI::OwnedPipeline m_hfPipe{};      ///< los niveles integrados: rejilla de alturas (`heightfield_mesh.vert`)
    Renderer::ResourceId m_drawnId = 0;                      ///< dónde dibuja el líquido, para el pase de agua del terreno
    std::shared_ptr<const DrawnWaterMap> m_drawnMap;         ///< la última publicada
    RHI::OwnedBuffer   m_zeroSeaUbo{};  ///< relleno del UBO del mar abierto sin mar abierto
    RHI::BufferHandle zeroSeaUbo(RHI::Device* dev);
    bool m_gpuReady = false;

    // El marco: plano tangente en `m_tangent` (sobre el radio del planeta), X y Z en él, Y la vertical; cotas radiales.
    glm::dvec3 m_center{ 0.0 }, m_tangent{ 0.0 }, m_axisX{ 1, 0, 0 }, m_axisY{ 0, 1, 0 }, m_axisZ{ 0, 0, 1 };
    double m_radius = 0.0, m_rest = 0.0, m_rootSide = 0.0;
    double m_lastWeatherMap = -1e9;                 ///< `weatherMap`: cuándo se rehizo
    glm::dvec2 m_wxOrigin{ 1e30 };                  ///< y con qué esquina de la raíz
    double m_clock = 0.0, m_lastPlan = -1e9, m_lastSubcell = -1e9, m_worldTime = 0.0, m_timeBase = 0.0;
    double m_frameDtAvg = 1.0 / 60.0;   ///< lo que dura el frame (media móvil): el presupuesto del líquido es por frame
    Planet::PlanetarySystem* m_ownerPlanets = nullptr;
    int m_loggedLevels = -1;
    double m_lastTrace = -1e9;   ///< `HARUKA_LIQUID_TRACE`   ///< niveles de la última disposición escrita al log (diagnóstico)
    std::vector<double> m_prevEta, m_prevLevel;   ///< la cota del borde de la raíz del frame anterior (su ritmo = la vertical)
};

} // namespace Haruka::World::Water
