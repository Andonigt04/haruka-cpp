// ================================================================================================
// FLOTACIÓN POR VOLUMEN (`RigidBody::hull`, `Physics/HullVolume`): el agua empuja cada trozo del casco
// donde está, así que la estabilidad sale de la forma. Contra la teoría de buques de una barcaza caja:
//   · calado = Δ / (ρ·L·B)                              (Arquímedes)
//   · escora bajo un par M: sin φ = M / (Δ·g·GM), GM = KB + BM − KG, BM = B²/(12·T)
//   · periodo de balanceo = 2π·√(I / (Δ·g·GM))          (sin masa añadida: el modelo no la tiene)
// y las contrapruebas: un BOQUETE en el fondo la hunde; la voxelización distingue abierto de cerrado.
// Corre por el camino de Jolt, el del juego.
// ================================================================================================
#include "Common/TestCommon.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "Haruka/Physics/HullVolume.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Physics/WorldProvider.h"

using Haruka::Physics::RigidBody;

namespace {
constexpr double kPi = 3.14159265358979323846;

/// Un planeta con MAR LLANO a cota 0 y fondo a −200 m.
struct SeaWorld : Haruka::Physics::IWorldProvider {
    glm::dvec3 center{ 0, 0, 0 };
    double R = 100000.0;
    std::vector<Haruka::Physics::GravBody> grav;
    SeaWorld() { const double G = 6.67430e-11, g = 9.81; grav.push_back({ center, g * R * R / G }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return center; }
    double     activePlanetRadius() const override { return R; }
    const std::vector<Haruka::Physics::GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return -200.0; }
    double     waterSurfaceAt(const glm::dvec3&) const override { return 0.0; }
    /// (05-12) Con `pressure`, el mar da también su PRESIÓN sobre la piel (la hidrostática de un mar llano: ρ·g·profundidad): el casco flota
    /// por −p·n·A sumado en sus paneles (el camino del líquido que resuelve el cuerpo), no por segmentos con la cota.
    bool pressure = false;
    bool waterPressureAt(const glm::dvec3* p, const glm::dvec3*, size_t count, double* out) const override {
        if (!pressure) return false;
        for (size_t i = 0; i < count; ++i) out[i] = Haruka::Physics::PhysicsEngine::kWaterDensity * 9.81 * std::max(0.0, -(glm::length(p[i] - center) - R));
        return true;
    }
};

struct Barge {
    double L = 10.0, B = 4.0, D = 2.0, t = 0.1;
    bool deck = false, hole = false;
    std::vector<RigidBody::CompoundBox> boxes() const {
        std::vector<RigidBody::CompoundBox> v;
        auto box = [&](glm::dvec3 c, glm::dvec3 he) { RigidBody::CompoundBox b; b.center = c; b.halfExtents = he; v.push_back(b); };
        const double hl = 0.5 * L, hb = 0.5 * B, hw = 0.5 * (D - t);
        if (hole) {   // el fondo en dos mitades con 0,3 m de hueco en medio
            const double g = 0.15, w = 0.5 * (hl - g);
            box({ -(g + w), 0.5 * t, 0 }, { w, 0.5 * t, hb });
            box({  (g + w), 0.5 * t, 0 }, { w, 0.5 * t, hb });
        } else {
            box({ 0, 0.5 * t, 0 }, { hl, 0.5 * t, hb });
        }
        box({ 0, t + hw, hb - 0.5 * t }, { hl, hw, 0.5 * t });
        box({ 0, t + hw, -(hb - 0.5 * t) }, { hl, hw, 0.5 * t });
        box({ hl - 0.5 * t, t + hw, 0 }, { 0.5 * t, hw, hb - t });
        box({ -(hl - 0.5 * t), t + hw, 0 }, { 0.5 * t, hw, hb - t });
        if (deck) box({ 0, D + 0.5 * t, 0 }, { hl, 0.5 * t, hb });
        return v;
    }
};

/// Centro de masas e inercia de balanceo (eje x por el CdM) de cajas de densidad uniforme: lo mismo
/// que calcula Jolt (`CalculateInertia` con la masa impuesta).
void massProps(const std::vector<RigidBody::CompoundBox>& bx, double mass, glm::dvec3& com, double& Ixx) {
    double V = 0.0; com = glm::dvec3(0.0);
    for (const auto& b : bx) { const double v = 8.0 * b.halfExtents.x * b.halfExtents.y * b.halfExtents.z; V += v; com += v * b.center; }
    com /= V;
    Ixx = 0.0;
    for (const auto& b : bx) {
        const double v = 8.0 * b.halfExtents.x * b.halfExtents.y * b.halfExtents.z, m = mass * v / V;
        const double hy = 2.0 * b.halfExtents.y, hz = 2.0 * b.halfExtents.z;
        const glm::dvec3 d = b.center - com;
        Ixx += m * (hy * hy + hz * hz) / 12.0 + m * (d.y * d.y + d.z * d.z);
    }
}

struct Sim {
    SeaWorld w;
    Haruka::Physics::PhysicsEngine eng;
    std::shared_ptr<RigidBody> b;
    Haruka::Physics::HullStats st;
    Sim(const Barge& bg, double mass, double cell, double y0, bool pressure = false) {
        w.pressure = pressure;
        eng.setWorldProvider(&w);
        b = std::make_shared<RigidBody>();
        b->shape = RigidBody::Shape::Compound;
        b->compound = bg.boxes();
        b->halfExtents = glm::dvec3(0.5 * bg.L, 0.5 * bg.D, 0.5 * bg.B);
        b->radius = 0.5 * std::sqrt(bg.L * bg.L + bg.B * bg.B + bg.D * bg.D);
        b->mass = mass;
        b->groundByQuery = false;
        Haruka::Physics::buildHull(*b, cell, &st);
        b->position = w.center + glm::dvec3(0.0, w.R + y0, 0.0);
        b->name = "barcaza";
        eng.addBody(b);
    }
    double height() const { return glm::length(b->position - w.center) - w.R; }   // cota del fondo (origen local)
    double heelDeg() const {
        const glm::dvec3 up = glm::normalize(b->position - w.center);
        const glm::dvec3 y = b->orientation * glm::dvec3(0, 1, 0);
        return std::acos(glm::clamp(glm::dot(y, up), -1.0, 1.0)) * 180.0 / kPi;
    }
    double rollDeg() const {   // con signo, alrededor del eje x del casco
        const glm::dvec3 up = glm::normalize(b->position - w.center);
        const glm::dvec3 z = b->orientation * glm::dvec3(0, 0, 1);
        return std::asin(glm::clamp(glm::dot(z, up), -1.0, 1.0)) * 180.0 / kPi;
    }
    void run(double s, double dt = 1.0 / 60.0) { for (int i = 0, n = (int)std::lround(s / dt); i < n; ++i) eng.advance(dt); }
};
} // namespace

void test_hull_voxel_volumes() {
    beginTest("hull_voxel_volumes");
    Barge open, decked, holed; decked.deck = true; holed.hole = true;
    Haruka::Physics::HullStats so, sd, sh;
    const auto a = Haruka::Physics::buildHullSegments(open.boxes(), 0.1, &so);
    Haruka::Physics::buildHullSegments(decked.boxes(), 0.1, &sd);
    Haruka::Physics::buildHullSegments(holed.boxes(), 0.1, &sh);
    const double inner = (open.L - 2 * open.t) * (open.B - 2 * open.t) * (open.D - open.t);
    std::printf("    abierta: material %.2f m³ · hueco que desplaza %.2f m³ (interior %.2f) · cerrado %.2f · %d segmentos (rejilla %dx%dx%d)\n",
                so.solidVolume, so.enclosedVolume, inner, so.sealedVolume, so.segments, so.nx, so.ny, so.nz);
    std::printf("    con cubierta: hueco %.2f m³, cerrado %.2f · con boquete: hueco %.2f m³\n",
                sd.enclosedVolume, sd.sealedVolume, sh.enclosedVolume);
    // La voxelización es CONSERVADORA (una tabla de 0,1 m ocupa 1-2 celdas de 0,1 m): el reparto material/hueco
    // se mueve, pero la ENVOLVENTE —lo que desplaza agua— es la del casco: L·B·D hasta la borda.
    const double env = so.solidVolume + so.enclosedVolume, envTh = open.L * open.B * open.D;
    std::printf("    envolvente abierta %.2f m³ (L·B·D %.2f)\n", env, envTh);
    CHECK(std::abs(env - envTh) / envTh < 0.03, "el bote abierto desplaza su envolvente hasta la borda (3 %)");
    CHECK(so.enclosedVolume > 0.75 * inner, "el interior cuenta como hueco que desplaza");
    CHECK(so.sealedVolume == 0.0, "y no es estanco: se inunda si el agua pasa la borda");
    CHECK(sd.sealedVolume > 0.75 * inner && sd.sealedVolume == sd.enclosedVolume, "con cubierta el interior queda CERRADO");
    CHECK(sh.enclosedVolume < 0.01 * inner, "con un boquete en el fondo el interior no desplaza nada");
    (void)a;
}

static void hullDraft(bool pressure) {
    Barge bg;
    const double mass = 40000.0;
    Sim s(bg, mass, 0.1, -0.5, pressure);
    const auto t0 = std::chrono::steady_clock::now();
    s.run(30.0);
    // Promedio de 10 s: sin el amortiguamiento de fábrica de Jolt la barcaza sigue meciéndose un poco
    // (el agua solo frena con la presión de la piel; la radiación de olas no está).
    double Tsum = 0.0;
    for (int i = 0; i < 600; ++i) { s.run(1.0 / 60.0); Tsum += -s.height(); }
    const double msFrame = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 2400.0;   // 40 s a 60 Hz
    const double T = Tsum / 600.0, theory = mass / (Haruka::Physics::PhysicsEngine::kWaterDensity * bg.L * bg.B);
    std::printf("    40 t en 10x4 m: calado %.3f m (Arquimedes %.3f, %+.1f %%) · escora %.2f° · %d segmentos · %.3f ms/frame de fisica\n",
                T, theory, 100.0 * (T - theory) / theory, s.heelDeg(), s.st.segments, msFrame);
    CHECK(std::abs(T - theory) / theory < 0.03, "calado de Arquimedes (3 %)");
    CHECK(s.heelDeg() < 0.5, "y flota adrizada");
    CHECK(s.b->waterByPressure == pressure, pressure ? "empujada por la PRESION sobre la piel" : "empujada por segmentos con la cota");
}
void test_hull_draft() { beginTest("hull_draft"); hullDraft(false); }
void test_hull_pressure_draft() { beginTest("hull_pressure_draft"); hullDraft(true); }

static void hullHeelGm(bool pressure) {
    Barge bg;
    const double mass = 40000.0, g = 9.81, rho = Haruka::Physics::PhysicsEngine::kWaterDensity;
    glm::dvec3 com; double Ixx;
    massProps(bg.boxes(), mass, com, Ixx);
    const double T = mass / (rho * bg.L * bg.B);
    const double GM = 0.5 * T + bg.B * bg.B / (12.0 * T) - com.y;
    // Par escorante de 3°: debe dejarla quieta a 3°.
    const double phi0 = 3.0 * kPi / 180.0;
    const double M = mass * g * GM * std::sin(phi0);
    Sim s(bg, mass, 0.1, -T, pressure);
    s.run(10.0);
    s.b->externalTorque = s.b->orientation * glm::dvec3(M, 0, 0);
    double acc = 0.0; int n = 0;
    for (int k = 0; k < 60 * 60; ++k) {
        s.b->externalTorque = s.b->orientation * glm::dvec3(M, 0, 0);
        s.eng.advance(1.0 / 60.0);
        if (k >= 60 * 40) { acc += s.heelDeg(); ++n; }
    }
    const double phi = acc / n;
    std::printf("    KG %.3f · KB %.3f · BM %.3f · GM %.3f m · par %.1f kN·m → escora %.2f° (teoria 3,00°, %+.1f %%)\n",
                com.y, 0.5 * T, bg.B * bg.B / (12.0 * T), GM, M * 1e-3, phi, 100.0 * (phi - 3.0) / 3.0);
    CHECK(std::abs(phi - 3.0) / 3.0 < 0.10, "escora bajo un par = M/(Δ·g·GM) (10 %)");

    // Suelta: balancea con su periodo propio (sin masa añadida, el modelo no la tiene).
    s.b->externalTorque = glm::dvec3(0.0);
    std::vector<double> ups;
    double prev = s.rollDeg(), t = 0.0;
    for (int k = 0; k < 60 * 20; ++k) {
        s.eng.advance(1.0 / 60.0); t += 1.0 / 60.0;
        const double r = s.rollDeg();
        if (prev < 0.0 && r >= 0.0) ups.push_back(t - (1.0 / 60.0) * r / (r - prev));
        prev = r;
    }
    const double Tth = 2.0 * kPi * std::sqrt(Ixx / (mass * g * GM));
    const double Tm = ups.size() >= 3 ? (ups.back() - ups.front()) / (ups.size() - 1) : 0.0;
    std::printf("    balanceo: periodo %.2f s (teoria sin masa anadida %.2f s, %+.1f %%) · %zu oscilaciones\n",
                Tm, Tth, Tth > 0 ? 100.0 * (Tm - Tth) / Tth : 0.0, ups.size());
    CHECK(ups.size() >= 3 && std::abs(Tm - Tth) / Tth < 0.10, "periodo de balanceo 2π·√(I/(Δ·g·GM)) (10 %)");
}
void test_hull_heel_gm() { beginTest("hull_heel_gm"); hullHeelGm(false); }
void test_hull_pressure_heel_gm() { beginTest("hull_pressure_heel_gm"); hullHeelGm(true); }

static void hullHoleSinks(bool pressure) {
    // CONTRAPRUEBA: el mismo casco con un boquete en el fondo. Sin cambiar nada más, se hunde.
    Barge ok, holed; holed.hole = true;
    Sim a(ok, 40000.0, 0.1, -1.0, pressure), b(holed, 40000.0, 0.1, -1.0, pressure);
    a.run(20.0); b.run(20.0);
    std::printf("    sin boquete: fondo a %.2f m · con boquete: fondo a %.2f m\n", a.height(), b.height());
    CHECK(a.height() > -1.2, "entera, flota");
    CHECK(b.height() < -2.5, "con un boquete en el fondo, se hunde (la cubierta bajo el agua)");
}
void test_hull_hole_sinks() { beginTest("hull_hole_sinks"); hullHoleSinks(false); }
void test_hull_pressure_hole_sinks() { beginTest("hull_pressure_hole_sinks"); hullHoleSinks(true); }

// (05-12) Un bote ABIERTO que embarca agua por la borda: con la presión, la piel empuja la envolvente y el agua que entra PESA dentro
// (los segmentos inundados). Cargado hasta que la borda queda bajo el agua, se hunde igual que por el camino de la cota.
static void hullSwamps(bool pressure) {
    Barge bg;   // 10 x 4 x 2 m abierta: envolvente 80 m³ = 82 t
    Sim s(bg, 90000.0, 0.1, -1.0, pressure);
    for (int k = 0; k < 20; ++k) {
        s.run(1.0);
        if (std::getenv("HULL_TRACE")) std::printf("      t %2d s: fondo %.2f m · escora %.1f°\n", k + 1, s.height(), s.heelDeg());
    }
    std::printf("    90 t en una barcaza abierta de 82 t de envolvente: fondo a %.2f m · escora %.1f°\n", s.height(), s.heelDeg());
    CHECK(s.height() < -2.5, "pasada la borda, se llena y se hunde");
}
void test_hull_swamps() { beginTest("hull_swamps"); hullSwamps(false); }
void test_hull_pressure_swamps() { beginTest("hull_pressure_swamps"); hullSwamps(true); }

HARUKA_REGISTER_TESTS(
    { "hull_voxel_volumes", test_hull_voxel_volumes },
    { "hull_draft", test_hull_draft },
    { "hull_heel_gm", test_hull_heel_gm },
    { "hull_hole_sinks", test_hull_hole_sinks },
    { "hull_pressure_draft", test_hull_pressure_draft },
    { "hull_pressure_heel_gm", test_hull_pressure_heel_gm },
    { "hull_pressure_hole_sinks", test_hull_pressure_hole_sinks },
    { "hull_swamps", test_hull_swamps },
    { "hull_pressure_swamps", test_hull_pressure_swamps },
);
