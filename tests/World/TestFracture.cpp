// ================================================================================================
// ROMPER POR CAPACIDAD (World/Materials/Fracture.h), con los números de la tabla del juego (Survival materials.json):
// hacha en madera 60 000 J/m³, pico en piedra 110 000 J/m³, grieta en piedra 3000 J/m².
//
//  · Madera: se parte DONDE se corta (tocón + árbol caído; rama; tronco caído en dos); los golpes que hacen falta
//    salen de la muesca (∝ D³); la masa se conserva; golpes cerca abren UNA muesca; con un pico no se tala.
//  · Roca: en cara plana machaca, en esquina salta una lasca; el daño se acumula hasta la grieta más barata por el
//    golpe; un golpe enorme abre cuñas; la masa se conserva; misma entrada → misma rotura, bit a bit.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "Haruka/World/Materials/Fracture.h"
#include "Haruka/World/Materials/MaterialTable.h"

using namespace Haruka::World::Materials;

namespace {
Material wood() { Material m; m.name = "wood"; m.densityKgM3 = 600; m.dig.toolsJm3["axe"] = 60000; return m; }
Material stone() { Material m; m.name = "stone"; m.densityKgM3 = 2600; m.breakJm2 = 3000; m.dig.toolsJm3["pick"] = 110000; return m; }

// Un árbol de 10 m: tronco de 0,15 → 0,05 m de radio, una rama a 4 m y otra a 7 m.
WoodPiece tree() {
    return woodFromCones({ { 0, 0, 0 }, { 0, 4, 0 }, { 0, 7, 0 } }, { { 0, 10, 0 }, { 3, 5.5, 0 }, { -2, 8, 0 } },
                         { 0.15, 0.06, 0.04 }, { 0.05, 0.02, 0.015 }, true);
}
// Punto de la corteza a la altura y del tronco (por +x): ahí da el hacha.
Hit axeAt(const WoodPiece& p, int seg, double t, double J = 100.0) {
    const auto& s = p.segs[(size_t)seg];
    glm::dvec3 ax = glm::normalize(s.b - s.a), side = glm::normalize(glm::cross(ax, glm::dvec3(0, 0, 1)));
    if (glm::dot(side, side) < 0.5) side = glm::dvec3(1, 0, 0);
    Hit b; b.point = s.at(t) + side * s.radiusAt(t); b.dir = -side; b.energyJ = J; b.tool = "axe";
    return b;
}
int chopUntilSevered(WoodPiece& p, int seg, double t, ChopResult& last, int maxBlows = 1000) {
    for (int i = 1; i <= maxBlows; ++i) { last = chop(p, axeAt(p, seg, t), wood()); if (last.severed) return i; }
    return -1;
}
bool near(double a, double b, double rel) { return std::abs(a - b) <= rel * std::max(std::abs(a), std::abs(b)); }
} // namespace

void test_fracture_wood_where_cut() {
    beginTest("fracture_wood_where_cut");
    const Material w = wood();
    const WoodPiece t0 = tree();
    CHECK(t0.segs[1].parent == 0 && near(t0.segs[1].attachT, 0.4, 1e-12) && t0.segs[2].parent == 0, "las ramas nacen del tronco, a su altura");

    // 1) Al pie (0,5 m): tocón plantado + árbol entero caído con sus dos ramas.
    WoodPiece p = t0; ChopResult r;
    const int blows = chopUntilSevered(p, 0, 0.05, r);
    const double D = 2.0 * t0.segs[0].radiusAt(0.05);
    const int expect = (int)std::ceil(notchCutVolumeM3(D) / (100.0 / 60000.0));
    std::printf("    al pie (D %.2f m): muesca %.4f m³ → %d hachazos de 100 J (esperados %d)\n", D, notchCutVolumeM3(D), blows, expect);
    CHECK(blows == expect, "los hachazos que hacen falta salen de la muesca y de la tabla");
    CHECK(r.lower.rooted && r.lower.segs.size() == 1 && near(r.lower.segs[0].t1, 0.05, 1e-12), "queda un tocón plantado, cortado donde golpeaste");
    CHECK(!r.upper.rooted && r.upper.segs.size() == 3, "cae el árbol con sus dos ramas");
    CHECK(near(woodVolumeM3(r.lower) + woodVolumeM3(r.upper), woodVolumeM3(t0), 1e-12), "la geometría se conserva al separar");
    CHECK(near(woodNotchedM3(r.lower) + woodNotchedM3(r.upper), notchCutVolumeM3(D), 1e-12), "y la muesca queda repartida en las dos caras: la madera que hay = la de antes − astillas");
    CHECK(woodCentroid(r.upper).y > 0.5, "lo que cae está por encima del corte");
    const WoodPiece fallen = r.upper;

    // 2) A 5 m, entre las ramas: cae la copa con la rama de 7 m; la de 4 m se queda en el árbol.
    p = t0; chopUntilSevered(p, 0, 0.5, r);
    CHECK(r.lower.segs.size() == 2 && r.lower.segs[1].partId == 1, "la rama de abajo se queda en pie");
    CHECK(r.upper.segs.size() == 2 && r.upper.segs[1].partId == 2 && r.upper.segs[1].parent == 0, "la de arriba cae con la copa, colgando de ella");

    // 3) Una rama a media longitud: cae su punta; el árbol sigue plantado con el resto.
    p = t0; const int bb = chopUntilSevered(p, 1, 0.5, r);
    CHECK(r.lower.rooted && r.lower.segs.size() == 3 && near(r.lower.segs[1].t1, 0.5, 1e-12), "el árbol sigue en pie, la rama cortada a la mitad");
    CHECK(r.upper.segs.size() == 1 && r.upper.segs[0].partId == 1 && !r.upper.rooted, "cae la punta de la rama");
    std::printf("    rama de 6 cm: %d hachazo(s) · árbol al pie: %d\n", bb, blows);
    CHECK(bb < blows, "una rama cuesta menos que el tronco");

    // 4) El tronco caído, otra vez por la mitad: dos troncos, ninguno plantado.
    p = fallen; chopUntilSevered(p, 0, 0.5, r);
    CHECK(!r.lower.rooted && !r.upper.rooted && !r.lower.segs.empty() && !r.upper.segs.empty(), "un tronco caído se parte en dos trozos sueltos");
    CHECK(near(woodVolumeM3(r.lower) + woodVolumeM3(r.upper), woodVolumeM3(fallen), 1e-12), "y la madera se conserva");

    // 5) Doble de grueso → 8 veces la madera de la muesca.
    WoodPiece thick = woodFromCones({ { 0, 0, 0 } }, { { 0, 10, 0 } }, { 0.30 }, { 0.10 }, true), thin = woodFromCones({ { 0, 0, 0 } }, { { 0, 10, 0 } }, { 0.15 }, { 0.05 }, true);
    ChopResult a, b;
    const int nThick = chopUntilSevered(thick, 0, 0.0, a), nThin = chopUntilSevered(thin, 0, 0.0, b);
    std::printf("    base de 30 cm: %d hachazos · de 60 cm: %d\n", nThin, nThick);
    CHECK(near(a.neededM3 / b.neededM3, 8.0, 1e-9), "la muesca crece con el cubo del diámetro");

    // 6) Golpes cerca → una muesca; lejos → dos, y no se separa nada.
    p = t0;
    chop(p, axeAt(p, 0, 0.05), w); chop(p, axeAt(p, 0, 0.055), w);
    CHECK(p.notches.size() == 1, "dos hachazos a 5 cm abren la misma muesca");
    chop(p, axeAt(p, 0, 0.3), w);
    CHECK(p.notches.size() == 2, "uno a 3 m abre otra");
    CHECK(near(woodNotchedM3(p), 3 * 100.0 / 60000.0, 1e-12), "cada hachazo saca E / J·m³");

    // 7) Con un pico, la madera no se tala.
    p = t0; Hit pk = axeAt(p, 0, 0.05); pk.tool = "pick";
    CHECK(!chop(p, pk, w).hit && p.notches.empty(), "la tabla no da pico para madera: no le hace nada");
}

void test_fracture_rock_ways() {
    beginTest("fracture_rock_ways");
    const Material st = stone();
    const ConvexPiece rock = convexBox({ 0.3, 0.2, 0.25 });
    const double V0 = convexVolumeM3(rock);
    CHECK(near(V0, 0.6 * 0.4 * 0.5, 1e-12), "volumen de la caja");

    // 1) Cara plana: machaca, no salta nada.
    Hit face; face.point = { 0.0, 0.2, 0.0 }; face.dir = { 0, -1, 0 }; face.energyJ = 120.0; face.tool = "pick";
    StrikeResult r = strike(rock, face, st, 7);
    CHECK(r.hit && r.pieces.size() == 1 && r.chips.empty() && near(convexVolumeM3(r.pieces[0]), V0, 1e-12), "en una cara plana no salta lasca");
    CHECK(near(r.pieces[0].damageJ, 120.0, 1e-12), "pero el golpe queda como daño");

    // 2) Esquina: salta una lasca del volumen que arranca el golpe.
    Hit corner; corner.point = { 0.3, 0.2, 0.25 }; corner.dir = -glm::normalize(glm::dvec3(0.3, 0.2, 0.25)); corner.energyJ = 120.0; corner.tool = "pick";
    r = strike(rock, corner, st, 7);
    const double vc = 120.0 / 110000.0;
    std::printf("    lasca de esquina: %.2e m³ (golpe: %.2e) · %zu lasca(s)\n", r.chips.empty() ? 0.0 : convexVolumeM3(r.chips[0]), vc, r.chips.size());
    CHECK(r.chips.size() == 1 && near(convexVolumeM3(r.chips[0]), vc, 1e-6), "en una esquina salta una lasca de E / J·m³");
    CHECK(near(convexVolumeM3(r.pieces[0]) + convexVolumeM3(r.chips[0]), V0, 1e-9), "roca + lasca = la roca de antes");

    // 3) Golpes en la cara hasta que se parte: tantos como pide la grieta más barata.
    ConvexPiece cur = rock; int n = 0;
    for (n = 1; n <= 500; ++n) { r = strike(cur, face, st, 7); if (r.cracks > 0) break; cur = r.pieces[0]; }
    const int expect = (int)std::ceil(r.neededJ / 120.0);
    std::printf("    grieta por el golpe: %.3f m² → %.0f J → %d picazos de 120 J (esperados %d) · %zu piezas\n",
                r.crackAreaM2, r.neededJ, n, expect, r.pieces.size());
    CHECK(near(r.crackAreaM2, 0.4 * 0.5, 1e-9), "la grieta sigue el golpe por el plano de menos área (0,4 × 0,5)");
    CHECK(n == expect && r.cracks == 1 && r.pieces.size() == 2, "se parte en dos cuando el daño llega a la grieta");
    double vs = 0.0; for (const auto& q : r.pieces) vs += convexVolumeM3(q);
    CHECK(near(vs + r.dustM3, V0, 1e-9), "las dos mitades suman la roca");
    CHECK(r.pieces[0].damageJ == 0.0 && r.pieces[1].damageJ == 0.0, "las mitades empiezan sin daño");

    // 4) Un golpe enorme: cuñas alrededor del golpe, la masa se conserva.
    Hit big = face; big.energyJ = 2000.0;
    r = strike(rock, big, st, 7);
    vs = 0.0; for (const auto& q : r.pieces) vs += convexVolumeM3(q);
    std::printf("    golpe de 2000 J: %d grietas, %zu piezas, polvo %.2e m³\n", r.cracks, r.pieces.size(), r.dustM3);
    CHECK(r.cracks == 3 && r.pieces.size() >= 4, "un golpe de más de 3 grietas abre cuñas");
    double vch = 0.0; for (const auto& q : r.chips) vch += convexVolumeM3(q);
    CHECK(near(vs + vch + r.dustM3, V0, 1e-9), "piezas + lascas + polvo = la roca");

    // 5) Determinista: la misma entrada, la misma rotura bit a bit.
    StrikeResult r2 = strike(rock, big, st, 7);
    bool same = r2.pieces.size() == r.pieces.size();
    for (size_t i = 0; same && i < r.pieces.size(); ++i)
        same = r.pieces[i].planes.size() == r2.pieces[i].planes.size() &&
               std::memcmp(r.pieces[i].planes.data(), r2.pieces[i].planes.data(), r.pieces[i].planes.size() * sizeof(glm::dvec4)) == 0;
    CHECK(same, "misma entrada → mismos planos, bit a bit");

    // 6) Sin energía de grieta no se parte nunca; con un hacha, la piedra no se rompe.
    Material clay = st; clay.breakJm2 = 0.0;
    CHECK(strike(rock, big, clay, 7).cracks == 0, "un material sin breakJm2 no se parte");
    Hit ax = face; ax.tool = "axe";
    CHECK(!strike(rock, ax, st, 7).hit, "la tabla no da hacha para piedra: no le hace nada");
}

HARUKA_REGISTER_TESTS(
    { "fracture_wood_where_cut", test_fracture_wood_where_cut },
    { "fracture_rock_ways", test_fracture_rock_ways },
);
