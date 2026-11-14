// ================================================================================================
// EL OLEAJE ESPECTRAL (`Physics/Fluid/SpectralWaves`), balance de un punto: viento de Plant + DIA + saturación ST4.
// Las leyes OBSERVADAS solo como test (nunca como entrada):
//   · Pierson-Moskowitz (mar plenamente formado): Hs ≈ 0,24·U10²/g, f_p ≈ 0,13·g/U10;
//   · crecimiento por DURACIÓN (Coastal Engineering Manual 2002, con u*; el Shore Protection Manual de 1984 da
//     hasta 2,3x más a 12 h: entre los dos va la dispersión de las medidas).
// Y lo que es exacto: el DIA conserva la energía; sin viento no nace mar.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Core/Modules.h"
#ifdef HARUKA_MOD_FLUIDS

#include <cmath>
#include <cstdio>
#include <vector>
#include <cstdio>

#include "Haruka/Physics/Fluid/SpectralWaves.h"

using Haruka::Physics::Fluid::SpectralGrid;
using Haruka::Physics::Fluid::SpectralWaves;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double g = 9.81;

/// Un espectro de JONSWAP (solo para tener un mar de partida con forma) con cos² en dirección.
std::vector<float> jonswap(const SpectralGrid& G, double fp, double Hs, double dir) {
    std::vector<float> E(G.bins(), 0.0f);
    double m0 = 0.0;
    for (int i = 0; i < G.nf; ++i) {
        const double f = G.freq(i), s = f <= fp ? 0.07 : 0.09;
        const double S = std::pow(f, -5.0) * std::exp(-1.25 * std::pow(fp / f, 4.0)) * std::pow(3.3, std::exp(-std::pow(f - fp, 2.0) / (2 * s * s * fp * fp)));
        for (int j = 0; j < G.nd; ++j) {
            const double c = std::cos(G.theta(j) - dir);
            const double D = c > 0.0 ? (2.0 / kPi) * c * c : 0.0;
            E[(size_t)i * G.nd + j] = (float)(S * D);
            m0 += S * D * G.dfreq(i) * G.dtheta();
        }
    }
    const double k = (Hs / 4.0) * (Hs / 4.0) / m0;
    for (auto& e : E) e = (float)(e * k);
    return E;
}
} // namespace

void test_spectral_dia_conserves() {
    beginTest("spectral_dia_conserves");
    SpectralGrid G;
    SpectralWaves W(G);
    W.params().wind = false; W.params().breaking = false;
    // Un mar de fondo estrecho LEJOS de los bordes de la malla: lo que el DIA manda por encima de la última frecuencia
    // sale de la malla (es el sumidero de las cortas, correcto), y eso no es "no conservar".
    auto E = jonswap(G, 0.08, 2.0, 0.0);
    for (int i = 0; i < G.nf; ++i) if (G.freq(i) > 0.16 || G.freq(i) < 0.05) for (int j = 0; j < G.nd; ++j) E[(size_t)i * G.nd + j] = 0.0f;
    std::vector<float> Sin0(G.bins()), Snl0(G.bins()), Sds0(G.bins());
    W.rates(E.data(), 0.0, 0.0, Sin0.data(), Snl0.data(), Sds0.data());
    double net = 0.0, mag = 0.0, below = 0.0;
    const auto st0 = W.stats(E.data());
    for (int i = 0; i < G.nf; ++i)
        for (int j = 0; j < G.nd; ++j) {
            const double s = Snl0[(size_t)i * G.nd + j] * G.dfreq(i) * G.dtheta();
            net += s; mag += std::abs(s);
            if (G.freq(i) < st0.fp * 0.93) below += s;
        }
    // Solo el DIA unas horas: el pico tiene que BAJAR (el mar madura) sin crear ni destruir energía.
    for (int h = 0; h < 6; ++h) W.sources(E.data(), 0.0, 0.0, 3600.0);
    const auto st1 = W.stats(E.data());
    std::vector<float> Sin(G.bins()), Snl(G.bins()), Sds(G.bins());
    W.rates(E.data(), 0.0, 0.0, Sin.data(), Snl.data(), Sds.data());
    std::printf("    DIA sobre un mar de 0,08 Hz (0,05-0,16): neto %.2e de %.2e (|S|) · por debajo del pico %+.2e m²/s\n", net, mag, below);
    std::printf("    6 h solo DIA: Hs %.3f -> %.3f m · f_p %.3f -> %.3f Hz\n", st0.Hs, st1.Hs, st0.fp, st1.fp);
    CHECK(std::abs(net) < 0.02 * mag, "el DIA conserva la energia (neto < 2 % de lo que mueve)");
    CHECK(below > 0.0, "y la pasa hacia frecuencias mas bajas que el pico");
    CHECK(st1.fp <= st0.fp && std::abs(st1.Hs - st0.Hs) / st0.Hs < 0.05, "el pico baja y la energia se conserva (5 %)");
}

void test_spectral_fully_developed() {
    beginTest("spectral_fully_developed");
    SpectralGrid G;
    for (double U : { 10.0, 15.0 }) {
        SpectralWaves W(G);
        std::vector<float> E(G.bins(), 0.0f);
        double t = 0.0;
        double Hs6 = 0.0, Hs24 = 0.0;
        for (; t < 96 * 3600.0; t += 600.0) {
            W.sources(E.data(), U, 0.0, 600.0);
            if (std::abs(t - 6 * 3600.0) < 300) Hs6 = W.stats(E.data()).Hs;
            if (std::abs(t - 24 * 3600.0) < 300) Hs24 = W.stats(E.data()).Hs;
        }
        const auto st = W.stats(E.data());
        const double HsPM = 0.24 * U * U / g, fpPM = 0.13 * g / U;
        std::printf("    U %.0f m/s: Hs 6 h %.2f · 24 h %.2f · 96 h %.2f m (PM %.2f) · f_p %.3f Hz (PM %.3f) · direccion %.0f°\n",
                    U, Hs6, Hs24, st.Hs, HsPM, st.fp, fpPM, st.meanDir * 180.0 / kPi);
        CHECK(st.Hs > 0.6 * HsPM && st.Hs < 1.5 * HsPM, "mar formado: Hs de Pierson-Moskowitz (0,6-1,5x)");
        CHECK(st.fp > 0.7 * fpPM && st.fp < 1.4 * fpPM, "y su frecuencia de pico (0,7-1,4x)");
        CHECK(std::abs(st.meanDir) < 0.2, "y va hacia donde sopla");
    }
}

void test_spectral_duration_growth() {
    beginTest("spectral_duration_growth");
    // Crecimiento con la DURACIÓN del viento, contra el Shore Protection Manual (observado).
    SpectralGrid G;
    SpectralWaves W(G);
    const double U = 15.0;
    std::vector<float> E(G.bins(), 0.0f);
    double t = 0.0;
    bool ok = true;
    double prev = 0.0;
    for (double th : { 1.0, 3.0, 6.0, 12.0 }) {
        for (; t < th * 3600.0 - 1.0; t += 300.0) W.sources(E.data(), U, 0.0, 300.0);
        const double Hs = W.stats(E.data()).Hs;
        // CEM (2002), con u* (el mismo Cd de Wu del modelo): g·t/u* = 77,23·(g·X/u*²)^0,67, g·Hs/u*² = 4,13e-2·(g·X/u*²)^0,5.
        const double us = std::sqrt((0.8 + 0.065 * U) * 1e-3) * U;
        const double X = std::pow(g * t / us / 77.23, 1.0 / 0.67);
        const double HsLaw = std::min(4.13e-2 * std::sqrt(X) * us * us / g, 0.24 * U * U / g);
        // Y el SPM (1984), más alto: entre los dos va la dispersión de las medidas.
        const double Fd = std::pow(g * t / U / 68.8, 1.5);
        const double HsSPM = std::min(0.0016 * std::sqrt(Fd), 0.2433) * U * U / g;
        std::printf("    %4.0f h a %.0f m/s: Hs %.2f m (CEM %.2f -> %.2fx · SPM %.2f)\n", th, U, Hs, HsLaw, Hs / HsLaw, HsSPM);
        ok = ok && Hs > 0.5 * HsLaw && Hs < 2.0 * HsLaw && Hs > prev;
        prev = Hs;
    }
    CHECK(ok, "crece con el tiempo como el mar observado (0,5-2x del CEM en 1-12 h)");
}

void test_spectral_calm() {
    beginTest("spectral_calm");
    SpectralGrid G;
    SpectralWaves W(G);
    std::vector<float> E(G.bins(), 0.0f);
    for (int s = 0; s < 24; ++s) W.sources(E.data(), 0.0, 0.0, 3600.0);
    const double Hs0 = W.stats(E.data()).Hs;
    // Y un mar de fondo que entra contra el viento se frena.
    auto S = jonswap(G, 0.08, 2.0, 0.0);
    SpectralWaves W2(G);
    const double Hsa = W2.stats(S.data()).Hs;
    for (int s = 0; s < 6; ++s) W2.sources(S.data(), 12.0, kPi, 3600.0);
    std::vector<float> S2 = jonswap(G, 0.08, 2.0, 0.0);
    SpectralWaves W3(G);
    W3.params().wind = false;
    for (int s = 0; s < 6; ++s) W3.sources(S2.data(), 0.0, 0.0, 3600.0);
    // El mar contrario CRECE (el viento lo hace) pero lo que iba a favor del swell se frena: se mira solo esa mitad.
    double sw = 0.0, sw0 = 0.0;
    for (int i = 0; i < G.nf; ++i)
        for (int j = 0; j < G.nd; ++j)
            if (std::cos(G.theta(j)) > 0.3) {
                sw += S[(size_t)i * G.nd + j] * G.dfreq(i) * G.dtheta();
                sw0 += S2[(size_t)i * G.nd + j] * G.dfreq(i) * G.dtheta();
            }
    std::printf("    24 h sin viento desde la calma: Hs %.2e m · swell de 2 m 6 h contra 12 m/s: su mitad %.3f m² (sin viento %.3f m²) · Hs total %.2f -> %.2f\n",
                Hs0, sw, sw0, Hsa, W2.stats(S.data()).Hs);
    CHECK(Hs0 < 1e-6, "sin viento no nace mar");
    CHECK(sw < sw0, "el viento en contra frena el mar de fondo");
}

#else
void test_spectral_dia_conserves()   { beginTest("spectral_dia_conserves");   std::printf("    (sin modulo FLUIDS)\n"); }
void test_spectral_fully_developed() { beginTest("spectral_fully_developed"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_spectral_duration_growth() { beginTest("spectral_duration_growth"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_spectral_calm()            { beginTest("spectral_calm");            std::printf("    (sin modulo FLUIDS)\n"); }
#endif

HARUKA_REGISTER_TESTS(
    { "spectral_dia_conserves", test_spectral_dia_conserves },
    { "spectral_fully_developed", test_spectral_fully_developed },
    { "spectral_duration_growth", test_spectral_duration_growth },
    { "spectral_calm", test_spectral_calm },
);
