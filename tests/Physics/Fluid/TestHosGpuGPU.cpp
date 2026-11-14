// ================================================================================================
// EL MAR ABIERTO (HOS) EN LA GPU (Renderer/GpuHosOcean + assets/shaders/hos_ocean.comp + fft2d.comp).
//
// Lo que fija (H1, sin aire ni roturas): desde el MISMO estado en Fourier, la GPU (float) y la CPU
// (`HosOcean`, double, la referencia) dan el mismo mar —lineal casi exacto, no lineal dentro del 1 % de la
// ola— y la misma altura significativa; y cuánto cuesta cada uno a la malla del mar arrancado (N 256, M 3).
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Core/Modules.h"
#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Physics/Fluid/HosOcean.h"
#include "Haruka/Renderer/GpuHosOcean.h"
#endif

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <random>

#ifdef HARUKA_MOD_FLUIDS
namespace {
using Haruka::Physics::Fluid::HosOcean;
using cplx = std::complex<double>;

/// Un mar de viento hacia +x en Fourier: cada pareja (k, −k) lleva UNA ola que va hacia la de las dos que
/// mira a +x, amplitud de un espectro de Pierson–Moskowitz en k con reparto cos², fase al azar (semilla
/// fija); φ̂s la de la ola lineal que viaja (φ̂ = −i·(g/ω)·η̂ hacia +k). Escalado a la Hs pedida.
void makeSea(HosOcean& o, double kp, double hs, unsigned seed) {
    const auto& p = o.params();
    const int n = p.n;
    const double dk = 2.0 * 3.141592653589793 / p.length, g = p.gravity;
    std::vector<cplx> eh((size_t)n * n, 0.0), ph((size_t)n * n, 0.0);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> U(0.0, 2.0 * 3.141592653589793);
    double var = 0.0;
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
        if (i == n / 2 || j == n / 2) continue;
        if (!(ii > 0 || (ii == 0 && jj > 0))) continue;   // un representante por pareja
        const double kx = dk * ii, ky = dk * jj, k = std::hypot(kx, ky);
        const double th = U(rng);
        const double cs = kx / k;   // ángulo con +x; la ola va hacia el que mire a +x
        if (cs <= 0.0) continue;
        const double a = std::sqrt(std::pow(k, -4.0) * std::exp(-1.25 * kp * kp / (k * k)) * cs * cs) * dk;
        const double w = std::sqrt(g * k);
        const cplx A = 0.5 * a * std::polar(1.0, th);
        const size_t c = (size_t)j * n + i;
        const int mi = (-ii + n) % n, mj = (-jj + n) % n;
        const size_t cm = (size_t)mj * n + mi;
        eh[c] = A; eh[cm] = std::conj(A);
        const cplx P = cplx(0.0, -1.0) * (g / w) * A;
        ph[c] = P; ph[cm] = std::conj(P);
        var += 0.5 * a * a;
    }
    const double s = hs / (4.0 * std::sqrt(var));
    for (auto& v : eh) v *= s;
    for (auto& v : ph) v *= s;
    o.setSpectralState(eh, ph, 0.0);
}

/// |a − b| / |b| sobre los modos (Parseval: lo mismo que en puntos).
double relDiff(const std::vector<cplx>& a, const std::vector<cplx>& b) {
    double d = 0.0, r = 0.0;
    for (size_t i = 0; i < b.size(); ++i) { d += std::norm(a[i] - b[i]); r += std::norm(b[i]); }
    return r > 0.0 ? std::sqrt(d / r) : 0.0;
}
double hsOf(const std::vector<cplx>& eh) {
    double v = 0.0;
    for (const cplx& e : eh) v += std::norm(e);
    return 4.0 * std::sqrt(v);
}

struct Run { double ehDiff = 0.0, phDiff = 0.0, hsCpu = 0.0, hsGpu = 0.0, msCpu = 0.0, msGpu = 0.0, gpuMs = 0.0; int gpuN = 0; int sub = 0, passes = 0, ubos = 0; bool ok = false;
             long brkCpu = 0, brkGpu = 0, brkGpuB = 0, brkGpuS = 0, brkCpuB = 0, brkCpuS = 0; };

Run runBoth(HosOcean& cpu, int steps, double dt) {
    Run r;
    Haruka::Renderer::GpuHosOcean gpu;
    if (!gpu.init(g_dev) || !gpu.load(cpu)) return r;
    gpu.setReadState(true);
    for (int s = 0; s < steps; ++s) {
        auto t0 = std::chrono::steady_clock::now(); cpu.step(dt);
        auto t1 = std::chrono::steady_clock::now();
        if (!gpu.step(dt)) return r;
        r.msCpu += std::chrono::duration<double, std::milli>(t1 - t0).count();
        r.msGpu += gpu.lastMs();
        for (const auto& sc : g_dev->gpuScopes()) if (sc.name == "hos.paso") { r.gpuMs += sc.ms; ++r.gpuN; }
        pumpWindowEvents();
    }
    std::vector<cplx> eh, ph;
    gpu.state(eh, ph);
    r.ehDiff = relDiff(eh, cpu.etaHat()); r.phDiff = relDiff(ph, cpu.phiHat());
    r.hsCpu = hsOf(cpu.etaHat()); r.hsGpu = hsOf(eh);
    r.msCpu /= steps; r.msGpu /= steps;
    if (r.gpuN) r.gpuMs /= r.gpuN;
    r.sub = gpu.lastSubsteps(); r.passes = gpu.passesPerSubstep(); r.ubos = gpu.staticUbos();
    r.brkCpu = cpu.breakingEvents(); r.brkCpuB = cpu.breakingByKinematic(); r.brkCpuS = cpu.breakingBySlope();
    r.brkGpu = gpu.breakingEvents(); r.brkGpuB = gpu.breakingByKinematic(); r.brkGpuS = gpu.breakingBySlope();
    r.ok = std::isfinite(r.ehDiff) && std::isfinite(r.hsGpu);
    return r;
}
}

void testHosGpuStep() {
    BEGIN("HOS en la GPU: el mismo mar que la CPU (H1 nucleo, H2 aire; sin roturas)");
    {   // LINEAL (M 1): cada modo gira a su ω; las dos lo hacen exacto (factor integrante).
        HosOcean o;
        HosOcean::Params p; p.n = 64; p.length = 100.0; p.order = 1;
        o.init(p); o.setBreaking(false);
        makeSea(o, 2.0 * 3.141592653589793 / 20.0, 1.0, 7);
        const Run r = runBoth(o, 40, 0.5);
        std::printf("    lineal N 64: 20 s · diferencia eta %.2e, phi %.2e · Hs CPU %.4f / GPU %.4f m · %d pases/subpaso, %d UBOs\n",
                    r.ehDiff, r.phDiff, r.hsCpu, r.hsGpu, r.passes, r.ubos);
        CHECK(r.ok, "la GPU avanza el mar (se crea, carga y vuelve)");
        CHECK(r.ehDiff < 1e-4 && r.phDiff < 1e-4, "lineal: el mismo estado que la CPU (float: 1e-4)");
    }
    {   // NO LINEAL (M 3): pendiente k·Hs/2 ≈ 0,1, como el mar arrancado.
        HosOcean o;
        HosOcean::Params p; p.n = 64; p.length = 100.0; p.order = 3;
        o.init(p); o.setBreaking(false);
        const double kp = 2.0 * 3.141592653589793 / 20.0;
        makeSea(o, kp, 0.2 / kp, 11);
        const Run r = runBoth(o, 80, 0.25);
        std::printf("    no lineal N 64 M 3: 20 s · diferencia eta %.2e, phi %.2e · Hs CPU %.4f / GPU %.4f m · %d subpasos/paso · %d pases/subpaso, %d UBOs · CPU %.2f ms/paso, GPU %.2f ms/paso de pared\n",
                    r.ehDiff, r.phDiff, r.hsCpu, r.hsGpu, r.sub, r.passes, r.ubos, r.msCpu, r.msGpu);
        CHECK(r.ok, "no lineal: la GPU avanza el mar");
        CHECK(r.ehDiff < 0.01 && r.phDiff < 0.01, "no lineal: el mismo mar que la CPU (1 % de la ola)");
        CHECK(std::abs(r.hsGpu - r.hsCpu) < 0.002 * r.hsCpu, "y la misma Hs (0,2 %)");
    }
    {   // H2, EL AIRE: el abrigo de Jeffreys solo (determinista, sin ruido) y con las ráfagas de Phillips (el
        // MISMO ruido que la CPU: hash de 64 bits hecho con 32). Viento de 10 m/s a 30° de las olas.
        std::vector<cplx> phiNoGust;
        for (int withGusts = 0; withGusts < 2; ++withGusts) {
            HosOcean o;
            HosOcean::Params p; p.n = 64; p.length = 40.0; p.order = 3;
            o.init(p); o.setBreaking(false);
            const double kp = 2.0 * 3.141592653589793 / 8.0;
            makeSea(o, kp, 0.12 / kp, 5);
            const double hs0 = hsOf(o.etaHat());
            o.setWind(10.0 * glm::dvec2(std::cos(0.5236), std::sin(0.5236)), Haruka::Physics::Fluid::AirOnWater::kShelter,
                      withGusts ? Haruka::Physics::Fluid::AirOnWater::kPhillips : 0.0);
            const Run r = runBoth(o, 80, 0.25);
            if (!withGusts) phiNoGust = o.phiHat();
            else std::printf("    (lo que ponen las rafagas en phi: %.2e de phi)\n", relDiff(phiNoGust, o.phiHat()));
            std::printf("    viento 10 m/s %s: 20 s · diferencia eta %.2e, phi %.2e · Hs %.4f -> CPU %.4f / GPU %.4f m\n",
                        withGusts ? "con rafagas" : "solo la ley medida", r.ehDiff, r.phDiff, hs0, r.hsCpu, r.hsGpu);
            CHECK(r.ok, withGusts ? "con rafagas: la GPU avanza el mar" : "ley medida: la GPU avanza el mar");
            CHECK(std::abs(r.hsCpu - hs0) > 1e-4 * hs0, withGusts ? "con rafagas: el aire hace algo (contraprueba)" : "ley medida: el aire hace algo (contraprueba)");
            CHECK(r.ehDiff < 0.01 && r.phDiff < 0.01, withGusts ? "con rafagas: el mismo mar que la CPU (1 %)" : "ley medida: el mismo mar que la CPU (1 %)");
        }
    }
    {   // F4b, LA BANDA QUE MANDA OTRO (la escalera de lupas): en |k| ∈ [kLo, kHi] ni ráfagas ni abrigo, y las tasas de
        // fuera ola a ola (aquí: +0,05/s la que va hacia +x, −0,03/s la que va hacia −x). Mismo mar que la CPU; y
        // CONTRAPRUEBA: la banda cambia el mar mucho más que lo que difieren las dos.
        std::vector<cplx> ehNoBand;
        for (int band = 0; band < 2; ++band) {
            HosOcean o;
            HosOcean::Params p; p.n = 64; p.length = 40.0; p.order = 3;
            o.init(p); o.setBreaking(false);
            const double kp = 2.0 * 3.141592653589793 / 8.0;
            makeSea(o, kp, 0.12 / kp, 5);
            o.setWind(10.0 * glm::dvec2(std::cos(0.5236), std::sin(0.5236)), Haruka::Physics::Fluid::AirOnWater::kShelter,
                      Haruka::Physics::Fluid::AirOnWater::kPhillips);
            if (band) {
                const double kLo = 1.2 * kp, kHi = 3.0 * kp;
                o.setForeignBand(kLo, kHi);
                // La tasa es de la OLA, por hacia dónde va (como `FineSea::exchange`): crece la que va a +x, decae la
                // que va a −x. Así rateA(−k) = rateB(k) y el campo sigue real (unas tasas por "A" y "B" sin más no lo
                // dejan real: la GPU, que empaqueta dos campos reales por rejilla, no lo aguanta).
                std::vector<double> rA(o.etaHat().size(), 0.0), rB(rA.size(), 0.0);
                const int n = p.n;
                auto rateTo = [](int sx, int sy) { return (sx > 0 || (sx == 0 && sy > 0)) ? 0.05 : -0.03; };
                for (size_t c = 0; c < rA.size(); ++c)
                    if (o.modeK(c) >= kLo && o.modeK(c) <= kHi) {
                        const int i = (int)(c % n), j = (int)(c / n);
                        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
                        rA[c] = rateTo(ii, jj); rB[c] = rateTo(-ii, -jj);
                    }
                o.setBandRates(rA, rB);
            }
            const Run r = runBoth(o, 80, 0.25);
            if (!band) { ehNoBand = o.etaHat(); continue; }
            const double eff = relDiff(o.etaHat(), ehNoBand);
            std::printf("    banda ajena con tasas: 20 s · diferencia eta %.2e, phi %.2e · lo que cambia la banda %.2e · Hs CPU %.4f / GPU %.4f m\n",
                        r.ehDiff, r.phDiff, eff, r.hsCpu, r.hsGpu);
            CHECK(r.ok, "banda ajena: la GPU avanza el mar");
            CHECK(r.ehDiff < 0.01 && r.phDiff < 0.01, "banda ajena: el mismo mar que la CPU (1 %)");
            CHECK(eff > 10.0 * r.ehDiff, "CONTRAPRUEBA: la banda y sus tasas cambian el mar (10x lo que difieren CPU y GPU)");
        }
    }
    {   // H3, LA ROTURA: un mar empinado (k·Hs/2 ≈ 0,25) que rompe en 20 s. No sale bit a bit (una cresta en el
        // umbral rompe en uno y no en otro por el redondeo del float): se miden las roturas y la ola que se lleva.
        double hsNo = 0.0;
        for (int brk = 0; brk < 2; ++brk) {
            HosOcean o;
            HosOcean::Params p; p.n = 64; p.length = 40.0; p.order = 3;
            o.init(p); o.setBreaking(brk != 0);
            const double kp = 2.0 * 3.141592653589793 / 8.0;
            makeSea(o, kp, 0.5 / kp, 13);
            const double hs0 = hsOf(o.etaHat());
            const Run r = runBoth(o, 80, 0.25);
            std::printf("    empinado %s: 20 s · diferencia eta %.2e · Hs %.4f -> CPU %.4f / GPU %.4f m · roturas CPU %ld (Barthelemy %ld, Tian %ld) / GPU %ld (%ld, %ld)\n",
                        brk ? "con rotura" : "sin rotura", r.ehDiff, hs0, r.hsCpu, r.hsGpu, r.brkCpu, r.brkCpuB, r.brkCpuS, r.brkGpu, r.brkGpuB, r.brkGpuS);
            if (!brk) { hsNo = r.hsGpu; continue; }
            CHECK(r.ok, "rotura: la GPU avanza el mar");
            CHECK(r.brkCpu > 20, "rotura: el mar empinado rompe (si no, no mide nada)");
            CHECK(std::abs(r.brkGpu - r.brkCpu) <= std::max<long>(2, r.brkCpu / 20), "rotura: las mismas roturas que la CPU (5 %)");
            CHECK(r.ehDiff < 0.01, "rotura: el mismo mar que la CPU (1 %)");
            CHECK(r.hsGpu < hsNo - 0.01 * hsNo, "CONTRAPRUEBA: la rotura se lleva ola (Hs por debajo de sin rotura)");
        }
    }
    {   // EL JUEGO, A GOTEO: un subpaso grabado en 5 frames da LO MISMO que de golpe (mismos pases); y la VISTA
        // (los dos últimos estados llevados a la hora del frame y mezclados) es el estado de la física en los
        // extremos y no salta entre medias. Contraprueba: la vista de UN estado llevado h segundos (lineal) sí
        // se separa del siguiente (lo no lineal de esos h segundos), que es lo que saltaba.
        HosOcean o;
        HosOcean::Params p; p.n = 64; p.length = 40.0; p.order = 3;
        o.init(p);
        const double kp = 2.0 * 3.141592653589793 / 8.0;
        makeSea(o, kp, 0.2 / kp, 17);
        o.setWind(glm::dvec2(8.0, 2.0));
        Haruka::Renderer::GpuHosOcean a, b;
        const bool ok = a.init(g_dev) && a.load(o) && b.init(g_dev) && b.load(o);
        CHECK(ok, "goteo: las dos GPU cargan");
        if (ok) {
            const double h = 1.9 / o.maxOmega();
            auto view = [&](double t, std::vector<float>& out) {
                if (Haruka::RHI::Context* c = g_dev->beginFrame()) { b.display(c, t, {}, 0); g_dev->endFrame(); }
                b.readGrid(Haruka::Renderer::GpuHosOcean::R_ETA, out);
            };
            auto drip = [&]() {
                int frames = 0;
                b.beginSubstep(h);
                const int per = (b.passesLeft() + 4) / 5;
                while (b.inSubstep()) {
                    if (Haruka::RHI::Context* c = g_dev->beginFrame()) { b.recordPasses(c, per); ++frames; g_dev->endFrame(); }
                    pumpWindowEvents();
                }
                return frames;
            };
            std::vector<float> s0, ahead, s1, mid, s1b, s2;
            const double t0 = b.time();
            view(t0, s0);
            view(t0 + h, ahead);                 // un solo estado, llevado h (antes de que llegue el siguiente)
            a.step(h);
            const int frames = drip();           // ahora: antes = t0, después = t0 + h
            view(t0 + h, s1);                     // extremo: el de después tal cual
            view(t0 + 0.5 * h, mid);
            drip();                               // antes = t0 + h, después = t0 + 2h
            view(t0 + h, s1b);                    // el MISMO instante con el par siguiente: tiene que ser igual
            const auto& eA = a.elevation();
            double dSame = 0.0, dAhead = 0.0, dJump = 0.0, dMid = 0.0, amp = 0.0;
            for (size_t i = 0; i < eA.size(); ++i) {
                amp = std::max(amp, (double)std::abs(eA[i]));
                dSame = std::max(dSame, (double)std::abs(s1[2 * i] - eA[i]));
                dAhead = std::max(dAhead, (double)std::abs(ahead[2 * i] - eA[i]));
                dJump = std::max(dJump, (double)std::abs(s1b[2 * i] - s1[2 * i]));
                dMid = std::max(dMid, (double)std::abs(mid[2 * i] - 0.5 * (s0[2 * i] + s1[2 * i])));
            }
            std::printf("    a goteo: %d frames · vista en t0+h frente al paso de golpe %.2e m · al pasar al par siguiente %.2e m · "
                        "un estado llevado h (lineal) %.2e m · ola %.3f m\n", frames, dSame, dJump, dAhead, amp);
            CHECK(frames == 5, "a goteo: 5 frames");
            CHECK(dSame < 1e-6 * std::max(amp, 1.0), "a goteo: la vista en el extremo es el paso de golpe");
            CHECK(dJump < 1e-6 * std::max(amp, 1.0), "la vista no salta al llegar el estado siguiente");
            CHECK(dAhead > 10.0 * dJump + 1e-4, "CONTRAPRUEBA: un solo estado llevado h segundos si salta");
            CHECK(dMid > 0.0, "y entre medias se mueve (no es la media congelada)");
        }
    }
    {   // H5, EL CAUDAL de la columna (lo que toman las columnas en la frontera): Q = ∫u dz = Re Σ i·k̂·φ̂s·e^{ik·x}
        // en agua honda. La vista de la GPU frente a la serie de Fourier sumada a mano en la CPU, desde el mismo
        // estado. Contraprueba: con el signo cambiado (i·k̂ → −i·k̂) no sale.
        HosOcean o;
        HosOcean::Params p; p.n = 32; p.length = 40.0; p.order = 3;
        o.init(p);
        const double kp = 2.0 * 3.141592653589793 / 8.0;
        makeSea(o, kp, 0.15 / kp, 23);
        Haruka::Renderer::GpuHosOcean g;
        std::vector<float> q;
        bool ok = g.init(g_dev) && g.load(o);
        if (ok) {
            if (Haruka::RHI::Context* c = g_dev->beginFrame()) { g.display(c, g.time(), {}, 0); g_dev->endFrame(); }
            ok = g.readGrid(Haruka::Renderer::GpuHosOcean::R_Q, q);
        }
        CHECK(ok, "caudal: la GPU lo devuelve");
        if (ok) {
            const int n = p.n, np = g.paddedN();
            const double dk = 2.0 * 3.141592653589793 / p.length;
            const auto& ph = o.phiHat();
            double dMax = 0.0, dBad = 0.0, qMax = 0.0;
            for (int s = 0; s < 40; ++s) {
                const int pi = (s * 37) % np, pj = (s * 53 + 7) % np;
                const double x = pi * p.length / np, y = pj * p.length / np;
                glm::dvec2 Q(0.0);
                for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
                    const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
                    if (ii == 0 && jj == 0) continue;
                    const double kx = dk * ii, ky = dk * jj, k = std::hypot(kx, ky);
                    const cplx e = ph[(size_t)j * n + i] * std::polar(1.0, kx * x + ky * y) * cplx(0.0, 1.0);
                    Q += glm::dvec2(kx / k, ky / k) * e.real();
                }
                const glm::dvec2 G(q[2 * ((size_t)pj * np + pi)], q[2 * ((size_t)pj * np + pi) + 1]);
                qMax = std::max(qMax, glm::length(Q));
                dMax = std::max(dMax, glm::length(G - Q));
                dBad = std::max(dBad, glm::length(G + Q));
            }
            std::printf("    caudal de la columna: |Q| max %.4f m2/s · GPU frente a la serie %.2e · con el signo cambiado %.2e\n", qMax, dMax, dBad);
            CHECK(qMax > 1e-3, "caudal: hay caudal que medir");
            CHECK(dMax < 1e-3 * qMax + 1e-6, "caudal: el de la GPU es la serie de Fourier (1e-3)");
            CHECK(dBad > 0.5 * qMax, "contraprueba: con el signo cambiado no sale");
        }
    }
    {   // EL COSTE a la malla del mar arrancado (N 256, M 3: rellenada 512²).
        HosOcean o;
        HosOcean::Params p; p.n = 256; p.length = 326.2; p.order = 3;
        o.init(p);   // con rotura, como en el juego
        const double kp = 2.0 * 3.141592653589793 / 16.2;
        makeSea(o, kp, 0.17 / kp, 3);
        o.setWind(glm::dvec2(10.0, 0.0));   // como en el juego: con aire (Jeffreys + ráfagas)
        const Run r = runBoth(o, 4, 0.4);
        std::printf("    N 256 M 3 con viento y rotura: diferencia eta %.2e · Hs CPU %.4f / GPU %.4f m · %d subpasos/paso · CPU %.1f ms/paso (un hilo), GPU %.1f ms/paso de pared, %.2f ms de GPU (%d tramos medidos)\n",
                    r.ehDiff, r.hsCpu, r.hsGpu, r.sub, r.msCpu, r.msGpu, r.gpuMs, r.gpuN);
        CHECK(r.ok, "N 256: la GPU avanza el mar");
        CHECK(r.ehDiff < 0.01, "N 256: el mismo mar que la CPU (1 %)");
    }
}
#else
void testHosGpuStep() { BEGIN("HOS en GPU (sin modulo FLUIDS)"); }
#endif
