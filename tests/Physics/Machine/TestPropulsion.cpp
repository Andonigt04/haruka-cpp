// ================================================================================================
// PROPULSIÓN Y GOBIERNO: hélice por elemento de pala (`Machine/Propeller`), perfil sustentador
// (`Physics/Foil`) y la fricción del casco (ITTC-57 en `waterForceOn`). Cada uno contra su ley:
//   · hélice: K_T cae con J, rendimiento por DEBAJO del de un disco actuador ideal (momento puro),
//     y en la banda de una hélice real de 4 palas, P/D 1, EAR 0,70 (serie B de Wageningen);
//   · a punto fijo: factor de mérito < 1 (el disco ideal es el techo);
//   · perfil: pendiente de sustentación de la línea sustentadora (Helmbold) y signo correcto;
//   · fricción: una placa remolcada de canto frena lo de ITTC + su frente.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "Haruka/Physics/Foil.h"
#include "Haruka/Physics/HullVolume.h"
#include "Haruka/Physics/Machine/Propeller.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Physics/WorldProvider.h"

using namespace Haruka::Physics;
using namespace Haruka::Physics::Machine;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kRho = 1025.0;
}

void test_prop_open_water() {
    beginTest("prop_open_water");
    PropellerSpec p; p.diameterM = 1.0; p.blades = 4; p.pitchRatio = 1.0; p.areaRatio = 0.70;
    const double n = 10.0;
    double prevKT = 1e9, etaMax = 0.0, jEta = 0.0, j0 = -1.0, KT0 = 0.0, KQ0 = 0.0;
    bool monotone = true, belowIdeal = true;
    std::printf("      J     KT     10KQ   eta0   ideal\n");
    for (int k = 0; k <= 12; ++k) {
        const double J = 0.1 * k;
        const PropellerResult r = propellerForces(p, J * n * p.diameterM, n, kRho);
        if (k == 0) { KT0 = r.KT; KQ0 = r.KQ; }
        if (r.KT > prevKT + 1e-9) monotone = false;
        if (prevKT > 0.0 && r.KT <= 0.0 && j0 < 0.0) j0 = J - 0.1 * r.KT / (r.KT - prevKT);
        prevKT = r.KT;
        // Disco actuador ideal con el MISMO empuje: η_i = 2 / (1 + √(1 + C_T)), C_T = 8·K_T/(π·J²).
        double ideal = 1.0;
        if (J > 0.0 && r.KT > 0.0) {
            ideal = 2.0 / (1.0 + std::sqrt(1.0 + 8.0 * r.KT / (kPi * J * J)));
            if (r.eta0 > ideal) belowIdeal = false;
        }
        if (r.KT > 0.0 && r.eta0 > etaMax) { etaMax = r.eta0; jEta = J; }
        std::printf("    %4.1f  %6.3f  %6.3f  %5.3f  %5.3f\n", J, r.KT, 10.0 * r.KQ, r.KT > 0 ? r.eta0 : 0.0, J > 0 ? ideal : 1.0);
    }
    std::printf("    K_T(0) %.3f · 10K_Q(0) %.3f · K_T = 0 en J %.2f · rendimiento max %.3f en J %.1f\n", KT0, 10.0 * KQ0, j0, etaMax, jEta);
    CHECK(monotone, "K_T cae con J");
    CHECK(belowIdeal, "rendimiento siempre por debajo del disco actuador ideal");
    // Banda de la serie B (B4-70, P/D 1): K_T(0) ≈ 0,45, K_T = 0 hacia J ≈ 1,05, η máx ≈ 0,68 en J ≈ 0,8.
    CHECK(KT0 > 0.35 && KT0 < 0.60, "K_T a punto fijo en la banda de una helice real (0,35-0,60)");
    CHECK(j0 > 0.9 && j0 < 1.3, "empuje nulo hacia J ≈ P/D (0,9-1,3)");
    CHECK(etaMax > 0.55 && etaMax < 0.80, "rendimiento maximo de una helice real (0,55-0,80)");
}

void test_prop_bollard() {
    beginTest("prop_bollard");
    PropellerSpec p; p.diameterM = 0.4; p.blades = 3; p.pitchRatio = 1.0; p.areaRatio = 0.6;
    const double n = 30.0;
    const PropellerResult r = propellerForces(p, 0.0, n, kRho);
    const double P = 2.0 * kPi * n * r.torque, A = 0.25 * kPi * p.diameterM * p.diameterM;
    // Disco ideal a punto fijo: T³ = 2·ρ·A·P² → factor de mérito FM = T^1.5 / (P·√(2ρA)) ≤ 1.
    const double FM = std::pow(r.thrust, 1.5) / (P * std::sqrt(2.0 * kRho * A));
    const PropellerResult back = propellerForces(p, 0.0, -n, kRho);
    std::printf("    D 0,4 m a 1800 rpm: tiro %.2f kN · %.1f kW en el eje · factor de merito %.2f · atras %.2f kN · estela %.1f m/s\n",
                r.thrust * 1e-3, P * 1e-3, FM, back.thrust * 1e-3, r.slipstream);
    CHECK(FM > 0.4 && FM < 1.0, "a punto fijo, por debajo del disco ideal (factor de merito < 1)");
    CHECK(back.thrust < 0.0 && std::abs(back.thrust) < r.thrust, "marcha atras: empuja hacia popa, menos que avante");
}

void test_foil_lift() {
    beginTest("foil_lift");
    FoilSpec f; f.span = 0.6; f.area = 0.6 * 0.3;   // AR 2, un timón
    const glm::dvec3 chord(1, 0, 0), span(0, 1, 0), n = glm::cross(span, chord);   // n = (0,0,−1)
    const double V = 5.0, a = 4.0 * kPi / 180.0;
    // El agua llega por el borde de ataque con 4° hacia +n.
    const glm::dvec3 flow = V * (std::cos(a) * chord + std::sin(a) * n);
    const FoilForce r = foilForce(f, flow, chord, span, kRho);
    const double q = 0.5 * kRho * V * V * f.area;
    const glm::dvec3 vh = glm::normalize(flow);
    const double lift = glm::length(r.force - vh * glm::dot(r.force, vh));
    const double clSlope = lift / q / a, theory = f.liftSlope();
    const FoilForce stall = foilForce(f, V * (std::cos(0.7) * chord + std::sin(0.7) * n), chord, span, kRho);
    std::printf("    AR %.1f: dCl/dα %.3f /rad (Helmbold %.3f) · α %.1f° · fuerza hacia la normal %+.0f N · arrastre %+.1f N · a 40°: Cl %.2f Cd %.2f\n",
                f.aspect(), clSlope, theory, r.alphaDeg, glm::dot(r.force, n), glm::dot(r.force, vh), stall.cl, stall.cd);
    CHECK(std::abs(clSlope - theory) / theory < 0.02, "pendiente de sustentacion de la linea sustentadora");
    CHECK(glm::dot(r.force, n) > 0.0, "el agua que entra hacia +n empuja el perfil hacia +n");
    CHECK(glm::dot(r.force, vh) > 0.0, "y el arrastre va a favor del agua");
    CHECK(stall.cd > 0.5 && stall.cl < f.liftSlope() * 22.0 * kPi / 180.0, "en perdida: arrastre de placa, sustentacion por debajo del maximo");
}

namespace {
struct FlatSea : IWorldProvider {
    glm::dvec3 center{ 0, 0, 0 };
    double R = 100000.0;
    std::vector<GravBody> grav;
    FlatSea() { const double G = 6.67430e-11, g = 9.81; grav.push_back({ center, g * R * R / G }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return center; }
    double     activePlanetRadius() const override { return R; }
    const std::vector<GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return -200.0; }
    double     waterSurfaceAt(const glm::dvec3&) const override { return 0.0; }
};
}

void test_hull_friction_plate() {
    beginTest("hull_friction_plate");
    // Placa estanca de 20 × 1 × 0,2 m, calado 0,5 m, remolcada de canto a 3 m/s.
    FlatSea w;
    PhysicsEngine eng; eng.setWorldProvider(&w);
    RigidBody b;
    RigidBody::CompoundBox box; box.center = glm::dvec3(0, 0.5, 0); box.halfExtents = glm::dvec3(10.0, 0.5, 0.1);
    b.shape = RigidBody::Shape::Compound; b.compound = { box }; b.halfExtents = box.halfExtents;
    b.mass = 1000.0;
    buildHull(b, 0.05);
    const double draft = 0.5, V = 3.0;
    b.position = w.center + glm::dvec3(0, w.R - draft, 0);
    b.velocity = glm::dvec3(V, 0, 0);
    const glm::dvec3 g(0, -9.81, 0);
    const glm::dvec3 com = b.position + glm::dvec3(0, 0.5, 0);
    const glm::dvec3 F = eng.waterForceOn(b, g, 1.0 / 60.0, &com, nullptr);
    const double L = 20.0, B = 0.2, nu = 1.19e-6;
    const double S = 2.0 * L * draft + L * B;
    const double Cf = 0.075 / std::pow(std::log10(V * L / nu) - 2.0, 2.0);
    const double Rf = 0.5 * kRho * V * V * S * Cf, Rp = 0.5 * kRho * V * V * (B * draft) * b.hullDragCd;
    std::printf("    a %.1f m/s: resistencia %.1f N (friccion ITTC %.1f + frente %.1f = %.1f) · empuje %.0f N (peso desplazado %.0f N)\n",
                V, -F.x, Rf, Rp, Rf + Rp, F.y, kRho * 9.81 * L * B * draft);
    CHECK(std::abs(-F.x - (Rf + Rp)) / (Rf + Rp) < 0.05, "friccion ITTC-57 + presion del frente (5 %)");
    CHECK(std::abs(F.y - kRho * 9.81 * L * B * draft) / (kRho * 9.81 * L * B * draft) < 0.02, "y el empuje es el de Arquimedes");
}

HARUKA_REGISTER_TESTS(
    { "prop_open_water", test_prop_open_water },
    { "prop_bollard", test_prop_bollard },
    { "foil_lift", test_foil_lift },
    { "hull_friction_plate", test_hull_friction_plate },
);
