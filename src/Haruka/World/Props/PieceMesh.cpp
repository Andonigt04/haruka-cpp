// La malla de un trozo (ver PieceMesh.h).
#include "PieceMesh.h"

#include <algorithm>
#include <cmath>

namespace Haruka::World::Props {

using Haruka::Tools::ProcGraph::TreeMeshData;

namespace {
struct V {
    glm::dvec3 p; glm::vec3 n, c; glm::vec2 uv;
};
V lerpV(const V& a, const V& b, double t) {
    V r;
    r.p = a.p + (b.p - a.p) * t;
    r.n = glm::normalize(a.n + (b.n - a.n) * (float)t + glm::vec3(1e-9f));
    r.c = a.c + (b.c - a.c) * (float)t;
    r.uv = a.uv + (b.uv - a.uv) * (float)t;
    return r;
}
// Sutherland–Hodgman de un polígono contra n·x ≤ d.
void clipPoly(std::vector<V>& poly, const ClipPlane& pl, std::vector<glm::dvec3>* onPlane) {
    if (poly.empty()) return;
    std::vector<V> out;
    out.reserve(poly.size() + 2);
    for (size_t i = 0; i < poly.size(); ++i) {
        const V& a = poly[i]; const V& b = poly[(i + 1) % poly.size()];
        const double da = glm::dot(pl.n, a.p) - pl.d, db = glm::dot(pl.n, b.p) - pl.d;
        if (da <= 0.0) out.push_back(a);
        if ((da <= 0.0) != (db <= 0.0)) {
            const V x = lerpV(a, b, da / (da - db));
            out.push_back(x);
            if (onPlane) onPlane->push_back(x.p);
        }
    }
    poly.swap(out);
}
// Envolvente convexa 2D (cadena monótona) de puntos en el plano de normal n; devuelve los puntos 3D en orden CCW
// visto desde +n.
std::vector<glm::dvec3> hullOnPlane(const std::vector<glm::dvec3>& pts, const glm::dvec3& n) {
    if (pts.size() < 3) return {};
    const glm::dvec3 ref = std::abs(n.x) < 0.6 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0);
    const glm::dvec3 e1 = glm::normalize(glm::cross(n, ref)), e2 = glm::cross(n, e1);
    struct P { double x, y; size_t i; };
    std::vector<P> p;
    for (size_t i = 0; i < pts.size(); ++i) p.push_back({ glm::dot(pts[i], e1), glm::dot(pts[i], e2), i });
    std::sort(p.begin(), p.end(), [](const P& a, const P& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    auto cross = [](const P& o, const P& a, const P& b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
    std::vector<P> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) { while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k; h[k++] = p[i]; }
    for (size_t i = p.size() - 1, t = k + 1; i > 0; --i) { while (k >= t && cross(h[k - 2], h[k - 1], p[i - 1]) <= 0) --k; h[k++] = p[i - 1]; }
    h.resize(k > 0 ? k - 1 : 0);
    std::vector<glm::dvec3> out;
    for (const auto& q : h) out.push_back(pts[q.i]);
    return out;   // CCW en (e1, e2), e1 × e2 = n → CCW visto desde +n
}
bool keeps(const std::vector<int>& keepParts, int part) {
    return keepParts.empty() || std::find(keepParts.begin(), keepParts.end(), part) != keepParts.end();
}
} // namespace

TreeMeshData slicePieceMesh(const TreeMeshData& src, const glm::vec3& scale, const std::vector<int>& keepParts,
                            const std::vector<ClipPlane>& planes, const glm::vec3& capColor) {
    TreeMeshData out;
    std::vector<std::vector<glm::dvec3>> cut(planes.size());
    auto emit = [&](const V& v, int part, unsigned char mat) {
        out.positions.push_back(glm::vec3(v.p)); out.normals.push_back(v.n); out.colors.push_back(v.c);
        out.uvs.push_back(v.uv); out.partId.push_back((unsigned char)part); out.materialId.push_back(mat);
        out.indices.push_back((unsigned int)out.positions.size() - 1);
    };
    const glm::vec3 inv = 1.0f / glm::max(scale, glm::vec3(1e-6f));
    auto vert = [&](unsigned int i) {
        V v;
        v.p = glm::dvec3(src.positions[i] * scale);
        v.n = glm::normalize((i < src.normals.size() ? src.normals[i] : glm::vec3(0, 1, 0)) * inv);   // normales: escala inversa
        v.c = i < src.colors.size() ? src.colors[i] : glm::vec3(1.0f);
        v.uv = i < src.uvs.size() ? src.uvs[i] : glm::vec2(0.0f);
        return v;
    };
    for (size_t t = 0; t + 2 < src.indices.size(); t += 3) {
        const unsigned int i0 = src.indices[t];
        const int part = i0 < src.partId.size() ? (int)src.partId[i0] : 0;
        if (!keeps(keepParts, part)) continue;
        const unsigned char mat = i0 < src.materialId.size() ? src.materialId[i0] : 0;
        std::vector<V> poly{ vert(i0), vert(src.indices[t + 1]), vert(src.indices[t + 2]) };
        // La TAPA de cada plano sale de la sección de la malla ORIGINAL por él (cada triángulo entero contra cada plano),
        // no de lo que dejaron los cortes anteriores: si no, lo que ya se llevó otro plano le arranca media tapa. Los
        // demás planos la recortan después. Solo la corteza: el follaje se recorta sin tapa.
        if (mat == 0)
            for (size_t k = 0; k < planes.size(); ++k) {
                if (planes[k].partId >= 0 && planes[k].partId != part) continue;
                for (int e = 0; e < 3; ++e) {
                    const glm::dvec3& a = poly[(size_t)e].p; const glm::dvec3& b = poly[(size_t)((e + 1) % 3)].p;
                    const double da = glm::dot(planes[k].n, a) - planes[k].d, db = glm::dot(planes[k].n, b) - planes[k].d;
                    if ((da <= 0.0) != (db <= 0.0)) cut[k].push_back(a + (b - a) * (da / (da - db)));
                }
            }
        for (size_t k = 0; k < planes.size() && !poly.empty(); ++k) {
            if (planes[k].partId >= 0 && planes[k].partId != part) continue;
            clipPoly(poly, planes[k], nullptr);
            if (poly.size() < 3) poly.clear();
        }
        for (size_t k = 1; k + 1 < poly.size(); ++k) { emit(poly[0], part, mat); emit(poly[k], part, mat); emit(poly[k + 1], part, mat); }
    }

    // Las tapas: lo que el plano corta, recortado por los demás planos que valen para lo mismo.
    for (size_t k = 0; k < planes.size(); ++k) {
        const glm::dvec3 n = planes[k].n;
        const auto hull = hullOnPlane(cut[k], n);
        if (hull.size() < 3) continue;
        std::vector<V> poly;
        for (const auto& p : hull) { V v; v.p = p; v.n = glm::vec3(n); v.c = capColor; v.uv = glm::vec2(0.0f); poly.push_back(v); }
        for (size_t j = 0; j < planes.size() && poly.size() >= 3; ++j) {
            if (j == k) continue;
            if (planes[j].partId >= 0 && planes[k].partId >= 0 && planes[j].partId != planes[k].partId) continue;
            clipPoly(poly, planes[j], nullptr);
        }
        if (poly.size() < 3) continue;
        // UV plano en metros (el material repite por metro, como en el resto del prop).
        const glm::dvec3 ref = std::abs(n.x) < 0.6 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0);
        const glm::dvec3 e1 = glm::normalize(glm::cross(n, ref)), e2 = glm::cross(n, e1);
        for (auto& v : poly) v.uv = glm::vec2((float)glm::dot(v.p, e1), (float)glm::dot(v.p, e2));
        const int part = planes[k].partId >= 0 ? planes[k].partId : 0;
        // La tapa mira hacia FUERA del trozo (+n: lo que se quedó es n·x ≤ d).
        for (size_t i = 1; i + 1 < poly.size(); ++i) { emit(poly[0], part, 0); emit(poly[i], part, 0); emit(poly[i + 1], part, 0); }
    }
    return out;
}

void woodPieceClip(const Materials::WoodPiece& w, std::vector<int>& keepParts, std::vector<ClipPlane>& planes) {
    keepParts.clear(); planes.clear();
    for (const auto& s : w.segs) {
        keepParts.push_back(s.partId);
        const glm::dvec3 ax = s.b - s.a;
        const double L = glm::length(ax);
        if (L <= 0.0) continue;
        const glm::dvec3 u = ax / L;
        // Un extremo cortado en V se recorta por su cara (la misma que la colisión); si no, plano al eje.
        glm::dvec3 n; double d = 0.0;
        if (Materials::woodEndPlane(s, false, n, d)) planes.push_back({ n, d, s.partId });
        else if (s.t0 > 0.0) planes.push_back({ -u, -glm::dot(u, s.at(s.t0)), s.partId });   // se queda t ≥ t0
        if (Materials::woodEndPlane(s, true, n, d)) planes.push_back({ n, d, s.partId });
        else if (s.t1 < 1.0) planes.push_back({ u, glm::dot(u, s.at(s.t1)), s.partId });     // se queda t ≤ t1
    }
}

void rockPieceClip(const Materials::ConvexPiece& r, std::vector<ClipPlane>& planes) {
    planes.clear();
    for (const auto& pl : r.planes) planes.push_back({ glm::dvec3(pl), pl.w, -1 });
}

} // namespace Haruka::World::Props
