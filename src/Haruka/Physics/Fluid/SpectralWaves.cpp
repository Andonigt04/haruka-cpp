#include "Haruka/Physics/Fluid/SpectralWaves.h"

#include <algorithm>
#include <cmath>

#include "Haruka/Physics/Fluid/AirOnWater.h"

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

double SpectralGrid::freq(int i) const { return f0 * std::pow(fr, i); }
double SpectralGrid::dfreq(int i) const { return freq(i) * (std::sqrt(fr) - 1.0 / std::sqrt(fr)); }
double SpectralGrid::groupSpeed(int i) const { return g / (4.0 * kPi * freq(i)); }

SpectralWaves::SpectralWaves(const SpectralGrid& g) : SpectralWaves(g, Params{}) {}
SpectralWaves::SpectralWaves(const SpectralGrid& g, const Params& p) : m_g(g), m_p(p) {
    m_logFr = std::log(m_g.fr);
    m_p.plant = AirOnWater::kPlant;   // UNA ley del viento sobre el agua: la del HOS
    m_satW.assign(m_g.nd, 0.0f);
    for (int d = 0; d < m_g.nd; ++d) {
        double a = d * m_g.dtheta();
        if (a > kPi) a -= 2.0 * kPi;
        m_satW[d] = std::abs(a) <= m_p.satHalfAngle + 1e-9 ? (float)(std::cos(a) * std::cos(a)) : 0.0f;
    }
    buildDia();
}

void SpectralWaves::buildDia() {
    const int nf = m_g.nf, nd = m_g.nd;
    const double lam = m_p.dia_lambda, g4 = std::pow(m_g.g, -4.0);
    const double dfp = std::log(1.0 + lam) / m_logFr, dfm = std::log(1.0 - lam) / m_logFr;
    auto tap = [&](double fi) {
        DiaTap t;
        if (fi < 0.0) return t;              // por debajo de la malla: no hay energía, no se reparte
        t.in = true;
        t.spread = fi <= nf - 1;
        if (fi > nf - 1) { t.tail = (float)std::pow(m_g.fr, -5.0 * (fi - (nf - 1))); fi = nf - 1; }
        t.i0 = std::min((int)fi, nf - 2);
        t.ti = (float)(fi - t.i0);
        return t;
    };
    m_tapP.resize(nf); m_tapM.resize(nf); m_diaFac.resize(nf);
    for (int i = 0; i < nf; ++i) {
        m_tapP[i] = tap(i + dfp); m_tapM[i] = tap(i + dfm);
        m_diaFac[i] = m_p.dia_C * g4 * std::pow(m_g.freq(i), 11.0);
    }
    const double a3 = 11.48 * kPi / 180.0 / m_g.dtheta(), a4 = 33.56 * kPi / 180.0 / m_g.dtheta();
    for (int k = 0; k < 2; ++k) {
        const double m = k == 0 ? -1.0 : 1.0;
        const double sp = m * a3, sm = -m * a4;
        m_dirP[k] = (int)std::floor(sp); m_tjP[k] = (float)(sp - std::floor(sp));
        m_dirM[k] = (int)std::floor(sm); m_tjM[k] = (float)(sm - std::floor(sm));
    }
    (void)nd;
}

double SpectralWaves::interpE(const float* E, double fi, double dj) const {
    const int nf = m_g.nf, nd = m_g.nd;
    if (fi < 0.0) return 0.0;
    // Por encima de la frecuencia más alta, la cola f^−5 (el equilibrio de Phillips) desde la última.
    double tail = 1.0;
    if (fi > nf - 1) { tail = std::pow(m_g.fr, -5.0 * (fi - (nf - 1))); fi = nf - 1; }
    const int i0 = std::min((int)fi, nf - 2);
    const double ti = fi - i0;
    double dd = std::fmod(dj, (double)nd); if (dd < 0.0) dd += nd;
    const int j0 = (int)dd % nd, j1 = (j0 + 1) % nd;
    const double tj = dd - std::floor(dd);
    auto at = [&](int i, int j) { return (double)E[(size_t)i * nd + j]; };
    const double a = at(i0, j0) * (1 - tj) + at(i0, j1) * tj, b = at(i0 + 1, j0) * (1 - tj) + at(i0 + 1, j1) * tj;
    return tail * (a * (1 - ti) + b * ti);
}

void SpectralWaves::spread(float* S, double fi, double dj, double v) const {
    const int nf = m_g.nf, nd = m_g.nd;
    if (fi < 0.0 || fi > nf - 1) return;   // fuera de la malla: se va a la cola (sumidero de las cortas)
    const int i0 = std::min((int)fi, nf - 2);
    const double ti = fi - i0;
    double dd = std::fmod(dj, (double)nd); if (dd < 0.0) dd += nd;
    const int j0 = (int)dd % nd, j1 = (j0 + 1) % nd;
    const double tj = dd - std::floor(dd);
    S[(size_t)i0 * nd + j0] += (float)(v * (1 - ti) * (1 - tj));
    S[(size_t)i0 * nd + j1] += (float)(v * (1 - ti) * tj);
    S[(size_t)(i0 + 1) * nd + j0] += (float)(v * ti * (1 - tj));
    S[(size_t)(i0 + 1) * nd + j1] += (float)(v * ti * tj);
}

void SpectralWaves::dia(const float* E, float* S, float* D) const {
    // DIA (Hasselmann et al. 1985): el cuadruplete k1 = k2 = k, k3 a ω(1+λ) y θ + 11,48°, k4 a ω(1−λ) y θ − 33,56°,
    // y su imagen especular. Con frecuencias en progresión geométrica (ancho ∝ f) la energía queda: −2δ en el de
    // referencia, +δ en cada uno de los otros dos. Las posiciones, de las tablas (`buildDia`).
    const int nf = m_g.nf, nd = m_g.nd;
    const double lam = m_p.dia_lambda;
    const double cp = 1.0 / std::pow(1.0 + lam, 4.0), cm = 1.0 / std::pow(1.0 - lam, 4.0), cpm = 1.0 / std::pow(1.0 - lam * lam, 4.0);
    auto get = [&](const DiaTap& t, int j0, float tj) -> double {
        if (!t.in) return 0.0;
        const int j1 = (j0 + 1) % nd;
        const float* r0 = E + (size_t)t.i0 * nd; const float* r1 = r0 + nd;
        const double a = r0[j0] * (1.0f - tj) + r0[j1] * tj, b = r1[j0] * (1.0f - tj) + r1[j1] * tj;
        return t.tail * (a * (1.0f - t.ti) + b * t.ti);
    };
    auto put = [&](const DiaTap& t, int j0, float tj, double v) {
        if (!t.spread) return;
        const int j1 = (j0 + 1) % nd;
        float* r0 = S + (size_t)t.i0 * nd; float* r1 = r0 + nd;
        r0[j0] += (float)(v * (1.0f - t.ti) * (1.0f - tj)); r0[j1] += (float)(v * (1.0f - t.ti) * tj);
        r1[j0] += (float)(v * t.ti * (1.0f - tj));          r1[j1] += (float)(v * t.ti * tj);
    };
    for (int i = 0; i < nf; ++i) {
        const double fac = m_diaFac[i];
        const DiaTap& TP = m_tapP[i]; const DiaTap& TM = m_tapM[i];
        for (int j = 0; j < nd; ++j) {
            const double e0 = E[(size_t)i * nd + j];
            if (e0 <= 0.0) continue;
            for (int k = 0; k < 2; ++k) {
                const int jp = ((j + m_dirP[k]) % nd + nd) % nd, jm = ((j + m_dirM[k]) % nd + nd) % nd;
                const double ep = get(TP, jp, m_tjP[k]), em = get(TM, jm, m_tjM[k]);
                const double d = fac * (e0 * e0 * (ep * cp + em * cm) - 2.0 * e0 * ep * em * cpm);
                S[(size_t)i * nd + j] -= (float)(2.0 * d);
                put(TP, jp, m_tjP[k], d);
                put(TM, jm, m_tjM[k], d);
                if (D) D[(size_t)i * nd + j] += (float)(-2.0 * fac * (2.0 * e0 * (ep * cp + em * cm) - 2.0 * ep * em * cpm));
            }
        }
    }
}

void SpectralWaves::rates(const float* E, double U10, double windDir, float* Sin, float* Snl, float* Sds) const {
    linearRates(E, U10, windDir, Sin, Sds);
    std::fill(Snl, Snl + m_g.bins(), 0.0f);
    if (m_p.nonlinear) dia(E, Snl, nullptr);
}

void SpectralWaves::linearRates(const float* E, double U10, double windDir, float* Sin, float* Sds) const {
    const int nf = m_g.nf, nd = m_g.nd, nb = nf * nd;
    const double g = m_g.g, ustar = std::sqrt(AirOnWater::dragCd(U10)) * U10;
    std::fill(Sin, Sin + nb, 0.0f); std::fill(Sds, Sds + nb, 0.0f);
    for (int i = 0; i < nf; ++i) {
        const double f = m_g.freq(i), w = 2.0 * kPi * f, c = g / w, k = w * w / g;
        // Saturación ST4 de cada dirección: B = k³·F(k)·∫cos² en ±80°, con F(k) = E(f)·df/dk = E·g/(4πω).
        for (int j = 0; j < nd; ++j) {
            double s = 0.0;
            for (int e = 0; e < nd; ++e) s += m_satW[(size_t)((j - e + nd) % nd)] * E[(size_t)i * nd + e];
            const double B = k * k * k * (g / (4.0 * kPi * w)) * s * m_g.dtheta();
            const double x = std::max(B - m_p.satBr, 0.0) / m_p.satBr;
            const double Gds = m_p.breaking ? m_p.satC * w * x * x : 0.0;
            const double e0 = E[(size_t)i * nd + j];
            Sds[(size_t)i * nd + j] = (float)(-Gds * e0);
            if (m_p.wind && U10 > 0.0) {
                const double cd = std::cos(m_g.theta(j) - windDir);
                double gam = 0.0;
                if (cd > 0.0 && c < U10 * cd) gam = m_p.plant * (ustar / c) * (ustar / c) * w * cd;
                else if (cd < 0.0)            gam = m_p.plant * (ustar / c) * (ustar / c) * w * cd;   // freno
                // Semilla de Phillips (resonancia con la turbulencia del aire; Cavaleri y Malanotte-Rizzoli 1981):
                // lo que hace crecer un mar desde la calma. Filtrada por debajo del pico de un mar formado.
                const double fpm = 0.13 * g / (28.0 * std::max(ustar, 1e-3));   // pico de un mar formado (Hz), U10 ≈ 28·u*
                const double seed = cd > 0.0 ? 1.5e-3 / (2.0 * kPi * g * g) * std::pow(ustar * cd, 4.0)
                                             * std::exp(-std::pow(f / fpm, -4.0)) : 0.0;
                Sin[(size_t)i * nd + j] = (float)(gam * e0 + seed);
            }
        }
    }
}

void SpectralWaves::sources(float* E, double U10, double windDir, double dt) const {
    const int nf = m_g.nf, nd = m_g.nd, nb = nf * nd;
    const double g = m_g.g, ustar = std::sqrt(AirOnWater::dragCd(U10)) * U10;
    // Mar vacío y sin viento: nada que hacer (casi todo el océano lejos de las borrascas, al empezar).
    if (U10 < 0.2) {
        bool any = false;
        for (int b = 0; b < nb && !any; ++b) any = E[b] > 0.0f;
        if (!any) return;
    }
    const int n = std::max(1, (int)std::ceil(dt / 900.0));
    const double h = dt / n;
    thread_local std::vector<float> Sin, Snl, Sds, Dnl;
    Sin.resize(nb); Snl.resize(nb); Sds.resize(nb); Dnl.resize(nb);
    for (int s = 0; s < n; ++s) {
        linearRates(E, U10, windDir, Sin.data(), Sds.data());
        std::fill(Snl.begin(), Snl.end(), 0.0f);
        std::fill(Dnl.begin(), Dnl.end(), 0.0f);
        if (m_p.nonlinear) dia(E, Snl.data(), Dnl.data());   // el DIA, una vez y con su derivada
        const double fmax = m_g.freq(nf - 1), us = std::max(ustar, g * 7.0e-4 / fmax);
        for (int i = 0; i < nf; ++i) {
            const double f = m_g.freq(i);
            // LIMITADOR de Hersbach y Janssen (1999): ningún intervalo cambia más de esto en un paso (el implícito
            // con pasos de minutos, como WAM).
            const double lim = 3.0e-7 * g * us * std::pow(f, -4.0) * fmax * h;
            for (int j = 0; j < nd; ++j) {
                const size_t b = (size_t)i * nd + j;
                const double e0 = E[b];
                const double Dlin = e0 > 1e-30 ? (Sin[b] + Sds[b]) / e0 : 0.0;   // tasas lineales en E
                const double D = std::min(Dlin + Dnl[b], 0.0);
                const double S = (double)Sin[b] + Snl[b] + Sds[b];
                double dE = h * S / (1.0 - h * D);
                dE = std::clamp(dE, -lim, lim);
                E[b] = (float)std::max(e0 + dE, 0.0);
            }
        }
    }
}

SpectralStats SpectralWaves::stats(const float* E) const {
    SpectralStats st;
    double best = -1.0, sx = 0.0, sy = 0.0;
    for (int i = 0; i < m_g.nf; ++i) {
        double ef = 0.0;
        for (int j = 0; j < m_g.nd; ++j) {
            const double e = E[(size_t)i * m_g.nd + j] * m_g.dfreq(i) * m_g.dtheta();
            ef += e; sx += e * std::cos(m_g.theta(j)); sy += e * std::sin(m_g.theta(j));
        }
        st.energy += ef;
        if (ef / m_g.dfreq(i) > best) { best = ef / m_g.dfreq(i); st.fp = m_g.freq(i); }
    }
    st.Hs = 4.0 * std::sqrt(std::max(st.energy, 0.0));
    st.meanDir = std::atan2(sy, sx);
    return st;
}

} // namespace Haruka::Physics::Fluid
