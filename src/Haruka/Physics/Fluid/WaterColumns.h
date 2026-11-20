#pragma once
/**
 * @file WaterColumns.h
 * @brief EL AGUA DEL PLANETA ENTERO EN COLUMNAS: dónde hay agua, cuánta y cómo corre, a cualquier
 *        distancia. Es el nivel GRUESO del único líquido (cerca lo sigue `ApicFluid` en 3D).
 *
 * Andoni, 2026-10-23: "el agua se tiene que ver desde cualquier distancia" y "siendo todo dinámico,
 * el agua se adapta al terreno con físicas y si cavas se adapta como haría el agua". Hasta ahora
 * DÓNDE hay agua salía de un relleno de cuencas hecho UNA vez al crear el mundo (`WaterFill.h`): el
 * mar no entraba en lo que cavabas y un lago no se vaciaba por la brecha. Aquí ese relleno pasa a ser
 * solo el estado INICIAL; lo demás lo decide la física.
 *
 * ── QUÉ SIMULA ──────────────────────────────────────────────────────────────────────────────────
 *
 * Agua PROMEDIADA EN LA VERTICAL (aguas someras): cada celda guarda su calado `h` sobre el lecho, y
 * cada par de celdas vecinas está unido por una TUBERÍA con su caudal `q` (m³/s). El caudal se acelera
 * con la diferencia de cota del agua y con el calado de la cara (`g·h·ancho·ΔH/distancia`), así que
 * la ola de gravedad va a √(g·h) como en el agua de verdad: rápida en el océano, lenta en un charco.
 * La fricción del lecho es la de Manning.
 *
 * ── LAS OLAS SALEN DE AQUÍ, NO SE ESCRIBEN ──────────────────────────────────────────────────────
 *
 * Andoni, 2026-10-23: *"que olas ... se puedan formar sin problemas sin que esté hardcodeado qué es
 * una ola"*. Aguas someras puras propagan bien lo largo (marea, tsunami, seiches) pero NO dispersan: en
 * agua honda una ola de λ = 2π·h/3 iría un 73 % más rápida que en el agua de verdad. Así que cada
 * columna lleva también PRESIÓN NO HIDROSTÁTICA en el fondo (`q`) y VELOCIDAD VERTICAL media (`W`), y
 * cada subpaso exige que la columna sea incompresible (D·∇·U + 2W − 2·U·∇B = 0) resolviendo `q`:
 * el modelo de una capa de Yamazaki, Kowalik y Cheung (2009), el de NEOWAVE/SWASH. La dispersión, el
 * asomeramiento y la refracción salen de ahí; no hay una sola fórmula de ola. Solo donde importa: en
 * celdas mucho más anchas que hondas la corrección es < 1 % y no se calcula (`kNhDepthPerCell`).
 *
 * ── LA RETÍCULA ─────────────────────────────────────────────────────────────────────────────────
 *
 * La MISMA esfera de cubo que el terreno (`cubeFaceToDir`), en TESELAS de `kTile`² celdas. Una tesela
 * de nivel L cubre 1/2^L de su cara por lado. Cada punto del planeta lo cubre UNA tesela (las hojas de
 * un árbol cuaternario por cara); vecinas pueden ser de niveles distintos. Qué nivel toca en cada
 * sitio lo decide quien lo use por píxeles y ms (`lod-by-effort`), no un radio.
 *
 * ── POR QUÉ CONSERVA EXACTAMENTE ────────────────────────────────────────────────────────────────
 *
 * Cada tubería se guarda UNA vez (no una por lado), con caudal con signo, y lo que sale de una celda
 * es exactamente lo que entra en la otra. Las tuberías entre teselas —de la misma cara, de otra cara
 * o de otro nivel— son tuberías como las demás: la cara fina es la que las pone, una por cada borde
 * fino, así que una celda gruesa recibe la suma de las finas que la tocan. Ninguna celda entrega más
 * agua de la que tiene: si lo que pide salir supera lo que hay, se escalan sus tuberías de salida.
 *
 * Sin GL y en double donde importa: lo usa también el servidor.
 */
#include <cstdint>
#include <limits>
#include <functional>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>
#include "Haruka/Physics/Fluid/AirOnWater.h"
#include "Haruka/Core/StaggeredAllocator.h"

namespace Haruka::Physics::Fluid {

class WaterColumns {
public:
    static constexpr int kTile = 32;              ///< celdas por lado de una tesela
    /// Escala de velocidad SUB-CELDA a la que se evalúa Manning como mínimo (m/s): la media de una
    /// celda no ve los remolinos que disipan (mismo criterio y valor que `ShallowWaterSim`).
    /// ⚠️ Solo en las CORRIENTES: Manning es una ley de flujo estacionario. Una ola va y viene (su
    /// velocidad media es ~0) y con ese suelo perdía más energía de la que le da el viento. El suelo se
    /// aplica en proporción a la velocidad MEDIA de la celda (`kCurrentT`): entero desde `kCurrentU`.
    static constexpr float kTurbU0 = 2.0f;
    static constexpr double kCurrentT = 120.0;       ///< ventana de la velocidad media (s): más larga que cualquier ola
    static constexpr double kCurrentU = 0.05;        ///< velocidad media (m/s) a partir de la cual es corriente del todo
    static constexpr double kCurrentSampleS = 1.0;   ///< cada cuánto se muestrea la media (s)
    /// Calado por debajo del cual una celda cuenta como SECA para las consultas (m).
    static constexpr double kDryM = 1e-3;

    /// Teselas: (cara 0..5, nivel, x, y), con x,y ∈ [0, 2^nivel).
    struct TileKey {
        uint8_t face = 0, level = 0;
        uint32_t x = 0, y = 0;
        uint64_t packed() const { return (uint64_t)face << 61 | (uint64_t)level << 56 | (uint64_t)x << 28 | y; }
        bool operator==(const TileKey& o) const { return packed() == o.packed(); }
    };

    /// LECHO: cota del suelo (m sobre el radio de referencia) en la dirección `dir`, muestreado con el
    /// detalle de una celda de `cellM` metros. La MISMA función con la que se construye el suelo que se
    /// pisa y el que se dibuja.
    using BedFn = std::function<double(const glm::dvec3& dir, double cellM)>;
    /// AGUA INICIAL: cota de la lámina en reposo (m sobre el radio), o NaN donde está seco. Es lo que
    /// el mundo trae al crearse (mar + relleno de cuencas); a partir de ahí manda la física.
    using LevelFn = std::function<double(const glm::dvec3& dir)>;

    void init(double radiusM, BedFn bed, LevelFn initialLevel, double gravity = 9.81);

    /// REPARTIR EL PASO ENTRE HILOS: `fn(i)` para i ∈ [0, n), en paralelo y esperando a que acaben
    /// todas. Lo pone quien tenga un pool (el motor: `Core::Jobs::parallelFor`); sin él, en serie. El
    /// resultado es el MISMO bit a bit: cada tesela solo escribe lo suyo, las tuberías de borde van en
    /// serie y el máximo del CFL no depende del orden.
    using ParallelFor = std::function<void(size_t n, const std::function<void(size_t)>& fn)>;
    void setParallel(ParallelFor pf) { m_parallel = std::move(pf); }
    /// El solve no hidrostático se reparte solo desde estas incógnitas (ver `forNhChunks`); 0 = siempre
    /// (los tests, para comprobar que repartido == serie).
    static constexpr size_t kNhParallelMinDefault = (size_t)1 << 18;
    void setNhParallelMin(size_t n) { m_nhParallelMin = n; }

    /// La presión NO HIDROSTÁTICA (ver arriba). Por defecto encendida; apagarla deja aguas someras
    /// puras (la contraprueba de `columns_dispersion`).
    void setNonHydrostatic(bool on) { m_nonHydro = on; }
    /// La tolerancia del solve no hidrostático, relativa a |b| (1e-4: medido, la dispersión sale igual que con 1e-9).
    /// La CPU (Jacobi) y la GPU (Gauss-Seidel por tesela) paran en sitios distintos dentro de ella: para compararlas
    /// a fondo (tests), apretarla.
    void setNhTolerance(double rel) { m_nhTol = rel; }
    /// EL PESO IMPLÍCITO θ de la presión no hidrostática (θ-esquema): la corrección usa θ·(la de ahora) + (1−θ)·(la del
    /// subpaso anterior). θ = 1 (Euler implícito, lo que había hasta el 14-11) DISIPA las olas: ~(ω·dt)²·(su parte no
    /// hidrostática) de energía por paso — medido en el juego, ~90 % del oleaje entre 17 m de fondo y la orilla (flujo de
    /// energía del transecto) y ~80 % en `ColumnsFineCoast`. θ = ½ (Crank–Nicolson) no disipa; un poco más, por
    /// estabilidad en los frentes. Ver `kNhTheta`.
    void setNhTheta(double th) { m_nhTheta = th < 0.5 ? 0.5 : th > 1.0 ? 1.0 : th; }
    static constexpr double kNhTheta = 1.0;   // 15-11: 0,55 no aportaba (subpasos CFL cortos) y a 40 periodos hacía crecer/decaer la onda del estanque
    /// LA DISPERSIÓN DE PADÉ [2,2] (15-11). La de una capa a secas, ω² = g·h·k²/(1 + (kh)²/4), tiene la velocidad de
    /// FASE bien hasta kh ≈ 3 pero la de GRUPO mal: a kh 2,85 va a 3,25 m/s y Airy a 5,44 (−40 %; −64 % a kh 4). La
    /// energía va a la velocidad de grupo, así que una ola que el mar abierto entrega a kh 2-3 entra con el 60 % del flujo
    /// y al llegar a lo somero (donde la cg del modelo ya es la buena) sale con ~0,7 de la altura: medido en
    /// `ColumnsFineCoast` (fondo llano 30 m + playa) y en un modelo 1D aparte con la misma discretización, que converge
    /// (dx 4,3 → 0,5 m: igual) — es el modelo, no la malla, ni la relajación, ni el rozamiento. Con
    ///   ω² = g·h·k²·(1 + b·(kh)²)/(1 + c·(kh)²),  b = kNhPadeB, c = kNhPadeC (ajustados a fase Y grupo hasta kh 4:
    ///   error ≤ 2 % en c y ≤ 3,7 % en cg),
    /// c sale de la ecuación vertical (∂W/∂t = κ·q/h, κ = 1/(4c)) y b de un término explícito en el momento,
    /// g·b·∇(h·∇·(h∇η)) — ESA forma con fondo variable (las otras dos probadas no conservan el flujo en la pendiente).
    /// En el 1D: la ola de kh 2,85 que subía a 10 m con 0,49 m de 0,71 (Airy 0,66) llega con 0,63; estable a dx 0,5 m.
    static constexpr double kNhPadeB = 0.034, kNhPadeC = 0.318;
    /// b y κ = 1/(4c) en uso: los de arriba, o la de una capa a secas (b 0, c ¼) con `HARUKA_NH_PADE=0` (para medir).
    static double nhPadeB();
    static double nhKappa();
    /// `kNhTheta`, o `HARUKA_NH_THETA` si está (medir: 1 = el de antes).
    static double defaultNhTheta();
    /// EL SISTEMA NO HIDROSTÁTICO de un subpaso, para resolverlo FUERA (la GPU): A·x = rhs con A = diag +
    /// las entradas CSR (fila i: `rowCol`/`rowV` en [rowOff[i], rowOff[i+1])), `x` de partida (la del
    /// subpaso anterior) y de salida, hasta |r| ≤ `tol`. Todo en double y en el orden de la CPU.
    struct NhSystem {
        int n = 0, nnz = 0;
        const int* rowOff = nullptr; const int* rowCol = nullptr; const double* rowV = nullptr;
        const double* diag = nullptr; const double* rhs = nullptr;
        double* x = nullptr;
        double tol = 0.0;
    };
    /// Devuelve las vueltas que dio (y en `residual` |r| final), o −1 si no pudo: entonces la CPU.
    using NhSolver = std::function<int(const NhSystem&, double* residual)>;
    /// Quién resuelve el sistema no hidrostático (nullptr = la CPU, BiCGSTAB con Jacobi). La CPU sigue
    /// siendo la referencia (servidor, tests); fuera puede no ser bit a bit igual, solo dentro de `tol`.
    void setNhSolver(NhSolver s) { m_nhSolver = std::move(s); }
    /// UN PASO HECHO FUERA (la GPU, fase 2): lo que se calcula en este paso, en crudo. Las celdas van por
    /// HUECO de tesela (celda c = hueco·kTile² + i) y, para quien las compacte, cada tesela que se calcula
    /// tiene su hueco de SCRATCH (`scr`, −1 si no): las despiertas y las dormidas que tocan su borde. Las
    /// tuberías interiores van por hueco de tesela × kLinksIn (orden: las x, j·(kTile−1)+i; luego las y,
    /// kLinksX + j·kTile + i). Las de borde activas se copian con su caudal, que vuelve en `border[j].q`.
    struct ExternalStepView {
        double g = 9.81, dryM = 1e-3;
        double seaLevel = 0.0, breakEtaH = 0.0;   ///< la rotura por la cresta (`kBreakEtaH`; 0 = no)
        glm::dvec3 rot2{ 0.0 };                 ///< 2·Ω del marco (Coriolis, ver `setFrameRotation`)
        int tileSlots = 0, scrSlots = 0;
        const int* scr = nullptr;
        /// Sube con cualquier cambio de teselas (nuevas, quitadas, partidas, unidas) o de lecho: si no ha cambiado
        /// (y el reparto de huecos tampoco), la geometría de lo de fuera sigue valiendo.
        uint64_t geoEpoch = 0;
        /// Pasos que ha dado la CPU (los que la GPU no pudo): si sube, lo que la GPU lleva por su cuenta (el estado
        /// no hidrostático) ya no es el de la CPU y se vuelve a subir entero.
        uint64_t cpuSteps = 0;
        /// Por tesela, qué de lo que la CPU calcula para el paso ha cambiado desde el último lanzamiento (bits
        /// `kExtWind`, `kExtGust`, `kExtFloor`, `kExtNh`): quien lanza sube solo eso y lo pone a 0 al lanzar.
        uint8_t* extDirty = nullptr;
        double* h = nullptr;
        const double* bed = nullptr; const double* area = nullptr; const double* invA = nullptr;
        const float* manning = nullptr; const float* uFloor = nullptr;
        const int* awake = nullptr; int nAwake = 0;     ///< huecos de tesela despiertos
        double* iq = nullptr;
        const float* iw = nullptr; const float* iwd = nullptr; const float* iinvW = nullptr; const float* iinvD = nullptr;
        const glm::vec3* in = nullptr; const float* ihalfD = nullptr;   ///< dirección y media distancia de cada interior
        /// Las de borde: con su dirección (a → b) y el brazo de Perot de cada lado (`perotArm`).
        struct BorderLink { int a, b, sa, sb; float wOverD, width, invW, invD; double q; glm::vec3 n; float armA, armB; };
        std::vector<BorderLink> border;
        // ── M2: advección y aire ──
        bool advect = false, wind = false;
        double jeffreys = 0.0;                  ///< s·ρa/(ρw·g): el abrigo en m de agua por (m/s)·pendiente
        const char* tileAdv = nullptr;          ///< por hueco de tesela: ¿lleva advección este paso?
        std::vector<char> tileWindy;            ///< por hueco de tesela: ¿le sopla encima?
        /// Por celda de SCRATCH (hueco de scratch·kTile² + i): viento, arrastre τ/ρw y ráfagas (m de agua).
        const glm::vec3* windS = nullptr; const glm::vec3* tauS = nullptr; const float* gustS = nullptr;
        // ── M3: la presión no hidrostática (ver `nhProject`) ──
        bool nonHydro = false, breakOn = true;
        double time = 0.0;                      ///< la hora al empezar el paso (la del frente que rompe)
        double nhMinDepth = 0.0, breakAlpha = 0.0, breakBeta = 0.0;
        double nhTol = 1e-4;   ///< relativa a |b| (`setNhTolerance`)
        double nhTheta = 1.0;  ///< peso implícito de la presión no hidrostática (`setNhTheta`)
        const char* tileNh = nullptr;           ///< por hueco de tesela: ¿lleva presión no hidrostática?
        /// Por celda (hueco de tesela): entran y salen (las de las despiertas no hidrostáticas).
        double* W = nullptr; double* qnh = nullptr; double* hNh = nullptr; double* hNhT = nullptr; char* brk = nullptr;
        int nhIters = 0; double nhRes = 0.0;    ///< salen: vueltas del paso y peor |r|/|b|
        /// Salen (si no son nullptr), por hueco de tesela: Σ|ΔQ| de la corrección no hidrostática y Σ|Q| de sus tuberías
        /// interiores, sumadas en los subpasos (se SUMAN a lo que haya: ver `kNhSkipRatio`).
        double* nhDq = nullptr; double* nhQ = nullptr;
    };
    /// Hace `substeps` subpasos IGUALES de `h` segundos (M1 hidrostático + M2 advección y aire + M3 presión
    /// no hidrostática) y deja `h`, `iq`, `border[j].q` y el estado no hidrostático al día. false = no pudo
    /// (entonces la CPU).
    using ExternalStep = std::function<bool(ExternalStepView& v, double h, int substeps)>;
    /// nullptr = la CPU. Solo se usa cuando el paso es de lo que sabe hacer (ver `ExternalStep`).
    void setExternalStep(ExternalStep s) { m_extStep = std::move(s); }
    /// M4: EL PASO DE FUERA SIN ESPERARLO (la GPU en el frame del juego). `launch` recibe la vista —que
    /// vive aquí hasta que acabe— y la deja en vuelo; `collect` dice si acabó: 1 sí (la vista ya trae `h`,
    /// caudales y lo no hidrostático), 0 aún no (con `wait` = false), −1 no pudo (entonces ese paso lo
    /// hace la CPU al recogerlo). Mientras vuela, el estado es el de ANTES del paso (lo que se lee, se
    /// dibuja y choca va un paso por detrás) y todo lo que lo cambia (partir, unir, cavar, marea, `step`)
    /// lo recoge antes ESPERANDO: quien no quiera esperar, que lo haga con `stepInFlight()` a false.
    struct AsyncStep {
        ExternalStep launch;
        std::function<int(ExternalStepView& v, bool wait)> collect;
    };
    /// Con él, `setExternalStep` no se usa. Vacío = como antes.
    void setAsyncStep(AsyncStep s) { finishStep(true); m_async = std::move(s); }
    bool stepInFlight() const { return m_inFlight; }
    /// Recoge el paso en vuelo y hace lo del final del paso (sueño, media del mar). false = sigue en
    /// vuelo (solo con `wait` = false).
    bool finishStep(bool wait);
    /// Olvida el paso en vuelo SIN recogerlo (quien lo hacía se va: apagar la GPU). El estado se queda en
    /// el de antes de ese paso: el agua pierde `dt` de tiempo, nada de volumen.
    void abandonStep() { m_inFlight = false; }
    /// Subpasos de más que pide un paso hecho fuera sobre los del CFL de al empezar (ver `step`).
    static constexpr double kExtCflMargin = 1.5;
    /// Para comparar la aritmética con la CPU en un test: 1 = los mismos subpasos que la CPU.
    void setExtCflMargin(double m) { m_extCflMargin = m; }
    /// La ADVECCIÓN (el agua arrastra su propio movimiento: u·∇u). Por defecto encendida; sin ella una
    /// ola no se empina ni hay resalto (la contraprueba de `columns_dam_break`).
    void setAdvection(bool on) { m_advect = on; }
    /// LA ROTACIÓN DEL MARCO (rad/s, el del planeta: `Physics::IEnvironment::frameRotation`): Coriolis en el momento,
    /// d(h·u)/dt += −f·(k × h·u), f·k = (2Ω·k)·k con k la vertical de la celda. Va con la advección (en sus teselas: las
    /// lentas corren menos que una milésima de su ola y ahí no se nota). Cero por defecto (las pruebas con solución exacta).
    void setFrameRotation(const glm::dvec3& omega) { m_rot2 = 2.0 * omega; }
    /// La advección se calcula en las teselas donde el agua corre frente a su ola: Froude |u|/√(g·h)
    /// por encima de esto en alguna cara. Por debajo cambia menos de una milésima la aceleración (un
    /// mar de 1 m sobre 4 km de fondo da 1e-4); en la costa, donde las olas se empinan, es ~0,1.
    static constexpr double kAdvFroude = 1e-3;
    /// Dónde la advección va aguas arriba con limitador (CORRIENTE o FRENTE) y dónde sin él (onda suave): la velocidad
    /// de la celda o un salto entre vecinas mayor que esta fracción de la celeridad √(g·h). Una ola mar adentro da
    /// Fr ≈ η/h ~0,01-0,05; un resalto o el abanico de una rotura de presa, ~1. Medido (15-11): 0,5 pasa Stoker (+0,7 /
    /// −4,6 %), `columns_time_scale` y `columns_runup` (−6 / +12 %, cresta 0,97 H); 0,25 y 0,1 remontaban +18 / +19 %.
    /// `HARUKA_ADV_SHOCK` para medir otro.
    static constexpr double kAdvShockFr = 0.5;
    static double advShockFr();
    /// La aceleración de advección en la cara, en la onda suave: 1/4 = la media de las dos celdas (κ = 1). Ver `advSlope`
    /// en WaterColumns.cpp. ⚠️ Con 1/12 (tercer orden aguas arriba) `columns_runup` se cuelga en la rotura (15-11).
    static constexpr double kAdvAccEk = 0.25;
    /// Rugosidad de Manning del lecho (s/m^(1/3)) para todas las celdas, las de ahora y las que
    /// vengan. Por defecto 0,03 (fondo natural). 0 = sin rozamiento (las pruebas con solución exacta).
    void setManning(float n);
    /// Se calcula en las teselas cuya agua más honda pasa de esto × su celda: por debajo, la ola más
    /// corta que cabe (4 celdas) tiene kh < 0,2 y la corrección es < 1 %.
    static constexpr double kNhDepthPerCell = 0.1;
    /// Calado mínimo de una columna con presión no hidrostática (m): la orilla va hidrostática.
    static constexpr double kNhMinDepth = 0.05;
    /// NH SOLO DONDE HACE ALGO (Andoni 01-11, medido con `HARUKA_NH_DIAG`): una tesela cuya corrección no hidrostática
    /// movió en su último paso menos de esta fracción de sus caudales (Σ|ΔQ|/Σ|Q| de sus tuberías interiores), y sin
    /// vecina que la mueva más, sale del solve; vuelve a entrar a medirse cada `kNhRecheck` pasos. 0,1 % y no 1 %: una
    /// ola larga débilmente dispersiva tiene una corrección pequeña en cada paso que se ACUMULA en el recorrido (medido,
    /// `columns_runup` sin frente: con 1 % la cresta llegaba con 0,74 H en vez de 1,34 H; con 0,3 % 1,27 H; con 0,1 %
    /// 1,34 H y el remonte −0,6 %). Medido a 1 m y 12 m/s: ~33 % de las incógnitas por debajo.
    /// ⚠️ 15-11: A 0 (apagado). El criterio es POR SUBPASO, y lo que mueve la corrección en un subpaso escala con su
    /// duración: con los subpasos CFL cortos salían del solve hasta teselas donde el NH importa mucho (kh 1,5-3), y
    /// cada salida/entrada (W vieja; con Padé, su término que aparece y desaparece) mete o saca energía: medido en
    /// `columns_dispersion` a 120 periodos, energía del estanque 62 % (kh 0,5, sin Padé) y 156 % (kh 1,5, con Padé);
    /// sin el salto, 97-102 % en todos. En la costa de `ColumnsFineCoast` no saltaba ninguna (resultados idénticos),
    /// así que allí no ahorraba nada. Si vuelve, que mida por periodo de ola, no por subpaso. Era 0,001.
    static constexpr double kNhSkipRatio = 0.0;
    static constexpr int    kNhRecheck = 8;
    static double nhSkipRatio();   ///< `kNhSkipRatio`, o `HARUKA_NH_SKIP` (para medir)
    /// DONDE LA COLUMNA DEJA DE VALER (el frente que rompe). Una columna promediada en la vertical no
    /// puede volcar, y su presión no hidrostática (la dispersión) impide además que el frente se haga
    /// RESALTO, que es lo que disipa: la ola llegaba entera a la orilla y remontaba +15 % (medido,
    /// `columns_runup`). Donde la superficie sube más deprisa de lo que una columna representa
    /// (∂η/∂t > α·√(g·h)), esa columna va hidrostática y el frente es un resalto; sigue así mientras
    /// suba a más de β·√(g·h) y ella o una vecina estuviera rompiendo. No dice qué es una ola ni
    /// dónde rompe: dice dónde el modelo no vale. Es el "frente hidrostático" de SWASH (Smit, Zijlema y
    /// Stelling 2013: α 0,6, β 0,3) y el de NEOWAVE. Lo que vuelca de verdad lo hace `ApicFluid` cerca.
    static constexpr double kBreakAlpha = 0.6, kBreakBeta = 0.3;
    /// ROMPE TAMBIÉN POR LA CRESTA (15-11): η > `kBreakEtaH`·d con la cota subiendo (η sobre el nivel del mar en reposo, d la
    /// profundidad en reposo; solo bajo el nivel del mar). Es el criterio de FUNWAVE-TVD (Shi et al. 2012) y no depende de la
    /// resolución: el de la subida (`kBreakAlpha`) pide resolver el frente empinado, y con celdas de 4 m no disparaba nunca
    /// (0 celdas rompiendo en la costa del juego, y sin espuma). `HARUKA_BREAK_ETAH=0` lo apaga.
    static constexpr double kBreakEtaH = 0.8;
    static double breakEtaH();
    /// Encendido por defecto; apagarlo es la contraprueba de `columns_runup`.
    void setBreaking(bool on) { m_breakOn = on; }
    /// LA AIREACIÓN (espuma) del líquido de las columnas, genérica como la de `ApicFluid` (Andoni 14-11): cada celda gana
    /// gas mientras su frente ROMPE (`kBreakAlpha`) a `gain` (fracción/s) y lo pierde con vida media `life` (s). Son
    /// propiedades del LÍQUIDO (las pone quien sabe cuál es): gain 0 = sin aireación. Se ve por `renderView` (`aerOut`).
    void setAeration(float gain, float life) { m_aerGain = gain; m_aerLife = std::max(life, 1e-3f); }
    /// Columnas que estaban rompiendo en el último subpaso.
    int  lastBreakingCells() const { return m_breakCount; }
    /// La mayor aireación de las despiertas (para el log: ¿hay espuma que dibujar?).
    float maxAeration() const { float m = 0.0f; for (int t : m_awakeList) for (int c = t * kTile * kTile; c < (t + 1) * kTile * kTile; ++c) m = std::max(m, m_aer[c]); return m; }
    /// EL AIRE SOBRE EL AGUA, COMO PRESIÓN (lo que levanta las olas). Física del aire, ninguna forma
    /// de ola: la presión en la superficie empuja el agua igual que una diferencia de cota (Δp/ρg).
    /// · RÁFAGAS (Phillips): la turbulencia del aire es un campo de presión que viaja con el viento
    ///   (a 0,8·U) y cambia con la vida de sus remolinos; amplitud `phillips`·ρa·u*² (u*² = 1,3e-3·U²).
    ///   Lo que resuena con una ola que va a su velocidad la hace crecer.
    /// · ABRIGO (Jeffreys): el aire aprieta la cara de barlovento de cada cresta: p = s·ρa·|U|·(U·∇η).
    ///   Mete energía a lo que va a favor y se la quita a lo que va en contra.
    /// · ARRASTRE: el aire tira de la superficie con τ = ρa·Cd·|U|·U (Cd de Wu 1982: (0,8 + 0,065·U)·10⁻³).
    ///   Es lo que mueve corrientes y apila el agua contra la costa (marea de tormenta).
    /// Las escalas salen de U²/g y U/g (semejanza de Froude exacta). `wind(dir)`: viento a 10 m (m/s)
    /// en el marco del mundo; se queda su parte tangente. Se muestrea por celda AHORA y en las teselas
    /// que lleguen: llamarlo cuando cambie el tiempo, no cada paso. nullptr = calma. Mismas constantes
    /// que `ApicFluid::setWind`.
    using WindFn = std::function<glm::dvec3(const glm::dvec3& dir)>;
    /// El mismo viento POR LOTES (`n` direcciones → `out`): se pide una tesela de una vez (la fuente puede calcular
    /// una vez lo que no depende del punto; con `WeatherSystem::windAt` celda a celda eran ~0,45 ms por tesela).
    using WindBatchFn = std::function<void(const glm::dvec3* dirs, int n, glm::dvec3* out)>;
    /// `drag` escala el arrastre (1 = el de Wu; 0 lo quita, para aislar los otros dos en un test).
    void setWindField(WindBatchFn wind, double sheltering = AirOnWater::kShelter, double phillips = AirOnWater::kPhillips, double drag = 1.0);
    /// Con una función por punto (la envuelve en lotes).
    void setWind(WindFn wind, double sheltering = AirOnWater::kShelter, double phillips = AirOnWater::kPhillips, double drag = 1.0) {
        WindBatchFn b;
        if (wind) b = [w = std::move(wind)](const glm::dvec3* d, int n, glm::dvec3* o) { for (int i = 0; i < n; ++i) o[i] = w(d[i]); };
        setWindField(std::move(b), sheltering, phillips, drag);
    }
    /// EL TIEMPO SE MUEVE: vuelve a muestrear el viento de `maxTiles` teselas (en rueda), con la misma
    /// función. Para seguir a los frentes sin pagar el planeta entero de golpe (cada tesela son kTile²
    /// llamadas). Una dormida a la que ahora le sopla encima, despierta. Devuelve cuántas hizo.
    int  refreshWind(int maxTiles);
    static constexpr double kRhoAir = 1.225, kRhoWater = 1000.0;
    /// Viento (m/s) por debajo del cual una celda no recibe presión del aire (ni despierta su tesela).
    static constexpr double kWindCalm = 0.5;
    /// ¿Puede el viento `Us` (m/s) alimentar alguna ola que quepa en la celda `c`? Jeffreys empuja con
    /// (U − c): solo olas MÁS LENTAS que el viento, y en agua honda c = √(g·λ/2π) < U ⇔ λ < 2π·U²/g. La
    /// ola más corta que una columna lleva mide 2 celdas: si ni esa es más lenta que el viento, ninguna
    /// lo es, y las olas de viento ahí no son de las columnas (las pone HOS). Sale de la física del propio
    /// término, no de una distancia (Andoni 2026-10-25: el reparto entre modelos, por física).
    /// Y alguna de esas olas tiene que ser de AGUA SOMERA para las columnas: kh < 3 (con kh mayor la
    /// presión no hidrostática de una capa da olas casi paradas, medido en `columns_spinup`), λ > 2π·h/3.
    /// Hay alguna λ en [2·celda, 2π·U²/g) con kh < 3 ⇔ 2·celda < 2π·U²/g y h < 3·U²/g. Donde el agua es
    /// honda para todo lo que el viento alimenta, el mar de viento es de HOS.
    bool windFeedsCell(int c, double Us) const {
        const double u2g = Us * Us / m_g;
        return 2.0 * m_cellM[c] < 6.283185307179586 * u2g && m_h[c] < 3.0 * u2g;
    }
    /// Segundos simulados desde `init` (el reloj del aire).
    double time() const { return m_time; }
    /// Iteraciones del último solve no hidrostático (todas las del paso) y su residuo relativo final.
    int    lastNhIterations() const { return m_nhIters; }
    /// Teselas que este paso se quedaron fuera del solve no hidrostático porque su corrección no hacía nada (`kNhSkipRatio`).
    int    nhSkippedTiles() const { return m_nhSkipped; }
    double lastNhResidual() const { return m_nhRes; }

    /// LA GEOMETRÍA de una tesela (direcciones, áreas, lecho): lo caro de crearla (muestrear el lecho
    /// en kTile² puntos). Es FUNCIÓN PURA de la clave, así que se puede calcular en otro hilo y
    /// entregar después a `addTile` / `split` / `merge`.
    /// También las TUBERÍAS INTERIORES (ancho, ancho/distancia): su forma es fija —primero las de x,
    /// luego las de y, ver `kLinksX`—, así que tampoco hay que calcularlas en el hilo principal.
    struct TileGeom {
        TileKey key;
        std::vector<glm::dvec3> dir;
        std::vector<double> area, cellM, bed;
        std::vector<float> linkW, linkWD;   ///< kLinksIn: ancho de la cara (m) y ancho/distancia
        std::vector<glm::vec3> linkN;       ///< kLinksIn: dirección de a hacia b (unitaria, tangente)
    };
    static constexpr int kLinksX  = (kTile - 1) * kTile;   ///< interiores en x: (i,j)→(i+1,j), índice j·(kTile−1)+i
    static constexpr int kLinksIn = 2 * kLinksX;           ///< y después las de y: (i,j)→(i,j+1), índice kLinksX + j·kTile+i
    static TileGeom buildGeom(const TileKey& k, double radiusM, const BedFn& bed);
    double radius() const { return m_R; }
    const BedFn& bedFn() const { return m_bedFn; }

    /// Añade una tesela HOJA. Su agua sale del estado inicial (`LevelFn`). Si ya hay agua simulada en
    /// esa zona —en su madre o en sus hijas—, usar `split` / `merge`, que la conservan.
    bool addTile(const TileKey& k);
    bool addTile(const TileGeom& g);
    /// Parte una hoja en sus cuatro hijas: la COTA del agua de cada celda pasa a sus 2×2 finas (y a
    /// las finas secas más hondas que la vecina mojada). Cambiar de resolución REMUESTREA el agua como
    /// el LOD remuestrea el suelo: el volumen no se conserva aquí (el lecho grueso es el suavizado y
    /// guarda agua que no existe); se conserva en el paso, al cavar y al verter.
    bool split(const TileKey& k);
    bool split(const TileKey& k, const TileGeom* children /*[4], orden q = x | y<<1*/);
    /// Une las cuatro hijas hoja de `parent` en una sola tesela: la cota media de lo mojado, sobre el
    /// lecho grueso de la madre (mismo criterio que `split`). Si las cuatro DUERMEN y en grueso el agua
    /// no seguiría en reposo (dos masas de agua en una celda, o una cresta que el lecho suavizado borra)
    /// NO une y devuelve false: unir no puede vaciar un lago (B10). Quien pide unir lo recuerda con
    /// `groupVersion` para no repetirlo mientras esas hijas no cambien.
    bool merge(const TileKey& parent);
    bool merge(const TileKey& parent, const TileGeom& g);
    /// La mayor versión de las cuatro hijas de `parent` (0 si falta alguna): cambia si cambia su agua.
    uint64_t groupVersion(const TileKey& parent) const;
    /// Margen de "en reposo" al unir (m): cada tubería gruesa junta dos celdas finas (ver kSleepDH).
    static constexpr double kMergeDH = 1e-4;
    /// Reserva sitio para `n` teselas. ⚠️ Sin esto, la tesela que no cabe REALOJA todos los arrays
    /// (medido: 16 ms con 256 teselas puestas), justo en el frame que se parte.
    void reserveTiles(int n);
    /// FRONTERAS PERIÓDICAS: cierra sobre sí mismo el bloque de `nx`×`ny` teselas (misma cara y nivel)
    /// que empieza en `lo`: lo que sale por el borde +x entra por el −x, y lo mismo en y. Es el trozo de
    /// océano SIN BORDES con el que se arranca el mar (un océano sin costa a la vista). Son tuberías de
    /// borde como las demás (exactas al conservar). Las teselas tienen que estar puestas y SOLAS (sin
    /// vecinas fuera del bloque). Para trozos pequeños (cientos de m): la curvatura entre los dos
    /// extremos se ignora. Devuelve false si falta alguna.
    bool wrap(const TileKey& lo, int nx, int ny);
    bool hasTile(const TileKey& k) const { return m_index.count(k.packed()) != 0; }
    int  tileCount() const { return m_alive; }
    int  cellCount() const { return m_alive * kTile * kTile; }

    /// DEJA EL AGUA EN REPOSO: ninguna celda por encima de la cota a la que desaguaría hacia el mar
    /// (relleno por prioridad desde el depósito del mar, como `WaterFill.h` con el mundo), y cada masa
    /// de agua conectada PLANA, a la cota más baja que tenga (sobre el lecho grueso, el mapa fino deja
    /// la lámina torcida: 232 m entre dos celdas del mismo lago). El estado
    /// inicial viene de un mapa FINO de lagos y del nivel del mar de un momento; sobre el lecho
    /// SUAVIZADO de una celda gruesa, un lago puede quedar por encima de su borde o el mar libre por
    /// encima de la marea, y eso corría horas (medido: 75 teselas de 78 km despiertas para siempre).
    /// Sin mar fijado (`setOpenSea`) no hace nada. Devuelve el volumen quitado (m³).
    double settle();
    /// Duerme YA cada tesela despierta que esté en reposo (ninguna tubería suya mueve agua ni sostiene
    /// un desnivel mojado), sin esperar `kSleepAfterS`. Lo que no está en reposo sigue despierto: es
    /// el mismo criterio que el del paso. Devuelve cuántas durmió.
    int sleepQuietTiles();

    /// Avanza `dt` segundos (subpasos por CFL de la ola más rápida que haya).
    void step(double dt);
    /// Número de subpasos que dio el último `step` (para medir).
    int  lastSubsteps() const { return m_lastSub; }
    /// Tuberías que calculó el último `step` (las de las teselas despiertas y sus bordes).
    int  lastActiveLinks() const { return m_lastLinks; }
    /// Reparto del último `step` (ms): para atribuir su coste.
    struct StepProfile { double rebuildMs = 0, relaxMs = 0, collectMs = 0, substepMs = 0, wakeMs = 0, sleepMs = 0;
                         ///< rebuildMs = enlaces (`relink`); relaxMs = la relajación hacia el otro solver
                         double nhSetupMs = 0, nhSolveMs = 0;   ///< dentro de substepMs: el no hidrostático (montar / resolver + corregir)
                         double nhCsrMs = 0;                    ///< dentro de nhSetupMs: las filas (CSR) y la matriz
    };
    const StepProfile& lastProfile() const { return m_prof; }
    /// Teselas DESPIERTAS: las que se calculan. Una tesela quieta un rato se DUERME y no cuesta nada
    /// (un océano en calma no es trabajo); la despierta su vecina si le empuja agua, cavar o verter.
    int  awakeTiles() const;
    /// Velocidad (m/s) y desnivel entre vecinas (m) por debajo de los cuales una tesela cuenta como
    /// quieta, y cuánto tiene que estarlo para dormirse.
    static constexpr double kSleepSpeed = 1e-5, kSleepDH = 1e-5, kSleepAfterS = 10.0;

    /// CAVAR (o rellenar): vuelve a leer el lecho de las celdas a menos de `radiusM` de `dir`. El agua
    /// de cada celda se conserva, así que si el suelo baja el agua de alrededor corre a llenarlo, y si
    /// sube el agua desplazada sube con él.
    void editBed(const glm::dvec3& dir, double radiusM);

    /// Cota del agua (m sobre el radio) en `dir`, o NaN si está seco o no hay tesela.
    double surfaceAt(const glm::dvec3& dir) const;
    /// Calado (m) en `dir`; 0 si seco o sin tesela.
    double depthAt(const glm::dvec3& dir) const;
    /// Diagnóstico: el suelo de Manning de la celda (m/s, ver `kTurbU0`) y su velocidad media (`kCurrentT`).
    double frictionFloorAt(const glm::dvec3& dir, double* meanSpeed = nullptr) const;
    /// El lado de la celda (m) que cubre `dir`, o 0 sin tesela.
    double cellSizeAt(const glm::dvec3& dir) const;
    /// Las dos de una vez (una sola búsqueda): el lado de la celda (m, 0 sin tesela) y en `depth` su calado (m).
    double cellSizeAt(const glm::dvec3& dir, double* depth) const;
    /// Cota del lecho que ve el agua en `dir` (NaN sin tesela).
    double bedAt(const glm::dvec3& dir) const;
    /// VELOCIDAD del agua en `dir` (m/s, marco del mundo): la media de la columna en la horizontal
    /// (Perot, desde los caudales de sus caras, como la advección) + la vertical media W en la radial.
    /// 0 si está seco o no hay tesela. Para flotar y arrastrar con el MISMO estado que se dibuja.
    glm::dvec3 velocityAt(const glm::dvec3& dir) const;
    /// LA MEMORIA (B11): bytes reservados por grupo de arrays (capacidad, no tamaño), para medir.
    struct Memory {
        size_t state = 0;     ///< el agua: calado, caudales, W, presión no hidrostática, velocidad media
        size_t geometry = 0;  ///< lo fijo de cada celda/tubería: lecho, área, dirección, anchos, normales
        size_t scratch = 0;   ///< lo que solo vive DENTRO de un paso (out, fac, u, acc, ∇η, aire del subpaso)
        size_t wind = 0;      ///< viento por celda, arrastre, ráfagas
        size_t solve = 0;     ///< el solve no hidrostático (incógnitas, filas, vectores)
        size_t other = 0;     ///< teselas, tuberías de borde, índice
        size_t total() const { return state + geometry + scratch + wind + solve + other; }
    };
    Memory memoryBytes() const;
    /// Volumen total (m³). Para comprobar que se conserva.
    double totalVolume() const;
    /// Mayor |velocidad| en una cara (m/s): para saber si el agua está en reposo.
    double maxSpeed() const;

    /// Añade (o quita, si es negativo y lo hay) agua en la celda de `dir`, en m³.
    void addVolume(const glm::dvec3& dir, double m3);
    /// PONE EL MOVIMIENTO del agua que hay: velocidad media de la columna (m/s, marco del mundo; se
    /// queda la parte a lo largo de cada cara) en `dir`. W y la presión no hidrostática a 0. Para
    /// arrancar desde un estado dado (una ola solitaria en un test, el mar ya desarrollado).
    using FlowFn = std::function<glm::dvec3(const glm::dvec3& dir)>;
    void setFlow(const FlowFn& u);

    /// EL MISMO AGUA EN OTRO SOLVER (H5): donde otro modelo del líquido lleva el estado (el mar abierto de agua
    /// honda, `HosOcean`), las columnas se RELAJAN hacia él en cada paso — su cota y su caudal —, y desde ahí lo
    /// llevan con su propia física (hacia la orilla: asoma, rompe, sube). Nada de olas aquí: solo un estado de
    /// agua (cota sobre el mar en reposo, caudal por metro de ancho) y cuánto manda el otro (w ∈ [0, 1]).
    /// `fn(lote)` → por celda w, η (m sobre el mar), Q (m²/s, tangente, marco del mundo). Cada paso: la
    /// celda y sus caras se acercan al estado de fuera un α·w (α = 1 − e^(−dt/τ)). Las teselas forzadas se
    /// despiertan. Solo agua del mar (con `setOpenSea`). Sin `fn`, nada.
    /// POR TESELA, no por celda (medido en el juego, 30-10: 13 400 llamadas por paso a ~260 ns = 3,5 ms): la
    /// fuente puede guardar lo que solo depende de la celda (`key` la identifica: su geometría es fija).
    /// ⚠️ Con `setParallel`, `fn` se llama A LA VEZ desde varios hilos (teselas distintas): sin estado compartido
    /// sin proteger.
    /// (Solo η y Q: la W no hidrostática no hace falta, la restricción de incompresibilidad la rehace con U en cada
    /// subpaso — probado 15-11 relajarla también hacia ½·∂η/∂t: idéntico a 3 decimales.)
    struct RelaxTarget { double w = 0.0, eta = 0.0; glm::dvec3 Q{ 0.0 }; };
    struct RelaxBatch {
        uint64_t key = 0;                    ///< la tesela (`TileKey::packed`): misma clave, mismas celdas
        int n = 0;                           ///< cuántas celdas se piden
        const int* cell = nullptr;           ///< sus índices en la tesela (0..kCells-1)
        const glm::dvec3* dir = nullptr;     ///< por índice de la tesela: dirección unitaria del centro
        const double* cellM = nullptr;       ///< por índice: lado de la celda (m)
        const double* depthM = nullptr;      ///< por índice: calado (m)
        RelaxTarget* out = nullptr;          ///< por PEDIDA (0..n-1)
    };
    using RelaxFn = std::function<void(const RelaxBatch&)>;
    void setRelaxation(RelaxFn fn, double tauS) { m_relax = std::move(fn); m_relaxTau = tauS; }
    /// Celdas y teselas relajadas en el último paso (para el registro y los tests).
    int lastRelaxCells() const { return m_relaxCells; }
    int lastRelaxTiles() const { return m_relaxTiles; }

    /// EL MAR ABIERTO: las celdas con el lecho por debajo de `belowBedM` son el OCÉANO. Se simulan como
    /// todas (olas, presión no hidrostática); la marea fija solo su COTA MEDIA (por área) en `level`,
    /// subiendo o bajando el océano entero a la vez: eso no amortigua ninguna ola. Lo de la costa
    /// —playas, estuarios, lo que cavas— sube y baja con la marea por la física. NaN = sin mar.
    /// Antes el océano era un depósito FIJO celda a celda: ahí no podía haber olas.
    void setOpenSea(double level, double belowBedM = -200.0);
    /// La cota media del océano se corrige en cada paso solo si se ha ido más de esto (m): lo que se
    /// lleva la costa al inundarse, o el remuestreo al partir/unir. Cada corrección despierta las costas.
    static constexpr double kSeaMeanTolM = 0.01;
    /// Agua de una costa DORMIDA que sigue a la marea sin despertarla: la que está a la cota del mar ± esto (m).
    static constexpr double kTideQuasiM = 0.05;
    /// Correcciones de la cota media del océano hechas, y la mayor (m). Para diagnosticar.
    int    holdCount() const { return m_holdCount; }
    double holdMax() const { return m_holdMax; }

    /// Cota para DIBUJAR en `dir`: la del agua si la celda está mojada; si está seca pero toca agua de
    /// su tesela, la de esa agua (la orilla la decide el suelo de quien dibuja, no la celda); NaN si
    /// no hay agua cerca.
    double renderSurfaceAt(const glm::dvec3& dir) const;
    /// Versión de la tesela hoja que cubre `dir` (sube cuando su agua cambia), o 0.
    uint64_t versionAt(const glm::dvec3& dir) const;

    /// LA VISTA DE UN NODO para dibujarlo: `kView`² cotas (fila mayor, x más rápido) en los centros de
    /// las kTile² celdas del nodo `node` MÁS un anillo de una celda alrededor (para interpolar sin
    /// costura con el vecino). Seco = `drySentinel`. El nodo puede ser más fino que el agua que lo
    /// cubre (se leen sus celdas gruesas) o más grueso (se muestrea la hoja fina que haya en cada
    /// punto). Devuelve la mayor versión de las hojas que leyó (para saber cuándo rehacerla).
    /// `cellOut` (opcional, kView²): el lado de la celda de columnas de cada muestra (m; 0 sin columnas): con él el
    /// reparto entre las columnas y el mar abierto es función del PUNTO, no del nodo (ver `OpenSea::colOwn`).
    static constexpr int kView = kTile + 2;
    /// `aerOut` (opcional, kView²): la aireación de cada muestra (0..1, ver `setAeration`).
    uint64_t renderView(const TileKey& node, float* out, float drySentinel, float* cellOut = nullptr, float* aerOut = nullptr) const;
    static glm::dvec3 cellCenterDir(const TileKey& k, double ci, double cj) { return cellDir(k, ci, cj); }
    /// Versión por hoja (clave empaquetada → versión), para ver qué cambió desde la última vez.
    void tileVersions(std::vector<std::pair<uint64_t, uint64_t>>& out) const;
    /// POR QUÉ NO DUERME: de las teselas despiertas hace más de `minAwakeS`, la tubería que más la
    /// mantiene despierta (la de mayor u/kSleepSpeed o dH/kSleepDH). Para diagnosticar, no para el paso.
    struct AwakeReason {
        TileKey key; double awakeS = 0.0;
        double u = 0.0, dH = 0.0, ha = 0.0, hb = 0.0, ba = 0.0, bb = 0.0;
        bool oceanA = false, oceanB = false, border = false;
    };
    std::vector<AwakeReason> whyAwake(double minAwakeS, int maxOut) const;
    /// Hojas, para quien las recorra (el que elige la resolución).
    std::vector<TileKey> leaves() const;
    /// La cota más alta del agua de la hoja `k` (m sobre el radio), NaN si está seca o no existe, y su
    /// versión en `version`. Para recortar por horizonte: un lago a 2 km asoma más lejos que el mar.
    double tileMaxSurface(const TileKey& k, uint64_t* version = nullptr) const;

private:
    /// Los arrays GRANDES y calientes (por celda, por tubería, del solve): cada uno empieza en otro sitio de
    /// su página (ver `Core::StaggeredAllocator`): sin eso el paso repartido ganaba o perdía ~7 % según
    /// donde los pusiera malloc.
    template <class T> using HotVec = std::vector<T, Core::StaggeredAllocator<T>>;
    // ── ALMACÉN POR HUECOS ──────────────────────────────────────────────────────────────────────
    // Cada tesela ocupa un HUECO fijo: sus kTile² celdas en [hueco·kTile², …) de los arrays de celdas
    // y sus kLinksIn tuberías interiores en [hueco·kLinksIn, …). Quitar una tesela libera su hueco y
    // no mueve nada: antes se compactaban todos los arrays y se rehacían las tuberías del planeta
    // entero en cada partición (medido en el juego: 11-32 ms de copia + 71-78 ms de tuberías).
    struct Tile {
        TileKey key;
        bool   alive = false;
        int first = 0;            ///< primera celda (= hueco · kTile²)
        bool   awake = true;
        double quietS = 0.0;      ///< segundos seguidos quieta (ver kSleepAfterS)
        double awakeS = 0.0;      ///< segundos seguidos despierta (diagnóstico: `whyAwake`)
        std::vector<int> border;  ///< tuberías de BORDE que la tocan (suyas o de la vecina), en m_blinks
        uint64_t version = 1;     ///< sube cada paso en que está despierta o se toca su agua
        bool   coastal = false;   ///< tiene mar fijado junto a agua libre: la marea la despierta
        bool   hasOcean = false;  ///< alguna celda suya es depósito del mar (para no recorrer las demás)
        bool   windy = false;     ///< agua con viento encima: el aire la empuja, no se duerme
        bool   currentSeeded = false;   ///< ya tiene velocidad media (ver kCurrentT)
        double oceanAH = 0.0, oceanA = 0.0;   ///< Σ área·cota y Σ área de sus celdas de océano (ver setOpenSea)
    };
    /// Tubería de BORDE: entre celdas de teselas distintas (misma cara u otra, mismo nivel u otro).
    struct Link {
        int a = -1, b = -1;       ///< celdas (índices planos); a = −1: libre
        float wOverD = 0.0f;      ///< ancho de la cara / distancia entre centros
        float width = 0.0f;       ///< ancho de la cara (m)
        float invW = 0.0f, invD = 0.0f;   ///< 1/ancho, 1/distancia (sin divisiones en el paso)
        glm::vec3 n{ 0.0f };      ///< dirección de a hacia b (unitaria, tangente)
        double q = 0.0;           ///< caudal de a hacia b (m³/s), con signo
        uint32_t stamp = 0;       ///< para no meterla dos veces en las activas
        int sa = -1, sb = -1;     ///< huecos de scratch de a y b (`sc`), puestos por `assignScratch` en las activas
    };

    // Celdas, planas (SoA), por hueco.
    HotVec<double>     m_h, m_bed, m_area, m_cellM;
    HotVec<glm::dvec3> m_dir;
    HotVec<float>      m_manning;
    HotVec<char>       m_ocean;   ///< celda del océano abierto (ver setOpenSea)
    HotVec<double>     m_invA;    ///< 1/área de cada celda
    HotVec<double>     m_W;       ///< velocidad vertical media de la columna (m/s), (w_sup + w_fondo)/2
    HotVec<double>     m_qnh;     ///< presión no hidrostática en el fondo (m²/s², p/ρ)
    HotVec<int>        m_nhIdx;   ///< celda → su incógnita en el solve no hidrostático, o −1
    /// Para ∂η/∂t (ver kBreakAlpha): el calado y la hora del último solve no hidrostático que vio la
    /// celda, y si estaba rompiendo.
    HotVec<double>     m_hNh, m_hNhT;
    HotVec<char>       m_break;
    HotVec<float>      m_aer;     ///< aireación de cada celda (fracción de gas 0..1, ver `setAeration`)
    float m_aerGain = 0.0f, m_aerLife = 4.0f;
    HotVec<glm::vec3>  m_uBar;    ///< velocidad MEDIA de cada celda (m/s, ventana kCurrentT)
    HotVec<float>      m_uFloor;  ///< suelo de Manning de cada celda (m/s): kTurbU0 en corrientes, ~0 en olas
    // ── ALMACÉN DE SCRATCH (B11) ─────────────────────────────────────────────────────────────────
    // Lo que solo vive dentro de un paso y el viento por celda: SOLO para las teselas que se calculan
    // (las despiertas y las dormidas que tocan su borde), en huecos propios de kTile² celdas. Una
    // tesela dormida lejos no lo lleva (−108 KB). Celda c → `sc(c)`; dentro de la tesela t, c + `scOff(t)`.
    HotVec<double>     m_out;     ///< volumen que pide salir de cada celda en el subpaso
    HotVec<double>     m_fac;     ///< factor de salida (≤ 1) de cada celda en el subpaso
    /// TODO lo que una tubería lee de su celda aguas arriba en UNA lectura de 16 B:
    /// x = 1/h, y = g·n²/h^(4/3), z = y·suelo de Manning (ver kTurbU0). Antes eran dos (1/h y el
    /// rozamiento, en double); el suelo en un array aparte costaba +1 ns por tubería (medido).
    HotVec<glm::vec4>  m_fric;
    HotVec<glm::vec3>  m_u;       ///< velocidad (vector tangente) de cada celda, desde sus caras
    HotVec<glm::vec3>  m_acc;     ///< flujo de momento advectivo de cada celda (m²/s² ·)
    // El aire (ver setWind). Solo se tocan con viento.
    HotVec<glm::vec3>  m_wind;    ///< viento tangente a 10 m de cada celda (m/s); se muestrea al tomar hueco
    HotVec<glm::vec3>  m_tau;     ///< arrastre del viento sobre el agua, τ/ρw (m²/s²), por celda
    HotVec<float>      m_airP;    ///< presión de las ráfagas (Phillips) en m de agua, refrescada cada m_airDt
    HotVec<double>     m_air;     ///< presión total del aire en m de agua, en este subpaso
    HotVec<glm::vec3>  m_grad;    ///< ∇η de cada celda (Jeffreys)
    std::vector<int>        m_scr;     ///< por hueco de tesela: su hueco de scratch, o −1
    std::vector<int>        m_scrFree;
    std::vector<char>       m_scrNeed; ///< por hueco de tesela, dentro de `assignScratch`
    int                     m_scrSlots = 0;
    static constexpr int    kScrSlack = 8;   ///< huecos de scratch sobrantes antes de compactar (ver `assignScratch`)
    int  sc(int c) const { return m_scr[c / (kTile * kTile)] * (kTile * kTile) + c % (kTile * kTile); }
    int  scOff(int t) const { return (m_scr[t] - t) * (kTile * kTile); }
    void assignScratch();             ///< huecos para las despiertas y las de sus bordes; suelta el resto
    void clearAir(int t);             ///< sin presión del aire (al dormirse: su borde la lee)
    // Tuberías interiores, por hueco (forma fija: a y b salen del índice).
    HotVec<double>     m_iq;
    HotVec<float>      m_iw, m_iwd, m_iinvW, m_iinvD;
    HotVec<glm::vec3>  m_in;      ///< dirección de cada interior (a → b)
    HotVec<float>      m_ihalfD;  ///< media distancia entre centros de cada interior (m)
    // Tuberías de borde, con huecos libres.
    HotVec<Link>       m_blinks;
    std::vector<int>        m_freeLinks;
    std::vector<Tile>       m_tiles;      ///< por hueco (los muertos, `alive = false`)
    std::vector<int>        m_freeSlots;
    std::unordered_map<uint64_t, int> m_index;   ///< clave → hueco
    int    m_levelCount[27] = {};                 ///< teselas por nivel (`locate` salta los vacíos)
    int    m_alive = 0;
    std::vector<int>        m_new;        ///< huecos ocupados desde el último `relink` (les faltan tuberías de borde)
    std::vector<int>        m_touched;    ///< huecos que perdieron una vecina (tocaban a una quitada)
    std::vector<char>       m_newFlag;    ///< scratch de `relink`, por hueco
    std::vector<char>       m_moving;     ///< scratch de `updateSleep`, por hueco
    std::vector<int>        m_awakeList;  ///< huecos despiertos en este paso
    std::vector<int>        m_bActive;    ///< tuberías de borde que se calculan en este paso
    uint32_t                m_stamp = 0;

    double m_R = 1.0, m_g = 9.81;
    BedFn   m_bedFn;
    LevelFn m_levelFn;
    ParallelFor m_parallel;
    NhSolver    m_nhSolver;
    ExternalStep m_extStep;
    double       m_extCflMargin = kExtCflMargin;
    AsyncStep    m_async;
    ExternalStepView m_extView;     ///< la del paso de fuera (en vuelo con `m_async`)
    bool         m_inFlight = false, m_cpuOnce = false;
    double       m_flightDt = 0.0;
    int          m_flightK = 0;
    void syncStep() { if (m_inFlight) finishStep(true); }
    void applyExternal(ExternalStepView& v, double dt, int k);   ///< lo que deja un paso de fuera hecho
    void endStep(double dt);                                      ///< sueño y media del mar, al final
    size_t      m_nhParallelMin = kNhParallelMinDefault;
    bool   m_nonHydro = true;
    bool   m_breakOn = true;
    int    m_breakCount = 0;
    bool   m_advect = true;
    glm::dvec3 m_rot2{ 0.0 };   ///< 2·Ω del marco (`setFrameRotation`)
    float  m_manningDefault = 0.03f;
    void   advect(double dt);
    WindBatchFn m_windFn;
    std::vector<glm::dvec3> m_windTile;   ///< el viento de las celdas de UNA tesela (`tileWind`)
    bool   m_windOn = false;
    int    m_windCursor = -1;          ///< la última tesela que `refreshWind` muestreó
    double m_shelter = AirOnWater::kShelter, m_phillips = AirOnWater::kPhillips, m_drag = 1.0;
    double m_windRef = 0.0;           ///< el viento más fuerte del campo (m/s): fija la vida de las ráfagas
    double m_time = 0.0, m_airT = -1e300;
    double  m_nhTol = 1e-4;   ///< `setNhTolerance`
    double  m_nhTheta = defaultNhTheta();   ///< `setNhTheta`
    RelaxFn m_relax;
    double  m_relaxTau = 1.0;
    uint64_t m_geoEpoch = 1;   ///< ver `ExternalStepView::geoEpoch`
    uint64_t m_cpuSteps = 0;   ///< ver `ExternalStepView::cpuSteps`
    std::vector<uint8_t> m_extDirty;   ///< ver `ExternalStepView::extDirty`
    void markExt(int t, uint8_t bits) { if ((size_t)t >= m_extDirty.size()) m_extDirty.resize(m_tiles.size() + 1, 0xFF); m_extDirty[t] |= bits; }
public:
    static constexpr uint8_t kExtWind = 1, kExtGust = 2, kExtFloor = 4, kExtNh = 8;   ///< kExtNh: la CPU tocó su W/qnh (dormir)
private:
    /// La velocidad TANGENTE de la celda `c` de la tesela `t` desde sus caras (mínimos cuadrados: lo de `velocityAt`).
    /// `fast`: dentro de la tesela, Perot (lo de `advect`; error de lectura 0,28 % frente a 0,15 % del ajuste): para remuestrear.
    glm::dvec3 cellVelocity(int t, int c, bool fast = false) const;
    /// AL CAMBIAR DE LUPA (`split`/`merge`): los caudales de las tuberías de las teselas nuevas `nt` desde la velocidad
    /// remuestreada `u` (por tesela nueva, kCells, en orden de `nt`): q = (u_cara·n)·h_cara·ancho, u_cara = la media de
    /// las dos celdas (la de una tesela vieja vecina, de sus caras). Antes nacían con q = 0: cada partición o unión en el
    /// camino de una ola le quitaba su energía cinética (15-11: el lazo de ms parte y une en el borde de la zona fina,
    /// justo por donde entra el mar).
    void seedFluxes(const int* nt, int n, const std::vector<glm::dvec3>& u);
    int     m_relaxCells = 0, m_relaxTiles = 0;
    std::vector<double> m_nhK;   ///< por celda: h·∇·(h∇η) de las incógnitas (el término de Padé, ver `kNhPadeB`)
    std::vector<int> m_relaxN;   ///< celdas relajadas por tesela en el último paso (`applyRelaxation`)
    void    applyRelaxation(double dt);
    void   sampleWind(int t, const glm::dvec3* U = nullptr);   ///< el viento en las celdas de la tesela t (a su hueco de scratch); `U`: ya muestreado
    bool   noteWind(int t, const glm::dvec3* U = nullptr);   ///< sube m_windRef con el viento de la tesela t; ¿sopla sobre su agua?
    const glm::dvec3* tileWind(int t);  ///< el viento de las kCells celdas de t (en `m_windTile`)
    void   refreshGusts();            ///< Phillips en las despiertas con viento, a la hora m_time
    void   airPressure();             ///< m_air = ráfagas + abrigo, en este subpaso
    double m_curT = -1e300;           ///< hora de la última muestra de la velocidad media
    void   sampleCurrents();          ///< m_uBar y m_uFloor de las despiertas
    double perotArm(const Link& L, int c) const;   ///< brazo de Perot de la tubería de borde `L` en su celda `c` (m)
    void   oceanSums(int t);          ///< rehace oceanAH / oceanA de la tesela t
    /// Las teselas nuevas de un cambio de resolución, a la cota media del océano que tenían las de antes.
    void   matchOceanMean(const int* tiles, int n, double oldAH, double oldA);
    /// Lleva la cota media del océano a m_seaLevel si se ha ido más de `tol` (todas si `all`, si no
    /// rehace solo las sumas de las despiertas).
    void   holdSeaMean(double tol, bool all);
    int    m_nhIters = 0;
    double m_nhRes = 0.0;
    /// Una tubería que toca una celda con presión no hidrostática: sus coeficientes del subpaso.
    /// Constructor vacío A PROPÓSITO: `resize` no las pone a cero (se escriben todas justo después); el
    /// relleno con ceros de 48 B por tubería en cada subpaso era el 3 % del paso (perf, `columns_sleep`).
    struct NhLink { int a, b; double* Q; double ka, kb, ca, cb, wd; NhLink() {} };   ///< wd: ancho/distancia (Padé)
    HotVec<NhLink> m_nhLinks;
    HotVec<int>    m_nhCells;     ///< las incógnitas: celdas
    /// Por hueco, lo que cada tesela aporta al solve (se monta repartido y se junta en orden).
    std::vector<std::vector<int>>    m_nhTileCells;
    std::vector<int>                 m_nhTileBreak;
    std::vector<int>    m_nhAwCellOff, m_nhAwLinkOff;   ///< por índice en m_awakeList: primer incógnita / tubería de su tramo
    std::vector<int>    m_nhFill;                       ///< scratch: cursor de relleno por fila
    HotVec<double> m_nhDiag, m_nhRhs, m_nhX, m_nhR, m_nhP, m_nhV, m_nhT, m_nhY, m_nhSh;
    /// Las tuberías de cada incógnita (CSR, en el orden de `m_nhLinks`): el producto RECOGE por fila en
    /// vez de repartir por tubería (dos tuberías no escriben la misma celda: se puede repartir entre
    /// hilos, y cada fila suma en el mismo orden siempre).
    HotVec<int>    m_nhRowOff;
    /// La matriz ya hecha (fuera de la diagonal, que es m_nhDiag): por entrada, la columna de la OTRA
    /// celda de la tubería y su coeficiente (sin otra incógnita: la propia fila y 0). 12 B por entrada:
    /// el solve va por ancho de banda y leer las tuberías (48 B) dos veces por iteración costaba el doble.
    HotVec<int>    m_nhRowCol;
    HotVec<double> m_nhRowV;
    std::vector<double> m_nhPart;             ///< sumas parciales por trozo (productos escalares)
    /// `fn(b, e, trozo)` sobre [0, n) a trozos FIJOS de kNhChunk (no dependen de los hilos), repartido
    /// si hay pool. Devuelve el número de trozos.
    template <class Fn> size_t forNhChunks(size_t n, Fn&& fn) const;
    std::vector<char>   m_tileNh;      ///< por hueco: ¿lleva presión no hidrostática este paso?
    std::vector<double> m_nhRatio;     ///< por hueco: Σ|ΔQ|/Σ|Q| de su último paso no hidrostático (−1 = sin medir)
    std::vector<int>    m_nhAge;       ///< por hueco: pasos que lleva fuera del solve por `kNhSkipRatio`
    std::vector<double> m_nhDqT, m_nhQT;   ///< por hueco: lo que suma el paso en curso (CPU o la GPU por la vista)
    std::vector<char>   m_nhHotNb;     ///< por hueco: ¿alguna vecina lleva una corrección que importa? (no puede salir)
    int m_nhSkipped = 0;               ///< teselas fuera del solve en este paso por `kNhSkipRatio`
    std::vector<char>   m_tileAdv;     ///< por hueco: ¿lleva advección este paso? (ver kAdvFroude)
    void nhProject(double dt);
    /// LA MEMORIA DEL SOLVE (B11): sus vectores sueltan la capacidad del PICO cuando pasa del doble de lo
    /// que usan (más `kSolveSlack`); sin incógnitas se vacían; las celdas por tesela de las que no van en
    /// no hidrostático se sueltan. Antes una cara toda dormida guardaba 169 KB/tesela del último pico.
    void trimSolve();
    static constexpr size_t kSolveSlack = 4096;   ///< elementos de margen antes de recortar
    void nhMatVec(const HotVec<double>& x, HotVec<double>& y) const;
    std::vector<double> m_chunkGh, m_chunkUd;   ///< scratch: el CFL de cada trozo del paso en paralelo
    /// `fn(t)` para cada tesela despierta, a trozos y en paralelo si hay pool y trabajo para él.
    template <class Fn> void forAwake(Fn&& fn);
    template <class Fn> void forAwakeIdx(Fn&& fn);
    int     m_lastSub = 0, m_lastLinks = 0;
    StepProfile m_prof;
    double  m_seaLevel = std::numeric_limits<double>::quiet_NaN(), m_seaBelowBed = -200.0;
    int     m_holdCount = 0;
    double  m_holdMax = 0.0;
    uint64_t m_versionClock = 1;

    static glm::dvec3 cellDir(const TileKey& k, double ci, double cj);
    double cellSizeM(const TileKey& k) const;
    /// La tesela hoja (y la celda) que contiene `dir`, o -1.
    int  locate(const glm::dvec3& dir, int* outCell = nullptr) const;
    int  appendTile(const TileGeom& g);          ///< ocupa un hueco con esa geometría; agua a 0
    void removeTile(int t);                       ///< libera su hueco y sus tuberías de borde
    /// ¿El estado grueso `hc` sobre `geo` quedaría en reposo, por dentro y con sus vecinas? (ver `merge`)
    bool mergeAtRest(const TileKey& parent, const TileGeom& geo, const std::vector<double>& hc, double spread, double tol) const;
    /// Rehace las tuberías de BORDE de las teselas marcadas (`m_dirty`) y de sus vecinas: solo las que
    /// tocan a una marcada. Lo demás no se toca.
    void relink();
    /// Las tuberías de borde que pone la tesela `t` (la cara fina, o la de clave menor) hacia las que
    /// cumplan `want`; y las teselas vecinas que encuentra, en `nbrs`.
    template <class Want> void scanBorder(int t, Want want, std::vector<int>* nbrs);
    int  newLink(int a, int b, const glm::dvec3& e0, const glm::dvec3& e1);
    void freeLink(int l);
    void substep(double dt, double* nextDt);
    void collectActive();
    void updateSleep(double dt);
    void wakeTile(int t);
    void wakeAround(int t);   ///< la tesela y las que tocan su borde
    bool tileQuiet(int t) const;   ///< ¿ninguna tubería suya (interior o de borde) mueve agua?
    void refreshCoastal(int t);
    double cflDt() const;     ///< el paso que permite la ola más rápida de lo activo
    /// La hoja que cubre ENTERO el nodo `k` (él mismo o un ancestro), o -1.
    int  coverLeaf(const TileKey& k) const;
    /// Cota para dibujar de la celda (i,j) de la tesela t, con la extensión de orilla.
    double cellRenderSurface(int t, int i, int j) const;
};

} // namespace Haruka::Physics::Fluid
