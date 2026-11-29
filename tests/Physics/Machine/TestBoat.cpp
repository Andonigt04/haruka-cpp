// ================================================================================================
// EL BARCO ENTERO (fase analítica): el V8 de las piezas → reductora → eje → hélice BEM → casco por
// volumen en el agua de Jolt, con el timón en la estela de la hélice. Nada sabe de "velocidad máxima"
// ni de "radio de giro": salen de que el par del motor encuentre al de la hélice y el empuje a la
// resistencia del casco.
//   · arranca, acelera y se queda en un régimen estable (velocidad y rpm quietas);
//   · en régimen, el par al freno = par de la hélice / (reductora · rendimiento);
//   · con timón vira hacia el lado que da el par del timón, y pierde velocidad al virar;
//   · sin gas, se para.
// ⚠️ El casco es una CAJA (proa roma, Cd 1 de frente): la velocidad no es la de una lancha real,
// es la de esta caja. La forma real llega con la lista de piezas del barco.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Physics/Machine/VehicleDef.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "Haruka/Physics/Foil.h"
#include "Haruka/Physics/HullVolume.h"
#include "Haruka/Physics/Machine/MarineDrive.h"
#include "Haruka/Physics/Machine/PistonEngine.h"
#include "Haruka/Physics/Machine/Propeller.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Physics/WorldProvider.h"
#include "Physics/Machine/MarineV8.h"

using namespace Haruka::Physics;
using namespace Haruka::Physics::Machine;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kRho = PhysicsEngine::kWaterDensity;

struct Sea : IWorldProvider {
    glm::dvec3 center{ 0, 0, 0 };
    double R = 1.0e6;
    std::vector<GravBody> grav;
    Sea() { const double G = 6.67430e-11, g = 9.81; grav.push_back({ center, g * R * R / G }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return center; }
    double     activePlanetRadius() const override { return R; }
    const std::vector<GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return -200.0; }
    double     waterSurfaceAt(const glm::dvec3&) const override { return 0.0; }
};

/// Lancha de 8 × 2,4 × 1,2 m, casco cerrado de chapa de 6 cm. Origen en el fondo, proa hacia +x.
std::vector<RigidBody::CompoundBox> launchHull() {
    const double L = 8.0, B = 2.4, D = 1.2, t = 0.06;
    std::vector<RigidBody::CompoundBox> v;
    auto box = [&](glm::dvec3 c, glm::dvec3 he) { RigidBody::CompoundBox b; b.center = c; b.halfExtents = he; v.push_back(b); };
    const double hl = 0.5 * L, hb = 0.5 * B, hw = 0.5 * (D - 2 * t);
    box({ 0, 0.5 * t, 0 }, { hl, 0.5 * t, hb });               // fondo
    box({ 0, D - 0.5 * t, 0 }, { hl, 0.5 * t, hb });           // cubierta
    box({ 0, t + hw, hb - 0.5 * t }, { hl, hw, 0.5 * t });     // costados
    box({ 0, t + hw, -(hb - 0.5 * t) }, { hl, hw, 0.5 * t });
    box({ hl - 0.5 * t, t + hw, 0 }, { 0.5 * t, hw, hb - t }); // espejo y proa
    box({ -(hl - 0.5 * t), t + hw, 0 }, { 0.5 * t, hw, hb - t });
    return v;
}

struct Boat {
    Sea w;
    PhysicsEngine phys;
    std::shared_ptr<RigidBody> hull;
    MarineDrive drive;
    DriveCommand cmd;
    double rudderDeg = 0.0;

    static ShaftLine shaftLine() {
        ShaftLine s;
        s.prop.diameterM = 0.40; s.prop.blades = 3; s.prop.pitchRatio = 1.0; s.prop.areaRatio = 0.6;
        s.propLocal = glm::dvec3(-3.6, -0.35, 0.0);
        s.gearRatio = 2.0; s.gearEff = 0.97;
        return s;
    }
    static std::vector<RudderMount> rudderSet() {
        RudderMount r; r.foil.span = 0.45; r.foil.area = 0.45 * 0.28; r.local = glm::dvec3(-3.95, -0.35, 0.0);
        return { r };
    }
    Boat() : drive(assembleEngine(TestFixtures::marineV8(), TestFixtures::marineV8Base()), shaftLine(), rudderSet()) {
        phys.setWorldProvider(&w);
        hull = std::make_shared<RigidBody>();
        hull->shape = RigidBody::Shape::Compound;
        hull->compound = launchHull();
        hull->halfExtents = glm::dvec3(4.0, 0.6, 1.2);
        hull->radius = 4.5;
        hull->mass = 3000.0;
        hull->groundByQuery = false;
        buildHull(*hull, 0.1);
        hull->position = w.center + glm::dvec3(0.0, w.R - 0.15, 0.0);
        hull->name = "lancha";
        phys.addBody(hull);
        cmd.gear = 1;
    }
    PistonEngine& engine() { return drive.engine(); }
    const PropellerResult& last() const { return drive.last().prop; }
    double ratio() const { return drive.shaft().gearRatio; }
    double gearEff() const { return drive.shaft().gearEff; }
    glm::dvec3 up() const { return glm::normalize(hull->position - w.center); }
    double speed() const { const glm::dvec3 u = up(); return glm::length(hull->velocity - u * glm::dot(hull->velocity, u)); }
    double yawRate() const { return glm::dot(hull->angularVel, up()); }

    void step(double dt) {
        cmd.rudderDeg = rudderDeg;
        const DriveOutput o = drive.step(dt, cmd, *hull, phys.centerOfMassWorld(*hull), w, kRho);
        hull->externalForce = o.force;
        hull->externalTorque = o.torque;
        phys.advance(dt);
    }
};
} // namespace

void test_boat_launch() {
    beginTest("boat_launch");
    Boat b;
    const double dt = 1.0 / 60.0;
    // Asentarse y arrancar.
    b.cmd.throttle = 0.0;
    for (int i = 0; i < 120; ++i) b.step(dt);
    b.cmd.starter = true;
    double t = 0.0;
    for (; t < 3.0 && b.engine().rpm() < 300.0; t += dt) b.step(dt);
    b.cmd.starter = false;
    for (int i = 0; i < 300; ++i) b.step(dt);
    const double idleRpm = b.engine().rpm(), idleV = b.speed();

    // A todo gas en línea recta.
    b.cmd.throttle = 1.0;
    double t10 = -1.0;
    for (int i = 0; i < 60 * 60; ++i) { b.step(dt); if (t10 < 0.0 && b.speed() > 0.9 * 7.0) t10 = i * dt; }
    double vSum = 0.0, vMin = 1e9, vMax = 0.0, rpmSum = 0.0, brake = 0.0, qShaft = 0.0, thrust = 0.0, J = 0.0, eta = 0.0;
    const int N = 60 * 5;
    for (int i = 0; i < N; ++i) {
        b.step(dt);
        const double v = b.speed();
        vSum += v; vMin = std::min(vMin, v); vMax = std::max(vMax, v);
        rpmSum += b.engine().rpm(); brake += b.engine().readout().brakeTorque;
        qShaft += b.last().torque / (b.ratio() * b.gearEff()); thrust += b.last().thrust; J += b.last().J; eta += b.last().eta0;
    }
    const double V = vSum / N, rpm = rpmSum / N;
    brake /= N; qShaft /= N; thrust /= N; J /= N; eta /= N;
    const double kW = brake * rpm * 2.0 * kPi / 60.0 * 1e-3;
    std::printf("    ralenti: %.0f rpm, %.2f m/s · a todo gas: %.2f m/s (%.1f nudos, %.2f..%.2f) a %.0f rpm · %.0f kW\n",
                idleRpm, idleV, V, V * 1.9438, vMin, vMax, rpm, kW);
    std::printf("    helice: empuje %.2f kN · J %.2f · rendimiento %.2f · par al freno %.0f N·m vs helice/reductora %.0f N·m\n",
                thrust * 1e-3, J, eta, brake, qShaft);
    CHECK(rpm > 2500.0 && rpm < 6000.0, "a todo gas el motor encuentra regimen contra la helice");
    CHECK((vMax - vMin) / V < 0.02, "y el barco una velocidad estable (±1 %)");
    CHECK(std::abs(brake - qShaft) / qShaft < 0.03, "par al freno = par de la helice por la reductora");
    CHECK(V > 3.0 && V < 20.0, "velocidad de una lancha (3-20 m/s) con esta caja");

    // TIMÓN: 20° y a ver hacia dónde vira.
    b.rudderDeg = 20.0;
    double yawSum = 0.0, vTurn = 0.0;
    for (int i = 0; i < 60 * 30; ++i) {
        b.step(dt);
        if (i >= 60 * 20) { yawSum += b.yawRate(); vTurn += b.speed(); }
    }
    const double yaw = yawSum / (60 * 10), vT = vTurn / (60 * 10);
    // Lado esperado: el par de guiñada que da el timón a 20° con el barco recto a la velocidad medida.
    Boat probe;
    const RudderMount& rm = probe.drive.rudders()[0];
    const double dl = 20.0 * kPi / 180.0;
    const glm::dvec3 flow0(-V, 0.0, 0.0);
    const FoilForce f0 = foilForce(rm.foil, flow0, glm::dvec3(-std::cos(dl), 0, std::sin(dl)), glm::dvec3(0, 1, 0), kRho);
    const double yawTorque = glm::dot(glm::cross(rm.local, f0.force), glm::dvec3(0, 1, 0));
    const double radius = std::abs(yaw) > 1e-6 ? vT / std::abs(yaw) : 0.0;
    std::printf("    timon 20°: guinada %+.3f rad/s (par del timon %+.0f N·m) · radio de giro %.1f m (%.1f esloras) · velocidad %.2f m/s\n",
                yaw, yawTorque, radius, radius / 8.0, vT);
    CHECK(std::abs(yaw) > 0.02, "con timon, vira");
    CHECK(yaw * yawTorque > 0.0, "hacia el lado del par del timon");
    CHECK(vT < V, "y pierde velocidad al virar");

    // SIN GAS: se para (el motor sigue al ralentí: queda a la velocidad de ralentí, mucho menos).
    b.rudderDeg = 0.0; b.cmd.throttle = 0.0;
    for (int i = 0; i < 60 * 40; ++i) b.step(dt);
    std::printf("    gas cortado: %.2f m/s a %.0f rpm tras 40 s\n", b.speed(), b.engine().rpm());
    CHECK(b.speed() < 0.5 * V, "sin gas, frena hasta la velocidad de ralenti");
}

// (28-11) LAS ARTICULACIONES de un barco (`VehiclePivot`, `pivotPose`): una torre gira alrededor de su eje vertical y el cañón se eleva
// alrededor de sus muñones, que GIRAN CON LA TORRE (pivote con padre). Números exactos: la boca de un cañón de 11 m a +x de una torre en
// x = 50; con la torre a +90° (de +x hacia −z) y el cañón a +30°, la boca va a (50 + ..., ...).
void test_vessel_pivots() {
    beginTest("vessel_pivots");
    using namespace Haruka::Physics::Machine;
    VehicleDef v;
    VehiclePivot tr; tr.id = "giro"; tr.origin = glm::dvec3(50, 10, 0); tr.axis = glm::dvec3(0, 1, 0);
    VehiclePivot el; el.id = "elev"; el.parent = 0; el.origin = glm::dvec3(53, 12, 0); el.axis = glm::dvec3(0, 0, 1);
    v.pivots = { tr, el };
    const glm::dvec3 muzzle(64, 12, 0);   // 11 m delante de los muñones
    auto at = [&](double trDeg, double elDeg) {
        glm::dquat q; glm::dvec3 t;
        pivotPose(v, { glm::radians(trDeg), glm::radians(elDeg) }, 1, q, t);
        return q * muzzle + t;
    };
    const glm::dvec3 a = at(0, 0), b = at(90, 0), c = at(0, 30), d = at(90, 30);
    // A mano: elevación 30° sube la boca 11·sin30 = 5,5 y la acerca 11·(1 − cos30); el giro de 90° lleva +x a −z alrededor de x = 50.
    const double e = 11.0 * std::sin(glm::radians(30.0)), f = 3.0 + 11.0 * std::cos(glm::radians(30.0));
    std::printf("    boca: reposo (%.2f %.2f %.2f) · torre 90 (%.2f %.2f %.2f) · cañon 30 (%.2f %.2f %.2f) · los dos (%.2f %.2f %.2f)\n",
                a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z, d.x, d.y, d.z);
    CHECK(glm::length(a - muzzle) < 1e-9, "en reposo, donde esta");
    CHECK(glm::length(b - glm::dvec3(50, 12, -14)) < 1e-9, "la torre a +90: la boca va a -z alrededor de su eje");
    CHECK(glm::length(c - glm::dvec3(50 + f, 12 + e, 0)) < 1e-9, "el cañon a +30: sube por sus muñones");
    CHECK(glm::length(d - glm::dvec3(50, 12 + e, -f)) < 1e-9, "los dos: la elevacion va CON la torre (los muñones giran con ella)");
}

HARUKA_REGISTER_TESTS(
    { "boat_launch", test_boat_launch },
    { "vessel_pivots", test_vessel_pivots },
);
