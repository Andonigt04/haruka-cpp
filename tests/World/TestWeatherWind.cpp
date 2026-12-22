// ================================================================================================
// EL VIENTO DEL CLIMA contra la Tierra: es lo que genera el mar, así que si sopla como una brisa
// perpetua, el mar sale liso por mucha física que tenga el agua (Andoni, 14-11: "es liso de momento
// y no hay ni oleaje ni olas ni rollos" — medido: 3,5 m/s, Hs 0,27 m).
//
// La Tierra (medido, SOLO como referencia de test, no como entrada):
//   · velocidad media del viento a 10 m sobre el océano: ~7 m/s (6-8 según la base de datos);
//   · media zonal: ALISIOS del este entre ~5° y 30° (−4 a −7 m/s), PONIENTE entre ~35° y 60°
//     (+5 a +10 m/s, la del hemisferio sur la más fuerte), levante polar flojo;
//   · temporales (> 17 m/s) del orden de un 1-5 % del tiempo en latitudes medias.
// ================================================================================================
#include "Common/TestCommon.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/World/WeatherSystem.h"

namespace {
constexpr double kPi = 3.14159265358979323846;
const glm::dvec3 kNorthAxis(0.0, 1.0, 0.0);
}

void test_weather_wind_climate() {
    beginTest("weather_wind_climate");
    Haruka::World::WeatherSystem w;
    w.configure(7u, 6371000.0);
    // Direcciones repartidas por igual en la esfera (Fibonacci) y 60 días cada 6 h.
    const int N = 2000;
    std::vector<glm::dvec3> dirs(N);
    const double ga = kPi * (3.0 - std::sqrt(5.0));
    for (int i = 0; i < N; ++i) {
        const double y = 1.0 - 2.0 * (i + 0.5) / N, r = std::sqrt(1.0 - y * y);
        dirs[i] = glm::dvec3(r * std::cos(ga * i), y, r * std::sin(ga * i));
    }
    const int bands = 9;   // 0-10°, 10-20°, ... 80-90° (los dos hemisferios juntos)
    std::vector<double> uSum(bands, 0.0), sSum(bands, 0.0);
    std::vector<int> cnt(bands, 0);
    double speedSum = 0.0, gale = 0.0, samples = 0.0;
    double calm30 = 0.0, n30 = 0.0;   // la franja de las calmas (25-35°): fracción del tiempo con < 2 m/s
    std::vector<glm::dvec3> out(N);
    double windNs = 0.0;
    for (int t = 0; t < 240; ++t) {
        w.setTime(t * 6.0 * 3600.0);
        const auto a = std::chrono::steady_clock::now();
        w.windAtMany(dirs.data(), N, out.data());
        windNs += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - a).count();
        for (int i = 0; i < N; ++i) {
            const glm::dvec3& d = dirs[i];
            glm::dvec3 east = glm::cross(kNorthAxis, d);
            const double el = glm::length(east);
            if (el < 1e-6) continue;
            east /= el;
            const double lat = std::asin(glm::clamp(d.y, -1.0, 1.0)) * 180.0 / kPi;
            const int b = std::min(bands - 1, (int)(std::abs(lat) / 10.0));
            const double sp = glm::length(out[i]);
            uSum[b] += glm::dot(out[i], east); sSum[b] += sp; cnt[b]++;
            speedSum += sp; samples += 1.0;
            if (sp > 17.0) gale += 1.0;
            if (std::abs(lat) > 25.0 && std::abs(lat) < 35.0) { n30 += 1.0; if (sp < 2.0) calm30 += 1.0; }
        }
    }
    std::printf("    latitud   viento zonal medio (+ = poniente)   velocidad media\n");
    for (int b = 0; b < bands; ++b)
        std::printf("    %2d-%2d°        %+6.2f m/s                      %5.2f m/s\n", b * 10, b * 10 + 10, uSum[b] / cnt[b], sSum[b] / cnt[b]);
    const double mean = speedSum / samples, galePct = 100.0 * gale / samples;
    const double trades = (uSum[1] + uSum[2]) / (cnt[1] + cnt[2]), westerlies = (uSum[4] + uSum[5]) / (cnt[4] + cnt[5]);
    std::printf("    media global %.2f m/s (Tierra ~7) · alisios 10-30° %+.2f · poniente 40-60° %+.2f · temporal >17 m/s %.2f %% del tiempo\n",
                mean, trades, westerlies, galePct);
    CHECK(mean > 5.5 && mean < 9.0, "velocidad media como la de los oceanos de la Tierra (5,5-9 m/s)");
    CHECK(trades < -3.0, "alisios del este entre 10 y 30 grados");
    CHECK(westerlies > 4.0, "poniente entre 40 y 60 grados");
    CHECK(galePct > 0.3 && galePct < 10.0, "hay temporales, pocos (0,3-10 % del tiempo)");
    // LAS CALMAS DONDE CAMBIA LA CÉLULA (30°) no son un plato: en la Tierra soplan ~5-6 m/s de media (variables) y la
    // calma de verdad (< 2 m/s) es una fracción del tiempo. Sin los remolinos sinópticos salía 0,8-1,1 m/s días seguidos.
    const double s2030 = (sSum[2] + sSum[3]) / (cnt[2] + cnt[3]), calmPct = 100.0 * calm30 / std::max(n30, 1.0);
    std::printf("    coste: %.0f ns por muestra de viento (las columnas piden 4096 por tesela)\n", windNs / (240.0 * N));
    std::printf("    franja 20-40°: %.2f m/s de media · a 25-35° en calma (< 2 m/s) el %.1f %% del tiempo\n", s2030, calmPct);
    CHECK(s2030 > 5.0, "en la franja de 20-40° sopla como en la Tierra (> 5 m/s de media)");
    CHECK(calmPct < 15.0, "y la calma de 30° es una fraccion del tiempo, no un plato (< 15 %)");
}

HARUKA_REGISTER_TESTS(
    { "weather_wind_climate", test_weather_wind_climate },
);
