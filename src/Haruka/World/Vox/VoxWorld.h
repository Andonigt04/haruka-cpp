#pragma once

#include <glm/glm.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Haruka/World/Vox/CaveSystem.h"
#include "Haruka/World/Vox/IslandSystem.h"

/**
 * @file VoxWorld.h
 * @brief EL CAMPO VOLUMÉTRICO DEL MUNDO: chunks uniformes, creados bajo demanda, donde vive todo lo
 *        que le ha pasado al relieve — las cuevas que trajo el generador y lo que pique el jugador.
 *
 * ⚠️ POR QUÉ CHUNKS Y NO LAS CAJAS DE LAS CUEVAS. Las cajas (`CaveBox`) miden 300-800 m dentro de
 * celdas de 10 km: NO tejan el planeta. Con el campo guardado por caja, picar en una ladera sin cueva
 * no tiene dónde escribir, y picar al borde de una caja corta el túnel contra una pared invisible —
 * la costura. Andoni pidió una sola forma de tocar el mundo y fidelidad sin fallos; las dos cosas
 * exigen que el ALMACENAMIENTO sea uniforme y bajo demanda. Así que:
 *
 *   · `CaveBox` + `planta/perfil/vol` siguen siendo la DEFINICIÓN de una cueva sembrada (lo que se
 *     hornea y lo que se puede pintar a mano).
 *   · Los CHUNKS son el MUNDO: la cueva sembrada es sólo lo que se rasteriza en los chunks que cubre,
 *     y un trazo del jugador escribe en los chunks que toca, existan o no (se crean todo roca).
 *
 * Un chunk es un cubo de `kVoxChunkM` de lado (128 m) con `kVoxN³` vóxeles (32³ → 4 m). Se indexa
 * por (cara del cubo, i, j) en la retícula angular de la cara y por `k` radial desde el radio del
 * planeta, así que dos jugadores que miren el mismo sitio hablan del MISMO chunk sin coordinarse.
 *
 * La costura entre chunks vecinos no existe por construcción: todos los vóxeles salen de la MISMA
 * definición global (cuevas + trazos), y la malla de cada chunk se extrae con un vóxel de delantal
 * muestreado del vecino. `test_vox_seam` pica una esfera a caballo de dos chunks y mide que el campo
 * sea continuo a través del plano.
 */
namespace Haruka::World::Vox {

    inline constexpr double kVoxChunkM = 128.0;  ///< lado del chunk (m), radial exacto
    inline constexpr int    kVoxN      = 32;     ///< vóxeles por lado
    inline constexpr float  kVoxRockM  = 24.0f;  ///< "roca lejos de todo": el mismo tope que satura el PNG

    struct VoxKey {
        int face = 0, i = 0, j = 0, k = 0;
        bool operator==(const VoxKey& o) const { return face == o.face && i == o.i && j == o.j && k == o.k; }
    };
    struct VoxKeyHash {
        size_t operator()(const VoxKey& k) const {
            return ((size_t)k.face * 73856093u) ^ ((size_t)(uint32_t)k.i * 19349663u)
                 ^ ((size_t)(uint32_t)k.j * 83492791u) ^ ((size_t)(uint32_t)k.k * 2654435761u);
        }
    };

    /** @brief Un chunk del campo. `d` > 0 roca, < 0 aire, en metros (distancia con signo aprox.).
     *
     *  ⚠️ DOS CANALES, PORQUE EL TERRENO ES LA BASE. El campo del mundo es
     *  `max(min(terreno, d), a)`: `d` es lo que se QUITA a la roca del terreno (cuevas, picar) y `a`
     *  lo que se le AÑADE (islas, levantar un parapeto). Con un solo canal y `min(terreno, d)` no
     *  hay forma de poner roca donde el terreno dice aire —construir sobre el suelo no hacía nada, y
     *  una isla flotante es exactamente eso—; con un solo canal y un sentinela "neutro" el campo
     *  deja de ser una distancia (la pared se pega a los nodos). Los dos canales son distancias con
     *  signo saturadas, se interpolan bien, y un trazo escribe en los dos (picar quita también lo
     *  añadido; rellenar tapa también lo cavado). `a` vacío = "todo aire" (−kVoxRockM): el caso de
     *  casi todos los chunks, y así no duplica memoria.
     *
     *  ⚠️ LA REJILLA ES LA CELDA (u,v,r), SIN MARCO TANGENTE. La primera versión ponía un marco
     *  `tU/tV` "determinista" en el centro y una rejilla cuadrada de `lado` metros encima: el banco
     *  midió la costura real a 79 m del centro con la rejilla acabando a 63 m — el marco era una
     *  rotación arbitraria y la celda (u,v) de la cara del cubo es un paralelogramo, no un cuadrado.
     *  Cualquier aproximación tangente deja metros de hueco o solape entre vecinos, o sea COSTURA.
     *  Ahora las coordenadas locales SON (u, v, radio): la clave y la rejilla se calculan con la
     *  misma fórmula y coinciden por construcción, hasta el último bit. El vóxel mide 4 m en el
     *  centro de una cara y ~2,8-5,7 m junto a sus aristas; se mide con `metresPerVoxel`. */
    struct VoxChunk {
        VoxKey     key;
        double     u0 = 0.0, u1 = 0.0, v0 = 0.0, v1 = 0.0;   ///< la celda en la cara del cubo
        double     baseR = 0.0;                              ///< radio (m) de la cara INFERIOR
        glm::dvec3 centerDir{0.0, 1.0, 0.0};                 ///< dirección del centro (para culls)
        glm::dvec3 origin{0.0};                              ///< centerDir·baseR: a qué van referidas las mallas
        float      sideU = 0.0f, sideV = 0.0f;               ///< metros reales de la celda en u y en v (medidos)
        /// ⚠️ LOS DOS CANALES SE RESERVAN SÓLO SI HAY ALGO QUE GUARDAR. Vacío = valor neutro (`d`:
        /// roca, `a`: aire). Antes `d` se reservaba siempre: 492 chunks cargados alrededor del
        /// jugador × 131 KB = 64 MB, casi todo roca maciza diciendo "+24" 32 768 veces. Ahora un
        /// chunk sin cueva ni trazo ni isla pesa lo que su cabecera.
        std::vector<float> d;                                ///< kVoxN³ o vacío: lo quitado (cuevas, picar)
        std::vector<float> a;                                ///< kVoxN³ o vacío: lo añadido (islas, construir)
        bool edited = false;                                 ///< tiene trazos (se guarda en la partida)
        /// Bumped by every change of the field in this chunk (bake, stroke): what the fine bricks
        /// compare to know they are stale (`dirty` belongs to the coarse mesh and is cleared by it).
        uint64_t revision = 0;
        /// WHERE it changed: the last ball-shaped strokes, and the last change that touches everything. Without this a
        /// scoop made every brick of the chunk stale, however far from it.
        struct Touch { glm::dvec3 at; double reachM; uint64_t revision; };
        std::vector<Touch> touches;
        uint64_t wholeRevision = 0;
        static constexpr size_t kTouchKeep = 64;
        /// Has the field changed in (or by) coarse cell `cell` since revision `since`?
        bool changedInCell(const glm::ivec3& cell, uint64_t since) const {
            if (since >= revision) return false;
            if (wholeRevision > since) return true;
            const glm::dvec3 mpv(metresPerVoxel());
            for (const Touch& t : touches) {
                if (t.revision <= since) continue;
                const glm::dvec3 g = gridOf(t.at), lo(cell), hi = lo + 1.0;
                if (glm::length((g - glm::clamp(g, lo, hi)) * mpv) <= t.reachM) return true;
            }
            return false;
        }
        bool dirty  = true;                                  ///< la malla no refleja `d`
        bool pendingCave = false;                            ///< una cueva que lo cruza se está horneando en hilo: `d` es provisional
        /// Las cuevas (celdas) y pozos con los que se horneó: con ellos el delantal de la malla puede
        /// evaluar el campo en un vecino NO cargado en vez de leer "roca" y coser una pared.
        std::vector<uint32_t> caveCells;
        struct Shaft { glm::dvec3 dir; double rM, topR; };
        std::vector<Shaft>    shafts;
        std::vector<uint32_t> islandCells;                   ///< islas con las que se horneó `a`

        /// Posición en el MUNDO (relativa al centro del planeta) del nodo de rejilla (x,y,z), fraccional.
        glm::dvec3 worldOfGrid(double x, double y, double z) const;
        /// Coordenadas de rejilla (fraccionales) de un punto del mundo. NO comprueba que caiga dentro.
        glm::dvec3 gridOf(const glm::dvec3& p) const;
        /// Metros por vóxel en cada eje (aprox. constantes dentro del chunk).
        glm::vec3  metresPerVoxel() const;
        /// Escritura en el canal quitado: SÓLO con `d` reservado (`reserveCut`).
        float& at(int x, int y, int z) { return d[(size_t)z * kVoxN * kVoxN + (size_t)y * kVoxN + x]; }
        /// El canal quitado; +kVoxRockM (roca) si no está reservado.
        float cutAt(int x, int y, int z) const { return d.empty() ? kVoxRockM : d[(size_t)z * kVoxN * kVoxN + (size_t)y * kVoxN + x]; }
        /// Reserva los canales a su valor neutro (roca / aire) si aún no lo están.
        void reserveCut()   { if (d.empty()) d.assign((size_t)kVoxN * kVoxN * kVoxN,  kVoxRockM); }
        void reserveAdded() { if (a.empty()) a.assign((size_t)kVoxN * kVoxN * kVoxN, -kVoxRockM); }
        /// El canal añadido; −kVoxRockM (aire) si no está reservado.
        float addedAt(int x, int y, int z) const { return a.empty() ? -kVoxRockM : a[(size_t)z * kVoxN * kVoxN + (size_t)y * kVoxN + x]; }
    };

    /** @brief Cota del terreno (m sobre el nivel del mar) en una dirección. */
    using VoxElevFn = std::function<float(const glm::dvec3&)>;

    class VoxWorld {
    public:
        /// Espera a las cargas de cueva en vuelo. Con `std::async` lo hacía solo el destructor del
        /// `future`; con el pool central no, y un trabajo huérfano seguiría escribiendo los MISMOS
        /// ficheros de horneado que el del mundo siguiente.
        ~VoxWorld();
        /**
         * @param seed        semilla del mundo (siembra de cuevas)
         * @param planetRadiusM radio del planeta (m)
         * @param bakesDir    caché de horneados (derivable, desechable); vacío = `bakes/` del proyecto
         * @param saveDir     carpeta de la PARTIDA para los trazos (autoritativa); vacío = no persiste
         * @param elev        cota del terreno; nula = nivel del mar
         */
        void configure(uint32_t seed, double planetRadiusM, const std::string& bakesDir,
                       const std::string& saveDir, VoxElevFn elev);

        bool configured() const { return m_radius > 0.0; }
        /** @brief Hornear las cuevas en el hilo que llama (tests: resultados deterministas y sin esperas). */
        void setSynchronousBake(bool on) { m_syncBake = on; }
        /** @brief Cambia la carpeta de la partida en caliente (el juego la conoce después de que el
         *  planeta arranque): carga las cuevas colocadas de ahí y guardará ahí los trazos. */
        void setSaveDir(const std::string& dir);
        uint32_t seed() const { return m_seed; }
        const std::string& bakesDir() const { return m_bakes; }
        double   planetRadius() const { return m_radius; }

        /** @brief La clave del chunk que contiene un punto (relativo al centro del planeta). */
        VoxKey keyAt(const glm::dvec3& p) const;
        /** @brief La COLUMNA (face,i,j, k=0) de una dirección ya UNITARIA, sin la cota radial.
         *
         *  Variante barata de `keyAt` para el filtro de boca del scatter, que recorre ~130k
         *  instancias: `io.dir` del scatter ya es unitario, así que este camino ahorra el
         *  `length`+`normalize`+`floor` de `k` de `keyAt`. La columna de un punto depende solo de su
         *  dirección (cualquier escala positiva da el mismo `face,i,j`); `k` se fuerza a 0, que es
         *  lo que el filtro usa. EXACTO: mismo `face/i/j` que `keyAt(dir·R)`.
         */
        VoxKey columnAt(const glm::dvec3& unitDir) const;
        /** @brief El lado MENOR (m) de la celda de chunk en una dirección. No es 128: la retícula
         *  (u,v) de la cara del cubo se aprieta hacia las esquinas y allí las celdas miden ~50 m. */
        double chunkSideAt(const glm::dvec3& dir) const;
        /** @brief Celdas de chunk por lado de cara del cubo (los índices i, j van de 0 a esto − 1). */
        int chunksPerFace() const;
        /** @brief Dirección del centro de la celda de una clave (sin cargar nada). */
        glm::dvec3 chunkCenterDir(const VoxKey& key) const;
        /**
         * @brief Las COLUMNAS (claves con k = 0) a menos de `radiusM` del pie de `dir`, sin saltarse
         *        ninguna.
         *
         * ⚠️ NO SE ITERA A PASOS DE 100 M. El streaming del juego barría el disco a `128·0,8` m de
         * paso, dando por hecho que un chunk mide 128 m; cerca de una esquina del cubo mide ~50 m y
         * el barrido SALTABA columnas enteras: una rodaja de cueva o de isla sin chunk, y por tanto
         * sin malla — "entre las dos partes hay un hueco como si una parte estuviera desplazada".
         * Medido en el juego a 31°N 131°E: de las columnas 4352..4355 se cargaban 4352, 4354 y 4355.
         * Aquí el paso es la mitad del lado menor de la celda en ese sitio, y `test_vox_columns`
         * compara con la enumeración por índice.
         */
        std::vector<VoxKey> columnsNear(const glm::dvec3& dir, double radiusM) const;
        /**
         * @brief Las COLUMNAS de los chunks CARGADOS con HUECO (d ≠ vacío), compactas (k=0).
         *
         * Para el filtro de boca del scatter (`surfaceCut` en `PropSystem::applyScatterResult`):
         * `surfaceCut` cuesta un muestreo de COTA del planeta (sampleHeight, ~0,4 µs) AUNQUE el
         * resultado sea 0; con ~130k instancias eso eran ~50 ms del apply, y una primera versión del
         * gate que admitía "cualquier chunk cargado" aún pagaba la muestra para todos los props del
         * disco visible en el spawn (~22 ms), porque la malla del terreno tiene chunks cargados en
         * todas partes aunque sean TODO ROCA.
         *
         * EXACTO y ESTRECHO: `surfaceCut > 0` EXIGE que el chunk del cinturón del probe tenga
         * `d` NO vacío — `caveDensityNoLock` responde `+kVoxRockM` (roca) si `d` está vacío, y con
         * eso `max(caveDensity, addedDensity) ≥ kVoxRockM > 0` → el recorte `-max/2` es ≤ 0. Una
         * columna sin ningún chunk con `d` no vacío (ni cueva, ni trazo, ni edición) devuelve 0 por
         * construcción, así que saltarse `surfaceCut` ahí es idéntico. EXACTO también con la cota:
         * la clave de columna (face,i,j) de un punto depende solo de la DIRECCIÓN, no de su radio,
         * así que el probe de `surfaceCut` cae en la misma columna que `keyAt(dir·R)`.
         */
        std::unordered_set<VoxKey, VoxKeyHash> loadedCutColumns() const;

        // ── CUEVAS E ISLAS: OBJETOS DE LA ESCENA ─────────────────────────────────────────────────
        // ⚠️ SIN SEMILLA (Andoni, 13-09): una cueva o isla colocada es una entrada del `.scene` con
        // sus mapas como assets (`CaveDef` / `IslandDef`); el juego la reproduce leyendo ficheros.
        // La siembra automática (`caveAutoProbability`, a 0) y `placeCave(dir)` producen BORRADORES
        // (forma de la semilla, mapas sin guardar): son para probar sin editor, no definen el mundo.
        /** @brief Sustituye la lista de cuevas por las de la escena (los chunks afectados se rehacen). */
        void setCaves(const std::vector<CaveDef>& defs);
        void setIslands(const std::vector<IslandDef>& defs);
        const std::vector<CaveDef>&   caveDefs()   const { return m_caveDefs; }
        const std::vector<IslandDef>& islandDefs() const { return m_islandDefs; }
        /** @brief Añade UNA definición (el editor al colocar). @return false si ya hay una con ese nombre. */
        bool placeCave(const CaveDef& def);
        bool placeIsland(const IslandDef& def);
        /** @brief Borrador en la celda de `dir` (forma de la semilla del mundo). @return false si ya existe. */
        bool placeCave(const glm::dvec3& dir);
        bool placeIsland(const glm::dvec3& dir);
        /** @brief Quita por nombre (los chunks afectados se rehornean). */
        bool removeCave(const std::string& name);
        bool removeIsland(const std::string& name);
        /** @brief Quita la que tenga el centro más cerca de `dir` (a menos de su radio). */
        bool removeCave(const glm::dvec3& dir);
        bool removeIsland(const glm::dvec3& dir);
        /** @brief La boca de cada cueva (para llevarte a ella). */
        std::vector<glm::dvec3> placedCaveMouths() const;
        /** @brief Las cajas (para cargar sus chunks enteros). */
        std::vector<CaveBox>   placedCaveBoxes() const;
        std::vector<IslandBox> placedIslandBoxes() const;

        // ── TRAZOS DEL DISEÑADOR ─────────────────────────────────────────────────────────────────
        // Dos listas por chunk, en este orden al cargar: las del MUNDO (carpeta `voxEdits` que
        // declara el planeta en la escena; las escribe el editor) y las de la PARTIDA (`saveDir`;
        // las escribe el jugador). El mismo fichero de texto por chunk en las dos.
        void setDesignerDir(const std::string& dir);
        /** @brief Con `true`, los trazos nuevos son del MUNDO (editor); con `false`, de la partida. */
        void setDesignerMode(bool on) { m_designerMode = on; }
        bool designerMode() const { return m_designerMode; }

        /** @brief Cuánto aire hay bajo la superficie en esta columna, en metros: 0 si el suelo está
         *  entero; si hay boca, la profundidad hasta el primer suelo de roca (hasta `maxM`). Es el
         *  LECHO que ve el agua: la simulación de fluidos y la lámina se apoyan aquí, no en el
         *  heightfield, y así el agua se ACUMULA en el foso en vez de flotar sobre él.
         *  On the ANALYTIC field (strokes, caves, islands), to a millimetre: a decimetre pick has its bed. */
        float floorDepthM(const glm::dvec3& dir, float maxM = 300.0f) const;

        /** @brief Recoge los horneados de cueva que corren en hilo y rehace los chunks que los
         *  esperaban. Llamar una vez por frame (lo hace `streamVox`). Devuelve cuántos llegaron. */
        int pollCaveJobs();
        /** @brief Espera a que terminen todos los horneados en hilo (tests, cierre). */
        void waitCaveJobs();
        /** @brief `true` mientras algún chunk cargado esté esperando una cueva (todo roca provisional). */
        bool cavesPending() const;

        /** @brief El chunk, cargado/creado si hace falta: hornea las cuevas que lo cruzan y reaplica
         *  los trazos guardados de la partida. Los vecinos ya cargados se marcan `dirty` (su delantal
         *  cambia). */
        VoxChunk& ensure(const VoxKey& key);
        /** @brief El chunk si está cargado; nulo si no. NO crea. */
        VoxChunk* get(const VoxKey& key);
        const VoxChunk* get(const VoxKey& key) const;

        /**
         * @brief EL CAMPO en un punto: `max(min(terreno, quitado), añadido)`.
         *
         * ⚠️ EL TERRENO ES PARTE DEL CAMPO. El chunk sólo guarda la parte VOLUMÉTRICA (`d`: cuevas y
         * trazos, roca por defecto); el heightfield entra aquí como distancia radial a su superficie
         * (`cota − r`: positivo bajo tierra, negativo en el aire). Sin esto, el campo decía "roca"
         * por encima del suelo y el pozo de una cueva salía TAPADO con un techo flotando sobre la
         * ladera; y la boca sólo rompía el suelo donde el terreno casualmente coincidía con el techo
         * plano de la caja (medido en el juego: 5 téxeles abiertos de 65 536).
         * Sin chunk cargado, sólo el terreno.
         */
        float density(const glm::dvec3& p) const;
        /**
         * @brief THE SAME FIELD, WITHOUT THE GRID: the baked part (caves, shafts, islands) and the
         *        chunk's strokes, in order, evaluated AT `p` instead of at the 4 m nodes.
         *
         * Why it exists: the grid quantises everything dug. Measured in `test_vox_crater_scale`, a
         * stroke of r <= 4 m opened nothing, and at a 1 m voxel a chunk cost 37 ms and 8 MB. What is
         * stored are already SHAPES (the strokes), so the field can be answered at any scale without
         * storing more: here a 10 cm hole measures 10 cm.
         *
         * At the NODES it equals `density` (same arithmetic, same order): measured by
         * `test_vox_field_fine`. Between nodes it is finer, not different.
         * Smooth strokes are NOT included: they average grid neighbours, they are not a shape — in a
         * chunk with smooth strokes this field and the grid differ where it was smoothed.
         * With no chunk loaded, terrain only (like `density`).
         */
        float fieldAt(const glm::dvec3& p) const;
        /** @brief Sólo el canal QUITADO (sin el terreno). Roca donde no hay chunk. */
        float caveDensity(const glm::dvec3& p) const;
        /** @brief Sólo el canal AÑADIDO. Aire donde no hay chunk (o no se reservó). */
        float addedDensity(const glm::dvec3& p) const;
        /** @brief La parte del terreno: `cota(dir) − |p|` (m). */
        float terrainDensity(const glm::dvec3& p) const;
        /** @brief Gradiente por diferencias centrales (la normal de la pared, lo que empuja). */
        glm::vec3 gradient(const glm::dvec3& p, float hM = 1.0f) const;

        /** @brief La FORMA de un trazo: una distancia con signo alrededor del centro, en metros, en
         *  el marco local (vertical = radial en el centro; tangentes deterministas). */
        struct Brush {
            enum class Shape : uint8_t { Sphere = 0, Cylinder = 1, Box = 2, Capsule = 3 };
            /// QUÉ HACE dentro de la forma:
            ///   Remove/Add: quita/pone roca (unión de distancias, lo de siempre).
            ///   Flatten: allana a la cota del punto de impacto (roca debajo, aire encima).
            ///   Raise/Lower: sube/baja el suelo `amountM` metros dentro de la huella.
            ///   Smooth: suaviza los canales editados (media 3x3x3, fuerza `amountM` ∈ [0,1]).
            ///   Sculpt: ESCULPIR como en Blender: desplaza la superficie ±`amountM` a lo largo de su
            ///     normal, con una CURVA de caída (`falloff`), una HUELLA poligonal (`sides`: 0 círculo,
            ///     4 cuadrado, 6 hexágono…) y un PATRÓN opcional (`pattern`: olas, anillos, hexágonos,
            ///     damero, ruido) de paso `patternM`.
            ///   Crater: un CUENCO en la superficie, de radio `radiusM` y hondo `amountM` en el centro
            ///     (perfil (1−s²)², sin escalón en el borde). NO se rasteriza en la rejilla de 4 m —
            ///     un hoyo de 1 m no cabría—: se guarda como forma y la superficie lo suma exacto
            ///     (`surfaceDeltaM`). Los cráteres se SUMAN: dos impactos en el mismo sitio ahondan.
            enum class Op : uint8_t { Remove = 0, Add = 1, Flatten = 2, Raise = 3, Lower = 4, Smooth = 5, Sculpt = 6, Crater = 7 };
            enum class Falloff : uint8_t { FSmooth = 0, FSphere = 1, FRoot = 2, FSharp = 3, FLinear = 4, FConstant = 5, FInvSquare = 6 };
            enum class Pattern : uint8_t { PNone = 0, PWaves = 1, PRings = 2, PHex = 3, PChecker = 4, PNoise = 5 };
            Shape shape   = Shape::Sphere;
            float radiusM = 6.0f;   ///< radio (esfera, cilindro, cápsula) o medio lado tangencial (caja)
            float halfM   = 0.0f;   ///< medio alto a lo largo de la vertical (cilindro, caja)
            Op    op      = Op::Remove;
            float amountM = 4.0f;   ///< Raise/Lower: metros · Smooth: fuerza 0..1
            float hardness = 0.5f;  ///< Flatten/Raise/Lower/Smooth: 1 = borde duro, 0 = cae desde el centro
            glm::dvec3 capsuleEnd{0.0};   ///< Capsule: el otro extremo (mundo, relativo al centro del planeta)
            Falloff falloff  = Falloff::FSmooth;   ///< Sculpt: curva de caída del centro al borde
            Pattern pattern  = Pattern::PNone;     ///< Sculpt: patrón sobre la huella
            float   patternM = 8.0f;      ///< Sculpt: paso del patrón (m)
            uint8_t sides    = 0;         ///< Sculpt: lados de la huella (0 = círculo)
        };
        /**
         * @brief EL ÚNICO GESTO: un trazo. Toca TODOS los chunks que la forma cruza (se crean si no
         *        existen), lo registra para la partida (o el mundo, en modo diseñador), lo apunta en
         *        el historial de deshacer y marca las mallas afectadas.
         * @return vóxeles que cambiaron de medio.
         */
        int stroke(const glm::dvec3& worldPos, const Brush& brush);
        /// Compatibilidad: `remove` manda sobre `brush.op` (Remove/Add).
        int stroke(const glm::dvec3& worldPos, const Brush& brush, bool remove) { Brush b = brush; b.op = remove ? Brush::Op::Remove : Brush::Op::Add; return stroke(worldPos, b); }
        /// Esfera (lo que hace el pico del jugador).
        int stroke(const glm::dvec3& worldPos, float radiusM, bool remove) { Brush b; b.shape = Brush::Shape::Sphere; b.radiusM = radiusM; b.op = remove ? Brush::Op::Remove : Brush::Op::Add; return stroke(worldPos, b); }

        /** @brief DÓNDE ha cambiado el suelo: cada trazo (también cráter, deshacer y rehacer) deja aquí
         *  su centro (relativo al centro del planeta) y su alcance. Es la ÚNICA fuente de "se ha
         *  tocado el suelo aquí" para quien guarde una copia del lecho (el agua de columnas): da igual
         *  si el trazo vino del jugador, de la red o de una explosión. Lo leen por número de serie. */
        /** @brief A stroke that EXISTS ON OTHER MACHINES (`id` != 0). A chunk that already has that id ignores it, so the
         *  same one may come from the save and from the server, in any order, as often as it likes.
         *  `mine` = given by this player: it enters the undo history. @return false if every chunk already had it. */
        bool strokeShared(const glm::dvec3& worldPos, const Brush& brush, uint64_t id, bool mine);
        /// Takes out the stroke with that `id` (the server said no). @return false if it is not here.
        bool retract(uint64_t id);
        /// Rises when the strokes in memory are thrown away (another save, another planet): what others told us is gone too.
        uint64_t strokesEpoch() const { return m_strokesEpoch; }

        struct GroundEdit { glm::dvec3 pos{0.0}; double reachM = 0.0; uint64_t seq = 0; };
        /// Los cambios con `seq > since` (los más viejos se olvidan: se guardan `kGroundEditKeep`), y
        /// el último número en `latest`. Si se han perdido algunos, `lost` = true.
        void groundEditsSince(uint64_t since, std::vector<GroundEdit>& out, uint64_t* latest, bool* lost = nullptr) const;
        static constexpr size_t kGroundEditKeep = 256;

        /** @brief Deshace el último trazo de ESTA sesión (los cargados de fichero no se deshacen):
         *  se quita de todos los chunks que tocó, que se rehornean y reaplican lo que queda. El
         *  campo vuelve BIT A BIT a como estaba (`test_vox_brush`). @return false si no hay nada. */
        bool undo();
        bool redo();
        size_t undoCount() const { std::shared_lock<std::shared_mutex> lk(m_mx); return m_history.size(); }
        size_t redoCount() const { std::shared_lock<std::shared_mutex> lk(m_mx); return m_redo.size(); }

        /** @brief Rayo contra el CAMPO (no contra la malla): marcha a medio vóxel y afina por
         *  bisección. `o` relativo al centro del planeta. @return true con `outHit` en el primer
         *  punto con roca; false si `o` ya está en roca o no hay nada en `maxM`. */
        /** `fine`: march the ANALYTIC field (`fieldAt`) instead of the 4 m grid. The grid does not see a hole smaller
         *  than a voxel: aiming into a 25 cm pit hit the ground that is no longer there, and digging never got
         *  deeper. Dearer per sample, so for short reaches (a tool in the hand); the editor's long rays stay on the grid. */
        bool raycast(const glm::dvec3& o, const glm::dvec3& dir, double maxM, glm::dvec3& outHit, bool fine = false) const;
        /** @brief How much ROCK (`solid`) or AIR (`!solid`) there is now inside a sphere, in m³, on the analytic field
         *  (a lattice of ~900 points inside the ball). Asked BEFORE a stroke it is what the stroke will really
         *  remove or fill: half a ball in the air, or over an old hole, counts for what it is. */
        double volumeIn(const glm::dvec3& center, double radiusM, bool solid) const;

        /** @brief Cota del terreno (m sobre el nivel del mar) en una dirección; 0 sin función. */
        float elevAt(const glm::dvec3& dir) const { return m_elev ? m_elev(glm::normalize(dir)) : 0.0f; }

        /**
         * @brief Cuánto BAJA la superficie en una dirección por los cráteres (m, ≤ 0; 0 sin ninguno).
         *
         * ⚠️ POR QUÉ NO VA EN LA REJILLA. El vóxel mide 4 m: medido en `test_vox_crater_scale`, un
         * trazo de r ≤ 4 m no abría NADA y el primero que abría (r = 6) dejaba 7,7 m. "Nada o
         * grande", fuese cual fuese la potencia. Un cráter es un cuenco (sin techo), así que la
         * superficie lo describe entera: el suelo que se pisa y el que se dibuja bajan esto, a la
         * resolución de quien lo muestree, y el tamaño es el pedido desde decímetros.
         * Una búsqueda por columna (cada cráter se apunta en todas las que pisa).
         */
        float surfaceDeltaM(const glm::dvec3& dir) const;
        /// Cambia con cada cráter nuevo o deshecho: lo que miran física y render para rehacerse.
        uint64_t craterVersion() const { return m_craterVersion; }
        /** @brief Los cráteres cuya huella toca la columna de `dir`: centro (dirección unitaria),
         *  radio y hondo en metros. Para subirlos a la GPU tal cual (el render evalúa la misma suma). */
        struct Crater { glm::dvec3 dir; float radiusM; float depthM; };
        std::vector<Crater> cratersNear(const glm::dvec3& dir, double radiusM) const;

        /** @brief El recorte del terreno en una dirección: 1 = no dibujes suelo (hay aire debajo). */
        float surfaceCut(const glm::dvec3& dir) const;

        /** @brief Malla de las paredes de un chunk (surface nets, con delantal del vecino). */
        void buildMesh(const VoxKey& key, CaveMesh& out, size_t maxTris = 100000);

        /**
         * @brief THE FINE MESH of one coarse cell: cell `cell` (0..kVoxN-2 per axis) of chunk `key`,
         *        subdivided `S` times per axis and sampled from the ANALYTIC field (`fieldAt`), so a
         *        10 cm hole has walls. Same surface nets, ownership bits, skirt and field normals as
         *        `buildMesh`; positions relative to `out.origin` (the cell's corner).
         *
         * The lattice is the chunk's own grid subdivided, so two neighbouring bricks (also across a
         * chunk face, which shares its (u,v) line) sample the same points on their common face.
         * Read-only: it does not create chunks (an unloaded neighbour reads the baked field).
         * `solidOut`: the same brick with EVERY surface, the ground inside it too (no ownership): what
         * the physics collides with where the brick replaces the heightfield (see `VoxFineBricks`).
         */
        void buildFineMesh(const VoxKey& key, const glm::ivec3& cell, int S, CaveMesh& out, size_t maxTris = 200000,
                           CaveMesh* solidOut = nullptr) const;
        /** @brief Should this brick be refined? Cheap: a STROKE's shape reaches it and the field has a
         *  wall near its centre. Caves and islands alone are not refined (see the .cpp). False =
         *  `buildFineMesh` returns nothing; it is not sampled. */
        bool fineBrickMayHaveWalls(const VoxKey& key, const glm::ivec3& cell) const;
        /// Coarse cells of a chunk per axis (the bricks of `buildFineMesh`).
        static constexpr int kFineCellsPerAxis = kVoxN - 1;

        /** @brief The terrain cut at FINE scale (from the analytic field, 5 cm under the ground): 0.5
         *  exactly at the hole's wall, 1 inside. What a small hole needs; `surfaceCut` samples 0.75 m
         *  down and saturates at -2 m, so a 10 cm hole never reaches it. */
        float surfaceCutFine(const glm::dvec3& dir) const;
        /** @brief `surfaceCutFine` for many directions at once (one lock, stroke frames built once per
         *  chunk instead of once per sample): what the fine cut window uses. */
        void surfaceCutFineMany(const std::vector<glm::dvec3>& dirs, std::vector<float>& out) const;

        /** @brief Descarga los chunks a más de `keepRadiusM` de `nearDir` (los editados se guardan antes). */
        void unloadFar(const glm::dvec3& nearDir, double keepRadiusM);

        /** @brief Guarda los trazos de todos los chunks editados (llamar al guardar la partida). */
        bool saveEdits() const;

        size_t loadedCount() const { std::shared_lock<std::shared_mutex> lk(m_mx); return m_chunks.size(); }
        /// Bytes de vóxel reservados (los dos canales de todos los chunks): la MEDIDA de la memoria.
        size_t voxelBytes() const;
        /// Chunks con algún canal reservado (cueva, trazo o isla dentro).
        size_t loadedWithContent() const;
        /// Estadística del último `ensure` que horneó: cuántas cuevas cruzaban el chunk.
        int lastBakeCaves() const { return m_lastBakeCaves; }

        /** @brief MEDIDA DE COSTURA: para cada par de chunks vecinos cargados compara los valores del
         *  campo en la cara que comparten (mismos puntos del mundo). Devuelve el peor |Δ| en metros y
         *  cuántas caras se compararon. Un campo bien horneado da 0; un "desplazamiento" entre
         *  mitades da metros. */
        float seamMismatch(int* outFaces = nullptr) const;

        /// Claves de todos los chunks cargados (para el render y para medir).
        std::vector<VoxKey> loadedKeys() const;
        /// Cambia cada vez que el campo cambia (ensure con cueva, trazo, descarga): lo que mira el
        /// render para saber si su ventana de recorte sigue valiendo.
        uint64_t version() const { return m_version; }
        /**
         * @brief Cambia SOLO cuando el SUELO visto desde fuera puede cambiar (para quien muestrea la
         *  superficie: los anillos de colisión, el scatter de props, la ventana de recorte del render).
         *
         * `version()` cambia también al CARGAR o DESCARGAR un chunk de ROCA MACIZA (`d` y `a` vacíos),
         * que es lo que hace el streaming al moverse: medido en partida (perf 16-12), eso relanzaba
         * el anillo cercano de colisión y la re-siembra de props sin parar, y `TerrainPads::apply`
         * dentro de sus muestreos se llevaba el ~49 % de la CPU. Un chunk así no cambia nada de la
         * superficie: `surfaceCut` da 0 exacto en él (ver `loadedCutColumns`), y su malla no emite
         * nada (`buildMesh`). Lo que SÍ la cambia sube este contador: cargar/descargar/rehornear un
         * chunk con hueco o añadido, un trazo, cuevas/islas nuevas, recoger una cueva horneada.
         */
        uint64_t groundVersion() const { return m_groundVersion.load(std::memory_order_relaxed); }

    private:
        /// Un trazo tal como se guarda por chunk: el pincel entero, en coordenadas de REJILLA del chunk.
        struct Stroke { glm::vec3 local; float r; bool remove; bool designer = false; uint8_t shape = 0; float halfM = 0.0f; uint64_t seq = 0;
                        uint8_t op = 0; float amount = 4.0f; float hardness = 0.5f; glm::vec3 localB{0.0f};
                        uint8_t falloff = 0, pattern = 0, sides = 0; float patternM = 8.0f; uint64_t id = 0; };
        /// Un trazo de la sesión, tal como se dio (para rehacer y para saber qué chunks tocó).
        struct HistoryEntry { glm::dvec3 worldPos; Brush brush; bool remove; bool designer; uint64_t seq; std::vector<VoxKey> keys; };
        std::vector<HistoryEntry> m_history, m_redo;
        uint64_t m_seq = 0;
        uint64_t m_strokesEpoch = 0;
        std::vector<GroundEdit> m_groundEdits;   ///< anillo de los últimos `kGroundEditKeep` (ver groundEditsSince)
        uint64_t m_groundEditSeq = 0;
        void noteGroundEditNoLock(const glm::dvec3& worldPos, const Brush& b);
        void rebakeNoLock(VoxChunk& c, const VoxKey& key);
        int  strokeWith(const glm::dvec3& worldPos, const Brush& brush, uint64_t id, bool history, bool& fresh);

        // ⚠️ LO LEE LA FÍSICA DESDE SUS HILOS (los anillos de colisión se muestrean en workers) y lo
        // escribe el hilo principal (streaming, trazos). Sin esto, `unordered_map` bajo un `ensure`
        // mientras un worker hace `find` es un cuelgue esporádico imposible de reproducir. Las
        // consultas toman el cerrojo compartido UNA vez y usan los `*NoLock`; las mutaciones, el
        // exclusivo. Ningún método público se llama a sí mismo con el cerrojo tomado.
        mutable std::shared_mutex m_mx;
        const VoxChunk* findNoLock(const VoxKey& key) const;
        /// El campo HORNEADO (sin trazos) en un punto, con las cuevas y pozos de `c`.
        float bakedFieldNoLock(const VoxChunk& c, const glm::dvec3& p) const;
        /// El canal añadido HORNEADO en un punto, con las islas de `c`.
        float bakedAddedNoLock(const VoxChunk& c, const glm::dvec3& p) const;
        VoxChunk& ensureNoLock(const VoxKey& key);
        float caveDensityNoLock(const glm::dvec3& p) const;
        /// The analytic field split in its parts at `p`: cut channel (caves + strokes), added channel
        /// (islands + strokes). `hint` = chunk to use when the owner is not loaded (may be null).
        void finePartsNoLock(const glm::dvec3& p, const VoxChunk* hint, float& dc, float& da) const;
        /// The stroke frames of ONE chunk, built once and reused while samples stay in that chunk
        /// (building a frame per stroke per sample was most of the cost: ~1.5 us a sample).
        struct FrameCache;
        void finePartsCached(const glm::dvec3& p, const VoxChunk* hint, FrameCache& cache, float& dc, float& da) const;
        /// `fieldAt` for many samples under ONE lock: the stroke frames of the chunk are built once, not per sample.
        float fieldCached(const glm::dvec3& p, FrameCache& cache) const;
        float addedDensityNoLock(const glm::dvec3& p) const;
        /// Trilineal de un canal de un chunk en coordenadas de rejilla (sujetadas).
        static float sampleChannel(const VoxChunk& c, const std::vector<float>& ch, const glm::dvec3& g);



        uint32_t    m_seed = 0;
        double      m_radius = 0.0;
        int         m_chunksPerFace = 0;                       ///< cache de chunksPerFaceFor(m_radius)
        std::string m_bakes, m_save;
        VoxElevFn   m_elev;
        int         m_lastBakeCaves = 0;
        uint64_t    m_version = 1;
        std::atomic<uint64_t> m_groundVersion{ 1 };   ///< ver `groundVersion`
        /// The cut columns (`loadedCutColumns`) as of `m_cutColsVersion` (= a `groundVersion`): `surfaceCut`'s gate.
        /// Rebuilt lazily when the ground version moved (every `d` change moves it, see `groundVersion`).
        mutable std::mutex m_cutColsMx;
        mutable std::shared_ptr<const std::unordered_set<VoxKey, VoxKeyHash>> m_cutCols;
        mutable std::atomic<uint64_t> m_cutColsVersion{ 0 };
        std::shared_ptr<const std::unordered_set<VoxKey, VoxKeyHash>> cutColumnsNow() const;
        std::unordered_map<VoxKey, VoxChunk, VoxKeyHash>          m_chunks;
        std::unordered_map<VoxKey, std::vector<Stroke>, VoxKeyHash> m_strokes;   // por chunk, en local
        std::unordered_map<uint32_t, CaveSystem>                    m_caves;     // por celda de cueva
        // ⚠️ EL HORNEADO DE UNA CUEVA VA EN HILO. Medido en el juego: 1,1 s (mapas + volumen +
        // conectividad + PNGs) la primera vez que te acercas a una — un parón. Mientras llega, el
        // chunk se hornea "todo roca" con `pendingCave`, y al recogerlo (`pollCaveJobs`) se rehace.
        std::unordered_map<uint32_t, std::future<CaveSystem>>       m_caveJobs;
        bool                                                         m_syncBake = false;   // tests: sin hilo
        std::vector<CaveDef>    m_caveDefs;                                      // las de la escena (+ borradores)
        std::vector<CaveBox>    m_placedBoxes;                                   // sus cajas (misma posición)
        std::vector<IslandDef>  m_islandDefs;
        std::vector<IslandBox>  m_placedIslandBoxes;
        std::unordered_map<uint32_t, IslandSystem>                  m_islands;   // por id de isla
        std::string             m_designerDir;
        bool                    m_designerMode = false;
        const IslandSystem* islandFor(const IslandBox& box);
        const CaveDef*   caveDefById(uint64_t id) const;
        const IslandDef* islandDefById(uint64_t id) const;
        CaveBox   boxFor(const CaveDef& d) const;
        IslandBox boxFor(const IslandDef& d) const;
        std::string strokePathIn(const std::string& dir, const VoxKey& key) const;
        void saveChunkStrokes(const VoxKey& key) const;
        /// Descarga (para rehornear) los chunks no editados a menos de `radiusM` de `dir`.
        void dropChunksNearNoLock(const glm::dvec3& dir, double radiusM);

        void frameFor(const VoxKey& key, VoxChunk& c) const;
        void bake(VoxChunk& c);
        const CaveSystem* caveFor(const CaveBox& box);
        /// A stroke with its frame in the WORLD: what it does at one point, without the grid (see the .cpp).
        struct StrokeFrame;
        static StrokeFrame frameOf(const VoxChunk& c, const Stroke& st);
        int  applyLocal(VoxChunk& c, const Stroke& st);
        int  applyLocal(VoxChunk& c, const glm::vec3& local, float r, bool remove) { Stroke st; st.local = local; st.r = r; st.remove = remove; st.op = remove ? 0 : 1; return applyLocal(c, st); }
        static Stroke strokeFrom(const VoxChunk& c, const glm::dvec3& worldPos, const Brush& b, bool designer, uint64_t seq);
        static Stroke strokeFrom(const CaveStroke& s, bool designer);
        static CaveStroke caveStrokeFrom(const Stroke& s);
        std::string strokePath(const VoxKey& key) const;
        void markNeighboursDirty(const VoxKey& key);

        // ── CRÁTERES ─────────────────────────────────────────────────────────────────────────────
        // Viven en `m_strokes` (se guardan, cargan y deshacen como cualquier trazo) y además en un
        // ÍNDICE POR COLUMNA derivado de ellos, que es lo que consulta `surfaceDeltaM`.
        struct CraterRef { glm::dvec3 dir; double radiusM, depthM; VoxKey key; uint64_t idx; };
        std::unordered_map<VoxKey, std::vector<CraterRef>, VoxKeyHash> m_craterCols;   // columna (k=0) → cráteres
        uint64_t m_craterVersion = 0;
        std::atomic<size_t> m_craterCount{0};   ///< columnas con cráter: 0 = `surfaceDeltaM` no toma el cerrojo (camino caliente de la colisión)
        void reindexCratersNoLock(const VoxKey& key);
        float surfaceDeltaNoLock(const glm::dvec3& unitDir) const;
    };

} // namespace Haruka::World::Vox
