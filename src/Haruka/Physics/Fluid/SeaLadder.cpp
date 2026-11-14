#include "Haruka/Physics/Fluid/SeaLadder.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.141592653589793;
double cellOf(const HosOcean& o) { return o.length() / o.n(); }
/// Hasta dónde llega la copia de un nivel bajo `parent` (= `FineSea::copyBand`): λ ≥ bandCells celdas del padre.
double copyKHi(const HosOcean& parent, double bandCells) { return 2.0 * kPi / (bandCells * cellOf(parent)); }
/// ⟨|∇η|²⟩ de los modos de `o` con |k| ∈ (kLo, kHi].
double slopeIn(const HosOcean& o, double kLo, double kHi) {
    double s = 0.0;
    const auto& eh = o.etaHat();
    for (size_t c = 0; c < eh.size(); ++c) {
        const double k = o.modeK(c);
        if (k > kLo && k <= kHi) s += k * k * std::norm(eh[c]);
    }
    return s;
}
}

void SeaLadder::init(HosOcean& coarse, const Params& p) {
    m_coarse = &coarse;
    m_p = p;
    m_levels.clear();
    m_maxDepth = 1 << 30;
}

void SeaLadder::setParallel(HosOcean::ParallelFor pf) {
    m_par = std::move(pf);
    for (auto& l : m_levels) l->sea().setParallel(m_par);
}

double SeaLadder::sideFor(const HosOcean& parent, int n, double khTarget, double bandCells, double minRatio,
                          double* khOut) {
    // Hs del padre en λ < 2·L (lo que el nivel llevaría en su η desde el primer momento), de mayor a menor L: el
    // primero que cumple. Hs(λ < 2L) baja con L pero k_máx = π·n/L sube: en el rango de saturación el producto
    // apenas cambia, así que se mira en una rejilla y no se supone nada de su forma.
    const double dxp = cellOf(parent);
    // Tope: el marco (λ ≥ 2L) tiene que caber en el padre (su ola más larga es su lado).
    const double lMax = std::min(n * dxp / minRatio, 0.5 * parent.length()), lMin = bandCells * dxp;
    const auto& eh = parent.etaHat();
    auto kh = [&](double L) {
        const double kCut = kPi / L;
        double v = 0.0;
        for (size_t c = 0; c < eh.size(); ++c) if (parent.modeK(c) > kCut) v += std::norm(eh[c]);
        return kPi * n / L * 4.0 * std::sqrt(v);
    };
    if (!(lMax >= lMin)) { if (khOut) *khOut = 1e300; return lMin; }
    double L = lMax, khL = kh(L);
    while (khL > khTarget && L > lMin) {
        L = std::max(lMin, L * 0.95);
        khL = kh(L);
    }
    if (khOut) *khOut = khL;
    return L;
}

double SeaLadder::frameFor(const HosOcean& parent, int n, double L, double khTarget, double bandCells) {
    // De los modos del padre de mayor a menor |k|: la varianza acumulada por encima de cada corte; el corte más bajo
    // que la deja dentro del objetivo.
    const double kLo = kPi / L, kHi = copyKHi(parent, bandCells), lim = khTarget / (kPi * n / L * 4.0);
    std::vector<std::pair<double, double>> m;   // (|k|, |η̂|²)
    const auto& eh = parent.etaHat();
    for (size_t c = 0; c < eh.size(); ++c) if (parent.modeK(c) > kLo) m.emplace_back(parent.modeK(c), std::norm(eh[c]));
    std::sort(m.begin(), m.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    double v = 0.0, cut = 0.0;
    for (size_t i = 0; i < m.size(); ++i) {
        v += m[i].second;
        // Cortar justo por debajo de este modo deja dentro todo hasta él (incluido).
        if (std::sqrt(v) > lim) break;
        const bool lastOfK = i + 1 == m.size() || m[i + 1].first < m[i].first;
        if (lastOfK) cut = i + 1 == m.size() ? kLo : m[i + 1].first;   // el marco hasta el siguiente más largo
    }
    if (!(cut > 0.0)) return 0.0;
    return cut <= kHi * (1.0 + 1e-9) ? std::max(cut, kLo) : 0.0;
}

SeaLadder::Size SeaLadder::sizeFor(const HosOcean& parent, int nMin, int nMax, double khTarget, double bandCells,
                                   double minRatio) {
    Size s;
    for (int n = nMax; n >= nMin; n /= 2) {
        s.n = n;
        s.length = sideFor(parent, n, khTarget, bandCells, minRatio, &s.kh);
        s.valid = s.kh <= khTarget;
        s.frameK = kPi / s.length;
        if (s.valid) return s;
    }
    // Ni con la N más pequeña: el marco se queda con banda del padre. De las N posibles (lado máximo), la que MENOS
    // estira el marco (L·k_marco/π: el marco es afín, cuanto más cortas sus olas frente al trozo, peor); a igualdad,
    // la N más grande.
    const double dxp = cellOf(parent);
    Size best;
    double bestStretch = 1e300;
    for (int n = nMax; n >= nMin; n /= 2) {
        const double L = std::min(n * dxp / minRatio, 0.5 * parent.length());
        if (L < bandCells * dxp) continue;
        const double kf = frameFor(parent, n, L, khTarget, bandCells);
        if (!(kf > 0.0) || !(kf * L < bestStretch * (1.0 - 1e-9))) continue;
        bestStretch = kf * L;
        best.n = n; best.length = L; best.frameK = kf; best.valid = true;
        double v = 0.0;
        for (size_t c = 0; c < parent.etaHat().size(); ++c) if (parent.modeK(c) > kf) v += std::norm(parent.etaHat()[c]);
        best.kh = kPi * n / L * 4.0 * std::sqrt(v);
    }
    return best.valid ? best : s;
}

void SeaLadder::setWind(const glm::dvec2& U) {
    if (!m_coarse) return;
    m_coarse->setWind(U, m_coarse->sheltering(), m_coarse->phillips());
    glm::dvec2 u = U;   // en los ejes de cada nivel, de arriba abajo
    for (auto& l : m_levels) {
        const glm::dvec2 a = l->axis(), b(-a.y, a.x);
        u = glm::dvec2(glm::dot(u, a), glm::dot(u, b));
        l->sea().setWind(u, m_coarse->sheltering(), m_coarse->phillips());
    }
}

bool SeaLadder::canGrow() const {
    if (!m_coarse || levels() >= std::min(m_p.maxLevels, m_maxDepth)) return false;
    const HosOcean& deep = levels() ? m_levels.back()->sea() : *m_coarse;
    // El siguiente sería al menos minRatio más fino: si el de ahora ya está en la celda mínima, no.
    return cellOf(deep) > m_p.minCellM * (1.0 + 1e-9);
}

FineSea* SeaLadder::addLevel(uint64_t seed, double seedKh) {
    if (!canGrow()) return nullptr;
    const HosOcean& parent = levels() ? m_levels.back()->sea() : *m_coarse;
    FineSea::Params fp = m_p.level;
    const Size sz = sizeFor(parent, std::min(m_p.nMin, m_p.level.fine.n), m_p.level.fine.n, m_p.khTarget, fp.bandCells,
                            m_p.minRatio);
    fp.fine.n = sz.n;
    fp.fine.length = std::max(sz.length, m_p.minCellM * sz.n);
    fp.frameKMax = std::max(sz.frameK, kPi / fp.fine.length);
    fp.fine.gravity = m_coarse->params().gravity;
    if (levels() == 0) fp.sendRates = m_p.coarseRates;
    // Ejes: el primero con el viento del grueso; los demás, como su padre (ya van con el viento).
    const glm::dvec2 U = m_coarse->wind();
    const double Us = glm::length(U);
    fp.axis = levels() == 0 && Us > 0.0 ? U / Us : glm::dvec2(1.0, 0.0);
    auto l = std::make_unique<FineSea>();
    FineSea* raw = l.get();
    m_levels.push_back(std::move(l));
    raw->init(fp, glm::dvec2(0.0));
    if (m_par) raw->sea().setParallel(m_par);
    raw->sea().setSaturationSink(m_p.saturation);
    raw->sea().setWind(glm::dvec2(Us, 0.0), m_coarse->sheltering(), m_coarse->phillips());
    raw->sea().setSpectralState(raw->sea().etaHat(), raw->sea().phiHat(), m_coarse->time());
    if (seed) raw->seedChaos(seed, seedKh);
    return raw;
}

void SeaLadder::step(double dt) {
    step(dt, [](HosOcean& c, double h) { c.step(h); });
}

void SeaLadder::step(double dt, const std::function<void(HosOcean&, double)>& advanceCoarse) {
    if (!m_coarse || !(dt > 0.0)) return;
    // Los marcos de AHORA, de arriba abajo (cada uno antes de que su padre avance), luego todos avanzan en orden: el
    // padre ya avanzado da el final del marco de su hijo.
    const int nl = levels();
    m_f0.resize((size_t)nl);
    for (int i = 0; i < nl; ++i) m_f0[(size_t)i] = m_levels[(size_t)i]->frame(parentOf(i));
    advanceCoarse(*m_coarse, dt);
    for (int i = 0; i < nl; ++i) m_levels[(size_t)i]->advance(dt, m_f0[(size_t)i], parentOf(i));
    // F3 con su padre (bandas distintas en cada par: el orden no cambia nada).
    m_exAcc.resize((size_t)nl, 0.0);
    for (int i = 0; i < nl; ++i) {
        HosOcean& parent = i == 0 ? *m_coarse : m_levels[(size_t)i - 1]->sea();
        double& acc = m_exAcc[(size_t)i];
        acc += dt;
        if (acc < m_p.exchangeEveryS - 1e-9) continue;
        m_levels[(size_t)i]->exchange(parent, acc);
        acc = 0.0;
    }
    // LA VALIDEZ, EN LAZO CERRADO: el tamaño se pone con el padre, pero lo que el viento levanta en las escalas propias
    // de un nivel no lo ve el padre (medido 31-10: N 32 nacido válido llegó a k_máx·Hs 6 en 60 s y reventó). Un nivel
    // que pasa `khLimit` baja a la mitad de celdas (mismo lado: k_máx·Hs a la mitad); los de debajo se quitan (estaban
    // dimensionados con su celda) y vuelven a crecer.
    // Ya en `nMin` (medido 31-10: N 8 nacido sin tamaño válido, 3,6 y NaN en 10 s), el nivel se QUITA y la escalera
    // no baja de ahí (`maxDepth`): mejor sin esas escalas que con un estado que no vale.
    for (int i = 0; i < levels(); ++i) {
        HosOcean& o = m_levels[(size_t)i]->sea();
        if (!(validity(i) > m_p.khLimit)) continue;
        if (o.n() / 2 >= m_p.nMin) {
            o.coarsen();
            ++m_coarsened;
            dropBelow(i);
        } else if (const double kf = frameFor(parentOf(i), o.n(), o.length(), m_p.khTarget, m_p.level.bandCells);
                   kf > m_levels[(size_t)i]->frameKMax()) {
            // Antes de quitarlo: la banda del padre a su marco (si lo que le sobra es eso y no lo suyo).
            m_levels[(size_t)i]->setFrameKMax(kf);
            ++m_framed;
            dropBelow(i);
        } else {
            dropBelow(i - 1);
            m_maxDepth = i;
            ++m_removed;
        }
        break;
    }
}

void SeaLadder::dropBelow(int i) {
    if (i + 1 >= levels()) return;
    m_levels.resize((size_t)i + 1);
    m_exAcc.resize(m_levels.size(), 0.0);
    // Lo que el hijo le había puesto (su banda y sus tasas) se va con él.
    HosOcean& o = i < 0 ? *m_coarse : m_levels[(size_t)i]->sea();
    o.setForeignBand(0.0, 0.0);
    o.setBandRates({}, {});
}

void SeaLadder::ownedBand(int i, double& kLo, double& kHi) const {
    kLo = i < 0 ? 0.0 : copyKHi(parentOf(i), m_p.level.bandCells);
    kHi = i + 1 < levels() ? copyKHi(i < 0 ? *m_coarse : m_levels[(size_t)i]->sea(), m_p.level.bandCells) : 1e300;
}

double SeaLadder::ownedSlope(int i) const {
    double kLo, kHi;
    ownedBand(i, kLo, kHi);
    return slopeIn(i < 0 ? *m_coarse : m_levels[(size_t)i]->sea(), kLo, kHi);
}

double SeaLadder::meanSquareSlope() const {
    double s = 0.0;
    for (int i = -1; i < levels(); ++i) s += ownedSlope(i);
    return s;
}

double SeaLadder::validity(int i) const {
    const HosOcean& o = m_levels[(size_t)i]->sea();
    return kPi * o.n() / o.lengthX() * o.significantHeight();
}

} // namespace Haruka::Physics::Fluid
