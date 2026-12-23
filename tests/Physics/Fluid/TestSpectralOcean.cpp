// ================================================================================================
// EL OLEAJE VIAJANDO POR EL PLANETA (`Physics/Fluid/SpectralOcean`). Lo que es exacto:
//   · un paquete avanza c_g·t (la velocidad de GRUPO, g/(4πf));
//   · sigue un CÍRCULO MÁXIMO: saliendo hacia el este desde 30°N, cruza el ecuador a los 90° de arco con rumbo 30° al
//     sur del este;
//   · sin viento ni costas, la energía se conserva;
//   · DISPERSIÓN (Snodgrass et al. 1966): tras una borrasca, a d km llegan primero los periodos LARGOS y la frecuencia
//     del pico SUBE con el tiempo: f = g·t/(4π·d).
// ⚠️ Aguas arriba de primer orden en celdas de 5°: el paquete se ensancha (difusión numérica), el centroide no.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Core/Modules.h"

#include <cmath>
#include <cstdio>
#include <vector>

#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Physics/Fluid/SpectralOcean.h"
#include <thread>

using Haruka::Physics::Fluid::SpectralOcean;

namespace {
constexpr double kPi = 3.14159265358979323846;

/// Centroide (lat, lon, dirección media) de la energía de UNA frecuencia en todo el océano.
void centroid(const SpectralOcean& o, int fi, double& lat, double& lon, double& dir) {
    const auto& G = o.config().grid;
    glm::dvec3 c(0.0); double sx = 0.0, sy = 0.0;
    for (int b = 0; b < o.nlat(); ++b)
        for (int a = 0; a < o.nlon(); ++a) {
            const float* e = o.cell(a, b) + (size_t)fi * G.nd;
            double m = 0.0;
            for (int j = 0; j < G.nd; ++j) { m += e[j]; sx += e[j] * std::cos(G.theta(j)); sy += e[j] * std::sin(G.theta(j)); }
            c += o.cellDir(a, b) * m;
        }
    SpectralOcean::latLon(c, lat, lon);
    dir = std::atan2(sy, sx);
}
SpectralOcean::Config cfg() { SpectralOcean::Config c; c.radius = 6371000.0; c.cellDeg = 3.0; c.maxLatDeg = 72.0; return c; }
/// El pool del motor (como en el juego): celdas y frecuencias repartidas entre hilos.
Haruka::Core::Jobs::JobSystem& pool() {
    static Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency() - 1));
    return js;
}
void parallel(SpectralOcean& o) {
    o.setParallel([](size_t n, const std::function<void(size_t)>& fn) { pool().parallelFor(0, n, fn); });
}
}

void test_spectral_ocean_travel() {
    beginTest("spectral_ocean_travel");
    SpectralOcean o;
    o.init(cfg(), nullptr);
    parallel(o);
    o.waves().params().wind = false; o.waves().params().nonlinear = false; o.waves().params().breaking = false;
    const auto& G = o.config().grid;
    const int fi = 8;   // ~0,075 Hz: T ≈ 13 s, el mar de fondo típico
    int a, b;
    // (1) En el ecuador hacia el este: avanza c_g·t.
    o.cellOf(SpectralOcean::dirOf(0.0, 0.0), a, b);
    o.cell(a, b)[(size_t)fi * G.nd + 0] = 1.0f;
    double lat0, lon0, d0; centroid(o, fi, lat0, lon0, d0);
    const double E0 = o.totalEnergy();
    const double T = 2.0 * 86400.0;
    o.advance(T, nullptr);
    double lat1, lon1, d1; centroid(o, fi, lat1, lon1, d1);
    const double moved = (lon1 - lon0) * o.config().radius, expect = G.groupSpeed(fi) * T;
    std::printf("    f %.3f Hz (c_g %.2f m/s) 2 dias por el ecuador: %.0f km (c_g·t %.0f km, %+.1f %%) · lat %.2f° · energia %+.2e\n",
                G.freq(fi), G.groupSpeed(fi), moved * 1e-3, expect * 1e-3, 100.0 * (moved - expect) / expect, lat1 * 180 / kPi,
                (o.totalEnergy() - E0) / E0);
    CHECK(std::abs(moved - expect) / expect < 0.10, "avanza a la velocidad de grupo (10 %)");
    CHECK(std::abs(lat1) < 2.0 * kPi / 180.0, "por el ecuador, sin desviarse");
    CHECK(std::abs(o.totalEnergy() - E0) / E0 < 0.01, "sin viento ni costas la energia se conserva (1 %)");

    // (2) Desde 30°N hacia el este: círculo máximo. A los 90° de arco, en el ecuador con rumbo −30°.
    SpectralOcean g;
    g.init(cfg(), nullptr);
    parallel(g);
    g.waves().params().wind = false; g.waves().params().nonlinear = false; g.waves().params().breaking = false;
    g.cellOf(SpectralOcean::dirOf(30.0 * kPi / 180.0, 0.0), a, b);
    g.cell(a, b)[(size_t)fi * G.nd + 0] = 1.0f;
    const double Tq = (0.5 * kPi * g.config().radius) / G.groupSpeed(fi);
    g.advance(Tq, nullptr);
    double lat2, lon2, d2; centroid(g, fi, lat2, lon2, d2);
    std::printf("    desde 30N hacia el este, 90° de arco (%.1f dias): lat %.1f° (circulo maximo 0°) · lon %.1f° (90°) · rumbo %.0f° (-30°)\n",
                Tq / 86400.0, lat2 * 180 / kPi, lon2 * 180 / kPi, d2 * 180 / kPi);
    CHECK(std::abs(lat2 * 180 / kPi) < 8.0, "sigue el circulo maximo: cruza el ecuador a los 90 grados");
    CHECK(std::abs(d2 * 180 / kPi + 30.0) < 12.0, "con rumbo 30 grados al sur del este");
}

void test_spectral_ocean_swell_dispersion() {
    beginTest("spectral_ocean_swell_dispersion");
    // Una BORRASCA de 20 m/s y 900 km de radio un día entero en (0°, 0°), soplando al este; luego calma. Un punto a
    // 40° al este (4450 km) sin una gota de viento recibe su mar de fondo: primero el largo, luego el corto.
    SpectralOcean o;
    o.init(cfg(), nullptr);
    parallel(o);
    const auto& G = o.config().grid;
    const glm::dvec3 c0 = SpectralOcean::dirOf(0.0, 0.0);
    const double R = o.config().radius, rad = 900e3;
    bool storm = true;
    auto wind = [&](const glm::dvec3* d, int n, glm::dvec3* out) {
        for (int k = 0; k < n; ++k) {
            const double dist = std::acos(glm::clamp(glm::dot(d[k], c0), -1.0, 1.0)) * R;
            glm::dvec3 east = glm::cross(glm::dvec3(0, 1, 0), d[k]);
            east = glm::length(east) > 1e-9 ? glm::normalize(east) : glm::dvec3(1, 0, 0);
            out[k] = (storm && dist < rad) ? east * 20.0 : glm::dvec3(0.0);
        }
    };
    o.advance(86400.0, wind);
    const auto stStorm = o.statsAt(c0);
    storm = false;
    const double d = 40.0 * kPi / 180.0 * R;
    const glm::dvec3 rx = SpectralOcean::dirOf(0.0, 40.0 * kPi / 180.0);
    std::printf("    borrasca: Hs %.2f m, f_p %.3f Hz bajo ella. En el receptor a %.0f km, sin viento:\n", stStorm.Hs, stStorm.fp, d * 1e-3);
    double t = 86400.0, fpPrev = 0.0;
    int rising = 0, checks = 0, agree = 0;
    for (int day = 0; day < 6; ++day) {
        o.advance(12.0 * 3600.0, wind);
        t += 12.0 * 3600.0;
        const auto st = o.statsAt(rx);
        // El centro del temporal sopló durante el día 0: la ola de f llega a t ≈ 12 h + d/c_g(f) → f ≈ g·(t−12h)/(4π d).
        const double fTheory = 9.81 * (t - 0.5 * 86400.0) / (4.0 * kPi * d);
        std::printf("      %.1f dias: Hs %.2f m · f_p %.3f Hz (dispersion %.3f Hz)\n", t / 86400.0, st.Hs, st.fp, fTheory);
        if (st.Hs > 0.05) {
            ++checks;
            if (st.fp >= fpPrev - 1e-6) ++rising;
            if (std::abs(st.fp - fTheory) / fTheory < 0.3) ++agree;
            fpPrev = st.fp;
        }
    }
    CHECK(checks >= 3, "el mar de fondo llega al receptor (Hs > 5 cm varios dias)");
    CHECK(rising == checks, "primero el largo: la frecuencia del pico sube con el tiempo (Snodgrass)");
    CHECK(agree >= checks - 1, "y sigue la dispersion f = g t / (4 pi d) (30 %)");
}
#else
void test_spectral_ocean_travel() { beginTest("spectral_ocean_travel"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_spectral_ocean_swell_dispersion() { beginTest("spectral_ocean_swell_dispersion"); std::printf("    (sin modulo FLUIDS)\n"); }
#endif

HARUKA_REGISTER_TESTS(
    { "spectral_ocean_travel", test_spectral_ocean_travel },
    { "spectral_ocean_swell_dispersion", test_spectral_ocean_swell_dispersion },
);
