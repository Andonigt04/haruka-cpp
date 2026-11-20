#pragma once
#include <mutex>
#include <unordered_map>
/**
 * @file World/Water/OpenSea.h
 * @brief EL MAR ABIERTO EN EL JUEGO (H4): el mar de viento de agua honda, del HOS (`Physics::Fluid::HosOcean`)
 *        avanzado en la GPU (`Renderer::GpuHosOcean`), servido sobre las columnas del planeta.
 *
 * UN MAR VIVO CON MEMORIA (Andoni, 2026-11-04: "clima a ritmo físico" y el mar con su pasado). El mar se arranca UNA
 * vez (física pura, horas de CPU: `bakes/hos_sea.bin`) y por semejanza de Froude (exacta, `HosOcean::froudeScale`)
 * empieza al viento que haga; desde ahí es UN fluido que avanza con su física bajo el viento REAL de su sitio (el del
 * clima junto a la cámara: velocidad y dirección), que cambia con el tiempo. Si arrecia, el mar crece y el trozo se
 * dobla con la regla del arranque (`HosOcean::needsDoubling`); si amaina, las olas que había siguen y se apagan por
 * su física: el MAR DE FONDO que deja el temporal.
 * ⚠️ ANTES (27-10 … 04-11) eran 4 mares a vientos FIJOS (2,5/5/10/20 m/s) y en cada punto se mezclaban los dos más
 * cercanos a su viento DE AHORA: el mar no tenía memoria (amainaba y desaparecía en el acto) y eran dos mares sumados.
 *
 * ── LA DIRECCIÓN ────────────────────────────────────────────────────────────────────────────────────
 * El trozo no se gira punto a punto (al recentrar saltaría lejos de la cámara): el viento de SU física es el que hay
 * junto a la cámara. Si el viento gira, el mar responde físicamente (crece mar nuevo hacia allí y el de antes sigue
 * como mar de fondo), no se gira el dibujo. Donde el viento lejano es otro, el mar es el de aquí (límite conocido:
 * con borrascas de 760-2 500 km de radio, lo que se ve desde la superficie está bajo el mismo viento).
 *
 * ── DÓNDE ────────────────────────────────────────────────────────────────────────────────────────────
 * HOS es agua HONDA (fondo infinito). Lo somero es de las columnas (el acople de las dos, H5: `relaxTarget`).
 *
 * ── UN RENDER, UNA COLISIÓN ──────────────────────────────────────────────────────────────────────────
 * La cota del mar vive en un buffer de la GPU (`surface`) que lee el pase de agua (`lib/open_sea.glsl`) y se
 * devuelve a la CPU un frame después (`elevationAt`, para la física). Las MISMAS cuentas en los dos lados.
 *
 * ── LO CORTO: LA ESCALERA DE LUPAS (F4, Andoni 2026-11-01: "parar en 10 cm y F4") ─────────────────
 * Bajo el mar vivo, una `Physics::Fluid::SeaLadder` en la CPU (niveles de 8-32 celdas, hasta ~10 cm: lo que el
 * grueso no resuelve). El grueso que ven es un ESPEJO del de la GPU: su estado vuelve cada `kMirrorS` y entre
 * vueltas se lleva con la parte lineal (`HosOcean::carryLinear`, solo los modos que dan el marco). Un paso de la
 * escalera por frame. Cada nivel es un trozo periódico MATERIAL: se dibuja en mosaico alrededor de la cámara (en sus
 * ejes y desde su punto), solo LO SUYO (cada escala una vez, `SeaLadder::ownedBand`), interpolado exacto en Fourier
 * a ×`kUp` puntos. Se dibuja donde el píxel lo resuelve (celda del nivel ≥ el píxel: `footM`); la colisión
 * (`elevationAt`) lo toma entero. F4b, LA VUELTA: en la banda de fuentes (de 3 a 8 celdas del grueso, donde su malla
 * no resuelve ni la forma de la ola ni lo que la frena) el grueso de la GPU apaga su viento y toma las tasas que el
 * nivel 0 mide en sí mismo, ola a ola (`pushRates`, `GpuHosOcean::setBandRates`).
 *
 * Encendido por defecto (con el agua de columnas) desde el 14-11; `HARUKA_WATER_HOS=0` lo apaga para comparar.
 */
#include <array>
#include <complex>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/RHI/RHIResources.h"

namespace Haruka::RHI { class Context; class Device; }
namespace Haruka::Renderer { class GpuHosOcean; }
namespace Haruka::World { class WeatherSystem; }
namespace Haruka::World::Water { class PlanetSwell; }
namespace Haruka::Physics::Fluid { class HosOcean; }

namespace Haruka::World::Water {

class OpenSea {
public:
    /// Un mar vivo (el hueco 0 de los buffers; `lib/open_sea.glsl` lleva el mismo número).
    static constexpr int kBands = 1;
    /// El viento más flojo al que se escala el estado arrancado al empezar (m/s): por Froude el trozo va con U², y
    /// a 0 no habría trozo. Por debajo, el mar empieza a este viento y el de verdad (más flojo) lo deja estar.
    static constexpr double kMinStartU = 1.0;
    /// Cada cuánto cambia el viento de la física del mar (dirección en grados, velocidad relativa): cada cambio es un
    /// `setWind` en la GPU (que espera a acabar el subpaso en curso).
    static constexpr double kWindTurnDeg = 2.0, kWindSpeedRel = 0.02;
    /// La regla del arranque para doblar el trozo: el pico baja a N/`kDoublePeakDiv` modos (ver `needsDoubling`), y
    /// la validez de la serie en la escala de la malla: ninguna malla con k_máx·Hs > `kKhLimit` (revienta, medido).
    static constexpr double kDoublePeakDiv = 16.0, kKhLimit = 2.0;
    /// ── EL PASADO AL LLEGAR (Andoni 04-11: "reproducir su pasado") ──────────────────────────────────────────────
    /// El mar de un sitio es lo que el viento de ese sitio le ha hecho. Al empezar, el mar arranca `kReplayHours`
    /// antes (al viento de entonces, por Froude) y la física corre ese pasado con el viento que hubo (el clima es
    /// determinista: una copia suya da el viento de cualquier hora) hasta ponerse al día; mientras, no se dibuja.
    /// Lo mismo si la física se queda atrás más de `kCatchUpS` (una pausa larga). A malla `kReplayN` (barata), con
    /// `kReplaySubsteps` subpasos por frame, el estado de vuelta cada `kReplayStateS` de mar (para doblar el trozo si
    /// crece); al día, la malla del juego (afinar es exacto). `HARUKA_SEA_REPLAY_H` / `_N` / `_SUBSTEPS` para medir.
    /// ⚠️ 0 DE SERIE desde el 14-11 (Andoni: "oleaje desde el principio"): el mar sale ya del estado horneado (un mar
    /// desarrollado, al viento de ahora por Froude) sin esconderse ni gastar ~30 ms/frame recuperando su pasado; se pierde
    /// la memoria de los vientos de antes. `HARUKA_SEA_REPLAY_H=6` la devuelve.
    static constexpr double kReplayHours = 0.0, kCatchUpS = 2.0, kReplayStateS = 300.0;
    static constexpr int kReplayN = 64, kReplaySubsteps = 32;
    /// Lo que puede gastar la GPU por frame mientras se pone al día (ms): el lazo de ms mueve los subpasos por frame
    /// hacia esto (medido 04-11: 32 fijos = 17 ms/frame, 6 h de mar en 83 s; a N 64 cada subpaso ~0,5 ms, casi todo
    /// lanzar pases). Sin timestamps (GL) se queda en `kReplaySubsteps`.
    static constexpr double kReplayBudgetMs = 30.0;
    /// CUÁNTO PASADO cabe: lo que se tarda en ponerse al día (s de juego). El pasado lo pide la física (`kReplayHours`),
    /// pero el ritmo al que se repite depende del VIENTO: con calma el trozo baja a ~9 m, su ola más corta va deprisa
    /// y los subpasos son minúsculos — medido 14-11 en la costa (31,08 / 126,06, ~1 m/s): a los 3 min seguía en el
    /// pasado, gastando sus 30 ms por frame (frame 52 ms frente a 24). Así que, como el resto del LOD, cuánto se repite
    /// lo decide el presupuesto: se mide el ritmo cada ventana y, si lo que falta no cabe en lo que queda de esto, se
    /// salta la parte del medio del viento (se acaba siempre en el viento de AHORA). 60 s ≈ los 65 s aceptados el 04-11.
    static constexpr double kReplayWallS = 60.0;
    /// Se recentra el trozo cuando la cámara se aleja tanto del ancla (el mar sigue continuo bajo ella).
    static constexpr double kReanchorM = 1000.0;
    /// La escalera (ver la cabecera): niveles dibujados por banda, puntos por celda del nivel en su malla de dibujo,
    /// cada cuánto vuelve el estado del grueso al espejo (s) y cada cuánto puede crecer un nivel (s).
    static constexpr int kLevels = 3, kUp = 4, kLevelNMax = 32;
    static constexpr double kMirrorS = 2.0, kGrowS = 20.0;
    /// El paso de la escalera (s): el de las carreras; cada nivel lo parte en subpasos con ω·h ≤ 2. Lo que se ve, a
    /// la hora del frame con la parte lineal (como `GpuHosOcean::display`). El intercambio de los niveles, cada
    /// `kExchangeS` (sus τ son de 10-20 s).
    static constexpr double kLadderDt = 0.1, kExchangeS = 0.5;

    struct Frame {
        RHI::Context* ctx = nullptr;          ///< el frame de la GPU que se graba (fuera de un render pass)
        double     time = 0.0;                ///< el reloj del mundo (s)
        double     dt = 1.0 / 60.0;
        glm::dvec3 cameraPos{ 0.0 }, planetCenter{ 0.0 };
        double     planetRadius = 0.0;
        double     seaLevelM = 0.0;
        const WeatherSystem* weather = nullptr;
        /// La cota del LECHO del planeta en una dirección (m): de ella sale el océano del oleaje (`PlanetSwell`). Sin
        /// ella no hay mar de fondo.
        std::function<double(const glm::dvec3&)> bed;
    };
    /// Lo que ata el pase de agua (`lib/open_sea.glsl`): UBO 27, SSBO 22 (cota), SSBO 23 (lo que escribe la CPU:
    /// el mapa de viento y detrás la cota de los niveles de la escalera).
    struct Binding { RHI::BufferHandle params{}, surface{}, wind{}; };

    OpenSea();
    ~OpenSea();
    static bool enabled();
    /// `HARUKA_WATER_ONE_STATE=1`: PRUEBA de un solo dueño por sitio, sin sumar: la cota es la de las columnas o la del mar
    /// abierto, nunca las dos, y los niveles de la escalera no entran (siguen corriendo: aquí solo se compara la imagen).
    static bool oneState();

    void update(const Frame& f);
    void shutdown();
    bool ready() const { return m_ready; }
    /// ¿Al día y dibujándose? (tras su pasado, si lo hay; ver `kReplayHours`)
    bool live() const { return m_ready && m_live; }
    /// ¿Ha llegado ya el mar de fondo del planeta (`PlanetSwell`) a este mar? (o no hay mar de fondo que esperar)
    bool swellReady() const;
    /// Los buffers del pase de agua, con el ancla relativa al ojo del frame.
    Binding binding() const { return { m_paramsUBO, m_surface, m_windBuf }; }

    /// LA COTA del mar abierto que se DIBUJA y se NADA encima de las columnas en un punto del mundo, donde las
    /// columnas tienen celdas de `colCellM` (m) y `depthM` de agua: la MISMA que dibuja el pase de agua (un frame de
    /// retraso). Solo la parte que las columnas no llevan (ver `drawWeight`).
    double elevationAt(const glm::dvec3& worldPos, double colCellM, double depthM) const;
    /// DE QUIÉN ES LA ESCALA `lambdaM` AQUÍ ("dueño por física"): de las columnas donde su celda la RESUELVE (≤ λ/8
    /// entera, ≥ λ/4 nada: una malla lleva lo que tiene 4-8 celdas por largo); si no, del mar abierto. Es lo que NO se
    /// dibuja ni se nada del mar abierto (`drawWeight` = 1 − esto). En hondo (kh > 3) las columnas finas están atadas a
    /// él (`relaxWeight` = 1), así que da igual quién lo dibuje; en somero (kh < 2) solo ellas valen (el mar abierto es
    /// de aguas hondas: ni se asomera ni rompe).
    /// Historia: 14-11 era smoothstep(2, 3, kh)·resolución (= `relaxWeight`): en somero el dueño volvía a ser el mar
    /// abierto (medido 15-11: 'peso mar' 1,00 de 0 a 1200 m de la orilla, el mar hondo dibujado a 1 m de fondo encima de
    /// las columnas). Se hizo porque las columnas no recibían la ola (se la comía la advección aguas arriba en celdas
    /// gruesas: arreglado 15-11, `advSlope` en WaterColumns.cpp) y por grietas entre nodos (arregladas: la celda va por
    /// muestra en las vistas). Función solo del punto: igual en GLSL (`harukaOpenSeaColOwn`). Sin columnas (celda 0): 0.
    static double colOwn(double colCellM, double depthM, double lambdaM);
    /// CON QUÉ PESO SE RELAJAN LAS COLUMNAS HACIA EL MAR ABIERTO (`relaxTarget`): donde él vale (kh de 2 a 3 para
    /// arriba: hondo para esa escala) y ellas la resuelven (`colOwn`). En somero, libres: la ola entra por la banda.
    static double relaxWeight(double colCellM, double depthM, double lambdaM);
    /// CUÁNTO DE ESTE FLUIDO SE DIBUJA (y se nada) ENCIMA DE LAS COLUMNAS: 1 − `colOwn`.
    static double drawWeight(double colCellM, double depthM, double lambdaM) { return 1.0 - colOwn(colCellM, depthM, lambdaM); }
    /// LO QUE TOMAN LAS COLUMNAS en su frontera (`WaterColumns::setRelaxation`): el estado de aquí, con peso
    /// `relaxWeight`. Lo demás lo llevan ellas solas.
    struct Relax { double w = 0.0, eta = 0.0; glm::dvec3 Q{ 0.0 }; };
    Relax relaxTarget(const glm::dvec3& worldPos, double colCellM, double depthM) const;
    /// `relaxTarget` por LOTES: `n` celdas `cell[i]` de una tesela de columnas (`key`, sin uso desde que no hay mapa
    /// de viento que guardar), en `center + dir·R`. Mismo resultado que `relaxTarget` celda a celda. Se puede llamar
    /// a la vez desde varios hilos.
    void relaxTargets(uint64_t key, int n, const int* cell, const glm::dvec3* dir, const double* cellM, const double* depthM,
                      const glm::dvec3& center, double R, Relax* out);
    /// El tiempo de relajación (s): 1/ω de la escala que más pesa junto a la cámara.
    double relaxTau() const { return m_relaxTau; }
    /// EL ESTADO DEL FLUIDO en un punto (sin apagar nada): la cota η (m), el CAUDAL de la columna Q (m²/s, por
    /// metro de ancho, marco del mundo, tangente) y la escala del fluido que más pesa (λ del pico, m). Lo que
    /// toman las columnas en su frontera (H5) para seguir el MISMO agua. Un frame de retraso, como `elevationAt`.
    struct State { double eta = 0.0; glm::dvec3 Q{ 0.0 }; double lambdaP = 0.0; bool valid = false; };
    State stateAt(const glm::dvec3& worldPos) const;
    /// El viento (m/s) que lleva ahora la física del mar.
    double seaWind() const;
    /// EL ARRANQUE DEL AGUA (`Planet::kWaterWarmS`): mientras va por detrás, mostrar el mar a la hora de su física (y no a
    /// la hora objetivo), para que las columnas, que avanzan lo mismo, tomen un mar de verdad.
    void setFollowPhysics(bool on) { m_followPhysics = on; }
    /// La hora (del mundo) del mar que se mostró este frame: la de su física en el arranque; si no, la del reloj.
    double shownWorldTime() const { return m_physicsWorldT; }

    /// Para el registro y los tests.
    int    activeBands() const;
    /// Niveles de la escalera bajo la banda b, y lo que costó la escalera entera en el último frame (ms de CPU).
    int    ladderLevels(int b) const;
    double ladderMs() const { return m_ladderMs; }
    double bandLength(int b) const;
    /// El mar de fondo aquí, para medirlo (tests): Hs y ola de pico que llegan, lo que cabe en el trozo y lo que tiene su estado.
    struct SwellInfo { double hs = 0.0, lp = 0.0, targetHs = 0.0, stateHs = 0.0; };
    SwellInfo swellInfo() const { return { m_swellHs, m_swellLp, m_swellTargetHs, m_swellStateHs }; }

private:
    struct Band;
    bool init(RHI::Device* dev, const Frame& f);
    void reanchor(const Frame& f);
    void writeParams(const Frame& f);
    /// El viento del clima junto a la cámara en el marco del trozo (m/s); `tWorld` = a otra hora del mundo (el pasado:
    /// de la copia del clima, `m_wx`).
    glm::dvec2 cameraWind(const Frame& f) const;
    glm::dvec2 cameraWindAt(const Frame& f, double tWorld);
    /// El viento de la física del mar, si ha cambiado lo bastante (ver `kWindTurnDeg`).
    void driveWind(Band& B, const glm::dvec2& Uc);
    /// La banda rehecha desde un estado de la CPU (cambio de malla del lazo de ms, o trozo doblado): GPU, espejo,
    /// escalera desde cero (sus niveles se miden del espectro del padre, que ha cambiado).
    void rebuildBand(Band& B, Physics::Fluid::HosOcean& h, bool newDomain);


    bool   m_ready = false, m_failed = false;
    RHI::Device* m_dev = nullptr;
    std::array<std::unique_ptr<Band>, kBands> m_band;
    int    m_np = 0;      ///< el lado del HUECO de cada banda en los buffers (la rellenada de la malla más fina)
    int    m_nMax = 256;  ///< la malla más fina que se sirve (la del estado arrancado, o `HARUKA_HOS_N`)
    // EL LAZO DE MS: los ms de GPU del mar abierto (timestamps de `agua.marAbierto`) por ventanas de `kLodWindowS`;
    // por encima del presupuesto la banda más cara baja a la mitad su malla; con holgura, alguna sube.
    static constexpr double kLodWindowS = 1.0, kLodCooldownS = 3.0;
    /// La malla más gruesa a la que baja el lazo: con 32 el mar desaparecía (rms 0,5 cm a 12 m/s) por un coste que
    /// no era de la malla. Por debajo de esto, lo que sobre del presupuesto es otro coste (hay que mirarlo).
    static constexpr int kMinN = 128;
    /// Lo que se espera que cueste la malla doble frente a la de ahora (N²·log N y subpasos √2 más cortos; medido
    /// 128 → 256: ×3,7): se sube solo si eso cabe en el presupuesto.
    static constexpr double kUpCost = 4.0;
    /// Presupuesto de GPU del mar abierto: 2 ms (Andoni 14-11, "poca definición": con 1 ms se quedaba en 128 sobre
    /// 750 m, ~6 m por punto; 256 cuesta ~1,1 ms). `HARUKA_HOS_BUDGET_MS` lo cambia.
    static constexpr double kHosBudgetMs = 2.0;   ///< ms de GPU del mar abierto con la calidad del agua en Medio
    double m_budgetMs = kHosBudgetMs, m_winMs = 0.0, m_winT = 0.0, m_lastResize = -1e9, m_lastAvgMs = 0.0;
    int    m_winN = 0;
    void   lodLoop(const Frame& f);
    void   resizeBand(Band& B, std::vector<std::complex<double>>& eh, std::vector<std::complex<double>>& ph, double t, int n, int doublings);
    // LA ESCALERA (ver la cabecera).
    void   feedMirror(Band& B, const std::vector<std::complex<double>>& eh, const std::vector<std::complex<double>>& ph, double ts);
    /// Cada frame: si el trabajo de la escalera acabó, toma su foto y, si la escalera ya no va por delante de `t`,
    /// lanza el siguiente (un paso de `kLadderDt` hasta t + kLadderDt, con lo pendiente: estado, viento, crecer).
    void   driveLadder(Band& B, int b, double t);
    struct LadderPending;   ///< lo que se lleva el trabajo: el estado vuelto y el viento nuevo (si los hay)
    void   ladderJob(Band& B, int b, double target, const LadderPending& pend);   ///< EN EL TRABAJO: lo único que toca el espejo y la escalera
    void   pushRates(Band& B);   ///< F4b: las tasas del nivel 0 (en el espejo) al grueso de la GPU, si son nuevas
    void   snapLadder(Band& B);                        ///< EN EL TRABAJO: la foto de lo suyo de cada nivel
    void   bakeLevels(Band& B, double t);   ///< de la foto, llevada a `t`: la cota de cada nivel en `m_lvl`
    /// La cota de los niveles de la banda b en el punto q del trozo (m, coordenadas del trozo como `off`); `footM`
    /// el tamaño de lo que se mira (0 = todo, la colisión).
    double levelsEta(int b, const glm::dvec2& q, double footM) const;
    std::vector<float> m_lvl;      ///< las cotas de los niveles de todas las bandas, seguidas (van detrás del viento)
    double m_ladderMs = 0.0;
    // El trozo en el mundo: ancla en la superficie, su marco tangente, y el giro trozo ← ancla (fijo).
    bool       m_anchored = false;
    glm::dvec3 m_anchor{ 0.0 }, m_t1{ 1, 0, 0 }, m_t2{ 0, 0, 1 }, m_center{ 0.0 };
    double     m_rotC = 1.0, m_rotS = 0.0;
    double     m_time0 = 0.0;            ///< el reloj del mundo al empezar (el mar sigue su propio reloj)
    /// EL PASADO (ver `kReplayHours`): la copia del clima para el viento de otras horas; si el mar está al día (se
    /// dibuja y se nada); la malla a la que pasa al ponerse al día; el reloj del mundo al empezar a reproducir.
    std::unique_ptr<WeatherSystem> m_wx;
    bool       m_live = false;
    bool       m_followPhysics = false;   ///< ver `setFollowPhysics`
    double     m_physicsWorldT = 0.0;     ///< ver `shownWorldTime`
    int        m_nLive = 256;
    double     m_replayWall = 0.0;   ///< segundos de juego que lleva poniéndose al día
    double     m_replaySeaT0 = -1.0; ///< hora del mar al empezar la ventana del lazo (para medir el ritmo del pasado)
    double     m_replayCutS = 0.0;   ///< pasado saltado por no caber en `kReplayWallS` (s de mar)
    int        m_replayN = kReplayN, m_replaySub = kReplaySubsteps;
    uint64_t   m_frameNo = 0;
    // La GPU.
    RHI::BufferHandle m_paramsUBO{}, m_surface{}, m_windBuf{};   ///< `m_windBuf`: hoy solo las cotas de la escalera
    static constexpr int kRing = 3;
    RHI::BufferHandle m_rb[kRing]{};
    RHI::FenceHandle  m_rbFence[kRing]{};
    int    m_rbHead = 0;
    RHI::Context* m_ctx = nullptr;
    std::vector<float> m_eta;            ///< la cota de cada banda (np² cada una), la de la última vuelta
    std::vector<float> m_q;              ///< el caudal de cada banda (np² × 2: Qx, Qy en el marco del trozo)
    double m_logT = 0.0;
    double m_relaxTau = 1.0;
    // ── EL MAR DE FONDO (Andoni 14-11: "no hay ni olas ni oleaje"): el oleaje del planeta (`PlanetSwell`) entra en
    // los modos del trozo como TASAS por ola (`SwellForcing`), y el trozo se dobla hasta que le caben sus olas.
    /// Cada cuánto (s del mar) se mira el oleaje que llega y se rehacen sus tasas; olas de pico que tienen que caber
    /// en el trozo; el trozo más grande al que se dobla por él; desde qué Hs se le hace sitio; el τ mínimo de llegada.
    static constexpr double kSwellEveryS = 2.0, kSwellHoldWaves = 6.0, kSwellMaxL = 2048.0, kSwellMinHs = 0.05,
                            kSwellTauMinS = 30.0;
    std::unique_ptr<PlanetSwell> m_swell;
    std::vector<float> m_swellE;         ///< el espectro que llega a la cámara, en el marco del TROZO
    double m_swellT = -1e300, m_now = 0.0;
    double m_swellHs = 0.0, m_swellLp = 0.0, m_swellTp = 0.0, m_swellDirDeg = 0.0;
    double m_swellTargetHs = 0.0, m_swellStateHs = 0.0;   ///< lo que cabe en el trozo y lo que el estado tiene ahí
    int    m_swellForced = 0;
    bool   m_swellKicked = false;    ///< ya se puso en el estado el mar de fondo que había llegado
    void   updateSwell(const Frame& f);
};

} // namespace Haruka::World::Water
