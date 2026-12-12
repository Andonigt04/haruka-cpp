/**
 * @file SettlementSystem.h
 * @brief Los ASENTAMIENTOS de la escena (`"settlements"` en el .scene): carga, suelo, dibujo y colisión.
 *
 * Lo que hace cada parte, y por dónde pasa:
 *   · CARGA (`sync`, cuando el planeta ya tiene su bake): `loadSettlement` + `layoutSettlement`; las
 *     plataformas van a `TerrestrialPlanet::terrainPads()` (un grupo por asentamiento) — el render y la
 *     física allanan desde el mismo buffer.
 *   · DIBUJO (`collect`): por pieza, EL recorte de la vista (`World::ViewCull`: frustum, horizonte, Hi-Z,
 *     subpíxel) y el LOD por PÍXELES de su esfera; salen lotes por (modelo, LOD) que el pase instanciado
 *     de la escena dibuja con el material de cada malla (`ScenePass::ModelBatch`). Los hijos de una pieza
 *     subpíxel caen solos: miden menos que ella.
 *   · COLISIÓN (`sync`): la malla del LOD de colisión de las piezas a menos de `kCollisionRadiusM` del
 *     jugador (forma compartida por modelo, `registerPropMesh`), en la lista propia de lo construido
 *     (`PhysicsEngine::setPlacedMeshes`); se rehace al moverse `kCollisionStepM`.
 *
 * Las posiciones se guardan RELATIVAS AL CENTRO DEL PLANETA (el planeta se traslada; el terreno no gira
 * respecto al mundo).
 */
#pragma once

#include "Haruka/World/Settlement/SettlementLayout.h"
#include "Haruka/World/ViewCull.h"
#include "Haruka/Renderer/ScenePass.h"

#include <string>
#include <unordered_map>
#include <glm/gtc/quaternion.hpp>
#include <vector>

namespace Haruka { namespace Physics { class PhysicsEngine; } }
namespace Haruka::World::Planet { class PlanetarySystem; }

namespace Haruka::World::Settlement {

class SettlementSystem {
public:
    static constexpr double kCollisionRadiusM = 400.0;
    static constexpr double kCollisionStepM   = 50.0;
    /// Las ARTICULACIONES (puertas) tienen cuerpo y junta a menos de esto del jugador; más lejos, la pieza está
    /// en su postura de montaje (cerrada) y no choca. `kJointHysteresisM` más para soltarlas (sin parpadeo en el borde).
    static constexpr double kJointRadiusM     = 40.0;
    static constexpr double kJointHysteresisM = 10.0;
    static constexpr double kLeafDensity      = 600.0;   ///< kg/m³ (madera)
    /// LOD por tamaño en pantalla del diámetro de la pieza: ≥ kLod0Px el más fino, ≥ kLod1Px el medio.
    static constexpr double kLod0Px = 500.0;
    static constexpr double kLod1Px = 120.0;

    struct Stats {
        size_t settlements = 0, pieces = 0, pads = 0, plinths = 0;
        size_t drawn = 0, byLod[3] = { 0, 0, 0 }, colliders = 0, joints = 0, jointsActive = 0;
    };

    /// Pone los asentamientos de `dirs` (rutas a carpetas con `settlement.json`) y quita los que ya no
    /// están; renueva la colisión cercana a `playerPos`. Barato si nada cambia.
    void sync(const std::vector<std::string>& dirs, Planet::PlanetarySystem* planets,
              Physics::PhysicsEngine* phys, const glm::dvec3& playerPos);
    /// Los lotes del frame. `camPos` = la posición absoluta de la cámara (las instancias salen relativas a ella).
    void collect(const ViewCull& view, const glm::dvec3& camPos, Planet::PlanetarySystem* planets,
                 std::vector<Renderer::ScenePass::ModelBatch>& out);
    void clear(Planet::PlanetarySystem* planets, Physics::PhysicsEngine* phys);
    const Stats& stats() const { return m_stats; }
    /// Una articulación activa (para los tests y el diagnóstico): el nombre de sus cuerpos y su raíl.
    struct ActiveJoint {
        size_t entry = 0, joint = 0;
        std::string frameBody, leafBody;
        int rail = -1;
    };
    const std::vector<ActiveJoint>& activeJoints() const { return m_active; }
    size_t entryCount() const { return m_entries.size(); }
    /// Los cuerpos de UNA articulación (marco anclado + hoja dinámica, sin chocar entre sí) y su bisagra, en el
    /// mundo de `phys` con el planeta en `planetCenter`. Devuelve el raíl (−1 si no se pudo). Lo usa `sync`.
    static int addJointBodies(Physics::PhysicsEngine& phys, const JointPlaced& j, const Placed& piece,
                              const glm::dvec3& planetCenter, const std::string& frameBody, const std::string& leafBody);
    /// Dónde dibujar la pieza articulada (su 0 relativo al planeta y su giro) con su hoja en `leafPos`/`leafRot`.
    static void jointPose(const JointPlaced& j, const glm::dvec3& planetCenter, const glm::dvec3& leafPos,
                          const glm::dquat& leafRot, glm::dvec3& origin, glm::dquat& rot) {
        rot = leafRot;
        origin = leafPos - planetCenter - leafRot * j.boxCenter;
    }
    const Layout& layoutOf(size_t entry) const { return m_entries[entry].layout; }

private:
    struct Entry {
        std::string dir;
        Data data;
        Layout layout;
        int padGroup = -1;
    };
    std::vector<Entry> m_entries;
    std::vector<std::string> m_wanted;      ///< lo último pedido (para no recargar)
    std::vector<std::string> m_failed;      ///< lo que no cargó (para no reintentar cada frame)
    // Colisión
    struct ShapeKey { std::string path; int shapeId; };
    std::vector<ShapeKey> m_shapes;         ///< forma por fichero de malla de colisión
    std::vector<std::string> m_shapesPending; ///< collision meshes still loading (rebuild when one is ready)
    std::vector<std::vector<int>> m_plinthShapes;   ///< por entrada, por zócalo (−1 = sin registrar)
    glm::dvec3 m_lastCollisionAt{ 1e300 };
    bool m_collisionDirty = true;
    Stats m_stats;
    // Articulaciones activas, y la pose que les da la física (de la pieza: su 0 y su giro, rel. al planeta).
    std::vector<ActiveJoint> m_active;
    struct Pose { glm::dvec3 origin; glm::dquat rot; };
    std::unordered_map<uint64_t, Pose> m_jointPose;   ///< clave: entrada << 32 | pieza
    glm::dvec3 m_jointPlanetAt{ 1e300 };              ///< el centro del planeta con que se crearon los cuerpos
    void syncJoints(Physics::PhysicsEngine* phys, const glm::dvec3& planetCenter, const glm::dvec3& playerPos);
    void removeJoint(Physics::PhysicsEngine* phys, size_t i);
    void removeAllJoints(Physics::PhysicsEngine* phys);

    /// Shape id, -1 = none, kShapePending = its model is still loading on a worker.
    static constexpr int kShapePending = -2;
    int shapeFor(const std::string& path, Physics::PhysicsEngine* phys);
    void rebuildCollision(Planet::PlanetarySystem* planets, Physics::PhysicsEngine* phys, const glm::dvec3& playerPos);
};

} // namespace Haruka::World::Settlement
