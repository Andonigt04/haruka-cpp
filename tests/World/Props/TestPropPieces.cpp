// ================================================================================================
// LOS TROZOS COMO CUERPOS (World/Props/PropPieces.h): lo que se rompe cae, rueda y se apoya, con la física de verdad
// (Jolt) y el suelo plano de los tests de física.
//
//  · Un árbol de 10 m talado al pie: el tocón sigue plantado, el árbol cae con la masa de su madera, vuelca hacia la
//    muesca, acaba TUMBADO en el suelo y quieto.
//  · Una roca partida a picazos: dos trozos con la masa de la roca, los dos apoyados en el suelo y quietos.
//  · Sin la herramienta de ese material, nada; un golpe al aire, nada.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <nlohmann/json.hpp>

#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/World/Props/PropPieces.h"

using namespace Haruka::World;

namespace {
struct FlatGround : Haruka::Physics::IWorldProvider {
    static constexpr double R = 1.0e6;
    glm::dvec3 center{0.0, -R, 0.0};
    std::vector<Haruka::Physics::GravBody> grav;
    FlatGround() { const double G = 6.67430e-11, g = 9.81; grav.push_back({ center, g * R * R / G }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return center; }
    double     activePlanetRadius() const override { return R; }
    const std::vector<Haruka::Physics::GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return 0.0; }
    bool terrainMesh(const glm::dvec3&, double, std::vector<glm::dvec3>& v, std::vector<uint32_t>& t) const override {
        const double H = 100.0;
        v = { { -H, 0, -H }, { H, 0, -H }, { H, 0, H }, { -H, 0, H } };
        t = { 0, 2, 1, 0, 3, 2 };
        return true;
    }
};

// Los números del juego (Survival materials.json).
Materials::MaterialTable table() {
    Materials::MaterialTable t; std::vector<std::string> err;
    t.load(nlohmann::json::parse(R"({"materials":{
        "stone":{"phase":"solid","densityKgM3":2600,"breakJm2":3000,"dig":{"impactJm3":5e7,"tools":{"pick":110000}}},
        "wood":{"phase":"solid","densityKgM3":600,"dig":{"impactJm3":2e7,"tools":{"axe":60000}}}}})"), err);
    for (const auto& e : err) std::printf("    tabla: %s\n", e.c_str());
    return t;
}

double lowestY(const Props::Piece& p) {
    double y = 1e300;
    if (p.kind == Props::Piece::Kind::Rock) {
        for (const auto& v : Materials::convexVertices(p.rock)) y = std::min(y, p.toWorld(v).y);
    } else {
        for (const auto& s : p.wood.segs) for (double t : { s.t0, s.t1 }) y = std::min(y, p.toWorld(s.at(t)).y - s.radiusAt(t));
    }
    return y;
}
} // namespace

void test_prop_pieces_tree_falls() {
    beginTest("prop_pieces_tree_falls");
    Haruka::Physics::PhysicsEngine eng; FlatGround g; eng.setWorldProvider(&g);
    const auto mats = table();
    Props::PieceSet set; set.setPhysics(&eng); set.setMaterials(&mats);
    const auto wood = mats.find("wood");
    const Materials::WoodPiece tree = Materials::woodFromCones({ { 0, 0, 0 }, { 0, 4, 0 }, { 0, 7, 0 } },
        { { 0, 10, 0 }, { 0, 5.5, 3 }, { 0, 8, -2 } }, { 0.15, 0.06, 0.04 }, { 0.05, 0.02, 0.015 }, true);
    const uint32_t id = set.addWood(tree, wood, glm::dvec3(0.0), glm::dquat(1, 0, 0, 0));
    CHECK(id != 0 && set.find(id)->body->anchored, "el árbol plantado es un cuerpo anclado");
    const double m0 = set.find(id)->massKg;
    CHECK(std::abs(m0 - Materials::woodVolumeM3(tree) * 600.0) < 1e-9, "masa = volumen de su madera × 600 kg/m³");

    // Hachazos de 100 J al pie, desde +x (el leñador está en +x).
    Props::PieceSet::HitOutcome r; int blows = 0;
    const double y = 0.5, rr = tree.segs[0].radiusAt(0.05);
    for (blows = 1; blows <= 50; ++blows) {
        r = set.hit(glm::dvec3(rr, y, 0.0), glm::dvec3(-1, 0, 0), 100.0, "axe", 1);
        if (r.broke) break;
    }
    CHECK(r.broke && r.created.size() == 2, "se separa en tocón y árbol");
    const Props::Piece* stump = set.find(r.created[0]);
    const Props::Piece* fallen = set.find(r.created[1]);
    CHECK(stump && stump->body->anchored && fallen && !fallen->body->anchored, "el tocón sigue plantado, el árbol queda suelto");
    const double notch = Materials::notchCutVolumeM3(2.0 * rr) * 600.0;
    std::printf("    %d hachazos · árbol %.1f kg + tocón %.1f kg + astillas %.2f kg = %.1f kg (antes %.1f)\n",
                blows, fallen->massKg, stump->massKg, notch, fallen->massKg + stump->massKg + notch, m0);
    CHECK(std::abs(fallen->massKg + stump->massKg + notch - m0) < 1e-6 * m0, "la masa se conserva: trozos + astillas de la muesca = el árbol");

    const uint32_t fid = fallen->id;
    for (int i = 0; i < 60 * 12; ++i) eng.advance(1.0 / 60.0);   // 12 s
    fallen = set.find(fid);
    const glm::dvec3 axis = fallen->body->orientation * glm::dvec3(0, 1, 0);
    const double speed = glm::length(fallen->body->velocity);
    const glm::dvec3 top = fallen->toWorld(fallen->wood.segs[0].b);
    std::printf("    tras 12 s: eje·arriba %.2f, centro a %.2f m, copa en (%.1f, %.1f, %.1f), velocidad %.3f m/s, suelo más bajo %.3f\n",
                std::abs(axis.y), fallen->body->position.y, top.x, top.y, top.z, speed, lowestY(*fallen));
    CHECK(std::abs(axis.y) < 0.35, "acaba TUMBADO (el tronco casi horizontal)");
    CHECK(top.x > 5.0, "cae hacia el lado de la muesca (el del leñador, +x)");
    CHECK(speed < 0.05, "y quieto");
    CHECK(lowestY(*fallen) > -0.05, "sin hundirse en el suelo");
}

void test_prop_pieces_rock_splits() {
    beginTest("prop_pieces_rock_splits");
    Haruka::Physics::PhysicsEngine eng; FlatGround g; eng.setWorldProvider(&g);
    const auto mats = table();
    Props::PieceSet set; set.setPhysics(&eng); set.setMaterials(&mats);
    const Materials::ConvexPiece rock = Materials::convexBox({ 0.3, 0.2, 0.25 });
    uint32_t id = set.addRock(rock, mats.find("stone"), glm::dvec3(0.0, 0.2, 0.0), glm::dquat(1, 0, 0, 0));
    for (int i = 0; i < 120; ++i) eng.advance(1.0 / 60.0);   // se asienta
    const double m0 = set.find(id)->massKg;
    CHECK(std::abs(m0 - 0.12 * 2600.0) < 1e-6, "masa = 0,12 m³ (0,6 × 0,4 × 0,5) × 2600 kg/m³");
    std::printf("    roca asentada: suelo más bajo %.3f m\n", lowestY(*set.find(id)));
    CHECK(std::abs(lowestY(*set.find(id))) < 0.05, "la roca se apoya en el suelo por su casco");

    // Wrong tool / al aire: nada.
    CHECK(!set.hit(glm::dvec3(0.0, 0.4, 0.0), glm::dvec3(0, -1, 0), 120.0, "axe", 1).hit, "con un hacha la piedra no se rompe");
    CHECK(!set.hit(glm::dvec3(5.0, 0.4, 0.0), glm::dvec3(0, -1, 0), 120.0, "pick", 1).hit, "un golpe al aire no da en nada");

    Props::PieceSet::HitOutcome r; int n = 0;
    for (n = 1; n <= 50; ++n) {
        const Props::Piece* p = set.find(id);
        const glm::dvec3 top = p->body->position + glm::dvec3(0.0, 0.2, 0.0);   // centro de la cara de arriba
        r = set.hit(top, glm::dvec3(0, -1, 0), 120.0, "pick", 7);
        if (r.broke) break;
    }
    CHECK(r.broke && r.created.size() == 2, "a picazos se parte en dos");
    double ms = 0.0; for (uint32_t c : r.created) ms += set.find(c)->massKg;
    std::printf("    %d picazos → %zu trozos, %.2f kg (antes %.2f)\n", n, r.created.size(), ms, m0);
    CHECK(std::abs(ms - m0) < 1e-6 * m0, "los trozos suman la masa de la roca");

    for (int i = 0; i < 60 * 6; ++i) eng.advance(1.0 / 60.0);
    for (uint32_t c : r.created) {
        const auto* p = set.find(c);
        std::printf("    trozo %u: %.1f kg, suelo más bajo %.3f m, velocidad %.3f m/s\n", c, p->massKg, lowestY(*p), glm::length(p->body->velocity));
        CHECK(std::abs(lowestY(*p)) < 0.05 && glm::length(p->body->velocity) < 0.05, "cada trozo apoyado en el suelo y quieto");
    }
}

HARUKA_REGISTER_TESTS(
    { "prop_pieces_tree_falls", test_prop_pieces_tree_falls },
    { "prop_pieces_rock_splits", test_prop_pieces_rock_splits },
);
