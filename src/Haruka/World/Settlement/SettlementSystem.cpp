#include "Haruka/World/Settlement/SettlementSystem.h"
#include "Haruka/Core/Modules.h"   // HARUKA_MOD_PHYSICS

#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/World/Planet/Planet.h"
#include "Haruka/Core/ApplicationInternal.h"   // getOrLoadModelCached
#include "Haruka/Renderer/Model.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/Tools/Profiler.h"
#include "Haruka/Tools/ObjectTypes.h"
#ifdef HARUKA_MOD_PHYSICS
#include "Haruka/Physics/PhysicsEngine.h"
#endif

#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <array>
#include <unordered_map>

namespace Haruka::World::Settlement {

namespace {
// El color de la piedra del zócalo (los cimientos donde no se allana).
const glm::vec3 kPlinthTint(0.62f, 0.60f, 0.55f);
}

void SettlementSystem::clear(Planet::PlanetarySystem* planets, Physics::PhysicsEngine* phys) {
    removeAllJoints(phys);
    Planet::TerrestrialPlanet* tp = planets ? planets->activeTerrestrialMut() : nullptr;
    for (Entry& e : m_entries)
        if (tp && e.padGroup >= 0) tp->terrainPads().removeGroup(e.padGroup);
    m_entries.clear();
    m_plinthShapes.clear();
    m_wanted.clear();
    m_failed.clear();
#ifdef HARUKA_MOD_PHYSICS
    if (phys) phys->clearPlacedMeshes();
#else
    (void)phys;
#endif
    m_stats = Stats{};
    m_collisionDirty = true;
}

void SettlementSystem::sync(const std::vector<std::string>& dirs, Planet::PlanetarySystem* planets,
                            Physics::PhysicsEngine* phys, const glm::dvec3& playerPos) {
    Planet::TerrestrialPlanet* tp = planets ? planets->activeTerrestrialMut() : nullptr;
    if (dirs != m_wanted) {
        if (!tp || !tp->heightBakeReady()) return;   // sin bake, el suelo bajo la huella no es el de verdad
        HARUKA_PROFILE("settlements.load");
        removeAllJoints(phys);   // los índices de las entradas cambian
        // Quitar lo que ya no se pide.
        for (size_t i = 0; i < m_entries.size();) {
            if (std::find(dirs.begin(), dirs.end(), m_entries[i].dir) == dirs.end()) {
                if (m_entries[i].padGroup >= 0) tp->terrainPads().removeGroup(m_entries[i].padGroup);
                m_entries.erase(m_entries.begin() + (long)i);
                m_plinthShapes.erase(m_plinthShapes.begin() + (long)i);
            } else ++i;
        }
        // Poner lo nuevo.
        for (const std::string& dir : dirs) {
            if (std::any_of(m_entries.begin(), m_entries.end(), [&](const Entry& e) { return e.dir == dir; })) continue;
            if (std::find(m_failed.begin(), m_failed.end(), dir) != m_failed.end()) continue;
            const auto t0 = std::chrono::steady_clock::now();
            Entry e; e.dir = dir;
            std::string err;
            if (!loadSettlement(dir, e.data, err)) {
                HARUKA_LOGE("Settlement", "'%s': %s", dir.c_str(), err.c_str());
                m_failed.push_back(dir);
                continue;
            }
            const double R = (double)(float)tp->radius();   // el radio con que se evalúan las plataformas
            if (e.data.radiusM > 0.0 && std::abs(e.data.radiusM - tp->radius()) > 1.0)
                HARUKA_LOGW("Settlement", "'%s' se georreferencio con R=%.0f m y el planeta mide %.0f m: "
                            "las distancias del plano se conservan, las coordenadas no", dir.c_str(),
                            e.data.radiusM, tp->radius());
            e.layout = layoutSettlement(e.data, R, [&](const glm::dvec3& d) { return tp->sampleHeight(d); });
            if (!e.layout.pads.empty()) e.padGroup = tp->terrainPads().addGroup(e.layout.pads);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            HARUKA_LOGI("Settlement", "'%s' (%s): %zu modelos, %zu piezas · terraza %d casillas · %d allanados, %d sobre cimiento · %.1f ms",
                        e.data.name.c_str(), dir.c_str(), e.data.models.size(), e.layout.placed.size(),
                        e.layout.terraceCells, e.layout.flattened, e.layout.founded, ms);
            m_plinthShapes.emplace_back(e.layout.plinths.size(), -1);
            m_entries.push_back(std::move(e));
        }
        m_wanted = dirs;
        m_collisionDirty = true;
        m_stats.settlements = m_entries.size();
        m_stats.pieces = m_stats.pads = m_stats.plinths = 0;
        for (const Entry& e : m_entries) {
            m_stats.pieces += e.layout.placed.size();
            m_stats.pads += e.layout.pads.size();
            m_stats.plinths += e.layout.plinths.size();
        }
    }
    if (m_entries.empty()) return;
    for (const std::string& p : m_shapesPending)   // looks only (never starts a load); budgeted upload
        if (Core::AppInternal::getModelIfReady(p, false)) { m_collisionDirty = true; break; }
    if (m_collisionDirty || glm::length(playerPos - m_lastCollisionAt) > kCollisionStepM)
        rebuildCollision(planets, phys, playerPos);
    glm::dvec3 pc; double pr = 0.0;
    if (planets && planets->getActivePlanet(pc, pr)) syncJoints(phys, pc, playerPos);
}

// ── ARTICULACIONES ─────────────────────────────────────────────────────────────────────────────────────
// Cada una: el MARCO (un cuerpo anclado, cinemático, en el eje) y la HOJA (dinámica, su caja), unidos por una
// bisagra con sus topes (`PhysicsEngine::addRail`, Dof::Hinge). La hoja no choca con su marco. Al alejarse el
// jugador se quitan: la pieza vuelve a su postura de montaje (cerrada).
void SettlementSystem::removeJoint(Physics::PhysicsEngine* phys, size_t i) {
    ActiveJoint& a = m_active[i];
#ifdef HARUKA_MOD_PHYSICS
    if (phys) {
        if (a.rail >= 0) phys->removeRail(a.rail);
        phys->removeBody(a.leafBody);
        phys->removeBody(a.frameBody);
    }
#else
    (void)phys;
#endif
    if (a.entry < m_entries.size() && a.joint < m_entries[a.entry].layout.joints.size())
        m_jointPose.erase(((uint64_t)a.entry << 32) | (uint64_t)m_entries[a.entry].layout.joints[a.joint].piece);
    m_active[i] = m_active.back();
    m_active.pop_back();
}

void SettlementSystem::removeAllJoints(Physics::PhysicsEngine* phys) {
    while (!m_active.empty()) removeJoint(phys, m_active.size() - 1);
    m_jointPose.clear();
}

int SettlementSystem::addJointBodies(Physics::PhysicsEngine& phys, const JointPlaced& j, const Placed& q,
                                     const glm::dvec3& pc, const std::string& frameBody, const std::string& leafBody) {
#ifdef HARUKA_MOD_PHYSICS
    const glm::dvec3 pivotW = pc + j.pivot;
    auto frame = std::make_shared<Physics::RigidBody>();
    frame->name = frameBody;
    frame->position = pivotW;
    frame->orientation = glm::quat_cast(q.rot);
    frame->shape = Physics::RigidBody::Shape::Box;
    frame->halfExtents = glm::dvec3(0.02);
    frame->radius = 0.05;
    frame->mass = 1.0;
    frame->anchored = true;
    auto leaf = std::make_shared<Physics::RigidBody>();
    leaf->name = leafBody;
    leaf->position = pc + q.origin + q.rot * j.boxCenter;
    leaf->orientation = glm::quat_cast(q.rot);
    leaf->shape = Physics::RigidBody::Shape::Box;
    // 1 cm menos por lado: cerrada llena el hueco del muro y no debe rozar sus jambas.
    leaf->halfExtents = glm::max(j.boxHalf - glm::dvec3(0.01), glm::dvec3(0.005));
    leaf->radius = glm::length(j.boxHalf);
    leaf->mass = std::max(1.0, kLeafDensity * 8.0 * j.boxHalf.x * j.boxHalf.y * j.boxHalf.z);
    phys.addBody(frame);
    phys.addBody(leaf);
    phys.setNoCollidePairs({ frameBody, leafBody }, { { 0, 1 } });
    Physics::PhysicsEngine::RailSpec rs;
    rs.dof = Physics::PhysicsEngine::RailSpec::Dof::Hinge;
    rs.anchor = pivotW;
    rs.axis = j.axis;
    rs.limits = j.limitsDeg;
    return phys.addRail(frameBody, leafBody, rs);
#else
    (void)phys; (void)j; (void)q; (void)pc; (void)frameBody; (void)leafBody;
    return -1;
#endif
}

void SettlementSystem::syncJoints(Physics::PhysicsEngine* phys, const glm::dvec3& pc, const glm::dvec3& playerPos) {
#ifdef HARUKA_MOD_PHYSICS
    if (!phys) return;
    HARUKA_PROFILE("settlements.joints");
    // El planeta se trasladó: los marcos anclados quedarían donde estaban. Se rehacen (barato: decenas).
    if (glm::length(pc - m_jointPlanetAt) > 0.01) { removeAllJoints(phys); m_jointPlanetAt = pc; }
    const double on = kJointRadiusM, off = kJointRadiusM + kJointHysteresisM;
    for (size_t i = m_active.size(); i-- > 0;) {   // soltar las lejanas
        const JointPlaced& j = m_entries[m_active[i].entry].layout.joints[m_active[i].joint];
        if (glm::length(pc + j.pivot - playerPos) > off) removeJoint(phys, i);
    }
    m_stats.joints = 0;
    std::unordered_map<uint64_t, char> active;
    for (const ActiveJoint& a : m_active) active[((uint64_t)a.entry << 32) | a.joint] = 1;
    for (size_t ei = 0; ei < m_entries.size(); ++ei) {   // activar las cercanas
        const Layout& L = m_entries[ei].layout;
        m_stats.joints += L.joints.size();
        for (size_t ji = 0; ji < L.joints.size(); ++ji) {
            const JointPlaced& j = L.joints[ji];
            const glm::dvec3 pivotW = pc + j.pivot;
            if (glm::dot(pivotW - playerPos, pivotW - playerPos) > on * on) continue;
            if (active.count(((uint64_t)ei << 32) | ji)) continue;
            const Placed& q = L.placed[j.piece];
            ActiveJoint a;
            a.entry = ei; a.joint = ji;
            a.frameBody = "settle:" + std::to_string(ei) + ":" + std::to_string(ji) + ":frame";
            a.leafBody = "settle:" + std::to_string(ei) + ":" + std::to_string(ji) + ":leaf";
            a.rail = addJointBodies(*phys, j, q, pc, a.frameBody, a.leafBody);
            m_active.push_back(a);
        }
    }
    for (const ActiveJoint& a : m_active) {   // la pose de cada hoja, para dibujarla donde está
        const JointPlaced& j = m_entries[a.entry].layout.joints[a.joint];
        if (auto b = phys->getBody(a.leafBody)) {
            Pose& p = m_jointPose[((uint64_t)a.entry << 32) | (uint64_t)j.piece];
            jointPose(j, pc, b->position, b->orientation, p.origin, p.rot);
        }
    }
    m_stats.jointsActive = m_active.size();
#else
    (void)phys; (void)pc; (void)playerPos;
#endif
}

int SettlementSystem::shapeFor(const std::string& path, Physics::PhysicsEngine* phys) {
    for (const ShapeKey& k : m_shapes) if (k.path == path) return k.shapeId;
    int id = -1;
#ifdef HARUKA_MOD_PHYSICS
    if (phys) {
        // ⚠️ NOT getOrLoadModelCached: loading it here stalled the frame (74 ms at the capital, 12-12).
        // The model loads on a worker; until then the placement has no collision and the rebuild repeats.
        Renderer::Model* m = Core::AppInternal::getModelIfReady(path);
        if (!m) {
            if (std::find(m_shapesPending.begin(), m_shapesPending.end(), path) == m_shapesPending.end())
                m_shapesPending.push_back(path);
            return kShapePending;
        }
        m_shapesPending.erase(std::remove(m_shapesPending.begin(), m_shapesPending.end(), path), m_shapesPending.end());
        {
            std::vector<float> v; std::vector<uint32_t> idx;
            for (const Renderer::Mesh& mesh : m->getMeshes()) {
                const uint32_t base = (uint32_t)(v.size() / 3);
                for (const Renderer::Vertex& vx : mesh.vertex) { v.push_back(vx.Position.x); v.push_back(vx.Position.y); v.push_back(vx.Position.z); }
                for (unsigned int i : mesh.index) idx.push_back(base + i);
            }
            if (!idx.empty()) id = phys->registerPropMesh(v.data(), v.size() / 3, idx.data(), idx.size());
        }
    }
#else
    (void)phys;
#endif
    m_shapes.push_back({ path, id });
    return id;
}

void SettlementSystem::rebuildCollision(Planet::PlanetarySystem* planets, Physics::PhysicsEngine* phys,
                                        const glm::dvec3& playerPos) {
#ifdef HARUKA_MOD_PHYSICS
    glm::dvec3 pc; double pr = 0.0;
    if (!phys || !planets || !planets->getActivePlanet(pc, pr)) return;
    HARUKA_PROFILE("settlements.collision");
    m_lastCollisionAt = playerPos;
    m_collisionDirty = false;
    std::vector<Physics::StaticMeshInstance> list;
    const double r2 = kCollisionRadiusM * kCollisionRadiusM;
    for (size_t ei = 0; ei < m_entries.size(); ++ei) {
        const Entry& e = m_entries[ei];
        for (const Placed& q : e.layout.placed) {
            if (q.site || q.joint >= 0) continue;   // las articuladas son cuerpos propios (syncJoints)
            const glm::dvec3 w = pc + q.origin;
            const glm::dvec3 dd = w - playerPos;
            if (glm::dot(dd, dd) > (kCollisionRadiusM + q.radiusM) * (kCollisionRadiusM + q.radiusM)) continue;
            const ModelDef& m = e.data.models[(size_t)q.model];
            if (m.collisionLod < 0) continue;
            const int sid = shapeFor(m.lodFiles[(size_t)m.collisionLod], phys);
            if (sid >= 0) list.push_back({ sid, w, q.rot, q.scale });
        }
        for (size_t k = 0; k < e.layout.plinths.size(); ++k) {
            const Plinth& pl = e.layout.plinths[k];
            const glm::dvec3 w = pc + pl.center;
            if (glm::dot(w - playerPos, w - playerPos) > r2 + glm::dot(pl.half, pl.half) * 4.0) continue;
            int& sid = m_plinthShapes[ei][k];
            if (sid < 0) {   // una caja con sus medidas (la escala de la instancia es uniforme)
                const glm::dvec3 h = pl.half;
                std::vector<float> v;
                for (int c = 0; c < 8; ++c) {
                    v.push_back((float)((c & 1) ? h.x : -h.x)); v.push_back((float)((c & 2) ? h.y : -h.y));
                    v.push_back((float)((c & 4) ? h.z : -h.z));
                }
                static const uint32_t idx[36] = { 0,2,1, 1,2,3,  4,5,6, 5,7,6,  0,1,4, 1,5,4,
                                                  2,6,3, 3,6,7,  0,4,2, 2,4,6,  1,3,5, 3,7,5 };
                sid = phys->registerPropMesh(v.data(), 8, idx, 36);
            }
            if (sid >= 0) list.push_back({ sid, w, pl.rot, 1.0 });
        }
    }
    m_stats.colliders = list.size();
    phys->setPlacedMeshes(std::move(list));
#else
    (void)planets; (void)phys; (void)playerPos;
#endif
}

void SettlementSystem::collect(const ViewCull& view, const glm::dvec3& camPos, Planet::PlanetarySystem* planets,
                               std::vector<Renderer::ScenePass::ModelBatch>& out) {
    m_stats.drawn = 0; m_stats.byLod[0] = m_stats.byLod[1] = m_stats.byLod[2] = 0;
    if (m_entries.empty()) return;
    glm::dvec3 pc; double pr = 0.0;
    if (!planets || !planets->getActivePlanet(pc, pr)) return;
    HARUKA_PROFILE("settlements.collect");
    const double occluderR = pr - 11000.0;   // como el pase de escena: lo más hondo que puede haber
    // Un lote por fichero de modelo (LOD incluido): índice para no buscar por cadena en cada pieza.
    std::unordered_map<std::string, size_t> slot;
    auto batchFor = [&](const std::string& path) -> std::vector<Renderer::InstanceDataFloat>& {
        auto it = slot.find(path);
        if (it == slot.end()) {
            it = slot.emplace(path, out.size()).first;
            out.push_back({ path, -1, {} });
        }
        return out[it->second].instances;
    };
    // The level to draw: the one wanted if it is loaded, else the nearest loaded one (coarser first) — never a stall.
    // The wanted one is asked for (loaded on a worker, Model::loadCpu); per model and level once per frame.
    std::vector<std::vector<std::array<int8_t, 3>>> pick(m_entries.size());
    auto readyLod = [&](size_t ei, size_t model, size_t want, const std::vector<std::string>& files) -> int {
        auto& pe = pick[ei];
        if (pe.empty()) pe.assign(m_entries[ei].data.models.size(), { -2, -2, -2 });
        int8_t& c = pe[model][std::min<size_t>(want, 2)];
        if (c != -2) return c;
        c = -1;
        if (Core::AppInternal::getModelIfReady(files[want])) return c = (int8_t)want;
        for (size_t k = want + 1; k < files.size(); ++k) if (Core::AppInternal::getModelIfReady(files[k], false)) return c = (int8_t)k;
        for (size_t k = want; k-- > 0;) if (Core::AppInternal::getModelIfReady(files[k], false)) return c = (int8_t)k;
        return c;
    };
    for (size_t ei = 0; ei < m_entries.size(); ++ei) {
        const Entry& e = m_entries[ei];
        for (size_t pi = 0; pi < e.layout.placed.size(); ++pi) {
            const Placed& q = e.layout.placed[pi];
            if (q.site) continue;
            const ModelDef& m = e.data.models[(size_t)q.model];
            if (m.lodFiles.empty()) continue;
            // Una pieza articulada con cuerpo: donde la tiene la física.
            const Pose* pose = nullptr;
            if (q.joint >= 0 && !m_jointPose.empty()) {
                auto it = m_jointPose.find(((uint64_t)ei << 32) | (uint64_t)pi);
                if (it != m_jointPose.end()) pose = &it->second;
            }
            const glm::dvec3 w = pc + (pose ? pose->origin : q.origin);
            const double r = std::max(q.radiusM, 0.5);
            const double dist = glm::length(w - camPos);
            const double px = view.px(2.0 * r, dist);
            if (px < Renderer::ScenePass::kMinPx) continue;
            if (view.sphereOutsideFrustum(w, r)) continue;
            if (view.sphereBelowHorizon(w, r, pc, occluderR)) continue;
            if (view.sphereOccluded(w, r)) continue;
            const size_t nl = m.lodFiles.size();
            const size_t want = std::min(nl - 1, (size_t)(px >= kLod0Px ? 0 : px >= kLod1Px ? 1 : 2));
            const int lodPick = readyLod(ei, (size_t)q.model, want, m.lodFiles);
            if (lodPick < 0) continue;   // no level of it loaded yet (the one wanted is on its way)
            const size_t lod = (size_t)lodPick;
            const glm::quat rq = pose ? glm::quat(pose->rot) : glm::quat_cast(glm::mat3(q.rot));
            batchFor(m.lodFiles[lod]).push_back(Renderer::InstanceDataFloat::make(
                glm::vec3(w - camPos), rq, glm::vec3((float)q.scale), glm::vec3(1.0f)));
            ++m_stats.drawn; ++m_stats.byLod[std::min<size_t>(lod, 2)];
        }
        // Los zócalos: cubo de lado 1 escalado a su caja.
        for (const Plinth& pl : e.layout.plinths) {
            const glm::dvec3 w = pc + pl.center;
            const double r = glm::length(pl.half);
            if (view.px(2.0 * r, glm::length(w - camPos)) < Renderer::ScenePass::kMinPx) continue;
            if (view.sphereOutsideFrustum(w, r) || view.sphereBelowHorizon(w, r, pc, occluderR) || view.sphereOccluded(w, r)) continue;
            auto it = slot.find("prim:cube");
            if (it == slot.end()) {
                it = slot.emplace("prim:cube", out.size()).first;
                out.push_back({ std::string(), (int)Tools::PrimitiveType::CUBE, {} });
            }
            out[it->second].instances.push_back(Renderer::InstanceDataFloat::make(
                glm::vec3(w - camPos), glm::quat_cast(glm::mat3(pl.rot)), glm::vec3(2.0 * pl.half), kPlinthTint));
        }
    }
}

} // namespace Haruka::World::Settlement
