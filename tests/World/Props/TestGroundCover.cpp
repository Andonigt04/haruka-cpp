// ================================================================================================
// LA CUBIERTA DEL SUELO, PARTE DE CPU (World/Props/GroundCover.h). La de GPU: TestGroundCoverGPU.cpp.
//
//  · El plan: grupos solo dentro del alcance, sin repetir, lo cercano primero, igual en dos llamadas.
//  · Los parámetros de una capa: el `when` de la hierba de Survival se vuelve máscara de biomas, con su semilla.
//  · La regla de CPU (gemela del compute): sin `when` ni mancha es `coverage`; con ellas, multiplica.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <set>
#include <tuple>

#include "Haruka/World/Planet/Biomes.h"
#include "Haruka/World/Props/GroundCover.h"

using namespace Haruka::World;
using namespace Haruka::World::Props;

void test_ground_cover_plan() {
    beginTest("ground_cover_plan");
    GroundCoverPlanInput in;
    in.planetR = 6371000.0;
    in.camPos = glm::normalize(glm::dvec3(0.2, 0.95, -0.1)) * (in.planetR + 101.7);
    in.groundM = 100.0;
    in.px.focalPx = 935.0f; in.px.widthM = 0.03f; in.px.thrPx = 2.0f; in.px.widenMax = 3.5f;
    in.level = groundCoverLevel(in.planetR, 1.0);
    in.perGroup = 30;
    const GroundCoverPlan a = planGroundCover(in), b = planGroundCover(in);
    std::set<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>> seen;
    bool dup = false;
    for (const GroundCoverWork& w : a.work) dup = dup || !seen.insert({ w.cx, w.cy, w.faceK & 7u, w.faceK >> 3 }).second;
    bool same = a.work.size() == b.work.size();
    for (size_t i = 0; same && i < a.work.size(); ++i)
        same = a.work[i].cx == b.work[i].cx && a.work[i].cy == b.work[i].cy && a.work[i].faceK == b.work[i].faceK && a.work[i].threads == b.work[i].threads;
    std::printf("    alcance %.1f m · %u grupos · %zu tandas · %llu hilos\n", a.reachM, a.groups, a.work.size(), (unsigned long long)a.threads);
    CHECK(a.groups > 1000 && !a.clipped, "a 2 px planifica miles de grupos de ~1 m sin llegar al tope");
    CHECK(!dup, "ninguna tanda se repite");
    CHECK(same, "el plan es determinista");
    CHECK(a.work.front().threads >= a.work.back().threads, "lo cercano primero (y con más hilos que lo lejano)");
    in.px.thrPx = 6.0f;
    const GroundCoverPlan c = planGroundCover(in);
    CHECK(c.reachM < a.reachM && c.threads < a.threads, "con menos detalle, menos alcance y menos hilos");

    // EL RADIO ES EL DEL PLANETA, no el de la Tierra: en uno de 600 km, celdas de ~1 m igual y el mismo alcance.
    GroundCoverPlanInput moon = in;
    moon.px.thrPx = 2.0f;
    moon.planetR = 600000.0;
    moon.camPos = glm::normalize(glm::dvec3(0.2, 0.95, -0.1)) * (moon.planetR + 101.7);
    moon.level = groundCoverLevel(moon.planetR, 1.0);
    const GroundCoverPlan m = planGroundCover(moon);
    const double cellMoon = moon.planetR * 1.5707963267948966 / std::ldexp(1.0, moon.level);
    std::printf("    planeta de 600 km: nivel %d (celda %.2f m; Tierra nivel %d) · %u grupos (Tierra %u)\n",
                moon.level, cellMoon, in.level, m.groups, a.groups);
    CHECK(moon.level < in.level && cellMoon > 0.7 && cellMoon < 1.5, "en otro planeta la retícula sale de SU radio (~1 m)");
    // La celda se redondea a una potencia de 2 por cara (Tierra 1,19 m, aquí 0,90 m): se compara SUPERFICIE, no grupos.
    const double cellEarth = in.planetR * 1.5707963267948966 / std::ldexp(1.0, in.level);
    const double areaRatio = (m.groups * cellMoon * cellMoon) / (a.groups * cellEarth * cellEarth);
    std::printf("    superficie planificada, luna / Tierra: %.3f\n", areaRatio);
    CHECK(std::fabs(areaRatio - 1.0) < 0.1, "y cubre la misma superficie alrededor de la cámara");
    GroundCoverPlanInput none = in; none.planetR = 0.0;
    CHECK(planGroundCover(none).work.empty(), "sin radio de planeta no hay plan (nada de suponer la Tierra)");
}

void test_ground_cover_layer_gpu() {
    beginTest("ground_cover_layer_gpu");
    PropLayer L;
    L.name = "grass"; L.mesh = "grass"; L.density = 0.7f; L.buryM = 0.2f; L.clumpM = 80.0f; L.scaleMin = 0.6f; L.scaleMax = 1.2f;
    L.when = "biome == pradera || biome == sabana || biome == matorral || biome == mediterraneo || biome == bosque || biome == taiga";
    const CoverLayerGpu g = makeCoverLayer(L, 1234u, 6);
    using Planet::Biome;
    CHECK((g.ids.x >> (int)Biome::Grassland & 1u) && (g.ids.x >> (int)Biome::TemperateForest & 1u) && !(g.ids.x >> (int)Biome::Desert & 1u),
          "el when de la hierba de Survival se vuelve máscara de biomas");
    CHECK(g.ids.y == 6u && g.ids.z == (1234u ^ (uint32_t)(6 * 7919)), "la sal es la capa y la mancha usa la semilla del scatter de CPU");
    CHECK(g.dens == glm::vec4(0.7f, 0.2f, 0.6f, 1.2f), "densidad, buryM y escala pasan tal cual");

    // La regla: sin `when` ni mancha es `coverage`; con la mancha, la multiplica por `clumpFactor` del scatter de CPU.
    PropLayer plain; plain.tempMin = 5.0f; plain.tempMax = 20.0f; plain.feather = 3.0f;
    const CoverLayerGpu gp = makeCoverLayer(plain, 1234u, 6);
    Planet::FieldSample fs; fs.humidity = 0.5f; fs.tempC = 21.0f;
    const glm::vec3 dir = glm::normalize(glm::vec3(0.3f, 0.9f, 0.1f));
    const float cpu = coverLayerRule(plain, gp, fs.humidity, fs.tempC, 0.1f, 300.0f, dir, 6371000.0);
    CHECK(std::fabs(cpu - plain.coverage(fs, 0.1f)) < 1e-6f, "sin when ni mancha, la regla es coverage");
    PropLayer clumped = plain; clumped.clumpM = 40.0f;
    const CoverLayerGpu gc = makeCoverLayer(clumped, 1234u, 6);
    const float withClump = coverLayerRule(clumped, gc, fs.humidity, fs.tempC, 0.1f, 300.0f, dir, 6371000.0);
    CHECK(std::fabs(withClump - plain.coverage(fs, 0.1f) * clumped.clumpFactor(dir, 6371000.0, 1234u, 6)) < 1e-6f,
          "con mancha, la misma mancha que el scatter de CPU");
}

HARUKA_REGISTER_TESTS(
    { "ground_cover_plan", test_ground_cover_plan },
    { "ground_cover_layer_gpu", test_ground_cover_layer_gpu },
);
