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

HARUKA_REGISTER_TESTS(
    { "terrain_pads_ramp", test_terrain_pads_ramp },
    { "terrain_pads_flat_inside", test_terrain_pads_flat_inside },
    { "terrain_pads_index_matches_bruteforce", test_terrain_pads_index_matches_bruteforce },
    { "terrain_pads_order_and_remove", test_terrain_pads_order_and_remove },
);
