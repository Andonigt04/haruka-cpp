#pragma once
/**
 * @file HosOcean.h
 * @brief EL MAR ABIERTO, EN AGUA HONDA: un trozo PERIÓDICO de océano resuelto con el método espectral
 *        de orden alto (HOS, Dommermuth y Yue 1987 / West et al. 1987).
 *
 * Andoni, 2026-10-24 (eligió HOS frente a columnas de varias capas o un fondo efectivo): las columnas
 * (`WaterColumns`, no hidrostático de UNA capa) solo valen hasta kh ≈ 3. Su dispersión es
 * ω² = g·k²·h/(1 + (kh)²/4): con kh ≫ 1 todas las olas cortas acaban con ω² → 4g/h y casi sin
 * velocidad. En el mar abierto del juego (4 000 m de fondo, celdas de ≥ 4,8 m) TODAS las olas de
 * viento tienen kh de cientos: una de 50 m iría con un periodo de ~63 s en vez de 5,7 s, y el viento
 * (que empuja como (U/c)²) la hacía reventar (medido: `columns_spinup`).
 *
 * ── QUÉ RESUELVE ────────────────────────────────────────────────────────────────────────────────
 *
 * El agua como flujo POTENCIAL (sin viscosidad, sin vórtices: lo que es el mar lejos de la orilla y
 * de la rotura) con su superficie libre NO LINEAL. Solo hay que seguir dos campos en la superficie: la
 * cota η(x, y) y el potencial de velocidad φs(x, y) allí (Zakharov 1968):
 *
 *   ∂η/∂t  = −∇η·∇φs + (1 + |∇η|²)·W
 *   ∂φs/∂t = −g·η − ½|∇φs|² + ½(1 + |∇η|²)·W² − p_aire/ρ
 *
 * donde W es la velocidad vertical del agua EN la superficie. Lo difícil es W, y es lo que da el HOS:
 * el potencial se desarrolla en potencias de η alrededor de z = 0 hasta el orden M, y cada término es
 * un problema de Laplace que en Fourier es exacto (∂/∂z de un modo e^{ik·x} es |k|, o |k|·tanh(|k|h)
 * con fondo). Por eso la DISPERSIÓN ES EXACTA a cualquier kh, y la no linealidad (olas de Stokes,
 * inestabilidad de Benjamin-Feir, interacción entre olas) sale de las ecuaciones. Ninguna forma de
 * ola, ningún espectro: las olas salen del agua y del aire.
 *
 * ── LA MALLA ────────────────────────────────────────────────────────────────────────────────────
 *
 * N×N puntos sobre un cuadrado de lado L, PERIÓDICO (el trozo de océano sin bordes del arranque, A5).
 * El estado vive en Fourier (N×N modos, sin el de Nyquist). Los productos se hacen en una malla
 * RELLENADA de (M+1)/2·N (redondeado a potencia de 2): así ningún producto de hasta M+1 factores se
 * dobla sobre otro modo (sin aliasing hasta M = 3). FFT propia, radix 2, en double: sale igual en el
 * cliente y en el servidor.
 *
 * Sin GL. En el mismo espíritu que las columnas: el aire es PRESIÓN (Phillips + Jeffreys, mismas
 * constantes que `WaterColumns::setWind`).
 */
#include <atomic>
#include <complex>
#include <functional>
#include <vector>
#include <glm/glm.hpp>
#include "Haruka/Physics/Fluid/AirOnWater.h"

namespace Haruka::Physics::Fluid {

class HosOcean {
public:
    struct Params {
        int    n = 64;            ///< puntos por lado (potencia de 2)
        double length = 100.0;    ///< lado del trozo (m)
        double depth = 0.0;       ///< fondo (m); 0 = infinito (agua honda)
        int    order = 3;         ///< orden M del desarrollo (1 = lineal)
        double gravity = 9.81;
    };
    using Field = std::function<double(double x, double y)>;

    void init(const Params& p);
    /// REPARTIR ENTRE HILOS: `fn(i)` para i ∈ [0, n), en paralelo y esperando a todas. Lo pone quien
    /// tenga pool (el motor: `Core::Jobs::parallelFor`); sin él, en serie. Se reparten LÍNEAS de las
    /// FFT y filas de las ráfagas: cada una hace las mismas operaciones la calcule quien la calcule,
    /// así que el resultado es el MISMO bit a bit (el servidor lo repite con otros hilos).
    using ParallelFor = std::function<void(size_t n, const std::function<void(size_t)>& fn)>;
    void setParallel(ParallelFor pf) { m_parallel = std::move(pf); m_fN.par = &m_parallel; m_fP.par = &m_parallel; }
    /// EL ESTADO: la cota η y el potencial en la superficie φs (m²/s) en cada punto (x, y) ∈ [0, L)².
    /// Se proyectan sobre los modos que caben. W y lo demás salen de ahí.
    void setState(const Field& eta, const Field& phiS);
    /// EL AIRE: viento uniforme a 10 m (m/s, en x-y del trozo). Ráfagas de Phillips (ruido congelado
    /// que viaja a 0,8·U y se renueva cada 20·U/g, amplitud A·ρa·u*², PERIÓDICO para no tener costura)
    /// + abrigo de Jeffreys tal cual, p = s·ρa·(U − c)·|U − c|·∂η/∂ξ, modo a modo (ver `shelter`).
    void setWind(const glm::dvec2& U, double sheltering = AirOnWater::kShelter, double phillips = AirOnWater::kPhillips);

    /// GUARDAR / CARGAR el estado (malla, hora, viento, η̂ y φ̂s): el mar arrancado se hace una vez y
    /// se sirve después. Las roturas en curso no se guardan (duran segundos). Binario, en el orden de
    /// bytes de la máquina. false si no se pudo.
    bool save(const char* path) const;
    bool load(const char* path);
    glm::dvec2 wind() const { return m_U; }
    double sheltering() const { return m_shelter; }
    double phillips() const { return m_phillips; }
    bool   windOn() const { return m_windOn; }
    /// Vida de una ráfaga en U/g, y cada cuánto (en U/g) se rehacen (ver `airPressure`).
    static constexpr double kGustLife = 20.0, kGustRefresh = 0.125;
    /// DOBLA EL TROZO (mismo N, lado 2L) conservando el estado: para arrancar el mar por etapas, de
    /// olas cortas a largas a coste fijo. Devuelve la fracción de energía que se va con los modos que
    /// la malla nueva ya no resuelve.
    double doubleDomain();
    /// AFINA LA MALLA (2N, mismo lado L) conservando el estado EXACTO: para que quepa la cola corta del
    /// espectro, donde el viento mete la energía, sin rehacer el arranque.
    void refine();
    /// ENGRUESA LA MALLA (N/2, mismo lado L): se quedan los modos que caben (|i| < N/4), exactos; lo más
    /// corto se pierde. Para servir el mar arrancado más barato. Devuelve la fracción de energía perdida.
    double coarsen();
    /// ¿HAY QUE DOBLAR EL TROZO YA? La regla del arranque (`hos_spinup`, medida 24/25-10), aquí para que la usen
    /// igual el arranque, el mar vivo del juego y la reproducción de su pasado: sí cuando el pico (el modo más
    /// energético) baja a `peakModes` modos (λp ≥ N/peakModes puntos: le quedan modos más largos a los que crecer;
    /// ⚠️ con "pico ≥ L/4" a N 64 el trozo aguantaba de g·t/U 1 946 a 9 853 sin crecer, Hs −48 %) o cuando la serie
    /// deja de valer en la escala de la malla (k_máx·Hs > `khLimit`: con 2 a orden 3, medido, revienta). Y solo si
    /// hay MAR de verdad (pendiente del pico Hs·kp > 0,01): en calma el "pico" es la respuesta de las ráfagas a la
    /// escala del trozo, y doblar por ella dejaba sin malla las olas cortas que tienen que crecer.
    /// `tooFine` (opcional): si la razón es la validez. Un mar que AMAINA no dobla: sus olas largas siguen y las
    /// cortas nuevas las resuelve la escalera (`SeaLadder`), no la malla de este.
    bool needsDoubling(double peakModes, double khLimit = 2.0, bool* tooFine = nullptr) const;
    /// La misma regla sobre un estado suelto (η̂ de N×N, lado L): lo que devuelve la GPU (`GpuHosOcean::pollState`).
    static bool needsDoublingOf(const std::vector<std::complex<double>>& eh, int n, double length, double peakModes,
                                double khLimit = 2.0, bool* tooFine = nullptr);
    /// SEMEJANZA DE FROUDE, EXACTA: el mismo mar con el viento ×s. Longitudes ×s² (trozo, fondo, η),
    /// tiempos ×s (la hora), velocidades ×s (viento), φs ×s³ (= L²/T). Todo lo demás del modelo ya va en
    /// unidades de U²/g y U/g (ráfagas, sumidero, rotura), así que el mar escalado evoluciona igual que el
    /// original visto a escala. Es lo que deja arrancar el mar UNA vez y servirlo a cualquier viento.
    /// Las roturas en curso se pierden (duran segundos).
    void froudeScale(double s);
    /// Avanza `dt` segundos: RK4 con factor integrante (lo lineal exacto) en subpasos iguales.
    void step(double dt);
    /// SOLO LA PARTE LINEAL, exacta (cada modo gira a su ω), de los modos con |k| ≤ kMax; los demás se quedan como
    /// están. Para EL ESPEJO en la CPU de un mar que avanza en otro sitio (`World/Water/OpenSea`: el grueso va en la
    /// GPU y vuelve cada pocos segundos; entre vueltas, lo largo que da el marco a la escalera se lleva así). No
    /// rehace `elevation()` (lo que lee la escalera es el estado en Fourier).
    void carryLinear(double dt, double kMax = 1e300);

    /// ── EL TROZO QUE VA CON OTRA SUPERFICIE (el dominio fino, Andoni 30-10: "dos lupas") ──────────────
    /// Un trozo pequeño frente a las olas largas de otro mar, PEGADO A SU SUPERFICIE: en ese marco la gravedad que
    /// se siente es g_eff = |g − a| de la partícula de la superficie, y es NORMAL a ella (la presión no cambia a lo
    /// largo de la superficie libre: no hay fuerza tangente), así que la inclinación se va sola. Lo que queda del
    /// flujo largo, a la escala del trozo, es afín: la traslación (es el marco) y el ESTIRAMIENTO (exx, eyy en 1/s,
    /// ejes del trozo). El trozo es MATERIAL: su lado se estira con él (dLx/dt = exx·Lx; los números de onda se
    /// mueven), y su agua se aplasta o se alarga (−(exx + eyy)·η en la cinemática). Ninguna fórmula de olas: es el
    /// mismo potencial en otro marco, a primer orden en la pendiente larga. Con eso salen las olas cortas más cortas
    /// y altas en las crestas largas (Longuet-Higgins y Stewart 1960; test `hos_riding_modulation`). Sin cizalla ni
    /// giro (el trozo no se tuerce). `fn(t)` da el marco en cada hora; sin `fn`, nada (trozo fijo, g de Params).
    struct Ride { double gEff = 9.81, exx = 0.0, eyy = 0.0; };
    using RideFn = std::function<Ride(double t)>;
    void setRide(RideFn fn);
    /// EL MARCO QUE ESTE MAR DA a un trozo fino pegado a su superficie en (x, y) (m, coordenadas del trozo): lineal
    /// (a primer orden en la pendiente, como `setRide`), solo con los modos de |k| ≤ kMax (los que, frente al trozo
    /// fino, son "largos": lo uniforme a su escala). u = ∇φs (m/s), e_ij = ∂u_i/∂x_j (1/s), a_z = ∂W/∂t = −g·Kt·η̂
    /// (m/s², hacia arriba): g_eff = g + a_z. Test `hos_surface_frame`.
    /// LUPA SOBRE LUPA (`SeaLadder`): si este mar va a su vez con otra superficie (`setRide`), su marco de ahora va
    /// dentro: `g` es su g_eff (y a_z = −g_eff·Kt·η̂, su dispersión), su estiramiento se suma, y un punto en (x, y) se
    /// mueve además con él (u += e·x: sus coordenadas son materiales). Sin marco, g = la de Params y nada más.
    struct SurfaceFrame { glm::dvec2 u{ 0.0 }; double exx = 0.0, eyy = 0.0, exy = 0.0, az = 0.0, g = 9.81; };
    SurfaceFrame frameAt(double x, double y, double kMax) const;
    double lengthX() const { return m_p.length * std::exp(m_lnSx); }
    double lengthY() const { return m_p.length * std::exp(m_lnSy); }

    /// ── F3: LA BANDA QUE MANDA OTRO (el dominio fino, `FineSea::exchange`) ─────────────────────────────
    /// En |k| ∈ [kLo, kHi] este mar NO pone sus fuentes (ni el aire ni la rotura: la malla no resuelve ahí ni la forma
    /// de la ola ni lo que la frena) y recibe las de fuera: tasas de energía por OLA (1/s), `rateA[c]` la que va hacia
    /// +k del modo c (índices de la FFT del estado, como `spectrum`) y `rateB[c]` la que va hacia −k. Cada ola de un
    /// modo es A = ½(η̂ + i·ω/g·φ̂) / B = ½(η̂ − i·ω/g·φ̂) (como en el abrigo de Jeffreys): dA/dt += ½·γA·A.
    /// kHi ≤ kLo = sin banda (lo de siempre, bit a bit). Tasas vacías = ninguna.
    void setForeignBand(double kLo, double kHi);
    void setBandRates(std::vector<double> rateA, std::vector<double> rateB);
    void foreignBand(double& kLo, double& kHi) const { kLo = m_fLo; kHi = m_fHi; }
    /// Sube cada vez que cambian las tasas (quien las copie a otro sitio sabe si hay nuevas).
    uint64_t bandRatesVersion() const { return m_rateVer; }
    const std::vector<double>& bandRatesA() const { return m_rateA; }
    const std::vector<double>& bandRatesB() const { return m_rateB; }
    /// Lo que meten y quitan las FUENTES PROPIAS de este mar (aire + rotura, sin lo no lineal ni lo lineal) en el
    /// estado de ahora, en Fourier del estado: ∂η̂/∂t y ∂φ̂s/∂t. Para medir (el fino se lo da al grueso).
    void sourceTendency(std::vector<std::complex<double>>& deh, std::vector<std::complex<double>>& dph);
    /// Lo NO LINEAL solo (Zakharov/HOS menos la parte lineal; sin aire, rotura, marco ni tasas) de un estado
    /// cualquiera (`eh`, `ph` en Fourier del estado), con los k de ahora. Para medir la cascada entre escalas.
    void nonlinearTendency(const std::vector<std::complex<double>>& eh, const std::vector<std::complex<double>>& ph,
                           std::vector<std::complex<double>>& deh, std::vector<std::complex<double>>& dph);
    /// |k| del modo c del estado (con el estiramiento de ahora).
    double modeK(size_t c) const { return m_kN[c]; }
    /// kx y ky del modo c del estado (con el estiramiento de ahora): hacia dónde va su ola A (la B, al revés).
    double modeKx(size_t c) const { return m_kxN[c]; }
    double modeKy(size_t c) const { return m_kyN[c]; }
    /// ω y Kt (= ∂/∂z) de la parte lineal del modo c (para llevar el estado a otra hora fuera, como `carryLinear`).
    double modeOmega(size_t c) const { return m_om[c]; }
    double modeKt(size_t c) const { return m_kt[c]; }

    double time() const { return m_time; }
    int    n() const { return m_p.n; }
    double length() const { return m_p.length; }
    int    lastSubsteps() const { return m_lastSub; }
    /// La cota en los N×N puntos (fila mayor, x más rápido), al día tras cada `step`.
    const std::vector<double>& elevation() const { return m_eta; }
    /// Cota en (x, y) (periódica, interpolación bilineal entre puntos).
    double surfaceAt(double x, double y) const;
    /// Energía por unidad de área y de densidad (m³/s²): potencial ½·g·⟨η²⟩ + cinética ½·⟨φs·W⟩.
    double energy();
    /// Altura significativa 4·σ(η) (m).
    double significantHeight() const;
    /// Densidad espectral de η por modo (|η̂|², fila mayor como los modos de la FFT: índice i ↔
    /// k = 2π·(i < N/2 ? i : i − N)/L).
    std::vector<double> spectrum() const;
    /// El coeficiente de Fourier de η del modo (i, j) (índices de la FFT, como en `spectrum`).
    std::complex<double> etaMode(int i, int j) const { return m_eh[(size_t)j * m_p.n + i]; }
    /// EL ESTADO EN FOURIER tal cual (η̂ y φ̂s, N×N, fila mayor como `spectrum`), para quien lo avance
    /// en otro sitio (`Renderer/GpuHosOcean`) o lo cargue de vuelta (`setSpectralState`, con la hora).
    const std::vector<std::complex<double>>& etaHat() const { return m_eh; }
    const std::vector<std::complex<double>>& phiHat() const { return m_ph; }
    /// `refresh` false: sin rehacer `elevation()` (una FFT inversa; el espejo de `OpenSea` no la lee).
    void setSpectralState(const std::vector<std::complex<double>>& eh, const std::vector<std::complex<double>>& ph, double time,
                          bool refresh = true);
    const Params& params() const { return m_p; }
    /// La ω más alta de los modos del estado (la que pone el subpaso: ω·h ≤ 2).
    double maxOmega() const;
    bool tailSinkOn() const { return m_filterOn; }
    double tailSinkRate() const { return m_sinkMul; }

    static constexpr double kRhoAir = 1.225, kRhoWater = 1000.0;
    /// LA ROTURA en agua honda (ver `detectBreaking`): umbral de Barthelemy et al. (2018), velocidad
    /// del agua en la cresta / velocidad de la cresta. Encendida por defecto; apagarla = contraprueba.
    static constexpr double kBreakB = 0.85;
    /// Y el respaldo de Tian, Perlin y Choi (2012): pendiente local a partir de la cual rompe siempre.
    static constexpr double kBreakSlope = 0.95;
    void setBreaking(bool on) { m_breakOn = on; if (!on) { m_breakers.clear(); m_nuCount = (size_t)-1; } }
    bool breakingOn() const { return m_breakOn; }
    /// LO QUE NO CABE NO SE PONE: el aire solo empuja olas con al menos estos puntos por onda (las más
    /// cortas no las resuelve la malla: ni su forma ni lo que las frena). El viento alimenta más deprisa
    /// a las olas más cortas (γ ∝ ω·((U − c)/c)²) y la de 2 puntos reventaba (medido, `hos_spinup`).
    static constexpr double kWindPointsPerWave = 8.0;
    double windKMax() const { return 2.0 * 3.141592653589793 / (m_windPoints * m_p.length / m_p.n); }
    void setWindPointsPerWave(double points) { m_windPoints = points; }   ///< solo CPU, para experimentos (`SPINUP_WIND_POINTS`)
    /// El sumidero de la cola (ver `tailSink`). Encendido por defecto.
    void setTailSink(bool on) { m_filterOn = on; }
    /// LA TASA DEL SUMIDERO DE LA COLA, en veces la de Hou y Li tal cual (σ elevado a ω_máx·h). 10 por
    /// defecto (2026-10-25, medido): con 1 la malla fina (8 cm, crestas de 15 cm: k_máx·η ≈ 6, donde la
    /// serie de orden 3 diverge) REVENTABA — desde el estado de g·t/U 575 del arranque con caos: ×0
    /// revienta en 3 s, ×1 en 24 s, ×10 y ×100 aguantan 60 s con la MISMA física (Hs 0,1277 / 0,1279,
    /// energía +11,1 / +11,5 %). Con ×10 solo nota algo lo de menos de ~3 celdas (κ > 0,6): muy por
    /// debajo del corte del viento (8 celdas, κ 0,25). `hos_breaking_diag` con `HOS_DIAG_SINK=x` lo mide.
    static constexpr double kTailSinkRate = 10.0;
    void setTailSinkRate(double mul) { m_sinkMul = mul; }
    /// ── LA DISIPACIÓN POR SATURACIÓN (Andoni 31-10: "lo más versátil sin dejarse los dientes en rendimiento") ────────
    /// La rotura de arriba necesita RESOLVER la cresta (pendiente 0,95, u/c 0,85): en una malla de pocas celdas no se
    /// llega nunca (medido: los niveles de la escalera, 0 roturas en 280 s) y lo corto satura de más (B ≈ 0,017 frente a
    /// ~0,008). Esta es la de los modelos espectrales (Ardhuin et al. 2010, ST4 de WAVEWATCH III), medida en el mar y
    /// que no pide crestas: por ola, Γ = C·ω·(max(B − B_r, 0)/B_r)² (energía, 1/s), con la SATURACIÓN local
    /// B(k, θ) = ∫ k³·F(k, θ')·cos²(θ − θ') dθ' en ±80°. Por debajo del umbral, nada. Se calcula en Fourier en cada
    /// subpaso por intervalos (|k| × dirección), O(N²): nada al lado de las FFT. APAGADA por defecto (el mar grueso y
    /// su espejo en la GPU, igual que siempre); la encienden los niveles de `SeaLadder`. En la banda ajena no (la lleva
    /// su dueño); `sourceTendency` la cuenta.
    static constexpr double kSatR = 1.25;   ///< razón de los intervalos de |k| de la saturación
    static constexpr double kSatBr = 9.0e-4, kSatC = 2.2e-4, kSatHalfAngle = 80.0 * 3.141592653589793 / 180.0;
    void setSaturationSink(bool on) { m_satOn = on; }
    bool saturationSinkOn() const { return m_satOn; }
    /// B/B_r más alto del último subpaso (para medir).
    double lastSaturationRatio() const { return m_satMax; }
    int  activeBreakers() const { return (int)m_breakers.size(); }
    /// Para diagnosticar las roturas en curso: la vida que le queda a la más larga (s), su largo mayor
    /// (m) y la fracción del trozo con viscosidad de rotura.
    /// `maxNu` la viscosidad de rotura más alta (m²/s) y `diffNumber` = 2·ν·k²·h con el k más alto que se
    /// guarda y el último subpaso: la viscosidad va EXPLÍCITA en el RK4, que pide ≲ 2,8.
    struct BreakerStats { int active = 0; double maxLifeS = 0.0, maxLenM = 0.0, viscousFraction = 0.0, maxNu = 0.0, diffNumber = 0.0; };
    BreakerStats breakerStats() const;
    long breakingEvents() const { return m_breakTotal; }
    /// Qué criterio puso cada rotura (para medir), y usar cada uno por separado (contrapruebas).
    long breakingByKinematic() const { return m_breakB; }
    long breakingBySlope() const { return m_breakS; }
    void setBreakingCriteria(bool kinematic, bool slope) { m_useB = kinematic; m_useS = slope; }

    /// FFT 2D cuadrada, radix 2, en el sitio. Directa normalizada (÷n²): los coeficientes no dependen
    /// de la malla en la que se evalúan (la rellenada o la del estado). `inverse` de unos coeficientes en una malla
    /// más grande (rellenos de ceros) = el mismo campo interpolado exacto (`OpenSea` dibuja así la escalera).
    struct Fft2 {
        using cplx = std::complex<double>;
        int n = 0, logn = 0;
        std::vector<cplx> tw, twi;   ///< e^{∓2πi·k/n}, k < n/2 (directa, inversa)
        std::vector<cplx> st, sti;   ///< los de cada etapa seguidos (directa, inversa)
        std::vector<int> rev;
        const ParallelFor* par = nullptr;   ///< el reparto (de `HosOcean::setParallel`), o en serie
        void init(int n);
        void forward(std::vector<cplx>& a);
        void inverse(std::vector<cplx>& a);
        /// LO MISMO SOLO DONDE HAY ALGO (el espectro de una malla rellenada: modos |índice| < `kmax` en cada eje).
        /// `inverseBand`: la entrada es cero fuera, así que las filas de fuera no se transforman. `forwardBand`: solo
        /// se quieren las columnas de dentro (fuera queda basura: quien llama la trunca).
        void inverseBand(std::vector<cplx>& a, int kmax);
        void forwardBand(std::vector<cplx>& a, int kmax);
        /// Las columnas [c0, c1), fila contra fila; `permuted`: las filas ya vienen en orden de bits invertido.
        void cols(cplx* a, int c0, int c1, bool inverse, bool permuted = false) const;
        void colsBand(cplx* a, int kmax, bool inverse, bool permuted = false) const;   ///< las de índice |l| < kmax
        void transposeRev(std::vector<cplx>& a) const;   ///< trasponer + orden de bits invertido de las filas, en una pasada
        mutable std::vector<cplx> scratch;               ///< el borrador de `transposeRev` (se cambia por la entrada)
        /// ¿Repartir los pases? Solo con n ≥ 512 (medido, `hos_cost_small`: a 256 un pase dura menos de lo que tardan
        /// en despertar los ayudantes y repartida iba más lenta que en serie). El resultado es el mismo.
        static constexpr int kMinParN = 512;
        bool parallel() const { return par && *par && n >= kMinParN; }
    };

private:
    using cplx = std::complex<double>;
    Params m_p;
    int    m_np = 0;                      ///< lado de la malla rellenada
    ParallelFor m_parallel;
    Fft2   m_fN, m_fP;
    /// `fn(fila)` para cada una de `rows` filas, a trozos y repartido si hay pool.
    void forRows(int rows, const std::function<void(int)>& fn) const;
    std::vector<cplx>   m_eh, m_ph;       ///< el estado: η̂, φ̂s (N×N)
    std::vector<double> m_eta;            ///< η en los N×N puntos (para quien la lea)
    std::vector<double> m_kx, m_ky, m_kk; ///< por modo de la malla rellenada: kx, ky, |k|
    std::vector<char>   m_keep;           ///< por modo rellenado: ¿es de los N×N del estado?
    double m_time = 0.0;
    int    m_lastSub = 0;
    double m_lastH = 0.0;                 ///< el último subpaso (s)
    // Lo que se guarda entre subpasos (los mismos números, hechos una vez; ver `propagate`, `maxOmega`, `step`).
    struct PropCache { double tau = -1.0; uint64_t ver = 0; std::vector<double> cs, a, b; };
    mutable PropCache m_prop[2];
    mutable int m_propNext = 0;
    uint64_t m_omVer = 1;                 ///< sube cuando cambian las ω (`linearOp`)
    mutable double m_maxOmCache = -1.0;
    /// La saturación (`saturationRates`): los intervalos de cada modo (mientras no cambien los k) y sus borradores.
    struct SatScratch {
        static constexpr int kDirs = 36;
        uint64_t ver = 0;
        int nr = 0;
        double kMin = 0.0, lr = 0.0;
        std::vector<int> binA, binB, rTab;   ///< rTab: el anillo de cada (|i|, |j|)
        std::vector<double> ux, uy;          ///< las direcciones de los bordes de 10° (36 + 1)
        std::vector<double> edge;            ///< los bordes de los anillos, kMin·kRʳ
        int axisA[4] = {}, axisB[4] = {};    ///< los intervalos de los ejes (ky > 0, ky < 0 con kx = 0; kx > 0, kx < 0)
        int fallbacks = 0;                   ///< modos cuyo intervalo se decidió con atan2 (pegados a un borde)
        std::vector<double> cw, V, rate, fac, gA, gB;
    } m_sat;
    void saturationBins();
public:
    /// Con `HOS_SAT_VERIFY`: cuántos intervalos de la saturación salieron distintos de los de atan2 (debe ser 0).
    static std::atomic<long> s_satVerifyBad;
    /// Modos de la última `saturationRates` cuyo intervalo o anillo se decidió con atan2/log (pegados a un borde).
    int saturationFallbacks() const { return m_sat.fallbacks; }
private:
    struct RkScratch { std::vector<cplx> e1, p1, e2, p2, e3, p3, e4, p4, et, pt, ea, pa, e3p, p3p, eF, pF; } m_rk;
    RideFn m_ride;                        ///< ver `setRide`
    double m_lnSx = 0.0, m_lnSy = 0.0;    ///< ln del estiramiento del trozo (Lx = L·e^lnSx)
    void   rebuildWavenumbers();          ///< los k (rellenada y estado) con Lx, Ly de ahora
    // El aire.
    glm::dvec2 m_U{ 0.0 };
    double m_shelter = AirOnWater::kShelter, m_phillips = AirOnWater::kPhillips;
    double m_windPoints = kWindPointsPerWave;
    bool   m_windOn = false;
    std::vector<double> m_gust;           ///< presión de las ráfagas (p/ρw), malla rellenada
    double m_gustT = -1e300;              ///< hora de las ráfagas de ahora
    void   refreshGusts(double t);

    // F3: la banda ajena y sus tasas (ver `setForeignBand`).
    double m_fLo = 0.0, m_fHi = 0.0;
    std::vector<double> m_rateA, m_rateB;
    uint64_t m_rateVer = 0;
    bool foreign(double k) const { return m_fHi > m_fLo && k >= m_fLo && k <= m_fHi; }
    // Scratch del lado derecho (malla rellenada).
    std::vector<cplx>   m_buf, m_buf2, m_buf3;
    std::vector<double> m_e, m_ex, m_ey, m_fx, m_fy, m_W, m_acc, m_d, m_air, m_epow[5];
    std::vector<double> m_Wn[5], m_Wlo, m_W2, m_W2lo;   ///< W por órdenes y las sumas truncadas
    std::vector<double> m_negK2;               ///< −|k|² por modo de la rellenada (el laplaciano de la rotura)
    std::vector<uint32_t> m_negIdx;            ///< el índice de −k de cada modo de la rellenada (`toSpecP2`)
    std::vector<int32_t> m_padIdx;             ///< de cada modo del estado, su índice en la rellenada (−1: Nyquist)
    std::vector<double> m_d2, m_acc2;          ///< la pareja de m_d y m_acc (φs junto a η)
    std::vector<cplx>   m_bufB;                ///< el espectro de φs junto al de η (m_buf2)
    std::vector<std::vector<double>> m_D;      ///< ∂^{k+1}φ^(m)/∂z^{k+1} en puntos, m+k ≤ M (ver `rhs`)
    size_t dIdx(int m, int k) const { return (size_t)((m - 1) * (2 * m_p.order - m + 2) / 2 + k); }
    std::vector<std::vector<cplx>> m_phiM;   ///< φ^(m) en Fourier (malla rellenada), m = 1..M

    int  idxP(int i) const;                   ///< modo del estado (índice N) → índice en la rellenada
    /// Del espectro rellenado `s` a puntos, multiplicado modo a modo por `mult(k)`.
    template <class Mult> void toPhys(const std::vector<cplx>& s, Mult mult, std::vector<double>& out);
    /// DOS CAMPOS REALES EN UNA FFT (A + i·B: los dos espectros son hermíticos), como la GPU.
    /// El multiplicador modo a modo de `toPhys2`: real (`v[c]`, o 1 sin tabla) o imaginario puro (i·v[c]). Todos los del
    /// lado derecho son así (∂z, −k², i·kx, i·ky): con aritmética real, sin el producto complejo (ni su NaN).
    struct Mul { const double* v = nullptr; bool imag = false; };
    void toPhys2(const std::vector<cplx>& sA, Mul ma, std::vector<double>& outA,
                 const std::vector<cplx>& sB, Mul mb, std::vector<double>& outB);
    void toSpecP2(const std::vector<double>& physA, std::vector<cplx>& outA,
                  const std::vector<double>& physB, std::vector<cplx>& outB);
    void toSpecP(const std::vector<double>& phys, std::vector<cplx>& out);   ///< puntos → espectro rellenado, truncado a los N×N
    void pad(const std::vector<cplx>& sN, std::vector<cplx>& sP) const;
    void unpad(const std::vector<cplx>& sP, std::vector<cplx>& sN) const;
    double dzMult(double k, int n) const;    ///< ∂ⁿ/∂zⁿ en z = 0 de un modo de número |k|
    void rhs(const std::vector<cplx>& eh, const std::vector<cplx>& ph, double t,
             std::vector<cplx>& deh, std::vector<cplx>& dph);
    void airPressure(double t);              ///< m_air = p/ρw en la malla rellenada (usa m_ex, m_ey)
    void refreshEta();
    /// Rehace la malla con `q` llevando el modo de índice i al kMul·i (quita lo que no cabe). Devuelve
    /// la fracción de energía perdida.
    double remesh(const Params& q, int kMul);
    std::vector<double> m_kt, m_om;           ///< por modo del estado: Kt (= ∂/∂z) y ω de la parte lineal
    std::vector<double> m_kN, m_ux, m_uy, m_kxN, m_kyN;   ///< por modo del estado: |k|, k̂ y k
    void shelter(const std::vector<cplx>& eh, const std::vector<cplx>& ph, std::vector<cplx>& dph) const;
    struct Breaker { double x, y, dx, dy, len, halfW, nu, tEnd; };
    std::vector<Breaker> m_breakers;
    std::vector<double>  m_nu;                ///< ν de la rotura en la malla rellenada
    size_t m_nuCount = 0;
    long   m_breakTotal = 0, m_breakB = 0, m_breakS = 0;
    bool   m_useB = true, m_useS = true;
    bool   m_breakOn = true;
    void detectBreaking(double t);
    std::vector<double> m_sink;               ///< ln σ del sumidero de la cola, por modo
    std::vector<std::vector<double>> m_dz;    ///< ∂ⁿ/∂zⁿ por modo rellenado, n = 0..M+1
    bool   m_filterOn = true;
    double m_sinkMul = kTailSinkRate;
    void tailSink(double h);
    bool   m_satOn = false;
    double m_satMax = 0.0;
    /// Γ (energía, 1/s) de la ola A (hacia +k) y B (hacia −k) de cada modo del estado, del estado de ahora.
    void saturationRates(std::vector<double>& gA, std::vector<double>& gB);
    void saturationSink(double h);
    void linearOp(int n);
    void propagate(double tau, std::vector<cplx>& e, std::vector<cplx>& p) const;   ///< la parte lineal, exacta
    void nonlinear(const std::vector<cplx>& eh, const std::vector<cplx>& ph, double t,
                   std::vector<cplx>& de, std::vector<cplx>& dp);                    ///< rhs − parte lineal
};

} // namespace Haruka::Physics::Fluid
