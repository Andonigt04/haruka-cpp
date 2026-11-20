#pragma once
/**
 * @file World/Water/LiquidPatch.h
 * @brief EL LIQUIDO 3D EN EL MUNDO: un parche de `Physics::Fluid::ApicFluid` anclado al planeta bajo
 *        la cámara, con su superficie dibujada como agua (`Renderer::IsoSurface` + water_surface.frag).
 *
 * Andoni, 2026-10-19: el parche "debería ser por ms, no por distancia". Nada aquí es un radio:
 *   · el LADO DE CELDA sale de los PÍXELES (una celda ≈ `kCellPx` px a la altura del ojo sobre el agua);
 *   · el LARGO sale de la ola (media ola de pico, para que quepa el frente que rompe) y va a lo largo de la pendiente
 *     del fondo, hacia donde se acorta el agua (o con el viento, si no hay pendiente);
 *   · el ANCHO sale del PRESUPUESTO: se miden los ms de GPU del líquido (paso + superficie + dibujo) y el número de
 *     celdas se escala hasta gastar `kBudgetMs`. Es una FRANJA periódica de través.
 *
 * Qué lo mueve, y solo lo que se queda en el diseño final ("quitar lo que no se vaya a utilizar"):
 *   · la gravedad sobre el lecho DE VERDAD (el suelo que se pisa, `TerrainSampler::heightAt`);
 *   · el VIENTO del clima tirando de la superficie;
 *   · los CUERPOS de la física como esferas sólidas que lo empujan;
 *   · EL MAR POR EL BORDE (`ApicFluid::setInflowColumns`): la misma cota que se dibuja y se nada
 *     (`sampleWaterLevel`) y su velocidad entran por una franja abierta. Nada aquí sabe qué es una ola:
 *     si el mar trae una y este fluido la resuelve, lo que haga al romper es suyo.
 *
 * UN SOLO AGUA EN CADA SITIO (Andoni, 05-11: "no quiero dos capas"): donde está la franja, solo se dibuja y se nada ella
 * (`PlanetarySystem::setWaterOwner`). Su borde lee el agua de fuera, nunca la suya.
 *
 * ⚠️ APAGADO POR DEFECTO (`GraphicsSettings::liquid`, `Liquid=`, consola `liquido 0|1`). Andoni:
 * "no debería de haber dos renders" — y tampoco recortes. Este líquido será EL agua (mar, lagos, ríos)
 * cuando cubra todo; hasta entonces no se dibuja junto al agua de siempre.
 *
 * ⚠️ El fondo del parche es SÓLIDO aunque el mar sea hondo (`kMaxDepthM`): una ola mucho más larga que esa
 * profundidad la nota como si fuera un bajío. Donde el fondo real entra en el parche (la costa) no hay ese problema.
 *
 * ⚠️ Al RECOLOCARSE (la cámara se fue lejos del centro, o el controlador pidió otro tamaño) el parche
 * se re-siembra en reposo: el agua de dentro se pierde. Con histéresis y como mucho cada 2 s.
 */
#include <cmath>
#include <limits>
#include <memory>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/ApicFluid.h"
#include "Haruka/Renderer/IsoSurface.h"

namespace Haruka { namespace Core { class Camera; } }
namespace Haruka { namespace RHI { class Context; } }
namespace Haruka::Physics { class PhysicsEngine; }
namespace Haruka::World::Planet { class PlanetarySystem; }

namespace Haruka::World::Water {

class LiquidPatch {
public:
    /// PRUEBA (Andoni 14-11, "prueba con uno puesto artificialmente"): la próxima franja activa recibe por su extremo de
    /// mar una ola SOLITARIA de Boussinesq de `heightM` (cota y velocidad, como el banco `ApicFluidRollo`), sumada al mar
    /// que entra. Lo que haga después (romper, enrollarse) es del líquido. Solo para mirar: en el juego normal no se llama.
    static void requestArtificialWave(double heightM);
    struct Frame {
        Core::Camera*            camera  = nullptr;
        Planet::PlanetarySystem* planets = nullptr;
        Physics::PhysicsEngine*  physics = nullptr;   ///< cuerpos = esferas sólidas (puede ser null)
        glm::vec3 wind{ 0.0f };                       ///< viento del clima (m/s, marco del planeta)
        float dt = 0.016f;
        int   viewH = 1080;
        float aspect = 16.0f / 9.0f;
    };

    /// 15-11 (Andoni): de 24 a 5 ms. Con 24 la franja era ~10 m de ancho y el frame pasaba de 20 a 42 ms; con 5 el lazo
    /// la estrecha, y se DIBUJA REPETIDA de través (`kMaxTileSide`) para cubrir la vista. Por la calidad del agua
    /// (`Settings::waterBudgetScale`). `HARUKA_LIQUID_BUDGET_MS` para medir otro.
    static constexpr double kBudgetMs = 5.0;
    /// LA FRANJA REPETIDA DE TRAVÉS (15-11, Andoni "B con prioridad"): es periódica de través, así que se dibuja en copias
    /// lado a lado sin costura (y sin los bordes laterales que se veían). Copias por lado: las que hagan el ancho total
    /// ≈ su largo (una zona propia casi cuadrada), como mucho estas. Su zona propia (`setWaterOwner`) las cubre todas y la
    /// cota que lee la física se toma con el módulo del ancho. El patrón se repite a lo largo de la costa (cada `nz·dx`).
    static constexpr int    kMaxTileSide = 16;
    /// EL BORDE SUAVE (15-11, Andoni): en los últimos `kEdgeFadeM` de su zona propia la franja se funde con el agua de fuera
    /// (el dibujo, a la cota de reposo; la física, a la cota de fuera). Sin esto se veía un escalón recto donde su agua y la
    /// de fuera no casaban (al andar por ella, tras recolocarse): "cortes hechos por rectángulos verticales".
    static constexpr double kEdgeFadeM = 2.0;
    /// LA ORIENTACIÓN CON EL OLEAJE: `m_waveFlux` = media (τ `kWaveFluxTauS`) de η·u de las columnas bajo la cámara, el flujo de
    /// energía de la ola (su dirección es hacia donde viaja). Por debajo de `kWaveFluxMin` (m²/s) no cuenta (calma).
    static constexpr double kWaveFluxTauS = 20.0, kWaveFluxMin = 1e-4;
    /// ATADA AL MAR EN TODA SU ZONA (16-11, Andoni "relajar a columnas"): la franja tiene fondo falso (`kMaxDepthM`) y es 1-D
    /// periódica, así que por libre se desfasa del mar de fuera (las crestas rectas que no casan). Cada partícula se relaja
    /// hacia el mar de fuera a `kZoneRelaxPerPeriod` / periodo de pico (`ApicFluid::Config::zoneRelaxRate`), y queda libre
    /// donde su superficie se empina (la rotura). Medido en `ApicFluidFollowsSea` (rms 142 % → 22 %) y `ApicFluidRollo`.
    static constexpr double kZoneRelaxPerPeriod = 80.0;
    /// LA AIREACIÓN DEL AGUA (los parámetros de `ApicFluid::Config::aeration*` para este líquido): el labio que cae
    /// desgarra el agua a ~10-30 1/s (frente de ~3 m/s sobre ~0,2 m); las olas que no rompen, < 1 1/s. La espuma de mar
    /// dura unos segundos (las burbujas suben y revientan). Públicos para el test `ApicFluidCalmFoam`.
    static constexpr float kWaterAerationShear = 10.0f, kWaterAerationGain = 3.0f, kWaterAerationSpray = 6.0f, kWaterAerationLife = 2.5f;
    /// La gota de agua que cae atrapa aire a partir de ~1 m/s (la rociada de una rompiente va a 5-7 m/s; el ruido de una
    /// superficie que no rompe, ≤ 0,4 m/s: `ApicFluidCalmFoam`).
    static constexpr float kWaterAerationSprayV = 1.0f;
    /// Lo que tarda en asentarse un agua recién sembrada (s): mientras, su movimiento no es un desgarro y no gana espuma. Con 4 /s
    /// de umbral y sin esto la franja salía blanca entera al nacer (14-11, de serie); con 10 /s solo cuenta el labio que cae.
    static constexpr double kAerationSettleS = 4.0;
    /// EL PARCHE DEL CUERPO (19-11, Andoni: "una sola agua fina, sin más ms"): un cuerpo que no cabe en la franja (diámetro >
    /// ancho/3, la tapona y saldría repetido en cada copia de través) la REFORMA: las mismas celdas como un parche cuadrado NO
    /// periódico centrado en él, sin copias, con el mar entrando por los cuatro bordes. Medido en `ApicFluidBodyInStrip`
    /// (r 0,4 m a 1,4 m/s): proa y estela como en agua ancha; la franja de 1 m, estela ×2,7. Vuelve a la franja cuando el
    /// cuerpo lleva `kBodyLeaveS` fuera del agua; se recoloca si se aleja más de `kBodyRecentre` del lado.
    static constexpr double kBodyLeaveS = 3.0, kBodyRecentre = 0.25;
    static constexpr int    kMinWidthCells = 8;       ///< la franja no baja de aquí aunque no quepa en el presupuesto
    static constexpr double kMinLengthM = 12.0, kMaxLengthM = 60.0;
    static constexpr float  kCellPx = 6.0f;           ///< una celda ≈ 6 px a la altura del ojo
    static constexpr int    kMaxCells = 1500000;      ///< tope de memoria
    static constexpr int    kMinCells = 16 * 16 * 12;
    static constexpr int    kStartCells = 60000;      ///< de ahí, el lazo lo lleva al presupuesto
    static constexpr double kSettleS = 1.0;           ///< tras re-sembrar, s sin creerse el tiempo medido

    ~LiquidPatch() { shutdown(); }

    /// Compute, FUERA del render pass: coloca/re-siembra, empuja y avanza el líquido, y extrae la malla.
    void prepare(RHI::Context* ctx, const Frame& f);
    /// En el pase de escena (al final, transparente).
    void draw(RHI::Context* ctx, const Frame& f);
    void shutdown();
    /// Apagado por el ajuste: suelta la simulación (su memoria de GPU).
    void disable();

    bool active() const { return m_active; }

private:
    bool ensureGpu();
    bool rebuild(const Frame& f, float dx, int nCells);
    /// Lee el mar en las columnas del parche (`all`) o solo en la franja del borde, de una muestra cada
    /// `m_inStride` columnas e interpolando en medio.
    void sampleSea(const Frame& f, bool all);
    /// `HARUKA_LIQUID_PROBE=<carpeta>`: mide, sin parar el frame, si hay agua sobre un bolsillo de aire en el campo del
    /// propio líquido (registro y perfil PGM). Solo para ver el rizo: apagado no cuesta nada.
    void probeCurl(RHI::Context* ctx);
    /// Pasa a la física la cota de la franja (lectura de la GPU sin parar el frame) y declara su zona como suya.
    void publishOwner(RHI::Context* ctx, const Frame& f);

    std::unique_ptr<Physics::Fluid::ApicFluid> m_sim;
    Renderer::IsoSurface m_iso;
    bool m_gpuReady = false, m_active = false;
    RHI::PipelineHandle m_pipe{};
    RHI::BufferHandle m_drawUbo{};
    std::vector<RHI::BufferHandle> m_tileUbo;   ///< uno por copia (Vulkan: un UBO por draw), 2·kMaxTileSide + 1
    int m_tileN = 0;                            ///< copias por lado de la de verdad (ver `kMaxTileSide`)
    double m_msSmooth = 0.0;      ///< ms de GPU del parche ACTUAL (media), 0 = aún sin medida

    // El marco del parche (mundo, m): origen = esquina (0,0,0) de la rejilla; Y = vertical.
    glm::dvec3 m_origin{ 0.0 }, m_axisX{ 1, 0, 0 }, m_axisY{ 0, 1, 0 }, m_axisZ{ 0, 0, 1 };
    float  m_dx = 0.0f;
    int    m_cells = 0;
    double m_depthM = 0.0;        ///< agua simulada bajo el nivel de reposo (m)
    double m_lastBuild = -1e9, m_acc = 0.0, m_lastLog = -1e9, m_clock = 0.0, m_matchLog = -1e9;
    bool       m_bodyMode = false;      ///< ver `kBodyLeaveS`: la franja reformada en el parche del cuerpo
    glm::dvec3 m_bodyAt{ 0.0 };         ///< dónde estaba ese cuerpo al colocar el parche (mundo)
    glm::dvec3 m_bodyAtNow{ 0.0 };      ///< y dónde está ahora (para recolocarlo)
    double     m_bodySeen = -1e9;       ///< la última vez que estaba en el agua (`m_clock`)
    glm::dvec3 m_waveFlux{ 0.0 };   ///< ver `kWaveFluxTauS`: ⟨η'u'⟩ = m_waveEtaU − m_waveEtaMean·m_waveUMean
    glm::dvec3 m_waveEtaU{ 0.0 }, m_waveUMean{ 0.0 };
    double m_waveEtaMean = 0.0;
    Physics::Fluid::ApicFluid::LevelLoop m_levelLoop;   ///< el nivel medio en lazo cerrado (ver `prepare`)
    double m_levelErr = 0.0;

    // EL MAR POR EL BORDE (columnas del parche, k·nx + i).
    int    m_nx = 0, m_ny = 0, m_nz = 0, m_inStride = 1, m_inBand = 0;
    double m_baseM = 0.0, m_inPrevClock = -1.0;   ///< cota del fondo del parche sobre el radio del planeta (m)
    std::vector<float> m_inEta, m_inEtaPrev, m_inRate;
    std::vector<glm::vec3> m_inVel;
    std::vector<glm::vec3> m_inNode;              ///< (cota, u, w) en los nodos de muestreo
    std::vector<float> m_bed;                     ///< el lecho de cada columna (m sobre el fondo del parche), de `rebuild`
    double m_waveH = 0.0, m_waveT0 = -1.0;        ///< la ola artificial en curso (ver `requestArtificialWave`)

    /// Lo que lee la física: sin puntero a este objeto, puede sobrevivirle dentro de `PlanetarySystem`.
    struct OwnerState {
        std::vector<float> eta;
        int nx = 0, nz = 0;
        double dx = 0.0, baseM = 0.0;
        glm::dvec3 origin{ 0.0 }, axisX{ 0.0 }, axisZ{ 0.0 };
        double lengthX = 0.0, lengthZ = 0.0;            ///< la zona propia entera (con las copias de través)
        Planet::PlanetarySystem* planets = nullptr;     ///< para la cota de FUERA en el borde suave
    };
    std::shared_ptr<OwnerState> m_owner;
    Planet::PlanetarySystem* m_ownerPlanets = nullptr;
    RHI::BufferHandle m_surfBuf{};
    RHI::FenceHandle  m_surfFence{};
    size_t m_surfBytes = 0;

    // EL BORDE DIBUJADO SE FUNDE CON LO DE FUERA (19-11, ver `IsoSurface::DrawUBO::edgeField`): la cota de fuera en una rejilla de
    // `kEdgeGridM` sobre la zona propia entera (copias incluidas; solo la banda del perímetro), en la cota local del parche.
    void updateEdgeGrid(const Frame& f);
    static constexpr double kEdgeGridM = 1.0;
    std::vector<float> m_edgeH;
    int m_edgeNx = 0, m_edgeNz = 0;
    RHI::BufferHandle m_edgeBuf{};
    size_t m_edgeBytes = 0;
    double m_edgeMs = 0.0;           ///< lo que cuesta en CPU (media), para el registro
    RHI::BufferHandle m_probeBuf{};
    RHI::FenceHandle  m_probeFence{};
    size_t m_probeBytes = 0;
    glm::ivec3 m_probeDims{ 0 };
    double m_probeLast = -1e9, m_probeBest = 0.0;
    int    m_probeShot = 0;
    // `HARUKA_LIQUID_BUBBLES=1` (17-11): burbujas falsas en lo que se DIBUJA (el `countDrawnBubbles` de los tests, sin
    // contar lo que queda bajo el lecho), resumidas en la línea de "casa con el mar" junto a la ola de fuera.
    // Lo mismo para las otras dos causas posibles de manchas: ESPUMA visible en la superficie (aireación ≥ 0,3, donde el
    // material empieza a pintarla) y columnas SECAS (sin agua dibujada sobre el lecho).
    int    m_bubMax = 0, m_bubN = 0, m_foamMax = 0, m_dryMax = 0;
    double m_bubSum = 0.0, m_foamSum = 0.0, m_drySum = 0.0;
    float  m_aerMax = 0.0f;
    int    m_whereLogged = 0;                               ///< cuántas burbujas/secas se han volcado en esta ventana de 5 s
    std::vector<glm::vec4> m_probeSpheres;                  ///< los cuerpos que empujan (local xyz, radio): para el volcado
};

} // namespace Haruka::World::Water
