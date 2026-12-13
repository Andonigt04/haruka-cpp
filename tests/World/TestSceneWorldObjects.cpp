// ================================================================================================
// WORLD OBJECTS a tool exports (a whole town): ordinary objects of the scene, nothing else.
//
//   · `include`: a scene entry brings a file of objects; they are ordinary objects (paths relative to the file),
//     not saved back (the entry is). Counter-test: a missing file brings nothing and the scene still loads.
//   · `TerrainPad` objects: a polygon in the object's own plane, seen in the planet's tangent plane there.
//   · `components.hinge` (World/SceneBodies): the object turns about its axis in the physics, toward its positive
//     turn up to its limit, and is drawn where the physics has it; released, it goes back to how it was placed.
//   · And the REAL capital (Survival/assets/settlements/capital/objects.json) on the game's real terrain, if there.
// ================================================================================================
#include <thread>
#include "Haruka/Game/Construction/PieceFile.h"
#include "Haruka/Network/HeightField.h"
#include "Haruka/World/Terrain/TerrainPadObject.h"
#include "Common/TestCommon.h"
#include "Haruka/Core/Scene/SceneManager.h"
#include "Haruka/Core/Scene/SceneValidator.h"
#include "Haruka/Renderer/MeshClusters.h"
#include "Haruka/Renderer/ScenePass.h"
#include "Haruka/World/Props/PxLod.h"
#include "Haruka/World/SceneBodies.h"
#include "Haruka/World/Terrain/TerrainPads.h"
#include "Haruka/World/Terrain/TerrainDetail.h"
#include "Haruka/World/Terrain/TerrainLOD.h"
#include "Haruka/Core/Modules.h"
#include "Haruka/Physics/PhysicsEngine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

using namespace Haruka;
namespace fs = std::filesystem;

namespace {

constexpr double kR = 6371000.0;

/// glTF axes on the sphere: +X east turned by `a` (toward north), +Y up, +Z south turned.
glm::dquat frameAt(const glm::dvec3& up, double a) {
    glm::dvec3 E, N; World::Terrain::tangentFrame(up, E, N);
    const glm::dvec3 X = E * std::cos(a) + N * std::sin(a), Yp = -E * std::sin(a) + N * std::cos(a);
    return glm::quat_cast(glm::dmat3(X, glm::normalize(up), -Yp));
}

nlohmann::json flags() { return { { "hasChunks", false }, { "isPersistent", false }, { "originShiftingTarget", false }, { "castLight", false } }; }

} // namespace

void test_scene_include() {
    const fs::path dir = fs::temp_directory_path() / "haruka_scene_include";
    fs::remove_all(dir);
    fs::create_directories(dir / "town");
    {
        std::ofstream f(dir / "town" / "objects.json");
        f << nlohmann::json{ { "templates", { { "model", { { "type", "Model" }, { "flags", flags() }, { "properties", { { "building", true } } } } } } },
                             { "objects", { { { "name", "town/house#1" }, { "template", "model" }, { "position", { 1.0, 2.0, 3.0 } },
                                              { "orientation", { 0.0, 0.0, 1.0, 0.0 } }, { "scale", { 2.0, 2.0, 2.0 } }, { "modelPath", "models/house.lod0.glb" },
                                              { "lod", { { "assets", { "models/house.lod0.glb", "models/house.lod1.glb" } }, { "radius", 7.5 } } },
                                              { "components", { { "collider", { { "mesh", "models/house.lod1.glb" } } } } } },
                                            { { "name", "town/ground#1" }, { "type", "TerrainPad" }, { "flags", flags() }, { "position", { 1.0, 2.0, 3.0 } },
                                              { "properties", { { "heightM", 20.0 }, { "polygon", { { 0, 0 }, { 1, 0 }, { 1, 1 } } } } } } } } }.dump();
    }
    {
        std::ofstream f(dir / "main.scene");
        f << nlohmann::json{ { "sceneName", "main" },
                             { "objects", { { { "name", "Player" }, { "type", "Empty" }, { "flags", flags() }, { "position", { 0, 0, 0 } },
                                              { "orientation", { 0.5, 0.5, 0.5, 0.5 } } },
                                            { { "name", "town" }, { "type", "Empty" }, { "flags", flags() }, { "include", (dir / "town" / "objects.json").string() } },
                                            { { "name", "lost" }, { "type", "Empty" }, { "flags", flags() }, { "include", (dir / "nowhere.json").string() } } } } }.dump();
    }
    Core::Scene::SceneManager sc;
    CHECK(sc.load((dir / "main.scene").string()), "the scene loads (a missing include brings nothing, and says so)");
    // The included files come from the job pool: the scene is open before they arrive, and nothing is added off the
    // main thread (only `pumpIncludes` adds them).
    CHECK(sc.getAllObjects().size() == 3 && sc.includesPending(), "the scene opens without waiting for its included files");
    sc.pumpIncludes(true);
    CHECK(!sc.includesPending(), "every include arrives (the missing one, with nothing)");
    const auto& objs = sc.getAllObjects();
    CHECK(objs.size() == 5, "3 entries + the 2 objects the town brings");
    auto house = sc.getObject("town/house#1");
    CHECK(house && house->fromInclude && house->objectType == Tools::ObjectType::MODEL && house->properties.value("building", false),
          "an included object is an ordinary model object (its template merged)");
    if (!house) return;
    const std::string base = (dir / "town").lexically_normal().generic_string();
    CHECK(house->modelPath == base + "/models/house.lod0.glb" && house->lodSettings && house->lodSettings->assets.size() == 2 &&
          house->lodSettings->assets[1] == base + "/models/house.lod1.glb" && house->components["collider"]["mesh"] == base + "/models/house.lod1.glb",
          "its paths, relative to the file that brings it");
    CHECK(house->lodSettings && std::abs(house->lodSettings->radius - 7.5) < 1e-12, "its radius (culled before any level loads)");
    CHECK(house->useOrientation && std::abs(house->orientation.y - 1.0) < 1e-12 && std::abs(house->orientation.w) < 1e-12, "its exact orientation (w, x, y, z)");
    auto pad = sc.getObject("town/ground#1");
    CHECK(pad && pad->type == "TerrainPad" && pad->fromInclude, "terrain shapes come along");
    // Saved back: the entries, not what they bring.
    sc.save((dir / "saved.scene").string());
    std::ifstream in(dir / "saved.scene");
    const nlohmann::json saved = nlohmann::json::parse(in, nullptr, false);
    bool hasIncluded = false, keepsEntry = false, keepsQuat = false;
    for (const auto& o : saved["objects"]) {
        hasIncluded = hasIncluded || o.value("name", "").rfind("town/", 0) == 0;
        keepsEntry = keepsEntry || (o.value("name", "") == "town" && o.contains("include"));
        keepsQuat = keepsQuat || (o.value("name", "") == "Player" && o.contains("orientation") && std::abs(o["orientation"][0].get<double>() - 0.5) < 1e-12);
    }
    CHECK(saved["objects"].size() == 3 && !hasIncluded && keepsEntry, "saved: the 3 entries (the town one with its include), never what it brought");
    CHECK(keepsQuat, "an exact orientation is saved too (it was lost on save before)");
    CHECK(!saved.contains("settlements"), "no separate layer of anything");
}

void test_terrain_pad_object() {
    namespace T = World::Terrain;
    const glm::dvec3 PC(1.0e8, -3.0e5, 2.0e4);
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.3, 0.8, -0.5));
    const double a = 0.6;   // turned 34° from east
    const glm::dquat q = frameAt(up, a);
    const glm::dvec3 at = PC + up * (kR + 20.0);
    // A 40 × 20 m rectangle in the object's x/z, clockwise as given in (x, z) — the helper turns it as needed.
    const std::vector<glm::dvec2> rect = { { -20, -10 }, { 20, -10 }, { 20, 10 }, { -20, 10 } };
    const T::TerrainPad pad = T::padFromLocalPolygon(at, q, PC, rect, 20.0, 5.0);
    CHECK(pad.count == 4 && glm::length(pad.center - up) < 1e-12 && pad.heightM == 20.0 && pad.marginM == 5.0, "the pad at the object's point");
    double area = 0.0;
    for (int k = 0; k < 4; ++k) area += pad.poly[k].x * pad.poly[(k + 1) % 4].y - pad.poly[(k + 1) % 4].x * pad.poly[k].y;
    CHECK(area > 0.0 && std::abs(0.5 * area - 800.0) < 1e-6, "counter-clockwise in (east, north), its area kept");
    // Its +x corner (20, 0) lies along the object's x: east turned by `a`.
    T::TerrainPads pads; pads.setRadius(kR); pads.addGroup({ pad });
    glm::dvec3 E, N; T::tangentFrame(up, E, N);
    auto groundAt = [&](double e, double n) { return (double)pads.apply(glm::normalize(up * kR + E * e + N * n), kR, 0.0f); };
    const double ca = std::cos(a), sa = std::sin(a);
    const double in = groundAt(19.0 * ca, 19.0 * sa), outAlong = groundAt(21.5 * ca, 21.5 * sa), farOut = groundAt(30.0 * ca, 30.0 * sa);
    const double acrossIn = groundAt(-9.0 * sa, 9.0 * ca), acrossOut = groundAt(-16.0 * sa, 16.0 * ca);
    std::printf("    dentro %.3f · 1,5 m fuera por x %.3f · 10 m fuera %.3f · por z: 1 m dentro %.3f, 6 m fuera %.3f\n", in, outAlong, farOut, acrossIn, acrossOut);
    CHECK(std::abs(in - 20.0) < 1e-3 && std::abs(acrossIn - 20.0) < 1e-3, "inside, at its height (its long side along the object's x)");
    CHECK(outAlong > 0.5 && outAlong < 19.9 && std::abs(farOut) < 1e-6 && std::abs(acrossOut) < 1e-6, "outside, the slope, then the ground as it was");
    // Counter-test: turned the other way the long side lies across, and that point falls outside.
    const T::TerrainPad rot = T::padFromLocalPolygon(at, frameAt(up, a + 1.5707963267948966), PC, rect, 20.0, 5.0);
    T::TerrainPads p2; p2.setRadius(kR); p2.addGroup({ rot });
    CHECK(std::abs((double)p2.apply(glm::normalize(up * kR + E * (19.0 * ca) + N * (19.0 * sa)), kR, 0.0f)) < 1e-6,
          "COUNTER-TEST: the object turned 90°, the same point is outside");
    CHECK(T::padFromLocalPolygon(at, q, PC, { { 0, 0 }, { 1, 0 } }, 1.0, 1.0).count == 0, "fewer than 3 corners: empty");
}

namespace {
struct DoorWorld : Physics::IWorldProvider {
    double radius = kR;
    std::vector<Physics::GravBody> grav;
    DoorWorld() { grav.push_back({ glm::dvec3(0.0), 9.81 * radius * radius / 6.67430e-11 }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return glm::dvec3(0.0); }
    double     activePlanetRadius() const override { return radius; }
    const std::vector<Physics::GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return 0.0; }
};
}

void test_scene_hinge() {
    // A door leaf (1.2 × 2.4 × 0.08, its 0 on the hinge edge at the sill) on the sphere, turned 90°.
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.2, 0.9, 0.3));
    auto door = std::make_shared<Core::Scene::SceneObject>();
    door->name = "door"; door->type = "Model";
    door->position = up * (kR + 50.0);
    door->orientation = frameAt(up, 1.5707963267948966); door->useOrientation = true;
    door->components = { { "hinge", { { "pivot", { 0, 0, 0 } }, { "axis", { 0, 1, 0 } }, { "limitsDeg", { 0, 100 } },
                                      { "boxMin", { 0.0, 0.0, -0.04 } }, { "boxMax", { 1.2, 2.4, 0.04 } } } } };
    World::SceneBodies::Hinge h;
    CHECK(World::SceneBodies::hingeOf(*door, h) && std::abs(h.limitsDeg.y - 100.0) < 1e-12 && glm::length(h.boxMax - glm::dvec3(1.2, 2.4, 0.04)) < 1e-12,
          "the hinge read from the object");
#ifdef HARUKA_MOD_PHYSICS
    Physics::PhysicsEngine phys; DoorWorld w; phys.setWorldProvider(&w);
    const int rail = World::SceneBodies::addHingeBodies(phys, *door, h, "d:frame", "d:box");
    auto box = phys.getBody("d:box");
    CHECK(rail >= 0 && box, "anchored frame + box + hinge in Jolt");
    if (rail < 0 || !box) return;
    const glm::dvec3 axisW = glm::normalize(door->orientation * h.axis);
    const glm::dvec3 left = glm::normalize(door->orientation * glm::dvec3(0.0, 0.0, -1.0));   // a positive turn about +Y swings +X toward −Z
    const glm::dvec3 along0 = glm::normalize(door->orientation * glm::dvec3(1.0, 0.0, 0.0));
    Physics::PhysicsEngine::RailInfo ri;
    for (int i = 0; i < 180; ++i) { box->externalTorque = axisW * 300.0; phys.advance(1.0 / 60.0); }
    phys.railGet(rail, ri);
    glm::dvec3 pos; glm::dquat rot;
    World::SceneBodies::poseFromBox(h, 1.0, box->position, glm::dquat(box->orientation), pos, rot);
    const glm::dvec3 along1 = glm::normalize(rot * glm::dvec3(1.0, 0.0, 0.0));
    std::printf("    empujada a favor: %.1f deg · su canto libre hacia el giro positivo %.2f · su 0 a %.4f m del eje\n", ri.value, glm::dot(along1, left),
                glm::length(pos - door->position));
    CHECK(ri.value > 95.0 && ri.value < 101.0, "opens to its 100° stop");
    CHECK(glm::dot(along1, left) > 0.95, "toward its positive turn (counter-clockwise from the axis tip)");
    CHECK(glm::length(pos - door->position) < 0.02, "drawn where the physics has it: its 0 stays on the axis");
    double lowest = 1e9;
    for (int i = 0; i < 240; ++i) { box->externalTorque = axisW * -300.0; phys.advance(1.0 / 60.0); phys.railGet(rail, ri); lowest = std::min(lowest, ri.value); }
    World::SceneBodies::poseFromBox(h, 1.0, box->position, glm::dquat(box->orientation), pos, rot);
    CHECK(lowest > -3.0 && glm::dot(glm::normalize(rot * glm::dvec3(1.0, 0.0, 0.0)), along0) > 0.99, "pushed back it closes and stops at 0");

    // Through SceneBodies with a scene: taken near the player, the object moves with the physics; released far, back.
    Physics::PhysicsEngine phys2; phys2.setWorldProvider(&w);
    Core::Scene::SceneManager sc;
    sc.addLoadedObject(door);
    const glm::dvec3 restPos = door->position;
    const glm::dquat restRot = door->orientation;
    World::SceneBodies bodies;
    bodies.sync(&sc, &phys2, door->position + up * 1.7);
    CHECK(bodies.stats().hinges == 1 && bodies.stats().hingesActive == 1, "near the player: in the physics");
    std::shared_ptr<Physics::RigidBody> b2;
    for (int i = 0; i < 200 && !b2; ++i) b2 = phys2.getBody("hinge:" + std::to_string(i) + ":box");
    for (int i = 0; i < 120 && b2; ++i) { b2->externalTorque = axisW * 300.0; phys2.advance(1.0 / 60.0); bodies.sync(&sc, &phys2, restPos + up * 1.7); }
    const double turned = std::acos(std::clamp(glm::dot(glm::normalize(door->orientation * glm::dvec3(1, 0, 0)), along0), -1.0, 1.0)) * 57.29577951308232;
    std::printf("    en la escena: el objeto girado %.1f deg con la fisica\n", turned);
    CHECK(b2 && turned > 60.0, "the object itself turns with its box");
    bodies.sync(&sc, &phys2, restPos + up * 1.7 + glm::dvec3(500.0, 0.0, 0.0));
    CHECK(bodies.stats().hingesActive == 0 && glm::length(door->position - restPos) < 1e-9 && std::abs(glm::dot(door->orientation, restRot)) > 1.0 - 1e-12,
          "far: out of the physics and back as it was placed");
#endif
}

// ================================================================================================
// THE REAL CAPITAL as world objects, on the game's REAL terrain (the bake + the detail, `TerrestrialPlanet::sampleHeight`)
// with its terrain shapes (zones + every building's ground, one group like the game): every building dry over the sea,
// and the terrain never showing through a floor (12-12, Andoni: "terreno que sobrepasa el suelo"): under every
// building's levelled footprint, on a 1 m grid, the terrain at least 5 cm below its floor (`ground/` shapes: 10 cm).
// Needs the bake: HARUKA_PROBE_HFIELD=<path> or the newest in Survival/build/bin/bakes.
// ================================================================================================
void test_capital_world_objects() {
    namespace T = World::Terrain;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../Survival").lexically_normal();
    const fs::path objFile = root / "assets/settlements/capital/objects.json", scenePath = root / "scenes/main.scene";
    std::string hf = std::getenv("HARUKA_PROBE_HFIELD") ? std::getenv("HARUKA_PROBE_HFIELD") : "";
    if (hf.empty() && fs::exists(root / "build/bin/bakes")) {
        fs::file_time_type best = fs::file_time_type::min();
        for (const auto& e : fs::directory_iterator(root / "build/bin/bakes"))
            if (e.path().string().ends_with("_height.hfield") && e.last_write_time() > best) { best = e.last_write_time(); hf = e.path().string(); }
    }
    if (!fs::exists(objFile) || !fs::exists(scenePath)) { std::printf("    (sin capital o escena: se salta)\n"); return; }
    const bool haveBake = !hf.empty();   // without it, only the loading and the objects (the terrain checks need it)
    // The planet: where the game scene has it.
    glm::dvec3 PC(0.0);
    {
        std::ifstream sf(scenePath);
        const nlohmann::json s = nlohmann::json::parse(sf, nullptr, false);
        for (const auto& o : s["objects"]) if (o.value("type", "") == "Planet" && o.contains("surface")) { PC = { o["position"][0], o["position"][1], o["position"][2] }; break; }
    }
    int32_t hw = 0, hh = 0; float baseR = 0.0f;
    std::vector<float> height;
    if (haveBake) {
        std::ifstream f(hf, std::ios::binary);
        char magic[4]; int32_t ver = 0;
        f.read(magic, 4); f.read((char*)&ver, 4); f.read((char*)&hw, 4); f.read((char*)&hh, 4); f.read((char*)&baseR, 4);
        height.resize((size_t)std::max(hw, 0) * (size_t)std::max(hh, 0));
        f.read((char*)height.data(), (std::streamsize)(height.size() * sizeof(float)));
        CHECK(f.good() && hw > 0 && hh > 0, "the game's bake loads");
        if (!f.good()) return;
    }
    const float triM = T::terrainTriM(0.0);
    auto ground = [&](const glm::dvec3& d) -> double {   // == TerrestrialPlanet::sampleHeight without pads
        float baseH, det;
        T::groundParts(d, hw, hh, height.data(), baseR, triM, baseH, det);
        return (double)baseH + (double)det;
    };
    // Loaded the way the game does: a scene entry that includes it.
    const fs::path tmp = fs::temp_directory_path() / "haruka_capital_objects.scene";
    { std::ofstream o(tmp); o << nlohmann::json{ { "sceneName", "t" }, { "objects", { { { "name", "capital" }, { "type", "Empty" }, { "flags", flags() }, { "include", objFile.string() } } } } }.dump(); }
    Core::Scene::SceneManager sc;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(sc.load(tmp.string()), "the capital's objects load");
    const double openMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const size_t added = sc.pumpIncludes(true);   // the game adds them on the main thread when ready; here, waiting
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    // What the main thread pays: opening the scene (the file goes to the pool) and adding the built objects.
    {
        Core::Scene::SceneManager sc2;
        const auto a = std::chrono::steady_clock::now();
        sc2.load(tmp.string());
        const double open2 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
        while (sc2.includesPending()) {   // the game's frames: pump without waiting until it arrives
            const auto b = std::chrono::steady_clock::now();
            const size_t n = sc2.pumpIncludes();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - b).count();
            if (n) std::printf("    hilo principal: abrir la escena %.1f ms · añadir %zu objetos listos %.1f ms\n", open2, n, ms);
            else std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    std::printf("    abrir %.1f ms (sin esperar) · todo listo %.0f ms · %zu objetos\n", openMs, loadMs, added);
    std::vector<T::TerrainPad> padList;
    struct Ground { T::TerrainPad pad; double floorM; };
    std::vector<Ground> grounds;
    size_t models = 0, hinges = 0, missing = 0;
    std::vector<const Core::Scene::SceneObject*> buildings;
    for (const auto& o : sc.getAllObjects()) {
        if (!o || !o->fromInclude) continue;
        if (o->type == "TerrainPad") {
            const T::TerrainPad pad = T::padFromProperties(o->position, o->orientation, PC, o->properties);   // the game's decoding (ramps too)
            padList.push_back(pad);
            if (o->name.find("/ground/") != std::string::npos) grounds.push_back({ pad, pad.heightM + 0.10 });
            continue;
        }
        if (o->objectType != Tools::ObjectType::MODEL) continue;
        ++models;
        hinges += o->components.contains("hinge");
        if (o->lodSettings) for (const std::string& a : o->lodSettings->assets) missing += !fs::exists(a);
    }
    std::printf("    %zu modelos (%zu puertas), %zu formas del terreno (%zu bajo edificios) · cargado en %.0f ms · LOD que faltan %zu\n",
                models, hinges, padList.size(), grounds.size(), loadMs, missing);
    CHECK(models > 1000 && hinges > 0 && !grounds.empty() && missing == 0, "buildings, doors, terrain shapes; every level file there");
    if (!haveBake) { std::printf("    (sin bake del juego: las comprobaciones del terreno se saltan)\n"); return; }
    T::TerrainPads pads; pads.setRadius(kR); pads.addGroup(padList);
    auto after = [&](const glm::dvec3& dir) { return (double)pads.apply(dir, kR, (float)ground(dir)); };
    // Every building's ground: dry, and under the floor everywhere in its footprint.
    int dry = 0, over = 0, tie = 0;
    long pts = 0;
    double worst = -1e30;
    for (const Ground& g : grounds) {
        dry += g.floorM > 1.0 && after(g.pad.center) > 0.0;
        glm::dvec2 lo(1e30), hi(-1e30);
        for (int k = 0; k < g.pad.count; ++k) { lo = glm::min(lo, g.pad.poly[k]); hi = glm::max(hi, g.pad.poly[k]); }
        auto inside = [&](const glm::dvec2& p) {
            for (int k = 0; k < g.pad.count; ++k) {
                const glm::dvec2 a = g.pad.poly[k], b = g.pad.poly[(k + 1) % g.pad.count];
                if ((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x) < 0.0) return false;
            }
            return true;
        };
        double e = -1e30;
        bool t = false;
        for (double y = lo.y + 0.5; y < hi.y; y += 1.0)
            for (double x = lo.x + 0.5; x < hi.x; x += 1.0) {
                if (!inside({ x, y })) continue;
                const glm::dvec3 dir = glm::normalize(g.pad.center * kR + g.pad.east * x + g.pad.north * y);
                const double d = after(dir) - g.floorM;
                ++pts;
                e = std::max(e, d);
                t = t || (d > -0.05 && d <= 0.01);
            }
        over += e > 0.01;
        tie += t;
        worst = std::max(worst, e);
    }
    std::printf("    %zu edificios: en seco %d · el terreno asoma en %d, a ras en %d (%ld puntos de 1 m, lo peor %+.2f m respecto al suelo)\n",
                grounds.size(), dry, over, tie, pts, worst);
    CHECK(dry == (int)grounds.size(), "every building dry, over the sea");
    CHECK(over == 0 && tie == 0, "the terrain never shows through a floor (at least 5 cm under it)");

    // THE TERRAIN DOES WHAT ITS SHAPES SAY: inside a shape under the sea (a gulf dug into the land) there is sea;
    // inside one over it (a shore raised where the world had sea), dry land. At each point the shape that rules is
    // the LAST one that contains it (later wins), whatever the bake had there. 10 m grid inside every shape.
    auto contains = [&](const T::TerrainPad& pd, const glm::dvec3& dir) {
        const glm::dvec2 q(kR * glm::dot(dir, pd.east), kR * glm::dot(dir, pd.north));
        if (glm::dot(dir, pd.center) <= 0.0) return false;
        for (int k = 0; k < pd.count; ++k) {
            const glm::dvec2 a = pd.poly[k], b = pd.poly[(k + 1) % pd.count];
            if ((b.x - a.x) * (q.y - a.y) - (b.y - a.y) * (q.x - a.x) < 0.0) return false;
        }
        return true;
    };
    auto distTo = [&](const T::TerrainPad& pd, const glm::dvec3& dir) {   // metres from its polygon (0 inside)
        if (glm::dot(dir, pd.center) <= 0.0) return 1e30;
        const glm::dvec2 q(kR * glm::dot(dir, pd.east), kR * glm::dot(dir, pd.north));
        double best = 1e30;
        bool in = true;
        for (int k = 0; k < pd.count; ++k) {
            const glm::dvec2 a = pd.poly[k], b = pd.poly[(k + 1) % pd.count], ab = b - a;
            if (ab.x * (q.y - a.y) - ab.y * (q.x - a.x) < 0.0) in = false;
            const double t = glm::clamp(glm::dot(q - a, ab) / std::max(glm::dot(ab, ab), 1e-12), 0.0, 1.0);
            best = std::min(best, glm::length(q - (a + ab * t)));
        }
        return in ? 0.0 : best;
    };
    long seaPts = 0, landPts = 0, seaWrong = 0, landWrong = 0, wasLand = 0, wasSea = 0;
    double seaWorst = -1e30, landWorst = 1e30, rawLo = 1e30, rawHi = -1e30;
    for (size_t i = 0; i < padList.size(); ++i) {
        const T::TerrainPad& pd = padList[i];
        glm::dvec2 lo(1e30), hi(-1e30);
        for (int k = 0; k < pd.count; ++k) { lo = glm::min(lo, pd.poly[k]); hi = glm::max(hi, pd.poly[k]); }
        for (double y = lo.y + 5.0; y < hi.y; y += 10.0)
            for (double x = lo.x + 5.0; x < hi.x; x += 10.0) {
                const glm::dvec3 dir = glm::normalize(pd.center * kR + pd.east * x + pd.north * y);
                if (!contains(pd, dir)) continue;
                size_t last = i;
                bool blended = false;   // within a later shape's margin: the blend rules, on purpose (a slope, a cliff foot)
                for (size_t j = padList.size(); j-- > i + 1;) {
                    if (contains(padList[j], dir)) { last = j; break; }
                    blended = blended || distTo(padList[j], dir) < padList[j].marginM;
                }
                if (last != i || blended) continue;   // a later shape rules here: it is counted with that one
                const double h = after(dir), raw = ground(dir);
                rawLo = std::min(rawLo, raw); rawHi = std::max(rawHi, raw);
                if (pd.heightM < 0.0) { ++seaPts; wasLand += raw > 0.01; seaWrong += h >= 0.0; seaWorst = std::max(seaWorst, h); }
                else                  { ++landPts; wasSea += raw < -0.01; landWrong += h <= 0.0; landWorst = std::min(landWorst, h); }
            }
    }
    std::printf("    bajo el mar: %ld puntos (%ld eran tierra en el bake), %ld con tierra (lo más alto %+.2f m)\n", seaPts, wasLand, seaWrong, seaWorst);
    std::printf("    sobre el mar: %ld puntos (%ld eran mar en el bake), %ld con mar (lo más bajo %+.2f m)\n", landPts, wasSea, landWrong, landWorst);
    std::printf("    el terreno del mundo bajo todas las formas, sin ellas: de %+.1f a %+.1f m\n", rawLo, rawHi);
    // THE SERVER STANDS ON THE SAME GROUND: the rules module's field (`Network::HeightField`, the bake file) with
    // the shapes read from the SCENE FILE and what it includes (`Terrain::padsFromSceneFile`, no engine), against
    // the engine's (the loaded scene's objects). 2 000 points over the shapes.
    {
        Network::HeightField srv;
        const bool okField = Network::loadHeightField(hf, srv) && srv.valid();
        std::vector<T::TerrainPad> fromFile;
        std::string err;
        const size_t nFile = T::padsFromSceneFile(scenePath.string(), PC, fromFile, &err);
        T::TerrainPads sp; sp.setRadius((double)srv.baseRadiusM);
        if (!fromFile.empty()) sp.addGroup(fromFile);
        srv.pads = sp.packed();
        // The engine's shapes for the same comparison: its own radius and the same float sum (`Planet::sampleHeight`).
        T::TerrainPads ep; ep.setRadius((double)srv.baseRadiusM); ep.addGroup(padList);
        double worstD = 0.0;
        int n = 0;
        for (size_t i = 0; i < padList.size() && n < 2000; i += std::max<size_t>(1, padList.size() / 400))
            for (int k = 0; k < 5 && n < 2000; ++k, ++n) {
                const T::TerrainPad& pd = padList[i];
                const glm::dvec2 q = k == 0 ? glm::dvec2(0.0) : pd.poly[(k - 1) % pd.count] * 0.7;
                const glm::dvec3 dir = glm::normalize(pd.center * (double)srv.baseRadiusM + pd.east * q.x + pd.north * q.y);
                float bH, det; T::groundParts(dir, hw, hh, height.data(), baseR, triM, bH, det);
                if (bH > 0.0f) det = glm::max(det, -bH);
                const double eng = (double)ep.apply(dir, (double)srv.baseRadiusM, bH + det);
                worstD = std::max(worstD, std::abs(srv.heightAt(dir) - eng));
            }
        std::printf("    servidor: %zu formas leídas de la escena (motor %zu) · %d puntos, diferencia máx. %.4f m%s%s\n",
                    nFile, padList.size(), n, worstD, err.empty() ? "" : " · ", err.c_str());
        CHECK(okField && nFile == padList.size(), "the server reads the same shapes from the scene file the engine loads");
        CHECK(worstD < 1e-3, "the server's ground = the engine's (bake + shapes), to the millimetre");
    }

    // THE CYLINDER OF THE UNION (13-12, Andoni: "el suelo el cilindro que lo alza al cielo"): the House stands on a
    // round mesa of the terrain (zone ground 245 m, margin 6 m), the House on top. 13-12 later: the House ×2 inside its
    // arcade (footprint R 443 m; its ground shape the octagon round it, corners at 479.5 m) → mesa R 490 m (apothem
    // 487.7 m: it must hold the octagon, or the shape's margin explodes). Under the whole octagon the ground is the
    // mesa top; 12 m outside the mesa's edge it has dropped to the headland or the sea: sheer, not a cone.
    {
        const Core::Scene::SceneObject* hou = nullptr;
        for (const auto& o : sc.getAllObjects())
            if (o && o->fromInclude && o->type == "TerrainPad" && o->name.find("/ground/house_of_union") != std::string::npos) { hou = o.get(); break; }
        CHECK(hou != nullptr, "the House of the Union has its ground shape");
        if (hou) {
            const glm::dvec3 c = glm::normalize(hou->position - PC);
            glm::dvec3 e = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), c)), n = glm::cross(c, e);
            double topLo = 1e30, topHi = -1e30, footHi = -1e30;
            for (int k = 0; k < 64; ++k) {
                const double a = 2.0 * 3.14159265358979 * k / 64.0;
                for (double r = 0.0; r <= 479.5; r += 479.5 / 8.0) {
                    const double h = after(glm::normalize(c * kR + (e * std::cos(a) + n * std::sin(a)) * r));
                    topLo = std::min(topLo, h); topHi = std::max(topHi, h);
                }
                footHi = std::max(footHi, after(glm::normalize(c * kR + (e * std::cos(a) + n * std::sin(a)) * 502.0)));
            }
            std::printf("    cilindro de la Unión: cima %.2f..%.2f m bajo el tambor · a 502 m del eje lo más alto %.1f m\n", topLo, topHi, footHi);
            CHECK(topLo > 244.5 && topHi < 245.05, "under the Union's whole ground shape (its arcade's octagon), the mesa top (245 m)");
            CHECK(footHi < 61.0, "12 m outside the mesa, the ground is down at the headland (sheer sides)");
        }
    }

    // THE RAMPS (13-12, the harbour: "no hay diseño del puerto y transición a la capital"): every sloped shape is, in
    // the game's ground, its own plane where no later shape rules (1 cm), and the capital's ramps span the harbour
    // wall: from the city (20 m) down to the quays (2 m).
    {
        int ramps = 0;
        long rampPts = 0;
        double rampWorst = 0.0, spanLo = 1e30, spanHi = -1e30;
        for (size_t i = 0; i < padList.size(); ++i) {
            const T::TerrainPad& pd = padList[i];
            if (pd.slope.x == 0.0 && pd.slope.y == 0.0) continue;
            ++ramps;
            glm::dvec2 lo(1e30), hi(-1e30);
            for (int k = 0; k < pd.count; ++k) { lo = glm::min(lo, pd.poly[k]); hi = glm::max(hi, pd.poly[k]); }
            for (double y = lo.y + 1.0; y < hi.y; y += 2.0)
                for (double x = lo.x + 1.0; x < hi.x; x += 2.0) {
                    const glm::dvec3 dir = glm::normalize(pd.center * kR + pd.east * x + pd.north * y);
                    if (!contains(pd, dir) || distTo(pd, dir) < 0.0) continue;
                    bool later = false;
                    for (size_t j = i + 1; j < padList.size() && !later; ++j) later = distTo(padList[j], dir) < padList[j].marginM;
                    if (later) continue;
                    const double lx = kR * glm::dot(dir - pd.center, pd.east), ly = kR * glm::dot(dir - pd.center, pd.north);
                    const double plane = pd.heightM + pd.slope.x * lx + pd.slope.y * ly;
                    rampWorst = std::max(rampWorst, std::abs(after(dir) - plane));
                    spanLo = std::min(spanLo, plane); spanHi = std::max(spanHi, plane);
                    ++rampPts;
                }
        }
        std::printf("    rampas: %d · %ld puntos · |suelo - su plano| max %.4f m · de %.1f a %.1f m\n", ramps, rampPts, rampWorst, spanLo, spanHi);
        CHECK(ramps >= 4 && rampPts > 1000, "the capital's harbour ramps are there");
        CHECK(rampWorst < 0.01, "on a ramp the ground is its plane (cm)");
        CHECK(spanLo < 3.0 && spanHi > 19.0, "the ramps go from the quays (2 m) to the city (20 m)");
    }

    CHECK(seaWrong == 0, "inside a shape under the sea, sea (a gulf dug where the world had land)");
    CHECK(landWrong == 0, "inside a shape over the sea, dry land (a shore raised where the world had sea)");
}

// THE COST OF A BUILDING SEEN CLOSE (LOD0): its `.glb` plus the pieces the engine bakes on load (`<model>.glb.pieces`,
// floors and walls laid stone by stone), with the game's own bake (`bakePieceFile`). Per model: triangles and bake
// time; and the whole capital if everything were close (what the px LOD keeps from happening).
void test_capital_lod0_cost() {
    namespace GC = Game::Construction;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../Survival").lexically_normal();
    const fs::path dir = root / "assets/settlements/capital/models";
    if (!fs::exists(dir)) { std::printf("    (sin capital exportada: se salta)\n"); return; }
    int files = 0, bad = 0;
    double totalMs = 0.0;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string path = e.path().string();
        if (!path.ends_with(".lod0.glb.pieces")) continue;
        GC::PieceFile pf;
        std::string err;
        if (!GC::readPieceFile(path, pf, err)) { ++bad; std::printf("    %s: %s\n", path.c_str(), err.c_str()); continue; }
        const auto t0 = std::chrono::steady_clock::now();
        GC::PieceBakeStats st;
        size_t tris = 0;
        for (const GC::BakedPart& part : GC::bakePieceFile(pf, glm::dvec3(0.0, 1.0, 0.0), &st)) tris += part.indices.size() / 3;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        totalMs += ms;
        ++files;
        std::printf("    %-28s %7zu piezas -> %8zu triángulos · horneado %6.1f ms\n", e.path().filename().string().c_str(), pf.pieces.size(), tris, ms);
    }
    std::printf("    %d modelos con piezas · horneado total %.0f ms (una vez por modelo, al cargarlo)\n", files, totalMs);
    CHECK(files > 0 && bad == 0, "every model's pieces read and bake");
}

// CLUSTERS OF A BUILDING (13-12, culling plan step 1): the biggest LOD0 of the capital split by `buildMeshClusters`, and
// from several eyes how many of its triangles each cull leaves (frustum, then facing away). The whole-object cull draws
// ALL of them whenever any corner shows; this is what per-cluster culling would save, before any rendering work.
void test_capital_lod0_clusters() {
    namespace GC = Game::Construction;
    namespace R = Haruka::Renderer;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../Survival").lexically_normal();
    const fs::path file = root / "assets/settlements/capital/models/house_of_union.lod0.glb.pieces";
    if (!fs::exists(file)) { std::printf("    (sin capital exportada: se salta)\n"); return; }
    GC::PieceFile pf;
    std::string err;
    CHECK(GC::readPieceFile(file.string(), pf, err), "the Union's pieces read");
    std::vector<GC::BakedPart> parts = GC::bakePieceFile(pf, glm::dvec3(0.0, 1.0, 0.0));
    struct Built { const GC::BakedPart* p; R::MeshClusterSet set; };
    std::vector<Built> built;
    size_t tris = 0, clusters = 0, lost = 0;
    glm::dvec3 lo(1e30), hi(-1e30);
    const auto t0 = std::chrono::steady_clock::now();
    for (GC::BakedPart& p : parts) {
        const size_t before = p.indices.size();
        std::vector<uint32_t> sorted = p.indices;
        std::sort(sorted.begin(), sorted.end());
        R::MeshClusterSet s = R::buildMeshClusters(&p.positions[0].x, p.positions.size(), sizeof(glm::vec3), p.indices);
        std::vector<uint32_t> after = p.indices;
        std::sort(after.begin(), after.end());
        if (before != p.indices.size() || sorted != after) ++lost;
        tris += p.indices.size() / 3;
        clusters += s.clusters.size();
        for (const glm::vec3& v : p.positions) { lo = glm::min(lo, glm::dvec3(v)); hi = glm::max(hi, glm::dvec3(v)); }
        built.push_back({ &p, std::move(s) });
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("    %zu triángulos en %zu partes -> %zu clusters · %.0f ms (una vez, al cargar)\n", tris, parts.size(), clusters, ms);
    CHECK(lost == 0, "reordering keeps exactly the same triangles");
    CHECK(clusters > 0, "a building this size is split");

    // Eyes: inside (centre, 1.7 m over the floor), at the door seen from outside, close around it, and far.
    const glm::dvec3 c = (lo + hi) * 0.5, ext = hi - lo;
    const double R0 = glm::length(ext) * 0.5;
    struct Eye { const char* name; glm::dvec3 pos, look; };
    std::vector<Eye> eyes = { { "dentro, centro", glm::dvec3(c.x, lo.y + 1.7, c.z), glm::dvec3(1, 0, 0) },
                              { "dentro, mirando arriba", glm::dvec3(c.x, lo.y + 1.7, c.z), glm::dvec3(0.3, 1, 0) } };
    for (int k = 0; k < 4; ++k) {
        const double a = k * 1.5707963;
        const glm::dvec3 dir(std::cos(a), 0.0, std::sin(a));
        eyes.push_back({ "cerca, fuera", c + dir * (R0 * 0.8) + glm::dvec3(0, 2, 0), -dir });
        eyes.push_back({ "lejos", c + dir * (R0 * 4.0) + glm::dvec3(0, R0, 0), glm::normalize(c - (c + dir * (R0 * 4.0) + glm::dvec3(0, R0, 0))) });
    }
    // What covers: the building's own depth, rasterized on the CPU at 1024×576 (nearest flat distance per pixel), then
    // the engine's map from it (`OcclusionMap`: per 8×8 tile the FARTHEST of those, 128×72, like `DepthPyramid`'s CPU
    // level). Same view, so this is the best the one-frame-late GPU map can do for a still camera.
    auto occlusionFor = [&](const World::ViewCull& v) {
        constexpr int W = 1024, H = 576, D = 8;
        std::vector<float> depth((size_t)W * H, std::numeric_limits<float>::infinity());
        for (const Built& b : built) {
            const auto& P = b.p->positions;
            const auto& I = b.p->indices;
            for (size_t t = 0; t + 2 < I.size(); t += 3) {
                glm::dvec3 s[3];
                bool ok = true;
                for (int k = 0; k < 3; ++k) {
                    const glm::dvec3 r = glm::dvec3(P[I[t + k]]) - v.camPos;
                    const double f = glm::dot(r, v.viewDir);
                    if (f < 0.1) { ok = false; break; }   // crosses the eye plane: not an occluder (conservative)
                    s[k] = glm::dvec3((glm::dot(r, v.right) / (f * v.tanH) * 0.5 + 0.5) * W,
                                      (glm::dot(r, v.up) / (f * v.tanV) * 0.5 + 0.5) * H, 1.0 / f);
                }
                if (!ok) continue;
                const double area = (s[1].x - s[0].x) * (s[2].y - s[0].y) - (s[2].x - s[0].x) * (s[1].y - s[0].y);
                if (std::abs(area) < 1e-12) continue;
                const int x0 = std::max(0, (int)std::floor(std::min({ s[0].x, s[1].x, s[2].x })));
                const int x1 = std::min(W - 1, (int)std::ceil(std::max({ s[0].x, s[1].x, s[2].x })));
                const int y0 = std::max(0, (int)std::floor(std::min({ s[0].y, s[1].y, s[2].y })));
                const int y1 = std::min(H - 1, (int)std::ceil(std::max({ s[0].y, s[1].y, s[2].y })));
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) {
                        const double px = x + 0.5, py = y + 0.5;
                        const double w0 = ((s[1].x - px) * (s[2].y - py) - (s[2].x - px) * (s[1].y - py)) / area;
                        const double w1 = ((s[2].x - px) * (s[0].y - py) - (s[0].x - px) * (s[2].y - py)) / area;
                        const double w2 = 1.0 - w0 - w1;
                        if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0) continue;
                        const float f = (float)(1.0 / (w0 * s[0].z + w1 * s[1].z + w2 * s[2].z));
                        float& d = depth[(size_t)y * W + x];
                        d = std::min(d, f);
                    }
            }
        }
        World::OcclusionMap m;
        m.w = W / D; m.h = H / D;
        m.far.assign((size_t)m.w * m.h, 0.0f);
        for (int j = 0; j < m.h; ++j)
            for (int i = 0; i < m.w; ++i) {
                float mx = 0.0f;
                for (int y = j * D; y < (j + 1) * D; ++y)
                    for (int x = i * D; x < (i + 1) * D; ++x) mx = std::max(mx, depth[(size_t)y * W + x]);
                m.far[(size_t)j * m.w + i] = mx;
            }
        m.camPos = v.camPos; m.viewDir = v.viewDir; m.right = v.right; m.up = v.up; m.tanH = v.tanH; m.tanV = v.tanV;
        return m;
    };
    std::vector<glm::uvec2> ranges;
    double worst = 0.0;
    for (const Eye& e : eyes) {
        auto v = World::ViewCull::make(e.pos, e.look, glm::radians(60.0), 16.0 / 9.0, 1080.0, glm::dvec3(0, 1, 0));
        const World::OcclusionMap occ = occlusionFor(v);
        v.occ = &occ;
        size_t inFrustum = 0, front = 0, seen = 0, cmds = 0;
        const auto t1 = std::chrono::steady_clock::now();
        for (const Built& b : built) {
            if (b.set.empty()) { const size_t n = b.p->indices.size() / 3; inFrustum += n; front += n; seen += n; ++cmds; continue; }
            R::visibleClusterRanges(b.set, [&](size_t i) {
                const R::MeshCluster& k = b.set.clusters[i];
                if (v.sphereOutsideFrustum(glm::dvec3(k.center), k.radius)) return false;
                inFrustum += k.indexCount / 3;
                if (v.coneBackfacing(glm::dvec3(k.coneApex), glm::dvec3(k.coneAxis), k.coneCutoff)) return false;
                front += k.indexCount / 3;
                if (v.sphereOccluded(glm::dvec3(k.center), k.radius)) return false;
                seen += k.indexCount / 3;
                return true;
            }, ranges);
            cmds += ranges.size();
        }
        const double cullMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        worst = std::max(worst, (double)seen / (double)tris);
        std::printf("    %-24s frustum %5.1f %% · + traseras %5.1f %% · + tapados %5.1f %% de los triángulos · %5zu comandos · %.2f ms CPU\n",
                    e.name, 100.0 * inFrustum / tris, 100.0 * front / tris, 100.0 * seen / tris, cmds, cullMs);
    }
    CHECK(worst < 1.0, "from every eye the cluster cull leaves fewer triangles than the whole-object cull");
}

// THE ENGINE DECIDES THE LEVEL (13-12, Andoni: "las casas no deciden lod eso lo hace el motor"): an object that brings
// its own switch sizes is refused, and the engine's threshold moves with the GPU ms of the pass — over budget the
// finest level needs a BIGGER size on screen, under it a smaller one. Same law and constants as `ScenePass`.
static void test_scene_lod_engine_decides() {
    using namespace Haruka::Core::Scene;
    nlohmann::json obj = { { "name", "house" }, { "type", "Model" }, { "flags", nlohmann::json::object() },
                           { "lod", { { "assets", { "a.lod0.glb", "a.lod1.glb" } }, { "thresholds", { 500.0, 120.0 } } } } };
    const auto r = SceneValidator::validate({ { "sceneName", "t" }, { "objects", nlohmann::json::array({ obj }) } });
    CHECK(!r.isValid, "an object that says when to switch its levels is refused");
    obj["lod"].erase("thresholds");
    const auto ok = SceneValidator::validate({ { "sceneName", "t" }, { "objects", nlohmann::json::array({ obj }) } });
    for (const auto& e : ok.errors) std::printf("    validador: %s\n", e.c_str());
    CHECK(ok.isValid, "the same object with only its files is fine");

    namespace R = Haruka::Renderer;
    auto px0 = [](const Haruka::World::Props::LoadController& c) { return Haruka::World::Props::pxThrPx(c.detail, R::ScenePass::kLodPxMin, R::ScenePass::kLodPxMax); };
    Haruka::World::Props::LoadController over, under;
    over.detail = under.detail = 0.564f;
    CHECK(std::abs(px0(over) - 500.0) < 5.0, "it starts where the old fixed 500 px was");
    over.budgetMs = under.budgetMs = 3.0;
    double t = 0.0;
    for (int i = 0; i < 600; ++i, t += 1.0 / 60.0) { over.update(6.0, t); under.update(1.0, t); }
    std::printf("    umbral del nivel fino: con 6 ms de 3 → %.0f px · con 1 ms de 3 → %.0f px\n", px0(over), px0(under));
    CHECK(px0(over) > 500.0 && px0(under) < 500.0, "over budget the finest level waits for a bigger size on screen; under it, sooner");
    CHECK(px0(over) <= R::ScenePass::kLodPxMax + 1e-3 && px0(under) >= R::ScenePass::kLodPxMin - 1e-3, "and it stays in its range");
}


HARUKA_REGISTER_TESTS(
    { "scene_include", test_scene_include },
    { "terrain_pad_object", test_terrain_pad_object },
    { "scene_hinge", test_scene_hinge },
    { "capital_world_objects", test_capital_world_objects },
    { "capital_lod0_cost", test_capital_lod0_cost },
    { "capital_lod0_clusters", test_capital_lod0_clusters },
    { "scene_lod_engine_decides", test_scene_lod_engine_decides },
);
