#pragma once
/**
 * @file World/Water/PlanetWater.h
 * @brief EL AGUA DEL PLANETA: las columnas (`Physics::Fluid::WaterColumns`) puestas sobre un cuerpo de
 *        verdad — su lecho, su agua inicial, su marea— con la resolución que pide la cámara.
 *
 * Andoni, 2026-10-23: "el agua se tiene que ver desde cualquier distancia", con UN render y UNA
 * colisión. Esto es la verdad del "¿aquí hay agua y a qué cota?" para los dos: el pase de agua lee las
 * vistas por nodo (`view`) y la física `surfaceAt`. Las olas del viento van encima (no son de aquí).
 *
 * ── QUÉ RESOLUCIÓN Y DÓNDE ──────────────────────────────────────────────────────────────────────
 * Ningún radio: una tesela se PARTE cuando su celda ocupa más de `kSplitPx` píxeles vista desde la
 * cámara y se UNE cuando la de su madre ocuparía menos de `kMergePx` — los dos ÷ el detalle que pone
 * el lazo de ms (`m_lod`, `LoadController`): si el paso cuesta más que `kBudgetMs` por frame, el agua
 * se engruesa; si sobra, se afina (B12). Lejos quedan las teselas de
 * base (todo el planeta, siempre), cerca las finas. Y solo lo que SE VE: el recorte es el del frame
 * (`ViewCull`, el mismo que el terreno: horizonte + cono). Lo que queda fuera no se parte, y si falta
 * sitio para lo que sí se ve, se une primero lo oculto más fino. Partir cuesta muestrear el lecho (4 096 puntos), y
 * eso va en el pool de tareas: el hilo principal solo cambia los punteros.
 *
 * ── QUÉ CUESTA ──────────────────────────────────────────────────────────────────────────────────
 * El agua quieta DUERME (`WaterColumns::awakeTiles`): un océano en calma es cero trabajo. Lo que corre
 * es lo despierto, y se paga en pasos fijos de `kStepS`.
 */
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Core/Modules.h"
#include "Haruka/Physics/Fluid/WaterColumns.h"
#include "Haruka/Renderer/GpuWaterColumns.h"
#include "Haruka/World/Props/LoadController.h"

namespace Haruka::World::Planet { class TerrestrialPlanet; }
namespace Haruka::RHI { class Context; }
namespace Haruka::World { struct ViewCull; class WeatherSystem; }

namespace Haruka::World::Water {

class PlanetWater {
public:
    using Columns = Physics::Fluid::WaterColumns;

    static constexpr int    kBaseLevel = 2;        ///< el planeta entero, siempre (Tierra: 78 km)
    /// La celda más fina. ⚠️ Con 1 m (para que la orilla contenga el mar de 10 m/s, escala ~16 m: H5, 27-10) las
    /// columnas en CPU llegaban a 100-150 ms/frame con 12 m/s (teselas de nivel 18 con su solve no hidrostático),
    /// y en la GPU desbordaban el anillo de descriptores de Vulkan (frame de 2 s). Arreglado eso (caché de sets), medido 01-11:
    /// 4 m 1,9 ms/frame · 2 m 2,95 · 1 m 5,0 (el solve no hidrostático, 80 %). Con el NH solo donde hace algo
    /// (`WaterColumns::kNhSkipRatio`) apenas baja (2 m 3,1 · 1 m 4,7): Andoni 01-11, vuelta a 4 m; lo fino de la orilla,
    /// con ApicFluid de cerca. `HARUKA_WATER_MIN_CELL` para medir otra.
    static constexpr double kMinCellM  = 4.0;
    static constexpr double kSplitPx   = 24.0;     ///< se parte si su celda ocupa más
    static constexpr double kMergePx   = 10.0;     ///< se une si la de su madre ocuparía menos
    static constexpr int    kMaxTiles  = 600;
    /// En REFERENCIA (`Settings::waterIsReference`) el tope de teselas sube a `kMaxTilesReference` (~3 M celdas, ~600 MB de RAM
    /// a ~204 KB por tesela): con 600 el lazo topaba con él y BAJABA el detalle (el tope cuenta como sobrecoste) gastando 30 de
    /// 120 ms (medido 16-11, `ref_q4_1116.log`).
    static constexpr int    kMaxTilesReference = 3000;
    static int maxTiles();
    /// EL LAZO DE MS (B12): lo que puede costar el paso de las columnas, de media por frame (ms de CPU,
    /// hilo principal), y el margen del detalle (1 = los píxeles de arriba tal cual). El coste va con
    /// las celdas DESPIERTAS: un mar en calma no cuesta y deja afinar. Pasos lentos y banda muerta
    /// ancha: partir/unir tarda (trabajos en el pool, `kMaxJobs` a la vez) y el coste llega con retraso.
    /// 4 ms (Andoni, 05-11): con 1 el lazo se quedaba en su suelo, las celdas finas no llegaban a donde kh ≥ 2 y el mar no
    /// pasaba nunca a las columnas (medido: `HARUKA_WATER_TRANSECT`). `HARUKA_WATER_BUDGET_MS` para medir otro.
    static constexpr double kBudgetMs = 4.0;
    /// El suelo del detalle: 0,02 (2026-10-25). Con 0,25 el controlador se quedaba clavado en el suelo y el
    /// agua con viento costaba 55-63 ms/frame (medido en la costa, 31.08,126.06); con 0,02 baja a 3,5-4,3.
    /// El LOD es por ms: el suelo no es un tope de calidad, es hasta dónde puede bajar para caber.
    static constexpr float  kDetailMin = 0.02f, kDetailMax = 2.0f;
    static constexpr double kLodWindowS = 0.5;   ///< el lazo lee la media por frame de cada ventana así
    /// El lazo tal como lo usa el agua (para el test `columns_lod_loop`).
    static Props::LoadController makeLod(double now);
    static constexpr int    kMaxJobs   = 2;        ///< particiones/uniones en vuelo
    static constexpr double kStepS     = 0.1;      ///< paso fijo de la simulación
    static constexpr int    kMaxCatchUp = 2;       ///< pasos como mucho por frame (el resto se pierde)
    static constexpr double kStepBudgetMs = 2.0;   ///< tras un paso que pasa de esto, no se da otro
    static constexpr double kTideStepM = 0.05;     ///< la marea se reaplica a saltos de esto (despierta la costa)
    static constexpr double kOpenSeaBelowM = -200.0;   ///< lecho bajo el cual el mar es depósito (marea)
    static constexpr float  kDry = -1.0e30f;       ///< centinela de "seco" en las vistas (= WATER_FILL_DRY)

    struct Frame {
        const Planet::TerrestrialPlanet* planet = nullptr;
        glm::dvec3 planetCenter{0.0};
        double     planetRadius = 0.0;
        glm::dvec3 cameraPos{0.0};
        double     radPerPx = 1e-3;
        double     dt = 1.0 / 60.0;
        /// EL ARRANQUE (ver `Planet` `kWaterWarmS`): de `dt`, cuánto es tiempo de más que el agua corre para ponerse al día.
        /// Se acepta entero (sin el tope de `kMaxCatchUp`): las columnas lo dan en un paso largo con sus subpasos CFL.
        double     warmS = 0.0;
        double     seaLevelM = 0.0;    ///< la marea
        /// La longitud de onda de PICO del mar abierto (m, agua honda; 0 = no hay mar). Con ella se decide dónde las
        /// columnas tienen que ser finas para LLEVAR ese oleaje (ver `chooseResolution`: la partición por física).
        double     seaLambdaM = 0.0;
        /// LA VISTA DEL FRAME (`World/ViewCull.h`), la misma que recorta el terreno: lo que no se ve
        /// no se parte. Nulo = sin recorte (todo cuenta como visible).
        const ViewCull* view = nullptr;
        /// EL CLIMA (el de `PlanetarySystem`, el mismo que mueve las nubes y el estado del mar): su viento
        /// empuja el agua (`WaterColumns::setWind`). Nulo = calma.
        const WeatherSystem* weather = nullptr;
        /// El frame de la GPU que se está grabando (fuera de un render pass): con `gpuEnabled()` el paso va
        /// ahí (M4). Nulo = la CPU.
        RHI::Context* ctx = nullptr;
    };
    /// Teselas a las que se les vuelve a muestrear el viento por frame (en rueda): el clima cambia en
    /// minutos y cada tesela son kTile² muestras.
    static constexpr int kWindTilesPerFrame = 1;

    ~PlanetWater();

    /// ¿Es ESTA el agua (render + colisión)? Sí, por defecto desde el 14-11; `HARUKA_WATER_COLUMNS=0` la
    /// apaga solo para comparar con el agua vieja.
    static bool enabled();
    /// ¿El paso de las columnas en la GPU, en el frame del juego (fase 2 M4)? Sí por defecto (sin GPU sigue
    /// la CPU); `HARUKA_WATER_GPU=0` lo lleva a la CPU. Va un paso por detrás: se lanza en un frame y se recoge frames después, sin esperar; con
    /// él en vuelo no se parte, une, cava ni cambia la marea (se aplaza al siguiente frame libre).
    static bool gpuEnabled();

    /// Una vez por frame (hilo principal): crea el agua la primera vez, elige resolución, avanza.
    void update(const Frame& f);
    void reset();
    /// Suelta lo de la GPU (el device se va o se rehacen los recursos del planeta). El agua sigue en la
    /// CPU; con `gpuEnabled` vuelve a la GPU en el próximo `update` con contexto.
    void releaseGpu();
    bool ready() const { return m_ready; }
    /// ¿La resolución lleva `s` segundos sin cambiar (sin partir ni unir, sin trabajos pendientes)? Para el arranque del agua
    /// (`Planet::kWaterWarmS`): antes, la banda donde entra el mar aún es gruesa y no recibe nada.
    bool resolutionSettled(double s) const { return m_ready && m_jobs.empty() && m_clock - m_lastResChange >= s; }

    /// Cota del agua (m sobre el radio) en un punto del mundo, o NaN si no hay agua cerca / aún no.
    /// Es la MISMA que dibuja el pase de agua (la de la celda, extendida a la orilla): si el suelo de
    /// ese punto queda por debajo, hay agua; la línea de costa la pone el suelo, igual que al dibujar.
    double surfaceAt(const glm::dvec3& worldPos) const;
    double depthAt(const glm::dvec3& worldPos) const;
    /// Diagnóstico (`HARUKA_WATER_TRANSECT`): el suelo de Manning de las columnas aquí y su velocidad media.
    double frictionFloorAt(const glm::dvec3& worldPos, double* meanSpeed = nullptr) const;
    /// El lado de la celda de columnas (m) en un punto del mundo, o 0.
    double cellSizeAt(const glm::dvec3& worldPos) const;
    /// El lado de la celda y en `depth` su calado (m), de una sola búsqueda: lo que pide `OpenSea::elevationAt`.
    double cellSizeAt(const glm::dvec3& worldPos, double* depth) const;
    /// EL MISMO AGUA DE OTRO SOLVER (ver `WaterColumns::setRelaxation`): el mar abierto en su frontera.
    void setRelaxation(Columns::RelaxFn fn, double tauS) { m_cols.setRelaxation(std::move(fn), tauS); }
    /// Velocidad del agua (m/s, marco del mundo) en un punto: la corriente de las columnas (media de la
    /// columna + su vertical), del mismo estado que se dibuja. 0 si seco / sin agua aún.
    glm::dvec3 velocityAt(const glm::dvec3& worldPos) const;

    /// LA VISTA del nodo (cara, nivel, x, y) para dibujarlo: `Columns::kView`² cotas, seco = `kDry`.
    /// nullptr si aún no está hecha (se hacen unas pocas por frame, `kViewBudgetMs`): quien dibuja usa
    /// entonces lo de antes para ese nodo. `version` sube cuando cambia (para no re-subirla si no).
    /// `wet` = la vista tiene agua o la toca (para no dibujar el pase de agua donde no hay).
    /// `cellsHalf` (opcional): por muestra, un uint32 con dos medios floats (`kViewCellWords`): bajo = la celda de columnas
    /// (m: el reparto con el mar abierto por PUNTO, `OpenSea::colOwn`) · alto = su AIREACIÓN (espuma, 0..1).
    const float* view(uint8_t face, uint8_t level, uint32_t x, uint32_t y, uint64_t* version, bool* wet,
                      float* maxSurface = nullptr, const uint32_t** cellsHalf = nullptr);
    static constexpr int kViewCellWords = Columns::kView * Columns::kView;
    static constexpr double kViewBudgetMs = 1.5;
    static constexpr int    kViewKeepFrames = 240;   ///< una vista sin usar tanto tiempo se suelta

    /// Se ha cambiado el SUELO ahí (cavar, rellenar): el agua lo vuelve a leer y corre si toca. No
    /// hace falta llamarlo para los trazos del vox: `update` los recoge solo (`VoxWorld::groundEditsSince`).
    void groundEdited(const glm::dvec3& worldPos, double radiusM);

    const Columns& columns() const { return m_cols; }
    /// ms de CPU del agua en el último frame (paso, o lanzar + recoger en la GPU).
    double lastStepMs() const { return m_stepMs; }
    /// ¿Va el paso en la GPU? (`gpuEnabled` y se pudo crear).
    bool onGpu() const { return m_gpu != nullptr; }
    /// El detalle que pone el lazo de ms (ver `kBudgetMs`): los umbrales en píxeles se dividen por él.
    float  detail() const { return m_lod.detail; }

private:
    struct Job {
        bool split = true;
        Columns::TileKey key;
        std::future<std::vector<Columns::TileGeom>> geo;
    };
    struct View {
        std::vector<float> s;
        std::vector<uint32_t> cells;   ///< por muestra: celda | aireación, medios floats (ver `view`)
        uint64_t ver = 0, usedFrame = 0;
        bool stale = true;
        bool wet = false;
        float maxS = kDry;
    };

    void build(const Frame& f);
    void chooseResolution(const Frame& f);
    void applyJobs();
    void invalidateViews();


    // Lo suelta `reset` (en el destructor) antes que nada: lo en vuelo se olvida, no se espera.
    std::unique_ptr<Renderer::GpuWaterColumns> m_gpu;
    RHI::Context* m_ctx = nullptr;   ///< el del frame en curso (lo usan las funciones del paso asíncrono)
    void   startGpu();
    double m_gpuWinMs = 0.0;         ///< GPU ms del paso (timestamps), sumados en la ventana del lazo
    double m_lastGpuMsPerFrame = 0.0;
    double m_gpuNhWinMs = 0.0, m_lastGpuNhMsPerFrame = 0.0;   ///< la parte no hidrostática (`agua.columnas.nh`)
    std::vector<std::pair<glm::dvec3, double>> m_editQueue;   ///< `groundEdited` con un paso en vuelo
    int    m_launches = 0, m_collects = 0, m_skippedFrames = 0;   ///< del registro
    Columns m_cols;
    bool    m_ready = false;
    const Planet::TerrestrialPlanet* m_planet = nullptr;
    glm::dvec3 m_center{0.0};
    double     m_R = 0.0, m_acc = 0.0, m_sea = 0.0, m_stepMs = 0.0, m_logT = 0.0;
    int        m_maxLevel = kBaseLevel;
    Props::LoadController m_lod;
    double     m_clock = 0.0;   ///< reloj del lazo (s de juego)
    double     m_lodMs = 0.0, m_lodT = 0.0;   ///< la ventana en curso: ms sumados y su duración
    int        m_lodFrames = 0;
    std::future<std::vector<Columns::TileGeom>> m_baseJob;
    std::vector<Job> m_jobs;
    /// Uniones que `WaterColumns::merge` rechazó (B10: en grueso se movería más que en fino): madre →
    /// (`groupVersion` de sus hijas entonces, cuándo). No se vuelve a pedir mientras no cambien, ni antes
    /// de `kMergeRetryS` (las despiertas cambian de versión en cada paso: sin eso se rehacía la
    /// geometría de la madre en cada frame).
    struct Refused { uint64_t version = 0; std::chrono::steady_clock::time_point at; };
    std::unordered_map<uint64_t, Refused> m_mergeRefused;
    /// LA PARTICIÓN POR FÍSICA (14-11, "que entre el mar"): por tesela hoja, el nivel que necesita para llevar el oleaje
    /// del mar abierto (celda ≤ λ_local/8 donde las columnas son su dueño, kh < 3), 0 = ninguno. Caché: el fondo no
    /// cambia y la λ despacio; se recalculan unas pocas por frame (`kPhysTilesPerFrame`).
    struct PhysNeed { int level = 0; double lambda = 0.0; double depth = 0.0; };   ///< depth: el fondo en su centro (m)
    /// EN QUÉ ORDEN RECIBE LA FÍSICA SU RESOLUCIÓN cuando el ms no da para toda la costa (15-11, Andoni "opción a"):
    /// por lo que tarda la ola desde la tesela hasta lo que se ve (la cámara), t = distancia / √(g·h). La física pide
    /// su celda solo donde t ≤ kPhysTravelS · detalle: el lazo de ms mueve ese umbral de forma continua (una tesela más
    /// o menos), no niveles enteros de toda la banda (eso entraba en ciclo: detalle 0,02-1,97, la banda de 4 a 35 m cada
    /// 30 s). Unir pide un 25 % de margen. Sin píxeles: los píxeles solo deciden el detalle del dibujo.
    /// 15-11: 120 → 240 s (Andoni "sube kPhysTravelS"): con 120, la banda donde entra el mar (a ~1,6 km, ~95 s de viaje) se
    /// quedaba en celdas de 17 m con el detalle del lazo por debajo de 1 y apenas entraba ola (λ 73 m).
    static constexpr double kPhysTravelS = 240.0;
    std::unordered_map<uint64_t, PhysNeed> m_physNeed;
    static constexpr int kPhysTilesPerFrame = 24;
    size_t m_physCursor = 0;
    int physicsLevel(const Columns::TileKey& k, double seaLambdaM);
    static constexpr double kMergeRetryS = 5.0;
    /// HISTÉRESIS DE LO FINO (15-11): un grupo recién partido no se une antes de `kFineHoldS` de juego. El lazo de ms
    /// oscila (detalle 0,6-0,9 con el agua por encima del presupuesto) y movía el umbral de unir arriba y abajo: en la
    /// banda por donde entra el mar las teselas se partían y unían cada pocos segundos (de 426 a 465 teselas en 25 s).
    /// 30 s ≈ lo que tarda una ola en cruzar una tesela madre de costa (140-280 m a 5-14 m/s). No toca el presupuesto:
    /// lo que se queda fino de más lo paga el lazo afinando menos en lo siguiente. Lo oculto sin sitio sí se une.
    static constexpr double kFineHoldS = 30.0;
    std::unordered_map<uint64_t, double> m_splitAt;   ///< madre partida → cuándo (`m_clock`)
    int m_winSplits = 0, m_winMerges = 0;             ///< en la ventana del log
    double m_lastResChange = 0.0;                     ///< `m_clock` del último partir/unir (ver `resolutionSettled`)
    int    m_physDrop = 0;      ///< teselas que esperan resolución de física por estar más lejos (en viaje) que el umbral (log)
    std::unordered_map<uint64_t, View> m_views;
    std::unordered_map<uint64_t, uint64_t> m_leafVer;   ///< última versión vista de cada hoja
    struct TopCache { uint64_t ver = 0; double top = 0.0; };
    std::unordered_map<uint64_t, TopCache> m_top;         ///< cota más alta de cada hoja (para el horizonte)
    double tileTop(const Columns::TileKey& k);
    bool   tileVisible(const Frame& f, const Columns::TileKey& k);
    std::vector<std::pair<uint64_t, uint64_t>> m_scratchVer;
    double   m_viewMsLeft = 0.0;                         ///< presupuesto de vistas a rehacer este frame
    /// Las vistas que FALTAN van antes que las viejas por refrescar (una vieja sigue siendo agua; sin vista el nodo no
    /// tiene agua nueva). Lazo cerrado: cada frame se reserva para las nuevas lo que costaron las que se quedaron sin hacer
    /// el anterior (cuántas × su coste medio), y los refrescos solo gastan por encima de esa reserva. Sin esto los
    /// refrescos (~43 por frame, todo el presupuesto) dejaban nodos sin vista PARA SIEMPRE (medido 14-11 en el juego).
    double   m_newReserveMs = 0.0;   ///< del presupuesto de este frame, lo que solo pueden gastar las vistas nuevas
    double   m_newViewMs = 0.1;      ///< coste medio de hacer una vista nueva (ms, media móvil)
    int      m_newStarved = 0;       ///< vistas nuevas que este frame se quedaron sin presupuesto
    uint64_t m_frame = 0;
    uint64_t m_editSeq = 0;   ///< último cambio de suelo del vox ya aplicado al lecho
    void pullGroundEdits();
    // Lo peor de la ventana del registro (cada 5 s): para atribuir los picos.
    double m_winStepMs = 0.0, m_winApplyMs = 0.0, m_winChooseMs = 0.0, m_winInvMs = 0.0;
    int    m_winSub = 0, m_winLinks = 0, m_winNhIt = 0;
    double m_winNhRes = 0.0;
    Columns::StepProfile m_winProf;
    int m_winRelaxCells = 0, m_winRelaxTiles = 0;   ///< las celdas/teselas relajadas en el peor paso de la ventana
};

} // namespace Haruka::World::Water
