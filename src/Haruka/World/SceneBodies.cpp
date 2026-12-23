#include "Haruka/World/SceneBodies.h"
#include "Haruka/Core/Modules.h"   // HARUKA_MOD_PHYSICS

#include "Haruka/Core/Scene/SceneManager.h"
#include "Haruka/Core/ApplicationInternal.h"   // getModelIfReady
#include "Haruka/Renderer/Model.h"
#include "Haruka/Tools/Profiler.h"
#ifdef HARUKA_MOD_PHYSICS
#include "Haruka/Physics/PhysicsEngine.h"
#endif

#ifndef GLM_ENABLE_EXPERIMENTAL
#define GLM_ENABLE_EXPERIMENTAL
#endif
#include <glm/gtx/euler_angles.hpp>
#include <algorithm>
#include <cmath>

namespace Haruka::World {

namespace {
glm::dvec3 vec3Of(const nlohmann::json& j, const glm::dvec3& def) {
    if (!j.is_array() || j.size() < 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number()) return def;
    return glm::dvec3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
}
double scaleOf(const Core::Scene::SceneObject& o) {
    return std::max({ std::abs((double)o.scale.x), std::abs((double)o.scale.y), std::abs((double)o.scale.z) });
}
} // namespace

glm::dquat SceneBodies::rotationOf(const Core::Scene::SceneObject& o) {
    if (o.useOrientation) return o.orientation;
    return glm::quat_cast(glm::dmat3(glm::eulerAngleXYZ(glm::radians((double)o.rotation.x), glm::radians((double)o.rotation.y),
                                                        glm::radians((double)o.rotation.z))));
}

bool SceneBodies::hingeOf(const Core::Scene::SceneObject& o, Hinge& h) {
    if (!o.components.is_object()) return false;
    const auto it = o.components.find("hinge");
    if (it == o.components.end() || !it->is_object()) return false;
    const auto& j = *it;
    h = Hinge{};
    h.pivot = vec3Of(j.value("pivot", nlohmann::json()), glm::dvec3(0.0));
    h.axis = vec3Of(j.value("axis", nlohmann::json()), glm::dvec3(0.0, 1.0, 0.0));
    if (glm::length(h.axis) < 1e-9) h.axis = glm::dvec3(0.0, 1.0, 0.0);
    h.axis = glm::normalize(h.axis);
    const auto lim = j.value("limitsDeg", nlohmann::json());
    if (lim.is_array() && lim.size() >= 2 && lim[0].is_number() && lim[1].is_number()) h.limitsDeg = { lim[0].get<double>(), lim[1].get<double>() };
    h.boxMin = vec3Of(j.value("boxMin", nlohmann::json()), glm::dvec3(-0.5));
    h.boxMax = vec3Of(j.value("boxMax", nlohmann::json()), glm::dvec3(0.5));
    return true;
}

void SceneBodies::clear(Physics::PhysicsEngine* phys) {
    releaseAll(phys);
#ifdef HARUKA_MOD_PHYSICS
    if (phys) phys->clearPlacedMeshes();
#endif
    m_entries.clear();
    m_hinges.clear();
    m_footprints.clear();
    m_staticsSeen = ~0ull;
    m_indexedScene = nullptr;
    m_indexedCount = (size_t)-1;
    m_indexedLast = nullptr;
    m_collisionDirty = true;
    m_stats = Stats{};
}

void SceneBodies::reindex(Core::Scene::SceneManager& scene, Physics::PhysicsEngine* phys) {
    HARUKA_PROFILE("sceneBodies.index");
    releaseAll(phys);   // the entries' indices change
    m_entries.clear();
    m_hinges.clear();
    m_stats.colliders = m_stats.hinges = 0;
    indexFrom(scene, 0);
    m_collisionDirty = true;
}

bool SceneBodies::indexFrom(const Core::Scene::SceneManager& scene, size_t first) {
    const auto& all = scene.getAllObjects();
    bool collider = false;
    std::vector<SolidFootprints::Mesh> solids;
    for (size_t k = first; k < all.size(); ++k) {
        const auto& sp = all[k];
        if (!sp || !sp->components.is_object()) continue;
        const Core::Scene::SceneObject& o = *sp;
        Entry e;
        e.obj = sp;
        Hinge h;
        if (hingeOf(o, h)) {
            e.hinge = (int)m_hinges.size();
            m_hinges.push_back(h);
            e.at = o.position + rotationOf(o) * (h.pivot * scaleOf(o));
            ++m_stats.hinges;
        } else if (auto c = o.components.find("collider"); c != o.components.end() && c->is_object()) {
            e.mesh = c->value("mesh", std::string());
            if (e.mesh.empty()) continue;
            e.at = o.position;
            e.radius = (o.lodSettings ? o.lodSettings->radius : 0.0) * scaleOf(o);
            ++m_stats.colliders;
            solids.push_back({ e.mesh, o.position, glm::dmat3(glm::mat3_cast(rotationOf(o))), scaleOf(o) });
            collider = true;
        } else continue;
        m_entries.push_back(std::move(e));
    }
    m_indexedScene = &scene;
    m_indexedCount = all.size();
    m_indexedLast = all.empty() ? nullptr : all.back().get();
    if (first == 0 || !solids.empty()) m_footprints.setMeshes(std::move(solids), first != 0);
    return collider;
}

void SceneBodies::sync(Core::Scene::SceneManager* scene, Physics::PhysicsEngine* phys, const glm::dvec3& playerPos) {
    if (!scene) { if (!m_entries.empty()) clear(phys); return; }
    syncFootprints(phys);
    // 13-12: objects only APPENDED (a road's chunk coming near, a streamed prop) are indexed alone — the whole reindex
    // walked the capital's ~30 000 objects and tore down every hinge body each time one was added (the hitches when
    // flying over the streets). Anything else (removed, reordered, another scene) reindexes all of it.
    const auto& all = scene->getAllObjects();
    if (scene == m_indexedScene && all.size() > m_indexedCount && m_indexedCount != (size_t)-1 &&
        (m_indexedCount == 0 ? m_indexedLast == nullptr : all[m_indexedCount - 1].get() == m_indexedLast)) {
        HARUKA_PROFILE("sceneBodies.append");
        if (indexFrom(*scene, m_indexedCount)) m_collisionDirty = true;
    } else if (scene != m_indexedScene || all.size() != m_indexedCount) reindex(*scene, phys);
    if (m_entries.empty()) return;
    for (const std::string& p : m_shapesPending)   // looks only (never starts a load); budgeted upload
        if (Core::AppInternal::getModelIfReady(p, false)) { m_collisionDirty = true; break; }
    if (m_collisionDirty || glm::length(playerPos - m_lastCollisionAt) > kCollisionStepM) rebuildCollision(phys, playerPos);
    syncHinges(phys, playerPos);
}

// What the player builds is in the physics as boxes (`placedOBBs`), with no scene component: read when the statics change.
void SceneBodies::syncFootprints(Physics::PhysicsEngine* phys) {
#ifdef HARUKA_MOD_PHYSICS
    if (phys && phys->staticsVersion() != m_staticsSeen) {
        m_staticsSeen = phys->staticsVersion();
        std::vector<SolidFootprints::Box> boxes;
        boxes.reserve(phys->getPlacedOBBs().size());
        for (const Physics::StaticOBB& b : phys->getPlacedOBBs()) boxes.push_back({ b.center, b.halfExtents, b.rot });
        m_footprints.setBoxes(std::move(boxes));
    }
#else
    (void)phys;
#endif
    m_footprints.update();
}

// ── COLLISION ─────────────────────────────────────────────────────────────────────────────────────────────────
int SceneBodies::shapeFor(const std::string& path, Physics::PhysicsEngine* phys) {
    for (const ShapeKey& k : m_shapes) if (k.path == path) return k.shapeId;
    int id = -1;
#ifdef HARUKA_MOD_PHYSICS
    if (phys) {
        // ⚠️ NOT getOrLoadModelCached: loading here stalls the frame (74 ms at the capital, 12-12). It loads on a
        // worker; until then the object has no collision and the rebuild repeats when it is ready.
        Renderer::Model* m = Core::AppInternal::getModelIfReady(path);
        if (!m) {
            if (std::find(m_shapesPending.begin(), m_shapesPending.end(), path) == m_shapesPending.end()) m_shapesPending.push_back(path);
            return kShapePending;
        }
        m_shapesPending.erase(std::remove(m_shapesPending.begin(), m_shapesPending.end(), path), m_shapesPending.end());
        std::vector<float> v; std::vector<uint32_t> idx;
        for (const Renderer::Mesh& mesh : m->getMeshes()) {
            const uint32_t base = (uint32_t)(v.size() / 3);
            for (const Renderer::Vertex& vx : mesh.vertex) { v.push_back(vx.Position.x); v.push_back(vx.Position.y); v.push_back(vx.Position.z); }
            for (unsigned int i : mesh.index) idx.push_back(base + i);
        }
        if (!idx.empty()) id = phys->registerPropMesh(v.data(), v.size() / 3, idx.data(), idx.size());
    }
#else
    (void)phys;
#endif
    m_shapes.push_back({ path, id });
    return id;
}

void SceneBodies::rebuildCollision(Physics::PhysicsEngine* phys, const glm::dvec3& playerPos) {
#ifdef HARUKA_MOD_PHYSICS
    if (!phys) return;
    HARUKA_PROFILE("sceneBodies.collision");
    m_lastCollisionAt = playerPos;
    m_collisionDirty = false;
    std::vector<Physics::StaticMeshInstance> list;
    for (const Entry& e : m_entries) {
        if (e.mesh.empty()) continue;
        const glm::dvec3 d = e.at - playerPos;
        const double reach = kCollisionRadiusM + e.radius;
        if (glm::dot(d, d) > reach * reach) continue;
        const auto o = e.obj.lock();
        if (!o) continue;
        const int sid = shapeFor(e.mesh, phys);
        if (sid >= 0) list.push_back({ sid, o->position, glm::dmat3(glm::mat3_cast(rotationOf(*o))), scaleOf(*o) });
    }
    m_stats.collidersNear = list.size();
    phys->setPlacedMeshes(std::move(list));
#else
    (void)phys; (void)playerPos;
#endif
}

// ── HINGES ────────────────────────────────────────────────────────────────────────────────────────────────────
int SceneBodies::addHingeBodies(Physics::PhysicsEngine& phys, const Core::Scene::SceneObject& o, const Hinge& h,
                                const std::string& frameBody, const std::string& boxBody) {
#ifdef HARUKA_MOD_PHYSICS
    const glm::dquat q = rotationOf(o);
    const double s = scaleOf(o);
    const glm::dvec3 pivotW = o.position + q * (h.pivot * s);
    const glm::dvec3 half = 0.5 * glm::abs(h.boxMax - h.boxMin) * s;
    auto frame = std::make_shared<Physics::RigidBody>();
    frame->name = frameBody;
    frame->position = pivotW;
    frame->orientation = q;
    frame->shape = Physics::RigidBody::Shape::Box;
    frame->halfExtents = glm::dvec3(0.02);
    frame->radius = 0.05;
    frame->mass = 1.0;
    frame->anchored = true;
    auto box = std::make_shared<Physics::RigidBody>();
    box->name = boxBody;
    box->position = o.position + q * (0.5 * (h.boxMin + h.boxMax) * s);
    box->orientation = q;
    box->shape = Physics::RigidBody::Shape::Box;
    // 1 cm less per side: closed, it fills its opening and must not rub what holds it.
    box->halfExtents = glm::max(half - glm::dvec3(0.01), glm::dvec3(0.005));
    box->radius = glm::length(half);
    box->mass = std::max(1.0, kLeafDensity * 8.0 * half.x * half.y * half.z);
    phys.addBody(frame);
    phys.addBody(box);
    phys.setNoCollidePairs({ frameBody, boxBody }, { { 0, 1 } });
    Physics::PhysicsEngine::RailSpec rs;
    rs.dof = Physics::PhysicsEngine::RailSpec::Dof::Hinge;
    rs.anchor = pivotW;
    rs.axis = glm::normalize(q * h.axis);
    rs.limits = h.limitsDeg;
    return phys.addRail(frameBody, boxBody, rs);
#else
    (void)phys; (void)o; (void)h; (void)frameBody; (void)boxBody;
    return -1;
#endif
}

void SceneBodies::release(Physics::PhysicsEngine* phys, size_t i) {
    Active& a = m_active[i];
#ifdef HARUKA_MOD_PHYSICS
    if (phys) {
        if (a.rail >= 0) phys->removeRail(a.rail);
        phys->removeBody(a.boxBody);
        phys->removeBody(a.frameBody);
    }
#else
    (void)phys;
#endif
    if (a.entry < m_entries.size())   // back to how it was placed
        if (auto o = m_entries[a.entry].obj.lock()) {
            o->position = a.restPos;
            o->orientation = a.restRot;
            o->useOrientation = a.restUseOrientation;
        }
    m_active[i] = m_active.back();
    m_active.pop_back();
}

void SceneBodies::releaseAll(Physics::PhysicsEngine* phys) {
    while (!m_active.empty()) release(phys, m_active.size() - 1);
}

void SceneBodies::syncHinges(Physics::PhysicsEngine* phys, const glm::dvec3& playerPos) {
#ifdef HARUKA_MOD_PHYSICS
    if (!phys || m_hinges.empty()) return;
    HARUKA_PROFILE("sceneBodies.hinges");
    const double on = kHingeRadiusM, off = kHingeRadiusM + kHingeHysteresisM;
    for (size_t i = m_active.size(); i-- > 0;) {   // release the far ones
        const glm::dvec3 d = m_entries[m_active[i].entry].at - playerPos;
        if (glm::dot(d, d) > off * off) release(phys, i);
    }
    std::vector<char> active(m_entries.size(), 0);
    for (const Active& a : m_active) active[a.entry] = 1;
    for (size_t ei = 0; ei < m_entries.size(); ++ei) {   // take the near ones
        const Entry& e = m_entries[ei];
        if (e.hinge < 0 || active[ei]) continue;
        const glm::dvec3 d = e.at - playerPos;
        if (glm::dot(d, d) > on * on) continue;
        const auto o = e.obj.lock();
        if (!o) continue;
        Active a;
        a.entry = ei;
        const std::string tag = "hinge:" + std::to_string(++m_bodySerial);
        a.frameBody = tag + ":frame";
        a.boxBody = tag + ":box";
        a.restPos = o->position;
        a.restRot = o->orientation;
        a.restUseOrientation = o->useOrientation;
        a.rail = addHingeBodies(*phys, *o, m_hinges[(size_t)e.hinge], a.frameBody, a.boxBody);
        m_active.push_back(a);
    }
    for (const Active& a : m_active) {   // the object where its box is
        const Entry& e = m_entries[a.entry];
        const auto o = e.obj.lock();
        const auto b = phys->getBody(a.boxBody);
        if (!o || !b) continue;
        poseFromBox(m_hinges[(size_t)e.hinge], scaleOf(*o), b->position, glm::dquat(b->orientation), o->position, o->orientation);
        o->useOrientation = true;
    }
    m_stats.hingesActive = m_active.size();
#else
    (void)phys; (void)playerPos;
#endif
}

} // namespace Haruka::World
