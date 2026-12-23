// ================================================================================================
// Módulo de reglas POR DEFECTO del MOTOR para el DGS (implementa el ABI dgs_game_module_v1).
//
// Arquitectura: el MOTOR trae la física/validación por defecto que el DGS carga (dlopen). Es GL-FREE
// (solo el ABI del DGS + haruka_simbase = el sampler de terreno CPU + glm) → arranca en un servidor
// headless. Un PROYECTO puede sustituirlo con reglas propias (un script del juego) vía GAME_MODULE_SO;
// si no, se usa ESTE. La MISMA física servirá al cliente para predicción.
// ================================================================================================
#include "Haruka/Network/DigRecord.h"
#include "Haruka/Network/PlacedPiece.h"
#include "include/dgs/game_module.h"
#include "include/dgs/perception.h"
#include "Haruka/Core/MassLaw.h"          // la MISMA ley de masas que el motor (Core/Propagation)
#include <unordered_set>     // dgs_game_perception_v1: qué percibe cada jugador
#include "Haruka/World/Terrain/TerrainSample.h"   // haruka_simbase: física por defecto (sampler de terreno)
#include "Haruka/Game/Construction/Construction.h"    // EL MISMO núcleo de colocación que usa el cliente
#include "Haruka/Physics/WorldProvider.h"
#include "Haruka/Physics/PhysicsEngine.h"   // LA MISMA fisica que el cliente: Jolt tambien en el servidor
#include "Haruka/World/Planet/SOI.h"           // kEarthMeanDensity: la masa del planeta, igual que el motor
#include "Haruka/World/Terrain/TerrainPadObject.h"   // the scene's terrain shapes over the field
#include "Haruka/Network/HeightField.h"          // EL SUELO DE VERDAD: el bake que pisa el cliente, sin GL
#include "Haruka/Network/ZoneGround.h"           // el campo de suelo (nieve, fuego…) que la zona simula y reparte
#include "include/dgs/zone_field.h"              // su símbolo OPCIONAL del DGS
#include <chrono>
#include <fstream>
#include <nlohmann/json.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <mutex>
#include <vector>
#include <unordered_map>
#include <memory>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include "Haruka/Core/Logger.h"

// LO ÚNICO QUE EXPORTA EL MÓDULO (18-11): el resto va OCULTO (CMake: visibilidad hidden + `--exclude-libs,ALL`). ⚠️ Lleva
// dentro HarukaPhysics y Jolt ESTÁTICOS, como el motor: exportándolo todo (5074 símbolos, 4777 de Jolt), en un proceso con
// los dos (el host local carga el módulo) el enlazador dinámico resolvía las llamadas del módulo contra la copia del motor
// —dos Jolt mezclados; ASan: "odr-violation: global 'sInstance' (Jolt/Core/Factory.cpp)"—.
#if defined(_WIN32)
#define HARUKA_RULES_API __declspec(dllexport)   // a DLL exports nothing unless told
#elif defined(__GNUC__) || defined(__clang__)
#define HARUKA_RULES_API __attribute__((visibility("default")))
#else
#define HARUKA_RULES_API
#endif
extern "C" HARUKA_RULES_API int haruka_rules_load_scene_shapes(const char* scenePath, const double planetCenter[3]);
extern "C" HARUKA_RULES_API int haruka_rules_load_height_field(const char* path);

// THE PIECE CATALOG, and why the client does not send it: `validatePlace` needs each piece's size,
// and whoever declared the catalog could declare a 1 cm table. It is DEPLOYMENT data — exported from
// the game once, shipped with the server, read from disk like the height field.
// See docs/history/2026-09-07-rules-piece-catalog-never-sent.md
//
// Formato deliberadamente tonto (binario, sin dependencias): "HKPC" + version + n, y n registros de
// {typeId, supports, needsFlat, half[3]}. Meter un parser de JSON aqui seria arrastrar una dependencia
// a un .so que se carga dentro de un nodo de produccion, para leer un fichero que genera una
// herramienta nuestra.
extern "C" HARUKA_RULES_API int haruka_rules_load_piece_catalog(const char* path);
// LA TABLA DE MATERIALES del juego (su `materials.json`, con el bloque "ground"): datos de DESPLIEGUE como el catálogo,
// los mismos que carga el cliente —la huella de la tabla tiene que coincidir o el cliente rechaza lo que se le manda—.
// También por `HARUKA_RULES_MATERIALS=<ruta>`. Sin ella, la zona no simula el campo de suelo.
extern "C" HARUKA_RULES_API int haruka_rules_load_materials(const char* path);
static std::mutex g_matMx;
static std::shared_ptr<const Haruka::World::Materials::MaterialTable> g_materials;
static Haruka::World::Materials::GroundField::Config g_groundCfg;

// El catalogo cargado de disco, si lo hay. Igual que el campo de altura: el host lo entrega UNA vez,
// antes de crear zonas, y a partir de ahi solo se lee.
static std::mutex g_catMx;
static std::vector<Haruka::Game::Construction::PieceType> g_catalog;

namespace
{
    // ── THE MODULE'S GROUND SOURCE ──────────────────────────────────────────────────────────────
    // The baked field if the host delivered it; the analytic one otherwise. ONE function, so there is
    // never a second answer to "what is the ground height here?" (see `Network/HeightField.h`).
    //
    // Lives in an immutable `shared_ptr`: delivered once, before zones exist, then only READ from
    // validation threads. Replacing it publishes a new pointer; live zones keep theirs.
    std::mutex g_fieldMx;
    std::shared_ptr<const Haruka::Network::HeightField> g_field;

    std::shared_ptr<const Haruka::Network::HeightField> currentField()
    {
        std::lock_guard<std::mutex> lk(g_fieldMx);
        return g_field;
    }

    /// Cota del suelo (m sobre el nivel del mar) en una direccion unitaria.
    double groundElevM(const std::shared_ptr<const Haruka::Network::HeightField>& f,
                       const glm::dvec3& dir, const Haruka::World::Terrain::WorldGenParams& W, double R)
    {
        if (f && f->valid()) return f->heightAt(dir);   // el MISMO bake que pisa el cliente
        // Sin campo: el analitico, que en esta rama es un stub y devuelve 0 (esfera lisa). Se avisa
        // UNA vez, porque un servidor que valida contra el nivel del mar sin decirlo es peor que uno
        // que no valida.
        static bool warned = false;
        if (!warned) {
            warned = true;
            HARUKA_LOGW("Rules",
                "sin campo de altura: el noclip se valida contra el ANALITICO, que en esta rama es un "
                "stub (esfera lisa a nivel del mar). Entrega el bake con "
                "haruka_rules_set_height_field()/haruka_rules_load_height_field(), o "
                "HARUKA_RULES_HEIGHT_FIELD=<ruta>.");
        }
        return (double)Haruka::World::Terrain::sampleTerrainV2(glm::vec3(dir), W, R).elevKm * 1000.0;
    }

    // MINIMUM GROUND of the terrain, cached per cell. The client walks on a MESH that is a convex
    // combination of samples of the same field, so it never goes below the local MINIMUM: that bounds the
    // mesh/field difference without a guessed margin. Terrain is static, so each cell's minimum is
    // computed once.
    //
    // ⚠️ WITHOUT A HEIGHT FIELD the analytic sampler is a stub (returns 0): the validator then judges
    // against a smooth sphere at sea level. WITH the field (`haruka_rules_set_height_field`, see
    // `Network/HeightField.h`) this samples the SAME bake the client stands on. `groundElevM` warns once
    // when the host did not deliver it. See docs/history/2026-09-07-server-ground-flat-sphere.md
    struct FloorCache
    {
        // The neighbourhood radius is a FRACTION of the planet radius (32 m / 6371 km, calibrated on Earth),
        // not a fixed distance: the smoothing comes from the LOD cell size, which scales with the radius.
        static constexpr double kCellFrac = 5.0e-6;
        static constexpr size_t kMaxCells = 1u << 16;  // techo de memoria (~1 MB); al llenarse se vacía

        std::unordered_map<uint64_t, float> cells;
        /// Cells where somebody has dug → the lowest point of it. Apart from `cells`: that one is a cache and is emptied.
        std::unordered_map<uint64_t, float> dug;
        static double cellM(double R) { return R * kCellFrac; }

        // Clave: el punto de superficie cuantizado a la rejilla 3D de la celda. Estable y sin
        // trigonometría (una rejilla 3D corta la esfera en celdas de ~lado²; la uniformidad exacta da
        // igual aquí).
        static uint64_t key(const glm::dvec3& dir, double R) {
            const glm::dvec3 p = dir * R;
            const double s = cellM(R);
            const auto q = [s](double v) { return (int64_t)std::floor(v / s); };
            const uint64_t a = (uint64_t)(q(p.x) & 0x1FFFFF), b = (uint64_t)(q(p.y) & 0x1FFFFF),
                           c = (uint64_t)(q(p.z) & 0x1FFFFF);
            return a | (b << 21) | (c << 42);
        }

        // Mínimo del analítico en la celda MÁS un anillo de holgura: se muestrea una rejilla 3×3 que
        // abarca ±lado alrededor del centro, así cualquier punto DENTRO de la celda tiene al menos un
        // lado de vecindario cubierto en todas las direcciones (que es lo que se midió que acota).
        double minElevM(const glm::dvec3& dir, const Haruka::World::Terrain::WorldGenParams& W, double R,
                        const std::shared_ptr<const Haruka::Network::HeightField>& f) {
            const uint64_t k = key(dir, R);
            double pit = 1e30;
            if (!dug.empty()) if (auto d = dug.find(k); d != dug.end()) pit = (double)d->second;
            auto it = cells.find(k);
            if (it != cells.end()) return std::min(pit, (double)it->second);

            glm::dvec3 t1 = glm::normalize(glm::cross(dir, std::abs(dir.y) < 0.99 ? glm::dvec3(0,1,0)
                                                                                  : glm::dvec3(1,0,0)));
            const glm::dvec3 t2 = glm::cross(dir, t1);
            const double a = kCellFrac;                        // lado de celda → radianes (= lado/R)
            double lo = 1e30;
            for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
                const glm::dvec3 nd = glm::normalize(dir + (t1 * (double)i + t2 * (double)j) * a);
                lo = std::min(lo, groundElevM(f, nd, W, R));
            }
            if (cells.size() >= kMaxCells) cells.clear();      // techo duro: un jugador que recorre el
            cells.emplace(k, (float)lo);                       // planeta no puede hacerla crecer sin fin
            return std::min(pit, lo);
        }

        /// SOMEBODY DUG HERE: from now on being down there is not going through the ground. `rel`: from the planet's centre.
        void lower(const glm::dvec3& rel, double reachM, double bottomElevM, double R) {
            const double s = cellM(R), len = glm::length(rel);
            if (!(len > 1.0)) return;
            const glm::dvec3 p = rel / len * R;
            const int n = (int)std::ceil((reachM + s) / s);
            for (int x = -n; x <= n; ++x) for (int y = -n; y <= n; ++y) for (int z = -n; z <= n; ++z) {
                const glm::dvec3 q = p + glm::dvec3(x, y, z) * s;
                if (std::fabs(glm::length(q) - R) > 2.0 * s) continue;   // off the sphere: nobody asks for it
                // `key` of the cell `q` is in, WITHOUT projecting: a neighbour just off the sphere is also a surface cell.
                auto [it, fresh] = dug.try_emplace(key(q / R, R), (float)bottomElevM);
                if (!fresh) it->second = std::min(it->second, (float)bottomElevM);
            }
        }
    };

    // --- ZONE: all authoritative state hangs from here (one node may serve several zones) ---
    // See docs/history/2026-08-02-rules-global-state.md
    struct RulesWorld;   // definida abajo: la ventana al mundo que consume la simulacion

    /// Rejilla espacial de las piezas para la percepción: cada pieza en las celdas que toca su caja
    /// envolvente; un rayo solo mira las piezas de las celdas que cruza. Se rehace cuando cambia
    /// `ConstructionState::revision()` (añadir/quitar), no en cada rayo.
    struct PieceGrid
    {
        double cell = 16.0;
        uint64_t rev = ~0ull;
        std::unordered_map<uint64_t, std::vector<uint64_t>> cells;
        static uint64_t key(int64_t x, int64_t y, int64_t z)
        {
            return ((uint64_t)(x & 0x1FFFFF) << 42) | ((uint64_t)(y & 0x1FFFFF) << 21) | (uint64_t)(z & 0x1FFFFF);
        }
    };

    /**
     * @brief Authoritative state of a zone, with its OWN simulation (Jolt).
     *
     * Client and server stand on the SAME surface; what cannot match is that each anchors its mesh
     * under ITS player (8 mm measured, `physics_two_instances_agree`). See docs/history/2026-09-07-server-ground-flat-sphere.md
     *
     * ⚠️ The DGS is ANOTHER PROJECT: only its ABI (`dgs_game_module_v1`) is implemented here.
     */
    struct Zone
    {
        Haruka::Game::Construction::ConstructionState build;   // piezas colocadas (autoritativo)
        PieceGrid pgrid;                                  // percepción: qué piezas cruza un rayo
        FloorCache floor;                                 // suelo mínimo por celda (ver FloorCache)
        std::mutex mx;                                    // el host valida desde varios hilos

        std::unique_ptr<RulesWorld>              world;   // ventana al terreno, viva con la zona
        std::unique_ptr<Haruka::Physics::PhysicsEngine> sim;
        /// Un cuerpo por entidad POSEIDA. El `EntityTransfer` es transporte; el estado (y sobre todo
        /// la VELOCIDAD, que el transporte no lleva) vive aqui entre ticks.
        std::unordered_map<uint32_t, std::shared_ptr<Haruka::Physics::RigidBody>> bodies;
        double chunk[3] = { 0.0, 0.0, 0.0 };   // m por chunk, para des-cuantizar la posicion global
        /// El campo de suelo de la zona (null = sin tabla de materiales). La tabla vive mientras la zona: el campo la
        /// lee por puntero.
        std::shared_ptr<const Haruka::World::Materials::MaterialTable> materials;
        std::unique_ptr<Haruka::Network::ZoneGround> ground;
        uint32_t seed = 0; double weatherScale = 0.0;   // el planeta con el que se hizo `world` (ver followWorld)
    };
    inline Zone* asZone(DGS::ZoneHandle z) { return static_cast<Zone*>(z); }

    // Ventana al mundo para el núcleo de colocación: el terreno sale del sampler ANALÍTICO — el MISMO
    // en cliente y servidor, sin GL y determinista. Es lo que hace que ambos decidan igual.
    struct RulesWorld : Haruka::Physics::IWorldProvider
    {
        glm::dvec3 center{0.0};
        double     radius = 0.0;
        Haruka::World::Terrain::WorldGenParams params{};
        std::vector<Haruka::Physics::GravBody> grav;
        std::shared_ptr<const Haruka::Network::HeightField> field;   // el bake, si el host lo entrego

        explicit RulesWorld(const DGS::WorldQuery& w)
            : center(w.planetCenter[0], w.planetCenter[1], w.planetCenter[2]), radius(w.planetRadius)
        {
            params = Haruka::World::Terrain::deriveWorldParams(w.seed, w.planetRadius);
            field  = currentField();   // se fija al crear la zona y no cambia bajo ella
            // ⚠️ `grav` ESTABA VACIO, y con Jolt eso no es "sin gravedad": es que el cuerpo no cae y
            // cualquier validacion contra la fisica daria por bueno flotar. La masa sale del MISMO
            // proxy de densidad media terrestre que usa el motor (`kEarthMeanDensity`), asi que un
            // cuerpo de radio terrestre da 9,82 m/s2 en superficie — el servidor no puede tener otra
            // gravedad que el cliente.
            if (radius > 0.0) {
                const double mass = Haruka::World::Planet::kEarthMeanDensity * (4.0 / 3.0)
                                  * 3.14159265358979323846 * radius * radius * radius;
                grav.push_back({ center, mass, radius, 0.0, -1 });
            }
        }
        bool       hasActivePlanet()    const override { return radius > 0.0; }
        glm::dvec3 activePlanetCenter() const override { return center; }
        double     activePlanetRadius() const override { return radius; }
        const std::vector<Haruka::Physics::GravBody>& gravBodies() const override { return grav; }
        double     terrainHeightAt(const glm::dvec3& p) const override
        {
            const glm::dvec3 d = p - center;
            const double len = glm::length(d);
            if (len < 1e-6) return 0.0;
            // ⚠️ EL MISMO SUELO QUE LA VALIDACION. Si la simulacion del servidor cayera sobre otra
            // superficie que el control de noclip, el servidor se contradiria a si mismo: avanzaria
            // al jugador hasta una cota que su propio validador rechaza.
            return groundElevM(field, d / len, params, radius);
        }
    };

    // El host envía el catálogo al cargar el mundo. Sin él no se puede validar colocación: no se
    // sabría el tamaño de cada pieza, y sin tamaño no hay solape que comprobar.
    void setPieceCatalog(DGS::ZoneHandle zh, const DGS::PieceDesc* types, uint16_t n)
    {
        Zone* z = asZone(zh);
        if (!z) return;
        std::vector<Haruka::Game::Construction::PieceType> cat;
        cat.reserve(n);
        for (uint16_t i = 0; i < n && types; ++i) {
            Haruka::Game::Construction::PieceType t;
            t.id          = types[i].typeId;
            t.halfExtents = glm::dvec3(types[i].half[0], types[i].half[1], types[i].half[2]);
            t.supports    = types[i].supports;
            t.needsFlat   = types[i].needsFlat != 0;
            cat.push_back(t);
        }
        std::lock_guard<std::mutex> lk(z->mx);
        z->build.setCatalog(std::move(cat));
    }

    // Valida (y si procede REGISTRA) una colocación. Devuelve 1 = aceptada.
    int validatePlace(Zone* z, const DGS::ActionHeader& h, const uint8_t* blob, uint16_t n, const DGS::WorldQuery* w)
    {
        if (!z || !w || n < sizeof(DGS::ActionHeader) + sizeof(DGS::PlaceAction)) return 0;
        DGS::PlaceAction p{};
        std::memcpy(&p, blob + sizeof(DGS::ActionHeader), sizeof(p));

        for (int i = 0; i < 3; ++i) if (!std::isfinite(p.pos[i]))  return 0;
        for (int i = 0; i < 4; ++i) if (!std::isfinite(p.quat[i])) return 0;

        const glm::dvec3 pos(p.pos[0], p.pos[1], p.pos[2]);
        glm::dquat q(p.quat[3], p.quat[0], p.quat[1], p.quat[2]);
        const double qlen = glm::length(q);
        if (qlen < 1e-9) return 0;
        q /= qlen;

        // ALCANCE: no se coloca a distancia arbitraria del punto declarado de la acción.
        const glm::dvec3 at(h.at[0], h.at[1], h.at[2]);
        if (glm::length(pos - at) > 32.0) return 0;

        RulesWorld world(*w);
        std::lock_guard<std::mutex> lk(z->mx);
        // EL MISMO `validate` que el cliente: no solapa otra pieza, está anclada, apoyo correcto…
        if (z->build.validate(p.typeId, pos, q, world) != Haruka::Game::Construction::Placement::Ok) return 0;
        z->build.add(p.typeId, pos, q, world);   // aceptada → pasa a ser estado autoritativo
        return 1;
    }

    /// DESTROYING a piece frees its place. Without this the module kept every piece ever accepted, and rebuilding where
    /// something had been removed was rejected for overlapping a piece nobody could see. The payload is the entity's own
    /// (the zone's copy, not what the client says). Not a piece, or not one of ours: nothing to free, and still admissible.
    void forgetPiece(Zone* z, const uint8_t* payload, size_t n)
    {
        Haruka::Network::PlacedPiece p;
        if (!z || !Haruka::Network::parsePlacedPiece(payload, n, p)) return;
        std::lock_guard<std::mutex> lk(z->mx);
        for (const auto& [id, pc] : z->build.pieces())
            if (pc.typeId == p.typeId && glm::length(pc.position - p.position) < 1e-3) { z->build.erasePiece(id); return; }
    }

    /// The lowest ground a stroke leaves, if it digs. Caller holds `z->mx`.
    void noteDig(Zone* z, const Haruka::World::GroundStroke& s, const DGS::WorldQuery* w)
    {
        using Op = Haruka::World::GroundStroke::Op;
        if (s.op == Op::Add) return;
        const glm::dvec3 rel = s.pos - glm::dvec3(w->planetCenter[0], w->planetCenter[1], w->planetCenter[2]);
        const double elev = glm::length(rel) - w->planetRadius;
        const double low  = s.op == Op::Level ? (double)s.amountM : elev - (s.op == Op::Crater ? s.amountM : s.radiusM);
        z->floor.lower(rel, s.op == Op::Level ? 1.5 * s.radiusM + 1.0 : s.radiusM, low, w->planetRadius);
    }

    /// APPEND / RESTORE of a log of dug ground (DigRecord.h). `ask`: one record, judged; otherwise the whole log, taken in.
    /// `at` is a float in world metres: good enough to know the chunk, whose cell centres are far from its faces.
    int digLog(Zone* z, const DGS::ActionHeader& h, const uint8_t* payload, size_t n, const DGS::WorldQuery* w, bool ask)
    {
        DGS::LogView v;
        if (!DGS::parseLog(payload, n, v)) return 0;
        if (!Haruka::Network::isDigLog(v)) return 1;   // another log, of the game: well formed
        if (!w || !(w->planetRadius > 1.0) || !(w->chunkSizeX > 0.0f)) return ask ? 0 : 1;
        const double chunkM = w->chunkSizeX;
        int32_t chunk[3];
        for (int i = 0; i < 3; ++i) chunk[i] = (int32_t)std::floor((double)h.at[i] / chunkM);
        for (size_t i = 0; i < v.count; ++i) {
            Haruka::Network::DigRecord r;
            std::memcpy(&r, v.record(i), sizeof(r));
            Haruka::World::GroundStroke s;
            if (!Haruka::Network::decodeDig(r, chunk, chunkM, s)) { if (ask) return 0; continue; }
            if (ask) {   // in the cell whose log it wants to write in
                const auto c = Haruka::Network::digCellOf(s.pos, chunkM);
                for (int k = 0; k < 3; ++k) if (c.chunk[k] != chunk[k] || c.cell[k] != v.key[1 + k]) return 0;
            }
            if (!z) continue;
            std::lock_guard<std::mutex> lk(z->mx);
            noteDig(z, s, w);
        }
        return 1;
    }

    /// A piece that was already in the world when this module started: it occupies its place and holds others up. Not
    /// judged again: it was, and the ground or its neighbours may have changed since.
    void restorePiece(Zone* z, const uint8_t* payload, size_t n, const DGS::WorldQuery* w)
    {
        Haruka::Network::PlacedPiece p;
        if (!z || !w || !Haruka::Network::parsePlacedPiece(payload, n, p)) return;
        RulesWorld world(*w);
        std::lock_guard<std::mutex> lk(z->mx);
        if (!z->build.type(p.typeId)) return;
        for (const auto& [id, pc] : z->build.pieces())
            if (pc.typeId == p.typeId && glm::length(pc.position - p.position) < 1e-3) return;
        z->build.add(p.typeId, p.position, p.orientation, world);
    }

    // ── THE CEILING OF LEGITIMATE DIVERGENCE ─────────────────────────────────────────────────────
    // A SUM OF MEASURED TERMS, each with its test:
    //   · ANCHOR (`kAnchorM`) — client and server build their collision mesh under THEIR player
    //     (8.1 mm, `physics_two_instances_agree`).
    //   · ONE SUB-STEP (`maxSpeed / kFixedHz`) — the fixed-step accumulator leaves a remainder, so the
    //     client may be up to one sub-step ahead or behind. Scales with speed, not a constant in metres.
    //   · LATENCY — already covered by `maxSpeed·dt`, with the `dt` the host MEASURES.
    // ⚠️ And one UNMEASURED term, declared as such: the client moves the player with a
    // `CharacterVirtual`, the server with a rigid body. Margin is reserved WITH A NAME, as debt.
    // See docs/history/2026-09-07-rules-invented-thresholds.md
    namespace Tolerance
    {
        constexpr double kAnchorM     = 0.010;  // 8.1 mm measured, rounded up
        constexpr double kFixedHz     = 60.0;   // el paso fijo de `PhysicsEngine::advance`
        constexpr double kUnmeasuredM = 0.50;   // DEBT: character vs rigid body, unmeasured

        /// ⚠️ LO QUE EL PROPIO TRANSPORTE NO PUEDE REPRESENTAR. `DGS::MoveSample::lastG{X,Y,Z}` son
        /// **float en el ABI**, y un float a radio terrestre tiene 0,5 m de resolucion: el punto de
        /// referencia contra el que se mide el salto llega ya cuantizado. A 5 m/s y 1/60 s el
        /// presupuesto entero son 0,68 m, asi que no es un detalle — se come mas de la mitad, y sin
        /// contarlo el servidor expulsa por "teleport" a un jugador que NO SE HA MOVIDO.
        ///
        /// Lo caza `dgs_ground_matches_engine`, que puso a un jugador quieto en un valle a radio
        /// terrestre y lo vio expulsar. NO es una constante: es medio ulp del float EN ESA MAGNITUD,
        /// o sea una propiedad del formato, y se calcula.
        ///
        /// ⚠️ El arreglo de verdad es que `lastG*` sean `double`, o que viajen troceados como ya hace
        /// `EntityTransfer` (indice de chunk entero + resto en float). Pero el ABI es del DGS, que es
        /// OTRO PROYECTO: aqui se ACOTA el error, no se cambia el formato ajeno.
        inline double transportM(double gx, double gy, double gz)
        {
            auto halfUlp = [](double v) {
                const float f = (float)std::fabs(v);
                if (!std::isfinite(f)) return 0.0;
                return (double)(std::nextafterf(f, 3.4e38f) - f) * 0.5;
            };
            const double ex = halfUlp(gx), ey = halfUlp(gy), ez = halfUlp(gz);
            return std::sqrt(ex * ex + ey * ey + ez * ez);
        }

        inline double physicsM(double maxSpeed)
        {
            const double sp = (maxSpeed > 0.0 && std::isfinite(maxSpeed)) ? maxSpeed : 0.0;
            return kAnchorM + sp / kFixedHz + kUnmeasuredM;
        }
    }

    int validateMove(DGS::ZoneHandle zh, const DGS::MoveSample* s, const DGS::WorldQuery* w)
    {
        if (!s || !s->now || !w) return 1;
        const float dt = s->dtSeconds;
        if (dt <= 0.0f || dt > 2.0f) return 1;   // sin muestra fiable → no penalizar

        // Posición GLOBAL reportada (m). El host manda chunk + pos coherentes en metros.
        const double gx = (double)s->now->chunkX * w->chunkSizeX + s->now->pos[0];
        const double gy = (double)s->now->chunkY * w->chunkSizeY + s->now->pos[1];
        const double gz = (double)s->now->chunkZ * w->chunkSizeZ + s->now->pos[2];

        // (1) VELOCIDAD / TELEPORT: el salto desde el último punto no puede superar maxSpeed·dt.
        const double dx = gx - s->lastGX, dy = gy - s->lastGY, dz = gz - s->lastGZ;
        const double distSq = dx * dx + dy * dy + dz * dz;
        // Lo que se puede recorrer en `dt` MAS el techo de divergencia legitima (ver arriba).
        const double budget = (double)s->maxSpeed * dt
                            + Tolerance::physicsM((double)s->maxSpeed)
                            + Tolerance::transportM(gx, gy, gz);   // `lastG*` son float en el ABI
        if (distSq > budget * budget) return 0;                 // speed-hack / teleport

        // (2) TERRAIN: do not go through the ground (noclip), against the module's ground source.
        if (w->planetRadius > 1.0) {
            const glm::dvec3 center(w->planetCenter[0], w->planetCenter[1], w->planetCenter[2]);
            const glm::dvec3 rel = glm::dvec3(gx, gy, gz) - center;
            const double playerR = glm::length(rel);
            if (playerR > 1.0) {
                Haruka::World::Terrain::WorldGenParams W = Haruka::World::Terrain::deriveWorldParams(w->seed, w->planetRadius);
                W.reliefStrength = w->reliefStrength;
                W.profile        = w->profile;
                const glm::dvec3 dir = rel / playerR;
                // Suelo = MÍNIMO local del analítico (ver FloorCache): acota por debajo la malla sobre la
                // que camina el cliente, así que un jugador legítimo NUNCA cae por debajo. El margen
                // pequeño que queda es solo holgura numérica, no un parche para el desfase malla↔analítico
                // — eso ya lo cubre el mínimo.
                double surface;
                if (Zone* z = asZone(zh)) {
                    std::lock_guard<std::mutex> lk(z->mx);
                    surface = w->planetRadius
                            + z->floor.minElevM(dir, W, w->planetRadius, z->world ? z->world->field
                                                                                  : currentField());
                } else {   // sin zona (host antiguo): comportamiento anterior, margen constante
                    surface = w->planetRadius + groundElevM(currentField(), dir, W, w->planetRadius)
                            - 5.0;
                }
                // El MISMO techo que arriba: el suelo minimo ya acota el desfase malla/analitico
                // (ver `FloorCache`), asi que lo unico que queda por debajo de el es la fisica.
                // ⚠️ SIN campo de altura entregado, `surface` es el radio de referencia a pelo y este
                // umbral solo separa "bajo el nivel del mar" de "sobre el nivel del mar". Con campo,
                // es el suelo de verdad. Ver `groundElevM` y `Network/HeightField.h`.
                if (playerR < surface - Tolerance::physicsM((double)s->maxSpeed)) return 0;  // noclip
            }
        }
        return 1;
    }

    // Validación GENÉRICA de una acción. El blob es OPACO: solo se asume que ABRE con un ActionHeader
    // (formato común del motor); el payload que sigue es del juego y NO se toca. Se comprueban SOLO
    // invariantes que no requieren estado de mundo — malformación o valores absurdos, que ningún juego
    // legítimo emite. La semántica con estado (¿posee el ítem?, ¿está en alcance?, ¿es el dueño del
    // inventario?) la resuelve el módulo del PROYECTO, que sí conoce la estructura. NULO → host acepta.
    int validateAction(DGS::ZoneHandle zh, uint32_t actor, const uint8_t* blob, uint16_t n, const DGS::WorldQuery* w)
    {
        if (!blob || n < sizeof(DGS::ActionHeader)) return 0;   // sin encabezado válido → rechazo

        DGS::ActionHeader h{};
        std::memcpy(&h, blob, sizeof(h));                       // sin alias: el blob no está alineado

        if (h.verb == DGS::ACT_NONE || h.verb >= DGS::ACT__COUNT) return 0;  // verbo desconocido
        if (h.flags != 0) return 0;                                          // bits reservados puestos
        if (!std::isfinite(h.amount) || h.amount < 0.0f) return 0;           // cantidad absurda
        // Lo que un jugador le hace al CAMPO DE SUELO (Network/FieldEvent.h): prender fuego, echar material. Esto corre
        // en el VALIDADOR, que no tiene el campo de la zona: se juzga sin estado. Aceptado, la zona lo aplica con
        // `Field::fieldAction` (y ahí se mira el alcance). Sin tabla de materiales, falla cerrado.
        if (h.verb == DGS::ACT_INTERACT) {
            Haruka::Network::FieldEvent fe;
            if (Haruka::Network::readFieldEvent(blob + sizeof(h), n - sizeof(h), fe)) {
                (void)actor;
                std::lock_guard<std::mutex> lk(g_matMx);
                return g_materials && Haruka::Network::ZoneGround::sane(fe, *g_materials) ? 1 : 0;
            }
        }
        // Cotas de cordura por verbo (un cliente honesto nunca las cruza; un cheat sí).
        if (h.verb == DGS::ACT_DAMAGE   && h.amount > 1.0e6f)  return 0;     // daño imposible
        if (h.verb == DGS::ACT_TRANSFER && h.amount > 1.0e5f)  return 0;     // stack imposible
        for (int i = 0; i < 3; ++i) if (!std::isfinite(h.at[i])) return 0;   // punto no finito

        // COLOCAR es el único verbo que este módulo entiende A FONDO: es geometría del MOTOR
        // (HarukaConstruction), no semántica de un juego. Se valida con el mismo núcleo que el cliente.
        if (h.verb == DGS::ACT_PLACE) return validatePlace(asZone(zh), h, blob, n, w);

        if (h.verb == DGS::ACT_DESTROY) { forgetPiece(asZone(zh), blob + sizeof(h), n - sizeof(h)); return 1; }

        // DUG GROUND. What is checked is that the stroke is sane and belongs to the place it says; whether the player
        // had the tool and was within reach is the game's, like the inventory below.
        if (h.verb == DGS::ACT_APPEND)  return digLog(asZone(zh), h, blob + sizeof(h), n - sizeof(h), w, true);
        if (h.verb == DGS::ACT_RESTORE) {
            if (DGS::isLog(blob + sizeof(h), n - sizeof(h))) digLog(asZone(zh), h, blob + sizeof(h), n - sizeof(h), w, false);
            else restorePiece(asZone(zh), blob + sizeof(h), n - sizeof(h), w);
            return 1;
        }

        // TIRAR algo no es COLOCAR una pieza: no hay catalogo, ni encaje, ni apoyo que comprobar. Lo
        // que habria que comprobar —que el objeto estuviera de verdad en tu inventario— es semantica
        // del juego, y este modulo no lleva inventarios. Asi que pasa si esta bien formada, y queda
        // ESCRITO que hoy cualquiera puede tirar cualquier cosa: la regla que falta es "¿lo tenias?".
        if (h.verb == DGS::ACT_DROP) return 1;

        return 1;   // bien formada; el resto (estado) lo decide el módulo del proyecto
    }

    // --- CICLO DE VIDA de la zona ---------------------------------------------------------------
    /**
     * @brief Crea la zona Y SU SIMULACION.
     *
     * ⚠️ EL `WorldQuery` SE COPIA AL MONTAR, no se guarda el puntero: el host dice que vive toda la
     * sesion, pero `RulesWorld` necesita los `WorldGenParams` derivados de la semilla y eso se hace
     * UNA vez, no por consulta. `deriveWorldParams` es el mismo camino que usa el cliente.
     */
    /**
     * @brief El mundo de la zona (suelo, gravedad, física) y su campo de suelo, para el planeta que dice el host.
     *
     * ⚠️ EL HOST CREA LA ZONA ANTES DE SABER EL PLANETA: el nodo del DGS llama a `createZone` al arrancar, y la
     * semilla, el radio y el centro le llegan después, cuando contesta el world_node (`fillWorldQuery` en cada tick).
     * Fijarlos en `createZone` dejaba la física de la zona sobre un planeta de radio 0 para siempre. Por eso
     * `followWorld` lo rehace cuando el planeta cambia (en la práctica, una vez: al llegar la información del mundo).
     * Los cuerpos se rehacen desde el siguiente `EntityTransfer` (como al entrar una entidad).
     */
    void buildWorld(Zone* z, const DGS::WorldQuery& w)
    {
        z->ground.reset();   // su suelo lee el mundo de antes: fuera primero
        z->world = std::make_unique<RulesWorld>(w);
        z->seed = w.seed; z->weatherScale = w.weatherTimeScale;
        // ⚠️ LA SIMULACION SE MONTA AUNQUE NADIE LA USE TODAVIA, y es barato: `PhysicsEngine` no construye suelo hasta
        // que hay un cuerpo dinamico (ver `near` en su update).
        z->bodies.clear();
        z->sim = std::make_unique<Haruka::Physics::PhysicsEngine>();
        z->sim->setWorldProvider(z->world.get());
        // EL CAMPO DE SUELO, si el despliegue dejó la tabla y ya hay planeta: mismo cielo (semilla y escala del mundo)
        // y mismo suelo que el cliente (el bake de la zona).
        Haruka::World::Materials::GroundField::Config cfg;
        { std::lock_guard<std::mutex> lk(g_matMx); z->materials = g_materials; cfg = g_groundCfg; }
        if (z->materials && z->world->radius > 1.0) {
            Haruka::Network::ZoneGround::Setup gs;
            gs.table = z->materials.get(); gs.cfg = cfg; gs.seed = w.seed;
            gs.weatherTimeScale = w.weatherTimeScale > 0.0 ? w.weatherTimeScale : 1.0;
            gs.center = z->world->center; gs.radius = z->world->radius;
            RulesWorld* rw = z->world.get();   // vive mientras `z->ground`: se rehacen juntos, y el campo antes
            gs.groundM = [rw](const glm::dvec3& dir) { return groundElevM(rw->field, dir, rw->params, rw->radius); };
            z->ground = std::make_unique<Haruka::Network::ZoneGround>();
            if (!z->ground->configure(gs)) z->ground.reset();
        }
    }

    /// Con `z->mx` tomado. Rehace el mundo si el planeta del host ya no es aquel con el que se hizo.
    void followWorld(Zone* z, const DGS::WorldQuery* w)
    {
        if (!z || !w || !(w->planetRadius > 1.0) || !z->world) return;
        const RulesWorld& o = *z->world;
        if (o.radius == w->planetRadius && z->seed == w->seed && z->weatherScale == w->weatherTimeScale &&
            o.center == glm::dvec3(w->planetCenter[0], w->planetCenter[1], w->planetCenter[2])) return;
        HARUKA_LOGI("Rules", "planeta del host: semilla %u, radio %.0f m (antes %.0f) -> se rehace el mundo de la zona",
                    (unsigned)w->seed, w->planetRadius, o.radius);
        buildWorld(z, *w);
    }

    DGS::ZoneHandle createZone(const DGS::WorldQuery* w)
    {
        // La tercera via del campo de altura: un host que no conoce nuestros simbolos, pero un
        // servidor al que si le han dejado el fichero al lado. UNA vez, y solo si nadie lo instalo ya
        // por codigo — quien llama explicitamente manda sobre el entorno.
        static const bool envOnce = [] {
            if (currentField()) return true;
            if (const char* p = std::getenv("HARUKA_RULES_HEIGHT_FIELD"))
                if (*p) haruka_rules_load_height_field(p);
            return true;
        }();
        (void)envOnce;
        // And the scene's TERRAIN SHAPES over that field (a gulf dug, a terrace raised: `TerrainPad` objects): the
        // client stands on bake + shapes, so the server must judge against the same. `HARUKA_RULES_SCENE=<scene>`
        // (the files it includes come with it). Once, on the field installed, with this world's planet centre.
        static const bool sceneOnce = [w] {
            const char* p = std::getenv("HARUKA_RULES_SCENE");
            if (!p || !*p || !w) return true;
            haruka_rules_load_scene_shapes(p, w->planetCenter);
            return true;
        }();
        (void)sceneOnce;

        // Y el catalogo, por la misma via y por la misma razon: un servidor al que le han dejado el
        // fichero al lado. Sin el, `validatePlace` juzga contra una lista vacia y rechaza todo.
        static const bool catOnce = [] {
            if (const char* p = std::getenv("HARUKA_RULES_PIECE_CATALOG"))
                if (*p) haruka_rules_load_piece_catalog(p);
            return true;
        }();
        (void)catOnce;
        static const bool matOnce = [] {
            bool have; { std::lock_guard<std::mutex> lk(g_matMx); have = (bool)g_materials; }
            if (!have) if (const char* p = std::getenv("HARUKA_RULES_MATERIALS")) if (*p) haruka_rules_load_materials(p);
            return true;
        }();
        (void)matOnce;

        Zone* z = new Zone();
        // Si el despliegue dejo un catalogo, la zona nace con el. Sin esto `validatePlace` juzga
        // contra una lista vacia y rechaza cualquier colocacion — que es lo que pasaba.
        {
            std::lock_guard<std::mutex> lk(g_catMx);
            if (!g_catalog.empty()) z->build.setCatalog(g_catalog);
        }
        if (w) {
            z->chunk[0] = (double)w->chunkSizeX;
            z->chunk[1] = (double)w->chunkSizeY;
            z->chunk[2] = (double)w->chunkSizeZ;
            buildWorld(z, *w);
        }
        return z;
    }

    /**
     * @brief Avanza UNA entidad que esta zona posee, con la MISMA fisica que corre el cliente.
     *
     * ── POR QUE ESTO CAMBIA LA VALIDACION, Y NO SOLO LA SIMULACION ──────────────────────────────
     *
     * `validateMove` juzga contra el sampler ANALITICO porque el servidor no tenia malla, y su propia
     * nota mide el precio: la malla del cliente llega a quedar **5,12 m por debajo** del analitico, el
     * margen fijo era 5,0 m, y el servidor **expulsaba a jugadores legitimos**. La `FloorCache` existe
     * para tapar esa asimetria de MODELO, no una de red.
     *
     * Con Jolt aqui los dos pisan la misma superficie. El techo de divergencia legitima deja de tener
     * que cubrir "la malla suaviza 5 m" y se queda en lo que de verdad no puede coincidir: cada uno
     * ancla su malla bajo SU jugador, y eso son **8 mm** (`physics_two_instances_agree`). Ese numero
     * es el umbral de trampa: lo que un cliente puede mentir sin que se note baja de metros a
     * milimetros.
     *
     * ⚠️ EL ESTADO VIVE EN LA ZONA, NO EN EL `EntityTransfer`. El transporte no lleva VELOCIDAD, asi
     * que si el cuerpo se reconstruyera en cada tick caeria siempre desde parado y no seria fisica:
     * seria una sucesion de saltos. Por eso `Zone::bodies` persiste entre ticks y el
     * `EntityTransfer` solo entra y sale.
     */
    void step(DGS::ZoneHandle zh, DGS::EntityTransfer* e, float dt, const DGS::WorldQuery* w)
    {
        Zone* z = asZone(zh);
        if (!z || !e || !w || !z->sim || !z->world || dt <= 0.0f) return;
        std::lock_guard<std::mutex> lk(z->mx);
        followWorld(z, w);

        // Posicion GLOBAL, con la MISMA des-cuantizacion que `validateMove`. Escribirla dos veces
        // seria abrir la puerta a que el validador y el simulador situaran la entidad en dos sitios.
        const glm::dvec3 g((double)e->chunkX * z->chunk[0] + (double)e->pos[0],
                           (double)e->chunkY * z->chunk[1] + (double)e->pos[1],
                           (double)e->chunkZ * z->chunk[2] + (double)e->pos[2]);
        // El campo de suelo existe alrededor de los JUGADORES que esta zona avanza.
        if (z->ground && e->type == DGS::ENT_PLAYER)
            z->ground->seePlayer(e->uuid, g);

        auto it = z->bodies.find(e->uuid);
        if (it == z->bodies.end()) {
            auto b = std::make_shared<Haruka::Physics::RigidBody>();
            b->position = g;
            b->radius   = 0.5;      // TODO: del catalogo de la entidad cuando el ABI lo lleve
            b->mass     = 70.0;
            b->isCharacter = false;
            b->name     = "e" + std::to_string(e->uuid);
            z->sim->addBody(b);
            it = z->bodies.emplace(e->uuid, b).first;
        }
        std::shared_ptr<Haruka::Physics::RigidBody>& body = it->second;

        // ⚠️ NO SE PISA LA POSICION DEL CUERPO CON LA DEL CLIENTE. Este `step` es el camino
        // AUTORITATIVO: si copiara lo que el cliente afirma, el servidor estaria simulando la mentira
        // del cliente y la validacion no serviria de nada. La afirmacion del cliente entra por
        // `validateMove`, que es donde se juzga; aqui solo se avanza lo que el servidor cree.
        z->sim->advance((double)dt);

        // Y de vuelta al transporte, en el MISMO marco de chunk que llego.
        const glm::dvec3 p = body->position;
        e->pos[0] = (float)(p.x - (double)e->chunkX * z->chunk[0]);
        e->pos[1] = (float)(p.y - (double)e->chunkY * z->chunk[1]);
        e->pos[2] = (float)(p.z - (double)e->chunkZ * z->chunk[2]);
    }

    void destroyZone(DGS::ZoneHandle zh) { delete asZone(zh); }

    // --- TRASPASO por REGIÓN --------------------------------------------------------------------
    // Formato: cabecera {magia, versión, nº piezas} + una entrada POD por pieza. Simple y versionado a
    // propósito: el módulo es dueño del formato y el host solo transporta bytes. Región = esfera
    // (centro + radio), que es lo natural en un mundo planetario.
    struct BlobHead { uint32_t magic; uint16_t version; uint16_t pad; uint32_t count; };
    struct BlobPiece { uint16_t typeId; uint16_t pad; double pos[3]; double quat[4]; };
    constexpr uint32_t kBlobMagic = 0x48524750u;   // 'HRGP'
    // v2 = v1 (las piezas) + `uint32_t` bytes + las celdas del CAMPO DE SUELO de la región (GroundField::serialize).
    // Se sigue aceptando v1 (sin campo): un nodo viejo puede ceder a uno nuevo.
    constexpr uint16_t kBlobVer   = 2;

    bool inRegion(const glm::dvec3& p, const double c[3], double r)
    {
        const glm::dvec3 cc(c[0], c[1], c[2]);
        return glm::length(p - cc) <= r;
    }

    size_t serializeRegion(DGS::ZoneHandle zh, const double center[3], double radius,
                           uint8_t* out, size_t cap)
    {
        Zone* z = asZone(zh);
        if (!z || !center || radius <= 0.0) return 0;
        std::lock_guard<std::mutex> lk(z->mx);

        std::vector<BlobPiece> sel;
        for (const auto& [id, pc] : z->build.pieces()) {
            if (!inRegion(pc.position, center, radius)) continue;
            BlobPiece b{};
            b.typeId = pc.typeId;
            b.pos[0] = pc.position.x; b.pos[1] = pc.position.y; b.pos[2] = pc.position.z;
            b.quat[0] = pc.orientation.x; b.quat[1] = pc.orientation.y;
            b.quat[2] = pc.orientation.z; b.quat[3] = pc.orientation.w;
            sel.push_back(b);
        }
        const std::vector<uint8_t> field = z->ground ? z->ground->serializeRegion(glm::dvec3(center[0], center[1], center[2]), radius)
                                                     : std::vector<uint8_t>{};
        const size_t pieces = sizeof(BlobHead) + sel.size() * sizeof(BlobPiece);
        const size_t need = pieces + sizeof(uint32_t) + field.size();
        if (!out || cap < need) return need;          // preguntar tamaño / buffer insuficiente

        BlobHead hd{ kBlobMagic, kBlobVer, 0, (uint32_t)sel.size() };
        std::memcpy(out, &hd, sizeof(hd));
        if (!sel.empty())
            std::memcpy(out + sizeof(hd), sel.data(), sel.size() * sizeof(BlobPiece));
        const uint32_t fn = (uint32_t)field.size();
        std::memcpy(out + pieces, &fn, sizeof fn);
        if (fn) std::memcpy(out + pieces + sizeof fn, field.data(), fn);
        return need;
    }

    int mergeRegion(DGS::ZoneHandle zh, const uint8_t* in, size_t n)
    {
        Zone* z = asZone(zh);
        if (!z || !in || n < sizeof(BlobHead)) return 0;
        BlobHead hd{};
        std::memcpy(&hd, in, sizeof(hd));
        if (hd.magic != kBlobMagic || (hd.version != 1 && hd.version != kBlobVer)) return 0;   // formato ajeno
        const size_t pieces = sizeof(BlobHead) + (size_t)hd.count * sizeof(BlobPiece);
        if (n < pieces) return 0;
        // v2: el campo. Se comprueba ENTERO antes de tocar nada: o entra todo (piezas y campo), o nada.
        const uint8_t* field = nullptr; uint32_t fn = 0;
        if (hd.version >= 2) {
            if (n < pieces + sizeof fn) return 0;
            std::memcpy(&fn, in + pieces, sizeof fn);
            if (n != pieces + sizeof fn + fn) return 0;
            field = in + pieces + sizeof fn;
        }

        std::lock_guard<std::mutex> lk(z->mx);
        if (fn && z->ground && !z->ground->mergeRegion(field, fn)) return 0;   // otra tabla de materiales: rechazo
        for (uint32_t i = 0; i < hd.count; ++i) {
            BlobPiece b{};
            std::memcpy(&b, in + sizeof(BlobHead) + (size_t)i * sizeof(BlobPiece), sizeof(b));
            // Se INCORPORA tal cual: ya lo validó el nodo que la aceptó. Revalidar aquí rechazaría
            // piezas legítimas cuyo apoyo se quedó en el nodo vecino (justo al borde de la región).
            z->build.addRaw(b.typeId, glm::dvec3(b.pos[0], b.pos[1], b.pos[2]),
                            glm::dquat(b.quat[3], b.quat[0], b.quat[1], b.quat[2]));
        }
        return 1;
    }

    void dropRegion(DGS::ZoneHandle zh, const double center[3], double radius)
    {
        Zone* z = asZone(zh);
        if (!z || !center || radius <= 0.0) return;
        std::lock_guard<std::mutex> lk(z->mx);
        std::vector<uint64_t> doomed;
        for (const auto& [id, pc] : z->build.pieces())
            if (inRegion(pc.position, center, radius)) doomed.push_back(id);
        for (uint64_t id : doomed) z->build.erasePiece(id);
        if (z->ground) z->ground->dropRegion(glm::dvec3(center[0], center[1], center[2]), radius);
    }

    // Self-check: al cargar el módulo, prueba que el sampler del motor está VIVO dentro del .so
    // (GL-free) — deriva params de un seed demo y muestrea una dirección. Log una vez, no valida nada.
    void selfCheck()
    {
        Haruka::World::Terrain::WorldGenParams W = Haruka::World::Terrain::deriveWorldParams(42u, 1.5e6);
        Haruka::World::Terrain::TerrainSample  t = Haruka::World::Terrain::sampleTerrainV2(glm::normalize(glm::vec3(1, 1, 1)), W, 1.5e6);
        HARUKA_LOGI("Rules", "sampler del motor OK (GL-free): elevKm=%.4f en dir(1,1,1)", t.elevKm);
    }

    // ════════════════════════════════════════════════════════════════════════════════════════════
    // PERCEPCIÓN (DGS perception.h): el servidor es autoritativo, así que al cliente solo le llega lo
    // que su personaje PERCIBE. Lo que no se le manda, un cliente trucado no lo puede pintar (wallhack)
    // ni listar (ESP). Por pareja (observador, objetivo):
    //   · VISTO  — hay línea de visión de los ojos del observador a ALGÚN punto del objetivo inflado
    //     por `marginM` (revelar un poco ANTES, para que no aparezca de golpe con la latencia), sin
    //     cortar el TERRENO ni ninguna PIEZA colocada.
    //   · OÍDO   — no se ve, pero su sonido llega: cae con la distancia y cada obstáculo atravesado lo
    //     atenúa. El host lo convierte en un punto ANÓNIMO (sin uuid ni tipo) — "algo suena ahí".
    //   · NADA.
    // La atenuación por pieza es la LEY DE MASAS del motor (Core/MassLaw.h, compartida con
    // Core/Propagation): un tabique ligero deja oír, un muro de mampostería no. Y un rayo no recorre
    // todas las piezas: solo las de las celdas que cruza (PieceGrid).
    // ════════════════════════════════════════════════════════════════════════════════════════════
    namespace Perception
    {
        constexpr double kEyeM          = 1.6;    // ojos sobre el punto del jugador (sobre la superficie)
        constexpr double kBodyM         = 1.0;    // punto del objetivo que se mira (media altura)
        constexpr double kHearRefM      = 10.0;   // a esta distancia, en abierto, se oye a 1/4
        constexpr float  kHearMin       = 0.01f;  // por debajo, no se oye
        constexpr float  kTerrainLoss   = 0.1f;   // lo que deja pasar el terreno (una loma en medio)
        constexpr int    kTerrainSteps  = 48;     // muestras del rayo contra el terreno

        // Segmento p0→p1 contra caja orientada (centro c, orientación q, semiejes h): slabs en local.
        bool segmentHitsObb(const glm::dvec3& p0, const glm::dvec3& p1,
                            const glm::dvec3& c, const glm::dquat& q, const glm::dvec3& h)
        {
            const glm::dquat iq = glm::inverse(q);
            const glm::dvec3 a = iq * (p0 - c), b = iq * (p1 - c), d = b - a;
            double t0 = 0.0, t1 = 1.0;
            for (int i = 0; i < 3; ++i) {
                if (std::abs(d[i]) < 1e-12) { if (a[i] < -h[i] || a[i] > h[i]) return false; continue; }
                double ta = (-h[i] - a[i]) / d[i], tb = (h[i] - a[i]) / d[i];
                if (ta > tb) std::swap(ta, tb);
                t0 = std::max(t0, ta); t1 = std::min(t1, tb);
                if (t0 > t1) return false;
            }
            return true;
        }

        void ensureGrid(Zone* z)
        {
            if (z->pgrid.rev == z->build.revision()) return;
            auto& g = z->pgrid;
            g.cells.clear();
            for (const auto& [id, pc] : z->build.pieces()) {
                const auto* t = z->build.type(pc.typeId);
                if (!t) continue;
                const double r = glm::length(t->halfExtents);   // envolvente de la caja orientada
                const glm::dvec3 lo = (pc.position - r) / g.cell, hi = (pc.position + r) / g.cell;
                for (int64_t x = (int64_t)std::floor(lo.x); x <= (int64_t)std::floor(hi.x); ++x)
                    for (int64_t y = (int64_t)std::floor(lo.y); y <= (int64_t)std::floor(hi.y); ++y)
                        for (int64_t zz = (int64_t)std::floor(lo.z); zz <= (int64_t)std::floor(hi.z); ++zz)
                            g.cells[PieceGrid::key(x, y, zz)].push_back(id);
            }
            g.rev = z->build.revision();
        }

        /// Llama a `f(piece, type)` una vez por cada pieza de las celdas que cruza p0→p1 (recorrido exacto
        /// de celdas, Amanatides–Woo). `f` devuelve false para parar.
        template <typename F>
        void forPiecesAlong(Zone* z, const glm::dvec3& p0, const glm::dvec3& p1, F&& f)
        {
            ensureGrid(z);
            const auto& g = z->pgrid;
            if (g.cells.empty()) return;
            const glm::dvec3 a = p0 / g.cell, b = p1 / g.cell, d = b - a;
            int64_t c[3] = { (int64_t)std::floor(a.x), (int64_t)std::floor(a.y), (int64_t)std::floor(a.z) };
            const int64_t end[3] = { (int64_t)std::floor(b.x), (int64_t)std::floor(b.y), (int64_t)std::floor(b.z) };
            int step[3]; double tMax[3], tDelta[3];
            for (int i = 0; i < 3; ++i) {
                step[i] = d[i] > 0 ? 1 : (d[i] < 0 ? -1 : 0);
                if (step[i] == 0) { tMax[i] = tDelta[i] = 1e300; continue; }
                const double next = step[i] > 0 ? (double)(c[i] + 1) : (double)c[i];
                tMax[i] = (next - a[i]) / d[i];
                tDelta[i] = 1.0 / std::abs(d[i]);
            }
            std::unordered_set<uint64_t> seen;
            for (int guard = 0; guard < 100000; ++guard) {
                auto it = g.cells.find(PieceGrid::key(c[0], c[1], c[2]));
                if (it != g.cells.end())
                    for (uint64_t id : it->second) {
                        if (!seen.insert(id).second) continue;
                        auto pi = z->build.pieces().find(id);
                        if (pi == z->build.pieces().end() || pi->second.state == Haruka::Game::Construction::Piece::State::Broken) continue;
                        const auto* t = z->build.type(pi->second.typeId);
                        if (t && !f(pi->second, *t)) return;
                    }
                if (c[0] == end[0] && c[1] == end[1] && c[2] == end[2]) break;
                const int k = tMax[0] < tMax[1] ? (tMax[0] < tMax[2] ? 0 : 2) : (tMax[1] < tMax[2] ? 1 : 2);
                if (tMax[k] > 1.0) break;
                c[k] += step[k];
                tMax[k] += tDelta[k];
            }
        }

        /// ¿Alguna pieza corta el segmento? (la VISTA: basta con una)
        bool anyPieceCrosses(Zone* z, const glm::dvec3& p0, const glm::dvec3& p1)
        {
            bool hit = false;
            forPiecesAlong(z, p0, p1, [&](const auto& pc, const auto& t) {
                if (segmentHitsObb(p0, p1, pc.position, pc.orientation, t.halfExtents)) { hit = true; return false; }
                return true;
            });
            return hit;
        }

        /// Lo que dejan pasar (AMPLITUD) las piezas que corta el segmento: el producto de la ley de masas
        /// de cada una (Core/MassLaw.h, la misma cuenta que el motor). (el OÍDO)
        double piecesTransmission(Zone* z, const glm::dvec3& p0, const glm::dvec3& p1)
        {
            double tr = 1.0;
            forPiecesAlong(z, p0, p1, [&](const auto& pc, const auto& t) {
                if (segmentHitsObb(p0, p1, pc.position, pc.orientation, t.halfExtents))
                    tr *= Haruka::Core::MassLaw::transmission(Haruka::Core::MassLaw::surfaceDensity(
                        t.mass, t.halfExtents.x, t.halfExtents.y, t.halfExtents.z));
                return tr > 1e-6;   // ya no se oye nada: no hace falta seguir
            });
            return tr;
        }

        // ¿El terreno corta el segmento? Se muestrea el rayo y se compara con el suelo MÍNIMO (FloorCache):
        // la cota baja, así que un error del muestreo REVELA de más, nunca esconde de más.
        bool terrainBlocks(Zone* z, const DGS::WorldQuery* w, const glm::dvec3& p0, const glm::dvec3& p1)
        {
            if (!w || w->planetRadius <= 1.0 || !z->world) return false;
            const glm::dvec3 center(w->planetCenter[0], w->planetCenter[1], w->planetCenter[2]);
            Haruka::World::Terrain::WorldGenParams W = Haruka::World::Terrain::deriveWorldParams(w->seed, w->planetRadius);
            W.reliefStrength = w->reliefStrength;
            W.profile        = w->profile;
            for (int i = 1; i < kTerrainSteps; ++i) {   // sin los extremos: ahí están los ojos y el cuerpo
                const glm::dvec3 p = glm::mix(p0, p1, (double)i / kTerrainSteps);
                const glm::dvec3 rel = p - center;
                const double r = glm::length(rel);
                if (r < 1.0) return true;
                const double ground = w->planetRadius + z->floor.minElevM(rel / r, W, w->planetRadius, z->world->field);
                if (r < ground) return true;
            }
            return false;
        }

        glm::dvec3 upAt(const glm::dvec3& p, const DGS::WorldQuery* w)
        {
            if (w && w->planetRadius > 1.0) {
                const glm::dvec3 rel = p - glm::dvec3(w->planetCenter[0], w->planetCenter[1], w->planetCenter[2]);
                const double r = glm::length(rel);
                if (r > 1.0) return rel / r;
            }
            return glm::dvec3(0.0, 1.0, 0.0);
        }

        float sourceLevel(const DGS::PerceiveEntity* t)
        {
            if (!t->full) return 1.0f;                          // fantasma de otra zona: tipo desconocido
            switch (t->full->type) {
                case DGS::ENT_ITEM: return 0.0f;                 // un objeto en el suelo no suena
                default:            return 1.0f;                 // jugador / NPC
            }
        }

        int perceive(DGS::ZoneHandle zh, const DGS::PerceiveEntity* o, const DGS::PerceiveEntity* t,
                     float marginM, const DGS::WorldQuery* w, DGS::PerceiveResult* out)
        {
            Zone* z = asZone(zh);
            if (!z || !o || !t || !out) return 0;
            const glm::dvec3 og(o->g[0], o->g[1], o->g[2]), tg(t->g[0], t->g[1], t->g[2]);
            const glm::dvec3 upO = upAt(og, w), upT = upAt(tg, w);
            const glm::dvec3 eye  = og + upO * kEyeM;
            const glm::dvec3 body = tg + upT * kBodyM;

            // El objetivo inflado por el margen: su centro y cuatro puntos alrededor, perpendiculares a
            // la línea de mirada. Basta con que UNO se vea.
            glm::dvec3 los = body - eye;
            const double dist = glm::length(los);
            if (dist < 1e-6) { out->level = DGS::PERCEIVE_SEEN; return 1; }
            los /= dist;
            glm::dvec3 side = glm::cross(los, upO);
            if (glm::dot(side, side) < 1e-12) side = glm::cross(los, glm::dvec3(1, 0, 0));
            side = glm::normalize(side);
            const glm::dvec3 vert = glm::normalize(glm::cross(side, los));
            const double m = std::max(0.0f, marginM);
            const glm::dvec3 targets[5] = { body, body + side * m, body - side * m, body + vert * m, body - vert * m };

            std::lock_guard<std::mutex> lk(z->mx);
            for (int i = 0; i < (m > 0.0 ? 5 : 1); ++i)
                if (!anyPieceCrosses(z, eye, targets[i]) && !terrainBlocks(z, w, eye, targets[i])) {
                    out->level = DGS::PERCEIVE_SEEN;
                    return 1;
                }

            // OÍDO: por el camino directo, atenuado por lo que hay en medio.
            float loud = sourceLevel(t) / (float)std::pow(1.0 + dist / kHearRefM, 2.0);
            if (loud >= kHearMin) {
                loud *= (float)piecesTransmission(z, eye, body);
                if (terrainBlocks(z, w, eye, body)) loud *= kTerrainLoss;
            }
            if (loud >= kHearMin) { out->level = DGS::PERCEIVE_HEARD; out->loudness = loud; }
            else                  { out->level = DGS::PERCEIVE_NONE;  out->loudness = 0.0f; }
            return 1;
        }

        const DGS::PerceptionModule g_table = { DGS::PERCEPTION_ABI, &perceive };
    }

    const DGS::GameModule g_module = {
        DGS::GAME_MODULE_ABI, "haruka-default",
        &createZone, &destroyZone,
        &validateMove, &validateAction, &setPieceCatalog,
        &serializeRegion, &mergeRegion, &dropRegion,
        &step                                   // ⚠️ estaba a NULO: la zona no simulaba
    };
}

extern "C" HARUKA_RULES_API const DGS::GameModule* dgs_game_module_v1(void)
{
    static const bool once = [] { selfCheck(); return true; }();
    (void)once;
    return &g_module;
}

namespace Field
{
    // ── EL CAMPO DE SUELO, por el símbolo OPCIONAL `dgs_game_field_v1` (zone_field.h) ──────────────────────────
    void stepField(DGS::ZoneHandle zh, const DGS::WorldQuery* w, uint64_t nowMs)
    {
        Zone* z = asZone(zh);
        if (!z || !w || !w->worldTimeValid) return;   // sin reloj del mundo no hay "cuándo"
        std::lock_guard<std::mutex> lk(z->mx);
        followWorld(z, w);
        if (!z->ground) return;
        z->ground->step((double)w->worldTimeMs / 1000.0, nowMs);
    }
    size_t fieldFor(DGS::ZoneHandle zh, uint32_t observer, uint8_t* out, size_t cap)
    {
        Zone* z = asZone(zh);
        if (!z || !z->ground || !out) return 0;
        std::lock_guard<std::mutex> lk(z->mx);
        return z->ground->nextFor(observer, out, std::min(cap, DGS::MAX_FIELD_BYTES));
    }
    int fieldAction(DGS::ZoneHandle zh, uint32_t actor, const double at[3], const uint8_t* payload, uint16_t n,
                    const DGS::WorldQuery*)
    {
        Zone* z = asZone(zh);
        Haruka::Network::FieldEvent fe;
        if (!z || !z->ground || !at || !Haruka::Network::readFieldEvent(payload, n, fe)) return 0;
        std::lock_guard<std::mutex> lk(z->mx);
        return z->ground->event(actor, at, fe);
    }
    void playerJoined(DGS::ZoneHandle zh, uint32_t player)
    {
        Zone* z = asZone(zh);
        if (!z) return;
        std::lock_guard<std::mutex> lk(z->mx);
        if (z->ground) z->ground->rejoin(player);
    }
    const DGS::ZoneField g_table = { DGS::ZONE_FIELD_ABI, &stepField, &fieldFor, &fieldAction, &playerJoined };
}

/// Símbolo OPCIONAL del DGS (zone_field.h): el campo de suelo que la zona simula y reparte.
extern "C" HARUKA_RULES_API const DGS::ZoneField* dgs_game_field_v1(void)
{
    return &Field::g_table;
}

/// Símbolo OPCIONAL del DGS (perception.h): el host lo busca junto a `dgs_game_module_v1`.
extern "C" HARUKA_RULES_API const DGS::PerceptionModule* dgs_game_perception_v1(void)
{
    return &Perception::g_table;
}

// ════════════════════════════════════════════════════════════════════════════════════════════════
// EL CANAL DEL SUELO — simbolos ADICIONALES, fuera del ABI del DGS.
//
// ⚠️ WHY NOT IN `DGS::WorldQuery`: the DGS is another project and its ABI has no slot for a height
// field, and the field cannot be re-derived from the seed (`heightBakeKey` includes scene assets),
// so it has to TRAVEL. This module exports two extra symbols that the Haruka host resolves with
// `dlsym` and calls BEFORE creating zones; a DGS host that does not know them behaves as before
// (analytic + warning). Zero changes in `external/dgs/`.
//
// Y como tercera via, `HARUKA_RULES_HEIGHT_FIELD=<ruta>`: un servidor lanzado con un host ajeno
// tambien puede tener el suelo bueno sin que nadie llame a nada. Se lee UNA vez, en la primera zona.
// ════════════════════════════════════════════════════════════════════════════════════════════════

/// Entrega el campo YA EN MEMORIA. Es el camino del motor: `TerrestrialPlanet::m_heightCPU` es
/// exactamente este dato, asi que no hay que decodificar nada ni tocar el disco.
/// Devuelve 1 si queda instalado. `data == nullptr` lo DESINSTALA (vuelve al analitico).
extern "C" HARUKA_RULES_API int haruka_rules_set_height_field(int w, int h, const float* data, double baseRadiusM)
{
    if (!data || w <= 0 || h <= 0 || !(baseRadiusM > 0.0)) {
        std::lock_guard<std::mutex> lk(g_fieldMx);
        g_field.reset();
        return data ? 0 : 1;   // sin datos y sin dimensiones = desinstalar (exito)
    }
    auto f = std::make_shared<Haruka::Network::HeightField>();
    f->w = w; f->h = h; f->baseRadiusM = (float)baseRadiusM;
    f->data.assign(data, data + (size_t)w * (size_t)h);   // COPIA: el modulo sobrevive al llamante
    if (!f->valid()) return 0;
    {
        std::lock_guard<std::mutex> lk(g_fieldMx);
        g_field = std::move(f);
    }
    HARUKA_LOGI("Rules", "campo de altura instalado: %dx%d, radio base %.0f m — el noclip se valida "
                         "contra el MISMO suelo que pisa el cliente", w, h, baseRadiusM);
    return 1;
}

/// Lo mismo, desde el fichero crudo que deja el bake (`<clave>_height.hfield`). Para un servidor
/// headless que no comparte proceso con el motor.
extern "C" HARUKA_RULES_API int haruka_rules_load_piece_catalog(const char* path)
{
    if (!path || !*path) return 0;
    std::FILE* f = std::fopen(path, "rb");
    if (!f) { HARUKA_LOGW("Rules", "no encuentro el catalogo de piezas '%s'", path); return 0; }

    char     magic[4] = {0};
    uint32_t version = 0, n = 0;
    if (std::fread(magic, 1, 4, f) != 4 ||
        std::fread(&version, sizeof(version), 1, f) != 1 ||
        std::fread(&n, sizeof(n), 1, f) != 1 ||
        std::memcmp(magic, "HKPC", 4) != 0 || version != 1u)
    { std::fclose(f); HARUKA_LOGW("Rules", "'%s' no es un catalogo de piezas v1", path); return 0; }

    // Un `n` que miente es la forma barata de hacer que un nodo reserve gigabytes. Se acota.
    if (n > 65535u) { std::fclose(f); HARUKA_LOGW("Rules", "catalogo absurdo (%u piezas)", n); return 0; }

    std::vector<Haruka::Game::Construction::PieceType> cat;
    cat.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t typeId = 0; uint8_t supports = 0, needsFlat = 0; double half[3] = {0,0,0};
        if (std::fread(&typeId, sizeof(typeId), 1, f) != 1 ||
            std::fread(&supports, 1, 1, f) != 1 ||
            std::fread(&needsFlat, 1, 1, f) != 1 ||
            std::fread(half, sizeof(double), 3, f) != 3)
        { std::fclose(f); HARUKA_LOGW("Rules", "catalogo truncado en la pieza %u", i); return 0; }
        Haruka::Game::Construction::PieceType t;
        t.id = typeId;
        t.halfExtents = glm::dvec3(half[0], half[1], half[2]);
        t.supports = supports;
        t.needsFlat = needsFlat != 0;
        cat.push_back(t);
    }
    std::fclose(f);

    HARUKA_LOGI("Rules", "catalogo de piezas cargado de '%s': %u piezas", path, n);
    {
        std::lock_guard<std::mutex> lk(g_catMx);
        g_catalog = std::move(cat);
    }
    return 1;
}

/// The scene's terrain shapes (`TerrainPad` objects, `World/Terrain/TerrainPadObject.h`) laid over the installed
/// field: the ground the client stands on is bake + shapes. Needs the field first. Returns how many shapes.
extern "C" HARUKA_RULES_API int haruka_rules_load_scene_shapes(const char* scenePath, const double planetCenter[3])
{
    if (!scenePath || !*scenePath || !planetCenter) return 0;
    auto cur = currentField();
    if (!cur || !cur->valid()) { HARUKA_LOGW("Rules", "formas del terreno de '%s': no hay campo de altura sobre el que ponerlas", scenePath); return 0; }
    std::vector<Haruka::World::Terrain::TerrainPad> list;
    std::vector<Haruka::World::Terrain::ReliefStroke> relief;   // las crestas, valles y cortados, debajo
    std::string err;
    const size_t n = Haruka::World::Terrain::padsFromSceneFile(scenePath, glm::dvec3(planetCenter[0], planetCenter[1], planetCenter[2]), list, &err,
                                                                      &relief, (double)cur->baseRadiusM);
    if (!err.empty()) HARUKA_LOGW("Rules", "formas del terreno: %s", err.c_str());
    Haruka::World::Terrain::TerrainPads pads;
    pads.setRadius((double)cur->baseRadiusM);
    const size_t nr = relief.size();
    if (!relief.empty()) pads.addRelief(std::move(relief));
    if (!list.empty()) pads.addGroup(std::move(list));
    auto f = std::make_shared<Haruka::Network::HeightField>(*cur);   // a new field: live zones keep theirs
    f->pads = pads.packed();
    {
        std::lock_guard<std::mutex> lk(g_fieldMx);
        g_field = std::move(f);
    }
    HARUKA_LOGI("Rules", "formas del terreno de '%s': %zu y %zu tramos de relieve sobre el campo de altura", scenePath, n, nr);
    return (int)(n + nr);
}

extern "C" HARUKA_RULES_API int haruka_rules_load_height_field(const char* path)
{
    if (!path || !*path) return 0;
    auto f = std::make_shared<Haruka::Network::HeightField>();
    if (!Haruka::Network::loadHeightField(path, *f) || !f->valid()) {
        HARUKA_LOGW("Rules", "no pude cargar el campo de altura '%s'", path);
        return 0;
    }
    HARUKA_LOGI("Rules", "campo de altura cargado de '%s': %dx%d, radio base %.0f m",
                path, f->w, f->h, (double)f->baseRadiusM);
    {
        std::lock_guard<std::mutex> lk(g_fieldMx);
        g_field = std::move(f);
    }
    return 1;
}

extern "C" HARUKA_RULES_API int haruka_rules_load_materials(const char* path)
{
    // La tabla y el bloque "ground" del MISMO fichero que carga el cliente. Todo o nada: con un error, no se instala.
    if (!path || !*path) return 0;
    std::ifstream in(path);
    if (!in) { HARUKA_LOGW("Rules", "tabla de materiales: no se puede abrir %s", path); return 0; }
    nlohmann::json j;
    try { in >> j; } catch (...) { HARUKA_LOGW("Rules", "tabla de materiales: %s no es JSON", path); return 0; }
    auto t = std::make_shared<Haruka::World::Materials::MaterialTable>();
    std::vector<std::string> errors;
    if (!t->load(j, errors) || !j.contains("ground")) {
        HARUKA_LOGW("Rules", "tabla de materiales: %s rechazada (%zu errores%s)", path, errors.size(),
                    j.contains("ground") ? "" : ", sin bloque ground");
        return 0;
    }
    const auto cfg = Haruka::World::Materials::GroundField::Config::fromJson(j["ground"], *t, errors);
    if (!errors.empty()) { HARUKA_LOGW("Rules", "tabla de materiales: bloque ground con %zu errores", errors.size()); return 0; }
    std::lock_guard<std::mutex> lk(g_matMx);
    g_materials = t; g_groundCfg = cfg;
    HARUKA_LOGI("Rules", "tabla de materiales: %zu materiales, huella %016llx", t->size(), (unsigned long long)t->fingerprint());
    return (int)t->size();
}
