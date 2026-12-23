#pragma once
/**
 * @file LiquidLevels.h
 * @brief LOS NIVELES ANIDADOS DEL LÍQUIDO (20-11, paso 2 del agua fina en todas partes; Berger y Oliger 1984): UN líquido de
 *        partículas (`ApicFluid`) con la resolución que pide la FÍSICA, de celdas de 12 cm (rompiente, cuerpos, orilla) a varios
 *        metros (el mar de fondo), hasta el horizonte (Andoni 20-11, opción b: "sin columnas", niveles de más de 2 m).
 *
 * Cada nivel es un `ApicFluid` uniforme; los FINOS van DENTRO de los gruesos (celda a la mitad, alineados con sus caras):
 *   · el GRUESO alimenta al fino por su borde con su campo 3D tal cual (`ApicFluid::setInflow`, fuente con paredes), en una
 *     banda ESTRECHA (`Config::bandCells`: medido 20-11 en `ApicFluidNested`, con fuente perfecta 0,5 m → 10 %, 1,5 m → 20 %);
 *   · el FINO devuelve lo suyo al grueso en el solape (`ApicFluid::relaxTo`): UN SOLO DUEÑO en cada sitio, el más fino;
 *   · cada nivel con SU paso de tiempo (subciclado: el hijo da 1, 2, 4… pasos por cada uno del padre, `levelDt`);
 *   · los parches NACEN, se MUEVEN y MUEREN con lo que los pide (`plan` + `setLayout`), sembrados del nivel de debajo ("todo
 *     tiene que ser móvil": un parche que se mueve no pierde el agua que lleva);
 *   · el PRESUPUESTO en ms por nivel, en lazo cerrado (`budgetStep`): la calidad lo escala (`Settings/QualityBudget`).
 * Por física, NUNCA por distancia (`neededDx`: la ola local, su no linealidad, la rotura, los cuerpos, el fondo).
 *
 * GENÉRICO: no sabe qué es el mar. Quien lo usa da el lecho (`Config::bedY`), la entrada del nivel raíz (columnas del estado del
 * mar, `setRootColumns`), lo que pide refinar (`Need`) y las fuerzas. Marco común: xz del MAR (m, origen donde quien lo usa diga,
 * p. ej. el punto de tangencia sobre el planeta) e y común (m) — cada nivel tiene su origen en él (`View`).
 */
#include "Haruka/RHI/RHIOwned.h"
#include <limits>
#include <array>
#include <functional>
#include <memory>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/ApicFluid.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Physics::Fluid {

class LiquidLevels {
public:
    /// Un rectángulo en xz del marco del mar (m).
    struct Rect { double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
                  double w() const { return x1 - x0; } double h() const { return z1 - z0; }
                  bool valid() const { return x1 > x0 && z1 > z0; } };
    /// Lo que la FÍSICA pide en un sitio (marco del mar): la celda que hace falta ahí, en un radio.
    struct Need { glm::dvec2 center{ 0.0 }; double radius = 0.0; double wantDx = 1.0; int priority = 0; };
    /// Lo que se sabe del agua en un sitio para decidir su celda.
    struct Local {
        double amp = 0.0;          ///< amplitud de la ola (m), p. ej. Hs/2
        double lambda = 0.0;       ///< su longitud (m); 0 = calma
        double depth = 1e9;        ///< profundidad (m)
        bool   breaking = false;   ///< rompe (o va a romper: Grilli/McCowan lo dice quien llama)
        double bodyRadius = 0.0;   ///< el cuerpo más pequeño que empuja ahí (m); 0 = ninguno
    };

    // ── LAS REGLAS (funciones puras: tests de CPU `liquid_levels_*`) ─────────────────────────────────────────────────────────
    static constexpr double kResolvedCells = 20.0;   ///< una ola se resuelve con λ ≥ 20 celdas (como `SubcellSea`)
    static constexpr double kAmpCells = 1.0;         ///< y con su amplitud ≥ 1 celda (medido 20-11: a/dx 0,4 → H2/H3 desfasados 25-40°)
    static constexpr double kHarmonicEps = 0.05;     ///< un armónico n cuenta si (ka)^(n−1) ≥ esto (Stokes): hay que resolver λ/n
    static constexpr double kBodyCells = 4.0;        ///< un cuerpo de radio r pide celdas de r/4
    static constexpr double kDepthCells = 6.0;       ///< con ola, el fondo pide h/6 (asomeramiento: la ola nota el fondo)
    /// LA CELDA QUE HACE FALTA en un sitio (m), por la física de ahí. `dxFinest`: la más fina que hay (rotura → ésta).
    static double neededDx(const Local& l, double dxFinest);
    /// ¿Un nivel de celda `dx` lleva bien una ola de amplitud `a` y longitud `lambda`? (sus armónicos incluidos)
    static bool resolves(double a, double lambda, double dx);
    /// La curvatura del planeta (radio R) a una distancia horizontal r del punto de tangencia: cuánto cae la superficie (m).
    static double curvatureDrop(double r, double R);
    /// El paso de tiempo que admite un nivel de celda `dx` (s): CFL con `vmax` m/s de agua y la onda de gravedad más corta.
    static double allowedDt(double dx, double gravity, double vmax);
    /// EL DE UN NIVEL INTEGRADO (26-11): además, la CFL de la onda LARGA — su paso es explícito (adelante-atrás en rejilla C: estable con
    /// c·dt/dx ≤ 1/√2 en 2D) y una columna que va hidrostática (rompe, empinada, cuerpo) lleva c = |u| + √(g·h). `hMax` = el calado más hondo
    /// del nivel. Sin esto, en `LiquidLevelsSlope LVSL_INT` el nieto de 0,5 m iba a 0,97 y en la rompiente la cota llegaba a ±10 m.
    static double allowedDtIntegrated(double dx, double gravity, double vmax, double hMax);
    /// Cuántos pasos da un hijo por cada uno del padre (potencia de 2 ≥ 1) para no pasar de lo que admite.
    static int timeRatio(double dtParent, double allowedChild);
    /// EL PRESUPUESTO EN LAZO CERRADO: la escala de celdas del próximo frame con los ms medidos (multiplicativo, acotado).
    static double budgetStep(double scale, double msMeasured, double budgetMs);
    /// LA DISPOSICIÓN: de lo que se pide, los rectángulos de cada nivel (índice 1 = el primero bajo la raíz). Alineados con la
    /// rejilla del padre, dentro de él con su banda de margen, como mucho `kMaxChildren` por padre (se juntan los que se tocan o los
    /// más cercanos), y sin pasar de `maxCells` celdas (columnas · ny) en total: lo de menos prioridad se cae primero.
    static constexpr int kMaxChildren = 4;           ///< por padre (los agujeros del dibujo, `IsoSurface::DrawUBO::holes`)
    static std::vector<std::vector<Rect>> plan(const std::vector<Need>& needs, const Rect& root, double dxRoot, int maxLevels,
                                               int bandCells, int nyPerLevel, long maxCells, const double* levelWeight = nullptr);
    /// Lo que cuesta una disposición en las unidades de `plan` (celdas·paso por paso de la raíz: columnas · ny · 2^nivel), cada nivel
    /// por su `levelWeight` (lo que cuesta su celda frente a `kNsPerCellStep`, medido; nulo = 1).
    static long planCells(const std::vector<std::vector<Rect>>& rects, double dxRoot, int nyPerLevel, const double* levelWeight = nullptr);

    // ── EL LÍQUIDO ───────────────────────────────────────────────────────────────────────────────────────────────────────────
    struct Config {
        double dxRoot = 8.0;            ///< celda del nivel raíz (m)
        int    nxRoot = 64, nzRoot = 64;
        int    maxLevels = 5;           ///< con la raíz (dxRoot / 2^(maxLevels−1) = la más fina)
        double restY = 0.0;             ///< la cota de reposo (y común)
        double headroomM = 2.0;         ///< aire sobre el reposo (lo que suben crestas y rociada)
        double depthM = 20.0;           ///< agua de la rejilla bajo el reposo en la raíz (~λ/2: lo que la ola mueve); más abajo, celda alta
        int    bandCells = 4;           ///< banda de entrada de cada nivel hijo (celdas suyas): su fuente (el padre) trae el campo entero
        /// LA BANDA DE LA RAÍZ (m), la del estado del mar: SOLO la ola que entra, que no casa del todo con lo de dentro — una banda
        /// estrecha RADIA lo que no casa (estacionaria con R ≈ 0,3, `ApicFluidWaveMaker` 20-11); ~2λ del oleaje la absorbe (89-94 %,
        /// fase ±1°). 0 = `bandCells` de la raíz.
        double rootBandM = 0.0;
        int    tallBand = 24;           ///< celdas altas (`ApicFluid::Config::tallCellBand`); 0 = rejilla uniforme hasta el lecho
        int    followHystRows = 4;      ///< la rejilla de un nivel con celdas altas sigue a su superficie si se aparta más de tantas filas (`ApicFluid::followSurface`)
        int    maxNy = 64;
        double vmax = 3.0;              ///< velocidad del agua para la CFL (m/s)
        double budgetMs = 5.0;          ///< GPU por frame para todo el líquido (la calidad lo escala)
        long   maxCellsAtScale1 = 2000000;
        ApicFluid::Config base;         ///< lo común a todos (aireación del líquido, gravedad, rotación del marco, presión…)
        /// LA OPCIÓN C (21-11, Andoni): un nivel es entero 3D o entero INTEGRADO (`ApicFluid::Config::integratedOnly`). `integratedRoot`: la
        /// raíz integrada (hasta el horizonte, barata). `integratedShallow`: cualquier nivel cuyo fondo MEDIANO tenga menos de
        /// `ApicFluid::kMin3DCells` celdas (el 3D de esa celda no resuelve la vertical). Los finos 3D salen donde el criterio lo pide.
        bool   integratedRoot = false, integratedShallow = false;
        bool   forceIntegrated = false;   ///< (tests/diagnóstico, 22-11) TODOS los niveles integrados: la rompiente del juego sin 3D
        /// La cota del lecho (y común, m) en (x, z) del marco del mar. La curvatura del planeta ya dentro (`curvatureDrop`).
        std::function<double(double, double)> bedY;
        /// (27-11) La cota del AGUA QUIETA (y común, m) en (x, z): el mar a la marea o un LAGO por encima de él (`WaterFill`); NaN = sin agua
        /// (solo el reposo `restY` donde el lecho quede por debajo). Con ella el nivel que nace sin padre (la raíz) trae los lagos.
        std::function<double(double, double)> waterY;
        glm::dvec2 rootOriginSea{ 0.0 };   ///< esquina (0, 0) de la raíz en el marco del mar
    };
    /// Lo que hace falta para dibujar y leer un nivel.
    struct View {
        const ApicFluid* sim = nullptr;
        glm::dvec2 originSea{ 0.0 };    ///< su esquina (0, 0) en el marco del mar
        double y0 = 0.0;                ///< su y local 0 en la y común (con lo que haya subido su rejilla: `ApicFluid::baseY`)
        double dx = 0.0;
        int    depth = 0;               ///< 0 = raíz
        int    parent = -1;
        bool   integrated = false;      ///< nivel entero integrado (opción C)
        bool   ready = false;           ///< ya dio un paso y tiene superficie leída: se dibuja y su padre le deja el agujero
        Rect   rect;                    ///< en el marco del mar
        std::vector<glm::vec4> holes;   ///< los hijos, en coordenadas LOCALES de éste (x0, x1, z0, z1), para el dibujo
        const std::vector<float>* surface = nullptr;   ///< la última superficie leída (asíncrona; vacía = aún nada)
        /// La velocidad horizontal en la superficie por columna (x, z intercalados; misma lectura) y las banderas del criterio integrado
        /// (`ApicFluid::kPartFlags`: 1 = pide un nivel más fino, 2 = pide 3D, 4 = integrada).
        const std::vector<float>* velocity = nullptr;
        const std::vector<float>* flags = nullptr;
        /// La cota del DIBUJO por columna (y local): donde está la superficie que se pinta — la que se nada (`LiquidSea`).
        const std::vector<float>* drawSurface = nullptr;
        const std::vector<float>* drawMask = nullptr;   ///< y su máscara (`ApicFluid::kPartDrawMask`: desde 0,05 hay agua que dibujar)
        /// (05-12) Con cascos dentro: su PRESIÓN (Pa por celda, la última leída, misma y local que `surface`) y el tipo de celda; vacías si
        /// no tiene ninguno. `hulls`: qué cascos de `setForcing` lleva este frame (índices).
        const std::vector<float>*    pressure = nullptr;
        const std::vector<uint32_t>* cellTypes = nullptr;
        const std::vector<int>*      hulls = nullptr;
    };

    LiquidLevels() = default;
    ~LiquidLevels() { shutdown(); }
    LiquidLevels(const LiquidLevels&) = delete;
    LiquidLevels& operator=(const LiquidLevels&) = delete;

    bool init(RHI::Device* dev, const Config& cfg);
    void shutdown();
    bool ready() const { return !m_levels.empty() && m_levels[0].sim; }

    /// La entrada del nivel raíz: cota (y LOCAL de la raíz) y velocidad (u, vertical en la superficie, w) por columna suya — el
    /// estado del mar que llega por su borde (`ApicFluid::updateInflowColumns`). Y el nivel medio que tiene que llevar (el del
    /// estado del mar en su interior, y común): su lazo de nivel.
    void setRootColumns(const std::vector<float>& eta, const std::vector<glm::vec3>& vel, double targetMeanY);
    /// LAS OLAS DEL ESTADO DEL MAR COMO FÍSICA (21-11): cada nivel con padre pone por su borde las de λ en [corte propio, corte del padre)
    /// (`physicalCutoff`) — las que él resuelve y su padre no —; dentro las lleva su física. Lo de λ < su corte no lo lleva nadie: es del
    /// dibujo (`SubcellSea`, con el mismo corte). `packed` como `ApicFluid::setSeaWaves` (ejes del mar), `t` en s. Una vez por frame.
    /// Celdas por λ que hacen falta para que la física lleve una ola: el integrado 8 (`LiquidLevelsSeaWaves`: 87-90 % de amplitud con 10),
    /// el 3D 20 (la regla λ/20 del agua fina: con 12 el 3D de partículas la amortigua — 43-55 % —; con 24, 96-101 %).
    static constexpr double kWaveCellsIntegrated = 8.0, kWaveCells3D = 20.0;
    static double physicalCutoff(double dx, bool integrated) { return (integrated ? kWaveCellsIntegrated : kWaveCells3D) * dx; }
    void setSeaWaves(const std::vector<glm::vec4>& packed, int count, double t, double gravity) { m_seaPacked = packed; m_seaCount = count; m_seaT = t; m_seaG = gravity; }
    /// LA DISPOSICIÓN de los niveles finos (de `plan`, en el marco del mar): los que no cambian siguen; los movidos o nuevos se
    /// siembran del nivel de debajo; los que sobran se sueltan. Entre frames.
    void setLayout(RHI::Context* ctx, const std::vector<std::vector<Rect>>& rects);
    /// LA DISPOSICIÓN CON HISTÉRESIS (21-11, `LiquidLevelsBudget`): `plan` con lo que cabe (`cellBudget`) y `setLayout`, pero sin ir y
    /// venir — sin ella la escala del lazo derivaba, la disposición caía a solo la raíz y volvía cada ~5 s (niveles destruidos y
    /// recreados sin parar). AMPLÍA solo si lo previsto cabe en `kGrowFrac` del presupuesto; RECORTA solo si lo medido se pasa
    /// (`kOverFrac`) `kOverWindows` ventanas seguidas; lo que solo se MUEVE (coste parecido) pasa siempre. Devuelve si cambió.
    static constexpr double kGrowFrac = 0.85, kOverFrac = 1.10;
    static constexpr int    kOverWindows = 3;
    bool replan(RHI::Context* ctx, const std::vector<Need>& needs, double frameDt, int nyPerLevel = 32);
    /// Fuerzas: la marea (aceleración de cuerpo, todos los niveles) y el viento y los cuerpos (marco del mar; cada esfera, al nivel
    /// más fino que la contiene). `windStress` = esfuerzo del viento / ρ del agua (m²/s², xz del mar): cada nivel lo reparte en su
    /// capa de superficie (aceleración = esto / su dx).
    void setBodyAccel(const glm::vec3& a);
    /// (05-12) UN CASCO en el marco del mar: su sólido (`position` en x, y común, z del mar; ejes del mar) y la celda MÁS GORDA que lo
    /// resuelve (`resolveDx`): va como sólido a cada nivel 3D de celda ≤ esa que lo toque; en uno más gordo (o integrado) no está, y el
    /// cuerpo flota con la cota de ese agua. Su planta (x, z del mar) para saber a qué niveles toca.
    struct HullSea { ApicFluid::HullSolid solid; double resolveDx = 0.0; glm::dvec2 footMin{ 0.0 }, footMax{ 0.0 }; };
    void setForcing(const glm::vec2& windStress, const std::vector<ApicFluid::Sphere>& spheresSea, const std::vector<HullSea>& hullsSea = {});
    /// (27-11) EL AGUA DE ARRIBA en todos los niveles (ver `ApicFluid::setSources`): lluvia y evaporación (m/s, en tierra) y fuentes
    /// (x, z en el marco del mar, radio m, ritmo m/s). Cada fuente, a los niveles que la tocan.
    void setSources(float rain, float evap, const std::vector<glm::vec4>& sourcesSea);
    /// (27-11) EL CLIMA POR SITIO (ver `ApicFluid::setWeatherMap`), con su esquina en el marco del mar: cada nivel lo recibe en el suyo.
    void setWeatherMap(const std::vector<glm::vec4>& cells, int n, const glm::dvec2& originSea, double cell);
    /// (27-11) LOS VÓRTICES del clima (ver `ApicFluid::setVortices`), con el eje en x, z del marco del mar.
    void setVortices(const std::vector<glm::vec4>& vortSea, float reachCores);
    /// Avanza `frameDt` s: los pasos que toquen de la raíz y, por cada uno, los de sus hijos (subciclado), con la alimentación y el
    /// retorno. Graba en `ctx` (fuera de un render pass).
    void step(RHI::Context* ctx, double frameDt);

    int  levelCount() const { return (int)m_levels.size(); }
    View view(int i) const;
    /// El líquido del nivel `i` (para extraer su superficie, `ApicFluid::buildField`).
    ApicFluid* level(int i) { return i >= 0 && i < (int)m_levels.size() ? m_levels[(size_t)i].sim.get() : nullptr; }
    double budgetScale() const { return m_budgetScale; }
    /// LO QUE CABE, para `plan` (celdas·paso por paso de la raíz, la unidad de su `maxCells`): el presupuesto en ms entre lo que cuesta una
    /// celda·paso (`kNsPerCellStep`, medido 21-11 en `LiquidLevelsCost`), por los frames que dura un paso de la raíz, y corregido por el
    /// lazo cerrado con lo medido (`budgetScale`).
    static constexpr double kNsPerCellStep = 27.0;
    /// Maximum level DEPTHS (GPU ranges, weights and costs per depth). 12 reaches 0.06 m from a 122.88 m
    /// root, so the 3-4 m deep surf gets enough cells for 3D. See docs/history/2026-11-27-liquid-levels-changes.md
    static constexpr int kMaxDepths = 12;
    /// Lo que cuesta una columna de un nivel SOLO integrado, en celdas 3D equivalentes (paso por columna; estimado, lo corrige la medida).
    static constexpr double kIntColumnCells = 4.0;
    /// Las celdas EFECTIVAS de un nivel (3D: todas; integrado: `kIntColumnCells` por columna).
    static double effectiveCells(const ApicFluid& f);
    /// LO QUE PIDE LA PROPIA AGUA (21-11): las columnas de un nivel INTEGRADO que su criterio marca como "aquí no basta" (se empina, va a
    /// romper, k·h alto, un cuerpo), agrupadas, como peticiones de un nivel 3D más fino.
    std::vector<Need> gpuNeeds() const;
    long cellBudget(double frameDt) const {
        return (long)(m_budgetScale * m_cfg.budgetMs * 1e6 / kNsPerCellStep * std::max(m_dtRoot / std::max(frameDt, 1e-4), 1.0));
    }
    /// Los ms de GPU del último frame medido (todos los niveles) y los pasos dados por nivel en él.
    double lastMs() const { return m_lastMs; }
    /// El nombre del tramo de GPU del DIBUJO de un nivel de esa profundidad (quien dibuja lo pone: entra en el presupuesto).
    static const char* drawScopeName(int depth);
    long   totalCells() const;
    const Config& config() const { return m_cfg; }
    /// Para tests: los ids de los buffers de lectura de la superficie (`rb`) de cada nivel (0 = aún sin crear). Dos niveles nunca
    /// comparten uno, y uno que sigue tras `setLayout` conserva los suyos (`LiquidLevelsRelayout`).
    std::vector<std::pair<uint32_t, uint32_t>> readbackIds() const {
        std::vector<std::pair<uint32_t, uint32_t>> v;
        for (const Level& L : m_levels) v.push_back({ L.rb[0].get().id, L.rb[1].get().id });
        return v;
    }
    /// Para tests: espera a la GPU y lee la superficie del nivel `i` (y LOCAL suya).
    bool readSurfaceNow(int i, std::vector<float>& eta);

private:
    struct Level {
        std::unique_ptr<ApicFluid> sim;
        int parent = -1, depth = 0, ratio = 1;   ///< `ratio`: pasos por cada uno del padre
        Rect rect;
        glm::dvec2 originSea{ 0.0 };
        double y0Init = 0.0;                     ///< y común de su y local 0 al crearlo (+ `sim->baseY()` = la de ahora)
        double dx = 0.0;
        bool   needsSeed = false;                ///< recién creado: la velocidad del padre en el primer paso
        bool   birthLogged = false;              ///< (traza) su agua en la primera lectura, frente a la del padre ahí
        ApicFluid::LevelLoop loop;
        // La superficie, leída sin parar el frame (anillo de 2).
        RHI::OwnedBuffer rb[2]{};
        RHI::FenceHandle  fence[2]{};
        size_t rbBytes = 0;
        int    rbNext = 0;
        std::vector<float> surf, vel, flags;   ///< cota · velocidad en la superficie (x, z) · banderas del criterio integrado
        std::vector<float> drawSurf;           ///< la cota del DIBUJO (`ApicFluid::kPartDrawEta`): la que se nada y la que se ve
        std::vector<float> drawMask;           ///< y dónde hay agua que dibujar (misma lectura)
        int    surfStale = 0;                    ///< lecturas en vuelo de antes de un desplazamiento (se tiran)
        /// (05-12) Con cascos: la presión (Pa) y el tipo de celda, leídos en la MISMA lectura que la superficie (detrás, ver `step`).
        std::vector<float> pres;
        std::vector<uint32_t> types;
        std::vector<int> hullIds;                ///< los cascos que lleva este frame
        /// Steps taken since birth. ⚠️ With none, a 3D level's height is the buffer's start (0 local, tens of
        /// metres underwater): it is not read.
        int    stepsDone = 0;
        /// La hora del mar cuando su tiempo simulado era 0 (NaN hasta la primera vez que lleva olas): la de la raíz más lo que ésta llevaba
        /// simulado al nacer él. Once and fixed (computed per frame, mid-queue, it would drift).
        double seaT0 = std::numeric_limits<double>::quiet_NaN();
        std::vector<int> children;
    };
    double y0(const Level& L) const { return L.y0Init + (L.sim ? L.sim->baseY() : 0.0); }
    bool   makeLevel(Level& L, int parent, const Rect& r, int depth);
    /// Aire sobre el reposo de una rejilla 3D de celda `dx`: `headroomM`, como mínimo `kAirCells3D` celdas (ver el .cpp).
    double headroom3D(double dx) const;
    static constexpr double kAirCells3D = 3.0;
    void   wireInflow(int i);
    /// WORK SPREAD OVER FRAMES: a root step and all its children's in order (`Op`), executed across the
    /// frames that step lasts (each frame its share, by cells), not all in the root's frame
    /// (`LiquidLevelsCost`). The simulation lags the clock by at most one root step.
    struct Op { int kind = 0; int level = 0; };   ///< 0 = paso del nivel (con su siembra si es nuevo) · 1 = retorno del hijo a su padre
    std::vector<Op> m_queue;
    size_t m_qPos = 0;
    double m_qWork = 0.0;                         ///< ms previstos de la cola entera (`opMs`)
    /// EL COSTE DE CADA PASO, MEDIDO (21-11): ns por celda·paso de cada profundidad (media móvil de los tramos `liquido.L<d>`; 0 = aún
    /// sin medida → `kNsPerCellStep`). Una celda fina cuesta más que una de la raíz (más partículas por celda en la superficie).
    double m_nsPerCell[kMaxDepths]{};
    double m_nsDrawPerCol[kMaxDepths]{};                   ///< lo que cuesta DIBUJAR una columna de esa profundidad, por frame (ns)
    double m_nsSortPerCell[kMaxDepths]{};                  ///< lo que AÑADE al paso entero el reordenado de partículas (`pase.orden`)
    double opMs(const Level& L) const;
    /// Catching up: at most this multiple of the quota, and never more than this multiple of the budget.
    /// Si ni así llega, la simulación va más lenta que el reloj (`m_acc` acotado a 4 pasos).
    static constexpr double kCatchUp = 1.5;
    int m_overWindows = 0;                        ///< ventanas de medida seguidas por encima de `kOverFrac` del presupuesto
    void   buildQueue(int i);
    void   applyLayout(RHI::Context* ctx, const std::vector<std::vector<Rect>>& rects);
    std::vector<std::vector<Rect>> m_pendingLayout;
    bool   m_hasPendingLayout = false;
    void   returnToParent(RHI::Context* ctx, int child);
    void   pollSurfaces(RHI::Context* ctx);
    void   driveLevelLoops(double dt);
    void   measureBudget();

    RHI::Device* m_dev = nullptr;
    Config m_cfg;
    std::vector<Level> m_levels;   ///< [0] = raíz; los hijos, detrás (sus índices en `children`)
    double m_acc = 0.0, m_dtRoot = 0.0;
    double m_rootTargetY = 0.0;
    bool   m_haveRootTarget = false;
    double m_budgetScale = 1.0, m_lastMs = 0.0, m_budgetMsAcc = 0.0;
    int m_budgetFrames = 0;
    uint64_t m_lastScopeFrame = 0;
    glm::vec2 m_windStress{ 0.0f };
    std::vector<glm::vec4> m_seaPacked; int m_seaCount = 0; double m_seaT = 0.0, m_seaG = 9.81;
    double m_rootSeaT0 = std::numeric_limits<double>::quiet_NaN();   ///< la hora del mar con la raíz en tiempo simulado 0 (ver `Level::seaT0`)
    std::vector<ApicFluid::Sphere> m_spheresSea;
    std::vector<HullSea> m_hullsSea;
    float m_rain = 0.0f, m_evap = 0.0f;            ///< `setSources`
    std::vector<glm::vec4> m_sourcesSea;           ///< (x, z del marco del mar, radio, ritmo)
    std::vector<glm::vec4> m_vortSea;              ///< `setVortices`
    float      m_vortReach = 14.0f;
    std::vector<glm::vec4> m_wxCells;              ///< `setWeatherMap`
    int        m_wxN = 0;
    glm::dvec2 m_wxOrigin{0.0};
    double     m_wxCell = 0.0;
};

} // namespace Haruka::Physics::Fluid
