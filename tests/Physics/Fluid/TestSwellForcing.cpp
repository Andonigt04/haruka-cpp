// ================================================================================================
// EL OLEAJE QUE LLEGA A UN TROZO DE HOS (`Physics/Fluid/SwellForcing`): el mar de fondo del modelo espectral
// entra en los modos del MISMO estado del HOS como tasas por ola (las de `setBandRates`, la misma cuenta en CPU y
// GPU), sin una segunda capa.
//
// El oleaje de prueba sale de la misma física (`SpectralWaves`: Plant + DIA + ST4): un temporal de 12 m/s durante
// 24 h, del que se queda su parte LARGA (f ≤ 0,13 Hz, lo que viaja lejos) girada 30°, a un trozo en CALMA.
//   · el HOS LLEGA a ese mar: Hs, ola de pico y dirección del estado contra las del espectro en los modos que caben;
//   · CONTRAPRUEBA: un mar que ya tiene MÁS que lo que llega no recibe nada (no se cuenta dos veces el mar local);
//   · la semilla de la calma: un modo a cero exacto no crece con una tasa, con semilla sí.
// ================================================================================================
#include "Common/TestCommon.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "Haruka/Core/Modules.h"
#include "Haruka/Physics/Fluid/HosOcean.h"
#include "Haruka/Physics/Fluid/SpectralWaves.h"
#include "Haruka/Physics/Fluid/SwellForcing.h"

#ifdef HARUKA_MOD_FLUIDS
namespace {
constexpr double kPi = 3.14159265358979323846;
using namespace Haruka::Physics::Fluid;

/// Dirección media de la energía de las olas del estado (rad) y su ola de pico (m).
void stateDirPeak(const HosOcean& h, double& dir, double& lambdaP) {
    const int n = h.n();
    const auto& eh = h.etaHat(); const auto& ph = h.phiHat();
    const double g = h.params().gravity;
    const std::complex<double> I(0.0, 1.0);
    double sx = 0.0, sy = 0.0, best = 0.0; lambdaP = 0.0;
    std::vector<double> byK(n, 0.0);
    const double dk = std::abs(h.modeKx(1));
    for (size_t c = 1; c < (size_t)n * n; ++c) {
        const double w = h.modeOmega(c), k = h.modeK(c);
        if (!(w > 0.0)) continue;
        const auto A = 0.5 * (eh[c] + I * (w / g) * ph[c]);
        const double e = std::norm(A), th = std::atan2(h.modeKy(c), h.modeKx(c));
        sx += e * std::cos(th); sy += e * std::sin(th);
        const int b = std::min(n - 1, (int)std::lround(k / dk));
        byK[b] += std::norm(eh[c]);
    }
    for (int b = 1; b < n; ++b) if (byK[b] > best) { best = byK[b]; lambdaP = 2.0 * kPi / (b * dk); }
    dir = std::atan2(sy, sx);
}
} // namespace

void test_swell_forcing() {
    beginTest("swell_forcing");
    SpectralGrid grid;
    SpectralWaves sw(grid);
    std::vector<float> E((size_t)grid.bins(), 0.0f), Es((size_t)grid.bins(), 0.0f);
    sw.sources(E.data(), 12.0, 0.0, 24.0 * 3600.0);
    for (int i = 0; i < grid.nf; ++i)
        if (grid.freq(i) > 0.13) for (int j = 0; j < grid.nd; ++j) E[(size_t)i * grid.nd + j] = 0.0f;
    const double dirIn = 30.0 * kPi / 180.0;
    rotateSpectrum(grid, E.data(), -dirIn, Es.data());     // el mar de fondo va hacia 30°
    const auto ss = sw.stats(Es.data());
    const double lp = spectrumPeakWavelength(grid, Es.data());
    std::printf("    mar de fondo que llega: Hs %.2f m · ola de pico %.0f m (T %.1f s) · hacia %.0f°\n",
                ss.Hs, lp, 1.0 / ss.fp, ss.meanDir * 180.0 / kPi);

    // El trozo: 6 olas de pico de lado, N 64 (la ola más corta que cabe, λp/5).
    HosOcean o;
    HosOcean::Params p; p.n = 64; p.length = 6.0 * lp; p.order = 3;
    o.init(p);
    o.setState([](double, double) { return 0.0; }, [](double, double) { return 0.0; });
    std::vector<double> ra, rb;
    const SwellForcingStats s0 = swellRates(grid, Es.data(), o, 30.0, ra, rb);
    std::printf("    trozo %.0f m · N %d · lo que cabe del mar de fondo: Hs %.2f m\n", p.length, p.n, s0.targetHs);
    CHECK(s0.forced == 0 || s0.stateHs == 0.0, "calma sin semilla: el estado es cero");
    const int seeded = seedQuietModes(o, 1e-6, 0x5EED);
    CHECK(seeded > 0, "la semilla de la calma siembra los modos vacios");

    double ms = 0.0; int calls = 0;
    const double total = 20.0 * 60.0, dt = 10.0;
    SwellForcingStats st{};
    for (double t = 0.0; t < total; t += dt) {
        const auto a = std::chrono::steady_clock::now();
        st = swellRates(grid, Es.data(), o, 30.0, ra, rb);
        ms += 1000.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count(); ++calls;
        o.setBandRates(ra, rb);
        o.step(dt);
        if (std::fmod(t, 300.0) < dt * 0.5)
            std::printf("      %4.0f s: Hs del estado %.2f m (llega %.2f) · %d olas con tasa\n", t, o.significantHeight(), st.targetHs, st.forced);
    }
    double dir = 0.0, lpS = 0.0;
    stateDirPeak(o, dir, lpS);
    const double hs = o.significantHeight();
    std::printf("    a los %.0f min: Hs %.2f m (llega %.2f, %+.1f %%) · ola de pico %.0f m (%.0f) · hacia %.0f° (30) · %.2f ms por calculo de tasas\n",
                total / 60.0, hs, st.targetHs, 100.0 * (hs / st.targetHs - 1.0), lpS, lp, dir * 180.0 / kPi, ms / calls);
    CHECK(std::abs(hs / st.targetHs - 1.0) < 0.15, "el HOS llega a la Hs del mar de fondo (15 %)");
    CHECK(std::abs(lpS / lp - 1.0) < 0.2, "con su ola de pico (20 %)");
    CHECK(std::abs(dir - dirIn) < 15.0 * kPi / 180.0, "y su direccion (15°)");

    // CONTRAPRUEBA: si llega MENOS de lo que ya hay, nada sube.
    std::vector<float> Elow(Es);
    for (auto& v : Elow) v *= 0.25f;
    const double hs0 = o.significantHeight();
    int forcedLow = 0;
    for (double t = 0.0; t < 300.0; t += dt) {
        const auto s = swellRates(grid, Elow.data(), o, 30.0, ra, rb);
        forcedLow += s.forced;
        o.setBandRates(ra, rb);
        o.step(dt);
    }
    std::printf("    contraprueba (llega 1/4 de la energia): Hs %.2f -> %.2f m · olas con tasa por paso %.1f\n",
                hs0, o.significantHeight(), forcedLow / 30.0);
    CHECK(o.significantHeight() < hs0 * 1.03, "un mar con mas de lo que llega no crece (no se cuenta dos veces)");

    // EL ESTADO INICIAL: el mar de fondo que ya había llegado, de golpe (como el arranque del HOS), sin esperar a las tasas.
    HosOcean q;
    q.init(p);
    q.setState([](double, double) { return 0.0; }, [](double, double) { return 0.0; });
    const int put = initSwellModes(grid, Es.data(), q, 0xABCD);
    q.step(1.0);   // para que la cota en malla se rehaga
    double dq = 0.0, lq = 0.0;
    stateDirPeak(q, dq, lq);
    const SwellForcingStats sq = swellRates(grid, Es.data(), q, 30.0, ra, rb);
    std::printf("    estado inicial del mar de fondo: %d olas · Hs %.2f m (llega %.2f) · ola de pico %.0f m · hacia %.0f° · olas con tasa despues %d\n",
                put, q.significantHeight(), s0.targetHs, lq, dq * 180.0 / kPi, sq.forced);
    CHECK(std::abs(q.significantHeight() / s0.targetHs - 1.0) < 0.05, "el estado inicial tiene la Hs del mar de fondo (5 %)");
    CHECK(std::abs(dq - dirIn) < 15.0 * kPi / 180.0, "y su direccion");

    // AL DOBLAR EL TROZO, NO SE CUENTA DOS VECES (17-11): `OpenSea::resizeBand` dobla (`doubleDomain` + `seedQuietModes`) y vuelve
    // a poner lo que llega. La energía de antes queda en 1 de cada 4 modos; comparando modo a modo los otros 3 se llenaban
    // enteros (+75 % del objetivo por doblez): en el juego, de 7 a 1670 m el estado acababa con ×1,6 de Hs. Tras los dobleces la
    // Hs del estado sigue en lo que cabe en el trozo (15 %). Dos dobleces: el tercero, a malla fija, ya pierde las olas cortas.
    for (int d = 1; d <= 2; ++d) {
        q.doubleDomain();
        seedQuietModes(q, 1e-6, 0x5EA5EEDull ^ (uint64_t)d);
        const int putD = initSwellModes(grid, Es.data(), q, 0xABCDull + (uint64_t)d);
        q.step(1.0);
        const SwellForcingStats sd = swellRates(grid, Es.data(), q, 30.0, ra, rb);
        std::printf("    doblez %d (trozo %.0f m): %d olas puestas · Hs %.2f m (cabe %.2f, %+.0f %%)\n",
                    d, q.length(), putD, q.significantHeight(), sd.targetHs, 100.0 * (q.significantHeight() / sd.targetHs - 1.0));
        CHECK(std::abs(q.significantHeight() / sd.targetHs - 1.0) < 0.15, "tras doblar el trozo, la Hs sigue en lo que cabe (15 %)");
    }
}
#else
void test_swell_forcing() { beginTest("swell_forcing"); std::printf("    (sin modulo FLUIDS)\n"); }
#endif

HARUKA_REGISTER_TESTS(
    { "swell_forcing", test_swell_forcing });
