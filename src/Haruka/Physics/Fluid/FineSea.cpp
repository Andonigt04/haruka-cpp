#include "Haruka/Physics/Fluid/FineSea.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Fluid {

namespace { constexpr double kPi = 3.141592653589793; }

void FineSea::init(const Params& p, const glm::dvec2& startPos) {
    m_p = p;
    m_p.axis = glm::length(p.axis) > 0.0 ? glm::normalize(p.axis) : glm::dvec2(1.0, 0.0);
    m_b = glm::dvec2(-m_p.axis.y, m_p.axis.x);
    m_sea.init(p.fine);
    m_kMax = p.frameKMax > 0.0 ? p.frameKMax : kPi / p.fine.length;
    m_pos = startPos;
    m_sea.setRide([this](double t) {
        // El marco del paso en curso, lineal en el tiempo entre su principio y su final.
        const double s = m_dt > 0.0 ? std::clamp((t - m_t0) / m_dt, 0.0, 1.0) : 0.0;
        HosOcean::Ride r;
        r.gEff = m_r0.gEff + s * (m_r1.gEff - m_r0.gEff);
        r.exx = m_r0.exx + s * (m_r1.exx - m_r0.exx);
        r.eyy = m_r0.eyy + s * (m_r1.eyy - m_r0.eyy);
        // RE-ANCLAJE (ver la cabecera): de vuelta a su tamaño, despacio.
        const double tau = std::max(m_p.reanchorS, 1e-6);
        r.exx -= std::log(m_sea.lengthX() / m_p.fine.length) / tau;
        r.eyy -= std::log(m_sea.lengthY() / m_p.fine.length) / tau;
        return r;
    });
}

HosOcean::Ride FineSea::toRide(const HosOcean::SurfaceFrame& f) const {
    // Del grueso a los ejes del trozo: E' = R·E·Rᵀ (sin la cizalla: el trozo no se tuerce).
    const glm::dvec2& a = m_p.axis;
    const glm::dvec2& b = m_b;
    HosOcean::Ride r;
    r.gEff = f.g + f.az;   // la g_eff de su padre (lupa sobre lupa) más lo que acelera su superficie
    r.exx = a.x * a.x * f.exx + 2.0 * a.x * a.y * f.exy + a.y * a.y * f.eyy;
    r.eyy = b.x * b.x * f.exx + 2.0 * b.x * b.y * f.exy + b.y * b.y * f.eyy;
    return r;
}

void FineSea::advance(double dt, const HosOcean::SurfaceFrame& f0, const HosOcean& coarseAfter) {
    if (!(dt > 0.0)) return;
    // El punto: predicho con la velocidad del principio, corregido con la media.
    const glm::dvec2 pPred = m_pos + dt * f0.u;
    const HosOcean::SurfaceFrame f1 = coarseAfter.frameAt(pPred.x, pPred.y, m_kMax);
    m_pos += 0.5 * dt * (f0.u + f1.u);
    m_r0 = toRide(f0); m_r1 = toRide(f1);
    m_t0 = m_sea.time(); m_dt = dt;
    m_sea.step(dt);
    clearFramed();
}

void FineSea::setFrameKMax(double k) {
    m_kMax = k;
    clearFramed();
}

void FineSea::clearFramed() {
    // Con el corte de siempre (π/L) no hay ninguno (el modo más largo es 2π/L): bit a bit como antes. Lo que la
    // dinámica del trozo empuja ahí se pierde (la cascada hacia lo largo del marco; ver `exchange` para la medida).
    const auto& eh = m_sea.etaHat();
    bool any = false;
    for (size_t c = 0; c < eh.size() && !any; ++c) { const double k = m_sea.modeK(c); any = k > 0.0 && k <= m_kMax; }
    if (!any) return;
    std::vector<std::complex<double>> e = eh, p = m_sea.phiHat();
    for (size_t c = 0; c < e.size(); ++c) { const double k = m_sea.modeK(c); if (k > 0.0 && k <= m_kMax) e[c] = p[c] = 0.0; }
    m_sea.setSpectralState(e, p, m_sea.time());
}

// ── F3: UN DUEÑO POR ESCALA ──────────────────────────────────────────────────────────────────────
FineSea::Band FineSea::copyBand(const HosOcean& coarse) const {
    // Desde donde acaba el marco (|k| > frameKMax: marco y copia reparten los k sin hueco ni solape; el modo más
    // largo del trozo queda dentro aunque se estire) hasta λ = `bandCells` celdas gruesas.
    Band b;
    b.kLo = m_kMax * (1.0 + 1e-9);
    b.kHi = 2.0 * kPi / (m_p.bandCells * coarse.length() / coarse.n()) * (1.0 + 1e-9);
    b.nr = kCopyBins;
    return b;
}
FineSea::Band FineSea::sourceBand(const HosOcean& coarse) const {
    Band b = copyBand(coarse);
    b.kLo = std::max(b.kLo, 2.0 * kPi / (m_p.sourceCells * coarse.length() / coarse.n()) * (1.0 - 1e-9));
    b.nr = kSourceBins;
    return b;
}

namespace {
// Recorre los modos de `sea` en [kLo, kHi]: k en los ejes del grueso, ω, el índice de la FFT y los intervalos de sus
// dos olas (A hacia +k, B hacia −k).
template <class F>
void forBandModes(const HosOcean& sea, const glm::dvec2& ax, const glm::dvec2& bx, double kLo, double kHi, int nr,
                  int nd, F&& fn) {
    if (!(kHi > kLo)) return;
    const int n = sea.n();
    const double dkx = 2.0 * kPi / sea.lengthX(), dky = 2.0 * kPi / sea.lengthY();
    const double g = sea.params().gravity, h = sea.params().depth, lr = std::log(kHi / kLo);
    auto dirBin = [nd](double t) { t -= std::floor(t); return (int)std::floor(t * nd + 0.5) % nd; };
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        if (i == n / 2 || j == n / 2) continue;
        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
        const glm::dvec2 k = dkx * ii * ax + dky * jj * bx;
        const double kk = glm::length(k);
        if (!(kk >= kLo && kk <= kHi)) continue;
        const int r = std::clamp((int)(nr * std::log(kk / kLo) / lr), 0, nr - 1);
        const double w = std::sqrt(g * (h > 0.0 ? kk * std::tanh(kk * h) : kk));
        const double th = std::atan2(k.y, k.x) / (2.0 * kPi);
        fn((size_t)j * n + i, w, r * nd + dirBin(th), r * nd + dirBin(th + 0.5));
    }
}
const glm::dvec2 kX(1.0, 0.0), kY(0.0, 1.0);
} // namespace

void FineSea::binEnergy(const HosOcean& sea, const glm::dvec2& ax, const glm::dvec2& bx, const Band& b,
                        std::vector<double>& e) const {
    e.assign((size_t)b.nr * kDirBins, 0.0);
    const double g = sea.params().gravity;
    const auto& eh = sea.etaHat();
    const auto& ph = sea.phiHat();
    const std::complex<double> I(0.0, 1.0);
    forBandModes(sea, ax, bx, b.kLo, b.kHi, b.nr, kDirBins, [&](size_t c, double w, int ba, int bb) {
        const auto A = 0.5 * (eh[c] + I * (w / g) * ph[c]), B = 0.5 * (eh[c] - I * (w / g) * ph[c]);
        e[ba] += g * std::norm(A); e[bb] += g * std::norm(B);   // ½g|η̂|² + ½Kt|φ̂|² = g(|A|² + |B|²)
    });
}

void FineSea::scaleBins(HosOcean& sea, const glm::dvec2& ax, const glm::dvec2& bx, const Band& b,
                        const std::vector<double>& f) const {
    // Cada ola por su factor; η̂ = A + B, φ̂ = −i·g/ω·(A − B). El modo −k recibe A(−k) = conj(B(k)) con el factor
    // del mismo intervalo que B(k): el campo sigue real.
    const double g = sea.params().gravity;
    std::vector<std::complex<double>> eh = sea.etaHat(), ph = sea.phiHat();
    const std::complex<double> I(0.0, 1.0);
    forBandModes(sea, ax, bx, b.kLo, b.kHi, b.nr, kDirBins, [&](size_t c, double w, int ba, int bb) {
        if (f[ba] == 1.0 && f[bb] == 1.0) return;   // lo que no cambia, bit a bit
        const auto A = 0.5 * (eh[c] + I * (w / g) * ph[c]) * f[ba], B = 0.5 * (eh[c] - I * (w / g) * ph[c]) * f[bb];
        eh[c] = A + B; ph[c] = -I * (g / w) * (A - B);
    });
    sea.setSpectralState(eh, ph, sea.time());
}

FineSea::BandStats FineSea::band(const HosOcean& coarse) const {
    const Band b = copyBand(coarse);
    std::vector<double> ef, ec;
    binEnergy(m_sea, m_p.axis, m_b, b, ef);
    binEnergy(coarse, kX, kY, b, ec);
    BandStats s = m_last;
    s.fine = s.coarse = 0.0; s.bins = 0;
    for (size_t i = 0; i < ef.size(); ++i) { s.fine += ef[i]; s.coarse += ec[i]; s.bins += ef[i] > 1e-30 && ec[i] > 1e-30; }
    s.fineBins = std::move(ef); s.coarseBins = std::move(ec);
    return s;
}

void FineSea::exchange(HosOcean& coarse, double dt) {
    if (!(m_p.exchangeS > 0.0) || !(dt > 0.0)) return;
    const Band cb = copyBand(coarse), sb = sourceBand(coarse);
    const double g = m_p.fine.gravity;
    const std::complex<double> I(0.0, 1.0);
    const double wAvg = 1.0 - std::exp(-dt / std::max(m_p.rateAvgS, 1e-9));
    std::vector<double> rate, rateC;
    // 1. LAS FUENTES DEL TROZO en la banda de fuentes, ola a ola: dE/dt = 2g·Re(A*·dA), por intervalo, promediadas.
    if (m_p.sendRates) {
        coarse.setForeignBand(sb.kLo, sb.kHi);
        const size_t nb = (size_t)sb.nr * kDirBins;
        if (m_srcNum.size() != nb) { m_srcNum.assign(nb, 0.0); m_srcDen.assign(nb, 0.0); }
        std::vector<std::complex<double>> de, dp;
        m_sea.sourceTendency(de, dp);
        std::vector<double> num(nb, 0.0), den(nb, 0.0);
        {
            const auto& eh = m_sea.etaHat();
            const auto& ph = m_sea.phiHat();
            forBandModes(m_sea, m_p.axis, m_b, sb.kLo, sb.kHi, sb.nr, kDirBins, [&](size_t c, double w, int ba, int bb) {
                const auto A = 0.5 * (eh[c] + I * (w / g) * ph[c]), B = 0.5 * (eh[c] - I * (w / g) * ph[c]);
                const auto dA = 0.5 * (de[c] + I * (w / g) * dp[c]), dB = 0.5 * (de[c] - I * (w / g) * dp[c]);
                num[ba] += 2.0 * g * (std::conj(A) * dA).real(); den[ba] += g * std::norm(A);
                num[bb] += 2.0 * g * (std::conj(B) * dB).real(); den[bb] += g * std::norm(B);
            });
        }
        rate.assign(nb, 0.0);
        m_last.sourceBins = 0; m_last.meanRate = 0.0;
        double eSum = 0.0;
        for (size_t i = 0; i < nb; ++i) {
            m_srcNum[i] += wAvg * (num[i] - m_srcNum[i]);
            m_srcDen[i] += wAvg * (den[i] - m_srcDen[i]);
            if (m_srcDen[i] > 1e-30) {
                rate[i] = m_srcNum[i] / m_srcDen[i];
                ++m_last.sourceBins; m_last.meanRate += m_srcNum[i]; eSum += m_srcDen[i];
            }
        }
        if (eSum > 0.0) m_last.meanRate /= eSum;
        m_last.sourcePower = 0.0;
        for (double v : m_srcNum) m_last.sourcePower += v;
    }
    // 1b. LA CASCADA DESDE LO CORTO, en la copia: lo no lineal del estado entero menos lo del estado sin lo más corto
    // que la copia (|k| > cb.kHi), ola a ola sobre las olas del estado entero.
    const size_t nc = (size_t)cb.nr * kDirBins;
    if (m_casNum.size() != nc) { m_casNum.assign(nc, 0.0); m_casDen.assign(nc, 0.0); }
    rateC.assign(nc, 0.0);
    if (m_p.measureCascade || m_p.cascade) {
        const auto& eh = m_sea.etaHat();
        const auto& ph = m_sea.phiHat();
        std::vector<std::complex<double>> ehL = eh, phL = ph, d1e, d1p, d2e, d2p;
        for (size_t c = 0; c < ehL.size(); ++c) if (m_sea.modeK(c) > cb.kHi) ehL[c] = phL[c] = 0.0;
        m_sea.nonlinearTendency(eh, ph, d1e, d1p);
        m_sea.nonlinearTendency(ehL, phL, d2e, d2p);
        std::vector<double> cn(nc, 0.0), cd(nc, 0.0);
        forBandModes(m_sea, m_p.axis, m_b, cb.kLo, cb.kHi, cb.nr, kDirBins, [&](size_t c, double w, int ba, int bb) {
            const auto A = 0.5 * (eh[c] + I * (w / g) * ph[c]), B = 0.5 * (eh[c] - I * (w / g) * ph[c]);
            const auto ddE = d1e[c] - d2e[c], ddP = d1p[c] - d2p[c];
            const auto dA = 0.5 * (ddE + I * (w / g) * ddP), dB = 0.5 * (ddE - I * (w / g) * ddP);
            cn[ba] += 2.0 * g * (std::conj(A) * dA).real(); cd[ba] += g * std::norm(A);
            cn[bb] += 2.0 * g * (std::conj(B) * dB).real(); cd[bb] += g * std::norm(B);
        });
        m_last.cascadePower = 0.0; m_last.cascadeRate = 0.0;
        double cE = 0.0;
        for (size_t i = 0; i < nc; ++i) {
            m_casNum[i] += wAvg * (cn[i] - m_casNum[i]);
            m_casDen[i] += wAvg * (cd[i] - m_casDen[i]);
            m_last.cascadePower += m_casNum[i];
            if (m_casDen[i] > 1e-30) { rateC[i] = m_casNum[i] / m_casDen[i]; cE += m_casDen[i]; }
        }
        if (cE > 0.0) m_last.cascadeRate = m_last.cascadePower / cE;
    }
    // 2. AL GRUESO, por modo (lo usa en su próximo paso): las fuentes en su banda; la cascada, si va, en toda la copia.
    if (m_p.sendRates) {
        std::vector<double> rA(coarse.etaHat().size(), 0.0), rB(rA.size(), 0.0);
        forBandModes(coarse, kX, kY, sb.kLo, sb.kHi, sb.nr, kDirBins, [&](size_t c, double, int ba, int bb) {
            rA[c] = rate[ba]; rB[c] = rate[bb];
        });
        if (m_p.cascade)
            forBandModes(coarse, kX, kY, cb.kLo, cb.kHi, cb.nr, kDirBins, [&](size_t c, double, int ba, int bb) {
                rA[c] += rateC[ba]; rB[c] += rateC[bb];
            });
        coarse.setBandRates(std::move(rA), std::move(rB));
    }
    // 3. LA COPIA DEL TROZO SIGUE AL GRUESO: energía de cada intervalo hacia la suya con τ (el grueso no se toca).
    std::vector<double> ef, ec;
    binEnergy(m_sea, m_p.axis, m_b, cb, ef);
    binEnergy(coarse, kX, kY, cb, ec);
    const double frac = 1.0 - std::exp(-dt / m_p.exchangeS);
    std::vector<double> ff(ef.size(), 1.0);
    m_last.fine = m_last.coarse = 0.0; m_last.bins = 0;
    for (size_t i = 0; i < ef.size(); ++i) {
        m_last.fine += ef[i]; m_last.coarse += ec[i];
        if (!(ef[i] > 1e-30) || !(ec[i] > 1e-30)) continue;   // sin fases que conservar: espera
        ff[i] = std::sqrt((ef[i] + frac * (ec[i] - ef[i])) / ef[i]);
        ++m_last.bins;
    }
    if (m_last.bins > 0) scaleBins(m_sea, m_p.axis, m_b, cb, ff);
}

double FineSea::meanSquareSlope() const {
    const int n = m_sea.n();
    const double dkx = 2.0 * kPi / m_sea.lengthX(), dky = 2.0 * kPi / m_sea.lengthY();
    double s = 0.0;
    const auto& eh = m_sea.etaHat();
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
        const double kx = dkx * ii, ky = dky * jj;
        s += (kx * kx + ky * ky) * std::norm(eh[(size_t)j * n + i]);
    }
    return s;
}

void FineSea::seedChaos(uint64_t seed, double khMaxHs) {
    // Directo en Fourier: la onda a·cos(k·x + θ) es η̂(k) = ½a·e^{iθ}, η̂(−k) su conjugado (FFT ÷n²).
    const int n = m_sea.n();
    const double dkx = 2.0 * kPi / m_sea.lengthX(), dky = 2.0 * kPi / m_sea.lengthY(), kw = m_sea.windKMax();
    uint64_t h = seed * 0xD6E8FEB86659FD93ull + 1;
    auto rnd = [&h]() { h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 27; h *= 0x94D049BB133111EBull; h ^= h >> 31;
                        return (double)(h >> 11) / 9007199254740992.0; };
    std::vector<std::complex<double>> eh((size_t)n * n, 0.0), ph((size_t)n * n, 0.0);
    std::vector<size_t> modes;
    for (int jj = 0; jj < n / 2; ++jj) for (int ii = -n / 2 + 1; ii < n / 2; ++ii) {
        if (jj == 0 && ii <= 0) continue;   // medio plano: cada onda real una vez
        const double kx = dkx * ii, ky = dky * jj;
        if (kx * kx + ky * ky > kw * kw) continue;
        const size_t c = (size_t)jj * n + (size_t)((ii + n) % n);
        eh[c] = std::polar(1.0, 2.0 * kPi * rnd());
        eh[(size_t)((n - jj) % n) * n + (size_t)((n - ii) % n)] = std::conj(eh[c]);
        modes.push_back(c);
    }
    if (modes.empty()) return;
    // Hs = 4σ, σ² = Σ a²/2 → a = Hs / (4·√(M/2)), con Hs = khMaxHs / k_máx (k_máx = π·N/L)
    const double hs0 = khMaxHs / (kPi * n / m_sea.lengthX()), a = hs0 / (4.0 * std::sqrt(0.5 * (double)modes.size()));
    for (auto& v : eh) v *= 0.5 * a;
    m_sea.setSpectralState(eh, ph, m_sea.time());
}

} // namespace Haruka::Physics::Fluid
