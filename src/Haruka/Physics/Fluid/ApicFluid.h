#pragma once
/**
 * @file ApicFluid.h
 * @brief UN LIQUIDO 3D EN LA GPU (APIC sobre rejilla MAC, `assets/shaders/apic_fluid.comp`).
 *
 * Andoni, 2026-10-19: "los rollos deberian de ser generados por fisicas normal no porque sean olas
 * ... asi son torvellinos etc ... que la fisica de liquidos sea una". Este solver no sabe qué es una
 * ola: rollos, remolinos y salpicaduras tienen que SALIR de gravedad + incompresibilidad + lecho +
 * lo que empuje el agua por el borde (aquí una pared móvil, la pala de un tanque de olas).
 *
 * El estado vive en la GPU y es la ÚNICA verdad: no hay gemelo en CPU. `readParticles` existe para
 * los tests y para quien necesite muestrear (física de cuerpos flotando), no para recalcular.
 *
 * Parche local: x a lo largo, y arriba, z de través (periódico). Coordenadas en metros, locales.
 */
#include <cstdint>
#include <cstdlib>
#include <vector>
#include <algorithm>
#include <memory>
#include <functional>
#include <glm/glm.hpp>
#include "Haruka/Physics/Fluid/AirOnWater.h"

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/Renderer/GpuGridMultigrid.h"
#include "Haruka/Renderer/GpuCellSort.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Physics::Fluid {

class ApicFluid {
public:
    struct Config {
        int   nx = 64, ny = 32, nz = 4;   ///< celdas
        float dx = 0.05f;                 ///< lado de celda (m)
        float dt = 0.005f;                ///< paso (s)
        float gravity = 9.81f;
        /// LA ROTACIÓN DEL MARCO en los ejes del parche (rad/s; `Physics::IEnvironment::frameRotation`): Coriolis
        /// −2·Ω×v en cada partícula al recoger su velocidad (G2P). Cero = marco quieto.
        glm::vec3 frameRotation{ 0.0f };
        int   perCell = 8;                ///< partículas por celda al sembrar: 8 (2×2×2) o 27 (3×3×3)
        /// Corrección de la DERIVA DE VOLUMEN (el agua se comprime despacio sin ella): como divergencia
        /// objetivo (fracción del exceso por paso, con `densityBand` de banda muerta), y/o por POSICIÓN
        /// (`densityPos`: desplazamiento = densityPos·dx²·∇exceso, sin dar velocidad). Ver `P_DIV`/`P_G2P`.
        float densityGain = 0.0f, densityBand = 0.03f, densityPos = 0.0f;   // medido: por posición apagaba la ola
        /// θ mínimo del fluido fantasma (fracción de celda hasta la superficie, de la cota de la columna).
        /// 1 = superficie de PRIMER ORDEN (la presión del aire en el centro de la celda de aire): estable
        /// aunque la ola rompa. < 1 es sub-celda, pero con olas que rompen la cota de la columna deja de
        /// ser la superficie y un mar de partida EXPLOTABA (×4–×10 en 2000 pasos con 0,1–0,5, medido).
        /// Hasta tener una superficie de verdad (campo de distancia), las olas pequeñas se resuelven con
        /// celdas más finas, no con esto.
        float surfaceThetaMin = 0.1f;
        /// De qué sale la SUPERFICIE (tipo de celda, θ, cota): del campo suave de densidad (umbral 0,5)
        /// o de la distancia de Zhu y Bridson (con bultos si hay pocas partículas: medido, 0,19 m de
        /// "Hs" en un mar en calma con la partícula más alta a 0,015 m).
        bool  surfaceFromDensity = true;
        /// Proporción de FLIP mezclada con APIC (0 = APIC puro, que difumina un poco cada paso). Medido en
        /// el banco (ola lineal, celdas de 20 cm): pérdida por periodo 7,8 % con 0 · 3,3 % con 0,9 · 2,2 %
        /// con 0,97; con celdas de 10 cm y 0,97, FLIP mete ruido (calma a 0,14 m/s) y pierde un 9 %.
        float flip = 0.9f;
        float sor = 1.7f;                 ///< ω del Gauss-Seidel rojo-negro
        int   pressureIters = 60;
        /// Mide el RESIDUO de la presión en cada paso (`readPressureResidual`): un pase más.
        bool  measureResidual = false;
        /// LAS ITERACIONES EN LAZO CERRADO (18-11): > 0 = las que hagan falta para que la presión deje como mucho esta
        /// fracción del VOLUMEN por SEGUNDO sin corregir (residuo medio · pasos por segundo; se lee de la GPU unos frames
        /// después, sin esperarla), entre `pressureItersMin` y `pressureItersMax`; `pressureIters` es el arranque.
        /// 0 = `pressureIters` fijas. Medido (`ApicFluidPressureResidual`): con 40 fijas la franja con una solitaria de
        /// 0,8 m deja 1e-6 en calma y 4e-5 mientras la ola entra (el modo largo es el que peor converge).
        float pressureTolPerS = 0.0f;
        int   pressureItersMin = 8, pressureItersMax = 120;
        /// LA PRESIÓN POR MULTIGRID (18-11): > 0 = tantos V-ciclos de `Renderer::GpuGridMultigrid` por paso (y después las
        /// `pressureIters` de Gauss-Seidel de siempre, que pueden ser 0). 0 = solo Gauss-Seidel.
        int   pressureMgCycles = 0;
        int   pressureMgPre = 2, pressureMgPost = 2;   ///< vueltas de suavizado por nivel
        float pressureMgAlpha = 1.8f;                  ///< sobrecorrección de la prolongación
        /// ORDENAR las partículas por celda cada tantos pasos (0 = nunca): los pases por partícula van por caché, y barajadas
        /// (lo que deja el tiempo) el paso costaba +50 % (`ApicFluidCost` con `APIC_SHUFFLE`, 18-11).
        int   sortEvery = 30;
        /// Los `pressureMgCycles` como vueltas de GRADIENTE CONJUGADO precondicionado con el V-ciclo (MGPCG), no V-ciclos solos.
        bool  pressureMgPcg = true;
        /// Pared móvil en x: x(t) = stroke/2·(1 + tanh((t − t0)/tau)). stroke 0 = pared quieta en 0.
        float wallStroke = 0.0f, wallT0 = 1.0f, wallTau = 0.3f;
        /// Cota del lecho por columna (nx·nz, índice k·nx + i), en m desde el fondo del parche.
        std::vector<float> bed;
        /// El lecho MÁS BAJO dentro de cada columna (mismo índice; vacío = `bed`). LA ORILLA DENTRO DE LA CELDA (22-11): una columna seca por su
        /// centro se dibuja y se nada a la cota del agua de al lado si su lecho más bajo queda por debajo (en celdas gruesas la arena bajo el
        /// mar se veía seca tras un borde recto con pared). Va detrás de `bed` en el mismo buffer (`uBed[nx·nz + columna]`).
        std::vector<float> bedMin;
        float fillLevel = 0.5f;           ///< se siembra líquido entre el lecho y esta cota
        /// Cota de llenado POR COLUMNA (nx·nz, k·nx + i); vacío = `fillLevel` en todas. Es el estado
        /// INICIAL del agua (un test lo usa para soltar una superficie no plana), no una fuerza.
        std::vector<float> fill;
        bool  periodicZ = false;          ///< través periódico (tanque de prueba) o con paredes
        bool  periodicX = false;          ///< también a lo largo: un AZULEJO de mar abierto que se repite
        /// Esponja de los bordes ABIERTOS (x siempre; z si no es periódico): el agua de fuera está en
        /// reposo y lo que llega se frena en vez de rebotar contra la pared del parche. 0 = sin esponja.
        float spongeWidth = 0.0f, spongeRate = 0.0f;
        /// LA AIREACIÓN (espuma, agua blanca) de CUALQUIER líquido (Andoni 14-11: "generalizada como líquido, no solo
        /// agua"): el gas que el líquido atrapa donde se desgarra. Cada partícula lleva su fracción (0..1); la gana por el
        /// exceso de deformación cerca de la superficie libre (|S| de la parte simétrica de su gradiente C, donde el
        /// labio cae y atrapa aire) y suelta en el aire (la rociada), y la pierde con su vida media (el gas sale).
        /// Son propiedades del LÍQUIDO (las pone quien sabe qué líquido es): 0 en `aerationShear` = sin aireación.
        float aerationShear = 0.0f;   ///< deformación (1/s) a partir de la que se atrapa gas
        float aerationGain  = 0.0f;   ///< fracción por segundo con el doble de esa deformación
        float aerationSpray = 0.0f;   ///< fracción por segundo de una partícula suelta en el aire, a 2× `aerationSprayV` o más
        /// La gota solo atrapa gas si va DEPRISA (al caer al agua): como el desgarro, ganancia × min(|v|/v − 1, 1). 0 = a
        /// cualquier velocidad. 17-11 `ApicFluidCalmFoam`: las gotas sueltas del ruido de una ola que no rompe van a ≤ 0,4 m/s;
        /// las de una rompiente a 5-7 m/s.
        float aerationSprayV = 0.0f;
        float aerationLife  = 3.0f;   ///< vida media del gas atrapado (s)
        /// ATADO AL NIVEL DE FUERA EN TODA SU ZONA (16-11, Andoni "relajar a columnas"), solo con `setInflowColumns`: además
        /// de la franja del borde, cada partícula se relaja a la tasa `zoneRelaxRate` (1/s) hacia la velocidad de la fuente,
        /// con la vertical corregida para llevar SU superficie a la de la fuente. Así un trozo con fondo falso (más somero que
        /// el agua de verdad) o más estrecho que el mar que lo alimenta no se desfasa por dentro. LIBRE donde su propia
        /// superficie se empina (pendiente de `zoneFreeSlope0` a `zoneFreeSlope1`): ahí lo que haga al romper es suyo. Y solo
        /// donde su FONDO ES EL FALSO (lecho 0 = suelo de verdad más hondo que el parche): donde el fondo real entra (la subida
        /// a la orilla) su geometría es la de verdad y asomera y rompe por su cuenta (medido: atada también ahí, el vuelco
        /// llegaba un 19 % de playa tarde en `ApicFluidRollo`).
        /// 0 = sin relajación de zona (solo la franja del borde).
        /// MEDIDO (`ApicFluidFollowsSea`, mar de 2 m sobre tanque de 0,5 m, rms de la diferencia con la ola de fuera; sin
        /// relajación 142 %): la VERTICAL es la que lleva la cota; relajar la horizontal entera hacia la velocidad de
        /// superficie de fuera deja la ola baja (0,72 a, 35 % con 40/s: esa velocidad repartida por un fondo falso no mueve
        /// el agua que hace falta), y sin nada de horizontal se dispara (80/s). Con `zoneRelaxHorizontal` 0,15: 22 % con 80
        /// por periodo, 18 % con 120; diverge con 0,72 de relajación por paso (estable con 0,48): ver `kZoneRelaxMaxPerStep`.
        float zoneRelaxRate = 0.0f, zoneRelaxHorizontal = 0.15f, zoneFreeSlope0 = 0.25f, zoneFreeSlope1 = 0.45f;
        /// EL REMUESTREO (16-11, Andoni: "una burbuja se genera cuando el agua baja ... en línea"): donde el agua se estira las
        /// partículas se separan y una celda DENTRO del agua bajaba de densidad 0,5: `P_MARK` la hacía aire (presión 0), una
        /// burbuja que no existe, y se dibujaba (medido en `ApicFluidMatchesSea`: hasta 7 celdas y 86 nodos del dibujo en una
        /// ola que no rompe). SIMÉTRICO, para no meter ni quitar agua: una celda de agua que no toca el aire con menos de 5/8 de
        /// sus partículas recibe hasta 3/4 (velocidad y C de la rejilla); con más de 10/8 se quitan las que pasan de ahí.
        /// Solo añadir sube el volumen sin control (+21 % de partículas).
        /// Ni se quita junto al aire ni junto a un SÓLIDO (paredes, lecho): allí se amontonan por geometría y quitarlas movía el
        /// agua quieta (`ApicFluidBody` sin esfera 0,06 → 1,19 m/s). Así, medido 16-11: burbujas 0 (física y dibujo) en
        /// `MatchesSea`, `Body` 0,062 m/s, `SeaTile` sin energía de la nada. Vigilar: partículas +8 % en 2 min (sin él +4,9 %) y
        /// cresta 1,24 a. `APIC_RESAMPLE=0|1|a|m` para A/B (manda sobre esto).
        bool resample = true;
        /// THE MASS-CONSERVING RESAMPLING: particles carry their MASS (`x.w`); where sampling stretches, one
        /// SPLITS into two halves (no water created), where it crowds, one MERGES with another (none destroyed).
        /// See `ApicFluidMassConserved`. With it the level is driven by the border VALVE both ways
        /// (`LevelLoop::drive`). Requested by nested levels (`LiquidLevels`).
        /// ⚠️ NOT default: with TALL CELLS it loses mass at the band floor. `APIC_RESAMPLE=c` (A/B). See docs/history/2026-11-20-apic-fluid-changes.md
        bool resampleConserve = false;
        /// LA REJILLA DE CELDAS ALTAS (20-11, paso 1 del agua fina en todas partes; Chentanez y Müller 2011): por columna, una
        /// banda de `tallCellBand` celdas finas alrededor de la superficie (con partículas) y UNA celda alta del lecho a la banda
        /// (sin partículas, velocidad lineal en vertical). 0 = la rejilla uniforme de siempre. Test `ApicFluidTallCell`: tiene
        /// que verse IGUAL que la uniforme (Andoni: "igual o mejor que ahora"). (Aún sin efecto: en curso.)
        int tallCellBand = 0;
        /// EL REMUESTREO SIN PERDER AGUA (19-11, `ApicFluidGameLevel`): con esto, `P_THIN` solo quita lo que `P_EMIT` añadió
        /// desde que se encendió. Quitar donde se apiña también quita agua COMPRIMIDA (masa perdida): la franja del juego se
        /// hundía 2,5-5 cm y el lazo del nivel se saturaba. Pero quitar sin tope es lo que borra el relieve congelado
        /// (`SeaTile`) y las burbujas (`CalmFoam`), así que no va siempre: lo enciende `LevelLoop` cuando el nivel BAJA.
        /// `APIC_THIN_BUDGET=0|1` manda (A/B).
        bool thinBudget = false;
        /// EL MANDO DE MASA (19-11, `ApicFluidGameLevel`: la franja con olas quedaba con −1,8 % de partículas = −2 cm): metros de
        /// NIVEL por segundo que se añaden (> 0: rellena las celdas de dentro por debajo de 7/8) o se dejan quitar de más (< 0). Con
        /// `thinBudget`. Lo pone `LevelLoop`, proporcional al error (un todo-o-nada oscilaba ±6 % de partículas).
        float massRate = 0.0f;
        /// UN NIVEL ENTERO INTEGRADO (21-11, opción C): todas las columnas en la forma integrada desde el arranque, sin partículas ni presión
        /// 3D y sin conversiones (el paso cuesta por columna). El criterio sigue marcando dónde hace falta 3D (`kPartFlags`): lo resuelve un
        /// nivel hijo 3D (`LiquidLevels`). Sus caras 3D llevan el perfil de la columna (lo que leen los hijos, la siembra y el retorno).
        bool integratedOnly = false;
        /// LA COTA DEL DIBUJO por columna (`kPartDrawEta`/`kPartDrawMask`, en `P_ETA`): donde cruza 0,5 el campo que se pinta. La piden quienes
        /// dibujan y nadan en él con niveles (`LiquidLevels`); sin pedirla, ni un ciclo más.
        bool drawEta = false;
        /// LA VELOCIDAD DE PARTIDA de cada partícula sembrada (en m/s, de su posición local); vacía = en reposo. Para los tests (una ola
        /// progresiva en un tanque periódico).
        std::function<glm::vec3(const glm::vec3&)> seedVelocity;
    };
    /// Cada cuántos pasos mira el criterio del nivel integrado dónde no basta (`P_FORM`; lo lento: la cota media y la ola local).
    static constexpr int kFormEvery = 4;
    /// Vueltas rojo-negro de la presión no hidrostática de la forma integrada por paso (arranca de la del paso anterior).
    static constexpr int kIntNhIters = 8;
    /// Partes por columna de `surface()` (ver `apic_fluid.comp`: 0..11 lo de siempre, 12..25 la forma integrada).
    static constexpr int kSurfParts = 29;
    /// Índices de esas partes que leen otros (lo mismo que `S_*` en el shader).
    static constexpr int kPartForm = 12, kPartQx = 13, kPartUx = 17, kPartUz = 18, kPartFlags = 19, kPartDrawEta = 24, kPartDrawMask = 25, kPartDepth = 26,
                         kPartSoil = 27,   ///< (27-11) el agua que guarda el SUELO bajo la columna (m de lámina, `setWeatherMap`)
                         kPartSnow = 28;   ///< (27-11) la NIEVE sobre la columna (m de agua equivalente): cuaja con la nevada, se funde con °C
    /// Por debajo de tantas celdas de fondo el 3D no resuelve la vertical: la columna va integrada (lo mismo que `kMin3DCells` del shader).
    /// 5: the compression correction measures density in cells whose kernel sees neither bed nor surface
    /// (`kernelClear`: ~5 cells deep); with fewer there are none. Integrated has no such problem.
    static constexpr float kMin3DCells = 5.0f;
    /// Tope de la relajación de zona por PASO (rate·dt): medido estable 0,48, diverge 0,72; con margen.
    static constexpr float kZoneRelaxMaxPerStep = 0.3f;
    /// El campo de AIREACIÓN por nodo (fracción 0..1, ponderada por la presencia) vive en `field()` a partir de este
    /// índice (en floats): la superficie lo muestrea como atributo (`IsoSurface::Grid::attributeOffset`).
    int aerationOffset() const { return m_numNodes; }
    /// Con la aireación parada no se gana gas (el que hay se va con su vida media): para el ASENTAMIENTO de un líquido
    /// recién sembrado, cuyo movimiento no es un desgarro de verdad (14-11: la franja salía blanca entera al nacer).
    void setAerationActive(bool on) { m_aerationOn = on; }

    /// Un sólido que se mueve y empuja el agua (un cuerpo, el jugador): esfera en coordenadas locales.
    struct Sphere { glm::vec3 center; float radius; glm::vec3 velocity; };
    static constexpr int kMaxSpheres = 16;
    /// (05-12) UN CASCO que se mueve (un barco, cualquier cuerpo con `RigidBody::hull`): sólido rígido dado por un MAPA en su marco — por
    /// columna (x, z) de su planta, la cota de abajo y la de arriba de lo que desplaza (`HullSolidMap`, `Physics/Fluid/HullSolid.h`). El agua
    /// no entra, toma en su borde la velocidad del sólido (v + ω × r) y las partículas que caen dentro salen por la cara más cercana.
    struct HullSolid {
        glm::vec3 position{ 0.0f };    ///< origen del marco del cuerpo, en coordenadas locales del líquido
        glm::vec4 rotation{ 0, 0, 0, 1 };   ///< cuaternión (x, y, z, w) del marco del cuerpo a los ejes del líquido
        glm::vec3 velocity{ 0.0f };    ///< del punto `position`
        glm::vec3 angularVel{ 0.0f };  ///< rad/s, ejes del líquido
        glm::vec2 mapOrigin{ 0.0f };   ///< (x, z) del cuerpo de la esquina del texel (0, 0)
        float     cell = 0.0f;         ///< lado del texel (m)
        int       nx = 0, nz = 0;
        const std::vector<glm::vec4>* map = nullptr;   ///< nx·nz: (y abajo, y arriba, distancia al borde de la planta, ángulo de esa salida); vacío: abajo > arriba
    };
    static constexpr int kMaxHulls = 4;
    static constexpr int kMaxHullTexels = 16384;   ///< entre todos los cascos de un nivel
    /// Lo que ocupa en `uSolid` (vec4): 2 por esfera, 1 de cuenta, 6 por casco, los mapas.
    static constexpr int kHullBase = 2 * kMaxSpheres, kHullHeader = 6;
    static constexpr int kSolidSlots = kHullBase + 1 + kMaxHulls * kHullHeader + kMaxHullTexels;

    struct ParticleState { glm::vec3 x; glm::vec3 v; float m = 1.0f; };   ///< m = masa (1 = la nominal)

    ApicFluid() = default;
    ~ApicFluid() { shutdown(); }
    ApicFluid(const ApicFluid&) = delete;
    ApicFluid& operator=(const ApicFluid&) = delete;

    bool init(RHI::Device* dev, const Config& cfg);
    void shutdown();

    /// Lo que empuja el agua desde fuera, por frame (antes de `step`). `windAccel`: aceleración de
    /// la capa de superficie (m/s², x y z locales) = esfuerzo del viento / (ρ agua · dx).
    void setForcing(const glm::vec2& windAccel, const std::vector<Sphere>& spheres, const std::vector<HullSolid>& hulls = {});
    int  hullCount() const { return m_numHulls; }
    /// LA PRESIÓN tal como la deja el último paso (Pa manométricos por celda, `numCells`; la del aire es la del viento) y el tipo de cada celda
    /// (0 aire, 1 agua, 2 sólido). Bloqueante: para los tests (en el juego, `LiquidLevels` la lee sin parar el frame: ver `pressureScale`).
    bool readPressure(std::vector<float>& pa, std::vector<uint32_t>* types = nullptr);
    /// Lo guardado por celda es p·dt/ρ (lo que resta la proyección a la velocidad): por esto se multiplica para Pa.
    float pressureScale() const { return 1025.0f / m_cfg.dt; }
    RHI::BufferHandle pressureCells() const { return m_pressure; }
    RHI::BufferHandle cellTypes() const { return m_count; }   ///< [cuentas | tipo]: el tipo desde `numCells`
    /// LAS OLAS QUE ENTRAN POR EL BORDE ABIERTO (21-11): de la lista `packed` (2 vec4 por ola: (kx, kz, ω, a), (fase, λ, -, -), ejes del
    /// mar, amplitud de aguas hondas), las de λ en [lambdaMin, lambdaMax) se suman a lo que da la fuente (cota y velocidad, teoría lineal
    /// con el calado de aquí). `t` = la hora del mar cuando el tiempo simulado de ÉSTE era 0 (s; la GPU le suma el suyo paso a paso, ver
    /// `lib/sea_waves.glsl`); `toSea` = de las coordenadas de aquí al marco de la lista. Una vez por frame (Vulkan).
    /// `lambdaMax ≤ lambdaMin` = ninguna.
    static constexpr int kMaxSeaWaves = 96;
    void setSeaWaves(const std::vector<glm::vec4>& packed, int count, float lambdaMin, float lambdaMax, float t, const glm::vec2& toSea, float gravity);
    /// EL VIENTO COMO PRESIÓN DEL AIRE sobre la superficie (lo que levanta olas): `windMS` en x y z
    /// locales; `sheltering` = s de Jeffreys (ver `AirOnWater::kShelter`); `phillips` = amplitud de las ráfagas en ρa·u*².
    void setWind(const glm::vec2& windMS, float sheltering = (float)AirOnWater::kShelter, float phillips = (float)AirOnWater::kPhillips);

    /// EL AGUA DE FUERA por el borde abierto: `source` (p. ej. el azulejo de mar, periódico en x y z)
    /// manda su velocidad en una franja de `width` m junto a los bordes no periódicos. Marco: un punto de aquí cae en la fuente en xz_f = R(θ)·xz/scale + offset,
    /// y_f = y/scale + yOffset; la velocidad vuelve girada y ×√scale (Froude). `nullptr` la quita.
    /// La fuente tiene que dar su paso ANTES que éste en cada frame.
    /// La franja usa el perfil de Jacobsen (0 dentro, 1 en el borde); el agua que falta entra por el
    /// borde hasta la cota de la fuente y la que sale se retira (BORDE ABIERTO).
    struct Inflow { float width = 0.0f, angle = 0.0f, scale = 1.0f, yOffset = 0.0f; glm::vec2 offset{ 0.0f }; };
    /// La fuente puede ser periódica (el azulejo de mar) o con paredes (20-11: el GRUESO que contiene a un fino, niveles anidados;
    /// `offset` = el origen de este en el grueso, `scale` 1): su campo 3D tal cual en la franja.
    void setInflow(const ApicFluid* source, const Inflow& in);
    /// LA MISMA ENTRADA, pero desde un nivel PROMEDIADO EN LA VERTICAL (`WaterColumns`, el mar): una cota y una velocidad
    /// por columna de ESTE líquido. Nada de olas aquí: si la fuente trae una, entra; lo que haga después es de este solver.
    /// `width` = ancho de la franja (m). `width` ≤ 0 la quita.
    void setInflowColumns(float width, bool gpuFed = false);
    /// NESTED LEVELS: this liquid (the FINE one) takes its inflow from the COARSE one containing it, on the
    /// GPU (`fluid_nest_feed.comp`): the surface, the column's MEAN horizontal velocity and the vertical
    /// under the surface, to its inflow columns (A/B `APIC_NEST_UMEAN=0`: horizontal under the surface).
    /// `originInCoarse` = its origin in the coarse one's local coordinates. Requires
    /// `setInflowColumns(ancho, true)`. Called between steps (outside `step`).
    void feedFrom(RHI::Context* ctx, const ApicFluid& coarse, const glm::vec3& originInCoarse);
    /// Cada frame, antes de `step` (nx·nz, índice k·nx + i). `eta`: cota de la superficie en m desde el fondo del parche
    /// (por debajo del lecho = seco). `vel`: (u, vertical EN LA SUPERFICIE, w).
    void updateInflowColumns(const std::vector<float>& eta, const std::vector<glm::vec3>& vel);
    RHI::BufferHandle faces() const { return m_faces; }

    /// LA FUERZA DE MAREA (20-11, punto 12: las mareas salen del propio líquido, no de una cota escrita): una ACELERACIÓN de
    /// cuerpo uniforme (m/s², ejes del parche) que se suma a la gravedad en cada paso. La da quien sabe dónde están la Luna y el
    /// Sol (`World::Water::tideAccelAt`, el mismo potencial que `oceanTideAt`): en una cuenca, el agua se inclina hasta a/g.
    void setBodyAccel(const glm::vec3& a);
    /// (27-11) EL AGUA QUE ENTRA O SALE POR ARRIBA en las columnas INTEGRADAS: `rain` (m/s de lámina, en todas), `evap` (m/s, donde hay
    /// agua) — las dos solo donde el lecho queda sobre `restLocal` (la cota de reposo, local: en tierra) — y hasta 4 fuentes `src` = (x, z
    /// locales, radio, ritmo m/s; < 0 sumidero). Lo que hacía `ShallowWaterSim` (lluvia, manantial).
    void setSources(float rain, float evap, float restLocal, const glm::vec4* src, int n);
    /// (27-11) EL CLIMA POR SITIO sobre las columnas integradas de tierra: un mapa de `n`×`n` celdas (n ≤ `kWeatherMapSide`, 0 = sin mapa:
    /// la lluvia uniforme de `setSources` y sin infiltración), de `cell` m, con su esquina en `originLocal` (x, z de este nivel). Cada celda
    /// (fila z, columna x): x = LLUVIA (m/s de lámina) · y = NIEVE que cae (m/s de agua; la cuaja el clima, aquí no entra) · z = lo que el
    /// SUELO puede tragar (m/s, conductividad; 0 helado o roca) · w = temperatura (°C). Bilineal entre centros. Con mapa, la lluvia
    /// uniforme no cuenta.
    static constexpr int kWeatherMapSide = 16;
    void setWeatherMap(const glm::vec4* cells, int n, const glm::vec2& originLocal, float cell);
    /// (27-11) LOS VÓRTICES del clima sobre el agua (tornado, tromba): hasta 4, cada uno (x, z locales del eje, radio del núcleo m, viento máximo
    /// m/s con el signo del giro en el marco de aquí: + = de +x hacia −z). Su viento empuja la superficie y su presión baja la levanta
    /// (`apic_fluid.comp`, `vortexStress`/`vortexHead`; el mismo perfil Rankine que `WeatherSystem::vortexWindAt`). `reachCores`: el alcance.
    void setVortices(const glm::vec4* v, int n, float reachCores);
    const glm::vec3& bodyAccel() const { return m_bodyAccel; }

    /// LAS PARTÍCULAS DE AQUÍ SE RELAJAN HACIA LA VELOCIDAD DE `source` (20-11, `fluid_relax_to.comp`) dentro de `rect` (x0, x1, z0,
    /// z1, coordenadas de aquí), con peso `weight` en el interior y bajando a 0 en `taperM` metros hacia el borde; solo donde
    /// `source` tiene agua. `offsetXZ`: de aquí a la fuente (x_f = x + off.x); `yOffset`: y_f = y + esto. Dos usos: el RETORNO de
    /// los niveles anidados (el grueso toma lo del fino en el solape) y la SIEMBRA de un parche nuevo desde el nivel de debajo
    /// (peso 1). Entre pasos (fuera de `step`). Se puede llamar varias veces por frame (un UBO por llamada, `kRelaxRing`).
    /// `seaWaves` (21-11, `lib/sea_waves.glsl`): +1 suma las olas del mar de AQUÍ (`setSeaWaves`: sembrar un nivel nuevo con su octava),
    /// −1 quita las de la FUENTE (el retorno al padre, que no las resuelve), 0 nada.
    /// (`keepLand`: en TIERRA no se toca nada — el retorno de un hijo, 27-11: el padre lleva su propia agua de lluvia, ver `fluid_relax_to`.)
    void relaxTo(RHI::Context* ctx, const ApicFluid& source, const glm::vec2& offsetXZ, float yOffset, const glm::vec4& rect,
                 float taperM, float weight, int seaWaves = 0, bool keepLand = false);
    static constexpr int kRelaxRing = 32;

    /// ASIENTA el agua recién sembrada: `steps` pasos con amortiguación global fuerte, sin viento ni
    /// cuerpos, y el reloj vuelve a 0. Sin esto, el reparto con jitter de la siembra se reacomoda y ese
    /// movimiento sigue dando vueltas en un dominio sin pérdidas (un azulejo): ~2 cm de "Hs" en calma.
    /// Lo graba en frames propios (como `readParticles`).
    void settle(int steps = 200);

    /// Graba `steps` pasos en `ctx` (fuera de un render pass). Cada paso son ~10 + 2·iteraciones
    /// dispatches: quien llama reparte los pasos entre frames (`dispatchesPerStep`).
    void step(RHI::Context* ctx, int steps = 1);
    int  dispatchesPerStep() const {
        if (m_cfg.integratedOnly) return 3 + 1 + 7 + 2 * kIntNhIters;
        const bool lazo = m_cfg.pressureTolPerS > 0.0f;
        const int mg = !m_mg ? 0 : 2 + (m_cfg.pressureMgPcg ? m_mg->dispatchesPcg(m_cfg.pressureMgCycles) : m_mg->dispatchesPer(m_cfg.pressureMgCycles));
        const int it = lazo ? m_cfg.pressureItersMax : m_cfg.pressureIters;
        const int tmg = m_tallMg ? kTallMgCycles * (2 + m_tallMg->dispatchesPer(1)) : 0;
        const int forms = 0;
        return 19 + ((lazo || m_cfg.measureResidual) ? 1 : 0) + mg + 2 * it + (m_hasTall ? 2 * kTallPre * (kTallMgCycles + 1) + tmg + 2 * it + 2 : 0) + forms;
    }
    struct PressureResidual { float worst = 0, mean = 0, rhsWorst = 0; uint32_t cells = 0; int worstCell = -1; };   ///< ver `readPressureResidual`
    /// Las iteraciones de presión del próximo paso (las del lazo cerrado, o las fijas) y el último residuo que llegó.
    int  pressureIterations() const { return m_cfg.pressureTolPerS > 0.0f ? m_iters : m_cfg.pressureIters; }
    const PressureResidual& lastPressureResidual() const { return m_lastResid; }

    /// Campo de DENSIDAD en los nodos (≈ 1 dentro, 0 fuera) para dibujar la superficie: nodos
    /// `fieldDims()` (x más rápido, z periódico), separados `dx`. Fuera del paso: se llama al dibujar.
    void buildField(RHI::Context* ctx);
    RHI::BufferHandle field() const { return m_field; }
    glm::ivec3 fieldDims() const { return { m_cfg.nx + (m_cfg.periodicX ? 0 : 1), m_cfg.ny + 1, m_cfg.nz + (m_cfg.periodicZ ? 0 : 1) }; }
    /// Cota de la superficie por columna (nx·nz floats, índice k·nx + i, m desde el fondo del parche):
    /// lo que la física de cuerpos y los tests leen del agua.
    RHI::BufferHandle surface() const { return m_surface; }
    /// `parts` > 1 (tests): también lo que va detrás — presión del aire, suelo de la banda (celdas altas), superficie lenta.
    bool readSurface(std::vector<float>& eta, int parts = 1);
    /// EL NIVEL INTEGRADO: sus columnas y las que piden un nivel 3D más fino (`P_FORM`), leído SIN esperar a la GPU (unos frames de retraso).
    struct FormCounts { int cols3D = 0, colsInt = 0, colsRefine = 0, conversions = 0; };
    const FormCounts& formCounts() const { return m_forms; }
    bool integratedOnly() const { return m_cfg.integratedOnly; }
    /// Para tests: lo que tienen las columnas de entrada (`setInflowColumns`): cota (nx·nz) y velocidad (3 por columna).
    bool readInflowColumns(std::vector<float>& eta, std::vector<float>& vel);
    /// EL FONDO DE LA REJILLA SE MUEVE (20-11, "todo tiene que ser móvil"): la rejilla 3D sube `rows` filas (< 0 baja) sobre la
    /// celda alta de debajo (lecho < 0). Las partículas, la superficie, la banda y la celda alta se rehacen; `baseY()` sube.
    /// `inFrame`: el frame abierto de quien llama (se graba en él); nullptr = uno propio (fuera de un frame: tests).
    bool shiftGrid(int rows, RHI::Context* inFrame = nullptr);
    /// Cuánto ha subido la rejilla desde `init` (m): lo que el dibujo y las lecturas tienen que sumar a y local.
    double baseY() const { return m_baseY; }
    /// La REGLA del fondo móvil (por física): con la superficie media en y local, lo mantiene `needDepthM` por debajo (~λ/2 de la
    /// ola dominante más la banda), con histéresis. Devuelve las filas desplazadas (0 = nada).
    int followSurface(double meanSurfLocal, double needDepthM, int hysteresisRows = 4, RHI::Context* inFrame = nullptr);
    /// EL RESIDUO de la presión del último paso (con `Config::measureResidual`), en fracción de VOLUMEN por paso: lo que
    /// cada celda de agua gana o pierde porque las iteraciones no llegaron. `worst`/`mean` frente a `rhsWorst` (el de antes
    /// de iterar) dicen cuánto quitó la presión.
    bool readPressureResidual(PressureResidual& out);
    /// LA MASA, POR FUENTE (19-11): partículas acumuladas desde el arranque que mete el borde abierto, añade y quita el remuestreo, y
    /// salen por el borde; y el presupuesto del remuestreo (`Config::thinBudget`). Para los tests (espera a la GPU).
    struct MassCounters { int64_t edgeIn = 0, resampleAdd = 0, resampleRemove = 0, edgeOut = 0, budget = 0; double tallCredit = 0.0, tallLost = 0.0, tallSeeded = 0.0; };   ///< `tallCredit`: masa guardada por las celdas altas (`uLive.y`)
    bool readMassCounters(MassCounters& out);
    /// Para TESTS: la pila de huecos libres (cima y entradas), para ver si casa con las partículas muertas.
    bool readFreeList(int& top, std::vector<int32_t>& entries);
    /// Para el BANCO DE VERIFICACIÓN: las caras de velocidad (u | v | w, tras la proyección) y los tipos
    /// de celda (0 aire · 1 líquido · 2 sólido). Con eso la CPU mide la divergencia que dejó la presión.
    bool readGrid(std::vector<float>& faces, std::vector<uint32_t>& cellTypes);
    /// Para los tests: el campo de densidad que se DIBUJA (`buildField` + copia; `fieldDims()`, x más rápido). Con
    /// `withAeration`, detrás va la aireación de cada nodo (la que pinta la espuma; desde `aerationOffset()`).
    bool readField(std::vector<float>& field, bool withAeration = false);

    /// Copia las partículas a la CPU (dos frames: copia + espera). Para tests y muestreo.
    bool readParticles(std::vector<ParticleState>& out);

    int particleCount() const { return m_numParticles; }
    double simTime() const { return m_time; }
    /// El próximo `step` reordena las partículas (`Config::sortEvery`): cuesta más (quien reparte el trabajo por frames lo prevé).
    bool sortsNextStep() const { return m_sort && m_sinceSort + 1 >= m_cfg.sortEvery; }
    const Config& config() const { return m_cfg; }
    /// La corrección de la deriva de volumen (`Config::densityGain`) en caliente: la pone `LevelLoop`.
    void setDensityGain(float g) { if (g == m_cfg.densityGain) return; m_cfg.densityGain = g; if (m_dev && RHI::valid(m_params)) uploadParams(); }
    /// El presupuesto del remuestreo (`Config::thinBudget`) en caliente: lo pone `LevelLoop`.
    void setThinBudget(bool on) { if (on == m_cfg.thinBudget) return; m_cfg.thinBudget = on; if (m_dev && RHI::valid(m_params)) uploadParams(); }
    /// ¿Remuestreo que conserva el agua? (`Config::resampleConserve`, o `APIC_RESAMPLE=c`).
    bool conservesMass() const {
        static const char e = std::getenv("APIC_RESAMPLE") ? std::getenv("APIC_RESAMPLE")[0] : '-';
        return e == 'c' || (e == '-' && m_cfg.resampleConserve);
    }
    void setMassRate(float mps) { if (mps == m_cfg.massRate) return; m_cfg.massRate = mps; if (m_dev && RHI::valid(m_params)) uploadParams(); }

    /// EL NIVEL MEDIO EN LAZO CERRADO (15-11): un líquido de partículas se COMPRIME despacio (medido en `ApicFluidMatchesSea`:
    /// −9,7 cm de superficie en 2 min con las partículas vivas subiendo un 6,7 %: no se pierde agua, se apiña). Una
    /// `densityGain` fija no tiene punto bueno (0: −9,7 cm; 0,003: +1,8 cm; 0,02: +3,7 cm y crestas de más): lo que se comprime
    /// depende del oleaje. Así que se mide el error del nivel medio (superficie − el de fuera) y la ganancia se mueve para
    /// llevarlo a 0 (PI, acotada). Lo usan la franja del juego y su test: el MISMO lazo.
    struct LevelLoop {
        double kp = 0.25, ki = 0.02;          ///< ganancia por m de error, y su integral (por m·s)
        float  gainMax = 0.02f;
        double integ = 0.0;
        /// EL SEGUNDO MANDO, LA MASA (19-11, medido por fuente en `ApicFluidGameLevel` con `readMassCounters`): la franja con olas
        /// no se comprime más, le FALTAN partículas (−1,8 % = −2 cm): el borde mete ~+1 000 netas cada 10 s y el remuestreo libre se
        /// come 4 000-6 000 en cuanto el error salta por encima de 0. DE SERIE: por debajo de `budgetBelowM` el remuestreo solo
        /// quita lo que añadió (`Config::thinBudget`), suelto al volver a 0. RELLENO PROPORCIONAL (`massGain` > 0, A/B
        /// `APIC_MASS_GAIN`): `Config::massRate` = −massGain · (error filtrado, τ `massTauS`) / τ. Con el presupuesto siempre puesto
        /// deja `GameLevel` 6/6 (peor 1,9 cm), pero `CalmFoam` 37×1 m con mar de fondo de 20 cm pinta espuma (17 columnas, una gota
        /// a 2,5 m/s): quitar donde se apiña es lo que evita los tirones de presión, y retener/añadir los da. Abierto.
        double budgetBelowM = 0.005, massTauS = 5.0, massGain = 0.0;
        double errSmooth = 0.0;
        bool   thinBudget = false;
        float  massRate = 0.0f;
        /// `levelErrM` = nivel medio − el que debería (m; < 0 = bajo); `dt` en s. Devuelve la `densityGain` a poner.
        float update(double levelErrM, double dt) {
            const double e = -levelErrM;                       // bajo → más corrección
            integ = std::clamp(integ + e * dt, 0.0, (double)gainMax / std::max(ki, 1e-9));
            errSmooth += (levelErrM - errSmooth) * std::clamp(dt / massTauS, 0.0, 1.0);
            static const double s_massGain = std::getenv("APIC_MASS_GAIN") ? std::atof(std::getenv("APIC_MASS_GAIN")) : -1.0;
            const double mg = s_massGain >= 0.0 ? s_massGain : massGain;
            massRate = (float)(-mg * errSmooth / massTauS);
            if (mg > 0.0) thinBudget = true;   // el relleno va con el presupuesto siempre puesto (lo medido)
            else if (levelErrM < -budgetBelowM) thinBudget = true; else if (levelErrM > 0.0) thinBudget = false;
            return (float)std::clamp(kp * e + ki * integ, 0.0, (double)gainMax);
        }
        /// The two controls: compression (`densityGain`) and mass (`thinBudget`, `massRate`). With mass-conserving
        /// resampling (`conservesMass`) mass is ALWAYS set by this loop, proportional and both ways (the open
        /// border only adds). In that mode compression has its OWN measure (the mean of deep cells, on the GPU,
        /// see `P_DIV`): fixed `densityGain` (A/B `APIC_COMP_GAIN`), not the level PI — two controls on the
        /// level fight each other. See docs/history/2026-11-20-apic-fluid-changes.md
        double compressionGain = 0.01;
        /// And mass through the BORDER VALVE (see `valveSpeed` in the shader): the missing level rate, PI,
        /// given by the open border as mean normal velocity (water enters or leaves through it; none created or
        /// removed inside). `valveTauS` with integral `valveTiS` (A/B `APIC_VALVE_TAU`, `APIC_VALVE_TI`): 5/20 s
        /// holds ±5 mm without oscillating (the 37 m seiche is ~25 s). Integral bounded (`massIntegMaxM` m·s).
        double valveTauS = 5.0, valveTiS = 20.0, massInteg = 0.0, massIntegMaxM = 0.05 * 20.0;
        /// SIN INTEGRAR mientras el nivel se asienta (22-11, `LiquidLevelsSeaWaves` 3D): el padre recién sembrado nace +0,24 m alto, el
        /// integral se cargaba a −0,7 m·s en esos segundos y luego METÍA agua 60 s con el hijo ya por encima (+10 cm a los 200 s, la ola
        /// al 58 %). Mientras `freezeIntegral`, el integral se queda a 0 (manda la proporcional, que el asentamiento hace rápida).
        bool freezeIntegral = false;
        float drive(ApicFluid& f, double levelErrM, double dt) {
            float g = update(levelErrM, dt);
            if (f.conservesMass()) {
                static const double s_cg = std::getenv("APIC_COMP_GAIN") ? std::atof(std::getenv("APIC_COMP_GAIN")) : -1.0;
                g = (float)(s_cg >= 0.0 ? s_cg : compressionGain);
                // (El `static` es SOLO el A/B por entorno: con el valor del miembro dentro, el primer lazo fijaba el de todos — 21-11.)
                static const double s_vtEnv = std::getenv("APIC_VALVE_TAU") ? std::atof(std::getenv("APIC_VALVE_TAU")) : -1.0;
                const double s_vt = s_vtEnv > 0.0 ? s_vtEnv : valveTauS;
                massInteg = freezeIntegral ? 0.0 : std::clamp(massInteg + errSmooth * dt, -massIntegMaxM, massIntegMaxM);
                static const double s_viEnv = std::getenv("APIC_VALVE_TI") ? std::atof(std::getenv("APIC_VALVE_TI")) : -1.0;
                const double s_vi = s_viEnv > 0.0 ? s_viEnv : valveTiS;
                massRate = (float)(-(errSmooth + massInteg / s_vi) / s_vt);
                static const char* s_force = std::getenv("APIC_VALVE_FORCE");   // (diagnóstico: ritmo fijo de la válvula, m/s)
                if (s_force) massRate = (float)std::atof(s_force);
            }
            f.setDensityGain(g); f.setThinBudget(thinBudget); f.setMassRate(massRate);
            return g;
        }
    };

private:
    void dispatchPass(RHI::Context* ctx, int pass, int color, uint32_t threads);

    RHI::Device* m_dev = nullptr;
    Config m_cfg;
    int m_numParticles = 0;
    int m_perCellSeeded = 8;
    std::vector<float> m_bandFloor;   ///< el suelo de la banda por columna (celdas altas, `Config::tallCellBand`; 0 = sin)
    bool m_hasTall = false;           ///< alguna columna sigue por debajo de la rejilla (lecho < 0): la CELDA ALTA colapsada
    static constexpr int kTallPre = 4;   ///< pasadas rojo-negro de la celda alta por vuelta (antes de la presión 3D; dos tandas)
    /// Rounds (red-black + 2D multigrid barotropic correction, `m_tallMg`) per step; A/B `APIC_TALL_MG=<n>`.
    /// Over-relaxation 1.3: the multigrid default 1.8 DIVERGES with this near-singular operator
    /// (`GridMultigrid2D`). See docs/history/2026-11-20-apic-fluid-changes.md
    static constexpr int kTallMgCycles = 1;
    std::unique_ptr<Renderer::GpuGridMultigrid> m_tallMg;   ///< la corrección barotrópica de la celda alta (nx × 1 × nz)
    void tallBarotropic(RHI::Context* ctx);
    bool readFloats(RHI::BufferHandle src, size_t count, std::vector<float>& out);   ///< copia a la CPU (espera a la GPU)
    RHI::OwnedPipeline m_nestPipe{}; RHI::OwnedBuffer m_nestUbo{};   ///< `feedFrom` (niveles anidados)
    RHI::OwnedBuffer m_seaWavesUbo{};   ///< `setSeaWaves` (vacío = ninguna)
    RHI::OwnedPipeline m_relaxPipe{}; RHI::OwnedBuffer m_relaxUbo[kRelaxRing]{}; int m_relaxNext = 0;   ///< `relaxTo`
    glm::vec3 m_bodyAccel{ 0.0f };   ///< `setBodyAccel` (la marea)
    float     m_rain = 0.0f, m_evap = 0.0f, m_restLocal = 1e9f;   ///< `setSources`
    glm::vec4 m_src[4]{};
    glm::vec4 m_vort[4]{};
    int       m_vortCount = 0;
    float     m_vortReach = 14.0f;
    glm::vec4 m_wxGrid{0.0f};                              ///< `setWeatherMap`: x0, z0 locales, celda, lado (0 = sin mapa)
    std::vector<glm::vec4> m_wx;                           ///< sus celdas
    int       m_srcCount = 0;
    int    m_shiftRows = 0;    ///< filas del desplazamiento en curso (`shiftGrid`, `P_SHIFT`); 0 el resto del tiempo
    double m_baseY = 0.0;      ///< cuánto ha subido la rejilla en el mundo desde `init` (m): y_mundo = y_local + esto
    double m_time = 0.0;
    RHI::OwnedPipeline m_pipe{};
    void bindAll(RHI::Context* ctx);
    void uploadParams();

    // Un UBO por pase + el segundo color del remuestreo (quitar), el de la presión y la segunda capa de la extrapolación.
    // Un UBO por pase (25) + los colores de más: presión 1, extrapolación 1, quitar/juntar 1, 2 y 3.
    // + la forma integrada (21-11): sus dos pases y los colores de más del paso integrado (2, 3, 4, 7, 8, 9, 10, 12).
    static constexpr int kPassUbos = 51;
    RHI::OwnedBuffer m_params{}, m_passUbo[kPassUbos]{}, m_particles{}, m_accum{}, m_faces{},
                      m_count{} /* [cuentas | tipo] */, m_pressure{} /* [presión | lado derecho | φ] */,
                      m_bed{}, m_state{}, m_nodeAcc{}, m_field{}, m_solids{}, m_surface{}, m_free{}, m_sdfAcc{};
    int m_numNodes = 0;   ///< nodos del campo (la aireación va detrás, ver `aerationOffset`)
    bool m_aerationOn = true;
    int m_seeded = 0;             ///< partículas vivas al sembrar (el resto del buffer son huecos libres)
    glm::vec2 m_wind{ 0.0f };
    glm::vec4 m_air{ 0.0f };
    float m_dampAll = 0.0f;
    const ApicFluid* m_inSrc = nullptr;
    RHI::OwnedBuffer m_inColVel{}, m_inColSurf{};   ///< la fuente de columnas (`setInflowColumns`)
    float m_inColWidth = 0.0f;
    Inflow m_in;
    int m_numSpheres = 0;
    int m_numHulls = 0;
    std::unique_ptr<Renderer::GpuGridMultigrid> m_mg;   ///< la presión por multigrid (`Config::pressureMgCycles`)
    std::unique_ptr<Renderer::GpuCellSort> m_sort;      ///< el orden por celda (`Config::sortEvery`)
    RHI::OwnedBuffer m_particlesAlt{};                 ///< el otro buffer de partículas (se intercambian al ordenar)
    int m_sinceSort = 0;
    // EL LAZO DE LAS ITERACIONES: el residuo de cada `step` se copia a un hueco del anillo y se lee cuando su fence salta.
    struct ResidSlot { RHI::OwnedBuffer buf{}; RHI::FenceHandle fence{}; bool pending = false; int iters = 0; };
    static constexpr int kResidRing = 4;
    ResidSlot m_resid[kResidRing];
    int m_residNext = 0;
    int m_iters = 40;
    PressureResidual m_lastResid;
    bool m_fieldFresh = false;   ///< el campo suave (`uNodeAcc`) está al día con las partículas (ver `step`)
    /// Per-cell counts and types (from the previous P2G) are NOT valid after creating the liquid or
    /// shifting the grid: that step neither emits nor resamples (the border would see its cells empty and
    /// refill them all).
    bool m_countsStale = true;
    void pollResidual(RHI::Context* ctx);
    void queueResidual(RHI::Context* ctx, int iters);
    // EL NIVEL INTEGRADO: los contadores (`uForm`) a la CPU, en anillo, sin esperar.
    ResidSlot m_formRb[kResidRing];
    int m_formRbNext = 0;
    FormCounts m_forms;
    int m_sinceForm = 0;
    void pollForms(RHI::Context* ctx);
    void queueForms(RHI::Context* ctx);
    void integratedStep(RHI::Context* ctx);
};

} // namespace Haruka::Physics::Fluid
