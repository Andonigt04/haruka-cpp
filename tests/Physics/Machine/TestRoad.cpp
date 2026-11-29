// LA TRACCIÓN EN TIERRA (`Physics/Machine/RoadDrive` + `WheelRig`, 29-11: las ruedas son CUERPOS): un chasis de 8 t con cuatro ruedas
// de goma colgadas de sus puntales sobre el suelo de Jolt, con el V8 de los tests de barcos. Se mide contra lo que dice la física:
//   · en reposo, cada muelle carga m·g/4 y el chasis queda a su altura (largo libre = m·g/4k: asentado, en el montaje);
//   · acelerando en 1ª anda, y las ruedas no patinan sin control;
//   · frenando desde 15 m/s, la parada se acerca a v²/(2·μ·g) con el μ del contacto goma-tierra (√(0,9·0,8));
//   · girando despacio, la guiñada es la cinemática v·tan(δ)/L;
//   · el TURBO sube con retraso (no en el instante) y no pasa de su máximo.
#include "Common/TestCommon.h"
#include "Haruka/Physics/Machine/RoadDrive.h"
#include "Haruka/Physics/Machine/VehicleDef.h"
#include "Haruka/Physics/Machine/WheelRig.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "MarineV8.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

using namespace Haruka::Physics;
using namespace Haruka::Physics::Machine;

namespace {
struct Land : IWorldProvider {
    glm::dvec3 center{ 0, 0, 0 };
    double R = 1.0e6;
    std::vector<GravBody> grav;
    Land() { const double G = 6.67430e-11, g = 9.81; grav.push_back({ center, g * R * R / G }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return center; }
    double     activePlanetRadius() const override { return R; }
    const std::vector<GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return 0.0; }
    double     waterSurfaceAt(const glm::dvec3&) const override { return kNoWater; }
    /// EL SUELO, como lo da el juego: una MALLA junto al origen (el plano tangente en el punto de salida, 8 km de lado). Sin ella el motor
    /// pone la ESFERA del planeta en float (yerra centímetros a metros); y con una losa encima eran DOS suelos y las ruedas pisaban los dos:
    /// la esfera las metía hasta 2 m y la corrección de posición daba golpes a sus bisagras (medido en el semirremolque, 28-11).
    bool terrainMesh(const glm::dvec3&, double, std::vector<glm::dvec3>& v, std::vector<uint32_t>& t) const override {
        const double h = 4000.0;
        const glm::dvec3 o = center + glm::dvec3(0.0, R, 0.0);
        v = { o + glm::dvec3(-h, 0, -h), o + glm::dvec3(h, 0, -h), o + glm::dvec3(h, 0, h), o + glm::dvec3(-h, 0, h) };
        t = { 0, 2, 1, 0, 3, 2 };
        return true;
    }
};

struct Truck {
    Land w;
    PhysicsEngine phys;
    std::shared_ptr<RigidBody> body;
    VehicleDef def;
    std::unique_ptr<RoadDrive> drive;
    WheelRig rig;
    RoadCommand cmd;
    static constexpr double kMass = 8000.0, kK = 2.0e5, kWheelbase = 4.4, kR = 0.5;
    static constexpr double kMuContact = 0.8485;   // √(0,9 goma · 0,8 tierra): la media geométrica de Jolt

    static VehiclePart part(const std::string& id, const std::string& kind, glm::dvec3 pos, glm::dvec3 size, double kg,
                            std::vector<std::pair<std::string, double>> dims = {}) {
        VehiclePart p; p.part.id = id; p.part.kind = kind; p.part.massKg = kg; p.part.dims = std::move(dims);
        p.pos = pos; p.size = size; p.system = "fit"; return p;
    }
    Truck() {
        phys.setWorldProvider(&w);
        def.name = "camion";
        def.parts.push_back(part("chasis", "frame", glm::dvec3(0, 1.0, 0), glm::dvec3(6.0, 0.6, 2.0), kMass));
        int i = 0;
        for (double x : { 2.2, -2.2 })
            for (double z : { 1.0, -1.0 }) {
                const double load = kMass * 9.81 / 4.0;
                def.parts.push_back(part("rueda_" + std::to_string(i), "wheel", glm::dvec3(x, kR, z), glm::dvec3(2 * kR, 2 * kR, 0.3), 80.0,
                    { { "radius", kR }, { "width", 0.3 }, { "friction", 0.9 }, { "rolling", 0.008 }, { "steer", x > 0 ? 1.0 : 0.0 },
                      { "driven", x < 0 ? 1.0 : 0.0 }, { "brake", 3.0e4 }, { "maxSteerDeg", glm::degrees(0.6) } }));
                def.parts.push_back(part("muelle_" + std::to_string(i), "suspension", glm::dvec3(x, kR + 0.3, z * 0.8), glm::dvec3(1.0, 0.1, 0.1), 40.0,
                    { { "k", kK }, { "c", 2.0e4 }, { "travel", 0.3 }, { "rest", load / kK } }));
                ++i;
            }
        std::vector<RoadDrive> rd = buildRoadDrives(def);
        TurboSpec t; t.present = true; t.maxBoostRatio = 2.2;
        drive = std::make_unique<RoadDrive>(assembleEngine(TestFixtures::marineV8(), TestFixtures::marineV8Base()), DrivelineSpec{},
                                            rd[0].wheels(), t, rd[0].maxSteer());
        body = std::make_shared<RigidBody>();
        buildVehicleBody(def, *body, nullptr);
        body->groundByQuery = false;
        body->position = w.center + glm::dvec3(0.0, w.R + 0.03, 0.0);
        body->name = "camion";
        phys.addBody(body);
        buildWheelRig(def, *drive, phys, *body, rig);
        applyRigNoCollide(phys, *body, &rig, nullptr);
    }
    glm::dvec3 up() const { return glm::normalize(body->position - w.center); }
    double height() const { return glm::length(body->position - w.center) - w.R; }
    double speed() const { return glm::dot(body->velocity, glm::mat3_cast(body->orientation) * glm::dvec3(1, 0, 0)); }
    double yawRate() const { return glm::dot(body->angularVel, up()); }
    void step(double dt) { stepWheelRig(*drive, cmd, rig, phys, dt); phys.advance(dt); }
    void run(double secs) { for (double t = 0; t < secs; t += 1.0 / 60.0) step(1.0 / 60.0); }
    void start() {   // arranca el motor en punto muerto
        cmd.gear = 0; cmd.starter = true; cmd.throttle = 0.1; run(2.0); cmd.starter = false; cmd.throttle = 0.0; run(3.0);
    }
    double slipMax() const {
        double s = 0.0;
        for (size_t i = 0; i < rig.in.size(); ++i) {
            const double vr = rig.in[i].omega * kR, v = speed();
            s = std::max(s, std::abs(vr - v) / std::max({ std::abs(v), std::abs(vr), 2.0 }));
        }
        return s;
    }
};
} // namespace

void test_road_drive() {
    beginTest("road_drive");
    {   // REPOSO: lo sostienen sus muelles, que lo levantan solos (nace con las ruedas colgando a su largo libre)
        Truck t; t.cmd.brake = 1.0; t.run(4.0);
        double L = 0.0; int n = 0; for (const auto& s : t.rig.in) { L += s.load; n += s.load > 100.0; }
        const double W = (Truck::kMass + 4 * 40.0) * 9.81;   // (el chasis y las manguetas cuelgan de los muelles; las ruedas, no)
        std::printf("    reposo: %d/4 ruedas cargan, %.1f kN (chasis + manguetas %.1f kN) · chasis a %.3f m (montaje 0) · deriva %.3f m/s\n",
                    n, L * 1e-3, W * 1e-3, t.height(), glm::length(t.body->velocity));
        for (size_t i = 0; i < t.rig.wheel.size(); ++i) {   // (diagnóstico) dónde está cada mangueta respecto a su montaje
            const glm::dmat3 R = glm::mat3_cast(t.body->orientation);
            const glm::dvec3 mount = t.body->position + R * t.drive->wheels()[i].hubLocal;
            const glm::dvec3 u = R * glm::dvec3(0, 1, 0);
            std::printf("      rueda %zu: mangueta %+.3f m sobre el montaje · rueda %+.3f m · carga %.0f N · altura de la rueda %.3f m\n", i,
                        glm::dot(t.rig.knuckle[i]->position - mount, u), glm::dot(t.rig.wheel[i]->position - mount, u), t.rig.in[i].load,
                        glm::length(t.rig.wheel[i]->position - t.w.center) - t.w.R);
        }
        CHECK(n == 4, "las cuatro ruedas cargan");
        CHECK(std::abs(L - W) < 0.1 * W, "los muelles sostienen el chasis (10 %)");
        CHECK(std::abs(t.height()) < 0.04, "el chasis queda a su altura de montaje (sube solo con los muelles, 4 cm)");
        CHECK(glm::length(t.body->velocity) < 0.05, "y quieto");
    }
    {   // EMPUJADO con las ruedas sueltas: 16 kN sobre 8 t → ~2 m/s² (menos la rodadura). Separa "el suelo no agarra" de "algo lo retiene".
        Truck t; t.run(2.0);
        const glm::dvec3 f = glm::mat3_cast(t.body->orientation) * glm::dvec3(1, 0, 0);
        t.body->externalForce = f * 16000.0;
        t.run(3.0);
        t.body->externalForce = glm::dvec3(0.0);
        const double v = t.speed();
        std::printf("    empujado 3 s con 16 kN: %.2f m/s (sin rozamientos %.2f) · ruedas %.2f %.2f %.2f %.2f rad/s (v/r %.2f)\n", v,
                    16000.0 / (Truck::kMass + 4 * 120.0) * 3.0, t.rig.in[0].omega, t.rig.in[1].omega, t.rig.in[2].omega, t.rig.in[3].omega, v / Truck::kR);
        CHECK(v > 4.5, "empujado, rueda (las ruedas giran con el suelo, nada lo retiene)");
    }
    {   // (diagnóstico) EL AGARRE: frenadas las cuatro, 30 kN (0,38 g) no lo mueven si μ ≈ 0,85; 80 kN (1 g) sí.
        for (double F : { 30000.0, 80000.0 }) {
            Truck t; t.cmd.brake = 1.0; t.run(2.0);
            const glm::dvec3 f = glm::mat3_cast(t.body->orientation) * glm::dvec3(1, 0, 0);
            t.body->externalForce = f * F; t.run(2.0);
            std::printf("    frenado y empujado con %.0f kN: %.2f m/s · ruedas %.2f %.2f rad/s\n", F * 1e-3, t.speed(), t.rig.in[0].omega, t.rig.in[2].omega);
        }
    }
    {   // ACELERA y TURBO
        Truck t; t.start();
        const double rpm0 = t.drive->engine().rpm();
        t.cmd.gear = 1; t.cmd.throttle = 1.0;
        t.run(0.5); const double boost05 = t.drive->boostPa();
        t.run(2.5); const double boost3 = t.drive->boostPa();
        t.run(2.0);
        const double slip = t.slipMax();
        std::printf("    arranque: %.0f rpm en ralenti · tras 5 s en 1a a fondo: %.1f m/s, %.0f rpm, deslizamiento max %.2f · turbo %.2f bar a 0,5 s, %.2f bar a 3 s (max %.1f)\n",
                    rpm0, t.speed(), t.drive->engine().rpm(), slip, t.drive->boostPa() * 1e-5 - 1.0 * 0, boost05 * 1e-5, boost3 * 1e-5);
        CHECK(rpm0 > 300.0, "arranca y queda al ralenti");
        CHECK(t.speed() > 2.0, "en 1a a fondo anda");
        CHECK(slip < 0.5, "sin patinar sin control (deslizamiento < 0,5)");
        CHECK(boost3 > boost05 + 0.05e5, "el turbo sube CON RETRASO (no esta todo al instante)");
        CHECK(boost3 <= 2.2e5 + 1.0, "y no pasa de su maximo");
    }
    {   // FRENA desde 15 m/s (conduciendo hasta ahí: la velocidad del cuerpo no se pone a mano, la lleva la física)
        Truck t; t.start();
        t.cmd.throttle = 1.0;
        for (int g = 1; g <= 3 && t.speed() < 15.0; ++g) {
            t.cmd.gear = g;
            for (int f = 0; f < 60 * 8 && t.speed() < 15.0; ++f) {
                t.step(1.0 / 60.0);
                if (f % 60 == 59)
                    std::printf("      %da t+%d: %.1f m/s · guinada %+.3f · %.0f rpm · ruedas %.1f %.1f %.1f %.1f · par eje %.0f %.0f · tope %.0f\n", g, f / 60 + 1,
                                t.speed(), t.yawRate(), t.drive->engine().rpm(), t.rig.in[0].omega, t.rig.in[1].omega, t.rig.in[2].omega,
                                t.rig.in[3].omega, t.rig.in[2].spinTorque, t.rig.in[3].spinTorque, t.drive->wheelDrives()[2].spinTorque);
            }
        }
        t.cmd.throttle = 0.0; t.cmd.gear = 0;
        const double v0 = t.speed();
        const glm::dvec3 p0 = t.body->position;
        t.cmd.brake = 1.0;
        double secs = 0.0;
        while (t.speed() > 0.2 && secs < 20.0) { t.step(1.0 / 60.0); secs += 1.0 / 60.0; }
        const double d = glm::length(t.body->position - p0), ideal = v0 * v0 / (2.0 * Truck::kMuContact * 9.81);
        std::printf("    frenada desde %.1f m/s: %.1f m en %.1f s (ideal mu %.2f: %.1f m)\n", v0, d, secs, Truck::kMuContact, ideal);
        CHECK(d > 0.9 * ideal, "no frena mas que el suelo (>= 90 % de v2/2 mu g)");
        CHECK(d < 1.8 * ideal, "y frena de verdad (< 1,8 x lo ideal)");
    }
    {   // GIRA despacio
        Truck t; t.start();
        // A 3 m/s (el gas lo sostiene): más deprisa con el volante a 0,3 (10°, radio 24 m) la aceleración lateral pasa del agarre y
        // —tracción atrás— hace un trompo, que es lo que debe hacer.
        auto hold = [&](double secs) { for (double s = 0; s < secs; s += 1.0 / 60.0) { t.cmd.throttle = std::clamp((3.0 - t.speed()) * 0.4, 0.0, 1.0); t.step(1.0 / 60.0); } };
        t.cmd.gear = 1; hold(6.0);
        t.cmd.steer = 0.3;
        for (int k = 0; k < 8; ++k) {
            hold(0.5);
            const glm::dvec3 bu = glm::mat3_cast(t.body->orientation) * glm::dvec3(0, 1, 0);
            std::printf("      t+%.1f s: altura %.2f m · vertical del chasis %.3f · %.1f m/s · guinada %+.3f\n", 0.5 * (k + 1),
                        t.height(), glm::dot(bu, t.up()), t.speed(), t.yawRate());
        }
        for (size_t i = 0; i < t.rig.in.size(); ++i) {
            // (diagnóstico) la dirección DE VERDAD (la mangueta respecto al chasis, sobre su vertical) y cuánto desliza de lado la rueda
            const glm::dmat3 C = glm::mat3_cast(t.body->orientation), K = glm::mat3_cast(t.rig.knuckle[i]->orientation);
            const double real = std::atan2(glm::dot(K[0], C[2]), glm::dot(K[0], C[0]));
            const glm::dvec3 vw = t.rig.wheel[i]->velocity;
            const double lat = glm::dot(vw, K[2]), lon = glm::dot(vw, K[0]);
            std::printf("      rueda %zu: direccion %+.3f rad (de verdad %+.3f) · carga %.0f N · gira %.2f rad/s · deriva %.2f°\n", i, t.drive->wheelDrives()[i].steerRad,
                        -real, t.rig.in[i].load, t.rig.in[i].omega, glm::degrees(std::atan2(lat, std::max(std::abs(lon), 1e-3))));
        }
        const double v = t.speed(), yr = std::abs(t.yawRate()), want = v * std::tan(0.3 * 0.6) / Truck::kWheelbase;
        std::printf("    giro: %.1f m/s · guinada %.3f rad/s (cinematica v tan(d)/L: %.3f)\n", v, yr, want);
        CHECK(v > 1.0, "anda mientras gira");
        CHECK(std::abs(yr - want) < 0.35 * want, "la guinada es la cinematica (35 %)");
    }
}

HARUKA_REGISTER_TESTS(
    { "road_drive", test_road_drive },
);
