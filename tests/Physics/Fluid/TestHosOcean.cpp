// ================================================================================================
// Tests del MAR ABIERTO EN AGUA HONDA (`Physics/Fluid/HosOcean`, método espectral de orden alto).
// Andoni, 2026-10-24: las columnas no valen en agua honda (kh > 3); el HOS tiene la dispersión exacta
// a cualquier kh y la no linealidad sale de las ecuaciones. Cada propiedad contra su solución conocida
// y su contraprueba:
//   · una ola lineal va al periodo de Airy, en agua honda y con fondo, y conserva su energía;
//   · una ola de Stokes empinada va MÁS RÁPIDA que la lineal, lo que dice Stokes: c = c0·(1 + ½(ka)²)
//     (contraprueba: la misma ola baja, no);
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Core/Modules.h"

#include <chrono>
#include <cmath>
#include <complex>
#include <atomic>
#include <thread>
#include <vector>
#include <functional>
#include <cstdlib>
#include <string>

#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Physics/Fluid/HosOcean.h"
#include "Haruka/Physics/Fluid/FineSea.h"
#include "Haruka/Physics/Fluid/SeaLadder.h"
#include "Haruka/Core/Jobs/JobSystem.h"

namespace {
using Haruka::Physics::Fluid::HosOcean;
constexpr double kPi = 3.141592653589793;

// La fase del modo (m, 0) de η a lo largo del tiempo, desenrollada: una ola que va hacia +x con
// η ∝ cos(kx − ωt) tiene fase −ωt.
struct PhaseTrack {
    double prev = 0.0, acc = 0.0; bool first = true;
    double operator()(std::complex<double> z) {
        const double a = std::arg(z);
        if (first) { first = false; prev = a; acc = a; return acc; }
        double d = a - prev;
        while (d > kPi) d -= 2.0 * kPi;
        while (d < -kPi) d += 2.0 * kPi;
        prev = a; acc += d;
        return acc;
    }
};
} // namespace

void test_hos_linear() {
    beginTest("hos_linear");
    // Una ola pequeña (ka = 0,001) de λ = 25 m en un trozo de 100 m, en agua honda y sobre 4 m de fondo
    // (kh 1): su frecuencia es la de Airy, ω² = g·k·tanh(kh), sin decirle cuál es. 20 periodos.
    // ⚠️ Pequeña de verdad: con ka 0,01 y kh 1 la corrección de Stokes ya es 1,2e-4 (medido +1,08e-4).
    const double L = 100.0, g = 9.81, k = 2.0 * kPi / 25.0, a = 0.001 / k;
    for (double depth : { 0.0, 4.0 }) {
        HosOcean o;
        HosOcean::Params p; p.n = 32; p.length = L; p.depth = depth; p.order = 3;
        o.init(p);
        const double th = depth > 0.0 ? std::tanh(k * depth) : 1.0, om = std::sqrt(g * k * th);
        o.setState([=](double x, double) { return a * std::cos(k * x); },
                   [=](double x, double) { return g * a / om * std::sin(k * x); });
        const double E0 = o.energy(), T = 2.0 * kPi / om;
        PhaseTrack ph;
        const double ph0 = ph(o.etaMode(4, 0));
        const int n = 400;
        double phase = ph0;
        for (int i = 0; i < n; ++i) { o.step(20.0 * T / n); phase = ph(o.etaMode(4, 0)); }
        const double omMeas = -(phase - ph0) / (20.0 * T), err = omMeas / om - 1.0;
        const double dE = o.energy() / E0 - 1.0;
        std::printf("    %s · omega %.5f rad/s (Airy %.5f, %+.4f %%) · energia %+.2e tras 20 periodos · %d subpasos por paso\n",
                    depth > 0.0 ? "fondo 4 m (kh 1)" : "agua honda      ", omMeas, om, 100.0 * err, dE, o.lastSubsteps());
        CHECK(std::abs(err) < 1e-4, "la ola va a la frecuencia de Airy");
        CHECK(std::abs(dE) < 1e-4, "y conserva su energia");
    }
}

void test_hos_stokes() {
    beginTest("hos_stokes");
    // Una ola EMPINADA (ka = 0,2) en agua honda: la física no lineal (Stokes 1847) dice que va más
    // rápida que la lineal, c = c0·(1 + ½(ka)²) = +2 %. Se arranca con la ola de Stokes de 3er orden
    // (η con sus armónicos 2 y 3; φ = a·c·e^{kz}·sin θ evaluado en la superficie) y se mide la
    // velocidad de su fase en 10 periodos. Contraprueba: la MISMA ola, baja (ka 0,02), va a c0: lo
    // que la acelera es su amplitud, no un sesgo de la malla.
    const double L = 100.0, g = 9.81, k = 2.0 * kPi / 25.0;
    const double c0 = std::sqrt(g / k);
    double cMeas[2], cTh[2];
    for (int lin = 0; lin < 2; ++lin) {
        const double ka = lin ? 0.02 : 0.2, a = ka / k, cS = c0 * (1.0 + 0.5 * ka * ka);
        cTh[lin] = cS;
        HosOcean o;
        HosOcean::Params p; p.n = 64; p.length = L; p.order = 3;
        o.init(p);
        auto eta = [=](double x) {
            const double t = k * x;
            return a * (std::cos(t) + 0.5 * ka * std::cos(2.0 * t) + 0.375 * ka * ka * std::cos(3.0 * t));
        };
        o.setState([=](double x, double) { return eta(x); },
                   [=](double x, double) { return a * cS * std::exp(k * eta(x)) * std::sin(k * x); });
        const double E0 = o.energy(), T = 25.0 / cS;
        PhaseTrack ph;
        const double ph0 = ph(o.etaMode(4, 0));
        double phase = ph0;
        const int n = 400;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) { o.step(10.0 * T / n); phase = ph(o.etaMode(4, 0)); }
        const double cpu = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        cMeas[lin] = -(phase - ph0) / (10.0 * T) / k;
        const double dE = o.energy() / E0 - 1.0;
        std::printf("    ka %.2f · c %.4f m/s (lineal %.4f, Stokes %.4f) · %+.2f %% sobre la lineal · energia %+.1e · %.2f s de CPU\n",
                    ka, cMeas[lin], c0, cS, 100.0 * (cMeas[lin] / c0 - 1.0), dE, cpu);
        // El HOS de orden M conserva la energía hasta O((ka)^(M+1)): con ka 0,2, medido en 10 periodos
        // M 2 / 3 / 4 → +9,4e-4 / −1,8e-4 / −7,8e-5 (converge; M 4 cuesta 9 veces más). La velocidad ya
        // es la misma con M 3 y M 4 (6,3800), a 0,04 % de Stokes de 5º orden.
        CHECK(std::abs(dE) < (ka > 0.1 ? 5e-4 : 1e-6), "la energia se conserva (hasta el orden del desarrollo)");
    }
    CHECK(std::abs(cMeas[0] / cTh[0] - 1.0) < 0.002, "la ola empinada va a la velocidad de Stokes (0,2 %)");
    CHECK(std::abs(cMeas[1] / c0 - 1.0) < 0.0005, "CONTRAPRUEBA: la baja va a la lineal");
}

void test_hos_wind() {
    beginTest("hos_wind");
    // EL AIRE, CON LA LEY MEDIDA (Plant 1982, `AirOnWater::kPlant`): γ/ω = β·(u*/c)²·cos θ para la energía de una
    // ola mientras vaya más despacio que el viento en su dirección; freno si va contra él. Una ola sola de λ 5,1 m en
    // agua honda (c 2,8 m/s) bajo viento sin ráfagas: su energía cambia a esa tasa, medida contra la misma ola sin
    // viento. Contrapruebas: a favor GANA, en contra PIERDE, y con viento más lento que ella NI GANA NI PIERDE (la
    // entrada se corta cuando la ola alcanza al viento, como en WAM).
    namespace Air = Haruka::Physics::Fluid::AirOnWater;
    const double L = 20.4, g = 9.81, k = 2.0 * kPi / (L / 4.0), a = 0.01 / k;
    const double om = std::sqrt(g * k), c = om / k, T = 100.0;
    struct Case { double U; const char* name; };
    const Case cases[4] = { { 0.0, "sin viento" }, { 10.0, "a favor 10 m/s" }, { -10.0, "en contra 10 m/s" }, { 2.0, "a favor 2 m/s (mas lento que la ola)" } };
    double E[4];
    for (int q = 0; q < 4; ++q) {
        HosOcean o;
        HosOcean::Params p; p.n = 64; p.length = L; p.order = 3;
        o.init(p);
        o.setState([=](double x, double) { return a * std::cos(k * x); },
                   [=](double x, double) { return g * a / om * std::sin(k * x); });
        if (cases[q].U != 0.0) o.setWind(glm::dvec2(cases[q].U, 0.0), Air::kShelter, 0.0);
        const double E0 = o.energy();
        for (int i = 0; i < 200; ++i) o.step(T / 200);
        E[q] = o.energy() / E0;
    }
    double meas[4] = {};
    for (int q = 1; q < 4; ++q) {
        const double U = cases[q].U, Us = std::abs(U), cosT = U > 0.0 ? 1.0 : -1.0;
        const double us2 = Air::dragCd(Us) * Us * Us;
        const double gam = (cosT > 0.0 && c >= U) ? 0.0 : Air::kPlant * us2 / (c * c) * cosT * om;
        meas[q] = std::log(E[q] / E[0]) / T;
        std::printf("    %s · energia x%.4f (sin viento x%.6f) · tasa %+.2e 1/s (Plant %+.2e)\n",
                    cases[q].name, E[q], E[0], meas[q], gam);
        if (gam != 0.0) CHECK(meas[q] * gam > 0.0 && std::abs(meas[q] / gam - 1.0) < 0.1, "la tasa es la medida (Plant, 10 %)");
    }
    CHECK(E[1] > E[0] && E[2] < E[0], "a favor gana; en contra pierde");
    CHECK(std::abs(meas[3]) < 0.02 * std::abs(meas[1]), "con viento mas lento que la ola, ni gana ni pierde (< 2 % de la tasa a favor)");
}
void test_hos_breaking() {
    beginTest("hos_breaking");
    // LA OLA EMPINADA ROMPE EN AGUA HONDA, SIN QUE NADIE LE DIGA DÓNDE: un tren de Stokes con dos
    // bandas laterales pequeñas (10 %) se modula solo (inestabilidad de Benjamin-Feir, física no
    // lineal) y las crestas del grupo se empinan hasta romper. Con rotura, la cresta que adelanta su
    // agua (Barthelemy, B > 0,85) disipa con la viscosidad de Tian et al. (2012) y la energía BAJA.
    // Contraprueba: sin rotura el flujo potencial sigue más allá de donde vale y revienta (o gana
    // energía, que un flujo sin viscosidad no puede); y una ola baja también se modula pero no rompe.
    // Medido (2026-10-24): con rotura 369 roturas y −46,5 % en 60 periodos; sin ella revienta; la baja
    // 0 roturas y 0,0 %. ⚠️ Pendiente comparar la pérdida con canales (Tulin y Waseda 1999).
    // Portadora en el modo 4 de 64: sus armónicos (hasta el 7º) quedan lejos de la cola, donde actúa el
    // sumidero (ver `HosOcean::tailSink`). ⚠️ Con el modo 8 el 3er armónico caía en él y el sumidero
    // hacía de rotura: con y sin rotura se perdía lo mismo, 36 % (medido).
    const double L = 100.0, g = 9.81, k = 2.0 * kPi / (L / 4.0), dk = 2.0 * kPi / L;
    const double T = 2.0 * kPi / std::sqrt(g * k);
    struct Run { double ka; bool brk; const char* name; };
    const Run runs[3] = { { 0.25, true, "empinada, con rotura" }, { 0.25, false, "empinada, sin rotura" }, { 0.10, true, "baja, con rotura" } };
    double lost[3] = {}; bool fin[3] = {}; long events[3] = {};
    for (int r = 0; r < 3; ++r) {
        const double a = runs[r].ka / k, eps = 0.1 * a;
        HosOcean o;
        HosOcean::Params p; p.n = 64; p.length = L; p.order = 3;
        o.init(p);
        o.setBreaking(runs[r].brk);
        o.setState([=](double x, double) { return a * std::cos(k * x) + eps * std::cos((k - dk) * x) + eps * std::cos((k + dk) * x); },
                   [=](double x, double) {
                       auto ph = [&](double kk, double amp) { return g * amp / std::sqrt(g * kk) * std::sin(kk * x); };
                       return ph(k, a) + ph(k - dk, eps) + ph(k + dk, eps);
                   });
        const double E0 = o.energy();
        const auto t0 = std::chrono::steady_clock::now();
        fin[r] = true;
        const int NS = 300;
        for (int i = 0; i < NS && fin[r]; ++i) { o.step(60.0 * T / NS); fin[r] = std::isfinite(o.significantHeight()); }
        lost[r] = fin[r] ? 1.0 - o.energy() / E0 : 1.0;
        events[r] = o.breakingEvents();
        std::printf("    ka %.2f %s · %s · %ld roturas · energia perdida %.1f %% · %.1f s de CPU\n",
                    runs[r].ka, runs[r].name, fin[r] ? "60 periodos" : "REVIENTA", events[r], 100.0 * lost[r],
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    CHECK(fin[0] && events[0] > 0 && lost[0] > 0.01 && lost[0] < 0.5, "la empinada rompe, disipa y sigue");
    CHECK(!fin[1] || lost[1] < -0.05, "CONTRAPRUEBA: sin rotura sale algo imposible (gana energia o revienta)");
    CHECK(fin[2] && events[2] == 0 && std::abs(lost[2]) < 5e-3, "CONTRAPRUEBA: la baja no rompe (ni pierde mas que el truncamiento)");
}
void test_hos_parallel_same() {
    beginTest("hos_parallel_same");
    // Repartido entre hilos (`setParallel`) da el MISMO mar que en serie, bit a bit, con viento,
    // ráfagas y roturas (el servidor lo repite con otro número de hilos). Y lo que se gana, a la malla en que se reparte
    // (01-11: N 256, la del grueso; con N 128 la FFT ya no se reparte —los ayudantes tardan más en despertar que el
    // pase— y lo demás es poco: x1,0-1,2).
    auto make = [](HosOcean& o) {
        HosOcean::Params p; p.n = 256; p.length = 20.0; p.order = 3;
        o.init(p);
        o.setState([](double x, double y) { return 0.03 * std::cos(2.0 * kPi * 3.0 * x / 10.0 + 0.4 * y); }, nullptr);
        o.setWind(glm::dvec2(10.0, 2.0));
    };
    HosOcean a, b;
    make(a); make(b);
    // El pool del motor (el mismo que usa el juego: `Core::Jobs::parallelFor`), con sus hilos ya vivos.
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    Haruka::Core::Jobs::JobSystem js(hw - 1);
    b.setParallel([&js](size_t n, const std::function<void(size_t)>& fn) {
        js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame);
    });
    double tA = 0.0, tB = 0.0;
    for (int i = 0; i < 8; ++i) {
        auto t0 = std::chrono::steady_clock::now(); a.step(0.25);
        auto t1 = std::chrono::steady_clock::now(); b.step(0.25);
        auto t2 = std::chrono::steady_clock::now();
        tA += std::chrono::duration<double>(t1 - t0).count(); tB += std::chrono::duration<double>(t2 - t1).count();
    }
    double maxDiff = 0.0;
    for (size_t c = 0; c < a.elevation().size(); ++c) maxDiff = std::max(maxDiff, std::abs(a.elevation()[c] - b.elevation()[c]));
    std::printf("    256 puntos, 2 s con viento: serie %.2f s · repartido %.2f s (x%.1f, %u hilos) · Hs %.4f m · %ld roturas · diferencia %.1e m\n",
                tA, tB, tA / std::max(tB, 1e-9), hw, a.significantHeight(),
                a.breakingEvents(), maxDiff);
    CHECK(maxDiff == 0.0, "repartido == serie, bit a bit");
    CHECK(tB < tA, "y va mas rapido");
}
void test_hos_refine_exact() {
    beginTest("hos_refine_exact");
    // AFINAR LA MALLA (`refine`, 2N con el mismo L) no cambia el mar: misma energía, misma cota en los
    // puntos de antes, y después evoluciona IGUAL que el mismo mar puesto directamente en la malla fina
    // (contraprueba: el de la malla gruesa sigue, y ese sí se separa: le faltan los modos cortos que
    // crea la no linealidad). Es lo que deja seguir el arranque con una malla más fina sin rehacerlo.
    // Dos olas que caben enteras en el trozo (modos (4, 0) y (4, 3)): si no, cada malla las proyecta distinto.
    const double dk = 2.0 * kPi / 100.0, k1 = 4.0 * dk;
    auto eta = [=](double x, double y) { return 0.2 / k1 * std::cos(k1 * x) + 0.01 * std::cos(dk * (4.0 * x + 3.0 * y)); };
    auto make = [&](HosOcean& o, int n) {
        HosOcean::Params p; p.n = n; p.length = 100.0; p.order = 3;
        o.init(p);
        o.setState(eta, nullptr);
    };
    HosOcean o, fine, coarse;
    make(o, 32); make(fine, 64); make(coarse, 32);
    const double E0 = o.energy();
    const auto e0 = o.elevation();
    o.refine();
    const double E1 = o.energy();
    double maxDiff = 0.0;
    for (int j = 0; j < 32; ++j) for (int i = 0; i < 32; ++i)
        maxDiff = std::max(maxDiff, std::abs(o.elevation()[(size_t)(2 * j) * 64 + 2 * i] - e0[(size_t)j * 32 + i]));
    for (int s = 0; s < 40; ++s) { o.step(0.25); fine.step(0.25); coarse.step(0.25); }
    double dFine = 0.0, dCoarse = 0.0;
    for (int j = 0; j < 32; ++j) for (int i = 0; i < 32; ++i) {
        const double v = o.elevation()[(size_t)(2 * j) * 64 + 2 * i];
        dFine = std::max(dFine, std::abs(v - fine.elevation()[(size_t)(2 * j) * 64 + 2 * i]));
        dCoarse = std::max(dCoarse, std::abs(v - coarse.elevation()[(size_t)j * 32 + i]));
    }
    std::printf("    32 -> %d puntos · energia rel %.1e · cota en los puntos de antes %.1e m · 10 s despues: frente a la fina %.1e m, frente a la gruesa %.1e m\n",
                o.n(), std::abs(E1 / E0 - 1.0), maxDiff, dFine, dCoarse);
    CHECK(o.n() == 64 && std::abs(o.length() - 100.0) < 1e-12, "2N, mismo trozo");
    CHECK(std::abs(E1 / E0 - 1.0) < 1e-12, "misma energia");
    CHECK(maxDiff < 1e-12, "misma cota en los puntos de antes");
    CHECK(dFine < 1e-9, "y evoluciona como el mismo mar en la malla fina");
    CHECK(dCoarse > 100.0 * std::max(dFine, 1e-12), "contraprueba: la gruesa se separa");
}
void test_hos_froude_scale() {
    beginTest("hos_froude_scale");
    // SEMEJANZA DE FROUDE (`froudeScale`): el mismo mar con viento, ráfagas, sumidero y rotura, escalado ×s
    // (s = 2: longitudes ×4, tiempos ×2) y avanzado s·T es el original avanzado T visto a escala: η ×s² en
    // los mismos puntos. Dos mares: olas que VIAJAN (φs de verdad; contraprueba: con φs ×s² en vez de ×s³
    // no sale) y una ola QUIETA empinada que ROMPE (las mismas roturas en los dos).
    const double kp = 2.0 * kPi / 8.0, s = 2.0;
    for (int standing = 0; standing < 2; ++standing) {
        auto make = [&](HosOcean& o) {
            HosOcean::Params p; p.n = 32; p.length = 40.0; p.order = 3;
            o.init(p);
            const double k2 = kp * std::sqrt(1.25), w1 = std::sqrt(9.81 * kp), w2 = std::sqrt(9.81 * k2);
            const double a1 = (standing ? 0.25 : 0.30) / kp, a2 = 0.05 / kp;
            auto eta = [=](double x, double y) { return a1 * std::cos(kp * x) + a2 * std::cos(kp * (x + 0.5 * y) + 1.0); };
            if (standing) o.setState(eta, nullptr);
            else o.setState(eta, [=](double x, double y) { return 9.81 * a1 / w1 * std::sin(kp * x) + 9.81 * a2 / w2 * std::sin(kp * (x + 0.5 * y) + 1.0); });
            o.setWind(glm::dvec2(10.0, 3.0));
        };
        HosOcean a, b, bad;
        make(a); make(b); make(bad);
        b.froudeScale(s);
        bad.froudeScale(s);
        {   // LO ÚNICO QUE NO ESCALA es la Cd del aire (Wu: crece con U; el aire de verdad no es semejante por Froude, ver
            // `AirOnWater::kPlant`): se compensa con la escala de la ley para comprobar que TODO LO DEMÁS sí es exacto.
            namespace Air = Haruka::Physics::Fluid::AirOnWater;
            const double Ua = glm::length(a.wind()), Ub = glm::length(b.wind());
            for (HosOcean* o : { &b, &bad }) o->setWind(o->wind(), Air::kShelter * Air::dragCd(Ua) / Air::dragCd(Ub), o->phillips());
        }
        {   // contraprueba: φs con el exponente equivocado (×s² en vez de ×s³)
            std::vector<std::complex<double>> p = bad.phiHat();
            for (auto& v : p) v /= s;
            bad.setSpectralState(bad.etaHat(), p, bad.time());
        }
        for (int i = 0; i < 40; ++i) { a.step(0.25); b.step(0.25 * s); bad.step(0.25 * s); }
        double dGood = 0.0, dBad = 0.0, amp = 0.0;
        const auto &ea = a.elevation(), &eb = b.elevation(), &ex = bad.elevation();
        for (size_t c = 0; c < ea.size(); ++c) {
            amp = std::max(amp, std::abs(ea[c]));
            dGood = std::max(dGood, std::abs(eb[c] / (s * s) - ea[c]));
            const double db = std::abs(ex[c] / (s * s) - ea[c]);
            dBad = std::isfinite(db) ? std::max(dBad, db) : 1e300;   // reventar también es "no sale"
            if (!std::isfinite(eb[c])) dGood = 1e300;
        }
        std::printf("    %s, s = 2, 10 s del original · ola %.3f m · escalado/s^2 frente al original %.1e m · con phi x s^2 %.1e m · roturas %ld / %ld\n",
                    standing ? "ola quieta" : "olas que viajan", amp, dGood, dBad, a.breakingEvents(), b.breakingEvents());
        CHECK(std::abs(b.length() - 160.0) < 1e-12 && std::abs(b.time() - 2.0 * a.time()) < 1e-9, "trozo ×s² y hora ×s");
        CHECK(dGood < 1e-9 * std::max(amp, 1.0), "el mar escalado es el original a escala (exacto)");
        if (standing) {
            CHECK(a.breakingEvents() > 10, "la ola quieta rompe (si no, no mide nada)");
            CHECK(a.breakingEvents() == b.breakingEvents(), "con las mismas roturas");
        } else {
            CHECK(dBad > 1e-3 * amp, "contraprueba: con phi x s^2 (en vez de s^3) no sale");
        }
    }
}
void test_hos_breaking_diag() {
    beginTest("hos_breaking_diag");
    // DIAGNÓSTICO (no va en la suite sin `HOS_DIAG_LOAD`): desde un estado guardado del arranque, quién
    // pone las roturas y cuánta energía se llevan. Mismo estado, 200 s, con los dos criterios / solo la
    // pendiente de Tian / sin rotura.
    const char* path = std::getenv("HOS_DIAG_LOAD");
    if (!path) { std::printf("    (sin HOS_DIAG_LOAD)\n"); return; }
    Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency()) - 1);
    // Con `HOS_DIAG_BUDGET=1`, el BALANCE: todo / sin viento / sin el sumidero de la cola / sin rotura —
    // la diferencia con "todo" es lo que pone o quita cada término.
    struct V { bool b, s, on, wind, sink; const char* name; };
    const bool budget = std::getenv("HOS_DIAG_BUDGET") != nullptr;
    const V crit[3] = { { true, true, true, true, true, "Barthelemy + pendiente" }, { false, true, true, true, true, "solo pendiente (Tian)" },
                        { false, false, false, true, true, "sin rotura" } };
    const V bud[4]  = { { true, true, true, true, true, "todo" }, { true, true, true, false, true, "sin viento" },
                        { true, true, true, true, false, "sin sumidero de la cola" }, { false, false, false, true, true, "sin rotura" } };
    const V* vs = budget ? bud : crit;
    // `HOS_DIAG_ONLY=i`: solo la variante i (la 0 es "todo").
    const int only = std::getenv("HOS_DIAG_ONLY") ? std::atoi(std::getenv("HOS_DIAG_ONLY")) : -1;
    const int nv = budget ? 4 : 3;
    const double T = std::getenv("HOS_DIAG_T") ? std::atof(std::getenv("HOS_DIAG_T")) : 200.0;
    for (int iv = 0; iv < nv; ++iv) {
        if (only >= 0 && iv != only) continue;
        const V& v = vs[iv];
        HosOcean o;
        o.setParallel([&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); });
        CHECK(o.load(path), "carga el estado");
        o.setBreaking(v.on);
        o.setBreakingCriteria(v.b, v.s);
        if (!v.wind) o.setWind(glm::dvec2(0.0));
        o.setTailSink(v.sink);
        if (const char* m = std::getenv("HOS_DIAG_SINK")) o.setTailSinkRate(std::atof(m));   // ×tasa del sumidero
        const double E0 = o.energy(), H0 = o.significantHeight(), t0 = o.time();
        bool fin = true;
        const auto c0 = std::chrono::steady_clock::now();
        // `HOS_DIAG_EVERY=s`: cada s segundos, Hs y las roturas en curso (vida, largo, área con ν).
        const double every = std::getenv("HOS_DIAG_EVERY") ? std::atof(std::getenv("HOS_DIAG_EVERY")) : 0.0;
        double nextRep = t0 + every;
        while (o.time() < t0 + T - 1e-9 && fin) {
            o.step(std::min(0.5, t0 + T - o.time()));
            fin = std::isfinite(o.significantHeight());
            if (every > 0.0 && o.time() >= nextRep - 1e-9) {
                const auto bs = o.breakerStats();
                double slope = 0.0;
                { const auto& e = o.elevation(); const int n = o.n(); const double dx = o.length() / n;
                  for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i)
                      slope = std::max({ slope, std::abs(e[(size_t)j * n + (i + 1) % n] - e[(size_t)j * n + i]) / dx,
                                         std::abs(e[(size_t)((j + 1) % n) * n + i] - e[(size_t)j * n + i]) / dx }); }
                std::printf("      t+%6.1f s · Hs %.4f m · pendiente max %.2f · roturas en curso %d (total %ld) · vida max %.1f s · largo max %.1f m · area con viscosidad %.1f %% · nu max %.2e · 2nu.k2.h %.2f · %d subpasos\n",
                            o.time() - t0, o.significantHeight(), slope, bs.active, o.breakingEvents(), bs.maxLifeS, bs.maxLenM, 100.0 * bs.viscousFraction,
                            bs.maxNu, bs.diffNumber, o.lastSubsteps());
                nextRep += every;
            }
        }
        std::printf("    %-24s · %s · Hs %.4f -> %.4f m · energia %+.1f %% · roturas %ld (cinematico %ld, pendiente %ld) · %.0f s CPU\n",
                    v.name, fin ? "bien" : "REVIENTA", H0, o.significantHeight(), 100.0 * (o.energy() / E0 - 1.0),
                    o.breakingEvents(), o.breakingByKinematic(), o.breakingBySlope(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count());
    }
}
void test_hos_spinup() {
    beginTest("hos_spinup");
    // EL MAR SE LEVANTA SOLO, EN AGUA HONDA (A5): un trozo periódico en calma bajo viento constante.
    // Solo el aire como presión (Phillips + Jeffreys) y el agua (HOS): ningún espectro. Se COMPARA
    // (nunca se le da) con el crecimiento observado limitado por duración (SPM 1984 / JONSWAP):
    // g·Hs/U² = 0,0016·x̂^½, g·Tp/U = 0,2857·x̂^⅓, fetch equivalente g·t/U = 68,8·x̂^⅔.
    // POR ETAPAS: el mar empieza en olas cortas (en la Tierra, de centímetros): se arranca en un trozo
    // de 0,25·U²/g y se DOBLA cada vez que el pico pasa de L/4 (mismo N, mismo coste por etapa).
    // Medido (2026-10-24, `SPINUP_T=1500`, 857 s de CPU): g·t/U 865 / 1297 / 1500 → Hs 0,116 / 0,166 /
    // 0,203 m (observado 0,109 / 0,148 / 0,165), λ pico 1,70 / 3,40 / 3,40 m (observado 1,66 / 2,50 /
    // 2,89; va a saltos de modo). Antes de g·t/U ≈ 400 va con retraso: la semilla (en la Tierra, olas de
    // cm con tensión superficial, que aquí no hay). En la suite va corto (g·t/U 100: que no reviente);
    // con `SPINUP_T` ≥ 800 compara con lo observado. `SPINUP_N` puntos, `SPINUP_L` lado inicial en U²/g.
    // ⚠️ La celda inicial no puede bajar de ~0,004·U²/g: con 0,002 (N 128 en 0,25·U²/g) la ola más corta
    // que empuja el viento (c ≈ U/20) crece a ~0,4/s, más que lo que la rotura frena, y revienta en
    // g·t/U ≈ 70 (medido). Con 0,004 (N 128 en 0,5·U²/g, pasos ω·h 2) aún revienta en g·t/U ≈ 216: la
    // etapa inicial va al límite (la rotura llega justo). Con N 128, empezar en 1·U²/g (celda 0,008).
    const double U = 10.0, g = 9.81, Lu = U * U / g;
    const double tEnd = std::getenv("SPINUP_T") ? std::atof(std::getenv("SPINUP_T")) : 100.0;
    HosOcean o;
    HosOcean::Params p;
    p.n = std::getenv("SPINUP_N") ? std::atoi(std::getenv("SPINUP_N")) : 64;
    p.length = (std::getenv("SPINUP_L") ? std::atof(std::getenv("SPINUP_L")) : 0.25) * Lu;
    p.order = 3;
    o.init(p);
    o.setWind(glm::dvec2(U, 0.0));
    Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency()) - 1);   // el pool del motor
    o.setParallel([&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); });
    // `SPINUP_SAVE=archivo`: guarda el estado en cada informe (punto de control) y al final; si ya
    // existe, SIGUE desde él.
    const char* savePath = std::getenv("SPINUP_SAVE");
    if (savePath && o.load(savePath)) {
        std::printf("    sigue desde %s: g.t/U %.0f, trozo %.2f m, %d puntos\n", savePath, o.time() * g / U, o.length(), o.n());
        // `SPINUP_REFINE=N`: afina la malla del estado cargado hasta N puntos (exacto, `refine`) para que
        // quepa la cola corta, donde el viento mete la energía (Andoni 2026-10-24: N 128 → 256).
        const int want = std::getenv("SPINUP_REFINE") ? std::atoi(std::getenv("SPINUP_REFINE")) : 0;
        while (o.n() < want) o.refine();
        if (want) std::printf("      -> malla afinada a %d puntos (%.3f m)\n", o.n(), o.length() / o.n());
    }
    else if (const char* seedS = std::getenv("SPINUP_SEED")) {
        // CAOS CON SEMILLA, SOLO PARA EL EXPERIMENTO (Andoni 2026-10-25: "semilla pero temporal para
        // tests"): en vez de la calma, ruido BLANCO —un valor al azar por punto, todos los modos por
        // igual, ninguna forma de espectro— de Hs `SPINUP_SEED_HS`·U²/g, φs = 0. Para ver si la física
        // olvida el principio y llega a lo observado igual que desde la calma.
        const uint64_t seed = std::strtoull(seedS, nullptr, 10);
        const double hs0 = (std::getenv("SPINUP_SEED_HS") ? std::atof(std::getenv("SPINUP_SEED_HS")) : 1e-3) * Lu;
        const double amp = hs0 / 4.0 * std::sqrt(3.0);   // uniforme en [−a, a]: σ = a/√3, Hs = 4σ
        const double dx = o.length() / o.n();
        o.setState([&](double x, double y) {
            uint64_t h = (uint64_t)std::llround(x / dx) * 0x9E3779B97F4A7C15ull ^ (uint64_t)std::llround(y / dx) * 0xC2B2AE3D27D4EB4Full
                       ^ seed * 0xD6E8FEB86659FD93ull;
            h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 27; h *= 0x94D049BB133111EBull; h ^= h >> 31;
            return amp * ((double)(h >> 11) * (2.0 / 9007199254740992.0) - 1.0);
        }, nullptr);
        std::printf("    arranque con caos de semilla %llu: Hs %.4f m (%.4f U2/g) en ruido blanco\n",
                    (unsigned long long)seed, o.significantHeight(), o.significantHeight() / Lu);
    }
    p.length = o.length(); p.n = o.n();   // el estado manda (cargado o afinado)
    // `SPINUP_WIND_POINTS` (corte del viento, puntos por ola) y `SPINUP_SINK` (tasa del sumidero de la cola), para
    // separar qué pierde el mar al doblar el trozo. Se reponen tras cada doblado (`init` no debe decidir por ellos).
    const auto applyKnobs = [&o] {
        if (const char* s = std::getenv("SPINUP_WIND_POINTS")) o.setWindPointsPerWave(std::atof(s));
        if (const char* s = std::getenv("SPINUP_SINK")) { o.setTailSinkRate(std::atof(s)); o.setTailSink(std::atof(s) > 0.0); }
        if (const char* s = std::getenv("SPINUP_BREAK")) o.setBreaking(std::atoi(s) != 0);
    };
    applyKnobs();
    // `SPINUP_DOUBLE_K`: el trozo se dobla cuando el pico baja a este número de modos (por defecto N/16).
    const double doubleK = std::getenv("SPINUP_DOUBLE_K") ? std::atof(std::getenv("SPINUP_DOUBLE_K")) : p.n / 16.0;
    std::printf("    trozo %.1f m (%.2f U2/g) · %d puntos (%.3f m) · U %.0f m/s\n", p.length, p.length / Lu, p.n, p.length / p.n, U);
    const auto t0 = std::chrono::steady_clock::now();
    double hs = 0.0, hsObs = 0.0, lamLast = 0.0, lamObs = 0.0;
    bool finite = true;
    // `SPINUP_EVERY=Δ`: informe (y punto de control) cada Δ de g·t/U en vez de cada ×1,5 (para ver dónde
    // se tuerce un arranque largo).
    const double every = std::getenv("SPINUP_EVERY") ? std::atof(std::getenv("SPINUP_EVERY")) : 0.0;
    auto next = [every](double r) { return every > 0.0 ? r + every : r * 1.5; };
    double report = every > 0.0 ? std::floor(o.time() * g / U / every) * every + every : 10.0;
    while (report * U / g < o.time() + 1e-9) report = next(report);   // al seguir, desde el próximo informe
    for (; ; report = next(report)) {
        const double tTo = std::min(report, tEnd) * U / g;
        while (o.time() < tTo - 1e-9 && finite) {
            o.step(std::min(0.5, tTo - o.time()));
            finite = std::isfinite(o.significantHeight());
        }
        hs = o.significantHeight();
        // Cuando el pico pasa de L/4, el trozo se dobla.
        {
            const auto sp0 = o.spectrum();
            const int n0 = o.n();
            int bi0 = 0, bj0 = 0; double b0 = 0.0;
            for (int j = 0; j < n0; ++j) for (int i = 0; i < n0; ++i)
                if (sp0[(size_t)j * n0 + i] > b0 && (i || j)) { b0 = sp0[(size_t)j * n0 + i]; bi0 = i; bj0 = j; }
            const double kk = std::hypot((double)(bi0 < n0 / 2 ? bi0 : bi0 - n0), (double)(bj0 < n0 / 2 ? bj0 : bj0 - n0));
            // Se dobla cuando el pico baja a N/16 modos (λp ≥ 16 puntos: el viento lo empuja y le
            // quedan modos más largos a los que bajar). ⚠️ Con "pico ≥ L/4" y N 64 el trozo de 41 m
            // aguantó de g·t/U 1 946 a 9 853: las olas largas eran solo los modos 1-3 y el pico no
            // bajaba (Hs −48 % y λp −41 % a g·t/U 20 000, medido).
            // Y solo si de verdad hay MAR: pendiente del pico Hs·k > 0,01. Con el agua aún en calma el
            // "pico" es la respuesta forzada de las ráfagas a la escala del trozo (pendiente ~1e-5), y
            // doblar por ella dejaba la malla sin las olas cortas que tienen que crecer (medido: 652 m a
            // g·t/U 114 y el mar sin crecer).
            const double kp = 2.0 * kPi * kk / o.length();
            // LA VALIDEZ DE LA SERIE (2026-10-25): la ola más corta de la malla, k_máx = π·N/L, con Hs
            // encima: si k_máx·Hs pasa de `SPINUP_KH` (2) la serie de orden 3 diverge en la escala de la
            // malla y revienta (medido: N 256 con celdas de 8 cm a k_máx·Hs ≈ 4,3 en g·t/U 600-680; el
            // sumidero ×10 solo lo retrasaba). La malla tiene que engrosar a la vez que crece el mar.
            const double kH = std::getenv("SPINUP_KH") ? std::atof(std::getenv("SPINUP_KH")) : 2.0;
            const bool tooFine = kPi * o.n() / o.length() * o.significantHeight() > kH;
            if (kk > 0.0 && (kk <= doubleK || tooFine) && o.significantHeight() * kp > 0.01) {
                if (tooFine && kk > doubleK)
                    std::printf("      (k_max.Hs %.2f > %.1f: la malla tiene que engrosar)\n", kPi * o.n() / o.length() * o.significantHeight(), kH);
                const double lostE = o.doubleDomain();
                applyKnobs();
                std::printf("      -> trozo doblado a %.2f m (se van %.1f %% de la energia)\n", o.length(), 100.0 * lostE);
                p.length = o.length();
            }
        }
        // El modo más energético (en |k|), y la pendiente más empinada.
        const auto sp = o.spectrum();
        const int n = p.n;
        int bi = 0, bj = 0; double best = 0.0;
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i)
            if (sp[(size_t)j * n + i] > best && (i || j)) { best = sp[(size_t)j * n + i]; bi = i; bj = j; }
        const int ii = bi < n / 2 ? bi : bi - n, jj = bj < n / 2 ? bj : bj - n;
        const double lam = p.length / std::max(1e-9, std::hypot((double)ii, (double)jj));
        double slope = 0.0;
        const auto& e = o.elevation();
        const double dx = p.length / n;
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i)
            slope = std::max(slope, std::abs(e[(size_t)j * n + (i + 1) % n] - e[(size_t)j * n + i]) / dx);
        const double tHat = o.time() * g / U, xh = std::pow(tHat / 68.8, 1.5);
        // Con su tope de mar DESARROLLADO (SPM 1984: g·Hs/U² = 0,243, g·Tp/U = 8,13).
        const double hsJ = std::min(0.0016 * std::sqrt(xh), 0.243) * Lu, tpJ = std::min(0.2857 * std::cbrt(xh), 8.13) * U / g;
        const double lpJ = g * tpJ * tpJ / (2.0 * kPi);
        hsObs = hsJ; lamLast = lam; lamObs = lpJ;
        // La COLA: fracción de la varianza de η en olas que el viento ya no empuja (más cortas que
        // 8 puntos) — si crece, la energía se apila en la escala de la malla.
        double vAll = 0.0, vTail = 0.0;
        const double kW = o.windKMax(), dkS = 2.0 * kPi / p.length;
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
            const double kx = dkS * (i < n / 2 ? i : i - n), ky = dkS * (j < n / 2 ? j : j - n);
            const double v = sp[(size_t)j * n + i];
            vAll += v; if (std::hypot(kx, ky) > kW) vTail += v;
        }
        std::printf("    g.t/U %6.0f · Hs %.4f m (observado %.4f) · lambda pico %.2f m (observado %.2f) · pendiente max %.2f · cola %.2e · %d subpasos · %ld roturas · %.0f s CPU\n",
                    tHat, hs, hsJ, lam, lpJ, slope, vAll > 0.0 ? vTail / vAll : 0.0, o.lastSubsteps(), o.breakingEvents(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        if (std::getenv("SPINUP_BANDS")) {
            // La varianza de η por octavas de |índice| de la malla, y la energía total.
            double b[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
            for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
                const double m = std::hypot((double)(i < n / 2 ? i : i - n), (double)(j < n / 2 ? j : j - n));
                b[m < 16.0 ? 0 : m < 32.0 ? 1 : m < 64.0 ? 2 : m < 128.0 ? 3 : 4] += sp[(size_t)j * n + i];
            }
            std::printf("      E %.5e · varianza por modos <16 %.3e · 16-32 %.3e · 32-64 %.3e · 64-128 %.3e · >128 %.3e\n",
                        o.energy(), b[0], b[1], b[2], b[3], b[4]);
        }
        if (savePath && finite) o.save(savePath);
        if (!finite || report >= tEnd) break;
    }
    CHECK(finite, "el estado sigue siendo finito");
    CHECK(hs > 0.0, "con viento el mar se levanta");
    if (tEnd >= 800.0) {
        CHECK(std::abs(hs / hsObs - 1.0) < 0.3, "Hs como lo observado (JONSWAP, 30 %)");
        CHECK(std::abs(lamLast / lamObs - 1.0) < 0.4, "y su ola de pico (40 %: el pico va a saltos de modo)");
    }
}


void test_hos_riding_modulation() {
    beginTest("hos_riding_modulation");
    // EL TROZO FINO VA CON LA SUPERFICIE DE UNA OLA LARGA (`HosOcean::setRide`): solo el marco (g_eff normal a la
    // superficie, estiramiento del trozo material), ninguna fórmula de olas. Lo que se sabe (Longuet-Higgins y
    // Stewart 1960, agua honda): la ola corta es más CORTA y más ALTA en la cresta larga, a = a0·(1 + ε·cos θ),
    // k = k0·(1 + ε·cos θ), con ε la pendiente larga a·k. Ola larga lineal de λ 40 m; el marco de un punto de su
    // superficie: θ = −ω·t, g_eff = g·(1 − ε·cos θ) (la partícula de la cresta acelera hacia abajo), ∂u/∂x =
    // −ε·ω·sin θ. Ola corta de λ 0,25 m (σ/ω ≈ 12.6: casi adiabática) en un trozo de 4 m (N 128), pequeña (ka
    // 0,005). Se mide la amplitud de la ola que va hacia +x (η̂ + i·k/σ·φ̂ separa la que va hacia −x) y se ajusta
    // a A·(1 + m·cos θ + n·sin θ) en 4 periodos largos. Contraprueba: sin marco, m ≈ 0.
    const double g = 9.81, kL = 2.0 * kPi / 40.0, wL = std::sqrt(g * kL), L = 4.0;
    const int idx = 16, N = 128;
    for (double eps : { 0.05, 0.1, 0.0 }) {
        HosOcean o;
        HosOcean::Params p; p.n = N; p.length = L; p.order = 3;
        o.init(p);
        o.setTailSink(false); o.setBreaking(false);
        const double k0 = 2.0 * kPi * idx / L, s0 = std::sqrt(g * k0), a0 = 0.005 / k0;
        o.setState([=](double x, double) { return a0 * std::cos(k0 * x); },
                   [=](double x, double) { return g * a0 / s0 * std::sin(k0 * x); });
        const bool ride = eps > 0.0;
        if (ride)
            o.setRide([=](double t) {
                HosOcean::Ride r;
                const double th = -wL * t;
                r.gEff = g * (1.0 - eps * std::cos(th));
                r.exx = -eps * wL * std::sin(th);
                return r;
            });
        const double TL = 2.0 * kPi / wL, tEnd = 4.0 * TL;
        const int nS = 800;
        // Mínimos cuadrados de a(t) contra (1, cos θ, sin θ).
        double M[3][3] = {}, b[3] = {};
        double kMin = 1e30, kMax = 0.0;
        for (int i = 1; i <= nS; ++i) {
            o.step(tEnd / nS);
            const double t = o.time(), th = -wL * t;
            const double kNow = 2.0 * kPi * idx / o.lengthX();
            const double gNow = ride ? g * (1.0 - eps * std::cos(th)) : g, sNow = std::sqrt(gNow * kNow);
            const std::complex<double> R = o.etaHat()[idx] + std::complex<double>(0.0, kNow / sNow) * o.phiHat()[idx];
            const double a = std::abs(R);
            const double f[3] = { 1.0, std::cos(th), std::sin(th) };
            for (int r = 0; r < 3; ++r) { b[r] += f[r] * a; for (int c = 0; c < 3; ++c) M[r][c] += f[r] * f[c]; }
            kMin = std::min(kMin, kNow); kMax = std::max(kMax, kNow);
        }
        // Resolver 3×3 (Cramer).
        auto det3 = [](double m[3][3]) {
            return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                 + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        };
        double x[3];
        const double D = det3(M);
        for (int c = 0; c < 3; ++c) {
            double Mc[3][3];
            for (int r = 0; r < 3; ++r) for (int q = 0; q < 3; ++q) Mc[r][q] = (q == c) ? b[r] : M[r][q];
            x[c] = det3(Mc) / D;
        }
        const double m = x[1] / x[0], nq = x[2] / x[0], kMod = 0.5 * (kMax - kMin) / (0.5 * (kMax + kMin));
        std::printf("    %s eps %.2f: amplitud A %.3e m (a0 %.3e) · modulacion m %.4f (LH&S %.4f, %+.1f %%), cuadratura %.4f · k %+.4f\n",
                    ride ? "con marco" : "sin marco", eps, x[0], a0, m, eps, eps > 0.0 ? 100.0 * (m / eps - 1.0) : 0.0, nq, kMod);
        if (ride) {
            CHECK(std::abs(m / eps - 1.0) < 0.15, "la ola corta crece en la cresta larga lo que dicen Longuet-Higgins y Stewart (15 %)");
            CHECK(std::abs(nq) < 0.3 * eps, "y en fase con la cresta (no adelantada ni atrasada)");
            CHECK(std::abs(kMod / eps - 1.0) < 0.1, "y se acorta lo mismo (el trozo material)");
        } else {
            CHECK(std::abs(m) < 0.005 && std::abs(nq) < 0.005, "contraprueba: sin marco no se modula");
        }
    }
}

void test_hos_surface_frame() {
    beginTest("hos_surface_frame");
    // EL MARCO QUE DA UN MAR a un trozo fino pegado a su superficie (`HosOcean::frameAt`), contra la ola lineal de
    // agua honda η = a·cos(k·x): u = a·ω·cos, ∂u/∂x = −a·ω·k·sin, a_z = −ω²·a·cos. Con una ola corta encima que
    // NO entra (kMax por debajo de ella). Y en diagonal (las componentes cruzadas).
    const double g = 9.81, L = 100.0, a = 0.2;
    double worst = 0.0;
    for (int dir = 0; dir < 2; ++dir) {
        HosOcean o;
        HosOcean::Params p; p.n = 32; p.length = L; p.order = 3;
        o.init(p);
        const int ix = 4, iy = dir ? 4 : 0;
        const double kx = 2.0 * kPi * ix / L, ky = 2.0 * kPi * iy / L, k = std::hypot(kx, ky), w = std::sqrt(g * k);
        const double kS = 2.0 * kPi * 12 / L, wS = std::sqrt(g * kS);
        o.setState([=](double x, double y) { return a * std::cos(kx * x + ky * y) + 0.01 * std::cos(kS * x); },
                   [=](double x, double y) { return g * a / w * std::sin(kx * x + ky * y) + g * 0.01 / wS * std::sin(kS * x); });
        for (int q = 0; q < 7; ++q) {
            const double x = 3.7 + 11.3 * q, y = 1.1 + 5.9 * q, th = kx * x + ky * y;
            const auto f = o.frameAt(x, y, 0.5 * (k + kS));
            const double ux = a * w * std::cos(th) * kx / k, uy = a * w * std::cos(th) * ky / k;
            const double exx = -a * w * std::sin(th) * kx * kx / k, eyy = -a * w * std::sin(th) * ky * ky / k;
            const double exy = -a * w * std::sin(th) * kx * ky / k, az = -w * w * a * std::cos(th);
            const double s = a * w * k;   // escala de los estiramientos
            worst = std::max({ worst, std::abs(f.u.x - ux) / (a * w), std::abs(f.u.y - uy) / (a * w), std::abs(f.exx - exx) / s,
                               std::abs(f.eyy - eyy) / s, std::abs(f.exy - exy) / s, std::abs(f.az - az) / (w * w * a) });
        }
    }
    std::printf("    ola larga en x y en diagonal (con una corta que no entra): peor error relativo %.2e\n", worst);
    CHECK(worst < 1e-9, "el marco es el de la ola lineal (velocidad, estiramiento, aceleracion)");
}

namespace {
double hosMss(const HosOcean& o) {   // ⟨|∇η|²⟩ del estado (Σ |k|²·|η̂|²)
    const int n = o.n();
    const double dkx = 2.0 * kPi / o.lengthX(), dky = 2.0 * kPi / o.lengthY();
    double s = 0.0;
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
        s += (dkx * ii * dkx * ii + dky * jj * dky * jj) * std::norm(o.etaHat()[(size_t)j * n + i]);
    }
    return s;
}
}

void test_fine_calm_coarse() {
    beginTest("fine_calm_coarse");
    // CONTRAPRUEBA DEL DOMINIO FINO: sobre un grueso EN CALMA el trozo fino (`FineSea`) es un HOS suelto, bit a bit
    // (el marco es g, sin estiramiento; el re-anclaje no tiene nada que deshacer).
    using Haruka::Physics::Fluid::FineSea;
    HosOcean coarse;
    HosOcean::Params pc; pc.n = 32; pc.length = 320.0; pc.order = 3;
    coarse.init(pc);
    FineSea f;
    FineSea::Params fp; fp.fine.n = 32; fp.fine.length = 10.0; fp.fine.order = 3;
    f.init(fp, glm::dvec2(5.0, 7.0));
    HosOcean ref;
    ref.init(fp.fine);
    const double k = 2.0 * kPi * 3 / 10.0, a = 0.02, w = std::sqrt(9.81 * k);
    for (HosOcean* o : { &f.sea(), &ref }) {
        o->setState([=](double x, double) { return a * std::cos(k * x); }, [=](double x, double) { return 9.81 * a / w * std::sin(k * x); });
        o->setWind(glm::dvec2(8.0, 0.0));
    }
    for (int i = 0; i < 40; ++i) {
        const auto f0 = f.frame(coarse);
        coarse.step(0.25);
        f.advance(0.25, f0, coarse);
        ref.step(0.25);
    }
    size_t diff = 0;
    for (size_t c = 0; c < ref.etaHat().size(); ++c) diff += ref.etaHat()[c] != f.sea().etaHat()[c] || ref.phiHat()[c] != f.sea().phiHat()[c];
    std::printf("    10 s con viento: %zu modos distintos de %zu · Hs %.5f / %.5f m · el punto se movio %.2e m\n", diff, ref.etaHat().size(),
                f.sea().significantHeight(), ref.significantHeight(), glm::length(f.position() - glm::dvec2(5.0, 7.0)));
    CHECK(diff == 0, "sobre un grueso en calma, el trozo fino es el HOS de siempre (bit a bit)");
}

void test_hos_band_rates() {
    beginTest("hos_band_rates");
    // F3, EL LADO DEL GRUESO (`HosOcean::setBandRates`): una ola que va a +x con tasa γ crece como e^(γ·t) en energía;
    // la de al lado, que va a −x y no tiene tasa, ni se entera. Sin viento ni rotura, pequeña (lineal).
    HosOcean o;
    HosOcean::Params p; p.n = 32; p.length = 100.0; p.order = 3;
    o.init(p);
    o.setBreaking(false);
    const double k1 = 2.0 * kPi * 3 / p.length, k2 = 2.0 * kPi * 5 / p.length, a = 1e-3;
    const double w1 = std::sqrt(9.81 * k1), w2 = std::sqrt(9.81 * k2);
    o.setState([=](double x, double) { return a * std::cos(k1 * x) + a * std::cos(-k2 * x); },
               [=](double x, double) { return 9.81 * a / w1 * std::sin(k1 * x) + 9.81 * a / w2 * std::sin(-k2 * x); });
    const int n = p.n;
    const size_t c3 = 3, cm3 = (size_t)(n - 3), c5 = 5, cm5 = (size_t)(n - 5);
    const double gam = 0.05, T = 10.0;
    std::vector<double> rA((size_t)n * n, 0.0), rB((size_t)n * n, 0.0);
    rA[c3] = gam; rB[cm3] = gam;   // la ola de +x: A del modo +3, B del modo −3 (la misma ola)
    o.setForeignBand(0.5 * k1, 1.5 * k1);
    o.setBandRates(rA, rB);
    const double e1 = std::norm(o.etaHat()[c3]), e2 = std::norm(o.etaHat()[cm5]);
    for (int i = 0; i < 100; ++i) o.step(T / 100);
    const double r1 = std::norm(o.etaHat()[c3]) / e1, r2 = std::norm(o.etaHat()[cm5]) / e2;
    std::printf("    %.0f s con gamma %.2f: la ola con tasa x%.6f (e^(gamma t) = %.6f) · la otra x%.9f · (modos %zu %zu)\n",
                T, gam, r1, std::exp(gam * T), r2, c5, cm5);
    CHECK(std::abs(r1 / std::exp(gam * T) - 1.0) < 1e-4, "la ola con tasa crece e^(gamma t) en energia");
    CHECK(std::abs(r2 - 1.0) < 1e-6, "y la que no la tiene ni se entera");
}

void test_fine_exchange() {
    beginTest("fine_exchange");
    // F3, UN DUEÑO POR ESCALA (`FineSea::exchange`), sin pasos de tiempo: los dos mares con olas en la copia (λ ≥ 3
    // celdas gruesas), el trozo girado 30° con viento a lo largo de su eje y sin rotura (sus fuentes = el abrigo).
    // Lo que tiene que pasar: el grueso NO se toca; la copia del trozo va hacia la del grueso con e^(−t/τ) intervalo
    // a intervalo; lo del trozo fuera de la copia, bit a bit; los campos, reales; y el grueso recibe tasas solo en la
    // banda de fuentes, con el signo del aire: las olas que van con el viento ganan, las que van contra él pierden.
    using Haruka::Physics::Fluid::FineSea;
    HosOcean coarse;
    HosOcean::Params pc; pc.n = 64; pc.length = 128.0; pc.order = 3;
    coarse.init(pc);
    FineSea f;
    FineSea::Params fp; fp.fine.n = 32; fp.fine.length = 16.0; fp.fine.order = 3;
    fp.axis = glm::dvec2(std::cos(kPi / 6.0), std::sin(kPi / 6.0));
    fp.exchangeS = 10.0;
    f.init(fp, glm::dvec2(0.0));
    f.sea().setBreaking(false);
    // Solo el abrigo de Jeffreys (signo fijo: U − c); las ráfagas de Phillips son presión al azar y, sin pasos de
    // tiempo, congeladas: no promedian (medido: por modo pesan más que el abrigo y dan signo al azar).
    f.sea().setWind(glm::dvec2(10.0, 0.0), Haruka::Physics::Fluid::AirOnWater::kShelter, 0.0);   // ejes del trozo
    auto seed = [](HosOcean& o, double kLo, double kHi, double aP, double aM, uint64_t s) {
        struct W { double kx, ky, w, th, a; };
        std::vector<W> ws;
        const int n = o.n();
        const double dk = 2.0 * kPi / o.length();
        uint64_t h = s * 0x9E3779B97F4A7C15ull + 1;
        auto rnd = [&h]() { h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 27; h *= 0x94D049BB133111EBull; h ^= h >> 31;
                            return (double)(h >> 11) / 9007199254740992.0; };
        for (int jj = 0; jj < n / 2; ++jj) for (int ii = -n / 2 + 1; ii < n / 2; ++ii) {
            if (jj == 0 && ii <= 0) continue;
            const double kx = dk * ii, ky = dk * jj, k = std::hypot(kx, ky);
            if (k < kLo || k > kHi) continue;
            const double w = std::sqrt(9.81 * k);
            ws.push_back({ kx, ky, w, 2.0 * kPi * rnd(), aP });
            ws.push_back({ -kx, -ky, w, 2.0 * kPi * rnd(), aM });
        }
        o.setState([&](double x, double y) { double v = 0.0; for (const W& q : ws) v += q.a * std::cos(q.kx * x + q.ky * y + q.th); return v; },
                   [&](double x, double y) { double v = 0.0; for (const W& q : ws) v += q.a * 9.81 / q.w * std::sin(q.kx * x + q.ky * y + q.th); return v; });
    };
    // El trozo, UNA ola por modo (las del medio plano, que van a todas las direcciones de 0 a 180° de su eje): con
    // las dos, el abrigo de una trabaja también sobre la otra, Re(A*·B), que gira a 2ω y solo promedia con el tiempo.
    seed(f.sea(), 0.15, 3.0, 4e-3, 0.0, 1);
    seed(coarse, 0.05, 2.0, 1e-3, 2e-3, 2);
    const auto e0f = f.sea().etaHat(), e0c = coarse.etaHat(), p0c = coarse.phiHat();
    const FineSea::BandStats b0 = f.band(coarse);
    for (int i = 0; i < 100; ++i) f.exchange(coarse, 0.1);   // 10 s = τ
    const FineSea::BandStats b1 = f.band(coarse);
    double worst = 0.0, idle = 0.0;
    for (size_t i = 0; i < b0.fineBins.size(); ++i) {
        const double d0 = b0.fineBins[i] - b0.coarseBins[i], d1 = b1.fineBins[i] - b1.coarseBins[i];
        if (b0.fineBins[i] > 1e-30 && b0.coarseBins[i] > 1e-30) worst = std::max(worst, std::abs(d1 / d0 - std::exp(-1.0)));
        else idle = std::max(idle, std::abs(d1 - d0));
    }
    const bool coarseSame = coarse.etaHat() == e0c && coarse.phiHat() == p0c;
    const double kLo = f.frameKMax(), kHi = 2.0 * kPi / (fp.bandCells * pc.length / pc.n);
    const double kSrc = 2.0 * kPi / (fp.sourceCells * pc.length / pc.n);
    size_t outF = 0;
    double herm = 0.0;
    {
        const HosOcean& o = f.sea();
        const int n = o.n();
        const double dk = 2.0 * kPi / o.length();
        const auto& e = o.etaHat();
        const glm::dvec2 ax = fp.axis, bx(-ax.y, ax.x);
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
            const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
            const double k = glm::length(dk * ii * ax + dk * jj * bx);
            const size_t c = (size_t)j * n + i, cm = (size_t)((n - j) % n) * n + (size_t)((n - i) % n);
            if ((k < kLo * 0.999 || k > kHi * 1.001) && e[c] != e0f[c]) ++outF;
            herm = std::max(herm, std::abs(e[cm] - std::conj(e[c])));
        }
    }
    // Las tasas del grueso: solo en [kSrc, kHi]; con el viento (a 30°) ganan, contra él pierden.
    size_t outR = 0, with = 0, against = 0, wrongSign = 0;
    {
        const int n = coarse.n();
        const double dk = 2.0 * kPi / coarse.length();
        const auto& rA = coarse.bandRatesA();
        const auto& rB = coarse.bandRatesB();
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
            const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
            const glm::dvec2 kv(dk * ii, dk * jj);
            const double k = glm::length(kv);
            const size_t c = (size_t)j * n + i;
            if (rA.empty()) break;
            const bool inSrc = k >= kSrc * 0.999 && k <= kHi * 1.001;
            if (!inSrc) { outR += rA[c] != 0.0 || rB[c] != 0.0; continue; }
            // A va hacia +k, B hacia −k: cada una, con su dirección frente al viento (solo las que tienen tasa).
            const double cosw = glm::dot(kv, fp.axis) / k;
            for (int wv = 0; wv < 2; ++wv) {
                const double r = wv == 0 ? rA[c] : rB[c], cw = wv == 0 ? cosw : -cosw;
                if (r == 0.0) continue;
                if (cw > 0.8) { ++with; wrongSign += !(r > 0.0); }
                if (cw < -0.8) { ++against; wrongSign += !(r < 0.0); }
            }
        }
    }
    std::printf("    copia λ %.1f-%.1f m, fuentes λ %.1f-%.1f m · copia trozo %.4e -> %.4e (grueso %.4e) · %d intervalos, "
                "frente a e^-1 peor %.1e (vacios %.1e) · grueso intacto %d · trozo fuera de copia cambiados %zu · "
                "hermiticidad %.1e · tasas: %d intervalos, media %+.2e /s, fuera de banda %zu, modos con/contra el viento "
                "(con tasa) %zu/%zu, signo mal %zu\n",
                2.0 * kPi / kHi, 2.0 * kPi / kLo, 2.0 * kPi / kHi, 2.0 * kPi / kSrc, b0.fine, b1.fine, b1.coarse, b0.bins,
                worst, idle, (int)coarseSame, outF, herm, b1.sourceBins, b1.meanRate, outR, with, against, wrongSign);
    CHECK(coarseSame, "el grueso no se toca (la copia es del trozo)");
    CHECK(b0.bins > 0 && worst < 1e-9, "la copia de cada intervalo va hacia el grueso con e^(-t/tau)");
    CHECK(idle == 0.0 && outF == 0, "y lo que no tiene pareja o no es copia, bit a bit");
    CHECK(herm < 1e-15, "los campos siguen reales");
    CHECK(b1.sourceBins > 0 && outR == 0, "el grueso recibe tasas solo en la banda de fuentes");
    CHECK(with > 0 && against > 0 && wrongSign == 0, "con el signo del aire: con el viento ganan, contra el viento pierden");
}

void test_fine_cascade() {
    beginTest("fine_cascade");
    // F3, LA CASCADA DESDE LO CORTO (`FineSea::exchange`, medida): sin olas más cortas que la copia es 0 (las dos
    // tendencias no lineales son la misma cuenta salvo redondeo); con ellas, no. Olas empinadas (k·a 0,1-0,2) para que lo no lineal pese.
    using Haruka::Physics::Fluid::FineSea;
    HosOcean coarse;
    HosOcean::Params pc; pc.n = 64; pc.length = 128.0; pc.order = 3;
    coarse.init(pc);
    double power[2] = { 0.0, 0.0 };
    for (int withShort = 0; withShort < 2; ++withShort) {
        FineSea f;
        FineSea::Params fp; fp.fine.n = 32; fp.fine.length = 16.0; fp.fine.order = 3; fp.exchangeS = 10.0;
        f.init(fp, glm::dvec2(0.0));
        f.sea().setBreaking(false);
        const double k1 = 2.0 * kPi * 2 / 16.0, k2 = 2.0 * kPi * 3 / 16.0, k3 = 2.0 * kPi * 9 / 16.0;   // λ 8, 5,3 | 1,8 m
        const double a1 = 0.1 / k1, a2 = 0.1 / k2, a3 = withShort ? 0.2 / k3 : 0.0;
        auto w = [](double k) { return std::sqrt(9.81 * k); };
        f.sea().setState([=](double x, double y) { return a1 * std::cos(k1 * x) + a2 * std::cos(k2 * y + 0.3) + a3 * std::cos(k3 * (x + y) / std::sqrt(2.0)); },
                         [=](double x, double y) { return 9.81 * (a1 / w(k1) * std::sin(k1 * x) + a2 / w(k2) * std::sin(k2 * y + 0.3)
                                                                  + a3 / w(k3) * std::sin(k3 * (x + y) / std::sqrt(2.0))); });
        f.exchange(coarse, 0.1);
        power[withShort] = f.lastExchange().cascadePower;
    }
    std::printf("    potencia de la cascada en la copia: sin olas cortas %.3e · con ellas %+.3e m3/s3\n", power[0], power[1]);
    // (No bit a bit: `setState` pasa por la FFT y deja redondeo, ~1e-17, en los modos cortos aunque la ola sea 0.)
    CHECK(std::abs(power[0]) < 1e-9 * std::abs(power[1]), "sin olas mas cortas que la copia, la cascada es 0 (redondeo)");
    CHECK(power[1] != 0.0 && std::isfinite(power[1]), "con ellas, no");
}

void test_fine_band_budget() {
    beginTest("fine_band_budget");
    // DIAGNÓSTICO (F3, ¿la rotura cuenta doble?): de dónde le viene y adónde se le va la energía a la banda compartida
    // en CADA copia (la del fino y la del grueso), desde el mismo estado: pasos de `FINE_BUDGET_T` s (10) con todo, sin
    // rotura y sin viento; la diferencia es lo que mete el viento y lo que quita la rotura (más lo que cambia lo no
    // lineal por ellos). Estados: `FINE_BUDGET=prefijo` (prefijo_fino.bin / _grueso.bin, de `fine_spinup`), `FINE_DIV`.
    using Haruka::Physics::Fluid::FineSea;
    const char* pre = std::getenv("FINE_BUDGET");
    if (!pre) { std::printf("    (sin FINE_BUDGET: se salta)\n"); return; }
    HosOcean c0, f0;
    if (!c0.load((std::string(pre) + "_grueso.bin").c_str()) || !f0.load((std::string(pre) + "_fino.bin").c_str())) {
        std::printf("    (sin estados en %s: se salta)\n", pre); return;
    }
    const glm::dvec2 U = c0.wind();
    Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency()) - 1);
    auto par = [&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); };
    const double T = std::getenv("FINE_BUDGET_T") ? std::atof(std::getenv("FINE_BUDGET_T")) : 10.0;
    FineSea::Params fp;
    fp.fine = f0.params();
    fp.axis = U / std::max(glm::length(U), 1e-9);
    std::printf("    viento grueso (%.2f, %.2f) m/s · viento fino (%.2f, %.2f) · grueso %.0f m N %d · fino %.2f m N %d · %.0f s\n",
                U.x, U.y, f0.wind().x, f0.wind().y, c0.length(), c0.n(), fp.fine.length, f0.n(), T);
    struct Case { const char* name; bool wind, brk; };
    const Case cases[] = { { "todo", true, true }, { "sin rotura", true, false }, { "sin viento", false, true } };
    double dF[3], dC[3], eF0 = 0.0, eC0 = 0.0;
    for (int k = 0; k < 3; ++k) {
        FineSea f;
        f.init(fp, glm::dvec2(0.0));
        f.sea().setSpectralState(f0.etaHat(), f0.phiHat(), f0.time());
        HosOcean c = c0;
        c.setParallel(par); f.sea().setParallel(par);
        f.sea().setWind(cases[k].wind ? glm::dvec2(glm::length(U), 0.0) : glm::dvec2(0.0));   // ejes del trozo = viento
        c.setWind(cases[k].wind ? U : glm::dvec2(0.0));
        f.sea().setBreaking(cases[k].brk); c.setBreaking(cases[k].brk);
        const FineSea::BandStats b0 = f.band(c);
        eF0 = b0.fine; eC0 = b0.coarse;
        for (double t = 0.0; t < T - 1e-9; t += 0.1) { f.sea().step(0.1); c.step(0.1); }
        const FineSea::BandStats b1 = f.band(c);
        dF[k] = (b1.fine - b0.fine) / T; dC[k] = (b1.coarse - b0.coarse) / T;
        std::printf("    %-11s banda fino %.3e -> %.3e (%+.2e /s) · grueso %.3e -> %.3e (%+.2e /s) · roturas fino %ld grueso %ld\n",
                    cases[k].name, b0.fine, b1.fine, dF[k], b0.coarse, b1.coarse, dC[k], f.sea().breakingEvents(), c.breakingEvents());
    }
    // Por unidad de energía de la banda (1/s): comparable entre las dos copias aunque tengan distinta energía.
    std::printf("    TASAS (1/s, por energia de la banda): rotura fino %+.2e grueso %+.2e · viento fino %+.2e grueso %+.2e · "
                "neto fino %+.2e grueso %+.2e\n",
                (dF[0] - dF[1]) / eF0, (dC[0] - dC[1]) / eC0, (dF[0] - dF[2]) / eF0, (dC[0] - dC[2]) / eC0, dF[0] / eF0, dC[0] / eC0);
}

void test_fine_spinup() {
    beginTest("fine_spinup");
    // EL DOMINIO FINO SE LEVANTA SOBRE EL MAR GRUESO (F2): un trozo de ~L/32 (celda ~8 cm) pegado a un punto material
    // del mar arrancado (10 m/s, desarrollado), desde la calma, con el mismo viento. Lo que se compara (nunca se da):
    // la pendiente cuadrática media del mar entero (grueso + fino) con la de Cox y Munk (1954, superficie limpia),
    // σ² = 0,003 + 0,00512·U = 0,054 a 10 m/s, que la ponen las escalas cortas (la nuestra, solo grueso: ~0,002).
    // Lo que no se resuelve (capilares, < 2 celdas) falta. En la suite: 20 s (que no reviente y que el marco actúe).
    // `FINE_SPINUP_T` (s) para el arranque largo; `FINE_SAVE=prefijo` guarda/sigue (prefijo_fino.bin / _grueso.bin);
    // `FINE_COARSE` el estado grueso (por defecto bakes/hos_sea_n256seed.bin), `FINE_COARSE_N` (128), `FINE_N` (128),
    // `FINE_DIV` (32: el lado fino = grueso / DIV).
    using Haruka::Physics::Fluid::FineSea;
    const char* cpath = std::getenv("FINE_COARSE") ? std::getenv("FINE_COARSE") : "bakes/hos_sea_n256seed.bin";
    HosOcean coarse;
    if (!coarse.load(cpath)) { std::printf("    (sin estado grueso en %s: se salta)\n", cpath); return; }
    const int cN = std::getenv("FINE_COARSE_N") ? std::atoi(std::getenv("FINE_COARSE_N")) : 128;
    while (coarse.n() > cN) coarse.coarsen();
    const glm::dvec2 U = coarse.wind();
    const double Us = glm::length(U);
    FineSea f;
    FineSea::Params fp;
    fp.fine.n = std::getenv("FINE_N") ? std::atoi(std::getenv("FINE_N")) : 128;
    fp.fine.length = coarse.length() / (std::getenv("FINE_DIV") ? std::atof(std::getenv("FINE_DIV")) : 32.0);
    fp.fine.order = 3;
    fp.axis = U / std::max(Us, 1e-9);
    fp.exchangeS = std::getenv("FINE_EXCHANGE") ? std::atof(std::getenv("FINE_EXCHANGE")) : 0.0;   // F3 (τ, s)
    fp.cascade = std::getenv("FINE_CASCADE") && std::atoi(std::getenv("FINE_CASCADE")) != 0;
    f.init(fp, glm::dvec2(0.0));
    f.sea().setWind(U);
    Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency()) - 1);
    auto par = [&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); };
    coarse.setParallel(par); f.sea().setParallel(par);
    const char* save = std::getenv("FINE_SAVE");
    const std::string fPath = save ? std::string(save) + "_fino.bin" : "", cPath = save ? std::string(save) + "_grueso.bin" : "";
    bool resumed = false;
    if (save) {
        HosOcean tf, tc;
        if (tf.load(fPath.c_str()) && tc.load(cPath.c_str())) {
            f.sea().setSpectralState(tf.etaHat(), tf.phiHat(), tf.time());
            coarse = tc; coarse.setParallel(par);
            resumed = true;
            std::printf("    sigue desde %s: t %.0f s\n", save, f.sea().time());
        }
    }
    if (const char* seedS = std::getenv("FINE_SEED"); seedS && !resumed) {
        // CAOS CON SEMILLA (`FineSea::seedChaos`): k_máx·Hs `FINE_SEED_KH` (1).
        const uint64_t seed = std::strtoull(seedS, nullptr, 10);
        f.seedChaos(seed, std::getenv("FINE_SEED_KH") ? std::atof(std::getenv("FINE_SEED_KH")) : 1.0);
        std::printf("    arranque con caos de semilla %llu: λ ≥ %.2f m, pendiente^2 %.4f, Hs %.4f m\n",
                    (unsigned long long)seed, 2.0 * kPi / f.sea().windKMax(), f.meanSquareSlope(), f.sea().significantHeight());
    }
    const double tEnd = std::getenv("FINE_SPINUP_T") ? std::atof(std::getenv("FINE_SPINUP_T")) : 20.0;
    const double dt = 0.1, cm = 0.003 + 0.00512 * Us;
    std::printf("    grueso %.0f m N %d (celda %.2f m) · fino %.2f m N %d (celda %.3f m) · U %.1f m/s · Cox-Munk %.4f\n",
                coarse.length(), coarse.n(), coarse.length() / coarse.n(), fp.fine.length, f.sea().n(), fp.fine.length / f.sea().n(), Us, cm);
    const auto t0 = std::chrono::steady_clock::now();
    double nextRep = std::floor(f.sea().time() / 10.0) * 10.0 + (tEnd > 100.0 ? 60.0 : 10.0);
    bool finite = true;
    double lnSmax = 0.0;
    while (f.sea().time() < tEnd - 1e-9 && finite) {
        const auto f0 = f.frame(coarse);
        coarse.step(dt);
        f.advance(dt, f0, coarse);
        f.exchange(coarse, dt);
        lnSmax = std::max(lnSmax, std::abs(std::log(f.sea().lengthX() / fp.fine.length)));
        finite = std::isfinite(f.sea().significantHeight()) && std::isfinite(coarse.significantHeight());
        if (f.sea().time() >= nextRep - 1e-9 || f.sea().time() >= tEnd - 1e-9 || !finite) {
            nextRep += tEnd > 100.0 ? 60.0 : 10.0;
            const double hsF = f.sea().significantHeight(), mF = f.meanSquareSlope(), mC = hosMss(coarse);
            const double kh = kPi * f.sea().n() / fp.fine.length * hsF;
            std::printf("    t %6.0f s (g.t/U %5.0f): fino Hs %.3e m, pendiente^2 %.3e · grueso %.4f · total %.4f (Cox-Munk %.4f) · kmax.Hs fino %.2f · "
                        "estiramiento max %.3f · roturas %ld · %.0f s CPU\n",
                        f.sea().time(), f.sea().time() * 9.81 / Us, hsF, mF, mC, mF + mC, cm, kh, lnSmax, f.sea().breakingEvents(),
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            const FineSea::BandStats bs = f.band(coarse);
            std::printf("      copia: fino %.3e grueso %.3e m3/s2 · fuentes al grueso: %d intervalos, tasa media %+.2e /s, "
                        "potencia %+.3e · cascada desde lo corto: potencia %+.3e, tasa %+.2e /s%s · grueso Hs %.4f m, roturas %ld\n",
                        bs.fine, bs.coarse, bs.sourceBins, bs.meanRate, bs.sourcePower, bs.cascadePower, bs.cascadeRate,
                        fp.cascade ? " (pasa)" : " (solo medida)", coarse.significantHeight(), coarse.breakingEvents());
            std::fflush(stdout);
            if (save) { f.sea().save(fPath.c_str()); coarse.save(cPath.c_str()); }
        }
    }
    CHECK(finite, "el trozo fino sobre el mar grueso no revienta");
    CHECK(lnSmax > 1e-4, "y el marco actua (el trozo se estira con el mar grueso)");
    CHECK(f.meanSquareSlope() > 0.0, "y el viento levanta olas cortas");
}
void test_hos_saturation_sink() {
    beginTest("hos_saturation_sink");
    // LA DISIPACIÓN POR SATURACIÓN (`HosOcean::setSaturationSink`, Ardhuin et al. 2010): sin viento ni rotura ni
    // sumidero de la cola, una ola casi lineal. Por debajo del umbral (B < B_r) no hace nada; por encima, la energía
    // cae con la tasa que da `sourceTendency` (la misma cuenta, medida por los pasos); y la estimada a mano con
    // B = k²/Δk·a²/2 (Δk = 0,25·k del intervalo) es del mismo orden.
    double rate[2] = { 0.0, 0.0 }, pred[2] = { 0.0, 0.0 }, sat[2] = { 0.0, 0.0 };
    const double kas[2] = { 0.003, 0.05 };
    for (int t = 0; t < 2; ++t) {
        HosOcean o;
        HosOcean::Params p; p.n = 32; p.length = 20.0; p.order = 3;
        o.init(p);
        o.setBreaking(false); o.setTailSink(false); o.setSaturationSink(true);
        const double k = 2.0 * kPi * 4 / p.length, a = kas[t] / k, w = std::sqrt(9.81 * k);
        o.setState([=](double x, double) { return a * std::cos(k * x); }, [=](double x, double) { return 9.81 * a / w * std::sin(k * x); });
        std::vector<std::complex<double>> de, dp;
        o.sourceTendency(de, dp);
        double dE = 0.0, E = 0.0;   // potencial + cinética lineal por modo: g|η̂|² … basta la de η con su pareja
        for (size_t c = 0; c < de.size(); ++c) { dE += 2.0 * (std::conj(o.etaHat()[c]) * de[c]).real(); E += std::norm(o.etaHat()[c]); }
        pred[t] = -dE / E;   // de la cota sola (ola progresiva: la mitad de la energía, la misma tasa)
        sat[t] = o.lastSaturationRatio();
        const double E0 = o.energy(), T = 0.5;   // corto: la tasa baja con la energía ((B − B_r)²)
        for (int i = 0; i < 10; ++i) o.step(T / 10);
        rate[t] = -std::log(o.energy() / E0) / T;
    }
    const double k = 2.0 * kPi * 4 / 20.0, B = k * k / (0.25 * k) * 0.5 * (0.05 / k) * (0.05 / k);
    const double hand = HosOcean::kSatC * std::sqrt(9.81 * k) * std::pow((B - HosOcean::kSatBr) / HosOcean::kSatBr, 2.0);
    std::printf("    ka %.3f: B/Br %.2f, tasa medida %.2e /s (sourceTendency %.2e) · ka %.3f: B/Br %.2f, medida %.3e /s "
                "(sourceTendency %.3e, a mano %.2e)\n", kas[0], sat[0], rate[0], pred[0], kas[1], sat[1], rate[1], pred[1], hand);
    CHECK(sat[0] < 1.0 && pred[0] == 0.0 && std::abs(rate[0]) < 1e-5, "por debajo del umbral, nada");
    CHECK(sat[1] > 1.0 && rate[1] > 0.0 && std::abs(rate[1] / pred[1] - 1.0) < 0.05, "por encima, la energia cae con la tasa de sourceTendency");
    CHECK(rate[1] > 0.3 * hand && rate[1] < 3.0 * hand, "del orden de la de a mano");
}

void test_ladder_calm_nested() {
    beginTest("ladder_calm_nested");
    // CONTRAPRUEBA DE LA ESCALERA (`SeaLadder`): grueso en calma y un primer nivel en calma sin viento; el segundo nivel,
    // con su ola y su viento, es el HOS de siempre bit a bit (el marco encadenado no mete nada si no hay nada).
    using Haruka::Physics::Fluid::FineSea;
    using Haruka::Physics::Fluid::SeaLadder;
    HosOcean coarse;
    HosOcean::Params pc; pc.n = 32; pc.length = 320.0; pc.order = 3;
    coarse.init(pc);
    SeaLadder lad;
    SeaLadder::Params lp; lp.level.fine.n = 32; lp.level.fine.order = 3;
    lp.saturation = false;   // aquí se prueba el marco: contra el HOS de siempre
    lad.init(coarse, lp);
    lad.addLevel();
    lad.level(0).sea().setWind(glm::dvec2(0.0));
    FineSea* l1 = lad.addLevel();
    CHECK(l1 && lad.levels() == 2, "dos niveles");
    if (!l1) return;
    HosOcean ref;
    ref.init(l1->sea().params());
    const double L = l1->sea().length(), k = 2.0 * kPi * 3 / L, a = 0.1 / k / 3.0, w = std::sqrt(9.81 * k);
    for (HosOcean* o : { &l1->sea(), &ref }) {
        o->setState([=](double x, double) { return a * std::cos(k * x); }, [=](double x, double) { return 9.81 * a / w * std::sin(k * x); });
        o->setWind(glm::dvec2(8.0, 0.0));
    }
    const double dt = 0.02;
    for (int i = 0; i < 200; ++i) { lad.step(dt); ref.step(dt); }
    size_t diff = 0;
    for (size_t c = 0; c < ref.etaHat().size(); ++c) diff += ref.etaHat()[c] != l1->sea().etaHat()[c] || ref.phiHat()[c] != l1->sea().phiHat()[c];
    std::printf("    niveles %.2f m / %.3f m (celdas %.3f / %.4f m) · %zu modos distintos de %zu · Hs %.5f / %.5f m\n",
                lad.level(0).sea().length(), L, lad.level(0).sea().length() / 32, L / 32, diff, ref.etaHat().size(),
                l1->sea().significantHeight(), ref.significantHeight());
    CHECK(diff == 0, "sobre niveles en calma, el nivel de abajo es el HOS de siempre (bit a bit)");
}

void test_ladder_sizing() {
    beginTest("ladder_sizing");
    // EL TAMAÑO POR EL ESPECTRO DEL PADRE (`SeaLadder::sizeFor`): el lado elegido cumple k_máx·Hs_padre(λ < 2L) ≤ el
    // objetivo y el siguiente de la rejilla (5 % más grande) no; un padre en calma da el más grande; y lo que es de
    // cada uno (`ownedBand`) va seguido, sin hueco ni solape.
    using Haruka::Physics::Fluid::SeaLadder;
    HosOcean parent;
    HosOcean::Params pp; pp.n = 128; pp.length = 160.0; pp.order = 3;   // celda 1,25 m
    parent.init(pp);
    const int n = 32;
    const double dxp = pp.length / pp.n, lMax = n * dxp / 4.0, lMin = 3.0 * dxp;
    const double calm = SeaLadder::sideFor(parent, n, 1.0, 3.0, 4.0);
    // Espectros de potencia por modo |η̂|² ∝ k^(−2q), fase al azar (q = 2 es la SATURACIÓN de Phillips: la misma pendiente²
    // en cada octava). Con q = 3 (más empinado: la energía en lo largo, como bajo el pico) la regla manda dentro de la
    // rejilla; con q = 2, k_máx·Hs(λ < 2L) NO depende de L (≈ 4·N·√(B/2): con N fijo, o vale a todo L o a ninguno); con
    // q = 1, cuanto más pequeño, peor. Sin lado válido se da el más pequeño, marcado (kh > objetivo).
    const double dk = 2.0 * kPi / pp.length;
    auto setSpectrum = [&](double q, double a0) {
        std::vector<std::complex<double>> eh((size_t)pp.n * pp.n, 0.0), ph = eh;
        uint64_t h = 7;
        auto rnd = [&h]() { h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 27; h *= 0x94D049BB133111EBull; h ^= h >> 31;
                            return (double)(h >> 11) / 9007199254740992.0; };
        const int m = pp.n;
        for (int jj = 0; jj < m / 2; ++jj) for (int ii = -m / 2 + 1; ii < m / 2; ++ii) {
            if (jj == 0 && ii <= 0) continue;
            const double kr = std::hypot((double)ii, (double)jj);   // |k| en unidades de dk
            const size_t c = (size_t)jj * m + (size_t)((ii + m) % m);
            eh[c] = std::polar(a0 * std::pow(kr, -q), 2.0 * kPi * rnd());
            eh[(size_t)((m - jj) % m) * m + (size_t)((m - ii) % m)] = std::conj(eh[c]);
        }
        parent.setSpectralState(eh, ph, 0.0);
    };
    auto khOf = [&](double L) {
        double v = 0.0;
        for (size_t c = 0; c < parent.etaHat().size(); ++c) if (parent.modeK(c) > kPi / L) v += std::norm(parent.etaHat()[c]);
        return kPi * n / L * 4.0 * std::sqrt(v);
    };
    const double qs[3] = { 3.0, 2.0, 1.0 }, a0s[3] = { 1.5, 0.05, 0.01 };
    bool rule = true, interior = false;
    for (int t = 0; t < 3; ++t) {
        setSpectrum(qs[t], a0s[t]);
        double kh = 0.0;
        const double L = SeaLadder::sideFor(parent, n, 1.0, 3.0, 4.0, &kh);
        const double khUp = L < lMax ? khOf(std::min(lMax, L / 0.95)) : 0.0;
        const bool ok = L >= lMin && L <= lMax && ((kh <= 1.0 && (L == lMax || khUp > 1.0)) || (L == lMin && kh > 1.0));
        rule = rule && ok;
        if (t == 0) interior = kh <= 1.0 && L > lMin && L < lMax;
        std::printf("    q %.0f: Hs padre %.3f m · kmax.Hs con L max %.3f / L min %.3f · elegido L %.2f m (kmax.Hs %.3f%s)\n", qs[t],
                    parent.significantHeight(), khOf(lMax), khOf(lMin), L, kh, kh > 1.0 ? ", SIN LADO VALIDO" : "");
    }
    std::printf("    calma: L %.2f m (rejilla %.2f-%.2f)\n", calm, lMin, lMax);
    // N DEL ESPECTRO (`sizeFor`): saturado y más fuerte (k_máx·Hs ∝ N, ~1,3 con 32): con 32 no hay lado válido, con 16
    // sí; el mismo con mucho más (×4): ninguna, se da 8 marcado.
    setSpectrum(2.0, 0.15);
    const SeaLadder::Size s16 = SeaLadder::sizeFor(parent, 8, 32, 1.0, 3.0, 2.5);
    setSpectrum(2.0, 0.6);
    const SeaLadder::Size s8 = SeaLadder::sizeFor(parent, 8, 32, 1.0, 3.0, 2.5);
    // Lo que le sobra al de ×12 es la banda del padre (energía en lo largo): el MARCO se la queda (`frameFor`).
    setSpectrum(1.0, 0.2);   // la energía en lo corto (por encima de la banda del padre): ni el marco basta
    const SeaLadder::Size sBad = SeaLadder::sizeFor(parent, 8, 32, 1.0, 3.0, 2.5);
    std::printf("    N del espectro: saturado x3 -> N %d, L %.2f m, kmax.Hs %.3f (%s, marco x%.2f) · x12 -> N %d, L %.2f m, kmax.Hs %.3f "
                "(%s, marco x%.2f) · energia en lo corto -> %s\n",
                s16.n, s16.length, s16.kh, s16.valid ? "valido" : "marcado", s16.frameK * s16.length / kPi,
                s8.n, s8.length, s8.kh, s8.valid ? "valido" : "marcado", s8.frameK * s8.length / kPi, sBad.valid ? "valido" : "marcado");
    CHECK(s16.n == 16 && s16.valid && s16.frameK == kPi / s16.length, "con el mar saturado la N baja hasta que vale (marco de siempre)");
    CHECK(s8.valid && s8.kh <= 1.0 && s8.frameK > kPi / s8.length && s8.frameK <= 2.0 * kPi / (3.0 * dxp) * (1.0 + 1e-9),
          "si ninguna vale, el marco se queda con banda del padre (sin pasar de ella) y la cota vale");
    CHECK(!sBad.valid, "y si lo que sobra no es la banda del padre, marcado");
    CHECK(calm == lMax, "con el padre en calma, el nivel mas grande");
    CHECK(rule, "el lado mas grande que cumple la regla (o el mas pequenio, marcado, si ninguno)");
    CHECK(interior, "con la energia en lo largo la regla manda dentro de la rejilla");
    // Las bandas de cada uno en una escalera de tres.
    SeaLadder lad;
    SeaLadder::Params lp; lp.level.fine.n = 32; lp.level.fine.order = 3; lp.minCellM = 1e-4;
    lad.init(parent, lp);
    lad.addLevel(); lad.addLevel(); lad.addLevel();
    bool cont = lad.levels() == 3;
    double lo0, hi0;
    lad.ownedBand(-1, lo0, hi0);
    cont = cont && lo0 == 0.0;
    double prevHi = hi0;
    for (int i = 0; i < lad.levels(); ++i) {
        double lo, hi;
        lad.ownedBand(i, lo, hi);
        cont = cont && lo == prevHi && hi > lo && lo > lad.level(i).frameKMax()
                    && lad.level(i).sea().length() <= 0.5 * lad.parentOf(i).length();
        std::printf("    nivel %d: L %.3f m, celda %.4f m, suyo λ %.3f-%.3f m\n", i, lad.level(i).sea().length(),
                    lad.level(i).sea().length() / lad.level(i).sea().n(), 2.0 * kPi / std::min(hi, 1e12), 2.0 * kPi / lo);
        prevHi = hi;
    }
    CHECK(cont && prevHi > 1e299, "cada escala tiene un duenio, seguidas, el ultimo hasta el final, y cada nivel cabe en su padre");
}

void test_ladder_spinup() {
    beginTest("ladder_spinup");
    // LA ESCALERA SOBRE EL MAR SERVIDO (10 m/s): niveles de `LADDER_N` (32) celdas, cada uno de su tamaño por el espectro
    // de su padre en el momento de crecer, con caos (`LADDER_SEED`, 1; 0 = calma) y F3 (τ `LADDER_TAU` 20 s, cascada si
    // `LADDER_CASCADE`). Crece un nivel cada `LADDER_GROW_S` (30 s) mientras quepa (hasta ~1 cm). Se mira (nunca se da):
    // la validez de cada nivel (k_máx·Hs ≤ 2) y la pendiente² del mar entero, cada escala en su dueño, frente a Cox y
    // Munk: con MANCHA (sin capilares, 0,008 + 0,00156·U: lo que la escalera de gravedad debería dar) y LIMPIA
    // (0,003 + 0,00512·U: cuando haya nivel capilar). Suite: 10 s. `LADDER_T` (s), `LADDER_COARSE`, `LADDER_COARSE_N` (256).
    using Haruka::Physics::Fluid::SeaLadder;
    auto env = [](const char* k, double d) { const char* v = std::getenv(k); return v ? std::atof(v) : d; };
    const char* cpath = std::getenv("LADDER_COARSE") ? std::getenv("LADDER_COARSE") : "bakes/hos_sea_n256seed.bin";
    HosOcean coarse;
    if (!coarse.load(cpath)) { std::printf("    (sin estado grueso en %s: se salta)\n", cpath); return; }
    while (coarse.n() > (int)env("LADDER_COARSE_N", 256)) coarse.coarsen();
    const double Us = glm::length(coarse.wind());
    Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency()) - 1);
    auto par = [&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); };
    coarse.setParallel(par);
    SeaLadder lad;
    SeaLadder::Params lp;
    lp.level.fine.n = (int)env("LADDER_N", 32);
    lp.level.fine.order = 3;
    lp.level.exchangeS = env("LADDER_TAU", 20.0);
    lp.level.cascade = env("LADDER_CASCADE", 0.0) != 0.0;
    lp.khTarget = env("LADDER_KH", 1.0);
    lp.maxLevels = (int)env("LADDER_MAX", 6.0);   // 0 = el grueso solo (la contraprueba)
    lad.init(coarse, lp);
    lad.setParallel(par);
    const uint64_t seed = (uint64_t)env("LADDER_SEED", 1.0);
    const double tEnd = env("LADDER_T", 10.0), growS = env("LADDER_GROW_S", 30.0), dt = env("LADDER_DT", 0.1);
    const double cmSlick = 0.008 + 0.00156 * Us, cmClean = 0.003 + 0.00512 * Us;
    std::printf("    grueso %.0f m N %d (celda %.3f m) · U %.1f m/s · Cox-Munk mancha %.4f limpia %.4f · paso %.3f s\n",
                coarse.length(), coarse.n(), coarse.length() / coarse.n(), Us, cmSlick, cmClean, dt);
    const double t0 = coarse.time();
    double lastGrow = -1e300, nextRep = t0;
    double lastE = 0.0, lastT = t0;
    bool finite = true;
    const auto c0 = std::chrono::steady_clock::now();
    auto report = [&]() {
        // La Hs y la energía del grueso (¿la escalera le mete lo que el viento pone en lo corto? punto 5 del TODO).
        const double E = coarse.energy();
        std::printf("    t %6.1f s · grueso Hs %.4f m E %.6e (%+.3e /s) · %d niveles · grueso suyo %.4f", coarse.time() - t0,
                    coarse.significantHeight(), E, lastE > 0.0 && coarse.time() > lastT ? (E / lastE - 1.0) / (coarse.time() - lastT) : 0.0,
                    lad.levels(), lad.ownedSlope(-1));
        lastE = E; lastT = coarse.time();
        for (int i = 0; i < lad.levels(); ++i)
            std::printf(" | n%d N%d L %.3f m: kmax.Hs %.2f, suyo %.4f, rot %ld, marco x%.2f", i, lad.level(i).sea().n(), lad.level(i).sea().length(),
                        lad.validity(i), lad.ownedSlope(i), lad.level(i).sea().breakingEvents(), lad.frameStretch(i));
        std::printf(" · TOTAL %.4f (mancha %.4f) · %.0f s CPU\n", lad.meanSquareSlope(), cmSlick,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count());
        std::fflush(stdout);
    };
    while (coarse.time() - t0 < tEnd - 1e-9 && finite) {
        if (coarse.time() - lastGrow >= growS - 1e-9 && lad.canGrow()) {
            const HosOcean& parent = lad.levels() ? lad.level(lad.levels() - 1).sea() : coarse;
            const SeaLadder::Size sz = SeaLadder::sizeFor(parent, lp.nMin, lp.level.fine.n, lp.khTarget, lp.level.bandCells, lp.minRatio);
            lad.addLevel(seed ? seed + (uint64_t)lad.levels() : 0, env("LADDER_SEED_KH", 1.0));
            const auto& o = lad.level(lad.levels() - 1).sea();
            std::printf("    + nivel %d: N %d, L %.3f m, celda %.4f m (padre kmax.Hs en su banda %.2f%s, marco x%.2f)\n", lad.levels() - 1,
                        o.n(), o.length(), o.length() / o.n(), sz.kh, sz.valid ? "" : ", SIN TAMANIO VALIDO", lad.frameStretch(lad.levels() - 1));
            lastGrow = coarse.time();
        }
        const int nBefore = lad.coarsenings(), rBefore = lad.removals(), fBefore = lad.framings();
        lad.step(dt);
        if (lad.framings() != fBefore)
            std::printf("    > t %.1f s: un nivel en N minima paso kmax.Hs %.1f: banda del padre a su marco\n", coarse.time() - t0, lp.khLimit);
        if (lad.removals() != rBefore)
            std::printf("    X t %.1f s: un nivel en N minima paso kmax.Hs %.1f: QUITADO; la escalera para en %d niveles\n",
                        coarse.time() - t0, lp.khLimit, lad.maxDepth());
        if (lad.coarsenings() != nBefore) {
            std::printf("    ! t %.1f s: un nivel paso kmax.Hs %.1f y bajo su N; quedan %d niveles (el ultimo N %d)\n", coarse.time() - t0,
                        lp.khLimit, lad.levels(), lad.level(lad.levels() - 1).sea().n());
            lastGrow = coarse.time();
        }
        finite = std::isfinite(coarse.significantHeight());
        for (int i = 0; i < lad.levels(); ++i) finite = finite && std::isfinite(lad.level(i).sea().significantHeight());
        if (coarse.time() >= nextRep - 1e-9 || !finite) { report(); nextRep += tEnd > 100.0 ? 30.0 : 5.0; }
    }
    report();
    CHECK(finite, "la escalera no revienta");
    CHECK(lad.levels() >= 1, "y crece");
}
void test_ladder_mirror() {
    beginTest("ladder_mirror");
    // F4, LA ESCALERA EN EL JUEGO: el grueso va en la GPU y la escalera ve un ESPEJO en la CPU que solo se lleva con
    // su parte lineal (`HosOcean::carryLinear`, los modos del marco) y se refresca con el estado de verdad cada
    // `LMIR_REFRESH_S` (2 s; aquí, el grueso de referencia avanzado en serio). Pasos de un frame (1/60 s). Se mira:
    // que no revienta, la validez de cada nivel, y el COSTE por frame de la escalera (lo que paga el juego).
    using Haruka::Physics::Fluid::SeaLadder;
    auto env = [](const char* k, double d) { const char* v = std::getenv(k); return v ? std::atof(v) : d; };
    HosOcean truth;
    if (!truth.load("bakes/hos_sea_n256seed.bin")) { std::printf("    (sin estado grueso: se salta)\n"); return; }
    HosOcean mirror;
    mirror.load("bakes/hos_sea_n256seed.bin");
    SeaLadder lad;
    SeaLadder::Params lp;
    lp.level.fine.n = 32; lp.level.fine.order = 3; lp.level.exchangeS = 20.0;
    // Como en el juego (`OpenSea::ladderJob`): con tasas al grueso (F4b), sin medir la cascada, intercambio cada 0,5 s.
    lp.level.measureCascade = false; lp.coarseRates = true; lp.exchangeEveryS = env("LMIR_EX_S", 0.5);
    lad.init(mirror, lp);
    lad.addLevel(1);
    lad.addLevel(2);
    const double tEnd = env("LMIR_T", 6.0), refresh = env("LMIR_REFRESH_S", 2.0), dt = env("LMIR_DT", 0.1);
    // La verdad avanza a trozos de `refresh` (como vuelve el estado de la GPU), por delante.
    double tTruth = truth.time();
    const double t0 = mirror.time();
    double ladS = 0.0, worst = 0.0;
    int steps = 0;
    bool finite = true;
    while (mirror.time() - t0 < tEnd - 1e-9 && finite) {
        if (mirror.time() >= tTruth - 1e-9) {
            truth.step(refresh); tTruth = truth.time();
            const double tm = mirror.time();
            mirror.setSpectralState(truth.etaHat(), truth.phiHat(), truth.time());
            mirror.carryLinear(tm - truth.time());   // de vuelta a la hora de la escalera
        }
        const double kc = lad.levels() ? lad.level(0).frameKMax() * (1.0 + 1e-9) : 0.0;
        const auto a = std::chrono::steady_clock::now();
        lad.step(dt, [kc](HosOcean& c, double h) { c.carryLinear(h, kc); });
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
        ladS += s; worst = std::max(worst, s); ++steps;
        for (int i = 0; i < lad.levels(); ++i) finite = finite && std::isfinite(lad.level(i).sea().significantHeight());
    }
    std::printf("    %d niveles tras %.1f s:", lad.levels(), mirror.time() - t0);
    for (int i = 0; i < lad.levels(); ++i)
        std::printf(" n%d N%d L %.3f m kmax.Hs %.2f suyo %.4f;", i, lad.level(i).sea().n(), lad.level(i).sea().length(),
                    lad.validity(i), lad.ownedSlope(i));
    std::printf("\n    coste de la escalera: %.1f ms de CPU por s de mar (paso %.3f s: media %.3f ms, peor %.3f ms, %d pasos)\n",
                1e3 * ladS / std::max(mirror.time() - t0, 1e-9), dt, 1e3 * ladS / std::max(steps, 1), 1e3 * worst, steps);
    {   // EL DESGLOSE (lo que la escalera hace con el grueso en cada paso), 200 veces cada uno.
        auto ms = [](auto&& fn) { const auto a = std::chrono::steady_clock::now(); for (int r = 0; r < 200; ++r) fn();
                                  return 1e3 * std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count() / 200; };
        const double kc = lad.level(0).frameKMax() * (1.0 + 1e-9);
        volatile double sink = 0.0;
        const double tFrame = ms([&] { sink = sink + mirror.frameAt(1.0, 2.0, kc).az; });
        const double tCarry = ms([&] { mirror.carryLinear(0.0 + 1e-9, kc); });
        const double tBand = ms([&] { sink = sink + lad.level(0).band(mirror).coarse; });
        const double tBand1 = ms([&] { sink = sink + lad.level(1).band(lad.level(0).sea()).coarse; });
        const double tX0 = ms([&] { lad.level(0).exchange(mirror, 1.0 / 60.0); });
        const double tX1 = ms([&] { lad.level(1).exchange(lad.level(0).sea(), 1.0 / 60.0); });
        const double tS0 = ms([&] { lad.level(0).sea().step(1.0 / 60.0); });
        const double tS1 = ms([&] { lad.level(1).sea().step(1.0 / 60.0); });
        std::printf("    desglose: frameAt grueso %.3f ms · carryLinear %.3f ms · band(grueso) %.3f ms · band(n0) %.3f ms\n"
                    "              exchange n0 %.3f ms, n1 %.3f ms · step n0 %.3f ms (%d subpasos), n1 %.3f ms (%d subpasos)\n",
                    tFrame, tCarry, tBand, tBand1, tX0, tX1, tS0, lad.level(0).sea().lastSubsteps(), tS1, lad.level(1).sea().lastSubsteps());
    }
    CHECK(finite, "la escalera sobre el espejo no revienta");
    CHECK(lad.levels() >= 1, "y tiene niveles");
}
void test_hos_cost_small() {
    beginTest("hos_cost_small");
    // EL COSTE DE UN NIVEL DE LA ESCALERA (el N 32 era casi todo: 5,3 ms/subpaso): un trozo como el nivel 1 (L 0,93 m,
    // orden 3) con caos, pasos de 0,05 s, apagando piezas una a una. Solo mide (no comprueba tiempos).
    using Haruka::Physics::Fluid::FineSea;
    auto run = [](int n, bool wind, bool gusts, bool brk, bool sat, int order) {
        FineSea f;
        FineSea::Params fp; fp.fine.n = n; fp.fine.length = 0.932; fp.fine.order = order;
        f.init(fp, glm::dvec2(0.0));
        f.sea().setWind(wind ? glm::dvec2(10.0, 0.0) : glm::dvec2(0.0), Haruka::Physics::Fluid::AirOnWater::kShelter,
                        gusts ? Haruka::Physics::Fluid::AirOnWater::kPhillips : 0.0);
        f.sea().setBreaking(brk);
        f.sea().setSaturationSink(sat);
        f.seedChaos(7, 1.0);
        HosOcean::SurfaceFrame fr;
        HosOcean calm; HosOcean::Params cp; cp.n = 16; cp.length = 300.0; calm.init(cp);
        for (int w = 0; w < 5; ++w) f.advance(0.05, fr, calm);   // calentar
        int sub = 0;
        const auto a = std::chrono::steady_clock::now();
        for (int k = 0; k < 40; ++k) { f.advance(0.05, fr, calm); sub += f.sea().lastSubsteps(); }
        const double ms = 1e3 * std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
        if (std::getenv("HOS_COST_SUM")) {   // huella del estado (para cambios que deben dar lo mismo bit a bit)
            double h = 0.0;
            for (size_t c = 0; c < f.sea().etaHat().size(); ++c) h += (double)(c + 1) * (f.sea().etaHat()[c].real() + 3.0 * f.sea().phiHat()[c].imag());
            std::printf("      huella %.17g\n", h);
            std::printf("      reservas de la saturacion (atan2/log) en el ultimo paso: %d de %zu modos\n",
                        f.sea().saturationFallbacks(), f.sea().etaHat().size());
        }
        return std::pair<double, int>(ms / std::max(sub, 1), sub);
    };
    struct C { const char* name; int n; bool w, g, b, s; int o; };
    const C cs[] = { { "todo (como la escalera)", 32, true, true, true, true, 3 }, { "sin rafagas", 32, true, false, true, true, 3 },
                     { "sin viento", 32, false, false, true, true, 3 }, { "sin rotura", 32, true, true, false, true, 3 },
                     { "sin saturacion", 32, true, true, true, false, 3 }, { "nada (orden 3)", 32, false, false, false, false, 3 },
                     { "nada, orden 1", 32, false, false, false, false, 1 }, { "todo N 16", 16, true, true, true, true, 3 } };
    for (const C& c : cs) {
        const auto r = run(c.n, c.w, c.g, c.b, c.s, c.o);
        std::printf("    %-26s N %d: %.3f ms/subpaso (%d subpasos)\n", c.name, c.n, r.first, r.second);
    }
    // LA FFT SOLA (`HosOcean::Fft2`, inversa por banda + directa por banda, como en el lado derecho), en serie y repartida.
    {
        Haruka::Core::Jobs::JobSystem js(std::max(2u, std::thread::hardware_concurrency()) - 1);
        HosOcean::ParallelFor pf = [&js](size_t n, const std::function<void(size_t)>& fn) {
            js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame);
        };
        for (int n : { 64, 256, 512 }) {
            HosOcean::Fft2 f; f.init(n);
            std::vector<std::complex<double>> a((size_t)n * n);
            for (size_t c = 0; c < a.size(); ++c) a[c] = std::complex<double>(std::sin(0.1 * c), std::cos(0.3 * c));
            double t[2];
            for (int p = 0; p < 2; ++p) {
                f.par = p ? &pf : nullptr;
                const int reps = n <= 64 ? 400 : n <= 256 ? 40 : 10;
                const auto t0 = std::chrono::steady_clock::now();
                for (int r = 0; r < reps; ++r) { f.inverseBand(a, n / 4); f.forwardBand(a, n / 4); }
                t[p] = 1e3 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / reps;
            }
            std::printf("    FFT %d (inversa + directa por banda): serie %.3f ms · repartida %.3f ms\n", n, t[0], t[1]);
        }
    }
    CHECK(true, "medido");
}
void test_ladder_validity_loop() {
    beginTest("ladder_validity_loop");
    // EL LAZO DE VALIDEZ (`SeaLadder::step`): un nivel que pasa `khLimit` baja a N/2 con el mismo lado, los de debajo se
    // van (y lo que dejaron en él), y sigue PEGADO a su padre (el marco y el estiramiento pasan por `coarsen`).
    using Haruka::Physics::Fluid::SeaLadder;
    HosOcean coarse;
    HosOcean::Params pc; pc.n = 32; pc.length = 320.0; pc.order = 3;
    coarse.init(pc);
    const double kc = 2.0 * kPi * 2 / pc.length, ac = 0.05 / kc, wc = std::sqrt(9.81 * kc);   // ola larga: estira
    coarse.setState([=](double x, double) { return ac * std::cos(kc * x); }, [=](double x, double) { return 9.81 * ac / wc * std::sin(kc * x); });
    SeaLadder lad;
    SeaLadder::Params lp; lp.level.fine.n = 32; lp.level.fine.order = 3; lp.level.exchangeS = 20.0; lp.khLimit = 0.5;
    lad.init(coarse, lp);
    lad.addLevel(); lad.addLevel();
    for (int i = 0; i < 2; ++i) lad.level(i).sea().setWind(glm::dvec2(0.0));
    for (int i = 0; i < 20; ++i) lad.step(0.1);
    HosOcean& o = lad.level(0).sea();
    const int n0 = o.n();
    const double lx0 = o.lengthX();
    const double L = o.length(), k = 2.0 * kPi * 2 / L, a = 0.6 / (kPi * n0 / L) / (2.0 * std::sqrt(2.0)), w = std::sqrt(9.81 * k);   // k_máx·Hs 0,6 (Hs = 2√2·a)
    o.setState([=](double x, double) { return a * std::cos(k * x); }, [=](double x, double) { return 9.81 * a / w * std::sin(k * x); });
    lad.step(0.1);
    const double lx1 = o.lengthX();
    for (int i = 0; i < 20; ++i) lad.step(0.1);
    std::printf("    nivel 0: N %d -> %d, k_max.Hs ahora %.3f · niveles %d · bajadas %d · lado %.6f -> %.6f -> %.6f (L0 %.3f) · banda ajena %s\n",
                n0, o.n(), lad.validity(0), lad.levels(), lad.coarsenings(), lx0, lx1, o.lengthX(), L,
                coarse.bandRatesA().empty() ? "-" : "(grueso con tasas)");
    CHECK(o.n() == n0 / 2 && lad.levels() == 1 && lad.coarsenings() == 1, "baja a N/2 y quita los de debajo");
    CHECK(lad.validity(0) <= lp.khLimit, "y vuelve a valer");
    CHECK(std::abs(lx1 / lx0 - 1.0) < 1e-2 && lx0 != L && o.lengthX() != lx1, "y sigue pegado a su padre (estiramiento y marco)");
    // Ya en la N mínima: se quita y la escalera no vuelve a bajar de ahí.
    {
        SeaLadder l2;
        SeaLadder::Params q = lp; q.nMin = 32;
        l2.init(coarse, q);
        l2.addLevel(); l2.addLevel();
        HosOcean& o1 = l2.level(1).sea();
        const double L1 = o1.length(), k1 = 2.0 * kPi * 2 / L1, a1 = 0.6 / (kPi * o1.n() / L1) / (2.0 * std::sqrt(2.0)), w1 = std::sqrt(9.81 * k1);
        o1.setState([=](double x, double) { return a1 * std::cos(k1 * x); }, [=](double x, double) { return 9.81 * a1 / w1 * std::sin(k1 * x); });
        l2.step(0.1);
        std::printf("    en N minima: niveles %d, quitados %d, profundidad max %d, puede crecer %d\n", l2.levels(), l2.removals(), l2.maxDepth(), (int)l2.canGrow());
        CHECK(l2.levels() == 1 && l2.removals() == 1 && l2.maxDepth() == 1 && !l2.canGrow(), "en N minima se quita y la escalera para ahi");
    }
}
void test_hos_storm_memory() {
    beginTest("hos_storm_memory");
    // EL MAR TIENE MEMORIA (2026-11-04, Andoni: "clima a ritmo físico" y el mar vivo con su pasado): un mar de temporal
    // (el arrancado que sirve el juego, `bakes/hos_sea.bin`, a su viento) y luego el viento AMAINA. Las olas que dejó no
    // se borran: el viento ya no las empuja (Plant: solo las más lentas que él) y se apagan por su propia física
    // (rotura, viscosidad), que con olas poco empinadas es lenta — es el MAR DE FONDO. Nada de esto se le dice al mar:
    // es el mismo HOS con el viento que cambia. El trozo crece con la regla del arranque (`needsDoubling`); amainando
    // no dobla. CONTRAPRUEBA: lo que daba elegir el mar por el viento de ahora (las bandas de `OpenSea` hasta 04-11):
    // el mar maduro del viento flojo, Hs 0,243·U²/g (SPM 1984).
    // ⚠️ Levantar el temporal desde la calma o desde caos a N 64 en la suite NO sirve (medido 04-11: g·t/U 1 000 desde la
    // calma → Hs 0,024 m contra 0,12 observado; con caos, g·t/U 300 → 0,007 m): el viento mete la energía en escalas que
    // a esa malla apenas caben. Por eso parte del mar ya arrancado. `HOS_STORM_STATE=archivo` para otro.
    std::string path = std::getenv("HOS_STORM_STATE") ? std::getenv("HOS_STORM_STATE") : "";
    if (path.empty())
        for (const char* c : { "bakes/hos_sea.bin", "../bakes/hos_sea.bin", "../../bakes/hos_sea.bin" })
            if (FILE* f = std::fopen(c, "rb")) { std::fclose(f); path = c; break; }
    HosOcean o;
    CHECK(!path.empty() && o.load(path.c_str()), "hay un mar arrancado (bakes/hos_sea.bin) del que partir");
    if (path.empty()) return;
    while (o.n() > 64) o.coarsen();
    Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency()) - 1);
    o.setParallel([&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); });
    const double g = 9.81, U = glm::length(o.wind()), Ucalm = 0.5;
    const glm::dvec2 dir = o.wind() / U;
    auto peakLambda = [&]() {
        const auto sp = o.spectrum(); const int n = o.n();
        int bi = 0, bj = 0; double best = 0.0;
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i)
            if (sp[(size_t)j * n + i] > best && (i || j)) { best = sp[(size_t)j * n + i]; bi = i; bj = j; }
        return o.length() / std::max(1e-9, std::hypot((double)(bi < n / 2 ? bi : bi - n), (double)(bj < n / 2 ? bj : bj - n)));
    };
    bool finite = true;
    int doubled = 0;
    auto run = [&](double tTo) {
        while (o.time() < tTo - 1e-9 && finite) {
            o.step(std::min(2.0, tTo - o.time()));
            finite = std::isfinite(o.significantHeight());
            if (finite && o.needsDoubling(o.n() / 16.0)) { o.doubleDomain(); ++doubled; }
        }
    };
    const auto t0 = std::chrono::steady_clock::now();
    o.setWind(dir * U);
    run(o.time() + 300.0);
    const double hsStorm = o.significantHeight(), lpStorm = peakLambda(), lStorm = o.length();
    std::printf("    temporal %.0f m/s (de %s, a N %d): Hs %.3f m · lambda pico %.1f m · trozo %.0f m\n",
                U, path.c_str(), o.n(), hsStorm, lpStorm, lStorm);
    o.setWind(dir * Ucalm);
    run(o.time() + 300.0);
    const double hsMid = o.significantHeight();
    run(o.time() + 300.0);
    const double hsAfter = o.significantHeight(), lpAfter = peakLambda();
    const double hsBand = 0.243 * Ucalm * Ucalm / g;
    std::printf("    amaina a %.1f m/s 10 min: Hs %.3f m (a los 5 min %.3f) = %.0f %% · lambda pico %.1f m · trozo %.0f m · %.1f s CPU\n",
                Ucalm, hsAfter, hsMid, 100.0 * hsAfter / hsStorm, lpAfter, o.length(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("    contraprueba (el mar elegido por el viento de ahora): Hs %.4f m\n", hsBand);
    CHECK(finite, "el mar sigue finito");
    CHECK(hsStorm > 10.0 * hsBand, "hay mar de temporal (si no, la prueba es vacua)");
    CHECK(hsAfter > 0.8 * hsStorm, "AMAINA y el mar de fondo SIGUE: pierde menos del 20 % de su Hs en 10 min");
    CHECK(lpAfter >= lpStorm * 0.99, "y sus olas siguen igual de largas o más (no las rehace el viento flojo)");
    CHECK(hsAfter > 10.0 * hsBand, "CONTRAPRUEBA: elegir el mar por el viento de ahora lo borraría");
    CHECK(o.length() == lStorm, "amainando, el trozo no dobla");
}

#else
void test_hos_linear() { beginTest("hos_linear"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_stokes() { beginTest("hos_stokes"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_spinup() { beginTest("hos_spinup"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_storm_memory() { beginTest("hos_storm_memory"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_refine_exact() { beginTest("hos_refine_exact"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_froude_scale() { beginTest("hos_froude_scale"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_breaking_diag() { beginTest("hos_breaking_diag"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_parallel_same() { beginTest("hos_parallel_same"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_breaking() { beginTest("hos_breaking"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_wind() { beginTest("hos_wind"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_riding_modulation() { beginTest("hos_riding_modulation"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_surface_frame() { beginTest("hos_surface_frame"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_fine_calm_coarse() { beginTest("fine_calm_coarse"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_band_rates() { beginTest("hos_band_rates"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_fine_exchange() { beginTest("fine_exchange"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_fine_cascade() { beginTest("fine_cascade"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_fine_band_budget() { beginTest("fine_band_budget"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_fine_spinup() { beginTest("fine_spinup"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_saturation_sink() { beginTest("hos_saturation_sink"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_ladder_calm_nested() { beginTest("ladder_calm_nested"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_ladder_sizing() { beginTest("ladder_sizing"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_ladder_validity_loop() { beginTest("ladder_validity_loop"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_ladder_spinup() { beginTest("ladder_spinup"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_ladder_mirror() { beginTest("ladder_mirror"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_hos_cost_small() { beginTest("hos_cost_small"); std::printf("    (sin modulo FLUIDS)\n"); }
#endif

HARUKA_REGISTER_TESTS(
    { "hos_linear", test_hos_linear },
    { "hos_stokes", test_hos_stokes },
    { "hos_wind", test_hos_wind },
    { "hos_storm_memory", test_hos_storm_memory },
    { "hos_riding_modulation", test_hos_riding_modulation },
    { "hos_surface_frame", test_hos_surface_frame },
    { "fine_calm_coarse", test_fine_calm_coarse },
    { "hos_band_rates", test_hos_band_rates },
    { "fine_exchange", test_fine_exchange },
    { "fine_cascade", test_fine_cascade },
    { "fine_band_budget", test_fine_band_budget },
    { "fine_spinup", test_fine_spinup },
    { "hos_saturation_sink", test_hos_saturation_sink },
    { "ladder_calm_nested", test_ladder_calm_nested },
    { "ladder_sizing", test_ladder_sizing },
    { "ladder_validity_loop", test_ladder_validity_loop },
    { "ladder_spinup", test_ladder_spinup },
    { "ladder_mirror", test_ladder_mirror },
    { "hos_cost_small", test_hos_cost_small },
    { "hos_breaking", test_hos_breaking },
    { "hos_parallel_same", test_hos_parallel_same },
    { "hos_refine_exact", test_hos_refine_exact },
    { "hos_froude_scale", test_hos_froude_scale },
    { "hos_breaking_diag", test_hos_breaking_diag },
    { "hos_spinup", test_hos_spinup });
