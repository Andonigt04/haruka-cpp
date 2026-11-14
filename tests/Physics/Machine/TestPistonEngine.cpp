// ================================================================================================
// Tests del MOTOR DE PISTONES ANALÍTICO (`Physics/Machine/PistonEngine`), montado desde su lista de
// piezas. Es el ORÁCULO de la fase 3D (cigüeñal/bielas/pistones como cuerpos con juntas): cada cosa
// que se mide aquí tiene ley cerrada o contraprueba.
//   · cinemática biela-manivela exacta (vs diferencias finitas y PMS/PMI);
//   · arrastrado sin combustible: p_PMS = p·rc^γ y trabajo neto nulo;
//   · ciclo Otto ideal: rendimiento 1 − rc^(1−γ);
//   · la relación de compresión SALE de las piezas (culata, junta, bloque, pistón);
//   · quitar una bujía de un V8 quita 1/8 del trabajo; romper una biela suelta ese pistón;
//   · con la ley de hélice (par ∝ ω²) el motor encuentra su régimen y lo sostiene.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "Haruka/Physics/Machine/PistonEngine.h"
#include "Physics/Machine/MarineDiesel.h"
#include "Physics/Machine/MarineV8.h"

using namespace Haruka::Physics::Machine;
using TestFixtures::marineV8;
using TestFixtures::marineV8Base;

namespace {
constexpr double kPi = 3.14159265358979323846;

/// Un banco de un cilindro sin pérdidas: válvulas en el PMI exacto, colector = escape = 1 bar.
EngineSpec idealSingle(double rc, bool fuel) {
    EngineSpec s;
    s.cylinders = 1; s.boreM = 0.1; s.strokeM = 0.1; s.rodM = 0.18;
    s.compressionRatio = rc;
    s.reciprocatingKg = { 0.0 };
    s.rotatingInertia = 1.0e6;          // ω constante: se mide el ciclo, no la dinámica
    s.ivcAfterBDCDeg = 0.0; s.evoBeforeBDCDeg = 0.0;
    s.exhaustP = 1.0e5;
    s.wallHeat = false; s.friction = false;
    s.advanceDeg = 1.0; s.burnDeg = 2.0;
    s.igniterOk = { (uint8_t)(fuel ? 1 : 0) };
    s.sealOk = { 1 };
    return s;
}
EngineControl fullOpenAtm() { EngineControl c; c.throttle = 1.0; c.boostP = 1.0e5; c.idleManifoldP = 1.0e5; return c; }

EnginePart* findPart(std::vector<EnginePart>& P, const std::string& id) {
    for (auto& p : P) if (p.id == id) return &p;
    return nullptr;
}

/// Trabajo indicado por ciclo a ω fija (inercia enorme), tras un ciclo de calentamiento.
double workPerCycle(PistonEngine& e, const EngineControl& ctl, double rpm, double* heat = nullptr) {
    const double w = rpm * 2.0 * kPi / 60.0;
    e.setOmega(w);
    const double tCycle = e.spec().cycleDeg() / (rpm * 6.0);
    const int n = 200;
    for (int k = 0; k < n; ++k) { e.step(tCycle / n, ctl, nullptr); e.setOmega(w); }
    e.resetWork();
    for (int k = 0; k < n; ++k) { e.step(tCycle / n, ctl, nullptr); e.setOmega(w); }
    if (heat) *heat = e.heatReleased();
    return e.indicatedWork();
}
} // namespace

void test_machine_kinematics() {
    beginTest("machine_kinematics");
    const SliderCrank k{ 0.0442, 0.145 };
    double worst1 = 0.0, worst2 = 0.0;
    for (int d = 0; d < 360; d += 7) {
        const double th = d * kPi / 180.0, h = 1e-5;
        const double fd1 = (k.s(th + h) - k.s(th - h)) / (2.0 * h);
        const double fd2 = (k.s(th + h) - 2.0 * k.s(th) + k.s(th - h)) / (h * h);
        worst1 = std::max(worst1, std::abs(fd1 - k.dsdth(th)));
        worst2 = std::max(worst2, std::abs(fd2 - k.d2sdth2(th)));
    }
    std::printf("    s(PMS) %.2e m · s(PMI) %.6f m (2r %.6f) · |ds/dθ − DF| %.1e · |d²s/dθ² − DF| %.1e\n",
                k.s(0.0), k.s(kPi), 2.0 * k.r, worst1, worst2);
    CHECK(std::abs(k.s(0.0)) < 1e-12 && std::abs(k.s(kPi) - 2.0 * k.r) < 1e-12, "PMS en 0 y PMI en 2r");
    CHECK(worst1 < 1e-8 && worst2 < 1e-4, "derivadas exactas (vs diferencias finitas)");
}

void test_machine_motoring() {
    beginTest("machine_motoring");
    // Sin chispa: la carga se comprime y se expande por la MISMA adiabática.
    const double rc = 10.0;
    PistonEngine e(idealSingle(rc, false));
    const double W = workPerCycle(e, fullOpenAtm(), 1500.0);
    double peak = 0.0;
    // Un ciclo más mirando la presión máxima.
    const double w = 1500.0 * 2.0 * kPi / 60.0;
    for (int k = 0; k < 2000; ++k) { e.step(0.08 / 2000, fullOpenAtm(), nullptr); e.setOmega(w); peak = std::max(peak, e.cylinders()[0].p); }
    const double theory = 1.0e5 * std::pow(rc, e.spec().gamma);
    const double Vd = e.spec().sweptPerCyl();
    std::printf("    p en el PMS %.3f bar (p·rc^γ %.3f) · trabajo neto del ciclo %.3f J (%.1e de p·Vd)\n",
                peak * 1e-5, theory * 1e-5, W, W / (1e5 * Vd));
    CHECK(std::abs(peak - theory) / theory < 0.005, "compresion adiabatica: p·rc^γ");
    CHECK(std::abs(W) < 1e-3 * 1e5 * Vd, "sin combustible el ciclo no da ni quita trabajo");
}

void test_machine_otto_efficiency() {
    beginTest("machine_otto_efficiency");
    // Quema casi instantánea en el PMS, sin pared ni fricción: tiene que salir el Otto ideal.
    for (double rc : { 8.0, 10.0, 12.0 }) {
        PistonEngine e(idealSingle(rc, true));
        double Q = 0.0;
        const double W = workPerCycle(e, fullOpenAtm(), 1500.0, &Q);
        const double eta = W / Q, theory = 1.0 - std::pow(rc, 1.0 - e.spec().gamma);
        std::printf("    rc %.0f · rendimiento %.4f (Otto %.4f, %+.2f %%) · Q %.0f J\n", rc, eta, theory, 100.0 * (eta - theory) / theory, Q);
        CHECK(std::abs(eta - theory) / theory < 0.02, "rendimiento del ciclo Otto ideal (2 %)");
    }
}

void test_machine_parts_compression() {
    beginTest("machine_parts_compression");
    // La relación de compresión NO se declara: sale de la culata, la junta, el bloque y el pistón.
    auto P = marineV8();
    std::vector<std::string> issues;
    const EngineSpec a = assembleEngine(P, marineV8Base(), &issues);
    const double A = a.pistonArea(), Vd = a.sweptPerCyl();
    const double Vc = 64e-6 + (0.001 + 0.0006) * A + 5e-6;
    const double expect = (Vd + Vc) / Vc;
    findPart(P, "gasket_left")->dims[0].second = 0.002;   // junta gruesa: una de las dos manda (la mayor)
    const EngineSpec b = assembleEngine(P, marineV8Base());
    const double VcB = 64e-6 + (0.002 + 0.0006) * A + 5e-6;
    std::printf("    V8 5,7 L: %.0f cc · rc %.2f (esperado %.2f) · junta de 2 mm: rc %.2f (%.2f) · avisos %zu\n",
                a.displacement() * 1e6, a.compressionRatio, expect, b.compressionRatio, (Vd + VcB) / VcB, issues.size());
    for (const auto& s : issues) std::printf("      aviso: %s\n", s.c_str());
    CHECK(std::abs(a.displacement() * 1e3 - 5.73) < 0.02, "cilindrada 5,7 L de las medidas de las piezas");
    CHECK(std::abs(a.compressionRatio - expect) < 1e-9, "relacion de compresion = (Vd+Vc)/Vc de las piezas");
    CHECK(std::abs(b.compressionRatio - (Vd + VcB) / VcB) < 1e-9 && b.compressionRatio < a.compressionRatio,
          "una junta mas gruesa baja la compresion");
    CHECK(issues.empty(), "la lista del V8 esta completa");
}

void test_machine_misfire() {
    beginTest("machine_misfire");
    auto P = marineV8();
    EngineControl ctl; ctl.throttle = 1.0;
    auto workOf = [&](const std::vector<EnginePart>& parts) {
        EngineSpec s = assembleEngine(parts, marineV8Base());
        s.rotatingInertia = 1e6;
        PistonEngine e(s);
        return workPerCycle(e, ctl, 3000.0);
    };
    const double W8 = workOf(P);
    findPart(P, "spark_plug_3")->ok = false;
    const double W7 = workOf(P);
    findPart(P, "spark_plug_3")->ok = true;
    findPart(P, "rod_5")->ok = false;
    const double Wrod = workOf(P);
    std::printf("    trabajo indicado por ciclo a 3000 rpm: 8 bujias %.0f J · sin la 3 %.0f J (%.3f) · biela 5 rota %.0f J (%.3f)\n",
                W8, W7, W7 / W8, Wrod, Wrod / W8);
    // Sin chispa el cilindro sigue comprimiendo y expandiendo (y bombeando): pierde algo más de 1/8.
    CHECK(W7 / W8 > 0.80 && W7 / W8 < 0.875, "sin una bujia el V8 pierde ~1/8 del trabajo (algo mas: ese cilindro bombea)");
    // Con la biela rota el pistón ya no está unido: tampoco bombea, así que pierde ~1/8 justo.
    CHECK(Wrod / W8 > 0.85 && Wrod / W8 < 0.90, "con una biela rota el piston queda suelto: pierde 1/8");
}

void test_machine_propeller_steady() {
    beginTest("machine_propeller_steady");
    // V8 con su inercia REAL, contra la ley de hélice: par ∝ ω². Arranca con el motor de arranque.
    const EngineSpec s = assembleEngine(marineV8(), marineV8Base());
    PistonEngine e(s);
    const double k = 400.0 / std::pow(4500.0 * 2.0 * kPi / 60.0, 2.0);   // 400 N·m a 4500 rpm
    auto load = [&](double w) { return k * w * std::abs(w); };
    EngineControl ctl; ctl.throttle = 0.0; ctl.starterTorque = 150.0;
    const double dt = 1.0 / 120.0;
    // Arranque: el motor de arranque hasta 300 rpm, luego solo.
    double t = 0.0;
    for (; t < 3.0 && e.rpm() < 300.0; t += dt) e.step(dt, ctl, load);
    const double tStart = t;
    ctl.starterTorque = 0.0;
    for (int i = 0; i < 480; ++i) e.step(dt, ctl, load);
    const double idle = e.rpm(), idleMap = e.readout().manifoldP;
    ctl.throttle = 1.0;
    for (int i = 0; i < 1200; ++i) e.step(dt, ctl, load);   // 10 s a plena carga
    double sumRpm = 0.0, minRpm = 1e9, maxRpm = 0.0, sumBrake = 0.0, sumLoad = 0.0, fuel = 0.0, peakP = 0.0;
    const int N = 120;
    for (int i = 0; i < N; ++i) {
        e.step(dt, ctl, load);
        const auto& r = e.readout();
        sumRpm += r.rpm; minRpm = std::min(minRpm, r.rpm); maxRpm = std::max(maxRpm, r.rpm);
        sumBrake += r.brakeTorque; sumLoad += r.loadTorque; fuel += r.fuelKgPerS * dt;
        for (const auto& c : e.cylinders()) peakP = std::max(peakP, c.peakP);
    }
    const double rpm = sumRpm / N, brake = sumBrake / N, loadT = sumLoad / N;
    const double kW = brake * rpm * 2.0 * kPi / 60.0 * 1e-3;
    const double bsfc = fuel / (kW * 1.0) * 3.6e6;   // g/kWh (fuel kg en 1 s)
    std::printf("    colector al ralenti %.2f bar, a plena carga %.2f bar\n", idleMap * 1e-5, e.readout().manifoldP * 1e-5);
    std::printf("    arranca en %.2f s · ralenti (mariposa 0) %.0f rpm · plena carga %.0f rpm (%.0f..%.0f) · par al freno %.0f N·m vs helice %.0f · %.0f kW · consumo %.0f g/kWh · pico %.0f bar · rc %.2f\n",
                tStart, idle, rpm, minRpm, maxRpm, brake, loadT, kW, bsfc, peakP * 1e-5, s.compressionRatio);
    CHECK(tStart < 3.0, "el motor de arranque lo pone en marcha");
    CHECK(idle > 500.0 && idle < 1100.0, "al ralenti se sostiene solo (500-1100 rpm)");
    // ⚠️ Real al ralentí: 0,3-0,4 bar. Sale menos porque no hay GAS RESIDUAL (el escape que se queda en
    // la cámara y diluye la carga a baja carga), y el paso de ralentí (35 mm²) es un supuesto.
    CHECK(idleMap > 0.1e5 && idleMap < 0.6e5, "con la mariposa cerrada el colector queda en vacio (0,1-0,6 bar)");
    CHECK(rpm > 3500.0 && rpm < 6000.0, "a plena carga encuentra su regimen contra la helice");
    CHECK((maxRpm - minRpm) / rpm < 0.02, "y lo sostiene (±1 %)");
    CHECK(std::abs(brake - loadT) / loadT < 0.03, "en regimen el par al freno iguala al de la helice");
    CHECK(kW > 150.0 && kW < 320.0, "potencia de un V8 marino de 5,7 L (150-320 kW)");
    CHECK(bsfc > 220.0 && bsfc < 400.0, "consumo especifico de un motor de gasolina (220-400 g/kWh)");
}

void test_machine_double_acting() {
    beginTest("machine_double_acting");
    // DOBLE EFECTO ideal: la cámara de abajo hace el mismo ciclo con área A − A_vástago. El trabajo por
    // vuelta tiene que ser el de arriba × (1 + A_abajo/A).
    auto mk = [](bool da) {
        EngineSpec s = idealSingle(12.0, true);
        s.cycle = Cycle::TwoStroke; s.portDeg = 1.0;   // lumbreras abiertas 2° en el PMI: casi el ciclo ideal
        s.doubleActing = da; s.rodDiameterM = 0.04;
        s.igniterOk.assign(s.chambers(), 1); s.sealOk.assign(s.chambers(), 1);
        return s;
    };
    PistonEngine one(mk(false)), two(mk(true));
    const double W1 = workPerCycle(one, fullOpenAtm(), 1500.0), W2 = workPerCycle(two, fullOpenAtm(), 1500.0);
    const double ratio = 1.0 + two.spec().lowerArea() / two.spec().pistonArea();
    std::printf("    simple %.1f J/vuelta · doble efecto %.1f J/vuelta · cociente %.4f (1 + A_abajo/A = %.4f)\n", W1, W2, W2 / W1, ratio);
    CHECK(std::abs(W2 / W1 - ratio) < 0.01, "la camara de abajo suma su area sin vastago");
}

void test_machine_marine_diesel() {
    beginTest("machine_marine_diesel");
    // El diésel del acorazado, desde sus piezas: 9 cilindros de doble efecto, 2T, cruceta.
    std::vector<std::string> issues;
    auto P = TestFixtures::marineDieselDA9();
    const EngineSpec s = assembleEngine(P, TestFixtures::marineDieselBase(), &issues);
    for (const auto& i : issues) std::printf("      aviso: %s\n", i.c_str());
    PistonEngine e(s);
    // Carga de hélice: ~5 MW a 450 rpm.
    const double w450 = 450.0 * 2.0 * kPi / 60.0, k = (5.0e6 / w450) / (w450 * w450);
    auto load = [&](double w) { return k * w * std::abs(w); };
    EngineControl ctl; ctl.boostP = 1.35e5; ctl.throttle = 0.0; ctl.starterTorque = 2.0e5;   // aire de arranque
    const double dt = 1.0 / 60.0;
    double t = 0.0;
    // El aire de arranque lo mueve varias VUELTAS (no hasta un régimen: hasta que encienda).
    for (; t < 3.0; t += dt) e.step(dt, ctl, load);
    const double crankRpm = e.rpm();
    ctl.starterTorque = 0.0;
    for (int i = 0; i < 600; ++i) e.step(dt, ctl, load);
    const double idle = e.rpm();
    ctl.throttle = 1.0;
    for (int i = 0; i < 60 * 40; ++i) e.step(dt, ctl, load);
    double rpm = 0, brake = 0, fuel = 0, peak = 0;
    for (int i = 0; i < 120; ++i) {
        e.step(dt, ctl, load);
        rpm += e.rpm(); brake += e.readout().brakeTorque; fuel += e.readout().fuelKgPerS * dt;
        for (const auto& c : e.cylinders()) peak = std::max(peak, c.peakP);
    }
    rpm /= 120; brake /= 120;
    const double MW = brake * rpm * 2.0 * kPi / 60.0 * 1e-6;
    const double bsfc = fuel / 2.0 / (MW * 1e3) * 3.6e6;   // g/kWh (fuel en 2 s)
    // Con un inyector sano por cámara basta; sin los dos de arriba del 4, esa cámara no enciende.
    for (auto& p : P) if (p.id == "inyector_sup_4_0" || p.id == "inyector_sup_4_1") p.ok = false;
    const EngineSpec s2 = assembleEngine(P, TestFixtures::marineDieselBase());
    std::printf("    aire de arranque 3 s: %.0f rpm\n", crankRpm);
    std::printf("    %d cil. x 2 camaras · %.0f L · rc %.1f · arranca en %.1f s · ralenti %.0f rpm · a cremallera llena %.0f rpm, %.2f MW (%.0f CV) · %.0f g/kWh · pico %.0f bar\n",
                s.cylinders, s.chamberDisplacement() * 1e3, s.compressionRatio, t, idle, rpm, MW, MW * 1e6 / 735.5, bsfc, peak * 1e-5);
    std::printf("    sin los inyectores de arriba del 4: camara de arriba %s, la de abajo %s\n",
                s2.igniterOk[3] ? "enciende" : "NO enciende", s2.igniterOk[9 + 3] ? "enciende" : "NO enciende");
    CHECK(issues.empty(), "la lista del diesel esta completa");
    CHECK(s.doubleActing && s.chambers() == 18, "doble efecto: 18 camaras");
    CHECK(idle > 30.0, "arranca con aire y se sostiene al ralenti");
    CHECK(rpm > 300.0 && rpm < 600.0, "regimen de un diesel lento de cruceta (300-600 rpm)");
    CHECK(MW > 3.0 && MW < 10.0, "potencia de un diesel de 9 cilindros de doble efecto (3-10 MW)");
    CHECK(bsfc > 160.0 && bsfc < 260.0, "consumo de un diesel grande (160-260 g/kWh)");
    CHECK(!s2.igniterOk[3] && s2.igniterOk[12], "cada camara enciende con sus inyectores");
}

HARUKA_REGISTER_TESTS(
    { "machine_kinematics", test_machine_kinematics },
    { "machine_motoring", test_machine_motoring },
    { "machine_otto_efficiency", test_machine_otto_efficiency },
    { "machine_parts_compression", test_machine_parts_compression },
    { "machine_misfire", test_machine_misfire },
    { "machine_propeller_steady", test_machine_propeller_steady },
    { "machine_double_acting", test_machine_double_acting },
    { "machine_marine_diesel", test_machine_marine_diesel },
);
