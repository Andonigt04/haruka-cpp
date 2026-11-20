#include "Haruka/Physics/Fluid/SwellForcing.h"

#include <algorithm>
#include <cmath>
#include <complex>

#include "Haruka/Physics/Fluid/HosOcean.h"

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.14159265358979323846;
using cplx = std::complex<double>;

/// E en frecuencia y dirección continuas (bilineal en log f y en θ, periódica en θ; 0 fuera de las frecuencias).
double sampleE(const SpectralGrid& g, const float* E, double f, double th) {
    if (!(f > 0.0)) return 0.0;
    const double fi = std::log(f / g.f0) / std::log(g.fr);
    if (fi < 0.0 || fi > g.nf - 1) return 0.0;
    double dj = th / g.dtheta();
    dj -= std::floor(dj / g.nd) * g.nd;
    const int i0 = std::min((int)fi, g.nf - 2), j0 = (int)dj % g.nd, j1 = (j0 + 1) % g.nd;
    const double ti = fi - i0, tj = dj - std::floor(dj);
    auto at = [&](int i, int j) { return (double)E[(size_t)i * g.nd + j]; };
    return (1 - ti) * ((1 - tj) * at(i0, j0) + tj * at(i0, j1)) + ti * ((1 - tj) * at(i0 + 1, j0) + tj * at(i0 + 1, j1));
}

/// Generador sin estado (splitmix64): la misma semilla da el mismo mar en cualquier máquina.
uint64_t mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
} // namespace

void rotateSpectrum(const SpectralGrid& g, const float* in, double angle, float* out, int sign) {
    for (int i = 0; i < g.nf; ++i)
        for (int j = 0; j < g.nd; ++j) {
            double dj = ((sign < 0 ? -1.0 : 1.0) * g.theta(j) + angle) / g.dtheta();
            dj -= std::floor(dj / g.nd) * g.nd;
            const int j0 = (int)dj % g.nd, j1 = (j0 + 1) % g.nd;
            const double t = dj - std::floor(dj);
            out[(size_t)i * g.nd + j] = (float)((1 - t) * in[(size_t)i * g.nd + j0] + t * in[(size_t)i * g.nd + j1]);
        }
}

double spectrumPeakWavelength(const SpectralGrid& g, const float* E) {
    double best = 0.0; int bi = -1;
    for (int i = 0; i < g.nf; ++i) {
        double s = 0.0;
        for (int j = 0; j < g.nd; ++j) s += E[(size_t)i * g.nd + j];
        if (s > best) { best = s; bi = i; }
    }
    if (bi < 0 || !(best > 0.0)) return 0.0;
    const double f = g.freq(bi);
    return g.g / (2.0 * kPi * f * f);
}

SwellForcingStats swellRates(const SpectralGrid& g, const float* E, const HosOcean& h, double tauMinS,
                             std::vector<double>& rateA, std::vector<double>& rateB, double maxLnGain) {
    SwellForcingStats st;
    const int n = h.n();
    const size_t NN = (size_t)n * n;
    rateA.assign(NN, 0.0);
    rateB.assign(NN, 0.0);
    if (n < 4) return st;
    const double grav = h.params().gravity;
    const double dkx = std::abs(h.modeKx(1)), dky = std::abs(h.modeKy((size_t)n));
    const double Lx = 2.0 * kPi / dkx;
    const auto& eh = h.etaHat();
    const auto& ph = h.phiHat();
    const cplx I(0.0, 1.0);
    double varT = 0.0, varS = 0.0;
    for (size_t c = 1; c < NN; ++c) {
        const int i = (int)(c % n), j = (int)(c / n);
        if (i == n / 2 || j == n / 2) continue;               // Nyquist: sin ola propia
        const double k = h.modeK(c), w = h.modeOmega(c);
        if (!(k > 0.0) || !(w > 0.0)) continue;
        const double f = w / (2.0 * kPi);
        const double thA = std::atan2(h.modeKy(c), h.modeKx(c));
        // Ψ·Δkx·Δky de cada ola; |A|² es la MITAD de su varianza (la otra mitad es B del modo −k, su conjugado).
        const double psiFac = w / (4.0 * kPi * k * k) * dkx * dky * 0.5;
        const double TA = sampleE(g, E, f, thA) * psiFac, TB = sampleE(g, E, f, thA + kPi) * psiFac;
        if (!(TA > 0.0) && !(TB > 0.0)) continue;
        const cplx A = 0.5 * (eh[c] + I * (w / grav) * ph[c]), B = 0.5 * (eh[c] - I * (w / grav) * ph[c]);
        const double EA = std::norm(A), EB = std::norm(B);
        varT += TA + TB; varS += EA + EB;
        // Lo que tarda la ola en cruzar el trozo, a su velocidad de grupo (agua honda: c_g = ω/(2k)).
        const double tau = std::max(tauMinS, Lx / (0.5 * w / k));
        auto rate = [&](double T, double Ec) {
            if (!(T > Ec)) return 0.0;
            return std::min(std::log(T / std::max(Ec, 1e-300)), maxLnGain) / tau;
        };
        rateA[c] = rate(TA, EA);
        rateB[c] = rate(TB, EB);
    }
    st.targetHs = 4.0 * std::sqrt(varT);
    st.stateHs = 4.0 * std::sqrt(varS);
    // ⚠️ EN TOTAL, no solo ola a ola: lo no lineal del HOS reparte la energía entre olas, así que siempre hay alguna por
    // debajo de lo suyo aunque el conjunto ya tenga lo que llega — y subiendo solo esas el mar se pasaba (medido en el
    // juego 14-11: el estado con Hs 0,74 m cuando llegaban 0,39). Lo que entra es lo que FALTA en la banda: si el estado
    // ya tiene esa energía, nada; por debajo, en proporción a lo que falta.
    const double gap = varT > 0.0 ? std::max(0.0, 1.0 - varS / varT) : 0.0;
    for (size_t c = 0; c < NN; ++c) {
        rateA[c] *= gap; rateB[c] *= gap;
        st.forced += (rateA[c] > 0.0) + (rateB[c] > 0.0);
    }
    return st;
}

int initSwellModes(const SpectralGrid& g, const float* E, HosOcean& h, uint64_t seed) {
    const int n = h.n();
    if (n < 4) return 0;
    std::vector<cplx> eh = h.etaHat(), ph = h.phiHat();
    const double grav = h.params().gravity;
    const double dkx = std::abs(h.modeKx(1)), dky = std::abs(h.modeKy((size_t)n));
    const cplx I(0.0, 1.0);
    // LO QUE YA HAY, POR CASILLA DEL ESPECTRO (f, θ) (17-11): al doblar el trozo, la energía de cada modo viejo queda en UNO de
    // cada 4 (con 4× la densidad que le toca) y los otros 3 a cero. Comparando modo a modo, los 3 vacíos se llenaban enteros: +75 %
    // del objetivo en cada doblez, y de 7 a 1670 m el estado acababa con ×1,6 de Hs (`OpenSeaStartup`; en la costa, columnas
    // llenadas con ×2,3 de energía). Por bloques de 2×2 solo se arreglaba un doblez. Ahora, en cada casilla de la rejilla del
    // mar de fondo (tamaño físico fijo, no depende de cuántas veces se dobló): se pone LO QUE FALTA (lo que llega − lo que ya
    // hay), repartido entre sus modos por debajo de su objetivo. En un mar vacío, todo, como antes.
    const size_t N2 = (size_t)n * n;
    std::vector<double> eA(N2, 0.0), eB(N2, 0.0), tA(N2, 0.0), tB(N2, 0.0);
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            if (i == n / 2 || j == n / 2 || (i == 0 && j == 0)) continue;
            const size_t c = (size_t)j * n + i;
            const double k = h.modeK(c), w = h.modeOmega(c);
            if (!(k > 0.0) || !(w > 0.0)) continue;
            const double f = w / (2.0 * kPi), thA = std::atan2(h.modeKy(c), h.modeKx(c));
            const double psiFac = w / (4.0 * kPi * k * k) * dkx * dky * 0.5;
            tA[c] = sampleE(g, E, f, thA) * psiFac; tB[c] = sampleE(g, E, f, thA + kPi) * psiFac;
            eA[c] = std::norm(0.5 * (eh[c] + I * (w / grav) * ph[c]));
            eB[c] = std::norm(0.5 * (eh[c] - I * (w / grav) * ph[c]));
        }
    // La casilla de cada componente (A va hacia +k, B hacia −k), y por casilla: lo que llega, lo que hay, y el objetivo de los
    // modos por debajo del suyo. Fracción de su objetivo que recibe cada uno de esos: (llega − hay) / objetivo de ellos.
    const int nb = g.bins();
    auto binOf = [&](size_t c, bool fwd) -> int {
        const double w = h.modeOmega(c);
        if (!(w > 0.0)) return -1;
        const double fi = std::log(w / (2.0 * kPi) / g.f0) / std::log(g.fr);
        if (fi < -0.5 || fi > g.nf - 0.5) return -1;
        double th = std::atan2(h.modeKy(c), h.modeKx(c)) + (fwd ? 0.0 : kPi);
        double dj = th / g.dtheta(); dj -= std::floor(dj / g.nd) * g.nd;
        return std::clamp((int)std::lround(fi), 0, g.nf - 1) * g.nd + ((int)std::lround(dj) % g.nd);
    };
    std::vector<double> bT(nb, 0.0), bE(nb, 0.0), bTc(nb, 0.0);
    for (size_t c = 0; c < N2; ++c)
        for (int s2 = 0; s2 < 2; ++s2) {
            const int b = binOf(c, s2 == 0);
            if (b < 0) continue;
            const double t = s2 == 0 ? tA[c] : tB[c], e = s2 == 0 ? eA[c] : eB[c];
            bT[b] += t; bE[b] += e; if (t > e) bTc[b] += t;
        }
    // ⚠️ Y EN TOTAL (19-11, como `swellRates`): un modo de una malla GRUESA (trozo pequeño) representa más espectro que una casilla;
    // al doblar, su energía queda en UNA casilla y las vecinas parecen vacías. Llenándolas casilla a casilla el estado acababa con
    // ×1,46 de lo que cabe al doblar de uno en uno (log por rehecho: tenía 1,11 m, cabe 1,02, tras llenar 1,41). Lo que se pone
    // en total no pasa de lo que FALTA en total; dentro de eso, el reparto sigue por casillas.
    double sumT = 0.0, sumE = 0.0, sumD = 0.0;
    for (int b = 0; b < nb; ++b) { sumT += bT[b]; sumE += bE[b]; sumD += std::max(0.0, bT[b] - bE[b]); }
    const double total = sumD > 0.0 ? std::clamp((sumT - sumE) / sumD, 0.0, 1.0) : 0.0;
    auto fillFrac = [&](size_t c, bool fwd) {
        const int b = binOf(c, fwd);
        return (b >= 0 && bTc[b] > 0.0) ? std::clamp((bT[b] - bE[b]) * total / bTc[b], 0.0, 1.0) : 0.0;
    };
    int put = 0;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            if (i == n / 2 || j == n / 2 || (i == 0 && j == 0)) continue;
            const size_t c = (size_t)j * n + i;
            const size_t mc = (size_t)((n - j) % n) * n + (size_t)((n - i) % n);
            if (mc < c) continue;                              // la pareja (c, −c) una vez: el campo es real
            const double w = h.modeOmega(c);
            if (!(w > 0.0) || !(h.modeK(c) > 0.0)) continue;
            cplx A = 0.5 * (eh[c] + I * (w / grav) * ph[c]), B = 0.5 * (eh[c] - I * (w / grav) * ph[c]);
            bool changed = false;
            auto phase = [&](uint64_t salt) { return 2.0 * kPi * (double)(mix(seed ^ (c * 2 + salt)) >> 11) * (1.0 / 9007199254740992.0); };
            const double TA = tA[c] * fillFrac(c, true), TB = tB[c] * fillFrac(c, false);
            if (TA > std::norm(A)) { A = std::polar(std::sqrt(TA), phase(0)); changed = true; ++put; }
            if (TB > std::norm(B)) { B = std::polar(std::sqrt(TB), phase(1)); changed = true; ++put; }
            if (!changed) continue;
            eh[c] = A + B;
            ph[c] = -I * (grav / w) * (A - B);
            eh[mc] = std::conj(eh[c]); ph[mc] = std::conj(ph[c]);
        }
    if (put) h.setSpectralState(eh, ph, h.time(), false);
    return put;
}

int seedQuietModes(HosOcean& h, double floorM, uint64_t seed) {
    const int n = h.n();
    std::vector<cplx> eh = h.etaHat(), ph = h.phiHat();
    const double grav = h.params().gravity;
    const cplx I(0.0, 1.0);
    int seeded = 0;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            if (i == n / 2 || j == n / 2 || (i == 0 && j == 0)) continue;
            const size_t c = (size_t)j * n + i;
            const int mi = (n - i) % n, mj = (n - j) % n;
            const size_t mc = (size_t)mj * n + mi;
            if (mc < c) continue;                              // la pareja (c, −c) una vez: el campo es real
            if (std::abs(eh[c]) >= floorM) continue;
            const double w = h.modeOmega(c);
            if (!(w > 0.0)) continue;
            const double phase = 2.0 * kPi * (double)(mix(seed ^ (uint64_t)c) >> 11) * (1.0 / 9007199254740992.0);
            // Una ola LIBRE hacia +k: η̂ = a·e^{iφ}, φ̂ = −i·(g/ω)·η̂ (A = η̂, B = 0); su pareja −k, el conjugado.
            const cplx e = std::polar(0.5 * floorM, phase);
            eh[c] = e; ph[c] = -I * (grav / w) * e;
            eh[mc] = std::conj(eh[c]); ph[mc] = std::conj(ph[c]);
            ++seeded;
        }
    h.setSpectralState(eh, ph, h.time(), false);
    return seeded;
}

} // namespace Haruka::Physics::Fluid
