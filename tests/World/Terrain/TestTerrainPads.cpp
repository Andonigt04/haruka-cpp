// ================================================================================================
// PLATAFORMAS (`TerrainPads`): el suelo allanado bajo lo construido.
//
// Lo que tiene que cumplirse, y su contraprueba:
//   · dentro del polígono, la cota EXACTA (al milímetro) — contraprueba: el terreno de debajo NO
//     es plano (si lo fuera, "plano dentro" pasaría sin plataforma);
//   · fuera del margen, el terreno INTACTO (bit a bit);
//   · el borde es CONTINUO (sin escalón entre dos muestras de 5 cm);
//   · el índice (grupos + celdas) no pierde ninguna plataforma: se compara contra recorrer TODAS a
//     mano, en miles de puntos de un asentamiento de 2 000 casas;
//   · el orden: donde dos se pisan, manda la última.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/Terrain/TerrainPads.h"
#include "Haruka/World/Terrain/TerrainPadObject.h"
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <random>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

using namespace Haruka::World::Terrain;

namespace {

constexpr double kR = 6371000.0;

glm::dvec3 dirAt(double latDeg, double lonDeg) {
    const double la = glm::radians(latDeg), lo = glm::radians(lonDeg);
    return glm::dvec3(std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo));
}
// Un punto a (e, n) metros del centro por el plano tangente (luego normalizado).
glm::dvec3 offset(const glm::dvec3& c, double e, double n) {
    glm::dvec3 E, N; tangentFrame(c, E, N);
    return glm::normalize(c + (E * e + N * n) / kR);
}
// Un terreno que NO es plano: 3 m de ondulación cada ~25 m.
float hill(const glm::dvec3& d) {
    return (float)(200.0 + 3.0 * std::sin(d.x * 1.6e6) * std::cos(d.z * 1.3e6));
}
TerrainPad squarePad(const glm::dvec3& c, double half, double heightM, double margin, double turnDeg = 0.0) {
    TerrainPad p;
    p.center = c; tangentFrame(c, p.east, p.north);
    const double a = glm::radians(turnDeg);
    const glm::dvec2 corners[4] = { { -half, -half }, { half, -half }, { half, half }, { -half, half } };
    for (int i = 0; i < 4; ++i)
        p.poly[i] = glm::dvec2(corners[i].x * std::cos(a) - corners[i].y * std::sin(a),
                               corners[i].x * std::sin(a) + corners[i].y * std::cos(a));
    p.count = 4; p.heightM = heightM; p.marginM = margin;
    return p;
}

// Referencia SIN índice: cada plataforma de la lista, en orden, con la misma fórmula escrita aparte
// (sobre los structs, en double) — si el índice se deja una, o el empaquetado redondea mal, se separan.
double reference(const std::vector<TerrainPad>& pads, const glm::dvec3& dir, double h) {
    for (const TerrainPad& p : pads) {
        const glm::dvec3 q = dir - glm::normalize(p.center);
        const double lx = kR * glm::dot(q, p.east), ly = kR * glm::dot(q, p.north);
        // Distancia euclidea al poligono, con raiz (la referencia no tiene por que evitarla).
        bool inside = true; double dist = 1e30;
        for (int i = 0; i < p.count; ++i) {
            const glm::dvec2 a = p.poly[i], b = p.poly[(i + 1) % p.count], e = b - a, w(lx - a.x, ly - a.y);
            if (e.x * w.y - e.y * w.x < 0.0) inside = false;
            const double t = std::clamp(glm::dot(w, e) / glm::dot(e, e), 0.0, 1.0);
            dist = std::min(dist, glm::length(w - e * t));
        }
        if (inside) dist = 0.0;
        if (dist >= p.marginM) continue;
        const double s = 1.0 - (dist / p.marginM) * (dist / p.marginM);
        h += (p.heightM + p.slope.x * lx + p.slope.y * ly - h) * (s * s);
    }
    return h;
}

} // namespace

void test_terrain_pads_flat_inside() {
    const glm::dvec3 c = dirAt(-41.0, 130.22);
    TerrainPads pads; pads.setRadius(kR);
    pads.addGroup({ squarePad(c, 20.0, 205.0, 6.0, 17.0) });

    double maxIn = 0.0, spreadUnder = 0.0, maxOut = 0.0, maxStep = 0.0;
    float lo = 1e9f, hi = -1e9f;
    for (int j = -60; j <= 60; ++j)
        for (int i = -60; i <= 60; ++i) {
            const double e = i * 0.5, n = j * 0.5;
            const glm::dvec3 d = offset(c, e, n);
            const float h0 = hill(d), h = pads.apply(d, kR, h0);
            // Dentro (el cuadrado de 20 m girado 17°: el círculo inscrito de 19 m es seguro).
            if (e * e + n * n < 19.0 * 19.0) {
                maxIn = std::max(maxIn, std::abs((double)h - 205.0));
                lo = std::min(lo, h0); hi = std::max(hi, h0);
            }
            // Fuera del margen (más allá de la diagonal + 6 m): intacto, BIT A BIT.
            if (e * e + n * n > (20.0 * 1.4143 + 6.01) * (20.0 * 1.4143 + 6.01) && h != h0) maxOut = 1.0;
        }
    spreadUnder = hi - lo;
    // Continuidad: una línea radial cruzando el borde a pasos de 5 cm.
    float prev = pads.apply(offset(c, 0.0, 0.0), kR, hill(offset(c, 0.0, 0.0)));
    for (int k = 1; k <= 800; ++k) {
        const glm::dvec3 d = offset(c, k * 0.05 * 0.8, k * 0.05 * 0.6);
        const float h = pads.apply(d, kR, hill(d));
        maxStep = std::max(maxStep, (double)std::abs(h - prev));
        prev = h;
    }
    std::printf("    dentro |h-205| max %.4f m (terreno debajo varia %.2f m) · fuera tocado %s · escalon max %.4f m / 5 cm\n",
                maxIn, spreadUnder, maxOut > 0.0 ? "SI" : "no", maxStep);
    CHECK(spreadUnder > 2.0, "CONTRAPRUEBA: el terreno de debajo NO es plano (si no, 'plano dentro' no prueba nada)");
    CHECK(maxIn < 1e-3, "dentro de la plataforma el suelo esta a su cota (mm)");
    CHECK(maxOut == 0.0, "fuera del margen el terreno queda intacto, bit a bit");
    // 5 m de desnivel en 6 m de margen: pendiente maxima de (1-x²)² = 1,54·5/6 ≈ 1,3 → ~7 cm por paso.
    CHECK(maxStep < 0.1, "el borde es continuo: sin escalon entre muestras de 5 cm");
}

void test_terrain_pads_index_matches_bruteforce() {
    // Un asentamiento de 2 000 casas en ~2 km, giradas, con cotas distintas; parte se solapa.
    const glm::dvec3 c = dirAt(-41.0, 130.22);
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> U(-1000.0, 1000.0), A(0.0, 90.0), S(3.0, 12.0), H(190.0, 240.0);
    std::vector<TerrainPad> list;
    for (int k = 0; k < 2000; ++k)
        list.push_back(squarePad(offset(c, U(rng), U(rng)), S(rng), H(rng), 4.0, A(rng)));
    // Una plaza grande encima de todo (lo grande también entra en muchas celdas).
    list.push_back(squarePad(offset(c, 100.0, -50.0), 150.0, 215.0, 20.0, 5.0));
    // Rampas (formas con pendiente) entre ellas: el índice y el empaquetado las llevan igual.
    for (int k = 0; k < 40; ++k) {
        TerrainPad r = squarePad(offset(c, U(rng), U(rng)), S(rng) * 3.0, H(rng), 6.0, A(rng));
        r.slope = { U(rng) * 1e-4, U(rng) * 1e-4 };   // hasta ±10 %
        list.push_back(r);
    }
    TerrainPads pads; pads.setRadius(kR);
    pads.addGroup(list);
    // Otro grupo lejos (no debe influir aquí, y el índice tiene que saltarlo).
    pads.addGroup({ squarePad(dirAt(10.0, -20.0), 50.0, 999.0, 5.0) });

    std::uniform_real_distribution<double> P(-1100.0, 1100.0);
    double maxErr = 0.0; int touched = 0;
    for (int k = 0; k < 20000; ++k) {
        const glm::dvec3 d = offset(c, P(rng), P(rng));
        const float h0 = hill(d);
        const float h = pads.apply(d, kR, h0);
        const double ref = reference(list, d, (double)h0);
        maxErr = std::max(maxErr, std::abs((double)h - ref));
        if (h != h0) ++touched;
    }
    std::printf("    %zu plataformas · 20 000 puntos · %d allanados · |indice - fuerza bruta| max %.5f m\n",
                pads.padCount(), touched, maxErr);
    CHECK(touched > 2000, "CONTRAPRUEBA: una buena parte de los puntos cae en alguna plataforma");
    // El empaquetado en float (ejes, lados) cuesta micras a 1 km del centro; 1 mm es margen de sobra.
    CHECK(maxErr < 1e-3, "el indice por celdas da lo mismo que recorrer todas las plataformas (mm)");
}

void test_terrain_pads_order_and_remove() {
    const glm::dvec3 c = dirAt(5.0, 5.0);
    TerrainPads pads; pads.setRadius(kR);
    const uint64_t r0 = pads.revision();
    const int g = pads.addGroup({ squarePad(c, 30.0, 100.0, 5.0), squarePad(c, 10.0, 120.0, 5.0) });
    const float hIn = pads.apply(c, kR, 50.0f);
    const float hOuterRing = pads.apply(offset(c, 22.0, 0.0), kR, 50.0f);
    std::printf("    centro %.3f (la ultima, 120) · anillo %.3f (la primera, 100)\n", hIn, hOuterRing);
    CHECK(std::abs(hIn - 120.0f) < 1e-3f, "donde dos se pisan manda la ultima");
    CHECK(std::abs(hOuterRing - 100.0f) < 1e-3f, "fuera de la pequena manda la grande");
    CHECK(pads.revision() != r0, "anadir cambia la revision (los nodos se rehacen)");
    pads.removeGroup(g);
    CHECK(pads.empty() && pads.apply(c, kR, 50.0f) == 50.0f, "quitar el grupo devuelve el terreno");
    CHECK(pads.caps().empty(), "sin grupos no hay casquetes que invalidar");
}

// UNA RAMPA (13-12, el puerto de la capital: del muelle a la ciudad hay que subir): una forma con pendiente. Dentro, el
// suelo es el PLANO `heightM + slope·(x, y)` (mm), no la cota llana — contraprueba: la misma forma sin pendiente se separa
// metros; fuera del margen, intacto; el borde, continuo. Y como objeto de una escena (`slope` en sus ejes x/z, girado
// con él): `padFromProperties` la deja apuntando a donde dice el objeto.
void test_terrain_pads_ramp() {
    const glm::dvec3 c = dirAt(-41.0, 130.22);
    TerrainPad ramp = squarePad(c, 60.0, 201.0, 4.0, 25.0);   // sobre el terreno de prueba (~200 m)
    ramp.slope = { 0.08, -0.02 };   // 8 % de subida hacia el este, 2 % de bajada hacia el norte
    TerrainPads pads; pads.setRadius(kR);
    pads.addGroup({ ramp });
    glm::dvec3 E, N; tangentFrame(c, E, N);
    double maxIn = 0.0, flatGap = 0.0, maxStep = 0.0;
    bool outTouched = false;
    for (int j = -100; j <= 100; ++j)
        for (int i = -100; i <= 100; ++i) {
            const double e = i * 0.9, n = j * 0.9;
            const glm::dvec3 d = offset(c, e, n);
            const float h0 = hill(d), h = pads.apply(d, kR, h0);
            const double lx = kR * glm::dot(d - c, E), ly = kR * glm::dot(d - c, N);
            if (e * e + n * n < 58.0 * 58.0) {
                maxIn = std::max(maxIn, std::abs((double)h - (201.0 + 0.08 * lx - 0.02 * ly)));
                flatGap = std::max(flatGap, std::abs((double)h - 201.0));
            }
            if (e * e + n * n > (60.0 * 1.4143 + 4.01) * (60.0 * 1.4143 + 4.01) && h != h0) outTouched = true;
        }
    float prev = pads.apply(c, kR, hill(c));
    for (int k = 1; k <= 1600; ++k) {   // de dentro afuera, cruzando el borde, a pasos de 5 cm
        const glm::dvec3 d = offset(c, k * 0.05 * 0.6, k * 0.05 * 0.8);
        const float h = pads.apply(d, kR, hill(d));
        maxStep = std::max(maxStep, (double)std::abs(h - prev));
        prev = h;
    }
    std::printf("    rampa: dentro |h - plano| max %.4f m · contra la cota llana se separa %.2f m · fuera tocado %s · escalon max %.4f m / 5 cm\n",
                maxIn, flatGap, outTouched ? "SI" : "no", maxStep);
    CHECK(flatGap > 3.0, "CONTRAPRUEBA: la rampa no es la plataforma llana (se separa metros)");
    CHECK(maxIn < 2e-3, "dentro de la rampa el suelo es su plano (mm)");
    CHECK(!outTouched, "fuera del margen el terreno queda intacto");
    CHECK(maxStep < 0.25, "el borde de la rampa es continuo");

    // Como objeto: girado 90° (su x mira al norte del mapa), `slope` [0.1, 0] sube hacia donde mira su x.
    const glm::dvec3 planetC(0.0), pos = c * kR;
    glm::dvec3 up = c;
    const glm::dvec3 X = N, Z = glm::cross(X, up);   // ejes del objeto: x = norte, y = arriba, z = x × arriba
    const glm::dquat q = glm::quat_cast(glm::dmat3(X, up, Z));
    const nlohmann::json props = { { "heightM", 5.0 }, { "marginM", 3.0 }, { "slope", { 0.1, 0.0 } },
                                   { "polygon", { { -20.0, -20.0 }, { 20.0, -20.0 }, { 20.0, 20.0 }, { -20.0, 20.0 } } } };
    const TerrainPad op = padFromProperties(pos, q, planetC, props);
    TerrainPads p2; p2.setRadius(kR); p2.addGroup({ op });
    const float hN = p2.apply(offset(c, 0.0, 10.0), kR, 0.0f), hE = p2.apply(offset(c, 10.0, 0.0), kR, 0.0f);
    std::printf("    como objeto girado: 10 m al norte %.3f m · 10 m al este %.3f m (centro 5)\n", hN, hE);
    CHECK(std::abs(hN - 6.0f) < 2e-3f && std::abs(hE - 5.0f) < 2e-3f, "la pendiente de un objeto sube hacia donde mira su x");
}

// THE REAL CAPITAL (13-12: 3 300 shapes in one group; RenderDoc showed the water VS, the terrain FS and the node
// compute spending most of the frame in `harukaTerrainPads`, and perf 26 % of the CPU in `apply`). What each point
// pays is the length of its cell's list (each entry = up to 8 edges in fp64). Measured on the real shapes, at points
// over the city: entries per point (mean / p99 / max), ns per `apply`, and the index against walking EVERY shape in
// order (it must not lose one, nor change the ground by more than float rounding).
namespace {
// The list length the index hands to the point `dir` (the same lookup as `apply`, over the packed layout).
uint32_t padsVisited(const std::vector<float>& w, const glm::dvec3& dir, double radiusM) {
    auto U = [&](size_t i) { uint32_t u; std::memcpy(&u, &w[i], 4); return u; };
    uint32_t total = 0;
    for (uint32_t g = 0, ng = U(0); g < ng; ++g) {
        const size_t G = 4 + 20 * (size_t)g;
        const glm::dvec3 c((double)w[G] + (double)w[G + 3], (double)w[G + 1] + (double)w[G + 4], (double)w[G + 2] + (double)w[G + 5]);
        const glm::dvec3 q = dir - c;
        const double lx = radiusM * (q.x * (double)w[G + 6] + q.y * (double)w[G + 7] + q.z * (double)w[G + 8]);
        const double ly = radiusM * (q.x * (double)w[G + 9] + q.y * (double)w[G + 10] + q.z * (double)w[G + 11]);
        const double fx = (lx - (double)w[G + 12]) / (double)w[G + 14], fy = (ly - (double)w[G + 13]) / (double)w[G + 14];
        const uint32_t nx = U(G + 15), ny = U(G + 16);
        if (fx < 0.0 || fy < 0.0 || fx >= (double)nx || fy >= (double)ny) continue;
        total += U(U(G + 17) + 2u * ((uint32_t)fy * nx + (uint32_t)fx) + 1u);
    }
    return total;
}
} // namespace

void test_terrain_pads_capital_cost() {
    namespace fs = std::filesystem;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../../Survival").lexically_normal();
    const fs::path scenePath = root / "scenes/main.scene", objFile = root / "assets/settlements/capital/objects.json";
    if (!fs::exists(scenePath) || !fs::exists(objFile)) { std::printf("    (sin capital o escena: se salta)\n"); return; }
    glm::dvec3 PC(0.0);
    double R = kR;
    {
        std::ifstream sf(scenePath);
        const nlohmann::json s = nlohmann::json::parse(sf, nullptr, false);
        for (const auto& o : s["objects"])
            if (o.value("type", "") == "Planet" && o.contains("surface")) {
                PC = { o["position"][0], o["position"][1], o["position"][2] };
                if (o.contains("scale")) R = std::max({ o["scale"][0].get<double>(), o["scale"][1].get<double>(), o["scale"][2].get<double>() });
                break;
            }
    }
    // The capital's file alone, as a scene that includes it (what the game loads).
    const fs::path tmp = fs::temp_directory_path() / "haruka_pads_capital.scene";
    { std::ofstream o(tmp); o << nlohmann::json{ { "objects", { { { "name", "capital" }, { "include", objFile.string() } } } } }.dump(); }
    std::vector<TerrainPad> list;
    std::string err;
    padsFromSceneFile(tmp.string(), PC, list, &err);
    fs::remove(tmp);
    CHECK(list.size() > 1000, "the capital's shapes load (thousands)");
    if (list.size() < 10) return;
    const double Rf = (double)(float)R;   // the game passes the radius through float (Planet.cpp)
    TerrainPads pads; pads.setRadius(Rf);
    const auto tb0 = std::chrono::steady_clock::now();
    pads.addGroup(list);
    const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tb0).count();

    // Points: around the shapes' own centres (where the city is: what the camera sees most) and uniform over the whole.
    std::mt19937 rng(11);
    glm::dvec3 lo(1e30), hi(-1e30);
    for (const TerrainPad& p : list) { lo = glm::min(lo, p.center); hi = glm::max(hi, p.center); }
    std::uniform_int_distribution<size_t> pick(0, list.size() - 1);
    std::uniform_real_distribution<double> J(-60.0, 60.0), U01(0.0, 1.0);
    std::vector<glm::dvec3> pts;
    for (int k = 0; k < 60000; ++k) {
        if (k % 3 == 2) pts.push_back(glm::normalize(lo + (hi - lo) * glm::dvec3(U01(rng), U01(rng), U01(rng))));
        else {
            const TerrainPad& p = list[pick(rng)];
            pts.push_back(glm::normalize(p.center + (p.east * J(rng) + p.north * J(rng)) / Rf));
        }
    }
    std::vector<uint32_t> visits;
    visits.reserve(pts.size());
    double sum = 0.0;
    for (const auto& d : pts) { visits.push_back(padsVisited(pads.packed(), d, Rf)); sum += visits.back(); }
    std::vector<uint32_t> sorted = visits;
    std::sort(sorted.begin(), sorted.end());
    const double mean = sum / (double)visits.size();
    const uint32_t p99 = sorted[sorted.size() * 99 / 100], mx = sorted.back();

    volatile float sink = 0.0f;
    const auto t0 = std::chrono::steady_clock::now();
    for (int rep = 0; rep < 3; ++rep)
        for (const auto& d : pts) sink = sink + pads.apply(d, Rf, 50.0f);
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / (3.0 * (double)pts.size());

    // Against every shape in order (the reference above uses `kR`: its own copy with this radius).
    double maxErr = 0.0, floorSum = 0.0;   // floor: the shapes that DO reach the point (dist < margin): no index can go below
    int touched = 0;
    for (size_t k = 0; k < pts.size(); k += 3) {
        const glm::dvec3& d = pts[k];
        double h = 50.0;
        for (const TerrainPad& p : list) {
            const glm::dvec3 q = d - glm::normalize(p.center);
            const double lx = Rf * glm::dot(q, p.east), ly = Rf * glm::dot(q, p.north);
            bool inside = true; double dist = 1e30;
            for (int i = 0; i < p.count; ++i) {
                const glm::dvec2 a = p.poly[i], b = p.poly[(i + 1) % p.count], e = b - a, w(lx - a.x, ly - a.y);
                if (e.x * w.y - e.y * w.x < 0.0) inside = false;
                const double t = std::clamp(glm::dot(w, e) / glm::dot(e, e), 0.0, 1.0);
                dist = std::min(dist, glm::length(w - e * t));
            }
            if (inside) dist = 0.0;
            const double m = std::max(p.marginM, 0.01);
            if (dist >= m) continue;
            floorSum += 1.0;
            const double s = 1.0 - (dist / m) * (dist / m);
            h += (p.heightM + p.slope.x * lx + p.slope.y * ly - h) * (s * s);
        }
        const float hi2 = pads.apply(d, Rf, 50.0f);
        if (hi2 != 50.0f) ++touched;
        maxErr = std::max(maxErr, std::abs((double)hi2 - h));
    }
    // Adding ONE small shape (`PlanetarySystem` flattens with single-shape groups) must not index the capital again:
    // the main thread publishes it. And the capital's ground stays the same after adding and removing it.
    TerrainPad small = list.front();
    small.center = glm::normalize(list.front().center + list.front().east * (5000.0 / Rf));
    const auto ta0 = std::chrono::steady_clock::now();
    const int gSmall = pads.addGroup({ small });
    const double addMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ta0).count();
    pads.removeGroup(gSmall);
    double afterErr = 0.0;
    {
        TerrainPads fresh; fresh.setRadius(Rf); fresh.addGroup(list);
        for (size_t k = 0; k < pts.size(); k += 7)
            afterErr = std::max(afterErr, (double)std::abs(fresh.apply(pts[k], Rf, 50.0f) - pads.apply(pts[k], Rf, 50.0f)));
    }
    const double floorMean = floorSum / (double)((pts.size() + 2) / 3);
    std::printf("    capital: %zu shapes · build %.1f ms · %zu packed words (%.2f MB) · add one small group after it %.2f ms\n",
                list.size(), buildMs, pads.packed().size(), pads.packed().size() * 4.0 / 1e6, addMs);
    std::printf("    shapes evaluated per point: mean %.2f (floor: %.2f reach it) · p99 %u · max %u · CPU %.0f ns/apply · |index - all in order| max %.5f m (%d of %zu points flattened)\n",
                mean, floorMean, p99, mx, ns, maxErr, touched, (pts.size() + 2) / 3);
    CHECK(touched > 1000, "CONTRAPRUEBA: many points fall on some shape");
    CHECK(maxErr < 2e-3, "the index gives the same ground as walking every shape in order (mm)");
    // Clamps (13-12, before the fix: mean 45, p99 = max 96, 1 596 ns/apply, a 210 m cell holding whole boxes).
    // The floor (shapes that DO reach a point) is 1.7: half-median cells + exact touch + covered-drop give ~2.5.
    CHECK(mean < 1.6 * floorMean, "a point evaluates few shapes more than those that reach it");
    CHECK(mx <= 12, "no point evaluates dozens of shapes");
    CHECK(pads.packed().size() * 4 < 8u * 1024u * 1024u, "the index stays small (< 8 MB)");
    CHECK(addMs < 3.0, "adding a small group does not index the capital again (main thread)");
    CHECK(afterErr == 0.0, "after adding and removing a group the capital's ground is bit-identical");
}

// ── MANY GROUPS: A CITY AND ITS ROADS (18-12) ───────────────────────────────────────────────────
// Each `RoadSystem` road is its own group: the capital + its roads were 143 groups, and every point walked all of
// them (fp64 projection + division each) — `v5.gen` 25-83 ms of GPU per frame in game, `apply` 36 % of the jobs'
// CPU. The ZONES (`buildZones`) hand the point only the groups whose reach covers its cell, in the same order.
// Clamps: the ground is BIT-identical to walking every group (`applyAllGroups`), and a point looks at few groups.
// EL RELIEVE DIBUJADO (`TerrainRelief.h`): cresta, valle y cortado hacen lo que dice su línea; fuera, el suelo de antes bit a bit;
// las plataformas van encima; y la rejilla no pierde ningún tramo (contra los mismos tramos sin rejilla: una celda enorme).
void test_terrain_relief() {
    const glm::dvec3 c = glm::normalize(glm::dvec3(-0.4, -0.3, 0.8));
    glm::dvec3 E, N; tangentFrame(c, E, N);
    auto at = [&](double e, double n) { return glm::normalize(c + (E * e + N * n) / kR); };
    auto line = [&](ReliefKind k, double e0, double n0, double e1, double n1, double h, double w) {
        ReliefStroke s; s.kind = k; s.widthM = w; s.heightA = s.heightB = h;
        const glm::dvec3 A = at(e0, n0), B = at(e1, n1);
        s.center = glm::normalize(A + B); tangentFrame(s.center, s.east, s.north);
        s.a = glm::dvec2(glm::dot(A - s.center, s.east), glm::dot(A - s.center, s.north)) * kR;
        s.b = glm::dvec2(glm::dot(B - s.center, s.east), glm::dot(B - s.center, s.north)) * kR;
        return s;
    };
    const float g = 300.0f;
    {   // cresta de 2 800 m sobre 300: su línea levanta montaña, su pie no, y es escarpada
        TerrainPads p; p.setRadius(kR);
        p.addRelief({ line(ReliefKind::Ridge, -30000, 0, 30000, 0, 2800.0, 15000.0) });
        double top = 0.0, mean = 0.0, steep = 0.0; int n = 0; bool below = false, same = true;
        for (double e = -20000; e <= 20000; e += 97) {
            const double h = p.apply(at(e, 0), kR, g); top = std::max(top, h); mean += h; ++n; below |= h < g;
            steep = std::max(steep, std::abs(p.apply(at(e + 10, 0), kR, g) - h) / 10.0);
            same &= p.apply(at(e, 19000), kR, g) == g && p.apply(at(e, -19000), kR, g) == g;
        }
        std::printf("    cresta: cumbre %.0f m, media de la línea %.0f, pendiente máxima %.2f\n", top, mean / n, steep);
        CHECK(top > 2000.0 && top < 3600.0 && mean / n > 1000.0 && !below, "la cresta levanta el suelo hacia su cota y nunca lo baja");
        CHECK(steep > 0.8, "hay paredes (más de 40 grados)");
        CHECK(same, "fuera de su alcance el suelo es el de antes, bit a bit");
        TerrainPad pad = squarePad(c, 40.0, 1234.0, 6.0);
        p.addGroup({ pad });
        CHECK(std::abs(p.apply(c, kR, g) - 1234.0f) < 0.01f, "una plataforma manda sobre la montaña");
        const uint64_t r = p.reliefRevision(); p.removeRelief(0);
        CHECK(p.reliefRevision() > r && p.apply(at(5000, 0), kR, g) == g, "quitarlo devuelve el terreno");
    }
    {   // valle: baja y nunca sube · cortado: a la derecha cae casi a plomo, a la izquierda nada
        TerrainPads p; p.setRadius(kR);
        p.addRelief({ line(ReliefKind::Valley, -20000, 0, 20000, 0, 80.0, 4000.0) });
        CHECK(std::abs(p.apply(c, kR, g) - 80.0f) < 15.0f && p.apply(c, kR, 50.0f) == 50.0f, "el valle baja a su cota; donde ya es más bajo no toca");
        TerrainPads q; q.setRadius(kR);
        q.addRelief({ line(ReliefKind::Cliff, -20000, 0, 20000, 0, 400.0, 9000.0) });
        double lo = 1e9, steep = 0.0;
        for (double n = 4000; n > -4000; n -= 5) {   // la línea serpentea hasta 1 350 m
            const double h = q.apply(at(0, n), kR, g); lo = std::min(lo, h); steep = std::max(steep, std::abs(q.apply(at(0, n - 5), kR, g) - h) / 5.0); }
        std::printf("    cortado de 400 m: cae hasta %.0f (de 300), pendiente %.1f\n", lo, steep);
        CHECK(lo < g - 280.0 && steep > 2.0, "el cortado cae casi lo pedido y a plomo");
        CHECK(q.apply(at(0, 4000), kR, g) == g, "a la izquierda del cortado, nada");
    }
    {   // la rejilla: una red de líneas de anchos muy distintos; quitando tramos lejanos la altura no cambia → nadie falta en su celda
        std::mt19937 rng(5); std::uniform_real_distribution<double> U(-1.0, 1.0);
        std::vector<ReliefStroke> S;
        for (int k = 0; k < 120; ++k) {
            const double e = U(rng) * 90000, n = U(rng) * 90000;
            S.push_back(line((ReliefKind)(k % 3), e, n, e + U(rng) * 14000, n + U(rng) * 14000, k % 3 == 2 ? 300.0 : 500.0 + 1500.0 * (U(rng) + 1.0), 1500.0 + 9000.0 * (U(rng) + 1.0)));
        }
        TerrainPads p; p.setRadius(kR); p.addRelief(S);
        std::vector<float> w((size_t)relief::kWords * S.size());

        int miss = 0, moved = 0;
        std::vector<std::vector<float>> words;
        for (const ReliefStroke& s : S) { TerrainPads t; t.setRadius(kR); t.addRelief({ s }); const auto& P = t.packed(); uint32_t b; std::memcpy(&b, &P[3], 4); words.emplace_back(P.begin() + b + 4 + 20, P.begin() + b + 4 + 20 + relief::kWords); }
        for (int k = 0; k < 4000; ++k) {
            const glm::dvec3 d = at(U(rng) * 100000, U(rng) * 100000);
            relief::State st; const glm::dvec3 P = d * kR, wv = relief::warp(P);
            for (const auto& x : words) relief::stroke(x.data(), d, wv, kR, (double)g, st);
            const float all = (float)relief::finish(st, P, (double)g, 0.5f), got = p.apply(d, kR, g);
            miss += all != got; moved += got != g;
        }
        std::printf("    rejilla contra todos los tramos: %d de 4000 distintos (%d puntos tocados)\n", miss, moved);
        CHECK(miss == 0 && moved > 1000, "la rejilla da lo mismo que mirar todos los tramos");
    }
}

void test_terrain_pads_zones_exact() {
    const glm::dvec3 c0 = dirAt(31.0, 126.0);
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> U(-2500.0, 2500.0), H(0.0, 40.0), A(0.0, 6.283185307179586);
    TerrainPads pads; pads.setRadius(kR);
    std::vector<TerrainPad> city;
    for (int k = 0; k < 3000; ++k) city.push_back(squarePad(offset(c0, U(rng), U(rng)), 6.0 + 10.0 * (k % 3), H(rng), 4.0, 15.0 * (k % 6)));
    pads.addGroup(city);
    // 142 roads: straight strips of 25 m quads crossing the city, flattening at their bed (a ramp along the road).
    for (int r = 0; r < 142; ++r) {
        const double x = U(rng), y = U(rng), th = A(rng), len = 400.0 + std::fmod(std::abs(U(rng)), 1600.0);
        std::vector<TerrainPad> road;
        for (double s = 0.0; s < len; s += 25.0) {
            TerrainPad p = squarePad(offset(c0, x + std::cos(th) * s, y + std::sin(th) * s), 0.0, 10.0 + 0.01 * s, 3.0);
            const glm::dvec2 f(std::cos(th), std::sin(th)), side(-f.y * 5.0, f.x * 5.0);
            p.poly[0] = -f * 13.0 - side; p.poly[1] = f * 13.0 - side; p.poly[2] = f * 13.0 + side; p.poly[3] = -f * 13.0 + side;
            p.slope = f * 0.01;
            road.push_back(p);
        }
        pads.addGroup(road);
    }
    // And two far settlements (their own zones).
    pads.addGroup({ squarePad(dirAt(-20.0, 40.0), 30.0, 5.0, 6.0) });
    pads.addGroup({ squarePad(dirAt(60.0, -100.0), 30.0, 5.0, 6.0) });
    const std::vector<float>& w = pads.packed();
    auto U32 = [&](size_t i) { uint32_t u; std::memcpy(&u, &w[i], 4); return u; };
    const uint32_t ng = U32(0), nz = U32(1);

    std::uniform_real_distribution<double> P(-3000.0, 3000.0);
    std::vector<glm::dvec3> pts;
    for (int k = 0; k < 40000; ++k) pts.push_back(offset(c0, P(rng), P(rng)));
    pts.push_back(offset(dirAt(-20.0, 40.0), 10.0, 5.0));
    pts.push_back(offset(dirAt(60.0, -100.0), -20.0, 3.0));
    size_t diff = 0, touched = 0;
    for (const auto& d : pts) {
        const float hh = hill(d);
        const float a = TerrainPads::apply(w.data(), w.size(), d, kR, hh), b = TerrainPads::applyAllGroups(w.data(), w.size(), d, kR, hh);
        if (std::memcmp(&a, &b, 4) != 0) ++diff;
        if (a != hh) ++touched;
    }
    // Groups a point looks at: the length of its zone cell's list.
    double groupsSum = 0.0; uint32_t groupsMax = 0;
    for (const auto& d : pts) {
        uint32_t n = 0;
        for (uint32_t z = 0; z < nz; ++z) {
            const size_t Z = U32(2) + 20 * (size_t)z;
            const glm::dvec3 c((double)w[Z] + (double)w[Z + 3], (double)w[Z + 1] + (double)w[Z + 4], (double)w[Z + 2] + (double)w[Z + 5]);
            const glm::dvec3 q = d - c;
            const double lx = kR * (q.x * (double)w[Z + 6] + q.y * (double)w[Z + 7] + q.z * (double)w[Z + 8]);
            const double ly = kR * (q.x * (double)w[Z + 9] + q.y * (double)w[Z + 10] + q.z * (double)w[Z + 11]);
            const double fx = (lx - (double)w[Z + 12]) / (double)w[Z + 14], fy = (ly - (double)w[Z + 13]) / (double)w[Z + 14];
            const uint32_t nx = U32(Z + 15), ny = U32(Z + 16);
            if (fx < 0.0 || fy < 0.0 || fx >= (double)nx || fy >= (double)ny) continue;
            n += U32(U32(Z + 17) + 2u * ((uint32_t)fy * nx + (uint32_t)fx) + 1u);
        }
        groupsSum += n; groupsMax = std::max(groupsMax, n);
    }
    volatile float sink = 0.0f;
    auto time = [&](bool zones) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int rep = 0; rep < 3; ++rep)
            for (const auto& d : pts) sink = sink + (zones ? TerrainPads::apply(w.data(), w.size(), d, kR, 50.0f)
                                                           : TerrainPads::applyAllGroups(w.data(), w.size(), d, kR, 50.0f));
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / (3.0 * (double)pts.size());
    };
    const double nsAll = time(false), nsZones = time(true);
    std::printf("    %u groups in %u zones · %zu points (%zu flattened) · groups looked at per point: mean %.2f, max %u\n",
                ng, nz, pts.size(), touched, groupsSum / (double)pts.size(), groupsMax);
    std::printf("    CPU: every group %.0f ns/apply · by zones %.0f ns/apply (x%.1f) · points differing %zu\n",
                nsAll, nsZones, nsAll / std::max(nsZones, 1e-9), diff);
    CHECK(ng == 145 && nz == 3, "145 groups: the city + its roads one zone, the two far settlements their own");
    CHECK(touched > 5000, "CONTRAPRUEBA: many points fall on a city shape or a road");
    CHECK(diff == 0, "by zones the ground is BIT-identical to walking every group in order");
    CHECK(groupsSum / (double)pts.size() < 4.0, "a point looks at a few groups, not all 145");
    CHECK(nsZones * 3.0 < nsAll, "and it is at least 3x cheaper on the CPU");
}

// LO QUE HAY ENCIMA (`surface`): dentro del polígono el material de la plataforma; en su MARGEN (el talud) y fuera, el
// terreno (0). Donde dos se pisan manda la última que tiene uno; una sin material no borra el de otra. Y la escena lo
// trae por nombre (`surface` en `properties`), resuelto por la tabla de quien la carga.
void test_terrain_pads_surface() {
    const glm::dvec3 c = dirAt(-41.0, 130.22);
    TerrainPads pads; pads.setRadius(kR);
    TerrainPad paved = squarePad(c, 10.0, 205.0, 6.0, 17.0); paved.surface = 7;
    TerrainPad later = squarePad(offset(c, 8.0, 0.0), 4.0, 205.0, 2.0); later.surface = 3;   // pisa el borde este
    TerrainPad bare  = squarePad(offset(c, -8.0, 0.0), 4.0, 205.0, 2.0);                     // sin material: no borra
    pads.addGroup({ paved, later, bare });
    int wrongIn = 0, wrongMargin = 0, wrongOut = 0, wrongLater = 0, wrongBare = 0, inN = 0, marginN = 0;
    for (int j = -60; j <= 60; ++j)
        for (int i = -60; i <= 60; ++i) {
            const double e = i * 0.5, n = j * 0.5, r = std::sqrt(e * e + n * n);
            const uint32_t s = pads.surfaceAt(offset(c, e, n), kR);
            // Las dos pequeñas no van giradas: 10 cm de holgura en su borde (ni dentro ni fuera seguro).
            const double le = std::max(std::abs(e - 8.0), std::abs(n)), be = std::max(std::abs(e + 8.0), std::abs(n));
            if (le < 3.9) { wrongLater += s != 3u; continue; }
            if (le < 4.1) continue;
            if (be < 4.1) { if (be < 3.9 && r < 9.5) wrongBare += s != 7u; continue; }   // la sin material, dentro de la losa
            if (r < 9.5) { ++inN; wrongIn += s != 7u; }                          // círculo inscrito del cuadrado girado
            else if (r > 10.0 * 1.4143 + 0.1 && r < 10.0 * 1.4143 + 5.9) { ++marginN; wrongMargin += s != 0u; }   // talud
            else if (r > 10.0 * 1.4143 + 6.1) wrongOut += s != 0u;
        }
    std::printf("    %d dentro · %d en el talud · fallos: dentro %d, talud %d, fuera %d, la posterior %d, la sin material %d\n",
                inN, marginN, wrongIn, wrongMargin, wrongOut, wrongLater, wrongBare);
    CHECK(inN > 500 && marginN > 1000, "CONTRAPRUEBA: muchos puntos dentro y en el talud");
    CHECK(wrongIn == 0, "dentro del polígono, el material de la plataforma");
    CHECK(wrongMargin == 0 && wrongOut == 0, "en el talud y fuera, el terreno (0): allanar no es pavimentar");
    CHECK(wrongLater == 0, "donde dos se pisan manda la última que tiene material");
    CHECK(wrongBare == 0, "una plataforma sin material no borra el de debajo");
    // LA DISTANCIA a lo construido (`surfacedDistance`), contra la fuerza bruta: el punto pavimentado más cercano a 0,25 m.
    double worst = 0.0; int inside0 = 0;
    for (int k = 0; k < 60; ++k) {
        const double e = -70.0 + 2.37 * k, n = 41.0 * std::sin(0.7 * k);
        double brute = 60.0;
        for (double y = -16.0; y <= 16.0; y += 0.25) for (double x = -16.0; x <= 16.0; x += 0.25)
            if (std::hypot(x - e, y - n) < brute && pads.surfaceAt(offset(c, x, y), kR) != 0u) brute = std::hypot(x - e, y - n);
        const double d = pads.surfacedDistance(offset(c, e, n), kR, 60.0, [](uint32_t) { return true; });
        if (d == 0.0) ++inside0;
        worst = std::max(worst, std::abs(d - brute));
    }
    CHECK(worst < 0.4, "la distancia a lo construido es la de verdad (paso de la fuerza bruta 0,25 m)");
    CHECK(inside0 > 0, "CONTRAPRUEBA: algún punto cae dentro (distancia 0)");
    CHECK(pads.surfacedDistance(offset(c, 30.0, 0.0), kR, 60.0, [](uint32_t) { return false; }) == 60.0, "lo que quien pregunta deja pasar no cuenta");

    // Desde la escena: `surface` por nombre; sin quien lo resuelva (un servidor que solo quiere la cota), 0.
    const nlohmann::json props = nlohmann::json::parse(R"({ "heightM": 3, "polygon": [[-2,-2],[2,-2],[2,2],[-2,2]], "surface": "flagstone" })");
    const glm::dvec3 at = c * (kR + 3.0);
    const TerrainPad named = padFromProperties(at, glm::dquat(1, 0, 0, 0), glm::dvec3(0.0), props,
                                               [](const std::string& s) -> uint16_t { return s == "flagstone" ? 12 : 0; });
    const TerrainPad plain = padFromProperties(at, glm::dquat(1, 0, 0, 0), glm::dvec3(0.0), props);
    CHECK(named.surface == 12 && plain.surface == 0, "la escena trae `surface` por nombre y la tabla de quien carga da su id");
}

HARUKA_REGISTER_TESTS(
    { "terrain_pads_surface", test_terrain_pads_surface },
    { "terrain_pads_zones_exact", test_terrain_pads_zones_exact },
    { "terrain_relief", test_terrain_relief },
    { "terrain_pads_capital_cost", test_terrain_pads_capital_cost },
    { "terrain_pads_ramp", test_terrain_pads_ramp },
    { "terrain_pads_flat_inside", test_terrain_pads_flat_inside },
    { "terrain_pads_index_matches_bruteforce", test_terrain_pads_index_matches_bruteforce },
    { "terrain_pads_order_and_remove", test_terrain_pads_order_and_remove },
);
