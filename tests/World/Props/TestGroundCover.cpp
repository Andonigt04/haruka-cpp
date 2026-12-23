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
#include <map>
#include <set>
#include <tuple>

#include "Haruka/World/Planet/Biomes.h"
#include "Haruka/World/Props/GroundCover.h"
#include "Haruka/World/Terrain/CubeSphere.h"

using namespace Haruka::World;
using namespace Haruka::World::Props;

void test_ground_cover_plan() {
    beginTest("ground_cover_plan");
    GroundCoverPlanInput in;
    in.planetR = 6371000.0;
    in.camPos = glm::normalize(glm::dvec3(0.2, 0.95, -0.1)) * (in.planetR + 101.7);
    in.groundM = 100.0;
    in.px.focalPx = 935.0f; in.px.widthM = 0.03f; in.px.thrPx = 2.0f; in.px.tallM = 0.27f;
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
    CHECK(c.reachM == a.reachM && c.threads < a.threads, "con menos detalle, menos hilos y el MISMO alcance: solo hay menos");

    // LOS BLOQUES SON LAS CELDAS: desplegados, ninguna repetida y ninguna que falte (contra una a una, a mano).
    {
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> got;
        size_t twice = 0, blocks = 0; bool fits = true;
        for (const GroundCoverWork& w : a.work) {
            const uint32_t lg = w.faceK >> 28, s = 1u << lg;
            if (((w.faceK >> 3) & 0x1FFFFFFu) != 0u) continue;   // las tandas siguientes de la misma celda
            blocks += lg > 0; fits = fits && (lg == 0 || w.threads * s * s <= 64u);
            for (uint32_t y = 0; y < s; ++y) for (uint32_t x = 0; x < s; ++x) twice += !got.insert({ { w.cx + x, w.cy + y }, w.threads }).second;
        }
        const glm::dvec3 rel = in.camPos, u = glm::normalize(rel);
        const double Rg = in.planetR + in.groundM, cd = 2.0 / std::ldexp(1.0, in.level);
        Haruka::Tools::PlanetFace f0; double lx, ly; Terrain::dirToCubeFaceClosed(u, f0, lx, ly);
        const int cx0 = (int)std::floor((lx + 1.0) / cd), cy0 = (int)std::floor((ly + 1.0) / cd);
        size_t missing = 0, few = 0, looked = 0;
        for (int dy = -260; dy <= 260; ++dy) for (int dx = -260; dx <= 260; ++dx) {
            const glm::dvec3 d = Terrain::cubeFaceToDir(f0, -1.0 + (cx0 + dx + 0.5) * cd, -1.0 + (cy0 + dy + 0.5) * cd) * Rg - rel;
            const double dh = glm::length(d - u * glm::dot(d, u));
            const uint32_t need = pxGroupThreads(in.px, in.perGroup, (float)dh);
            if (need == 0) continue;
            ++looked;
            const auto it = got.find({ (uint32_t)(cx0 + dx), (uint32_t)(cy0 + dy) });
            if (it == got.end()) ++missing; else few += it->second < need;
        }
        std::printf("    %zu celdas en %zu tandas (%zu bloques) · faltan %zu de %zu · con menos hilos de los suyos %zu\n", got.size(), a.work.size(), blocks, missing, looked, few);
        CHECK(twice == 0 && missing == 0 && few == 0 && looked > 10000, "los bloques despliegan exactamente las celdas, con sus hilos");
        CHECK(fits && a.work.size() * 4 < got.size(), "y caben en su tanda: menos de una por cada cuatro celdas");
    }
    // LO QUE CUESTA EL DETALLE: la pendiente que supone el lazo (`GroundCover::init`).
    {
        auto cost = [&](float thr) {   // ms de la partida del 23-12 con un tercio de la vuelta a la vista y media tierra con hierba
            GroundCoverPlanInput q = in; q.px.thrPx = thr;
            const GroundCoverPlan p = planGroundCover(q);
            double inst = 0.0;
            const double cellA = 1.19 * 1.19;
            for (double d = 0.5; d < p.reachM; d += 0.5) inst += 6.2832 * d * 0.5 / cellA * std::min(pxCount(q.px, in.perGroup, (float)d), (float)in.perGroup);
            return 0.46 + (0.88 * (double)p.threads + 1.02 * 0.5 * inst) / 3.0 / 1e5;
        };
        const double lo = cost(2.6f), hi = cost(1.4f), slope = std::log(hi / lo) / std::log(2.6 / 1.4);
        std::printf("    %.2f ms a 2,6 px · %.2f ms a 1,4 px: ~ 1/umbral^%.2f\n", lo, hi, slope);
        CHECK(slope > 0.85 && slope < 1.55, "los ms crecen como supone el lazo (1,2)");
    }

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

// ================================================================================================
// LA CUBIERTA NO VA Y VIENE POR GIRAR LA CABEZA (partida del 23-12: de 228 m a 17 y a 60). El lazo de verdad contra un prado
// de mentira: 10 s de cara a la hierba y 10 s de espaldas. La contraprueba es el lazo sin memoria.
// ================================================================================================
void test_ground_cover_loop() {
    beginTest("ground_cover_loop");
    const double slope = 1.2 * std::log(8.0 / 0.6);
    auto run = [&](bool memory, double trueSlope, double& worst, double& settled, int& swings) {
        LoadController L; L.budgetMs = 2.0; L.detail = 0.5f; if (memory) L.costPerDetail = slope;
        worst = 0.0; swings = 0; double sum = 0.0; int n = 0; float lo = 1.0f, hi = 0.0f;
        for (int i = 0; i < 60 * 240; ++i) {
            const double now = i / 60.0; const bool away = std::fmod(now, 20.0) > 10.0;
            const double full = 0.45 + 1.55 * std::exp(trueSlope * (L.detail - 0.5)), ms = away ? 0.45 + 0.1 * (full - 0.45) : full;
            L.update(ms, now, false, 0.0);
            if (now < 40.0) continue;
            if (!away) { worst = std::max(worst, ms); sum += ms; ++n; }
            lo = std::min(lo, L.detail); hi = std::max(hi, L.detail);
        }
        settled = sum / n; swings = (int)std::lround(100.0 * (hi - lo));
    };
    for (double t : { 0.7, 1.0, 1.2 }) {   // que el coste de verdad crezca algo menos o algo más de lo supuesto
        double w0, s0, w1, s1; int d0, d1;
        run(false, slope * t, w0, s0, d0); run(true, slope * t, w1, s1, d1);
        std::printf("    pendiente x%.1f: antes hasta %.1f ms (media %.1f), el detalle baila %d %% · ahora %.1f ms (%.1f), %d %%\n", t, w0, s0, d0, w1, s1, d1);
        CHECK(w1 < 2.6 && d1 < 8, "al volver a mirar la hierba no hay pico ni salto");
        CHECK(s1 > 1.5 && s1 < 2.2, "y usa su presupuesto");
        CHECK(d0 > 3 * d1, "contraprueba: sin memoria sí bailaba");
    }
}

HARUKA_REGISTER_TESTS(
    { "ground_cover_loop", test_ground_cover_loop },
    { "ground_cover_plan", test_ground_cover_plan },
    { "ground_cover_layer_gpu", test_ground_cover_layer_gpu },
);
