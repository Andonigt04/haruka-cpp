// ================================================================================================
// LO QUE PISA EL SUELO DOBLA LO QUE CRECE (World/Props/PlantBend.h, gemelo lib/plant_bend.glsl)
//
//  · UNA física para todo: con los datos REALES de cada modelo (`propTreeParams`), una persona tumba la hierba, apenas
//    mueve un arbusto y no mueve un árbol; un camión de 10 t sí dobla el arbusto. Roca/casa: rígidas.
//  · La forma: el pie no se mueve, se dobla HACIA donde empujan, la longitud se conserva y la punta no pasa de ~83°.
//  · Quién pisa: un cuerpo en el suelo sí (con su peso y la gravedad de ese punto), en el aire no; huella y peso de
//    personaje, esfera y caja girada.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>

#include "Haruka/World/Props/PlantBend.h"
#include "Haruka/World/Props/PropCollider.h"

using namespace Haruka::World::Props;

namespace {
// La fracción de flexión de un prototipo real, escalado como lo escala la instancia (alto `sy`, radio `sx`).
float bendOf(const char* proto, float forceN, float sy = 1.0f, float sx = 1.0f) {
    const PropTreeParams tp = propTreeParams(proto);
    return plantBendFraction(forceN, tp.height * sy, tp.trunkR * sx, tp.youngPa);
}
}

void test_plant_bend_one_physics() {
    beginTest("plant_bend_one_physics");
    const float person = 80.0f * 9.81f, truck = 10000.0f * 9.81f;
    // La hierba de la cubierta: baseScale 0,25 (0,3 m de alto, tallo de 5 mm).
    const float grass = bendOf("grass", person, 0.25f, 0.25f);
    const float shrubP = bendOf("shrub", person), shrubT = bendOf("shrub", truck);
    const float treeP = bendOf("conifer", person), treeT = bendOf("conifer", truck);
    std::printf("    b = δ/H · hierba 0,3 m con una persona %.1f · arbusto: persona %.2e, camión %.3f · conífera: persona %.2e, camión %.3f\n",
                grass, shrubP, shrubT, treeP, treeT);
    std::printf("    giro de la punta · hierba %.0f° · arbusto con camión %.1f° · conífera con camión %.2f°\n",
                glm::degrees(plantTipAngle(grass)), glm::degrees(plantTipAngle(shrubT)), glm::degrees(plantTipAngle(treeT)));
    CHECK(glm::degrees(plantTipAngle(grass)) > 75.0f, "una persona tumba la hierba (> 75°)");
    CHECK(glm::degrees(plantTipAngle(shrubP)) < 0.2f, "una persona apenas mueve un arbusto de tronco 0,12 m (< 0,2°)");
    CHECK(glm::degrees(plantTipAngle(shrubT)) > 2.0f, "un camión de 10 t sí lo dobla (> 2°)");
    CHECK(glm::degrees(plantTipAngle(treeP)) < 0.05f, "una persona no mueve un árbol");
    CHECK(treeT < shrubT && shrubT < grass * 1e3f, "más grueso y más alto = más rígido, con la MISMA fórmula");
    // Lo que no es planta: E = 0.
    CHECK(plantBendFraction(1e6f, 2.0f, 0.5f, 0.0f) == 0.0f, "rígido (E = 0): nada lo dobla");
    // La fuerza mínima que ya tumba la hierba (giro > 60°): la memoria exponencial la decide.
    float lo = 0.0f, hi = person;
    for (int i = 0; i < 40; ++i) { const float m = 0.5f * (lo + hi); (glm::degrees(plantTipAngle(bendOf("grass", m, 0.25f, 0.25f))) > 60.0f ? hi : lo) = m; }
    std::printf("    la hierba se ve tumbada (> 60°) desde %.1f N: con τ = 5 s, tras una persona tarda %.0f s en levantarse\n",
                hi, 5.0f * std::log(person / hi));
    CHECK(hi > 1.0f && hi < 200.0f, "la hierba se tumba con fuerzas de una pisada, no con un soplo");
}

void test_plant_bend_shape() {
    beginTest("plant_bend_shape");
    const glm::vec3 root(3.0f, -1.6f, 7.0f);
    const glm::vec3 up = glm::normalize(glm::vec3(0.1f, 1.0f, -0.05f));
    const glm::vec3 push = glm::normalize(glm::cross(up, glm::vec3(0, 0, 1)));   // en el suelo
    const float H = 0.3f, r = 0.005f, E = 1e9f;
    float worstLen = 0.0f; bool towards = true; float tipDeg = 0.0f;
    for (float F : { 0.5f, 5.0f, 50.0f, 800.0f, 1e5f }) {
        for (float s : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
            const glm::vec3 p = root + up * (H * s) + glm::vec3(0.002f, 0.0f, 0.001f) * s;
            const glm::vec3 q = plantBend(p, root, up, push, F, H, r, E);
            worstLen = std::max(worstLen, std::abs(glm::length(q - root) - glm::length(p - root)));
            if (s > 0.0f && glm::dot(q - p, push) <= 0.0f) towards = false;
            if (s == 1.0f) tipDeg = glm::degrees(std::acos(glm::clamp(glm::dot(glm::normalize(q - root), up), -1.0f, 1.0f)));
        }
    }
    std::printf("    longitud conservada hasta %.2e m · con 100 kN la punta queda a %.1f° de la vertical\n", worstLen, tipDeg);
    CHECK(worstLen < 1e-5f, "gira, no estira: la longitud de cada punto a la raíz se conserva");
    CHECK(towards, "todo punto por encima del pie se va HACIA donde empujan");
    CHECK(tipDeg < 84.0f, "satura antes de atravesar el suelo (< 84°)");
    CHECK(glm::length(plantBend(root, root, up, push, 800.0f, H, r, E) - root) == 0.0f, "el pie no se mueve");
}

void test_plant_bend_who_presses() {
    beginTest("plant_bend_who_presses");
    const glm::dvec3 C(0.0), up(0.0, 1.0, 0.0);
    const double R = 1000.0, ground = 12.0, g = 9.81;
    auto alt = [&](const glm::dvec3& p) { return glm::length(p - C) - R; };
    const glm::dvec3 onGround = up * (R + ground);
    GroundPush gp;
    // Personaje: el centro a `radius` sobre el pie; huella = su radio de cápsula.
    CHECK(groundPushFromBody(0, true, 0.9, 0.35, glm::dvec3(0.5), glm::dquat(1, 0, 0, 0), onGround + up * 0.9,
                             glm::dvec3(1.5, 0.3, 0.0), 80.0, up, g, ground, alt, gp), "un personaje de pie pisa");
    std::printf("    personaje: %.0f N, huella %.2f m, avance (%.2f, %.2f, %.2f)\n", gp.forceN, gp.radiusM, gp.velocity.x, gp.velocity.y, gp.velocity.z);
    CHECK(std::abs(gp.forceN - 80.0f * 9.81f) < 0.5f && std::abs(gp.radiusM - 0.35f) < 1e-4f, "su peso y su huella");
    CHECK(std::abs(gp.velocity.y) < 1e-6f, "el avance es tangente al suelo");
    CHECK(!groundPushFromBody(0, true, 0.9, 0.35, glm::dvec3(0.5), glm::dquat(1, 0, 0, 0), onGround + up * 2.5,
                              glm::dvec3(0.0), 80.0, up, g, ground, alt, gp), "saltando (1,6 m en el aire) no pisa");
    // Con otra gravedad (otro planeta), otro peso: la de ese punto, no 9,81.
    groundPushFromBody(0, true, 0.9, 0.35, glm::dvec3(0.5), glm::dquat(1, 0, 0, 0), onGround + up * 0.9,
                       glm::dvec3(0.0), 80.0, up, 1.62, ground, alt, gp);
    CHECK(std::abs(gp.forceN - 80.0f * 1.62f) < 0.1f, "en la Luna pesa lo de la Luna");
    // Caja de 2 × 1 × 4 m girada 90° alrededor de X: su lado de 4 m queda en VERTICAL; la huella es la de 2 × 1.
    const glm::dquat rx = glm::angleAxis(glm::radians(90.0), glm::dvec3(1, 0, 0));
    CHECK(groundPushFromBody(1, false, 2.3, 0.0, glm::dvec3(1.0, 0.5, 2.0), rx, onGround + up * 2.0,
                             glm::dvec3(0.0), 500.0, up, g, ground, alt, gp), "una caja apoyada (de canto) pisa");
    std::printf("    caja de canto: huella %.3f m (círculo de la misma área que 2 × 1 m: %.3f)\n", gp.radiusM, std::sqrt(2.0 / 3.14159265));
    CHECK(std::abs(gp.radiusM - (float)std::sqrt(2.0 / 3.14159265)) < 1e-3f, "huella = área en planta de la caja GIRADA");
    CHECK(!groundPushFromBody(1, false, 2.3, 0.0, glm::dvec3(1.0, 0.5, 2.0), glm::dquat(1, 0, 0, 0), onGround + up * 2.0,
                              glm::dvec3(0.0), 500.0, up, g, ground, alt, gp), "la misma caja tumbada a 2 m de altura (fondo a 1,5 m) no pisa");
    // Una rueda (esfera) rodando: pisa, con peso.
    CHECK(groundPushFromBody(0, false, 0.45, 0.0, glm::dvec3(0.5), glm::dquat(1, 0, 0, 0), onGround + up * 0.46,
                             glm::dvec3(8.0, 0.0, 0.0), 60.0, up, g, ground, alt, gp) && gp.forceN > 0.0f, "una rueda rodando pisa");
}

HARUKA_REGISTER_TESTS(
    { "plant_bend_one_physics", test_plant_bend_one_physics },
    { "plant_bend_shape", test_plant_bend_shape },
    { "plant_bend_who_presses", test_plant_bend_who_presses },
);
