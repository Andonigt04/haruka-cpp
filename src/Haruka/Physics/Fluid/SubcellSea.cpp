#include "Haruka/Physics/Fluid/SubcellSea.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.14159265358979323846;
uint64_t mix64(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33;
    return x;
}
double u01(uint64_t seed, int a, int b, int c) {
    const uint64_t h = mix64(seed ^ mix64((uint64_t)(a + 1) * 0x9e3779b97f4a7c15ull ^ (uint64_t)(b + 7) * 0xbf58476d1ce4e5b9ull
                                          ^ (uint64_t)(c + 13) * 0x94d049bb133111ebull));
    return (double)(h >> 11) * (1.0 / 9007199254740992.0);
}
} // namespace

double SubcellSea::bandFreq(const SpectralGrid& g, int i) { return g.f0 * std::pow(g.fr, i); }
double SubcellSea::bandWidth(const SpectralGrid& g, int i) { return bandFreq(g, i) * (std::sqrt(g.fr) - 1.0 / std::sqrt(g.fr)); }

double SubcellSea::energy(const SpectralGrid& g, const float* E, int i, int j) {
    if (!E || i < 0 || j < 0 || j >= g.nd) return 0.0;
    if (i < g.nf) return std::max((double)E[(size_t)i * g.nd + j], 0.0);
    // LA COLA DE SATURACIÓN (Phillips, f⁻⁵) desde la última banda del espectro, con su distribución en dirección.
    const double last = std::max((double)E[(size_t)(g.nf - 1) * g.nd + j], 0.0);
    return last * std::pow(bandFreq(g, g.nf - 1) / bandFreq(g, i), 5.0);
}

double SubcellSea::waveNumber(double omega, double depth, double gravity) {
    double k = omega * omega / gravity;                       // agua honda
    if (depth > 0.0) for (int it = 0; it < 40; ++it) k = omega * omega / (gravity * std::tanh(std::max(k * depth, 1e-9)));
    return k;
}

std::vector<SubcellWave> SubcellSea::build(const SpectralGrid& g, const float* E, double cutoffLambdaM, double depth, uint64_t seed,
                                           int maxWaves) {
    std::vector<SubcellWave> out;
    if (!E || cutoffLambdaM <= kMinLambdaM) return out;
    const double dth = g.dtheta();
    for (int i = 0; (int)out.size() + kDirsPerBand <= maxWaves; ++i) {
        const double f = bandFreq(g, i), om = 2.0 * kPi * f;
        const double k = waveNumber(om, depth, g.g), lambda = 2.0 * kPi / k;
        if (lambda < kMinLambdaM) break;           // más corta: capilar
        if (lambda >= cutoffLambdaM) continue;     // la resuelve el nivel
        // La energía de la banda y su distribución en dirección (para sortear las direcciones).
        double tot = 0.0;
        std::vector<double> cdf((size_t)g.nd, 0.0);
        for (int j = 0; j < g.nd; ++j) { tot += energy(g, E, i, j); cdf[(size_t)j] = tot; }
        if (!(tot > 0.0)) continue;
        const double var = tot * bandWidth(g, i) * dth;   // varianza de cota de la banda
        const double aEach = std::sqrt(2.0 * var / kDirsPerBand);
        for (int s = 0; s < kDirsPerBand; ++s) {
            // Una dirección por estrato del CDF (estratificado: las dos no caen juntas), dentro de su bin al azar.
            const double u = (s + u01(seed, i, s, 1)) / kDirsPerBand * tot;
            const int j = (int)(std::lower_bound(cdf.begin(), cdf.end(), u) - cdf.begin());
            const double th = g.theta(std::min(j, g.nd - 1)) + (u01(seed, i, s, 2) - 0.5) * dth;
            SubcellWave w;
            w.kx = (float)(k * std::cos(th)); w.kz = (float)(k * std::sin(th));
            w.omega = (float)om; w.amp = (float)aEach;
            w.phase = (float)(2.0 * kPi * u01(seed, i, s, 3));
            w.band = i;
            out.push_back(w);
        }
    }
    return out;
}

double SubcellSea::height(const std::vector<SubcellWave>& w, double x, double z, double t) {
    double h = 0.0;
    for (const auto& c : w) h += c.amp * std::cos(c.kx * x + c.kz * z - c.omega * t + c.phase);
    return h;
}

glm::dvec2 SubcellSea::slope(const std::vector<SubcellWave>& w, double x, double z, double t) {
    glm::dvec2 s(0.0);
    for (const auto& c : w) {
        const double sn = -c.amp * std::sin(c.kx * x + c.kz * z - c.omega * t + c.phase);
        s += glm::dvec2(c.kx * sn, c.kz * sn);
    }
    return s;
}

double SubcellSea::variance(const std::vector<SubcellWave>& w) {
    double v = 0.0;
    for (const auto& c : w) v += 0.5 * (double)c.amp * c.amp;
    return v;
}

double SubcellSea::slopeVariance(const std::vector<SubcellWave>& w) {
    double v = 0.0;
    for (const auto& c : w) v += 0.5 * (double)c.amp * c.amp * ((double)c.kx * c.kx + (double)c.kz * c.kz);
    return v;
}

double SubcellSea::spectrumVariance(const SpectralGrid& g, const float* E, double lambdaMin, double lambdaMax, double depth) {
    if (!E) return 0.0;
    double v = 0.0;
    for (int i = 0; i < 400; ++i) {
        const double om = 2.0 * kPi * bandFreq(g, i), lambda = 2.0 * kPi / waveNumber(om, depth, g.g);
        if (lambda < lambdaMin) break;
        if (lambda >= lambdaMax) continue;
        for (int j = 0; j < g.nd; ++j) v += energy(g, E, i, j) * bandWidth(g, i) * g.dtheta();
    }
    return v;
}

void SubcellSea::pack(const std::vector<SubcellWave>& w, std::vector<glm::vec4>& out) {
    out.clear();
    out.reserve(w.size() * 2);
    for (const auto& c : w) {
        out.emplace_back(c.kx, c.kz, c.omega, c.amp);
        const float k = std::sqrt(c.kx * c.kx + c.kz * c.kz);
        out.emplace_back(c.phase, k > 0.0f ? 2.0f * (float)kPi / k : 0.0f, 0.0f, 0.0f);
    }
}

} // namespace Haruka::Physics::Fluid
