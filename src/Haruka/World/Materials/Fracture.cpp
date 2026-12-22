// Romper por capacidad (ver Fracture.h). Sin trigonometría de la libc: el dgs tiene que repetir la misma rotura.
#include "Fracture.h"
#include "MaterialTable.h"

#include <algorithm>
#include <cmath>

namespace Haruka::World::Materials {

namespace {
constexpr double kPi = 3.14159265358979323846;

double toolJm3(const Material& m, const std::string& tool) {
    auto it = m.dig.toolsJm3.find(tool);
    return it == m.dig.toolsJm3.end() ? 0.0 : it->second;
}

// Volumen y centroide de un tramo de cono truncado [t0, t1] de un segmento.
void frustum(const WoodSegment& s, double& vol, glm::dvec3& cen) {
    const double L = glm::length(s.b - s.a), h = L * (s.t1 - s.t0);
    const double r0 = s.radiusAt(s.t0), r1 = s.radiusAt(s.t1);
    const double q = r0 * r0 + r0 * r1 + r1 * r1;
    vol = kPi * h / 3.0 * q;
    const double z = q > 0.0 ? h * (r0 * r0 + 2.0 * r0 * r1 + 3.0 * r1 * r1) / (4.0 * q) : 0.5 * h;   // desde el extremo t0
    const glm::dvec3 ax = L > 0.0 ? (s.b - s.a) / L : glm::dvec3(0.0);
    cen = s.at(s.t0) + ax * z;
}

// Parámetro del punto del eje [a,b] más cercano a p, acotado a [lo, hi].
double closestT(const glm::dvec3& a, const glm::dvec3& b, const glm::dvec3& p, double lo, double hi) {
    const glm::dvec3 ab = b - a;
    const double l2 = glm::dot(ab, ab);
    const double t = l2 > 0.0 ? glm::dot(p - a, ab) / l2 : 0.0;
    return std::clamp(t, lo, hi);
}

// ── sólidos convexos ──
constexpr double kOnPlane = 1e-9;

// Orden ANGULAR de los vértices de una cara sin atan2: semiplano y producto vectorial.
void sortAround(std::vector<glm::dvec3>& f, const glm::dvec3& n) {
    glm::dvec3 c(0.0);
    for (const auto& v : f) c += v;
    c /= (double)f.size();
    const glm::dvec3 e1 = glm::normalize(f[0] - c), e2 = glm::cross(n, e1);
    auto half = [&](const glm::dvec3& v) {
        const double x = glm::dot(v - c, e1), y = glm::dot(v - c, e2);
        return (y > 0.0 || (y == 0.0 && x > 0.0)) ? 0 : 1;
    };
    std::sort(f.begin(), f.end(), [&](const glm::dvec3& p, const glm::dvec3& q) {
        const int hp = half(p), hq = half(q);
        if (hp != hq) return hp < hq;
        return glm::dot(glm::cross(p - c, q - c), n) > 0.0;
    });
}

std::vector<glm::dvec3> faceOf(const std::vector<glm::dvec3>& verts, const glm::dvec4& pl) {
    std::vector<glm::dvec3> f;
    const glm::dvec3 n(pl);
    for (const auto& v : verts) if (std::abs(glm::dot(n, v) - pl.w) < 1e-7) f.push_back(v);
    if (f.size() >= 3) sortAround(f, n);
    return f;
}

// Quita los planos que no tocan ninguna cara (los que el último corte dejó de lado): la lista no crece sin fin.
void prune(ConvexPiece& p) {
    const auto verts = convexVertices(p);
    std::vector<glm::dvec4> keep;
    for (const auto& pl : p.planes) if (faceOf(verts, pl).size() >= 3) keep.push_back(pl);
    p.planes.swap(keep);
}

uint32_t mix(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
} // namespace

// ── CON FIBRA ───────────────────────────────────────────────────────────────────────────────────────────────────

WoodPiece woodFromCones(const std::vector<glm::dvec3>& a, const std::vector<glm::dvec3>& b,
                        const std::vector<double>& ra, const std::vector<double>& rb, bool rooted,
                        const std::vector<int>* partIds) {
    WoodPiece p;
    p.rooted = rooted;
    const size_t n = std::min({ a.size(), b.size(), ra.size(), rb.size() });
    for (size_t i = 0; i < n; ++i) {
        WoodSegment s;
        s.partId = (partIds && i < partIds->size()) ? (*partIds)[i] : (int)i; s.a = a[i]; s.b = b[i]; s.ra = ra[i]; s.rb = rb[i];
        if (i > 0) {   // nace del tramo anterior más cercano a su extremo grueso
            double best = 1e300;
            for (size_t j = 0; j < i; ++j) {
                const double t = closestT(a[j], b[j], a[i], 0.0, 1.0);
                const double d = glm::length(a[j] + (b[j] - a[j]) * t - a[i]);
                if (d < best) { best = d; s.parent = (int)j; s.attachT = t; }
            }
        }
        p.segs.push_back(s);
    }
    return p;
}

double woodVolumeM3(const WoodPiece& p) {
    double v = 0.0;
    for (const auto& s : p.segs) { double sv; glm::dvec3 c; frustum(s, sv, c); v += sv; }
    return v;
}

double woodNotchedM3(const WoodPiece& p) {
    double v = 0.0;
    for (const auto& n : p.notches) v += n.removedM3;
    return v;
}

glm::dvec3 woodCentroid(const WoodPiece& p) {
    double v = 0.0; glm::dvec3 c(0.0);
    for (const auto& s : p.segs) { double sv; glm::dvec3 sc; frustum(s, sv, sc); v += sv; c += sc * sv; }
    return v > 0.0 ? c / v : c;
}

double notchCutVolumeM3(double D) {
    return kPi / 4.0 * kNotchTanHalf * D * D * D;
}

void splitWood(const WoodPiece& piece, int seg, double t, WoodPiece& lower, WoodPiece& upper) {
    lower = WoodPiece{}; upper = WoodPiece{};
    const int n = (int)piece.segs.size();
    if (seg < 0 || seg >= n) { lower = piece; return; }
    const WoodSegment& cut = piece.segs[(size_t)seg];
    t = std::clamp(t, cut.t0, cut.t1);

    // Qué se va arriba: el tramo cortado de t en adelante, los hijos que nacen por encima del corte y TODO lo que
    // cuelga de ellos (a cualquier altura).
    std::vector<char> up((size_t)n, 0);
    for (int i = 0; i < n; ++i) {
        for (int j = i; j >= 0; j = piece.segs[(size_t)j].parent) {
            const int par = piece.segs[(size_t)j].parent;
            if (par == seg && piece.segs[(size_t)j].attachT > t) { up[(size_t)i] = 1; break; }
            if (par < 0) break;
        }
    }

    std::vector<int> mapLo((size_t)n, -1), mapUp((size_t)n, -1);
    const bool lowerKeepsCut = t > cut.t0;
    for (int i = 0; i < n; ++i) {
        if (up[(size_t)i] || (i == seg && !lowerKeepsCut)) continue;
        mapLo[(size_t)i] = (int)lower.segs.size();
        WoodSegment s = piece.segs[(size_t)i];
        if (i == seg) s.t1 = t;
        lower.segs.push_back(s);
    }
    if (t < cut.t1) {
        mapUp[(size_t)seg] = 0;
        WoodSegment s = cut; s.t0 = t; s.parent = -1; s.attachT = 0.0;
        upper.segs.push_back(s);
    }
    for (int i = 0; i < n; ++i) {
        if (!up[(size_t)i]) continue;
        mapUp[(size_t)i] = (int)upper.segs.size();
        upper.segs.push_back(piece.segs[(size_t)i]);
    }
    for (auto& s : lower.segs) s.parent = s.parent >= 0 ? mapLo[(size_t)s.parent] : -1;
    for (size_t k = 1; k < upper.segs.size(); ++k) {
        auto& s = upper.segs[k];
        s.parent = s.parent >= 0 ? mapUp[(size_t)s.parent] : -1;
    }
    if (!upper.segs.empty() && mapUp[(size_t)seg] != 0) {   // el corte cayó justo en la punta: lo de arriba no tiene tramo raíz
        for (auto& s : upper.segs) if (s.parent < 0) s.attachT = 0.0;
    }
    lower.rooted = piece.rooted && !lower.segs.empty();

    // Cada muesca se queda en la pieza que tiene su punto.
    for (const auto& nt : piece.notches) {
        bool placed = false;
        for (auto* q : { &lower, &upper }) {
            for (const auto& s : q->segs)
                if (s.partId == nt.partId && nt.t >= s.t0 && nt.t <= s.t1) { q->notches.push_back(nt); placed = true; break; }
            if (placed) break;
        }
    }
}

ChopResult chop(WoodPiece& piece, const Hit& hit, const Material& wood) {
    ChopResult r;
    const double jm3 = toolJm3(wood, hit.tool);
    if (jm3 <= 0.0 || hit.energyJ <= 0.0) return r;

    // El tramo donde da: el de superficie más cercana al punto del golpe.
    constexpr double kReachM = 0.10;
    double best = kReachM;
    for (int i = 0; i < (int)piece.segs.size(); ++i) {
        const auto& s = piece.segs[(size_t)i];
        const double t = closestT(s.a, s.b, hit.point, s.t0, s.t1);
        const double gap = glm::length(s.at(t) - hit.point) - s.radiusAt(t);
        if (gap < best) { best = gap; r.seg = i; r.t = t; }
    }
    if (r.seg < 0) return r;
    r.hit = true;
    const WoodSegment& s = piece.segs[(size_t)r.seg];
    const double L = glm::length(s.b - s.a);

    // La muesca: la que ya está abierta en esa parte a menos de media boca de aquí, o una nueva.
    Notch* nt = nullptr;
    for (auto& n : piece.notches) {
        if (n.partId != s.partId) continue;
        const double D = 2.0 * s.radiusAt(n.t);
        const double mouth = 2.0 * D * kNotchTanHalf;
        if (std::abs(n.t - r.t) * L <= 0.5 * mouth) { nt = &n; break; }
    }
    if (!nt) {
        // La boca mira a quien golpea: el golpe proyectado en la sección, del eje hacia fuera.
        const glm::dvec3 u = (s.b - s.a) / L;
        glm::dvec3 side = -(hit.dir - u * glm::dot(hit.dir, u));
        if (glm::length(side) < 1e-6) side = (hit.point - s.at(r.t)) - u * glm::dot(hit.point - s.at(r.t), u);
        if (glm::length(side) < 1e-9) side = glm::cross(u, std::abs(u.x) < 0.6 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0));
        piece.notches.push_back(Notch{ s.partId, r.t, 0.0, glm::normalize(side) });
        nt = &piece.notches.back();
    }
    r.t = nt->t;
    r.neededM3 = notchCutVolumeM3(2.0 * s.radiusAt(nt->t));
    r.removedM3 = std::min(hit.energyJ / jm3, r.neededM3 - nt->removedM3);   // lo que sobra del último golpe no saca más
    nt->removedM3 += r.removedM3;
    r.notchM3 = nt->removedM3;

    if (nt->removedM3 >= r.neededM3 * (1.0 - 1e-12)) {
        const Notch done = *nt;
        WoodPiece rest = piece;
        rest.notches.erase(rest.notches.begin() + (nt - piece.notches.data()));   // se reparte abajo
        splitWood(rest, r.seg, done.t, r.lower, r.upper);
        // La V saca madera de los dos lados del corte: media muesca queda en la cara de cada trozo, y su masa ya no está.
        if (!r.lower.segs.empty() && !r.upper.segs.empty()) {
            r.lower.notches.push_back(Notch{ done.partId, done.t, 0.5 * done.removedM3, done.side });
            r.upper.notches.push_back(Notch{ done.partId, done.t, 0.5 * done.removedM3, done.side });
            // Y las dos caras del corte son las dos mitades de la V (no un corte plano): `woodEndPlane`.
            for (auto& ls : r.lower.segs) if (ls.partId == done.partId && ls.t1 == done.t) ls.faceB = done.side;
            r.upper.segs[0].faceA = done.side;
        } else {
            (r.lower.segs.empty() ? r.upper : r.lower).notches.push_back(done);
        }
        r.severed = true;
    }
    return r;
}

bool woodEndPlane(const WoodSegment& s, bool top, glm::dvec3& n, double& d) {
    const glm::dvec3 side = top ? s.faceB : s.faceA;
    const glm::dvec3 ax = s.b - s.a;
    const double L = glm::length(ax);
    if (glm::dot(side, side) < 0.25 || L <= 0.0) return false;
    const glm::dvec3 u = ax / L;
    const double c = 1.0 / std::sqrt(1.0 + kNotchTanHalf * kNotchTanHalf), sn = kNotchTanHalf * c;   // cos y sen de 22,5°
    const double t = top ? s.t1 : s.t0;
    const glm::dvec3 hinge = s.at(t) - side * s.radiusAt(t);   // la arista del fondo, al otro lado de la boca
    // Abajo (el trozo de encima): queda (x − bisagra)·(u·c − side·s) ≥ 0. Arriba (el de debajo): ·(u·c + side·s) ≤ 0.
    n = top ? (u * c + side * sn) : -(u * c - side * sn);
    d = glm::dot(n, hinge);
    return true;
}

// ── FRÁGIL ──────────────────────────────────────────────────────────────────────────────────────────────────────

ConvexPiece convexBox(const glm::dvec3& h) {
    ConvexPiece p;
    p.planes = { { 1, 0, 0, h.x }, { -1, 0, 0, h.x }, { 0, 1, 0, h.y }, { 0, -1, 0, h.y }, { 0, 0, 1, h.z }, { 0, 0, -1, h.z } };
    return p;
}

ConvexPiece convexFromPoints(const std::vector<glm::dvec3>& pts) {
    ConvexPiece p;
    if (pts.empty()) return p;
    for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) for (int z = -1; z <= 1; ++z) {
        if (x == 0 && y == 0 && z == 0) continue;
        const glm::dvec3 n = glm::normalize(glm::dvec3(x, y, z));
        double d = -1e300;
        for (const auto& q : pts) d = std::max(d, glm::dot(n, q));
        p.planes.push_back(glm::dvec4(n, d));
    }
    prune(p);
    return p;
}

std::vector<glm::dvec3> convexVertices(const ConvexPiece& p) {
    std::vector<glm::dvec3> out;
    const size_t n = p.planes.size();
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j)
            for (size_t k = j + 1; k < n; ++k) {
                const glm::dvec3 ni(p.planes[i]), nj(p.planes[j]), nk(p.planes[k]);
                const glm::dvec3 jk = glm::cross(nj, nk), ki = glm::cross(nk, ni), ij = glm::cross(ni, nj);
                const double det = glm::dot(ni, jk);
                if (std::abs(det) < 1e-12) continue;
                const glm::dvec3 x = (jk * p.planes[i].w + ki * p.planes[j].w + ij * p.planes[k].w) / det;
                bool inside = true;
                for (const auto& q : p.planes) if (glm::dot(glm::dvec3(q), x) > q.w + kOnPlane) { inside = false; break; }
                if (!inside) continue;
                bool dup = false;
                for (const auto& v : out) if (glm::length(v - x) < 1e-9) { dup = true; break; }
                if (!dup) out.push_back(x);
            }
    return out;
}

namespace {
void volumeAndCentroid(const ConvexPiece& p, double& vol, glm::dvec3& cen) {
    vol = 0.0; cen = glm::dvec3(0.0);
    const auto verts = convexVertices(p);
    if (verts.size() < 4) return;
    glm::dvec3 c0(0.0);
    for (const auto& v : verts) c0 += v;
    c0 /= (double)verts.size();
    for (const auto& pl : p.planes) {
        const auto f = faceOf(verts, pl);
        for (size_t i = 1; i + 1 < f.size(); ++i) {
            const double tv = std::abs(glm::dot(f[0] - c0, glm::cross(f[i] - c0, f[i + 1] - c0))) / 6.0;
            vol += tv;
            cen += tv * (c0 + f[0] + f[i] + f[i + 1]) * 0.25;
        }
    }
    cen = vol > 0.0 ? cen / vol : c0;
}
} // namespace

double convexVolumeM3(const ConvexPiece& p) { double v; glm::dvec3 c; volumeAndCentroid(p, v, c); return v; }
glm::dvec3 convexCentroid(const ConvexPiece& p) { double v; glm::dvec3 c; volumeAndCentroid(p, v, c); return c; }

double convexSectionM2(const ConvexPiece& p, const glm::dvec3& n, double d) {
    ConvexPiece q = p;
    q.planes.push_back(glm::dvec4(n, d));
    const auto f = faceOf(convexVertices(q), q.planes.back());
    double a2 = 0.0;
    for (size_t i = 1; i + 1 < f.size(); ++i) a2 += glm::length(glm::cross(f[i] - f[0], f[i + 1] - f[0]));
    return 0.5 * a2;
}

void splitConvex(const ConvexPiece& p, const glm::dvec3& n, double d, ConvexPiece& below, ConvexPiece& above) {
    below = p; above = p;
    below.planes.push_back(glm::dvec4(n, d));
    above.planes.push_back(glm::dvec4(-n, -d));
    prune(below); prune(above);
}

StrikeResult strike(const ConvexPiece& piece, const Hit& hit, const Material& mat, uint32_t seed) {
    StrikeResult r;
    r.pieces.push_back(piece);
    const double jm3 = toolJm3(mat, hit.tool);
    if (jm3 <= 0.0 || hit.energyJ <= 0.0) return r;
    r.hit = true;
    const glm::dvec3 dir = glm::normalize(hit.dir), out = -dir;
    ConvexPiece cur = piece;

    // 1) LASCA. Lo que arranca el golpe (E / J·m³) sale de lo más saliente en la dirección del golpe, si el golpe da
    //    ahí y si ese saliente es COMPACTO (arista, esquina): área^1,5 ≤ 12 × volumen (esquina de cubo ≈ 4,8; arista
    //    larga y cara plana, mucho más). En una cara plana el golpe machaca y no salta nada.
    {
        const double vc = hit.energyJ / jm3, total = convexVolumeM3(cur);
        const auto verts = convexVertices(cur);
        double smax = -1e300, smin = 1e300;
        for (const auto& v : verts) { smax = std::max(smax, glm::dot(out, v)); smin = std::min(smin, glm::dot(out, v)); }
        if (vc < 0.5 * total && smax > smin) {
            auto capVol = [&](double s) { ConvexPiece c = cur; c.planes.push_back(glm::dvec4(-out, -s)); return convexVolumeM3(c); };
            double lo = smin, hi = smax;   // capVol(lo) = total, capVol(hi) = 0
            for (int it = 0; it < 60; ++it) { const double m = 0.5 * (lo + hi); (capVol(m) > vc ? lo : hi) = m; }
            const double s = 0.5 * (lo + hi);
            const double area = convexSectionM2(cur, out, s);
            if (glm::dot(out, hit.point) >= s - 1e-6 && area > 0.0 && area * std::sqrt(area) <= 12.0 * vc) {
                ConvexPiece rest, chip;
                splitConvex(cur, out, s, rest, chip);
                const double cv = convexVolumeM3(chip);
                if (cv >= kMinPieceM3) r.chips.push_back(chip); else r.dustM3 += cv;
                rest.damageJ = cur.damageJ;
                cur = rest;
            }
        }
    }
    cur.damageJ += hit.energyJ;
    r.pieces[0] = cur;
    if (mat.breakJm2 <= 0.0) return r;

    // 2) GRIETA. Los planos que contienen la dirección del golpe y pasan por él; la grieta va por el de menos área.
    //    32 ángulos de 0 a π por rotaciones sucesivas (constantes, sin sin/cos de la libc).
    const glm::dvec3 ref = std::abs(dir.x) < 0.6 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0);
    const glm::dvec3 e1 = glm::normalize(glm::cross(dir, ref)), e2 = glm::cross(dir, e1);
    constexpr int kSteps = 32;
    constexpr double kC = 0.99518472667219688624, kS = 0.09801714032956060199;   // cos, sin de π/32
    glm::dvec3 normals[kSteps];
    double areas[kSteps];
    {
        double c = 1.0, s = 0.0;
        for (int k = 0; k < kSteps; ++k) {
            normals[k] = c * e1 + s * e2;
            areas[k] = convexSectionM2(cur, normals[k], glm::dot(normals[k], hit.point));
            const double c2 = c * kC - s * kS; s = s * kC + c * kS; c = c2;
        }
    }
    int kmin = -1;
    for (int k = 0; k < kSteps; ++k) if (areas[k] > 0.0 && (kmin < 0 || areas[k] < areas[kmin])) kmin = k;
    if (kmin < 0) return r;
    r.crackAreaM2 = areas[kmin];
    r.neededJ = mat.breakJm2 * areas[kmin];
    if (cur.damageJ < r.neededJ) return r;

    // Daño para varias grietas → cuñas alrededor del golpe (hasta 3 planos = 6 cuñas). La primera va por el plano más
    // barato; las otras, repartidas, con una pequeña variación natural de la semilla.
    r.cracks = std::min(3, (int)(cur.damageJ / r.neededJ));
    std::vector<ConvexPiece> parts{ cur };
    for (int i = 0; i < r.cracks; ++i) {
        int k = kmin + i * kSteps / r.cracks;
        if (i > 0) k += (int)(mix(seed * 2654435761u + (uint32_t)i) % 5u) - 2;
        k = ((k % kSteps) + kSteps) % kSteps;
        const glm::dvec3 n = normals[k];
        const double d = glm::dot(n, hit.point);
        std::vector<ConvexPiece> next;
        for (const auto& q : parts) {
            ConvexPiece a, b;
            splitConvex(q, n, d, a, b);
            for (auto* x : { &a, &b }) if (convexVolumeM3(*x) > 0.0) next.push_back(*x);
        }
        parts.swap(next);
    }
    r.pieces.clear();
    for (auto& q : parts) {
        q.damageJ = 0.0;
        const double v = convexVolumeM3(q);
        if (v >= kMinPieceM3) r.pieces.push_back(q); else r.dustM3 += v;
    }
    return r;
}

} // namespace Haruka::World::Materials
