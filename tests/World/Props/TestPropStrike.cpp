// ================================================================================================
// EL HACHAZO Y EL PICAZO SOBRE LOS PROPS SEMBRADOS (PropSystem::strikeAt): el camino entero que usa el juego.
//
//  · Un árbol del registro, a hachazos de 150 J al pie: el primer golpe lo vuelve TROZO plantado (sale del registro
//    como Destroyed, sin collider de prop), los siguientes abren la muesca hasta que cae; tocón + tronco + astillas
//    = la madera del árbol; el tronco acaba tumbado.
//  · Guardar y cargar los trozos (savePieces/loadPieces): mismos trozos, mismas masas, mismo sitio.
//  · Una roca del registro: el hacha no puede; el pico la raja en trozos que suman su masa.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <nlohmann/json.hpp>

#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/World/Props/PropSystem.h"
#include "Haruka/World/Props/InstancedObject.h"

using namespace Haruka;
using namespace Haruka::World;

namespace {
struct FlatGround : Physics::IWorldProvider {
    static constexpr double R = 1.0e6;
    glm::dvec3 center{0.0, -R, 0.0};
    std::vector<Physics::GravBody> grav;
    FlatGround() { const double G = 6.67430e-11, g = 9.81; grav.push_back({ center, g * R * R / G }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return center; }
    double     activePlanetRadius() const override { return R; }
    const std::vector<Physics::GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return 0.0; }
    bool terrainMesh(const glm::dvec3&, double, std::vector<glm::dvec3>& v, std::vector<uint32_t>& t) const override {
        const double H = 100.0;
        v = { { -H, 0, -H }, { H, 0, -H }, { H, 0, H }, { -H, 0, H } };
        t = { 0, 2, 1, 0, 3, 2 };
        return true;
    }
};

Materials::MaterialTable table() {
    Materials::MaterialTable t; std::vector<std::string> err;
    t.load(nlohmann::json::parse(R"({"materials":{
        "stone":{"phase":"solid","densityKgM3":2600,"breakJm2":3000,"dig":{"impactJm3":5e7,"tools":{"pick":110000}}},
        "wood":{"phase":"solid","densityKgM3":600,"dig":{"impactJm3":2e7,"tools":{"axe":60000}}}}})"), err);
    for (const auto& e : err) std::printf("    tabla: %s\n", e.c_str());
    return t;
}

int seedProp(Props::PropSystem& props, const char* name, const glm::dvec3& at, uint32_t seed, const FlatGround& w) {
    auto& reg = props.mutableRegistry();
    Props::InstancedPrototype proto; proto.name = name; proto.meshSeed = 7u;
    const int pi = reg.addPrototype(proto);
    Props::InstancedObject io;
    io.prototype = pi;
    io.dir = glm::vec3(glm::normalize(at - w.center));
    io.heightM = 0.0f; io.scale = 1.0f; io.yaw = 0.0f; io.seed = seed;
    io.state = (uint32_t)Props::InstancedObjectState::Alive;
    reg.addInstance(io);
    return pi;
}

double totalKg(const Props::PieceSet& s) { double kg = 0.0; for (const auto& p : s.pieces()) kg += p.massKg; return kg; }
} // namespace

void test_prop_strike_fells_tree() {
    beginTest("prop_strike_fells_tree");
    Physics::PhysicsEngine eng; FlatGround w; eng.setWorldProvider(&w);
    const Materials::MaterialTable mats = table();
    const auto wood = mats.find("wood"), stone = mats.find("stone");
    Props::PropSystem props;
    seedProp(props, "tree", glm::dvec3(4.0, 0.0, 0.0), 11u, w);
    props.refreshColliders(w.center, FlatGround::R, glm::dvec3(0.0, 1.0, 0.0), &eng);
    const size_t shapesBefore = eng.getPropCones().size() + eng.getPropOBBs().size() + eng.getPropMeshInstances().size();

    // Desde x = 3 hacia +X, a medio metro del suelo: el pie del tronco.
    const glm::dvec3 c(3.4, 0.5, 0.0), dir(1.0, 0.0, 0.0);
    auto s = props.strikeAt(c, 1.2, dir, 150.0, "axe", 1u, wood, stone, w.center, FlatGround::R, nullptr, &eng, &mats);
    CHECK(s.hit && s.wood && !s.broke, "el primer hachazo da en el árbol (madera) y aún no lo tumba");
    CHECK(props.pieces().pieces().size() == 1, "el árbol sembrado es ahora UN trozo");
    CHECK(props.registry().instances()[0].state == (uint32_t)Props::InstancedObjectState::Destroyed,
          "y ha salido del registro (se guarda como roto)");
    const size_t shapesAfter = eng.getPropCones().size() + eng.getPropOBBs().size() + eng.getPropMeshInstances().size();
    CHECK(shapesBefore > 0 && shapesAfter == 0, "sus colliders de prop se quitan: lo choca su trozo");
    const auto* first = props.pieces().find(s.piece);
    CHECK(first && first->wood.rooted, "el trozo está plantado");
    const double kg0 = first ? first->massKg + s.removedM3 * 600.0 : 0.0;   // la madera entera, antes del primer golpe

    double chipsM3 = s.removedM3;
    int blows = 1;
    while (!s.broke && blows < 200) {
        s = props.strikeAt(c, 1.2, dir, 150.0, "axe", 1u + (uint32_t)blows, wood, stone, w.center, FlatGround::R, nullptr, &eng, &mats);
        if (!s.hit) break;
        chipsM3 += s.removedM3; ++blows;
    }
    const double kg1 = totalKg(props.pieces());
    std::printf("    %d hachazos de 150 J; trozos %zu; madera %.2f kg = trozos %.2f + astillas %.2f\n",
                blows, props.pieces().pieces().size(), kg0, kg1, chipsM3 * 600.0);
    CHECK(s.broke && props.pieces().pieces().size() == 2, "a fuerza de hachazos se separa: tocón y árbol");
    CHECK(blows >= 3 && blows < 200, "no cae de un golpe ni nunca");
    CHECK(std::abs(kg1 + chipsM3 * 600.0 - kg0) < 1e-6 * kg0, "tocón + árbol + astillas = la madera del árbol");

    for (int i = 0; i < 12 * 60; ++i) {
        eng.advance(1.0 / 60.0);
    }
    const Props::Piece* fallen = nullptr;
    for (const auto& p : props.pieces().pieces()) if (!p.wood.rooted) fallen = &p;
    CHECK(fallen != nullptr, "uno de los dos ya no está plantado");
    if (fallen) {
        const auto& t = fallen->wood.segs[0];
        const glm::dvec3 axis = glm::normalize(fallen->body->orientation * (t.b - t.a));
        std::printf("    tras 12 s: eje del tronco · arriba = %.2f, velocidad %.3f m/s\n", axis.y, glm::length(fallen->body->velocity));
        CHECK(std::abs(axis.y) < 0.35, "el árbol acaba tumbado (sin empujón: apoya solo en la bisagra de la V)");
        // Cae hacia la BOCA de la muesca: se golpeó desde −X, así que su centro acaba del lado de quien talaba.
        std::printf("    centro del árbol caído en x = %.2f (el pie está en x = 4)\n", fallen->body->position.x);
        CHECK(fallen->body->position.x < 3.5, "cae hacia el lado de la muesca, no al azar");
    }

    // GUARDAR Y CARGAR: lo mismo, en el mismo sitio.
    const nlohmann::json saved = props.savePieces();
    std::vector<std::pair<double, glm::dvec3>> before;
    for (const auto& p : props.pieces().pieces()) before.push_back({ p.massKg, p.body->position });
    CHECK(props.loadPieces(nlohmann::json::parse(saved.dump()), &eng, &mats), "se cargan");
    const auto& after = props.pieces().pieces();
    bool same = after.size() == before.size();
    for (size_t i = 0; same && i < after.size(); ++i)
        same = std::abs(after[i].massKg - before[i].first) < 1e-9 * before[i].first &&
               glm::length(after[i].body->position - before[i].second) < 1e-6;
    std::printf("    guardado: %zu trozos, %zu bytes de JSON\n", after.size(), saved.dump().size());
    CHECK(same, "guardar y cargar: mismos trozos, mismas masas, mismo sitio");
    CHECK(after.size() == 2 && (after[0].wood.rooted != after[1].wood.rooted), "el tocón sigue plantado y el árbol suelto");
}

void test_prop_strike_splits_rock() {
    beginTest("prop_strike_splits_rock");
    Physics::PhysicsEngine eng; FlatGround w; eng.setWorldProvider(&w);
    const Materials::MaterialTable mats = table();
    const auto wood = mats.find("wood"), stone = mats.find("stone");
    Props::PropSystem props;
    seedProp(props, "rock", glm::dvec3(0.0, 0.0, 3.0), 21u, w);
    props.refreshColliders(w.center, FlatGround::R, glm::dvec3(0.0, 1.0, 0.0), &eng);

    const glm::dvec3 c(0.0, 0.4, 1.8), dir(0.0, 0.0, 1.0);
    auto axe = props.strikeAt(c, 1.5, dir, 2000.0, "axe", 1u, wood, stone, w.center, FlatGround::R, nullptr, &eng, &mats);
    CHECK(!axe.hit, "el hacha no puede con la piedra");
    const double kg0 = totalKg(props.pieces());
    CHECK(props.pieces().pieces().size() == 1 && kg0 > 0.0, "pero la roca ya es un trozo (quieto mientras esté entera)");

    auto s = props.strikeAt(c, 1.5, dir, 2000.0, "pick", 2u, wood, stone, w.center, FlatGround::R, nullptr, &eng, &mats);
    double dustM3 = s.removedM3;
    int blows = 1;
    while (s.hit && !s.broke && blows < 20) {
        s = props.strikeAt(c, 1.5, dir, 2000.0, "pick", 2u + (uint32_t)blows, wood, stone, w.center, FlatGround::R, nullptr, &eng, &mats);
        dustM3 += s.removedM3; ++blows;
    }
    const double kg1 = totalKg(props.pieces());
    std::printf("    roca de %.1f kg: %d picazos de 2000 J → %zu trozos, %.1f kg + polvo %.2f kg\n",
                kg0, blows, props.pieces().pieces().size(), kg1, dustM3 * 2600.0);
    CHECK(s.hit && s.broke && props.pieces().pieces().size() >= 2, "el pico la raja en trozos");
    CHECK(std::abs(kg1 + dustM3 * 2600.0 - kg0) < 1e-6 * kg0, "trozos + polvo = la roca");
}

HARUKA_REGISTER_TESTS(
    { "prop_strike_fells_tree", test_prop_strike_fells_tree },
    { "prop_strike_splits_rock", test_prop_strike_splits_rock },
);
