// ================================================================================================
// INSTANCIAS QUE SIGUEN UNA DENSIDAD CONTINUA (World/Props/InstanceDensity.h, paso 6 de docs/guides/MATERIALES.md)
//
//  · Con densidad d se ve la parte que toca (d / (1 − fade)), sin patrón: el umbral de cada una es un hash suyo.
//  · Sin cortes: al bajar la densidad cada instancia se ENCOGE de forma continua; ningún salto mayor que el paso / fade.
//  · Recorriendo el mundo, una mancha de clima no deja un borde: el peso de cada instancia es continuo en el espacio.
//  · Lo que aguanta encima: con nieve del campo de suelo por encima de `buryM`, la hierba se va; un árbol (buryM 0), no.
//  · Y la capa lee y escribe `buryM` en su JSON.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "Haruka/World/Props/InstanceDensity.h"
#include "Haruka/World/Props/PropLayer.h"
#include "Haruka/World/Materials/GroundField.h"
#include "Haruka/World/Materials/MaterialTable.h"

using namespace Haruka::World::Props;
using namespace Haruka::World::Materials;

void test_instance_density_fraction() {
    beginTest("instance_density_fraction");
    constexpr int N = 200000;
    std::vector<float> thr(N);
    for (int i = 0; i < N; ++i) thr[i] = instanceThreshold(0x9e3779b9u * (uint32_t)i + 17u);
    float lo = 1.0f, hi = 0.0f;
    for (float t : thr) { lo = std::min(lo, t); hi = std::max(hi, t); }
    CHECK(lo >= 0.0f && hi < 1.0f - kInstanceFade, "el umbral cae en [0, 1 − fade)");
    float worst = 0.0f;
    for (float d : { 0.1f, 0.3f, 0.5f, 0.7f, 0.85f }) {
        int seen = 0, whole = 0;
        for (float t : thr) { const float w = instanceWeight(d, t); seen += w > 0.0f; whole += w >= 1.0f; }
        const float wantSeen = d / (1.0f - kInstanceFade), wantWhole = (d - kInstanceFade) / (1.0f - kInstanceFade);
        worst = std::max({ worst, std::fabs(seen / float(N) - wantSeen), std::fabs(whole / float(N) - std::max(0.0f, wantWhole)) });
    }
    std::printf("    peor desvío de la parte que se ve: %.4f\n", worst);
    CHECK(worst < 0.005f, "con densidad d se ve d / (1 − fade), y entera (d − fade) / (1 − fade)");
    int full = 0;
    for (float t : thr) full += instanceWeight(1.0f, t) >= 1.0f;
    CHECK(full == N, "con densidad 1, todas enteras");
}

void test_instance_density_no_cut() {
    beginTest("instance_density_no_cut");
    // Bajando la densidad de 1 a 0 a pasos de 0,001: ninguna instancia salta más que paso / fade.
    const float step = 0.001f;
    float worst = 0.0f;
    for (uint32_t s = 0; s < 5000; ++s) {
        const float t = instanceThreshold(s * 2654435761u);
        float prev = instanceWeight(1.0f, t);
        for (float d = 1.0f - step; d >= 0.0f; d -= step) {
            const float w = instanceWeight(d, t);
            worst = std::max(worst, std::fabs(w - prev));
            prev = w;
        }
    }
    std::printf("    mayor salto de una instancia por paso de 0,001: %.5f (cota %.5f)\n", worst, step / kInstanceFade);
    CHECK(worst <= step / kInstanceFade + 1e-5f, "al bajar la densidad, cada instancia se encoge: nunca se corta");

    // Por el MUNDO: una capa con banda de temperatura y mancha, recorrida en una línea de 2 km. Un CORTE da el mismo salto
    // por pequeño que sea el paso; una pendiente, un salto proporcional al paso. Se mide con pasos de 4 m y de 1 m (por
    // debajo de ~0,4 m la dirección en float del scatter ya no distingue puntos en la Tierra).
    PropLayer L; L.tempMin = 5.0f; L.tempMax = 20.0f; L.feather = 4.0f; L.clumpM = 40.0f; L.clumpAmount = 0.7f; L.density = 0.9f;
    const double R = 6.371e6;
    const glm::dvec3 a = glm::normalize(glm::dvec3(0.3, 0.9, 0.2)), side = glm::normalize(glm::cross(a, glm::dvec3(0, 0, 1)));
    auto densityAt = [&](double m) {
        const glm::vec3 dir = glm::vec3(glm::normalize(a + side * (m / R)));
        Haruka::World::Planet::FieldSample fs; fs.humidity = 0.5f; fs.tempC = -5.0f + 0.02f * (float)m;   // de −5 a 35 °C
        return instanceDensity(L.coverage(fs, 0.1f) * L.clumpFactor(dir, R, 7u, 3), L.density, 0.0f, 0.0f);
    };
    auto worstJump = [&](double stepM) {
        float w = 0.0f, prev = densityAt(0.0);
        for (double m = stepM; m <= 2000.0; m += stepM) { const float d = densityAt(m); w = std::max(w, std::fabs(d - prev)); prev = d; }
        return w;
    };
    const float j4 = worstJump(4.0), j1 = worstJump(1.0);
    std::printf("    mayor salto de la densidad: %.4f con pasos de 4 m · %.4f con pasos de 1 m (×%.1f)\n", j4, j1, j4 / j1);
    CHECK(j1 < 0.15f && j4 / j1 > 2.5f, "recorriendo el mundo la densidad no salta: ni el borde del clima ni la mancha cortan");
}

void test_instance_density_buried() {
    beginTest("instance_density_buried");
    CHECK(instanceBuried(0.2f, 0.0f) == 1.0f && instanceBuried(0.2f, 0.05f) == 1.0f, "sin nada encima (o poco), nada cambia");
    CHECK(instanceBuried(0.2f, 0.2f) == 0.0f && instanceBuried(0.2f, 1.0f) == 0.0f, "con buryM encima, ya no se ve");
    CHECK(instanceBuried(0.0f, 5.0f) == 1.0f, "con buryM 0 no le afecta lo que haya encima");
    float prev = 1.0f; bool mono = true;
    for (float t = 0.0f; t <= 0.3f; t += 0.001f) { const float b = instanceBuried(0.2f, t); mono = mono && b <= prev + 1e-6f; prev = b; }
    CHECK(mono, "y se pierde de forma continua y monótona según crece el espesor");

    // EL CAMPO DE VERDAD: nieva en un sitio frío; la hierba (buryM 0,2) se va, el árbol (buryM 0) se queda.
    MaterialTable T; std::vector<std::string> e;
    T.load(nlohmann::json::parse(R"({ "materials": {
        "snow":  { "phase": "granular", "densityKgM3": 300, "reposeDeg": 40,
                   "transitions": [ { "var": "tempC", "above": 0, "becomes": "water", "ratePerHour": 0.01 } ] },
        "water": { "phase": "liquid", "densityKgM3": 1000 } } })"), e);
    GroundField f;
    GroundField::Config c; c.planetRadiusM = 6371000.0; c.cellLevel = 12; c.stepS = 60; c.timeScale = 36; c.snowMaterial = T.find("snow"); c.snowfallMPerHour = 0.05;
    c.startColdC = -100.0;   // sin manto de partida: que la nieve sea la que cae
    f.configure(c, &T,
        [](const glm::dvec3&, double t, const GroundField::ClimateSample&) { GroundField::SkySample s; s.tempC = -8.0f; s.snow = t < 4 * 3600.0 ? 1.0f : 0.0f; return s; },
        [](const glm::dvec3&) { GroundField::ClimateSample s; s.tempC = -8.0f; s.humidity = 0.6f; return s; });
    const glm::dvec3 dir = glm::normalize(glm::dvec3(0.1, 0.95, 0.2));
    const uint64_t cell = f.cellOf(dir);
    f.touch(cell, 0);
    float grassBefore = -1.0f, grassAfter = -1.0f, treeAfter = -1.0f, thick = 0.0f;
    for (int h = 0; h <= 4; ++h) {
        f.advance(h * 3600.0, 1u << 20);
        thick = f.coverAt(dir).thicknessM;
        const float g = instanceDensity(1.0f, 1.0f, 0.2f, thick);
        if (h == 0) grassBefore = g;
        grassAfter = g; treeAfter = instanceDensity(1.0f, 1.0f, 0.0f, thick);
    }
    std::printf("    4 h nevando: %.2f m de nieve · hierba %.2f → %.2f · árbol %.2f\n", thick, grassBefore, grassAfter, treeAfter);
    CHECK(grassBefore > 0.99f && thick > 0.2f && grassAfter == 0.0f, "con la nieve del campo encima, la hierba desaparece");
    CHECK(treeAfter == 1.0f, "y lo que no le afecta lo de encima sigue entero");
}

void test_instance_density_layer_json() {
    beginTest("instance_density_layer_json");
    PropLayerTable t;
    const auto j = nlohmann::json::parse(R"({ "propLayers": [ { "name": "hierba", "mesh": "grass", "buryM": 0.2 },
                                                              { "name": "arbol", "mesh": "tree" } ] })");
    t = PropLayerTable::fromJSON(j);
    CHECK(t.layers.size() == 2 && std::fabs(t.layers[0].buryM - 0.2f) < 1e-6f && t.layers[1].buryM == 0.0f,
          "la capa lee buryM (0 si no lo dice)");
    const auto back = PropLayerTable::fromJSON(nlohmann::json{ { "propLayers", t.toJSON() } });
    CHECK(back.layers.size() == 2 && std::fabs(back.layers[0].buryM - 0.2f) < 1e-6f, "y lo vuelve a escribir");
}

HARUKA_REGISTER_TESTS(
    { "instance_density_fraction", test_instance_density_fraction },
    { "instance_density_no_cut", test_instance_density_no_cut },
    { "instance_density_buried", test_instance_density_buried },
    { "instance_density_layer_json", test_instance_density_layer_json },
);
