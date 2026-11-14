#include "Haruka/Physics/Fluid/SpectralOcean.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
const glm::dvec3 kNorth(0.0, 1.0, 0.0);

/// Valor en la cara, TVD: aguas arriba + ½(1 − Courant)·ψ(r)·(delante − arriba), ψ de van Leer, r = pendiente de detrás
/// entre la de delante. Con ψ = 0 es el primer orden; en un extremo (r ≤ 0) también: no crea máximos nuevos.
inline double tvdFace(double up, double dn, double uu, double courant) {
    const double d = dn - up;
    if (std::abs(d) < 1e-30) return up;
    const double r = (up - uu) / d;
    const double psi = (r + std::abs(r)) / (1.0 + std::abs(r));
    return up + 0.5 * (1.0 - std::min(courant, 1.0)) * psi * d;
}
}

void SpectralOcean::latLon(const glm::dvec3& d, double& lat, double& lon) {
    const glm::dvec3 n = glm::normalize(d);
    lat = std::asin(glm::clamp(n.y, -1.0, 1.0));
    lon = std::atan2(-n.z, n.x);
}
glm::dvec3 SpectralOcean::dirOf(double lat, double lon) {
    return { std::cos(lat) * std::cos(lon), std::sin(lat), -std::cos(lat) * std::sin(lon) };
}

void SpectralOcean::init(const Config& c, const OceanFn& isOcean) {
    m_cfg = c;
    m_waves = SpectralWaves(c.grid);
    m_nlon = std::max(4, (int)std::lround(360.0 / c.cellDeg));
    m_nlat = std::max(2, (int)std::lround(2.0 * c.maxLatDeg / c.cellDeg));
    m_E.assign((size_t)m_nlon * m_nlat * c.grid.bins(), 0.0f);
    m_ocean.assign((size_t)m_nlon * m_nlat, 1);
    if (isOcean)
        for (int b = 0; b < m_nlat; ++b)
            for (int a = 0; a < m_nlon; ++a) m_ocean[(size_t)b * m_nlon + a] = isOcean(cellDir(a, b)) ? 1 : 0;
    m_time = 0.0;
}

glm::dvec3 SpectralOcean::cellDir(int a, int b) const {
    const double dl = 2.0 * kPi / m_nlon, dp = 2.0 * m_cfg.maxLatDeg * kDeg / m_nlat;
    return dirOf(-m_cfg.maxLatDeg * kDeg + (b + 0.5) * dp, -kPi + (a + 0.5) * dl);
}

bool SpectralOcean::cellOf(const glm::dvec3& dir, int& a, int& b) const {
    double lat, lon;
    latLon(dir, lat, lon);
    const double dl = 2.0 * kPi / m_nlon, dp = 2.0 * m_cfg.maxLatDeg * kDeg / m_nlat;
    b = (int)std::floor((lat + m_cfg.maxLatDeg * kDeg) / dp);
    a = (int)std::floor((lon + kPi) / dl);
    a = ((a % m_nlon) + m_nlon) % m_nlon;
    return b >= 0 && b < m_nlat;
}

void SpectralOcean::propagate(double dt) {
    const SpectralGrid& G = m_cfg.grid;
    const int nf = G.nf, nd = G.nd, nb = G.bins(), NL = m_nlon, NP = m_nlat;
    const double R = m_cfg.radius, dl = 2.0 * kPi / NL, dp = 2.0 * m_cfg.maxLatDeg * kDeg / NP, dth = G.dtheta();
    std::vector<double> lat(NP), cosc(NP), cosf(NP + 1), tanc(NP);
    for (int b = 0; b < NP; ++b) {
        lat[b] = -m_cfg.maxLatDeg * kDeg + (b + 0.5) * dp;
        cosc[b] = std::cos(lat[b]); tanc[b] = std::tan(lat[b]);
    }
    for (int b = 0; b <= NP; ++b) cosf[b] = std::cos(-m_cfg.maxLatDeg * kDeg + b * dp);
    const double cosMin = std::cos(m_cfg.maxLatDeg * kDeg), tanMax = std::tan(m_cfg.maxLatDeg * kDeg);

    auto oneFreq = [&](size_t fi) {
        const int i = (int)fi;
        const double cg = G.groupSpeed(i);
        // CFL con el peor sitio (la fila más alta): λ, φ y el giro θ.
        const double rate = cg / R * (1.0 / (cosMin * dl) + 1.0 / dp + tanMax / dth);
        const int ns = std::max(1, (int)std::ceil(dt * rate / 0.9));
        const double h = dt / ns;
        std::vector<float> old((size_t)NL * NP), flx((size_t)NL * NP);
        std::vector<float> col(nd), nw(nd);
        for (int s = 0; s < ns; ++s) {
            for (int j = 0; j < nd; ++j) {
                const double th = G.theta(j), cl = cg * std::cos(th), cp = cg * std::sin(th);
                for (int b = 0; b < NP; ++b)
                    for (int a = 0; a < NL; ++a) old[(size_t)b * NL + a] = m_E[((size_t)b * NL + a) * nb + (size_t)i * nd + j];
                // λ (periódica): u = c_λ/(R cos φ) rad/s. TVD de segundo orden (Lax-Wendroff limitado con van Leer):
                // el primer orden ensanchaba el paquete ~1000 km en 4 días con celdas de 3° y su frente llegaba
                // DÍAS antes (medido en `spectral_ocean_swell_dispersion`).
                for (int b = 0; b < NP; ++b) {
                    const double u = cl / (R * cosc[b]), cr = std::abs(u) * h / dl;
                    const float* row = &old[(size_t)b * NL];
                    for (int a = 0; a < NL; ++a) {
                        const int an = (a + 1) % NL, ap = (a + NL - 1) % NL, ann = (a + 2) % NL;
                        // aguas arriba (up), la de detrás (uu) y la de delante (dn) de la cara a+½
                        const double up = u >= 0.0 ? row[a] : row[an], dn = u >= 0.0 ? row[an] : row[a];
                        const double uu = u >= 0.0 ? row[ap] : row[ann];
                        flx[(size_t)b * NL + a] = (float)(u * tvdFace(up, dn, uu, cr));   // cara a+½
                    }
                    for (int a = 0; a < NL; ++a) {
                        const int ap = (a + NL - 1) % NL;
                        old[(size_t)b * NL + a] -= (float)(h / dl * (flx[(size_t)b * NL + a] - flx[(size_t)b * NL + ap]));
                    }
                }
                // φ (paredes en ±maxLat): v = c_φ/R, con la métrica cos φ en las caras.
                const double v = cp / R, crp = std::abs(v) * h / dp;
                for (int b = 0; b + 1 < NP; ++b)
                    for (int a = 0; a < NL; ++a) {
                        const double up = v >= 0.0 ? old[(size_t)b * NL + a] : old[(size_t)(b + 1) * NL + a];
                        const double dn = v >= 0.0 ? old[(size_t)(b + 1) * NL + a] : old[(size_t)b * NL + a];
                        const int bu = v >= 0.0 ? b - 1 : b + 2;   // la de detrás; en la pared, primer orden
                        const double uu = (bu >= 0 && bu < NP) ? old[(size_t)bu * NL + a] : up;
                        flx[(size_t)b * NL + a] = (float)(v * tvdFace(up, dn, uu, crp) * cosf[b + 1]);   // cara b+½
                    }
                for (int b = 0; b < NP; ++b)
                    for (int a = 0; a < NL; ++a) {
                        const double fu = b + 1 < NP ? flx[(size_t)b * NL + a] : 0.0;
                        const double fd = b > 0 ? flx[(size_t)(b - 1) * NL + a] : 0.0;
                        const float e = old[(size_t)b * NL + a] - (float)(h / (dp * cosc[b]) * (fu - fd));
                        // La TIERRA absorbe lo que le llega.
                        m_E[((size_t)b * NL + a) * nb + (size_t)i * nd + j] = m_ocean[(size_t)b * NL + a] ? std::max(e, 0.0f) : 0.0f;
                    }
            }
            // θ: el giro del círculo máximo, θ̇ = −c_g cos θ tan φ / R (en las caras entre direcciones).
            for (int b = 0; b < NP; ++b) {
                const double k = -cg * tanc[b] / R;
                for (int a = 0; a < NL; ++a) {
                    if (!m_ocean[(size_t)b * NL + a]) continue;
                    float* e = &m_E[((size_t)b * NL + a) * nb + (size_t)i * nd];
                    for (int j = 0; j < nd; ++j) col[j] = e[j];
                    for (int j = 0; j < nd; ++j) {
                        const int jn = (j + 1) % nd;
                        const double w = k * std::cos(G.theta(j) + 0.5 * dth);
                        nw[j] = (float)(w * (w >= 0.0 ? col[j] : col[jn]));   // cara j+½
                    }
                    for (int j = 0; j < nd; ++j) e[j] = std::max(0.0f, col[j] - (float)(h / dth * (nw[j] - nw[(j + nd - 1) % nd])));
                }
            }
        }
    };
    if (m_parallel) m_parallel((size_t)nf, oneFreq);
    else for (int i = 0; i < nf; ++i) oneFreq((size_t)i);
}

void SpectralOcean::sources(double dt, const WindFn& wind) {
    const int NL = m_nlon, NP = m_nlat, nb = m_cfg.grid.bins();
    std::vector<glm::dvec3> dirs((size_t)NL * NP), w((size_t)NL * NP, glm::dvec3(0.0));
    for (int b = 0; b < NP; ++b) for (int a = 0; a < NL; ++a) dirs[(size_t)b * NL + a] = cellDir(a, b);
    if (wind) wind(dirs.data(), (int)dirs.size(), w.data());
    auto one = [&](size_t c) {
        if (!m_ocean[c]) return;
        const glm::dvec3 d = dirs[c];
        glm::dvec3 east = glm::cross(kNorth, d);
        const double el = glm::length(east);
        east = el > 1e-9 ? east / el : glm::dvec3(1, 0, 0);
        const glm::dvec3 north = glm::cross(d, east);
        const double ue = glm::dot(w[c], east), un = glm::dot(w[c], north);
        m_waves.sources(m_E.data() + c * nb, std::sqrt(ue * ue + un * un), std::atan2(un, ue), dt);
    };
    if (m_parallel) m_parallel(dirs.size(), one);
    else for (size_t c = 0; c < dirs.size(); ++c) one(c);
}

void SpectralOcean::advance(double dt, const WindFn& wind) {
    double left = dt;
    while (left > 1e-9) {
        const double h = std::min(left, m_cfg.sourceDt);
        propagate(h);
        sources(h, wind);
        m_time += h;
        left -= h;
    }
}

void SpectralOcean::spectrumAt(const glm::dvec3& dir, float* E) const {
    const int nb = m_cfg.grid.bins();
    std::fill(E, E + nb, 0.0f);
    double lat, lon;
    latLon(dir, lat, lon);
    const double dl = 2.0 * kPi / m_nlon, dp = 2.0 * m_cfg.maxLatDeg * kDeg / m_nlat;
    const double fx = (lon + kPi) / dl - 0.5, fy = (lat + m_cfg.maxLatDeg * kDeg) / dp - 0.5;
    const int a0 = (int)std::floor(fx), b0 = (int)std::floor(fy);
    const double tx = fx - a0, ty = fy - b0;
    double wsum = 0.0;
    for (int db = 0; db <= 1; ++db)
        for (int da = 0; da <= 1; ++da) {
            const int a = ((a0 + da) % m_nlon + m_nlon) % m_nlon, b = std::clamp(b0 + db, 0, m_nlat - 1);
            if (!m_ocean[(size_t)b * m_nlon + a]) continue;
            const double wgt = (da ? tx : 1 - tx) * (db ? ty : 1 - ty);
            const float* c = cell(a, b);
            for (int k = 0; k < nb; ++k) E[k] += (float)(wgt * c[k]);
            wsum += wgt;
        }
    if (wsum > 1e-9) for (int k = 0; k < nb; ++k) E[k] = (float)(E[k] / wsum);
}

SpectralStats SpectralOcean::statsAt(const glm::dvec3& dir) const {
    std::vector<float> E(m_cfg.grid.bins());
    spectrumAt(dir, E.data());
    return m_waves.stats(E.data());
}

double SpectralOcean::totalEnergy() const {
    const double dl = 2.0 * kPi / m_nlon, dp = 2.0 * m_cfg.maxLatDeg * kDeg / m_nlat, R = m_cfg.radius;
    double tot = 0.0;
    for (int b = 0; b < m_nlat; ++b) {
        const double area = R * R * std::cos(-m_cfg.maxLatDeg * kDeg + (b + 0.5) * dp) * dl * dp;
        for (int a = 0; a < m_nlon; ++a) tot += m_waves.stats(cell(a, b)).energy * area;
    }
    return tot;
}

} // namespace Haruka::Physics::Fluid
