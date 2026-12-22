// ================================================================================================
// EL VIENTO SOBRE LA VEGETACIÓN (World/Props/WindSway.h, gemelo lib/wind_sway.glsl)
//
//  · Hacia donde sopla: cualquier planta, con cualquier giro, se dobla a favor del viento (antes, con el balanceo en
//    el espacio local del prototipo, cada una hacia un lado).
//  · Sin cámara: la misma planta, vista desde dos cámaras a kilómetros (con el salto del módulo por medio), se mueve igual.
//  · Las rachas VIAJAN con el viento: el campo en (p + v·dt, t + dt) es el de (p, t).
//  · El pie no se mueve, y con más viento se dobla más.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <random>

#include "Haruka/World/Props/WindSway.h"

using namespace Haruka::World::Props;

namespace {
const double kR = 6371000.0;
const glm::dvec3 kUp = glm::normalize(glm::dvec3(0.3, 0.9, -0.2));
}

void test_wind_sway_downwind() {
    beginTest("wind_sway_downwind");
    const glm::dvec3 east = glm::normalize(glm::cross(kUp, glm::dvec3(0, 0, 1)));
    const glm::vec3 wind = glm::vec3(east * 8.0);
    const glm::dvec3 cam = kUp * (kR + 101.7);
    const WindFrame w = windFrame(wind, cam, kUp, 1234.5);
    std::mt19937 rng(7); std::uniform_real_distribution<float> U(-40.0f, 40.0f);
    int against = 0; float minAlong = 1e9f;
    for (int i = 0; i < 5000; ++i) {
        const glm::vec3 root(U(rng), U(rng) * 0.05f, U(rng));
        // La vertical de la planta: la del suelo, inclinada hasta ~15° (ladera); su giro alrededor ya no importa.
        const glm::vec3 up = glm::normalize(glm::vec3(kUp) + 0.25f * glm::vec3(U(rng), U(rng), U(rng)) / 40.0f);
        const glm::vec3 d = windSway(w, root, up, 0.4f, 10.0f + i * 0.01f);
        const float along = glm::dot(d, glm::vec3(east));
        against += along <= 0.0f; minAlong = std::min(minAlong, along);
    }
    std::printf("    5000 plantas con 8 m/s: %d contra el viento · el que menos se dobla a favor %.4f m\n", against, minAlong);
    CHECK(against == 0, "todas se doblan a favor del viento");
    CHECK(glm::length(windSway(w, glm::vec3(3, 0, 2), glm::vec3(kUp), 0.0f, 5.0f)) == 0.0f, "el pie (altura 0) no se mueve");
    const WindFrame w2 = windFrame(wind * 2.0f, cam, kUp, 1234.5);
    CHECK(glm::length(windSway(w2, glm::vec3(3, 0, 2), glm::vec3(kUp), 0.4f, 5.0f)) >
          glm::length(windSway(w, glm::vec3(3, 0, 2), glm::vec3(kUp), 0.4f, 5.0f)), "con más viento se dobla más");
}

void test_wind_sway_camera_free() {
    beginTest("wind_sway_camera_free");
    const glm::dvec3 east = glm::normalize(glm::cross(kUp, glm::dvec3(0, 0, 1)));
    const glm::dvec3 north = glm::cross(east, kUp);
    const glm::vec3 wind = glm::vec3(east * 6.0 + north * 3.0);
    const glm::dvec3 root = kUp * (kR + 100.0);
    float worst = 0.0f;
    // Cámaras a 1,7 m y a varios cientos de metros (el módulo de 512 m salta entre ellas).
    const glm::dvec3 cams[] = { root + kUp * 1.7, root + east * 300.0 + kUp * 1.7, root - north * 777.0 + east * 41.3 + kUp * 30.0 };
    for (double t : { 0.0, 37.25, 5000.5 }) {
        glm::vec3 ref(0.0f);
        for (int c = 0; c < 3; ++c) {
            const WindFrame w = windFrame(wind, cams[c], kUp, t);
            const glm::vec3 d = windSway(w, glm::vec3(root - cams[c]), glm::vec3(kUp), 0.5f, (float)t);
            if (c == 0) ref = d; else worst = std::max(worst, glm::length(d - ref));
        }
    }
    std::printf("    la misma planta desde 3 cámaras: mayor diferencia %.2e m\n", worst);
    CHECK(worst < 2e-4f, "la planta se mueve igual la mire quien la mire (anclado al mundo, no a la cámara)");
}

void test_wind_sway_gusts_travel() {
    beginTest("wind_sway_gusts_travel");
    const glm::dvec3 east = glm::normalize(glm::cross(kUp, glm::dvec3(0, 0, 1)));
    const double v = 7.0;
    const glm::vec3 wind = glm::vec3(east * v);
    const glm::dvec3 cam = kUp * (kR + 101.7);
    float worst = 0.0f, spread = 0.0f, gmin = 1e9f, gmax = -1e9f;
    for (int i = 0; i < 400; ++i) {
        const glm::vec3 p(i * 0.37f - 70.0f, 0.0f, (i % 13) * 1.1f);
        const double t0 = 100.0, dt = 2.5;
        const float g0 = windGust(windFrame(wind, cam, kUp, t0), p);
        const float g1 = windGust(windFrame(wind, cam, kUp, t0 + dt), p + glm::vec3(east * (v * dt)));
        worst = std::max(worst, std::fabs(g1 - g0));
        gmin = std::min(gmin, g0); gmax = std::max(gmax, g0);
    }
    spread = gmax - gmin;
    std::printf("    racha entre %.2f y %.2f · la misma racha 17,5 m más allá 2,5 s después: diferencia %.2e\n", gmin, gmax, worst);
    CHECK(spread > 0.5f, "hay rachas (la fuerza varía por el campo)");
    CHECK(worst < 1e-3f, "las rachas viajan con el viento, a su velocidad");
}

HARUKA_REGISTER_TESTS(
    { "wind_sway_downwind", test_wind_sway_downwind },
    { "wind_sway_camera_free", test_wind_sway_camera_free },
    { "wind_sway_gusts_travel", test_wind_sway_gusts_travel },
);
