#pragma once
/**
 * @file GroundCover.h
 * @brief LA CUBIERTA DEL SUELO: siembra en la GPU, cada frame, las capas finas y repetidas de la tabla de props
 *        (hierba, flores, grava, líquen: las que `isMassLayer` aparta del scatter de CPU) sobre el suelo DIBUJADO,
 *        siguiendo una densidad continua que lee el clima, el bioma suave y el CAMPO DE SUELO. Compute:
 *        `assets/shaders/ground_seed.comp`; dibujo: `prop_inst` con la malla del prototipo (lo hace `PropSystem`).
 *
 * ── POR QUÉ ASÍ (docs/guides/MATERIALES.md, paso 6) ──────────────────────────────────────────────────────────
 * "Hierba en cada cm" son cientos de miles de elementos cerca de la cámara y ninguno tiene estado: posición, escala
 * y umbral son un hash de (cara, celda, k, capa) y la cota es la del nodo dibujado. La CPU solo decide qué grupos
 * (~1 m de la cara del cubo) mira la cámara y cuántos hilos merecen; la GPU los genera. La memoria es la del buffer de
 * salida y nada crece con el mundo. Más tipos de planta = más filas de la tabla, no sistemas nuevos.
 *
 * ── CUÁNTA HAY ───────────────────────────────────────────────────────────────────────────────────────────────
 *   regla    = bandas de la capa × bioma SUAVE (`Planet::softBiomeWeight`, el `when` como máscara) × mancha
 *   densidad = `instanceDensity(regla, density, buryM, espesor de arriba)`   (World/Props/InstanceDensity.h)
 *   peso     = `instanceWeight(densidad, umbral propio)`: la instancia se encoge, no se corta.
 * Gemelo de CPU de la regla: `coverLayerRule` (lo usan los tests contra la GPU).
 *
 * ── EL DETALLE: PÍXELES Y MS, SIN RADIOS ─────────────────────────────────────────────────────────────────────
 * La ley es `PxLod` (los que quedan a distancia d son un PREFIJO y se ensanchan). Su mando, `thrPx`, lo mueve UN
 * `LoadController` contra los ms de GPU de toda la cubierta (compute + dibujo) y contra la capacidad: decide CUÁNTAS hay.
 * Hasta dónde llegan lo dice su altura en pantalla. Un solo plan por frame; un dispatch por tipo (capa × prototipo).
 */
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/World/Planet/GroundView.h"
#include "Haruka/World/Props/LoadController.h"
#include "Haruka/World/Props/PropLayer.h"
#include "Haruka/World/Props/PxLod.h"
#include "Haruka/World/ViewCull.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::World::Props {

/// Una tanda de 64 hilos del compute: una celda (cara, cx, cy) y desde qué elemento, o un BLOQUE de 2^b × 2^b celdas desde
/// (cx, cy) cuando de cada una quedan tan pocos que caben todos en una tanda (lejos: si no, 60 de los 64 hilos iban vacíos).
struct GroundCoverWork {
    uint32_t cx = 0, cy = 0;
    uint32_t faceK = 0;     ///< cara | (primer elemento << 3) | (b << 28)
    uint32_t threads = 0;   ///< hilos que merece cada CELDA (los k ≥ esto salen)
};
static_assert(sizeof(GroundCoverWork) == 16, "GroundCoverWork = uvec4 de ground_seed.comp");

/// Lo que el planificador necesita. Sin GPU: se prueba en CPU.
struct GroundCoverPlanInput {
    glm::dvec3 camPos{0.0}, planetC{0.0};
    double     planetR   = 0.0;     ///< el del planeta activo (0 = sin planeta: no hay plan)
    double     groundM   = 0.0;     ///< cota del suelo bajo la cámara (m sobre el radio)
    PxLod      px;
    uint32_t   perGroup  = 24;      ///< elementos por grupo (K)
    int        level     = 23;      ///< grupos por lado de cara = 2^level
    /// Planos laterales del frustum por el ojo (normales hacia dentro). Todo cero = sin recorte.
    glm::vec3  planes[4] = { glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(0.0f) };
    uint32_t   maxWork   = 65535;   ///< tope de tandas (límite de un dispatch)
};
struct GroundCoverPlan {
    std::vector<GroundCoverWork> work;
    uint32_t groups  = 0;       ///< celdas visibles
    uint64_t threads = 0;       ///< hilos útiles pedidos (Σ por grupo)
    double   reachM  = 0.0;     ///< alcance (`pxReachM`)
    bool     clipped = false;   ///< se llegó a `maxWork`: el que llama debe bajar el detalle
};

/** @brief Qué grupos mira la cámara y cuántos hilos merece cada uno (`pxGroupThreads` con la distancia horizontal más
 *  cercana del grupo). Determinista y fijo al mundo; lo cercano primero. */
GroundCoverPlan planGroundCover(const GroundCoverPlanInput& in);

/// Nivel de la retícula para que una celda mida ~`cellM` en un planeta de radio `R`.
int groundCoverLevel(double planetR, double cellM);

/**
 * @brief EL ÍNDICE ESPACIAL de la tabla de nodos dibujados (`lib/ground_view.glsl`): una rejilla (lx, ly) de `dim`²
 *        celdas sobre la cara de la cámara, de `span` de lado, con la lista de nodos que toca cada celda. Fuera de la
 *        rejilla —u otra cara— el shader barre la tabla entera: el índice cambia CUÁNTOS nodos se prueban, nunca cuál.
 */
struct GroundViewIndex {
    std::vector<uint32_t> off;    ///< dim² + 1 desplazamientos en `list`
    std::vector<uint32_t> list;   ///< índices de nodo (nunca vacía: un SSBO vacío no se ata)
    double x0 = 0.0, y0 = 0.0, cell = 0.0, span = 0.0;
    int    dim = 0;
};
GroundViewIndex buildGroundViewIndex(const Planet::GroundView& g, const glm::dvec3& camPos, double reachM, int dim);

/// UN TIPO de cubierta para el compute (UBO binding 8). Gemelo de `GroundSeedKind` (ground_seed.comp).
struct CoverLayerGpu {
    glm::vec4  bandA{0.0f};   ///< humMin, humMax, tempMin, tempMax
    glm::vec4  bandB{0.0f};   ///< slopeMin, slopeMax, feather, elevFeatherM
    glm::vec4  bandC{0.0f};   ///< elevMinM, elevMaxM, clumpM, clumpAmount
    glm::vec4  dens{0.0f};    ///< density, buryM, scaleMin, scaleMax
    glm::uvec4 ids{0u};       ///< máscara de biomas · sal del tipo · semilla de la mancha · sumergida
    glm::uvec4 pick{0u};      ///< variante · variantes · capacidad · -
};
static_assert(sizeof(CoverLayerGpu) == 96, "CoverLayerGpu = GroundSeedKind (std140)");

/** @brief Los parámetros de GPU de una capa de la tabla. `planetSeed` = la semilla del scatter (`PropScatterParams::seed`),
 *  `layerIndex` = su índice en la tabla (sal: el mismo que usa el scatter de CPU para la mancha). */
CoverLayerGpu makeCoverLayer(const PropLayer& L, uint32_t planetSeed, int layerIndex);

/** @brief LA REGLA de una capa en un punto, en CPU (gemelo de la parte "regla" de ground_seed.comp): bandas × bioma
 *  suave × mancha. `elevM` = cota sobre el mar; `slopeRad` = pendiente; `dir` unitario. */
float coverLayerRule(const PropLayer& L, const CoverLayerGpu& g, float humidity, float tempC, float slopeRad,
                     float elevM, const glm::vec3& dir, double planetR);

class GroundCover {
public:
    struct Config {
        float    elemPerM2  = 30.0f;     ///< candidatos por m² a detalle completo (cada tipo los suyos)
        float    cellM      = 1.0f;      ///< lado objetivo de un grupo (m)
        float    baseScale  = 0.25f;     ///< escala del prototipo (× la de la capa)
        float    widthM     = 0.03f;     ///< anchura del elemento que mide la ley de píxeles (m)
        float    thrMinPx   = 0.6f;      ///< umbral a detalle 1 (fino y lejos)
        float    thrMaxPx   = 8.0f;      ///< umbral a detalle 0 (basto y cerca)
        float    tallM      = 0.27f;     ///< altura de una mata (m): de ella sale el alcance (`pxReachM`)
        double   budgetMs   = 2.0;       ///< ms de GPU de toda la cubierta (compute + dibujo)
        uint32_t capacity   = 262144;    ///< instancias en total (×40 B), repartidas entre los tipos
        float    sinkM      = 0.04f;     ///< la raíz bajo el suelo (el error del morph del nodo)
    };
    /// Un tipo: una capa de la tabla con uno de sus prototipos (las variantes se reparten los elementos).
    struct Kind {
        PropLayer layer;
        int       layerIndex = -1;
        int       proto = -1;            ///< índice en el registro de quien dibuja
        uint32_t  variant = 0, variants = 1;
    };
    struct Frame {
        World::ViewCull view;
        double     groundM = 0.0;                 ///< cota del suelo bajo la cámara
        const Planet::GroundView* ground = nullptr;
        double     now = 0.0;                     ///< reloj del controlador (s)
        RHI::BufferHandle solids{};               ///< lo sólido apoyado en el suelo (`SolidFootprints::packGpu`); sin él, nada estorba
        glm::dvec3 solidsAnchor{0.0};             ///< el ancla con que se empaquetó
    };

    GroundCover() = default;
    GroundCover(const GroundCover&) = delete;
    GroundCover& operator=(const GroundCover&) = delete;
    ~GroundCover() { shutdown(); }

    bool init(RHI::Device* dev, const Config& cfg);
    void shutdown();
    bool ready() const { return m_ready; }
    const Config& config() const { return m_cfg; }

    /// Los tipos a sembrar (sustituye a los anteriores). `planetSeed` como en `makeCoverLayer`.
    void setKinds(std::vector<Kind> kinds, uint32_t planetSeed);
    size_t kindCount() const { return m_kinds.size(); }
    const Kind& kind(size_t i) const { return m_kinds[i].k; }

    /// NIVELES DE MALLA, como el resto de los props (`PrototypeGpu::kLods`): el compute elige el de cada instancia por la
    /// ley de píxeles — 0 hasta `kLod0OfFull`·`pxFullM`, 1 hasta `pxFullM`, 2 en el tramo ensanchado — y cada nivel tiene
    /// su comando y su trozo del buffer. ⚠️ GEMELO de `HARUKA_COVER_LOD0` (ground_seed.comp).
    static constexpr int   kLods       = 3;
    static constexpr float kLod0OfFull = 0.35f;

    /** @brief Planifica y lanza los computes (FUERA de cualquier render pass). `indexCount(i, lod)` = índices de la malla
     *  de nivel `lod` con que se dibujará el tipo i (0 en los tres = no se siembra este frame). false = nada que sembrar. */
    bool dispatch(RHI::Context* ctx, const Frame& f, const std::function<uint32_t(size_t, int)>& indexCount);

    /// Lo que lee el dibujo del tipo i y nivel `lod`: instancias (binding 1 del layout de props, desde `instanceOffset`)
    /// y su comando indirecto (en `commandOffset` del buffer de comandos).
    RHI::BufferHandle instances(size_t i) const { return m_kinds[i].inst; }
    RHI::BufferHandle command(size_t i)   const { return m_kinds[i].cmd; }
    size_t instanceOffset(int lod) const;
    static size_t commandOffset(int lod);
    bool hasWork(size_t i) const { return m_kinds[i].dispatched; }

    void feedGpuMs(double ms, double now, double movedM);   ///< ms de GPU medidos de la cubierta (≤0 = sin medida) · m andados desde la anterior

    float    detail()      const { return m_ctl.detail; }
    double   gpuMs()       const { return m_ctl.msSmooth; }
    float    thrPx()       const;
    double   reachM()      const { return m_lastReach; }
    uint32_t lastGroups()  const { return m_lastGroups; }
    uint64_t lastThreads() const { return m_lastThreads; }
    uint32_t lastCount(size_t i)  const { return m_kinds[i].lastCount; }    ///< instancias escritas, los 3 niveles (lectura atrasada)
    uint32_t lastCount(size_t i, int lod) const { return m_kinds[i].lodCount[lod]; }
    uint32_t lastWanted(size_t i) const { return m_kinds[i].lastWanted; }
    uint32_t perKindCapacity() const;
    size_t   gpuBytes() const;

    /// Para los tests: copia los comandos y las instancias del tipo i a CPU (espera a la GPU). `cmdOut` = el comando
    /// sumado (índices del nivel 0, instancias y pedidas de los tres); `instOut` = las de los niveles en orden 0, 1, 2;
    /// `lodCounts` (si se da) = cuántas de cada nivel.
    uint32_t readBack(size_t i, std::vector<uint32_t>& cmdOut, std::vector<uint32_t>& instOut, uint32_t maxInst,
                      std::vector<uint32_t>* lodCounts = nullptr);

private:
    struct KindGpu {
        Kind k;
        CoverLayerGpu gpu;
        RHI::OwnedBuffer ubo{}, inst{}, cmd{}, readback{};
        bool dispatched = false;
        uint32_t lastCount = 0, lastWanted = 0;
        uint32_t lodCount[3] = { 0, 0, 0 };
    };
    void freeKind(KindGpu& kg);

    RHI::Device*        m_dev = nullptr;
    Config              m_cfg;
    bool                m_ready = false;
    RHI::OwnedPipeline m_pipe{};
    RHI::OwnedBuffer   m_ubo{}, m_nodes{}, m_work{}, m_idxOff{}, m_idxList{}, m_cover{};
    RHI::OwnedTexture  m_dummy2D{};
    RHI::OwnedBuffer   m_noPads{};    ///< binding 10 sin plataformas: 4 ceros
    RHI::OwnedBuffer   m_noLakeWin{}; ///< UBO 26 sin ventana de lagos: 4 ceros
    size_t              m_nodesCap = 0, m_workCap = 0, m_idxListCap = 0, m_coverCap = 0;
    std::vector<KindGpu> m_kinds;
    LoadController      m_ctl;
    bool                m_over = false;
    uint64_t            m_frame = 0;
    double              m_lastReach = 0.0;
    uint32_t            m_lastGroups = 0;
    uint64_t            m_lastThreads = 0;
};

} // namespace Haruka::World::Props
