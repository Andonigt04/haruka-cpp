/**
 * @file SceneBodies.h
 * @brief The PHYSICS of the scene's ordinary objects that declare it: a mesh COLLIDER, and a HINGE.
 *
 * Any scene object can carry them in `components` (a building, a door, a gate — the engine does not know which):
 *
 *   "collider": { "mesh": "models/house.lod1.glb" }
 *       A static triangle mesh (the file's meshes, in the object's axes, with its position, orientation and uniform
 *       scale). Only objects within `kCollisionRadiusM` of the player have it in the physics (the list is rebuilt
 *       every `kCollisionStepM` the player moves): a town of thousands of buildings costs the few near. The shape is
 *       built once per file (`PhysicsEngine::registerPropMesh`) and shared by every object using it. The file loads
 *       on a worker: until it is ready the object has no collision (never a stall).
 *
 *   "hinge": { "pivot": [x,y,z], "axis": [x,y,z], "limitsDeg": [lo, hi], "boxMin": [x,y,z], "boxMax": [x,y,z] }
 *       The object turns about an axis (object axes, unscaled): within `kHingeRadiusM` of the player it is a dynamic
 *       BOX (its `boxMin`..`boxMax`) hinged to an anchored frame at `pivot`, with its limits (a positive turn =
 *       counter-clockwise looking from the tip of `axis`); the physics moves the OBJECT itself (its position and
 *       orientation), so it is drawn where it is. Farther away it goes back to how it was placed (closed) and has
 *       no collision. An object with a hinge is never in the static collider list.
 *
 * Index: the objects carrying these are found once per change of the scene's object count (not every frame).
 */
#pragma once

#include "Haruka/World/SolidFootprints.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Haruka { namespace Physics { class PhysicsEngine; } }
namespace Haruka::Core::Scene { class SceneManager; struct SceneObject; }

namespace Haruka::World {

class SceneBodies {
public:
    static constexpr double kCollisionRadiusM = 400.0;
    static constexpr double kCollisionStepM   = 50.0;
    static constexpr double kHingeRadiusM     = 40.0;
    static constexpr double kHingeHysteresisM = 10.0;   ///< released this much farther (no flicker at the edge)
    static constexpr double kLeafDensity      = 600.0;  ///< kg/m³ of a hinged box (wood)

    struct Hinge {
        glm::dvec3 pivot{ 0.0 }, axis{ 0.0, 1.0, 0.0 };   ///< object axes, unscaled; axis unitary
        glm::dvec2 limitsDeg{ 0.0, 90.0 };
        glm::dvec3 boxMin{ -0.5 }, boxMax{ 0.5 };         ///< the box that turns, object axes, unscaled
    };
    struct Stats { size_t colliders = 0, collidersNear = 0, hinges = 0, hingesActive = 0; };

    /// Keeps the physics in step with the scene near `playerPos`. Cheap when nothing changes.
    void sync(Core::Scene::SceneManager* scene, Physics::PhysicsEngine* phys, const glm::dvec3& playerPos);
    void clear(Physics::PhysicsEngine* phys);
    const Stats& stats() const { return m_stats; }
    /// Where the colliders and the boxes of the physics (what the player builds) stand: nothing grows there.
    const SolidFootprints& footprints() const { return m_footprints; }

    /// The hinge of an object (`components.hinge`), or false.
    static bool hingeOf(const Core::Scene::SceneObject& o, Hinge& out);
    /// The object's orientation, as the renderer turns it (`getTransformMatrix`: the quaternion, or the Euler degrees).
    static glm::dquat rotationOf(const Core::Scene::SceneObject& o);
    /// The bodies of ONE hinge (anchored frame + dynamic box, not colliding with each other) and their rail, for the
    /// object at its current pose. Returns the rail (−1 if none).
    static int addHingeBodies(Physics::PhysicsEngine& phys, const Core::Scene::SceneObject& o, const Hinge& h,
                              const std::string& frameBody, const std::string& boxBody);
    /// Where the object is (its origin and orientation) with its box body at `boxPos`/`boxRot`.
    static void poseFromBox(const Hinge& h, double scale, const glm::dvec3& boxPos, const glm::dquat& boxRot,
                            glm::dvec3& pos, glm::dquat& rot) {
        rot = boxRot;
        pos = boxPos - boxRot * (0.5 * (h.boxMin + h.boxMax) * scale);
    }

private:
    struct Entry {
        std::weak_ptr<Core::Scene::SceneObject> obj;
        glm::dvec3 at{ 0.0 };        ///< where it was when indexed (the pivot for a hinge, the origin for a collider)
        double radius = 0.0;         ///< reach of its mesh from its origin (scaled), 0 if unknown
        std::string mesh;            ///< collider file (empty: none)
        int hinge = -1;              ///< index in m_hinges
    };
    void syncFootprints(Physics::PhysicsEngine* phys);
    SolidFootprints m_footprints;
    uint64_t m_staticsSeen = ~0ull;
    std::vector<Entry> m_entries;
    std::vector<Hinge> m_hinges;
    const Core::Scene::SceneManager* m_indexedScene = nullptr;
    size_t m_indexedCount = (size_t)-1;
    const Core::Scene::SceneObject* m_indexedLast = nullptr;   ///< the last object indexed (to tell an append)
    void reindex(Core::Scene::SceneManager& scene, Physics::PhysicsEngine* phys);
    /// Indexes the objects from `first` on (appended: the earlier entries keep their indices). True if a collider came.
    bool indexFrom(const Core::Scene::SceneManager& scene, size_t first);

    // Collision
    struct ShapeKey { std::string path; int shapeId; };
    static constexpr int kShapePending = -2;
    std::vector<ShapeKey> m_shapes;
    std::vector<std::string> m_shapesPending;
    glm::dvec3 m_lastCollisionAt{ 1e300 };
    bool m_collisionDirty = true;
    int shapeFor(const std::string& path, Physics::PhysicsEngine* phys);
    void rebuildCollision(Physics::PhysicsEngine* phys, const glm::dvec3& playerPos);

    // Hinges in the physics
    struct Active {
        size_t entry = 0;
        std::string frameBody, boxBody;
        int rail = -1;
        glm::dvec3 restPos{ 0.0 };
        glm::dquat restRot{ 1.0, 0.0, 0.0, 0.0 };
        bool restUseOrientation = false;
    };
    std::vector<Active> m_active;
    uint64_t m_bodySerial = 0;
    void syncHinges(Physics::PhysicsEngine* phys, const glm::dvec3& playerPos);
    void release(Physics::PhysicsEngine* phys, size_t i);
    void releaseAll(Physics::PhysicsEngine* phys);

    Stats m_stats;
};

} // namespace Haruka::World
