#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Game/Construction/PieceBake.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <unordered_map>

namespace Haruka::Game::Construction {

namespace {

// A piece ready to be asked: its caps' plane, a basis in it, and its corners in that basis.
struct Prism {
    glm::dvec3 n{ 0, 0, 1 }, u{ 1, 0, 0 }, v{ 0, 1, 0 };   ///< n runs from cap A to cap B; u × v = n
    double dA = 0.0, dB = 1.0;                              ///< dot(n, ·) of each cap
    std::vector<glm::dvec2> a2, b2;                         ///< the corners in (u, v), counter-clockwise about n
    std::vector<glm::dvec3> A, B;                           ///< the corners, same order as a2/b2
    glm::dvec3 lo{ 0.0 }, hi{ 0.0 };
    bool ok = false;
};

Prism makePrism(const BakePiece& p) {
    Prism r;
    const size_t k = p.capA.size();
    if (k < 3 || p.capB.size() != k) return r;
    // The caps' normal (Newell: robust for any polygon), pointing from A to B.
    glm::dvec3 n(0.0);
    for (size_t i = 0; i < k; ++i) {
        const glm::dvec3 &c = p.capA[i], &d = p.capA[(i + 1) % k];
        n += glm::dvec3((c.y - d.y) * (c.z + d.z), (c.z - d.z) * (c.x + d.x), (c.x - d.x) * (c.y + d.y));
    }
    if (glm::dot(n, n) < 1e-30) return r;
    n = glm::normalize(n);
    glm::dvec3 ca(0.0), cb(0.0);
    for (size_t i = 0; i < k; ++i) { ca += p.capA[i]; cb += p.capB[i]; }
    ca /= (double)k; cb /= (double)k;
    if (glm::dot(cb - ca, n) < 0.0) n = -n;
    r.n = n;
    r.dA = glm::dot(n, ca);
    r.dB = glm::dot(n, cb);
    if (r.dB - r.dA < 1e-9) return r;   // flat: no volume
    r.u = glm::normalize(std::abs(n.x) < 0.9 ? glm::cross(glm::dvec3(1, 0, 0), n) : glm::cross(glm::dvec3(0, 1, 0), n));
    r.v = glm::cross(n, r.u);
    r.A = p.capA; r.B = p.capB;
    double area = 0.0;
    for (size_t i = 0; i < k; ++i) {
        r.a2.push_back({ glm::dot(r.u, p.capA[i]), glm::dot(r.v, p.capA[i]) });
        r.b2.push_back({ glm::dot(r.u, p.capB[i]), glm::dot(r.v, p.capB[i]) });
    }
    for (size_t i = 0; i < k; ++i) { const glm::dvec2 &c = r.a2[i], &d = r.a2[(i + 1) % k]; area += c.x * d.y - d.x * c.y; }
    if (area < 0.0) {
        std::reverse(r.a2.begin(), r.a2.end()); std::reverse(r.b2.begin(), r.b2.end());
        std::reverse(r.A.begin(), r.A.end()); std::reverse(r.B.begin(), r.B.end());
    }
    r.lo = r.hi = r.A[0];
    for (size_t i = 0; i < k; ++i) { r.lo = glm::min(r.lo, glm::min(r.A[i], r.B[i])); r.hi = glm::max(r.hi, glm::max(r.A[i], r.B[i])); }
    r.ok = true;
    return r;
}

double segDist2(const glm::dvec2& p, const glm::dvec2& a, const glm::dvec2& b) {
    const glm::dvec2 d = b - a;
    const double L = glm::dot(d, d);
    const double t = L > 0.0 ? std::clamp(glm::dot(p - a, d) / L, 0.0, 1.0) : 0.0;
    const glm::dvec2 q = a + d * t - p;
    return glm::dot(q, q);
}

bool inside(const Prism& r, const glm::dvec3& p, double margin) {
    if (p.x < r.lo.x - margin || p.y < r.lo.y - margin || p.z < r.lo.z - margin ||
        p.x > r.hi.x + margin || p.y > r.hi.y + margin || p.z > r.hi.z + margin) return false;
    const double d = glm::dot(r.n, p);
    if (d < r.dA - margin || d > r.dB + margin) return false;
    const double t = std::clamp((d - r.dA) / (r.dB - r.dA), 0.0, 1.0);
    const glm::dvec2 q{ glm::dot(r.u, p), glm::dot(r.v, p) };
    // The section at that depth: the corners slide linearly from cap A to cap B.
    const size_t k = r.a2.size();
    bool in = false;
    double best = 1e300;
    for (size_t i = 0, j = k - 1; i < k; j = i++) {
        const glm::dvec2 pi = r.a2[i] + (r.b2[i] - r.a2[i]) * t, pj = r.a2[j] + (r.b2[j] - r.a2[j]) * t;
        if ((pi.y > q.y) != (pj.y > q.y) && q.x < (pj.x - pi.x) * (q.y - pi.y) / (pj.y - pi.y) + pi.x) in = !in;
        if (margin > 0.0) best = std::min(best, segDist2(q, pi, pj));
    }
    return in || best <= margin * margin;
}

// Ear clipping of a counter-clockwise polygon (no holes); indices into it.
std::vector<uint32_t> triangulate(const std::vector<glm::dvec2>& P) {
    std::vector<uint32_t> out;
    const size_t n = P.size();
    if (n < 3) return out;
    std::vector<uint32_t> idx(n);
    for (size_t i = 0; i < n; ++i) idx[i] = (uint32_t)i;
    auto crossAt = [&](uint32_t a, uint32_t b, uint32_t c) {
        const glm::dvec2 e = P[b] - P[a], f = P[c] - P[a];
        return e.x * f.y - e.y * f.x;
    };
    auto inTri = [&](const glm::dvec2& p, uint32_t a, uint32_t b, uint32_t c) {
        auto s = [](const glm::dvec2& p0, const glm::dvec2& p1, const glm::dvec2& q) { return (p1.x - p0.x) * (q.y - p0.y) - (p1.y - p0.y) * (q.x - p0.x); };
        return s(P[a], P[b], p) >= -1e-15 && s(P[b], P[c], p) >= -1e-15 && s(P[c], P[a], p) >= -1e-15;
    };
    size_t guard = 0;
    while (idx.size() > 3 && guard++ < n * n) {
        bool cut = false;
        for (size_t i = 0; i < idx.size(); ++i) {
            const uint32_t a = idx[(i + idx.size() - 1) % idx.size()], b = idx[i], c = idx[(i + 1) % idx.size()];
            if (crossAt(a, b, c) <= 1e-18) continue;   // reflex or flat
            bool ear = true;
            for (uint32_t o : idx) if (o != a && o != b && o != c && P[o] != P[a] && P[o] != P[b] && P[o] != P[c] && inTri(P[o], a, b, c)) { ear = false; break; }
            if (!ear) continue;
            out.insert(out.end(), { a, b, c });
            idx.erase(idx.begin() + (std::ptrdiff_t)i);
            cut = true;
            break;
        }
        if (!cut) {   // degenerate leftovers (collinear runs): close as a fan
            for (size_t i = 1; i + 1 < idx.size(); ++i) out.insert(out.end(), { idx[0], idx[i], idx[i + 1] });
            return out;
        }
    }
    if (idx.size() == 3) out.insert(out.end(), { idx[0], idx[1], idx[2] });
    return out;
}

// Pieces by the cells their bounds cover: a query looks in ONE cell. A piece too big for the grid (a slab over a whole
// building) goes in a short list asked every time instead of filling thousands of cells.
struct Grid {
    double cell = 1.0;
    glm::dvec3 lo{ 0.0 };
    std::unordered_map<uint64_t, std::vector<int>> cells;
    std::vector<int> big;
    static uint64_t key(int x, int y, int z) {
        return ((uint64_t)(uint32_t)(x + (1 << 20)) << 42) | ((uint64_t)(uint32_t)(y + (1 << 20)) << 21) | (uint64_t)(uint32_t)(z + (1 << 20));
    }
    glm::ivec3 at(const glm::dvec3& p) const { return glm::ivec3(glm::floor((p - lo) / cell)); }
    void build(const std::vector<Prism>& prisms, double margin) {
        std::vector<double> sizes;
        lo = glm::dvec3(1e300);
        for (const Prism& r : prisms) if (r.ok) { sizes.push_back(glm::length(r.hi - r.lo)); lo = glm::min(lo, r.lo); }
        if (sizes.empty()) return;
        std::nth_element(sizes.begin(), sizes.begin() + (std::ptrdiff_t)(sizes.size() / 2), sizes.end());
        cell = std::max(sizes[sizes.size() / 2], 0.05);   // the typical piece
        lo -= glm::dvec3(margin + cell);
        for (int i = 0; i < (int)prisms.size(); ++i) {
            const Prism& r = prisms[(size_t)i];
            if (!r.ok) continue;
            const glm::ivec3 a = at(r.lo - margin), b = at(r.hi + margin);
            const double n = (double)(b.x - a.x + 1) * (b.y - a.y + 1) * (b.z - a.z + 1);
            if (n > 4096.0) { big.push_back(i); continue; }
            for (int z = a.z; z <= b.z; ++z) for (int y = a.y; y <= b.y; ++y) for (int x = a.x; x <= b.x; ++x) cells[key(x, y, z)].push_back(i);
        }
    }
    /// Every piece whose cells touch the box [lo, hi] (and the big ones), each once (`stamp`/`mark`: per caller).
    template <class F> void region(const glm::dvec3& a, const glm::dvec3& b, std::vector<uint32_t>& stamp, uint32_t mark, F&& f) const {
        const glm::ivec3 ga = at(a), gb = at(b);
        auto visit = [&](int i) { if (stamp[(size_t)i] != mark) { stamp[(size_t)i] = mark; f(i); } };
        for (int z = ga.z; z <= gb.z; ++z) for (int y = ga.y; y <= gb.y; ++y) for (int x = ga.x; x <= gb.x; ++x)
            if (auto it = cells.find(key(x, y, z)); it != cells.end()) for (int i : it->second) visit(i);
        for (int i : big) visit(i);
    }
    template <class F> void near(const glm::dvec3& p, F&& f) const {
        const glm::ivec3 g = at(p);
        if (auto it = cells.find(key(g.x, g.y, g.z)); it != cells.end()) for (int i : it->second) if (f(i)) return;
        for (int i : big) if (f(i)) return;
    }
};

} // namespace

BakePiece boxPiece(const glm::dvec3& center, const glm::dquat& rot, const glm::dvec3& size, uint32_t tag) {
    const glm::dmat3 R(rot);
    const glm::dvec3 h = size * 0.5;
    BakePiece p;
    p.tag = tag;
    const double us[4] = { -1, 1, 1, -1 }, vs[4] = { -1, -1, 1, 1 };
    for (int i = 0; i < 4; ++i) {
        p.capA.push_back(center + R * glm::dvec3(-h.x, us[i] * h.y, vs[i] * h.z));
        p.capB.push_back(center + R * glm::dvec3(h.x, us[i] * h.y, vs[i] * h.z));
    }
    return p;
}

bool insidePiece(const BakePiece& piece, const glm::dvec3& p, double margin) {
    const Prism r = makePrism(piece);
    return r.ok && inside(r, p, margin);
}

PieceBakeStats bakePieces(const std::vector<BakePiece>& pieces, BakedMesh& out, const PieceBakeOptions& opt) {
    const auto t0 = std::chrono::steady_clock::now();
    PieceBakeStats s;
    out = BakedMesh{};
    s.pieces = (int)pieces.size();
    std::vector<Prism> prisms;
    prisms.reserve(pieces.size());
    for (const BakePiece& p : pieces) prisms.push_back(makePrism(p));
    Grid grid;
    if (!opt.keepBuried) grid.build(prisms, opt.touchMargin);

    const glm::dvec3 up = glm::normalize(opt.up);
    // A fixed horizontal axis for floors: whichever world axis lies flattest.
    glm::dvec3 hx = std::abs(up.x) < 0.9 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0);
    hx = glm::normalize(hx - up * glm::dot(hx, up));
    // Per thread: which pieces a region query has already given (a stamp per query, no clearing).
    auto stampOf = [&]() -> std::vector<uint32_t>& {
        thread_local std::vector<uint32_t> st;
        if (st.size() < prisms.size()) st.assign(prisms.size(), 0);
        return st;
    };
    auto nextMark = [&]() -> uint32_t {
        thread_local uint32_t mark = 0;
        if (++mark == 0) { stampOf().assign(prisms.size(), 0); mark = 1; }
        return mark;
    };
    // The piece that covered the last probe is asked first: on a buried face it is nearly always the same one (the
    // mortar behind the bricks, the plaster over them).
    auto covered = [&](const glm::dvec3& p, int self) {
        thread_local int last = -1;
        if (last >= 0 && last != self && (size_t)last < prisms.size() && inside(prisms[(size_t)last], p, opt.touchMargin)) return true;
        bool hit = false;
        grid.near(p, [&](int i) {
            if (i == self || i == last) return false;
            if (inside(prisms[(size_t)i], p, opt.touchMargin)) { hit = true; last = i; return true; }
            return false;
        });
        return hit;
    };
    // Is a face buried? Samples: its centre, and its corners and edge midpoints pulled `edgeInset` towards the centre
    // (a concave cap adds its triangles' centres: its own centre may lie outside it). All covered → buried.
    auto buried = [&](const std::vector<glm::dvec3>& V, const std::vector<uint32_t>& tri, const glm::dvec3& nrm, int self) {
        glm::dvec3 g(0.0);
        for (const glm::dvec3& q : V) g += q;
        g /= (double)V.size();
        auto probe = [&](const glm::dvec3& q) { return covered(q + nrm * opt.probeOut, self); };
        auto toward = [&](const glm::dvec3& q, const glm::dvec3& c) {
            const double L = glm::length(c - q);
            return L > 1e-12 ? q + (c - q) * (std::min(opt.edgeInset, 0.5 * L) / L) : c;
        };
        bool convex = true;   // the sides are; most caps (bricks) too
        for (size_t i = 0; i < V.size() && convex; ++i) {
            const glm::dvec3 e0 = V[(i + 1) % V.size()] - V[i], e1 = V[(i + 2) % V.size()] - V[(i + 1) % V.size()];
            convex = glm::dot(glm::cross(e0, e1), nrm) >= -1e-15;
        }
        if (convex) {
            if (!probe(g)) return false;
            for (size_t i = 0; i < V.size(); ++i)
                if (!probe(toward(V[i], g)) || !probe(toward((V[i] + V[(i + 1) % V.size()]) * 0.5, g))) return false;
        } else {
            for (size_t t = 0; t + 2 < tri.size(); t += 3) {   // concave: its own centre may be outside it — per triangle
                const glm::dvec3 a = V[tri[t]], b = V[tri[t + 1]], c = V[tri[t + 2]];
                const glm::dvec3 tg = (a + b + c) / 3.0;
                if (!probe(tg)) return false;
                for (const glm::dvec3& q : { a, b, c, (a + b) * 0.5, (b + c) * 0.5, (c + a) * 0.5 })
                    if (!probe(toward(q, tg))) return false;
            }
        }
        // ⚠️ THE GAPS. Samples at fixed places can all land on pieces and miss a 1 cm joint between them: a mortar face
        // behind a whole wall of bricks would go, and the joints would show the inside of the wall. A gap in what covers
        // a face always runs along the EDGE of some covering piece — so just outside every corner and edge of every
        // piece near the face (projected on it) is asked too, where it falls on the face. Then no gap is missed,
        // whatever the face's size.
        glm::dvec3 fu = glm::cross(nrm, std::abs(nrm.x) < 0.9 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0));
        fu = glm::normalize(fu);
        const glm::dvec3 fv = glm::cross(nrm, fu);
        std::vector<glm::dvec2> f2(V.size());
        glm::dvec3 lo = V[0], hi = V[0];
        for (size_t i = 0; i < V.size(); ++i) { f2[i] = { glm::dot(V[i], fu), glm::dot(V[i], fv) }; lo = glm::min(lo, V[i]); hi = glm::max(hi, V[i]); }
        const double inset = opt.edgeInset;
        auto onFace = [&](const glm::dvec2& q) {   // inside the face, at least `inset` from its edges
            bool in = false;
            double best = 1e300;
            for (size_t i = 0, j = f2.size() - 1; i < f2.size(); j = i++) {
                const glm::dvec2 &a = f2[i], &b = f2[j];
                if ((a.y > q.y) != (b.y > q.y) && q.x < (b.x - a.x) * (q.y - a.y) / (b.y - a.y) + a.x) in = !in;
                best = std::min(best, segDist2(q, a, b));
            }
            return in && best >= inset * inset;
        };
        const double plane = glm::dot(nrm, V[0]) + opt.probeOut;
        const double push = 2.0 * opt.touchMargin + 1e-4;   // out of the neighbour's widened border
        const glm::dvec3 reach(opt.probeOut + opt.touchMargin);
        bool visible = false;
        grid.region(lo - reach, hi + reach, stampOf(), nextMark(), [&](int i) {
            if (visible || i == self) return;
            const Prism& r = prisms[(size_t)i];
            const double gb = push + opt.probeOut + opt.touchMargin;
            if (r.lo.x > hi.x + gb || r.lo.y > hi.y + gb || r.lo.z > hi.z + gb ||
                r.hi.x < lo.x - gb || r.hi.y < lo.y - gb || r.hi.z < lo.z - gb) return;   // its box misses the face
            // Only pieces that reach the probe plane can cover anything on it.
            const glm::dvec3 bc = (r.lo + r.hi) * 0.5, be = (r.hi - r.lo) * 0.5;
            const double pc = glm::dot(nrm, bc), pe = glm::dot(glm::abs(nrm), be);
            if (pc - pe > plane + opt.touchMargin || pc + pe < plane - opt.touchMargin) return;
            const size_t k = r.A.size();
            const int caps = std::abs(glm::dot(r.n, nrm)) > 0.999 ? 1 : 2;   // caps parallel to the face: both project the same
            for (int cap = 0; cap < caps && !visible; ++cap) {
                const std::vector<glm::dvec3>& C = cap ? r.B : r.A;
                // The cap's outline on the face (u, v), its centre, and the points just outside its corners and edges.
                glm::dvec2 c2(0.0);
                std::vector<glm::dvec2> o2(k);
                for (size_t j = 0; j < k; ++j) { o2[j] = { glm::dot(C[j], fu), glm::dot(C[j], fv) }; c2 += o2[j]; }
                c2 /= (double)k;
                for (size_t j = 0; j < k && !visible; ++j) {
                    const glm::dvec2 a = o2[j], b = o2[(j + 1) % k];
                    glm::dvec2 out = a - c2;
                    glm::dvec2 m = (a + b) * 0.5, e = b - a, dm = m - c2;
                    const double el = glm::length(e);
                    if (el > 1e-12) { e /= el; dm -= e * glm::dot(dm, e); }
                    for (const auto& [q, d] : { std::pair<glm::dvec2, glm::dvec2>{ a, out }, std::pair<glm::dvec2, glm::dvec2>{ m, dm } }) {
                        const double dl = glm::length(d);
                        if (dl < 1e-12) continue;
                        const glm::dvec2 t = q + d * (push / dl);
                        if (!onFace(t)) continue;
                        const glm::dvec3 w = fu * t.x + fv * t.y + nrm * plane;
                        if (!covered(w, self)) { visible = true; break; }
                    }
                }
            }
        });
        if (visible) return false;
        return true;
    };
    struct Chunk { BakedMesh mesh; int facesTotal = 0, facesVisible = 0; };
    // One face: its corners (counter-clockwise seen from outside), triangles over them, outward normal.
    auto face = [&](Chunk& ch, int self, const std::vector<glm::dvec3>& V, const std::vector<uint32_t>& tri, const glm::dvec3& nrm) {
        ++ch.facesTotal;
        if (tri.empty()) return;
        if (!opt.keepBuried && buried(V, tri, nrm, self)) return;
        ++ch.facesVisible;
        BakedMesh& o = ch.mesh;
        const uint32_t base = (uint32_t)o.positions.size();
        // Planar axes of the face: a wall's u runs along it, v up. A horizontal face (within ~11°): u along its longest
        // edge, the piece's length (a floor board's grain follows the board, whichever way the room runs; a brick's
        // top along the wall); a face without a long edge keeps fixed axes.
        glm::dvec3 tu = glm::cross(up, nrm), tv = up;
        if (glm::dot(tu, tu) < 0.04) {
            tu = hx;
            double best = 0.0;
            for (size_t i = 0; i < V.size(); ++i) {
                glm::dvec3 d = V[(i + 1) % V.size()] - V[i];
                d -= up * glm::dot(d, up);
                const double l2 = glm::dot(d, d);
                if (l2 > best * 1.0001) { best = l2; tu = d; }
            }
            tu = best > 1e-12 ? glm::normalize(tu) : hx;
            if (glm::dot(tu, hx) < -1e-9 || (std::abs(glm::dot(tu, hx)) <= 1e-9 && glm::dot(tu, glm::cross(up, hx)) < 0.0)) tu = -tu;   // one sense per axis: neighbours tile on
            tv = glm::cross(up, tu);
        } else tu = glm::normalize(tu);
        for (const glm::dvec3& q : V) {
            o.positions.push_back(glm::vec3(q - opt.origin));
            o.normals.push_back(glm::vec3(nrm));
            o.uv.push_back(glm::vec2((float)glm::dot(q, tu), (float)glm::dot(q, tv)));
            o.tangents.push_back(glm::vec3(tu));
            o.piece.push_back((uint32_t)self);
        }
        for (uint32_t i : tri) o.indices.push_back(base + i);
    };
    auto bakeRange = [&](Chunk& ch, int from, int to) {
        std::vector<glm::dvec3> V;
        for (int pi = from; pi < to; ++pi) {
            const Prism& r = prisms[(size_t)pi];
            if (!r.ok) continue;
            const size_t k = r.A.size();
            const std::vector<uint32_t> capTri = triangulate(r.a2);   // counter-clockwise about n
            // Cap B looks along +n: as triangulated. Cap A looks along −n: reversed.
            std::vector<uint32_t> rev(capTri.size());
            for (size_t t = 0; t + 2 < capTri.size(); t += 3) { rev[t] = capTri[t]; rev[t + 1] = capTri[t + 2]; rev[t + 2] = capTri[t + 1]; }
            face(ch, pi, r.A, rev, -r.n);
            face(ch, pi, r.B, capTri, r.n);
            for (size_t i = 0; i < k; ++i) {
                const size_t j = (i + 1) % k;
                const glm::dvec3 e = r.A[j] - r.A[i];
                if (glm::dot(e, e) < 1e-24 && glm::dot(r.B[j] - r.B[i], r.B[j] - r.B[i]) < 1e-24) continue;
                glm::dvec3 nn = glm::cross(glm::dot(e, e) > 1e-24 ? e : r.B[j] - r.B[i], r.n);   // outward for a counter-clockwise outline
                if (glm::dot(nn, nn) < 1e-30) continue;
                nn = glm::normalize(nn);
                V = { r.A[i], r.A[j], r.B[j], r.B[i] };
                face(ch, pi, V, { 0, 1, 2, 0, 2, 3 }, nn);
            }
        }
    };
    // In chunks of pieces on several threads (the bake only reads the pieces), joined IN ORDER: the same mesh as one
    // thread would make.
    const int np = (int)prisms.size();
    // On the engine's pool (`Core/Jobs`: it owns the threads; the caller works too, so this is fine inside a job).
    const unsigned hw = Core::Jobs::jobs().workerCount() + 1;
    const int nChunks = std::clamp(np / 2000, 1, (int)std::min(hw, 32u));
    std::vector<Chunk> chunks((size_t)nChunks);
    Core::Jobs::jobs().parallelFor(0, (size_t)nChunks, [&](size_t c) {
        bakeRange(chunks[c], (int)((int64_t)np * (int64_t)c / nChunks), (int)((int64_t)np * (int64_t)(c + 1) / nChunks));
    }, Core::Jobs::Priority::Streaming);
    for (Chunk& ch : chunks) {
        s.facesTotal += ch.facesTotal;
        s.facesVisible += ch.facesVisible;
        const uint32_t base = (uint32_t)out.positions.size();
        BakedMesh& m = ch.mesh;
        out.positions.insert(out.positions.end(), m.positions.begin(), m.positions.end());
        out.normals.insert(out.normals.end(), m.normals.begin(), m.normals.end());
        out.uv.insert(out.uv.end(), m.uv.begin(), m.uv.end());
        out.tangents.insert(out.tangents.end(), m.tangents.begin(), m.tangents.end());
        out.piece.insert(out.piece.end(), m.piece.begin(), m.piece.end());
        for (uint32_t i : m.indices) out.indices.push_back(base + i);
    }
    s.vertices = (int)out.positions.size();
    s.triangles = (int)out.indices.size() / 3;
    s.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return s;
}

} // namespace Haruka::Game::Construction
