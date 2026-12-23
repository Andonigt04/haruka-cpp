#include "Haruka/Physics/Fluid/LiquidLevels.h"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIGPUScope.h"

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.14159265358979323846;
/// Los nombres de los tramos de GPU por nivel (estáticos: el device guarda el puntero).
const char* const kLevelScope[LiquidLevels::kMaxDepths] = { "liquido.L0", "liquido.L1", "liquido.L2", "liquido.L3",
                                                            "liquido.L4", "liquido.L5", "liquido.L6", "liquido.L7",
                                                            "liquido.L8", "liquido.L9", "liquido.L10", "liquido.L11" };
/// Y los de su DIBUJO (campo + extracción + malla, los pone quien dibuja: `LiquidSea`), que también son del presupuesto (27-11).
const char* const kDrawScope[LiquidLevels::kMaxDepths] = { "liquido.dibujo.L0", "liquido.dibujo.L1", "liquido.dibujo.L2", "liquido.dibujo.L3",
                                                           "liquido.dibujo.L4", "liquido.dibujo.L5", "liquido.dibujo.L6", "liquido.dibujo.L7",
                                                           "liquido.dibujo.L8", "liquido.dibujo.L9", "liquido.dibujo.L10", "liquido.dibujo.L11" };
constexpr int kLastDepth = LiquidLevels::kMaxDepths - 1;
LiquidLevels::Rect unite(const LiquidLevels::Rect& a, const LiquidLevels::Rect& b) {
    return { std::min(a.x0, b.x0), std::min(a.z0, b.z0), std::max(a.x1, b.x1), std::max(a.z1, b.z1) };
}
bool overlaps(const LiquidLevels::Rect& a, const LiquidLevels::Rect& b, double margin) {
    return a.x0 < b.x1 + margin && b.x0 < a.x1 + margin && a.z0 < b.z1 + margin && b.z0 < a.z1 + margin;
}
LiquidLevels::Rect shrink(const LiquidLevels::Rect& r, double m) { return { r.x0 + m, r.z0 + m, r.x1 - m, r.z1 - m }; }
LiquidLevels::Rect clipTo(const LiquidLevels::Rect& r, const LiquidLevels::Rect& c) {
    return { std::max(r.x0, c.x0), std::max(r.z0, c.z0), std::min(r.x1, c.x1), std::min(r.z1, c.z1) };
}
/// Alineado con la rejilla del padre (origen `o`, celda `d`): hacia fuera.
LiquidLevels::Rect snap(const LiquidLevels::Rect& r, const glm::dvec2& o, double d) {
    return { o.x + std::floor((r.x0 - o.x) / d) * d, o.y + std::floor((r.z0 - o.y) / d) * d,
             o.x + std::ceil((r.x1 - o.x) / d) * d,  o.y + std::ceil((r.z1 - o.y) / d) * d };
}
/// La profundidad de nivel que pide una celda `wantDx` (la primera cuya celda no es más gruesa; como mucho la última).
int depthFor(double wantDx, double dxRoot, int maxLevels) {
    int deep = 0;
    while (deep + 1 < maxLevels && dxRoot / std::pow(2.0, deep) > wantDx * (1.0 + 1e-9)) ++deep;
    return deep;
}
} // namespace

// ── LAS REGLAS ──────────────────────────────────────────────────────────────────────────────────────────────────────────────

double LiquidLevels::neededDx(const Local& l, double dxFinest) {
    if (l.breaking) return dxFinest;   // la rotura (labio, tubo, rociada) es de la celda más fina
    double dx = std::numeric_limits<double>::infinity();
    if (l.lambda > 0.0 && l.amp > 0.0) {
        // Los ARMÓNICOS de la ola (Stokes): el n-ésimo pesa (ka)^(n−1); cada uno que cuente es una ola de λ/n que resolver.
        const double ka = 2.0 * kPi * l.amp / l.lambda;
        int n = 1;
        while (n < 8 && std::pow(ka, n) >= kHarmonicEps) ++n;
        dx = std::min(dx, l.lambda / n / kResolvedCells);
        // Una ola NO LINEAL (con armónicos) pide además su amplitud en celdas: la cresta empinada es sub-celda si no (medido 20-11,
        // `ApicFluidNested`: a/dx 0,4 desfasaba H2/H3 25-40°). Una lineal la lleva la superficie sub-celda (fluido fantasma).
        if (n >= 2) dx = std::min(dx, l.amp / kAmpCells);
        // El FONDO: con la ola notándolo (h < λ/2), asomera; hace falta resolver la profundidad.
        if (l.depth < 0.5 * l.lambda) dx = std::min(dx, std::max(l.depth, 0.0) / kDepthCells);
    }
    if (l.bodyRadius > 0.0) dx = std::min(dx, l.bodyRadius / kBodyCells);
    return std::max(dx, dxFinest);
}

bool LiquidLevels::resolves(double a, double lambda, double dx) {
    Local l; l.amp = a; l.lambda = lambda;
    return neededDx(l, 0.0) >= dx * (1.0 - 1e-9);
}

double LiquidLevels::curvatureDrop(double r, double R) {
    if (R <= 0.0) return 0.0;
    return R - std::sqrt(std::max(R * R - r * r, 0.0));
}

double LiquidLevels::allowedDt(double dx, double gravity, double vmax) {
    // CFL del agua (media celda por paso) y la onda de gravedad más corta de la rejilla (k = π/dx: ω·dt ≤ 1/2).
    const double cfl = 0.5 * dx / std::max(vmax, 1e-3);
    const double grav = 0.5 * std::sqrt(dx / (std::max(gravity, 1e-3) * kPi));
    return std::min(cfl, grav);
}

double LiquidLevels::allowedDtIntegrated(double dx, double gravity, double vmax, double hMax) {
    // 1/√2 del límite 2D con un 15 % de margen; `vmax` cubre la velocidad del agua y la cresta (c con el calado en reposo).
    const double kCourant = 0.6;
    const double c = std::max(vmax, 1e-3) + std::sqrt(std::max(gravity, 1e-3) * std::max(hMax, 0.0));
    return std::min(allowedDt(dx, gravity, vmax), kCourant * dx / c);
}

int LiquidLevels::timeRatio(double dtParent, double allowedChild) {
    int r = 1;
    while (r < 64 && dtParent / r > allowedChild * (1.0 + 1e-9)) r *= 2;
    return r;
}

double LiquidLevels::budgetStep(double scale, double msMeasured, double budgetMs) {
    if (!(msMeasured > 0.0) || !(budgetMs > 0.0)) return scale;
    const double f = std::clamp(std::sqrt(budgetMs / msMeasured), 0.8, 1.25);   // el coste va ~ con las celdas
    return std::clamp(scale * f, 0.02, 4.0);
}

namespace {
/// LA DISPOSICIÓN de unas peticiones ya ordenadas, cada una con su PROFUNDIDAD (`deep[i]`, 0 = la raíz basta): sus rectángulos de abajo
/// arriba, recortados al padre que contiene su centro, unidos los que se tocan y como mucho `kMaxChildren` por padre.
std::vector<std::vector<LiquidLevels::Rect>> layoutFor(const std::vector<LiquidLevels::Need>& needs, const std::vector<int>& deep,
                                                       const LiquidLevels::Rect& root, const double* dxL, int maxLevels, int bandCells) {
    using Rect = LiquidLevels::Rect;
    const glm::dvec2 rootO(root.x0, root.z0);
    const size_t nL = (size_t)std::max(maxLevels, 1);
    std::vector<std::vector<Rect>> out(nL);
    out[0] = { root };
    // Por cada petición: su nivel más hondo y sus rectángulos de abajo arriba (el padre contiene al hijo con su banda de margen).
    std::vector<std::vector<Rect>> perLevel(nL);
    for (size_t q = 0; q < needs.size(); ++q) {
        const int d = deep[q];
        if (d == 0) continue;   // la raíz ya basta
        const LiquidLevels::Need& n = needs[q];
        Rect r{ n.center.x - n.radius, n.center.y - n.radius, n.center.x + n.radius, n.center.y + n.radius };
        r = shrink(r, -(bandCells + 2) * dxL[d]);
        for (int L = d; L >= 1; --L) {
            perLevel[(size_t)L].push_back(r);
            r = shrink(r, -(bandCells + 2) * dxL[L - 1]);   // el de arriba, con su margen
        }
    }
    std::vector<Rect> kept;
    std::vector<char> dead;
    for (int L = 1; L < maxLevels; ++L) {
        const double dxP = dxL[L - 1];
        kept.clear();
        // Dentro de algún padre (sin su banda): se recorta al que contiene su centro.
        for (const Rect& r : perLevel[(size_t)L]) {
            const double cx = 0.5 * (r.x0 + r.x1), cz = 0.5 * (r.z0 + r.z1);
            for (const Rect& p : out[(size_t)L - 1]) {
                if (cx > p.x0 && cx < p.x1 && cz > p.z0 && cz < p.z1) {
                    const Rect inner = shrink(p, (bandCells + 1) * dxP);
                    Rect c = snap(clipTo(r, inner), rootO, dxP);
                    c = clipTo(c, inner);
                    if (c.w() >= 8 * dxP * 0.5 && c.h() >= 8 * dxP * 0.5) kept.push_back(c);
                    break;
                }
            }
        }
        // Those that touch become one (and those closer than a band: the overlap of two bands is nobody's), in
        // one pass: the closure of the unions is unique (boxes only grow) and each group stays at its
        // lowest-index member.
        const double mergeM = 2.0 * bandCells * dxP * 0.5;
        dead.assign(kept.size(), 0);
        for (bool merged = true; merged;) {
            merged = false;
            for (size_t a = 0; a < kept.size(); ++a) {
                if (dead[a]) continue;
                for (size_t b = a + 1; b < kept.size(); ++b)
                    if (!dead[b] && overlaps(kept[a], kept[b], mergeM)) { kept[a] = unite(kept[a], kept[b]); dead[b] = 1; merged = true; }
            }
        }
        size_t w = 0;
        for (size_t a = 0; a < kept.size(); ++a) if (!dead[a]) kept[w++] = kept[a];
        kept.resize(w);
        // Como mucho `kMaxChildren` por padre: se juntan los dos más cercanos.
        for (const Rect& p : out[(size_t)L - 1]) {
            for (;;) {
                std::vector<size_t> mine;
                for (size_t a = 0; a < kept.size(); ++a)
                    if (kept[a].x0 >= p.x0 && kept[a].x1 <= p.x1 && kept[a].z0 >= p.z0 && kept[a].z1 <= p.z1) mine.push_back(a);
                if ((int)mine.size() <= LiquidLevels::kMaxChildren) break;
                double best = 1e300; size_t ba = 0, bb = 1;
                for (size_t i = 0; i < mine.size(); ++i) for (size_t j = i + 1; j < mine.size(); ++j) {
                    const Rect& A = kept[mine[i]]; const Rect& B = kept[mine[j]];
                    const double d = std::hypot(0.5 * (A.x0 + A.x1 - B.x0 - B.x1), 0.5 * (A.z0 + A.z1 - B.z0 - B.z1));
                    if (d < best) { best = d; ba = mine[i]; bb = mine[j]; }
                }
                kept[ba] = unite(kept[ba], kept[bb]);
                kept.erase(kept.begin() + (long)bb);
            }
        }
        out[(size_t)L] = kept;
    }
    return out;
}
} // namespace

std::vector<std::vector<LiquidLevels::Rect>> LiquidLevels::plan(const std::vector<Need>& needsIn, const Rect& root, double dxRoot,
                                                                int maxLevels, int bandCells, int nyPerLevel, long maxCells,
                                                                const double* levelWeight) {
    // DEGRADE ORDER (last first): by priority and, at equal priority, the one that COSTS MOST last (by
    // arrival, cheap breaking requests would be degraded behind impossible sea-state ones). Cost ~
    // requested columns · steps (2^depth). See docs/history/2026-11-27-liquid-levels-changes.md
    auto cost = [&](const Need& n) {
        const double c = 2.0 * n.radius / std::max(n.wantDx, 1e-9);
        return c * c * std::pow(2.0, (double)depthFor(n.wantDx, dxRoot, maxLevels));
    };
    std::vector<std::pair<double, Need>> keyed;
    keyed.reserve(needsIn.size());
    for (const Need& n : needsIn) keyed.push_back({ cost(n), n });
    std::stable_sort(keyed.begin(), keyed.end(), [](const std::pair<double, Need>& a, const std::pair<double, Need>& b) {
        return a.second.priority != b.second.priority ? a.second.priority > b.second.priority : a.first < b.first;
    });
    std::vector<Need> needs;
    needs.reserve(keyed.size());
    for (const auto& k : keyed) needs.push_back(k.second);
    double dxL[64];
    for (int L = 0; L < 64; ++L) dxL[L] = dxRoot / std::pow(2.0, L);
    // EL PRESUPUESTO: celdas·paso de todo por paso de la raíz (columnas · ny · 2^L: cada nivel da el doble de pasos que su padre). Si no
    // cabe, la petición de menos prioridad pide el DOBLE de celda (calidad = presupuesto) y solo se cae cuando ya pide la de la raíz.
    // ⚠️ 22-11: quitándola entera, con 11 profundidades (raíz 122,88 m → 0,12 m) ni la del cuerpo del jugador cabía con su cascada a
    // 0,12 m y el plan se quedaba VACÍO: solo la raíz integrada, el mar plano (Hs 0,01 en la rompiente).
    // LA SECUENCIA de esos pasos (de la última hacia la primera; un paso = la profundidad de la última baja uno — los dobles que no la
    // cambian dan la misma disposición) es fija: se busca el PRIMER paso que cabe por BISECCIÓN, no probándolos uno a uno (27-11: con ~350
    // peticiones del juego eran ~3 800 disposiciones, 130-150 ms de CPU por replanificación, un tirón cada segundo). El coste no crece al
    // bajar una profundidad (sus rectángulos se encogen: margen de su celda, más fina), salvo rarezas de juntar al tope de hijos.
    std::vector<int> deep0(needs.size());
    for (size_t q = 0; q < needs.size(); ++q) deep0[q] = depthFor(needs[q].wantDx, dxRoot, maxLevels);
    struct Step { size_t need; int deep; };   // tras este paso, la petición `need` va a `deep` (0 = fuera) y las de detrás, fuera
    std::vector<Step> steps;
    for (size_t q = needs.size(); q-- > 0;) {
        double want = needs[q].wantDx;
        for (;;) {
            const int d = depthFor(want, dxRoot, maxLevels);
            do want *= 2.0;
            while (want < dxRoot * (1.0 - 1e-9) && depthFor(want, dxRoot, maxLevels) == d);
            const bool gone = want >= dxRoot * (1.0 - 1e-9);
            steps.push_back({ q, gone ? 0 : depthFor(want, dxRoot, maxLevels) });
            if (gone) break;
        }
    }
    std::vector<int> deep(needs.size());
    auto at = [&](size_t k) {   // la disposición tras `k` pasos
        deep = deep0;
        if (k > 0) {
            const Step& s = steps[k - 1];
            deep[s.need] = s.deep;
            for (size_t q = s.need + 1; q < needs.size(); ++q) deep[q] = 0;
        }
        return layoutFor(needs, deep, root, dxL, maxLevels, bandCells);
    };
    auto fits = [&](const std::vector<std::vector<Rect>>& lay) { return planCells(lay, dxRoot, nyPerLevel, levelWeight) <= maxCells; };
    auto trim = [](std::vector<std::vector<Rect>> out) {
        while (out.size() > 1 && out.back().empty()) out.pop_back();
        return out;
    };
    auto best = at(0);
    if (fits(best) || steps.empty()) return trim(std::move(best));
    // [lo, hi]: `lo` does not fit, `hi` fits (the last step leaves only the root: it always fits).
    size_t lo = 0, hi = steps.size();
    best = at(hi);
    while (hi - lo > 1) {
        const size_t mid = lo + (hi - lo) / 2;
        auto lay = at(mid);
        if (fits(lay)) { hi = mid; best = std::move(lay); } else lo = mid;
    }
    return trim(std::move(best));
}

long LiquidLevels::planCells(const std::vector<std::vector<Rect>>& rects, double dxRoot, int nyPerLevel, const double* levelWeight) {
    double cells = 0.0;
    for (size_t L = 0; L < rects.size(); ++L) {
        const double d = dxRoot / std::pow(2.0, (double)L), w = levelWeight ? levelWeight[std::min(L, (size_t)kLastDepth)] : 1.0;
        for (const Rect& r : rects[L]) cells += w * (double)(std::lround(r.w() / d) * std::lround(r.h() / d) * nyPerLevel * (1L << L));
    }
    return (long)std::llround(cells);
}

// ── EL LÍQUIDO ──────────────────────────────────────────────────────────────────────────────────────────────────────────────

bool LiquidLevels::init(RHI::Device* dev, const Config& cfg) {
    m_rootSeaT0 = std::numeric_limits<double>::quiet_NaN();
    shutdown();
    if (!dev || cfg.nxRoot < 8 || cfg.nzRoot < 8 || cfg.dxRoot <= 0.0) return false;
    m_dev = dev; m_cfg = cfg;
    m_dtRoot = allowedDt(cfg.dxRoot, cfg.base.gravity, cfg.vmax);
    m_levels.emplace_back();
    const Rect r{ cfg.rootOriginSea.x, cfg.rootOriginSea.y, cfg.rootOriginSea.x + cfg.nxRoot * cfg.dxRoot,
                  cfg.rootOriginSea.y + cfg.nzRoot * cfg.dxRoot };
    if (!makeLevel(m_levels[0], -1, r, 0)) { m_levels.clear(); return false; }
    m_acc = 0.0; m_budgetScale = 1.0;
    return true;
}

void LiquidLevels::shutdown() {
    for (Level& L : m_levels) {
        L.sim.reset();
    }
    m_levels.clear();
    m_dev = nullptr;
}

// EL AIRE SOBRE EL REPOSO de una rejilla 3D: `headroomM`, y nunca menos de `kAirCells3D` celdas.
// ⚠️ 05-12: en metros solos, con celdas gruesas (30 m: 3 m = 0,1 celda; 3,84 m: 0,78) la superficie quedaba en la ÚLTIMA fila, pegada
// al techo, sin aire encima: el interior del nivel se vaciaba (`LiquidDeepRoot` con hijo de 30,72 m: 60 de 256 columnas mojadas, el
// anillo del borde) y por eso el parche de abajo integraba todo lo hondo (el agua "sólida" del juego).
double LiquidLevels::headroom3D(double dx) const { return std::max(m_cfg.headroomM, kAirCells3D * dx); }

bool LiquidLevels::makeLevel(Level& L, int parent, const Rect& r, int depth) {
    const double dx = m_cfg.dxRoot / std::pow(2.0, depth);
    const int nx = std::max(8, (int)std::lround(r.w() / dx)), nz = std::max(8, (int)std::lround(r.h() / dx));
    // LA OPCIÓN C: ¿este nivel, entero integrado? La raíz si se pide; cualquiera cuyo fondo mediano no dé `kMin3DCells` celdas.
    bool integrated = (parent < 0 && m_cfg.integratedRoot) || m_cfg.forceIntegrated;
    if (!integrated && m_cfg.integratedShallow && m_cfg.bedY) {
        std::vector<double> depths;
        for (int k = 0; k < nz; k += std::max(1, nz / 16)) for (int i = 0; i < nx; i += std::max(1, nx / 16))
            depths.push_back(m_cfg.restY - m_cfg.bedY(r.x0 + (i + 0.5) * dx, r.z0 + (k + 0.5) * dx));
        std::nth_element(depths.begin(), depths.begin() + (long)depths.size() / 2, depths.end());
        // LO QUE SE MUEVE: el agua hasta el fondo, pero como mucho la capa de la ola (`depthM`, ~λ/2; debajo, la celda alta). Un 3D que no
        // la resuelve con `kMin3DCells` celdas no da nada que el integrado no dé (05-12: en alta mar los niveles de 30-245 m pasaban el
        // criterio del fondo y salían 3D, caros y con la cota sesgada +0,45 m a 30 m, +3,8 m a 123 m — `LiquidDeepRoot`).
        const double moving = depths.empty() ? 0.0 : std::min(depths[depths.size() / 2], m_cfg.depthM);
        integrated = depths.empty() || moving < ApicFluid::kMin3DCells * dx;
        // (28-11 → 05-12: aquí había un PARCHE que integraba todo nivel cuyo fondo quedara bajo la rejilla 3D: los hijos 3D en alta mar
        // nacían secos. Causas, ya arregladas: el aire sobre el reposo en metros, < 1 celda en celdas gruesas (`headroom3D`), y la cota de
        // partida a 0 en 3D hasta el primer paso (`ApicFluid::init`) que hacía bajar la rejilla con `followSurface`. `LiquidDeepRoot`.)
    }
    // La rejilla: el aire de encima y el agua que la ola mueve; más abajo, la celda alta (sus partículas solo en la banda).
    // UN NIVEL INTEGRADO no simula su rejilla 3D (solo la dibuja y deja en sus caras el perfil para los hijos): el reposo, en MEDIO de ella.
    // ⚠️ Con la de un 3D (acaba `headroomM` sobre el reposo) y celdas de 30-120 m, la cota quedaba a 3 m del techo de la rejilla y la malla
    // lo cerraba con una lámina plana: la "pared fantasma" sobre la cámara a ras de agua y los triángulos sueltos (21-11, en el juego).
    const int ny = integrated ? 8 : std::clamp((int)std::ceil((headroom3D(dx) + m_cfg.depthM) / dx), 8, std::max(m_cfg.maxNy, 8));
    // (Y a media celda de una fila de nodos: en un nodo la densidad del reposo es justo 0,5 — el umbral — y la malla saltaba arriba y abajo.)
    const double yb = integrated ? m_cfg.restY - (0.5 * ny - 0.5) * dx : m_cfg.restY + headroom3D(dx) - ny * dx;
    ApicFluid::Config c = m_cfg.base;
    c.nx = nx; c.ny = ny; c.nz = nz; c.dx = (float)dx;
    c.periodicX = false; c.periodicZ = false;   // abiertos: entra y sale agua por los cuatro bordes
    c.resampleConserve = true;                  // la válvula del borde: el nivel en los dos sentidos (`ApicFluidNested`)
    c.tallCellBand = m_cfg.tallBand > 0 ? std::min(m_cfg.tallBand, ny - 4) : 0;
    if (integrated) { c.integratedOnly = true; c.tallCellBand = 0; }
    c.drawEta = true;   // lo que se dibuja y se nada (`LiquidSea`), y el borde de los hijos
    // El lecho y el agua de partida: la del nivel de debajo si ya se leyó (un parche que nace NO es agua en reposo), si no el reposo.
    c.bed.assign((size_t)nx * nz, 0.0f);
    c.bedMin.assign((size_t)nx * nz, 0.0f);
    c.fill.assign((size_t)nx * nz, (float)(m_cfg.restY - yb));
    const Level* P = parent >= 0 ? &m_levels[(size_t)parent] : nullptr;
    double hMax = 0.0;   // el calado en reposo más hondo (el paso de un nivel integrado)
    for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) {
        const double xs = r.x0 + (i + 0.5) * dx, zs = r.z0 + (k + 0.5) * dx;
        const double bed = m_cfg.bedY ? m_cfg.bedY(xs, zs) : m_cfg.restY - m_cfg.depthM;
        hMax = std::max(hMax, m_cfg.restY - bed);
        // (Un nivel integrado guarda su lecho de verdad aunque caiga bajo o SOBRE la rejilla — 27-11: es una cota por columna y se dibuja
        // como rejilla de alturas, `heightfield_mesh.vert`; recortado a su rejilla de 8 celdas no podía llevar agua sobre tierra.)
        const double bedLo = integrated ? -1e5 : (c.tallCellBand > 0 ? -2000.0 : 0.0), bedHi = integrated ? 1e5 : ny * dx;
        c.bed[(size_t)k * nx + i] = (float)std::clamp(bed - yb, bedLo, bedHi);
        // El lecho MÁS BAJO dentro de la columna (3×3 puntos de la celda): la orilla dentro de la celda (`ApicFluid::Config::bedMin`).
        double lo = bed;
        if (m_cfg.bedY) for (int b = -1; b <= 1; ++b) for (int a = -1; a <= 1; ++a) lo = std::min(lo, m_cfg.bedY(xs + a * 0.4 * dx, zs + b * 0.4 * dx));
        c.bedMin[(size_t)k * nx + i] = (float)std::clamp(lo - yb, bedLo, bedHi);
        // EL AGUA DE PARTIDA sin padre: el reposo o, más alto, un lago (`Config::waterY`); nunca bajo el lecho.
        if (!P && m_cfg.waterY) {
            const double wy = m_cfg.waterY(xs, zs);
            const double top = std::isfinite(wy) ? std::max(wy, m_cfg.restY) : m_cfg.restY;
            c.fill[(size_t)k * nx + i] = (float)std::clamp(std::max(top, bed) - yb, integrated ? -1e5 : 0.0, bedHi);
        }
        if (P && !P->surf.empty()) {
            const int pi = std::clamp((int)((xs - P->originSea.x) / P->dx), 0, P->sim->config().nx - 1);
            const int pk = std::clamp((int)((zs - P->originSea.y) / P->dx), 0, P->sim->config().nz - 1);
            const size_t pq = (size_t)pk * P->sim->config().nx + pi;
            // De una columna SECA del padre no se hereda agua (27-11): su "superficie" es su lecho grueso, y el hijo, con el terreno fino
            // más bajo dentro de esa celda, nacía con agua de la nada (miles de millones de m³ tierra adentro).
            // Y EN TIERRA (lecho sobre el reposo) se hereda la PROFUNDIDAD, no la cota: el lecho del padre es UNA muestra en el centro de una
            // celda de cientos de metros, y su lámina de lluvia de unos cm, como cota, llenaba de decenas de metros las hondonadas del
            // terreno fino. En el mar (plano), la cota.
            const bool pWet = pq < P->sim->config().bed.size() && P->surf[pq] > P->sim->config().bed[pq] + 1e-3f;
            const double pH = pWet ? (double)P->surf[pq] - (double)P->sim->config().bed[pq] : 0.0;
            // MAR o TIERRA lo dice la columna del PADRE (su lecho bajo el reposo), no el lecho fino del hijo (27-11): junto a la costa o en una
            // hondonada, el terreno fino queda bajo el nivel del mar dentro de una celda gruesa de TIERRA, y con "lecho del hijo < reposo"
            // nacía con la cota del padre — su lecho grueso más la lámina de lluvia, 230 m en el prado — sobre un lecho a −5 m: cientos de
            // metros de agua de la nada por columna, heredados nivel a nivel (220 millones de m³ en cada uno).
            const bool pSea = pq < P->sim->config().bed.size() && (double)P->sim->config().bed[pq] + y0(*P) < m_cfg.restY;
            const double sy = !pWet ? -1e9 : (pSea ? std::max((double)P->surf[pq] + y0(*P), bed) : bed + pH);
            c.fill[(size_t)k * nx + i] = (float)std::clamp(sy - yb, integrated ? -1e5 : 0.0, bedHi);
        }
    }
    // EL PASO de este nivel: el del padre entre su `ratio` (potencia de 2), sin pasar de lo que admite su celda (y, integrado, su onda larga).
    const double allowed = integrated ? allowedDtIntegrated(dx, c.gravity, m_cfg.vmax, hMax) : allowedDt(dx, c.gravity, m_cfg.vmax);
    int ratio = 1;
    if (parent < 0) m_dtRoot = std::min(m_dtRoot, allowed);   // (la raíz: su paso es el de todo, `m_dtRoot`)
    double dt = m_dtRoot;
    if (parent >= 0) {
        const double dtP = (double)m_levels[(size_t)parent].sim->config().dt;
        ratio = timeRatio(dtP, allowed);
        dt = dtP / ratio;
    }
    c.dt = (float)dt;
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
    if (s_trace) std::printf("[LiquidLevels] nivel %d: dx %.2f m %s · calado max %.1f m · dt %.4f s (admite %.4f, x%d del padre)\n",
                             depth, dx, integrated ? "integrado" : "3D", hMax, dt, allowed, ratio);
    L.sim = std::make_unique<ApicFluid>();
    if (!L.sim->init(m_dev, c)) { L.sim.reset(); return false; }
    // BORN KNOWING ITS REST LEVEL, the rain and the current climate: it must not depend on the source loop
    // of `step` running before its first step (with rest unset, `relaxTo` would copy the parent's HEIGHT
    // on land too).
    L.sim->setSources(m_rain, m_evap, (float)(m_cfg.restY - yb), nullptr, 0);
    if (m_wxN > 0) L.sim->setWeatherMap(m_wxCells.data(), m_wxN, glm::vec2((float)(m_wxOrigin.x - r.x0), (float)(m_wxOrigin.y - r.z0)), (float)m_wxCell);
    L.parent = parent; L.depth = depth; L.ratio = ratio; L.rect = { r.x0, r.z0, r.x0 + nx * dx, r.z0 + nz * dx };
    L.originSea = glm::dvec2(r.x0, r.z0); L.y0Init = yb; L.dx = dx; L.surfStale = 0;
    L.seaT0 = std::numeric_limits<double>::quiet_NaN();
    L.loop = {}; L.surf.clear(); L.vel.clear(); L.flags.clear(); L.drawSurf.clear(); L.drawMask.clear(); L.children.clear(); L.rbNext = 0; L.stepsDone = 0;
    // (Tall cells use the default compression gain; see docs/history/2026-11-27-liquid-levels-changes.md)
    L.needsSeed = parent >= 0;
    if (parent < 0) L.sim->setInflowColumns((float)(m_cfg.rootBandM > 0.0 ? m_cfg.rootBandM : m_cfg.bandCells * dx));   // la raíz: el estado del mar
    return true;
}

void LiquidLevels::wireInflow(int i) {
    Level& L = m_levels[(size_t)i];
    if (L.parent < 0 || !L.sim) return;
    const Level& P = m_levels[(size_t)L.parent];
    ApicFluid::Inflow in;
    in.width = (float)(m_cfg.bandCells * L.dx);
    in.offset = glm::vec2((float)(L.originSea.x - P.originSea.x), (float)(L.originSea.y - P.originSea.y));
    in.yOffset = (float)(y0(L) - y0(P));
    in.scale = 1.0f;
    L.sim->setInflow(P.sim.get(), in);
}

void LiquidLevels::setRootColumns(const std::vector<float>& eta, const std::vector<glm::vec3>& vel, double targetMeanY) {
    if (!ready()) return;
    m_levels[0].sim->updateInflowColumns(eta, vel);
    m_rootTargetY = targetMeanY; m_haveRootTarget = true;
}

void LiquidLevels::setLayout(RHI::Context* ctx, const std::vector<std::vector<Rect>>& rects) {
    if (!ready()) return;
    // `HARUKA_LIQUID_TRACE=1` (diagnóstico): cada disposición nueva, al log (¿cuántas veces se replanifica, p. ej. al girar la cámara?).
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
    if (s_trace) {
        size_t n = 0; for (const auto& r : rects) n += r.size();
        std::printf("[LiquidLevels] disposicion nueva: %zu profundidades, %zu rectangulos:", rects.size(), n);
        for (size_t L = 0; L < rects.size(); ++L) for (const Rect& r : rects[L]) std::printf(" L%zu[%.0f,%.0f]x[%.0f,%.0f]", L, r.x0, r.x1, r.z0, r.z1);
        std::printf("\n");
    }
    // A la espera del próximo paso de la raíz si hay uno a medias (sus operaciones nombran niveles por índice).
    if (m_qPos < m_queue.size()) { m_pendingLayout = rects; m_hasPendingLayout = true; return; }
    applyLayout(ctx, rects);
}

bool LiquidLevels::replan(RHI::Context* ctx, const std::vector<Need>& needs, double frameDt, int nyPerLevel) {
    if (!ready()) return false;
    // With the root's cost measured, the forecast is in real ms: the budget WITHOUT the loop's scale (which
    // drifts while the layout does not change). Before measuring, the scale.
    const long budget = m_nsPerCell[0] > 0.0 ? (long)(m_cfg.budgetMs * 1e6 / kNsPerCellStep * std::max(m_dtRoot / std::max(frameDt, 1e-4), 1.0))
                                             : cellBudget(frameDt);
    // LO QUE CUESTA CADA NIVEL, MEDIDO (`m_nsPerCell`): una celda fina cuesta más que una de la raíz y el modelo uniforme se quedaba
    // corto (preveía 558 k celdas·paso en 690 k y medía 5,4 ms en 5). Sin medida aún, la del más hondo medido (o 1).
    double w[kMaxDepths]; double last = 1.0;
    double dumpBase[kMaxDepths]{}, dumpSteps[kMaxDepths]{}, dumpDraw[kMaxDepths]{};   // (para `HARUKA_LIQUID_NEEDS_DUMP`: de qué sale cada peso)
    for (int d = 0; d < kMaxDepths; ++d) { if (m_nsPerCell[d] > 0.0) last = m_nsPerCell[d] / kNsPerCellStep; w[d] = last; }
    // LOS NIVELES INTEGRADOS: una celda de un nivel cuesta lo de su fracción efectiva (`effectiveCells`), medida en los
    // niveles de esa profundidad que hay ahora (un nivel nuevo se prevé como los de su profundidad; sin ninguno, todo 3D).
    for (int d = 0; d < kMaxDepths; ++d) {
        double eff = 0.0, all = 0.0;
        for (const Level& L : m_levels) {
            if (!L.sim || std::min(L.depth, kLastDepth) != d) continue;
            const auto& c = L.sim->config();
            eff += effectiveCells(*L.sim); all += (double)c.nx * c.ny * c.nz;
        }
        if (all > 0.0) w[d] *= eff / all;
    }
    // STEPS PER ROOT STEP: a level takes `ratio` steps per parent step and many integrated ones run at ×1
    // (their step is set by the long wave), so 2^depth overcharges deep levels. Use what is MEASURED in
    // the current levels (product of `ratio` to the root; the largest at that depth); with none, the
    // deepest measured × 2 per level (conservative). The budget loop corrects any excess. See docs/history/2026-11-27-liquid-levels-changes.md
    {
        double steps[kMaxDepths]{};
        for (const Level& L : m_levels) {
            if (!L.sim) continue;
            double st = 1.0;
            for (const Level* q = &L; q->parent >= 0; q = &m_levels[(size_t)q->parent]) st *= std::max(q->ratio, 1);
            const int d = std::min(L.depth, kLastDepth);
            steps[d] = std::max(steps[d], st);
        }
        double prev = 1.0;
        for (int d = 0; d < kMaxDepths; ++d) {
            if (!(steps[d] > 0.0)) steps[d] = d == 0 ? 1.0 : 2.0 * prev;
            prev = steps[d];
            dumpBase[d] = w[d]; dumpSteps[d] = steps[d];
            w[d] *= steps[d] / std::pow(2.0, (double)d);
        }
        // EL DIBUJO (27-11): cada columna se dibuja cada FRAME (campo + extracción + malla) — en un nivel integrado cuesta más que su paso.
        // Sin contarlo, el plan llenaba 1,4 × 1,1 km de columnas de 1,92 m (289 k): la malla llegaba al tope de vértices (se perdía el agua
        // cercana) y el frame a 45 ms con la física "dentro" del presupuesto. En las unidades de `planCells` (celdas·paso por paso de la
        // raíz): ns por columna · frames por paso de la raíz / (ny · 2^d). Sin medida en una profundidad, la de la última medida.
        const double framesPerRoot = std::max(m_dtRoot / std::max(frameDt, 1e-4), 1.0);
        double lastDraw = 0.0;
        for (int d = 0; d < kMaxDepths; ++d) {
            if (m_nsDrawPerCol[d] > 0.0) lastDraw = m_nsDrawPerCol[d];
            const double nsCol = m_nsDrawPerCol[d] > 0.0 ? m_nsDrawPerCol[d] : lastDraw;
            dumpDraw[d] = nsCol * framesPerRoot / ((double)std::max(nyPerLevel, 1) * std::pow(2.0, (double)d)) / kNsPerCellStep;
            w[d] += dumpDraw[d];
        }
    }
    // Se planifica DENTRO del margen de crecer (`kGrowFrac`): llenando hasta el presupuesto entero, ningún plan con un nivel más cabía en
    // el margen y la disposición quedaba congelada en la primera (22-11, tras exigir que añadir un nivel sea crecer).
    // `HARUKA_LIQUID_NEEDS_DUMP=<fichero>` (diagnóstico 27-11): las necesidades y el presupuesto de UNA replanificación, para medir `plan` fuera del juego.
    if (const char* dump = std::getenv("HARUKA_LIQUID_NEEDS_DUMP")) {
        // (05-12) CADA replanificación, sobrescrita: la última es la del final de la partida (antes solo la 21.ª, que podía ser antes del barco).
        // Línea 3: por profundidad, el peso medido por celda (ns/27, ×fracción integrada), los pasos por paso de la raíz y lo del dibujo.
        if (FILE* fo = std::fopen(dump, "w")) {
            std::fprintf(fo, "root %.17g %.17g %.17g %.17g dxRoot %.17g maxLevels %d band %d ny %d max %ld\n", m_levels[0].rect.x0, m_levels[0].rect.z0,
                         m_levels[0].rect.x1, m_levels[0].rect.z1, m_cfg.dxRoot, m_cfg.maxLevels, m_cfg.bandCells, nyPerLevel, (long)(kGrowFrac * (double)budget));
            for (int d = 0; d < kMaxDepths; ++d) std::fprintf(fo, "%.17g ", w[d]);
            std::fprintf(fo, "\n");
            std::fprintf(fo, "partes budget %ld msGPU %.4f dtRoot %.6g frameDt %.6g\n", budget, lastMs(), m_dtRoot, frameDt);
            for (int d = 0; d < kMaxDepths; ++d) std::fprintf(fo, "%.6g %.6g %.6g\n", dumpBase[d], dumpSteps[d], dumpDraw[d]);
            for (const Need& n : needs) std::fprintf(fo, "%.17g %.17g %.17g %.17g %d\n", n.center.x, n.center.y, n.radius, n.wantDx, n.priority);
            std::fclose(fo);
        }
    }
    const auto cand = plan(needs, m_levels[0].rect, m_cfg.dxRoot, m_cfg.maxLevels, m_cfg.bandCells, nyPerLevel, (long)(kGrowFrac * (double)budget), w);
    // Lo de ahora (o lo que espera a aplicarse), por profundidad.
    std::vector<std::vector<Rect>> cur;
    if (m_hasPendingLayout) cur = m_pendingLayout;
    else {
        for (const Level& L : m_levels) {
            if (!L.sim) continue;
            if ((int)cur.size() <= L.depth) cur.resize((size_t)L.depth + 1);
            cur[(size_t)L.depth].push_back(L.rect);
        }
    }
    auto same = [](const std::vector<std::vector<Rect>>& a, const std::vector<std::vector<Rect>>& b) {
        if (a.size() != b.size()) return false;
        for (size_t L = 0; L < a.size(); ++L) {
            if (a[L].size() != b[L].size()) return false;
            for (size_t i = 0; i < a[L].size(); ++i)
                if (std::abs(a[L][i].x0 - b[L][i].x0) > 1e-6 || std::abs(a[L][i].z0 - b[L][i].z0) > 1e-6 || std::abs(a[L][i].x1 - b[L][i].x1) > 1e-6
                    || std::abs(a[L][i].z1 - b[L][i].z1) > 1e-6) return false;
        }
        return true;
    };
    if (same(cand, cur)) return false;
    const long cc = planCells(cand, m_cfg.dxRoot, nyPerLevel, w), cn = planCells(cur, m_cfg.dxRoot, nyPerLevel, w);
    // AÑADIR O QUITAR UN NIVEL ES CRECER O RECORTAR (22-11), aunque el coste casi no cambie: con el plan lleno (~92 % del presupuesto) los
    // pesos medidos (`w`, ±10-20 % de un plan a otro) metían o sacaban el último rectángulo cada segundo, y como el coste cambiaba < 10 %
    // pasaba como "se mueve" — en el juego, 20-57 disposiciones en 80 s quieto, recreando niveles. Ahora pasa por las histéresis de crecer
    // (`kGrowFrac`) y recortar (`kOverWindows`); "se mueve" es solo con los mismos rectángulos.
    size_t nCand = 0, nCur = 0;
    for (const auto& r : cand) nCand += r.size();
    for (const auto& r : cur) nCur += r.size();
    const bool grows = (double)cc > 1.1 * (double)cn || (nCand > nCur && cc > cn);
    const bool shrinks = !grows && ((double)cc < 0.9 * (double)cn || (nCand < nCur && cc < cn));
    if (grows && (double)cc > kGrowFrac * (double)budget) return false;   // cabe, pero justo: se queda como está
    // MOVER SOLO SI SIRVE MEJOR (22-11): lo que solo se mueve pasa si cubre MÁS de lo pedido (por prioridad, con la celda que pide cada
    // necesidad). Las de los bordes de una zona cambian con la fase de la ola y el plan estiraba y encogía el rectángulo cada segundo (en el
    // juego, 24 disposiciones en 80 s con el mismo número de rectángulos; más de `kMoveCells` celdas del padre = nivel recreado).
    if (!grows && !shrinks) {
        auto covered = [&](const std::vector<std::vector<Rect>>& lay) {
            long sc = 0;
            for (const Need& nd : needs)
                for (size_t L = 0; L < lay.size() && L < (size_t)m_cfg.maxLevels; ++L) {
                    if (m_cfg.dxRoot / std::pow(2.0, (double)L) > nd.wantDx * (1.0 + 1e-6)) continue;   // celda más gruesa que la pedida
                    bool in = false;
                    for (const Rect& r : lay[L]) if (nd.center.x >= r.x0 && nd.center.x <= r.x1 && nd.center.y >= r.z0 && nd.center.y <= r.z1) { in = true; break; }
                    if (in) { sc += std::max(nd.priority, 1); break; }
                }
            return sc;
        };
        if (covered(cand) <= covered(cur)) return false;
    }
    if (shrinks && m_overWindows < kOverWindows) return false;           // no se ha pasado de verdad: no recorta
    static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;   // diagnóstico: por qué cambia
    if (s_trace) std::printf("[LiquidLevels] replan: %zu necesidades · presupuesto %ld · ahora %ld · nuevo %ld (%s) · w %.3f %.3f %.3f\n", needs.size(), budget, cn, cc,
                             grows ? "crece" : shrinks ? "recorta" : "se mueve", w[0], w[1], w[2]);
    setLayout(ctx, cand);
    if (shrinks) m_overWindows = 0;
    return true;
}

const char* LiquidLevels::drawScopeName(int depth) { return kDrawScope[std::clamp(depth, 0, kLastDepth)]; }

double LiquidLevels::opMs(const Level& L) const {
    const auto& c = L.sim->config();
    const int d = std::min(L.depth, kLastDepth);
    const double ns = (m_nsPerCell[d] > 0.0 ? m_nsPerCell[d] : kNsPerCellStep) + (L.sim->sortsNextStep() ? m_nsSortPerCell[d] : 0.0);
    return effectiveCells(*L.sim) * ns * 1e-6;
}

double LiquidLevels::effectiveCells(const ApicFluid& f) {
    const auto& c = f.config();
    return c.integratedOnly ? (double)c.nx * c.nz * kIntColumnCells : (double)c.nx * c.ny * c.nz;
}

std::vector<LiquidLevels::Need> LiquidLevels::gpuNeeds() const {
    // Por bloques de 4×4 columnas de cada nivel (que no tenga ya un hijo encima): si alguna pide un nivel más fino, una petición del
    // bloque con la celda de la mitad. La prioridad, la de la rotura (lo que no se resuelve suele ser eso).
    std::vector<Need> out;
    for (const Level& L : m_levels) {
        if (!L.sim || L.flags.empty() || L.depth + 1 >= m_cfg.maxLevels) continue;
        const auto& c = L.sim->config();
        if (L.flags.size() < (size_t)c.nx * c.nz) continue;
        constexpr int B = 4;
        for (int bk = 0; bk < c.nz; bk += B) for (int bi = 0; bi < c.nx; bi += B) {
            int n = 0;
            for (int k = bk; k < std::min(bk + B, c.nz); ++k) for (int i = bi; i < std::min(bi + B, c.nx); ++i)
                if (((int)(L.flags[(size_t)k * c.nx + i] + 0.5f) & 1) != 0) ++n;
            if (!n) continue;
            const double xs = L.originSea.x + (bi + 0.5 * B) * L.dx, zs = L.originSea.y + (bk + 0.5 * B) * L.dx;
            out.push_back({ glm::dvec2(xs, zs), 0.75 * B * L.dx, 0.5 * L.dx, 3 });
        }
    }
    return out;
}

void LiquidLevels::applyLayout(RHI::Context* ctx, const std::vector<std::vector<Rect>>& rects) {
    // Lo que ya hay por nivel; se casa cada rectángulo pedido con uno igual (o casi: menos de `kMoveCells` celdas del padre).
    constexpr double kMoveCells = 4.0;
    std::vector<Level> old;
    for (size_t i = 1; i < m_levels.size(); ++i) old.push_back(std::move(m_levels[i]));
    m_levels.resize(1);
    m_levels[0].children.clear();
    std::vector<int> prevIdx;   // índice en `m_levels` de los rectángulos del nivel anterior (para buscar el padre)
    prevIdx.push_back(0);
    for (size_t L = 1; L < rects.size() && (int)L < m_cfg.maxLevels; ++L) {
        const double dxP = m_cfg.dxRoot / std::pow(2.0, (double)L - 1);
        std::vector<int> cur;
        for (const Rect& r : rects[L]) {
            // El padre: el del nivel de arriba que lo contiene.
            int parent = -1;
            for (int pi : prevIdx) {
                const Rect& pr = m_levels[(size_t)pi].rect;
                if (r.x0 >= pr.x0 - 1e-6 && r.x1 <= pr.x1 + 1e-6 && r.z0 >= pr.z0 - 1e-6 && r.z1 <= pr.z1 + 1e-6) { parent = pi; break; }
            }
            if (parent < 0) continue;
            // ¿Uno de antes que sirva tal cual?
            int reuse = -1;
            for (size_t o = 0; o < old.size(); ++o) {
                if (!old[o].sim || old[o].depth != (int)L) continue;
                const Rect& a = old[o].rect;
                if (std::abs(a.x0 - r.x0) < kMoveCells * dxP * 0.5 && std::abs(a.z0 - r.z0) < kMoveCells * dxP * 0.5
                    && std::abs(a.w() - r.w()) < 1e-6 && std::abs(a.h() - r.h()) < 1e-6) { reuse = (int)o; break; }
            }
            Level lv;
            if (reuse >= 0) {
                lv = std::move(old[(size_t)reuse]); lv.parent = parent; lv.children.clear();
                // ⚠️ MOVER NO VACÍA LOS HANDLES (21-11, cuelgue de GPU en `LiquidLevelsBudget`): `rb`/`fence` son POD y se COPIAN; el
                // bucle de abajo destruía los `rb` del viejo = los del reutilizado → handles reciclados por otro buffer más pequeño →
                // copyBuffer de la superficie escribía fuera → page fault del CP (amdgpu) y la sesión de Plasma al suelo.
                Level& o = old[(size_t)reuse];
                o.fence[0] = o.fence[1] = {}; o.rbBytes = 0;
            }
            else if (!makeLevel(lv, parent, r, (int)L)) continue;   // nuevo (o movido): sembrado del de debajo en su primer paso
            m_levels.push_back(std::move(lv));
            const int idx = (int)m_levels.size() - 1;
            m_levels[(size_t)parent].children.push_back(idx);
            cur.push_back(idx);
        }
        prevIdx = cur;
        if (cur.empty()) break;
    }
    for (Level& o : old) {
        if (ctx) for (auto& f : o.fence) if (RHI::valid(f)) ctx->deleteFence(f);
    }
    for (size_t i = 1; i < m_levels.size(); ++i) wireInflow((int)i);
}

void LiquidLevels::setBodyAccel(const glm::vec3& a) {
    for (Level& L : m_levels) if (L.sim) L.sim->setBodyAccel(a);
}

void LiquidLevels::setForcing(const glm::vec2& windStress, const std::vector<ApicFluid::Sphere>& spheresSea, const std::vector<HullSea>& hullsSea) {
    m_windStress = windStress; m_spheresSea = spheresSea; m_hullsSea = hullsSea;
}

void LiquidLevels::setSources(float rain, float evap, const std::vector<glm::vec4>& sourcesSea) {
    m_rain = rain; m_evap = evap; m_sourcesSea = sourcesSea;
}

void LiquidLevels::setVortices(const std::vector<glm::vec4>& vortSea, float reachCores) {
    m_vortSea = vortSea; m_vortReach = reachCores;
}

void LiquidLevels::setWeatherMap(const std::vector<glm::vec4>& cells, int n, const glm::dvec2& originSea, double cell) {
    const bool ok = n > 0 && (size_t)(n * n) <= cells.size() && cell > 0.0;
    m_wxCells = ok ? cells : std::vector<glm::vec4>{};
    m_wxN = ok ? n : 0; m_wxOrigin = originSea; m_wxCell = cell;
}

void LiquidLevels::pollSurfaces(RHI::Context* ctx) {
    for (Level& L : m_levels) {
        if (!L.sim) continue;
        const size_t n = (size_t)L.sim->config().nx * L.sim->config().nz, cells = n * (size_t)L.sim->config().ny;
        const size_t bytes = 6 * n * sizeof(float), bytesP = (6 * n + 2 * cells) * sizeof(float);
        for (int s = 0; s < 2; ++s) {
            if (!RHI::valid(L.fence[s]) || !ctx->waitFence(L.fence[s], 0)) continue;
            ctx->deleteFence(L.fence[s]); L.fence[s] = {};
            if (L.surfStale > 0) { --L.surfStale; L.pres.clear(); L.types.clear(); continue; }   // copiada antes de un desplazamiento de la rejilla: otra y local
            if (L.rbBytes == bytesP) if (const float* e = (const float*)m_dev->mappedData(L.rb[s])) {
                const float k = L.sim->pressureScale();
                L.pres.resize(cells); L.types.resize(cells);
                for (size_t c = 0; c < cells; ++c) L.pres[c] = e[6 * n + c] * k;
                std::memcpy(L.types.data(), e + 6 * n + cells, cells * sizeof(uint32_t));
            }
            if (L.rbBytes == bytes) { L.pres.clear(); L.types.clear(); }
            if (L.rbBytes == bytes || L.rbBytes == bytesP) if (const float* e = (const float*)m_dev->mappedData(L.rb[s])) {
                // [cota | velocidad x | velocidad z | banderas] (ver `step`): la velocidad, intercalada.
                L.surf.assign(e, e + n);
                L.vel.resize(2 * n);
                for (size_t q = 0; q < n; ++q) { L.vel[2 * q] = e[n + q]; L.vel[2 * q + 1] = e[2 * n + q]; }
                L.flags.assign(e + 3 * n, e + 4 * n);
                L.drawSurf.assign(e + 4 * n, e + 5 * n);
                L.drawMask.assign(e + 5 * n, e + 6 * n);
                static const bool s_trace = std::getenv("HARUKA_LIQUID_TRACE") != nullptr;
                if (s_trace && !L.birthLogged && L.parent >= 0) {
                    // EL AGUA CON LA QUE NACE (27-11): la suya en tierra frente a la del padre en el mismo rectángulo (su última lectura).
                    L.birthLogged = true;
                    const auto& c = L.sim->config();
                    const double restL = m_cfg.restY - y0(L);
                    double v = 0.0, hMax = 0.0;
                    for (size_t q = 0; q < n; ++q) if ((double)c.bed[q] > restL) {
                        const double h = std::max((double)L.surf[q] - (double)c.bed[q], 0.0);
                        v += h * L.dx * L.dx; hMax = std::max(hMax, h);
                    }
                    const Level& P = m_levels[(size_t)L.parent];
                    double vp = 0.0, hpMax = 0.0;
                    if (P.sim && !P.surf.empty()) {
                        const auto& pc = P.sim->config();
                        const double restP = m_cfg.restY - y0(P);
                        for (int k = 0; k < pc.nz; ++k) for (int i = 0; i < pc.nx; ++i) {
                            const double xs = P.originSea.x + (i + 0.5) * P.dx, zs = P.originSea.y + (k + 0.5) * P.dx;
                            if (xs < L.rect.x0 || xs > L.rect.x1 || zs < L.rect.z0 || zs > L.rect.z1) continue;
                            const size_t q = (size_t)k * pc.nx + i;
                            if ((double)pc.bed[q] <= restP) continue;
                            const double h = std::max((double)P.surf[q] - (double)pc.bed[q], 0.0);
                            vp += h * P.dx * P.dx; hpMax = std::max(hpMax, h);
                        }
                    }
                    std::printf("[LiquidLevels] traza nace L%d (%.1f m): tras %d pasos, %.3g m3 en tierra (max %.2f m) · su padre ahi %.3g m3 (max %.2f m)\n",
                                L.depth, L.dx, L.stepsDone, v, hMax, vp, hpMax);
                }
            }
        }
    }
}

void LiquidLevels::driveLevelLoops(double dt) {
    auto interiorMean = [&](const Level& L, double& mean) {
        const auto& c = L.sim->config();
        const int b = (L.parent < 0 && m_cfg.rootBandM > 0.0) ? (int)std::ceil(m_cfg.rootBandM / L.dx) + 1 : m_cfg.bandCells + 1;
        // SOLO EL MAR (27-11): columnas con el lecho bajo el reposo. El agua de lluvia en tierra en pendiente no tiene "un nivel" — su cota
        // media son alturas del terreno, y el lazo metía agua para alcanzarla: una inundación que crecía 6× más deprisa que la lluvia.
        const double restL = m_cfg.restY - y0(L);
        double s = 0.0; int n = 0;
        for (int k = b; k < c.nz - b; ++k) for (int i = b; i < c.nx - b; ++i) {
            const size_t q = (size_t)k * c.nx + i;
            if (q < L.surf.size() && L.surf[q] > c.bed[q] + c.dx && (double)c.bed[q] < restL) { s += L.surf[q]; ++n; }
        }
        if (!n) return false;
        mean = s / n + y0(L);
        return true;
    };
    for (size_t i = 0; i < m_levels.size(); ++i) {
        Level& L = m_levels[i];
        static const bool s_why = std::getenv("LVL_LOOPDIAG") != nullptr;
        static int s_whyN = 0;
        if (!L.sim || L.surf.empty()) { if (s_why && L.parent >= 0 && (++s_whyN % 60) == 0) std::printf("      [lazo L%zu] sin superficie leída (paso %d)\n", i, L.stepsDone); continue; }
        double mine = 0.0;
        if (!interiorMean(L, mine)) { if (s_why && L.parent >= 0 && (++s_whyN % 60) == 0) std::printf("      [lazo L%zu] sin columnas mojadas en el interior (paso %d)\n", i, L.stepsDone); continue; }
        if (L.parent < 0) {
            if (m_haveRootTarget) L.loop.drive(*L.sim, mine - m_rootTargetY, dt);
            continue;
        }
        // Un hijo lleva el nivel de su padre ALREDEDOR de él: un anillo de `kRingCells` celdas del padre justo fuera del hijo, donde el padre
        // es el dueño. ⚠️ Dentro no (21-11, `LiquidLevelsIntegratedRoot`: el hijo −14 mm): ahí el RETORNO (`returnToParent`) pone en el
        // padre la cota del hijo, y el lazo comparaba al hijo consigo mismo — su nivel derivaba sin que nada lo corrigiera.
        constexpr int kRingCells = 2;
        const Level& P = m_levels[(size_t)L.parent];
        if (P.surf.empty()) continue;
        const auto& pc = P.sim->config();
        const int ci0 = (int)std::floor((L.rect.x0 - P.originSea.x) / P.dx + 1e-6), ci1 = (int)std::ceil((L.rect.x1 - P.originSea.x) / P.dx - 1e-6);
        const int ck0 = (int)std::floor((L.rect.z0 - P.originSea.y) / P.dx + 1e-6), ck1 = (int)std::ceil((L.rect.z1 - P.originSea.y) / P.dx - 1e-6);
        double s = 0.0; int n = 0;
        for (int pk = ck0 - kRingCells; pk < ck1 + kRingCells; ++pk) for (int pi = ci0 - kRingCells; pi < ci1 + kRingCells; ++pi) {
            if (pi < 0 || pk < 0 || pi >= pc.nx || pk >= pc.nz) continue;
            if (pi >= ci0 && pi < ci1 && pk >= ck0 && pk < ck1) continue;   // dentro del hijo: no
            const size_t q = (size_t)pk * pc.nx + pi;
            if (q < P.surf.size() && P.surf[q] > pc.bed[q] + 1e-3 && (double)pc.bed[q] < m_cfg.restY - y0(P)) { s += P.surf[q]; ++n; }   // (solo mar)
        }
        // EL ASENTAMIENTO DE UN NIVEL 3D RECIÉN SEMBRADO (21-11): nace unos cm alto y con el lazo de siempre (válvula 5/20 s) tardaba decenas
        // de segundos — un escalón con su padre en cada costura, y los niveles se recolocan a menudo. Los primeros `kSettleS`, la válvula
        // 5× más rápida (1/4 s); después, la de siempre.
        {
            constexpr double kSettleS = 8.0;
            const bool young = (double)L.stepsDone * (double)L.sim->config().dt < kSettleS;
            // AL RITMO DEL TIEMPO DE CRUCE DEL NIVEL (22-11): la válvula actúa en el borde y el interior se entera cuando la onda de gravedad lo
            // cruza (media anchura / √(g·h)); con 1 s fijo y el error filtrado a 5 s, el hijo de `LiquidLevelsIntegratedGameLike` (92 m, 13 m
            // de fondo: ~4 s) nacía +0,29 m alto y la válvula seguía sacando hasta −0,42 m. El filtro del error, la válvula y su integral, con él.
            double hs = 0.0; int hn = 0;
            const auto& lc = L.sim->config();
            for (size_t q = 0; q < L.surf.size() && q < lc.bed.size(); ++q) if (L.surf[q] > lc.bed[q]) { hs += L.surf[q] - std::max((double)lc.bed[q], -1e4); ++hn; }
            const double hMean = hn ? hs / hn : 1.0, halfW = 0.5 * std::min(L.rect.w(), L.rect.h());
            const double tYoung = std::clamp(halfW / std::sqrt(9.81 * std::max(hMean, 0.5)), 1.0, 5.0);
            L.loop.valveTauS = young ? tYoung : 5.0; L.loop.valveTiS = young ? 4.0 * tYoung : 20.0;
            L.loop.massTauS = young ? tYoung : 5.0;
            static const bool s_noFreeze = std::getenv("LVL_NOFREEZE") != nullptr;   // diagnóstico: con integral en el asentamiento
            L.loop.freezeIntegral = young && !s_noFreeze;   // sin cargar el integral con el transitorio del arranque (ver `LevelLoop::freezeIntegral`)
        }
        static const bool s_noLoop = std::getenv("LVL_NOLOOP") != nullptr;   // diagnóstico: los hijos sin lazo de nivel (la fuente sin tapar)
        if (n && !s_noLoop) L.loop.drive(*L.sim, mine - (s / n + y0(P)), dt);
        else if (std::getenv("LVL_LOOPDIAG")) std::printf("      [lazo L%zu] sin anillo del padre (paso %d)\n", i, L.stepsDone);
        static const bool s_loopDiag = std::getenv("LVL_LOOPDIAG") != nullptr;   // diagnóstico: el lazo de cada hijo cada ~80 pasos
        static std::vector<int> s_lastDiag;
        if (s_lastDiag.size() < m_levels.size()) s_lastDiag.resize(m_levels.size(), -1);
        static const int s_diagEvery = std::getenv("LVL_LOOPDIAG_N") ? std::max(1, std::atoi(std::getenv("LVL_LOOPDIAG_N"))) : 80;   // (pasos entre trazas)
        const bool diagNow = s_loopDiag && n && L.stepsDone / s_diagEvery != s_lastDiag[i];
        if (diagNow) s_lastDiag[i] = L.stepsDone / s_diagEvery;
        if (diagNow)
            std::printf("      [lazo L%zu] t %.1f s: hijo %+.4f, anillo del padre %+.4f (n %d), err %+.4f, massRate %+.5f m/s, integral %+.4f\n", i,
                        (double)L.stepsDone * L.sim->config().dt, mine, s / n + y0(P), n, mine - (s / n + y0(P)), L.loop.massRate, L.loop.massInteg);
        // (Sin lecturas de partículas ni contadores aquí: abren y cierran frames propios DENTRO del del motor y lo rompían — 22-11, el hijo
        // de `LiquidLevelsIntegratedGameLike` subía a +22 m solo con el diagnóstico puesto.)
    }
}

void LiquidLevels::measureBudget() {
    // Los pasos van a RÁFAGAS (la raíz da uno cada varios frames y entonces todos sus hijos): se suman los ms de cada frame MEDIDO una sola
    // vez (`gpuScopesFrame`) y se reparten entre los frames que han pasado — el coste MEDIO por frame. Cada ~0,5 s se decide.
    if (!m_dev) return;
    ++m_budgetFrames;
    const uint64_t id = m_dev->gpuScopesFrame();
    if (id != 0 && id != m_lastScopeFrame) {
        m_lastScopeFrame = id;
        // El reordenado (`pase.orden`, dentro del tramo del nivel que lo hace: va justo detrás en la lista) se cuenta aparte — solo
        // le toca a un paso de cada `sortEvery` y, metido en la media, el que lo hace se quedaba corto (picos de 7,9 ms en 7,5).
        // Y lo que añade es el paso ENTERO que reordena menos uno normal: también le encarece el g2p (0,69 → 1,39 ms en L2).
        struct StepMs { int d; double ms; bool sort; };
        std::vector<StepMs> steps;
        double drawMs[kMaxDepths]{}; bool drawSeen[kMaxDepths]{};
        for (const auto& sc : m_dev->gpuScopes()) {
            bool lvl = false;
            for (int d = 0; d < kMaxDepths; ++d) if (sc.name == kLevelScope[d]) { m_budgetMsAcc += sc.ms; steps.push_back({ d, sc.ms, false }); lvl = true; }
            for (int d = 0; d < kMaxDepths && !lvl; ++d) if (sc.name == kDrawScope[d]) { m_budgetMsAcc += sc.ms; drawMs[d] += sc.ms; drawSeen[d] = lvl = true; }
            if (!lvl && !steps.empty() && sc.name == "pase.orden") steps.back().sort = true;
        }
        // EL DIBUJO, por columna y FRAME (no por paso: se dibuja cada frame): ns por columna de los niveles de esa profundidad.
        for (int d = 0; d < kMaxDepths; ++d) {
            if (!drawSeen[d]) continue;
            double cols = 0.0;
            for (const Level& L : m_levels) if (L.sim && std::min(L.depth, kLastDepth) == d) cols += (double)L.sim->config().nx * L.sim->config().nz;
            if (cols <= 0.0) continue;
            const double ns = drawMs[d] / cols * 1e6;
            m_nsDrawPerCol[d] = m_nsDrawPerCol[d] > 0.0 ? 0.8 * m_nsDrawPerCol[d] + 0.2 * ns : ns;
        }
        double ms[kMaxDepths]{}, msSort[kMaxDepths]{}; int n[kMaxDepths]{}, nSort[kMaxDepths]{};
        for (const StepMs& s : steps) { if (s.sort) { msSort[s.d] += s.ms; ++nSort[s.d]; } else { ms[s.d] += s.ms; ++n[s.d]; } }
        // Cada tramo es UN paso de un nivel de esa profundidad: ns por celda con las celdas medias de los de esa profundidad (los
        // de ahora; si la disposición cambió entre grabar y medir, una muestra algo torcida que la media móvil diluye).
        for (int d = 0; d < kMaxDepths; ++d) {
            if (!n[d] && !nSort[d]) continue;
            double cells = 0.0; int k = 0;
            for (const Level& L : m_levels) if (L.sim && std::min(L.depth, kLastDepth) == d) { cells += effectiveCells(*L.sim); ++k; }
            if (!k || cells <= 0.0) continue;
            if (n[d]) {
                const double ns = ms[d] / n[d] / (cells / k) * 1e6;
                m_nsPerCell[d] = m_nsPerCell[d] > 0.0 ? 0.8 * m_nsPerCell[d] + 0.2 * ns : ns;
            }
            if (nSort[d] && m_nsPerCell[d] > 0.0) {
                const double nss = std::max(0.0, msSort[d] / nSort[d] / (cells / k) * 1e6 - m_nsPerCell[d]);
                m_nsSortPerCell[d] = m_nsSortPerCell[d] > 0.0 ? 0.8 * m_nsSortPerCell[d] + 0.2 * nss : nss;
            }
        }
    }
    if (m_budgetFrames < 30) return;
    m_lastMs = m_budgetMsAcc / m_budgetFrames;
    m_budgetScale = budgetStep(m_budgetScale, m_lastMs, m_cfg.budgetMs);
    m_overWindows = m_lastMs > kOverFrac * m_cfg.budgetMs ? m_overWindows + 1 : 0;
    m_budgetMsAcc = 0.0; m_budgetFrames = 0;
}

void LiquidLevels::buildQueue(int i) {
    m_queue.push_back({ 0, i });
    m_qWork += opMs(m_levels[(size_t)i]);
    for (int c : m_levels[(size_t)i].children) {
        for (int r = 0; r < m_levels[(size_t)c].ratio; ++r) buildQueue(c);
        m_queue.push_back({ 1, c });
    }
}

void LiquidLevels::returnToParent(RHI::Context* ctx, int child) {
    const Level& C = m_levels[(size_t)child];
    if (C.parent < 0 || !C.sim) return;
    static const bool s_noReturn = std::getenv("LVL_NORETURN") != nullptr;   // diagnóstico: sin retorno al padre
    if (s_noReturn) return;
    Level& P = m_levels[(size_t)C.parent];
    const auto& cc = C.sim->config();
    // El interior del hijo (sin su banda de entrada, que es del padre) en coordenadas del padre; bajando en dos celdas del padre.
    // ⚠️ UN DUEÑO POR SITIO (22-11): el margen cubre la banda del hijo MÁS lo que alcanza la interpolación del padre (caras trilineales de
    // 1 celda + reparto B-spline de 1,5): con solo banda + 1 celda del hijo, la banda leía caras del padre hechas con partículas que el
    // retorno había relajado al hijo — se copiaban el uno al otro y un flujo medio se sostenía solo (`LiquidLevelsSeaWaves` 3D: corriente
    // de −0,31/+0,22 m/s a media profundidad y cúpula de +5 cm; sin retorno, ±0,02 m/s y plano).
    static const bool s_oldMargin = std::getenv("LVL_RET_MARGIN_OLD") != nullptr;   // diagnostics: the older margin
    const double m = s_oldMargin ? (m_cfg.bandCells + 1) * C.dx : m_cfg.bandCells * C.dx + 3.0 * P.dx;
    const double ox = C.originSea.x - P.originSea.x, oz = C.originSea.y - P.originSea.y;
    const glm::vec4 rect((float)(ox + m), (float)(ox + cc.nx * C.dx - m), (float)(oz + m), (float)(oz + cc.nz * C.dx - m));
    static const bool s_retNoSea = std::getenv("LVL_RET_NOSEA") != nullptr;   // diagnóstico: el retorno sin quitar las olas del hijo
    // (on land the return does not touch the parent: see `fluid_relax_to`; `LVL_LAND_RETURN=1` = it does, to compare)
    static const bool s_landReturn = std::getenv("LVL_LAND_RETURN") != nullptr;
    P.sim->relaxTo(ctx, *C.sim, glm::vec2((float)-ox, (float)-oz), (float)(y0(P) - y0(C)), rect, (float)(2.0 * P.dx), 1.0f, s_retNoSea ? 0 : -1,
                   !s_landReturn);
}

void LiquidLevels::step(RHI::Context* ctx, double frameDt) {
    if (!ready() || !ctx) return;
    measureBudget();
    pollSurfaces(ctx);
    driveLevelLoops(frameDt);
    // EL FONDO DE CADA REJILLA SIGUE A SU SUPERFICIE (celdas altas: "todo tiene que ser móvil"), y la entrada de cada hijo con él.
    for (Level& L : m_levels) {
        if (!L.sim || L.surf.empty() || L.sim->config().tallCellBand <= 0) continue;
        double s = 0.0; int n = 0;
        for (size_t q = 0; q < L.surf.size(); ++q) if (L.surf[q] > L.sim->config().bed[q]) { s += L.surf[q]; ++n; }
        int shifted = 0;
        if (n && (shifted = L.sim->followSurface(s / n, std::max(m_cfg.depthM, 4.0 * L.dx), std::max(m_cfg.followHystRows, 0), ctx)) != 0) {
            static const bool s_diag = std::getenv("LVL_LOOPDIAG") != nullptr;
            if (s_diag) std::printf("      [rejilla L%d] se desplaza %+d filas (superficie media local %.2f, paso %d)\n", L.depth, shifted, s / n, L.stepsDone);
            // La y local cambió: lo leído y lo que está en vuelo es de antes. ⚠️ TAMBIÉN LA COTA DEL DIBUJO (05-12): `LiquidSea::publishOwner` nada
            // con ella (y la consola `ola` la lee) y con `y0` ya movido daba la cota a filas enteras de la de verdad (+24 m al nacer un 3D).
            L.surf.clear(); L.drawSurf.clear(); L.drawMask.clear(); L.pres.clear(); L.types.clear();
            L.surfStale = 2;
        }
    }
    for (size_t i = 1; i < m_levels.size(); ++i) wireInflow((int)i);
    // LAS FUERZAS, una vez por frame (los parámetros de un nivel no se reescriben entre sus pasos: Vulkan). Cada esfera, al nivel
    // más fino que la tiene dentro.
    for (size_t i = 0; i < m_levels.size(); ++i) {
        Level& L = m_levels[i];
        if (!L.sim) continue;
        std::vector<ApicFluid::Sphere> mine;
        for (const auto& s : m_spheresSea) {
            const glm::dvec2 p(s.center.x, s.center.z);
            if (p.x < L.rect.x0 || p.x > L.rect.x1 || p.y < L.rect.z0 || p.y > L.rect.z1) continue;
            bool finer = false;
            for (int c : L.children) { const Rect& r = m_levels[(size_t)c].rect; if (p.x > r.x0 && p.x < r.x1 && p.y > r.z0 && p.y < r.z1) finer = true; }
            if (finer) continue;
            ApicFluid::Sphere q = s;
            q.center = glm::vec3((float)(p.x - L.originSea.x), (float)(s.center.y - y0(L)), (float)(p.y - L.originSea.y));
            mine.push_back(q);
        }
        // LOS CASCOS (05-12): a cada nivel 3D que los resuelve (celda ≤ la suya) y toca su planta — no solo al más fino: el que tenga la
        // presión más fina la da (`LiquidSea`), y los gordos que también lo resuelven lo ven igual (si no, su agua lo atravesaría).
        std::vector<ApicFluid::HullSolid> hulls;
        L.hullIds.clear();
        if (!L.sim->config().integratedOnly)
            for (size_t h = 0; h < m_hullsSea.size(); ++h) {
                const HullSea& hs = m_hullsSea[h];
                if (L.dx > hs.resolveDx * (1.0 + 1e-6)) continue;
                if (hs.footMax.x < L.rect.x0 || hs.footMin.x > L.rect.x1 || hs.footMax.y < L.rect.z0 || hs.footMin.y > L.rect.z1) continue;
                ApicFluid::HullSolid q = hs.solid;
                q.position = glm::vec3((float)(hs.solid.position.x - L.originSea.x), (float)(hs.solid.position.y - y0(L)),
                                       (float)(hs.solid.position.z - L.originSea.y));
                hulls.push_back(q);
                L.hullIds.push_back((int)h);
            }
        L.sim->setForcing(m_windStress / (float)L.dx, mine, hulls);
        {   // EL AGUA DE ARRIBA (27-11): lluvia, evaporación y fuentes, en las coordenadas de este nivel.
            glm::vec4 src[4]; int ns = 0;
            for (const auto& s : m_sourcesSea) {
                if (ns >= 4) break;
                if (s.x + s.z < L.rect.x0 || s.x - s.z > L.rect.x1 || s.y + s.z < L.rect.z0 || s.y - s.z > L.rect.z1) continue;
                src[ns++] = glm::vec4((float)(s.x - L.originSea.x), (float)(s.y - L.originSea.y), s.z, s.w);
            }
            L.sim->setSources(m_rain, m_evap, (float)(m_cfg.restY - y0(L)), src, ns);
            {   // los vórtices que tocan este nivel, en sus coordenadas
                glm::vec4 vv[4]; int nv = 0;
                for (const auto& v : m_vortSea) {
                    if (nv >= 4) break;
                    const double reach = (double)v.z * m_vortReach;
                    if (v.x + reach < L.rect.x0 || v.x - reach > L.rect.x1 || v.y + reach < L.rect.z0 || v.y - reach > L.rect.z1) continue;
                    vv[nv++] = glm::vec4((float)(v.x - L.originSea.x), (float)(v.y - L.originSea.y), v.z, v.w);
                }
                L.sim->setVortices(vv, nv, m_vortReach);
            }
            L.sim->setWeatherMap(m_wxN > 0 ? m_wxCells.data() : nullptr, m_wxN,
                                 glm::vec2((float)(m_wxOrigin.x - L.originSea.x), (float)(m_wxOrigin.y - L.originSea.y)), (float)m_wxCell);
        }
        if (L.parent >= 0 && m_seaCount > 0) {
            const Level& P = m_levels[(size_t)L.parent];
            const bool li = L.sim->config().integratedOnly, pi = P.sim && P.sim->config().integratedOnly;
            // LA HORA DE SU ESTADO (22-11, ver `lib/sea_waves.glsl`): la raíz fija la suya la primera vez (va con el reloj); cada hijo, al
            // primer uso, la de la raíz más lo que la raíz lleva simulado de más que él (nacen en sincronía, entre pasos de raíz).
            const Level& R = m_levels[0];
            if (!std::isfinite(m_rootSeaT0) && R.sim) m_rootSeaT0 = m_seaT - R.sim->simTime();
            if (!std::isfinite(L.seaT0)) L.seaT0 = m_rootSeaT0 + (R.sim ? R.sim->simTime() : 0.0) - L.sim->simTime();
            L.sim->setSeaWaves(m_seaPacked, m_seaCount, (float)physicalCutoff(L.dx, li), (float)physicalCutoff(P.dx, pi), (float)L.seaT0,
                               glm::vec2((float)L.originSea.x, (float)L.originSea.y), (float)m_seaG);
        }
    }
    // LOS PASOS, REPARTIDOS: cada frame su parte (por celdas) del paso de raíz en curso; uno nuevo en cuanto el reloj lo pide y el anterior
    // acabó. Si se va por detrás (otro paso pendiente ya), éste se acaba entero. Más de 4 pasos de retraso: va más lento que el reloj.
    m_acc += frameDt;
    m_acc = std::min(m_acc, 4.0 * m_dtRoot);
    if (m_qPos >= m_queue.size() && m_acc >= m_dtRoot) {
        if (m_hasPendingLayout) { applyLayout(ctx, m_pendingLayout); m_hasPendingLayout = false; for (size_t i = 1; i < m_levels.size(); ++i) wireInflow((int)i); }
        m_queue.clear(); m_qPos = 0; m_qWork = 0.0;
        buildQueue(0);
        m_acc -= m_dtRoot;
    }
    // LA CUOTA, en ms previstos (`opMs`, medido por profundidad): la parte de este frame del paso de raíz; con retraso, `kCatchUp` veces
    // (nunca sin tope). Un paso no se parte: no se EMPIEZA si con él se pasa — salvo el primero del frame (que siempre avance).
    const bool behind = m_acc >= m_dtRoot;
    const double share = m_qWork * std::min(frameDt / m_dtRoot, 1.0) * 1.05;
    const double quota = behind ? std::max(share, std::min(share * kCatchUp, kCatchUp * m_cfg.budgetMs)) : share;
    double spent = 0.0;
    while (m_qPos < m_queue.size()) {
        const Op op = m_queue[m_qPos];
        if (op.kind == 1) { ++m_qPos; returnToParent(ctx, op.level); continue; }
        Level& L = m_levels[(size_t)op.level];
        if (!L.sim) { ++m_qPos; continue; }
        const double cost = opMs(L);
        if (spent > 0.0 && spent + cost > quota) break;
        ++m_qPos;
        if (L.needsSeed && L.parent >= 0) {
            const Level& P = m_levels[(size_t)L.parent];
            const auto& c = L.sim->config();
            L.sim->relaxTo(ctx, *P.sim, glm::vec2((float)(L.originSea.x - P.originSea.x), (float)(L.originSea.y - P.originSea.y)),
                           (float)(y0(L) - y0(P)), glm::vec4(0.0f, c.nx * c.dx, 0.0f, c.nz * c.dx), 0.0f, 1.0f, +1);
            L.needsSeed = false;
        }
        {
            HARUKA_GPU_SCOPE(kLevelScope[std::min(L.depth, kLastDepth)]);
            L.sim->step(ctx, 1);
        }
        ++L.stepsDone;
        spent += cost;
    }
    // Las superficies, a leer sin parar el frame.
    for (Level& L : m_levels) {
        if (!L.sim || L.stepsDone == 0) continue;   // sin ningún paso, su cota no es aún la del agua (ver `Level::stepsDone`)
        const size_t n = (size_t)L.sim->config().nx * L.sim->config().nz;
        // + LA PRESIÓN y el tipo de celda si lleva cascos (05-12): el cuerpo flota con ella (`LiquidSea`, `waterPressureAt`).
        const size_t cells = n * (size_t)L.sim->config().ny;
        const bool withP = !L.hullIds.empty();
        const size_t bytes = (6 * n + (withP ? 2 * cells : 0)) * sizeof(float);
        const int s = L.rbNext;
        if (RHI::valid(L.fence[s])) continue;   // aún en vuelo
        if (L.rbBytes != bytes) {
            for (auto& b : L.rb) b.reset();
            L.rbBytes = bytes;
        }
        if (!RHI::valid(L.rb[s])) L.rb[s] = m_dev->createBuffer(RHI::BufferUsage::Storage, bytes, nullptr, RHI::BufferMemory::Readback);
        ctx->memoryBarrier();
        // La cota, la velocidad en la superficie y las banderas del criterio integrado (partes de `surface()`, una lectura).
        ctx->copyBuffer(L.sim->surface(), L.rb[s], 0, 0, n * sizeof(float));
        ctx->copyBuffer(L.sim->surface(), L.rb[s], (size_t)ApicFluid::kPartUx * n * sizeof(float), n * sizeof(float), 2 * n * sizeof(float));
        ctx->copyBuffer(L.sim->surface(), L.rb[s], (size_t)ApicFluid::kPartFlags * n * sizeof(float), 3 * n * sizeof(float), n * sizeof(float));
        ctx->copyBuffer(L.sim->surface(), L.rb[s], (size_t)ApicFluid::kPartDrawEta * n * sizeof(float), 4 * n * sizeof(float), n * sizeof(float));
        ctx->copyBuffer(L.sim->surface(), L.rb[s], (size_t)ApicFluid::kPartDrawMask * n * sizeof(float), 5 * n * sizeof(float), n * sizeof(float));
        if (withP) {
            ctx->copyBuffer(L.sim->pressureCells(), L.rb[s], 0, 6 * n * sizeof(float), cells * sizeof(float));
            ctx->copyBuffer(L.sim->cellTypes(), L.rb[s], cells * sizeof(float), (6 * n + cells) * sizeof(float), cells * sizeof(float));
        }
        ctx->memoryBarrier();
        L.fence[s] = ctx->signalFence();
        L.rbNext = 1 - s;
    }
}

LiquidLevels::View LiquidLevels::view(int i) const {
    View v;
    if (i < 0 || i >= (int)m_levels.size()) return v;
    const Level& L = m_levels[(size_t)i];
    v.sim = L.sim.get(); v.originSea = L.originSea; v.y0 = y0(L); v.dx = L.dx; v.depth = L.depth; v.parent = L.parent; v.rect = L.rect;
    v.surface = &L.surf; v.velocity = &L.vel; v.flags = &L.flags; v.drawSurface = &L.drawSurf; v.drawMask = &L.drawMask;
    v.pressure = &L.pres; v.cellTypes = &L.types; v.hulls = &L.hullIds;
    v.integrated = L.sim && L.sim->config().integratedOnly;
    v.ready = L.sim && L.stepsDone > 0 && !L.surf.empty();
    // Children as holes, up to where their mesh ends (see below) — not less, or two translucent surfaces
    // overlap in the strip (dark seams).
    for (int c : L.children) {
        const Level& C = m_levels[(size_t)c];
        // Only a child that ALREADY has a surface (a new child's hole must not appear before its water).
        // Until then this level keeps covering its place.
        if (C.stepsDone == 0 || C.surf.empty()) continue;
        // Una celda del hijo: su malla no llega más cerca de su borde (27-11: con 0,45 de celda quedaban RENDIJAS con el fondo a la vista).
        // En la franja que se solapan, una sola lámina: `LiquidSea::draw` pinta primero los hijos (escriben profundidad) y el padre queda
        // detrás (la línea oscura de cada costura eran dos láminas translúcidas una encima de otra).
        const double m = C.dx;
        v.holes.emplace_back((float)(C.rect.x0 - L.originSea.x + m), (float)(C.rect.x1 - L.originSea.x - m),
                             (float)(C.rect.z0 - L.originSea.y + m), (float)(C.rect.z1 - L.originSea.y - m));
    }
    return v;
}

long LiquidLevels::totalCells() const {
    long n = 0;
    for (const Level& L : m_levels) if (L.sim) n += (long)L.sim->config().nx * L.sim->config().ny * L.sim->config().nz;
    return n;
}

bool LiquidLevels::readSurfaceNow(int i, std::vector<float>& eta) {
    if (i < 0 || i >= (int)m_levels.size() || !m_levels[(size_t)i].sim) return false;
    const bool ok = m_levels[(size_t)i].sim->readSurface(eta);
    if (ok) m_levels[(size_t)i].surf = eta;
    return ok;
}

} // namespace Haruka::Physics::Fluid
