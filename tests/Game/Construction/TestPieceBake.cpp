// ================================================================================================
// Tests of the PIECE BAKE (Game/Construction/PieceBake.h): a build of pieces as one mesh without the faces nobody
// can see. Boxes (what Survival's PrefabBake bakes: hulls, prefabs) and any prism between two parallel caps (bricks cut
// by an arch, mitred pieces, voussoirs, a mortar core). Geometry only, no GL.
// ================================================================================================
#include "Common/TestCommon.h"

#include "Haruka/Game/Construction/PieceBake.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <vector>

namespace {
using namespace Haruka::Game::Construction;
const glm::dquat kNoRot{ 1.0, 0.0, 0.0, 0.0 };

PieceBakeStats bake(const std::vector<BakePiece>& p, bool keep = false) {
    BakedMesh m;
    PieceBakeOptions o;
    o.keepBuried = keep;
    return bakePieces(p, m, o);
}

// A prism from a polygon in the x–z plane (y = 0 … depth): how a wall piece is made (its outline on the wall's face).
BakePiece slab(const std::vector<glm::dvec2>& outline, double y0, double y1, uint32_t tag = 0) {
    BakePiece p;
    p.tag = tag;
    for (const glm::dvec2& q : outline) { p.capA.push_back({ q.x, y0, q.y }); p.capB.push_back({ q.x, y1, q.y }); }
    return p;
}

void testBoxes() {
    beginTest("piece_bake_boxes");
    {
        const PieceBakeStats s = bake({ boxPiece({ 0, 0, 0 }, kNoRot, { 1, 1, 1 }) });
        CHECK(s.facesVisible == 6 && s.triangles == 12 && s.vertices == 24, "a box alone keeps its six faces, twelve triangles");
    }
    {
        // Two touching boxes lose EXACTLY the two faces of the contact; the counterproof keeps all twelve.
        const std::vector<BakePiece> two{ boxPiece({ 0, 0, 0 }, kNoRot, { 1, 1, 1 }), boxPiece({ 1, 0, 0 }, kNoRot, { 1, 1, 1 }) };
        CHECK(bake(two).facesVisible == 10, "two touching boxes: the contact's two faces go");
        CHECK(bake(two, true).facesVisible == 12, "counterproof: every face kept");
    }
    CHECK(bake({ boxPiece({ 0, 0, 0 }, kNoRot, { 1, 1, 1 }), boxPiece({ 1.2, 0, 0 }, kNoRot, { 1, 1, 1 }) }).facesVisible == 12,
          "two boxes apart hide nothing");
    // Half covered: a small box against a big face covers part of it: the big face stays (no hole); the small one goes.
    CHECK(bake({ boxPiece({ 0, 0, 0 }, kNoRot, { 1, 1, 1 }), boxPiece({ 0.75, 0, 0 }, kNoRot, { 0.5, 0.5, 0.5 }) }).facesVisible == 11,
          "a face covered in part stays whole; the one fully against the other goes");
    {
        std::vector<BakePiece> row;
        for (int i = 0; i < 20; ++i) row.push_back(boxPiece({ i * 1.0, 0, 0 }, kNoRot, { 1, 1, 1 }));
        CHECK(bake(row).facesVisible == 120 - 38, "a row of 20 boxes loses the 38 faces of its 19 contacts");
    }
    {
        const glm::dquat r = glm::angleAxis(0.7, glm::normalize(glm::dvec3(1, 2, 3)));
        const glm::dvec3 step = glm::dmat3(r) * glm::dvec3(1, 0, 0);
        CHECK(bake({ boxPiece({ 3, 4, 5 }, r, { 1, 1, 1 }), boxPiece(glm::dvec3(3, 4, 5) + step, r, { 1, 1, 1 }) }).facesVisible == 10,
              "turned boxes: same as straight");
    }
}

void testPrisms() {
    beginTest("piece_bake_prisms");
    {
        // A trapezoid (a piece at a mitre: its caps differ) — inside where its section says, not in its bounding box.
        BakePiece p;
        p.capA = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } };
        p.capB = { { 0, 1, 0 }, { 1.5, 1, 0 }, { 1.5, 1, 1 }, { 0, 1, 1 } };
        CHECK(insidePiece(p, { 1.2, 0.9, 0.5 }), "inside the wide end");
        CHECK(!insidePiece(p, { 1.2, 0.1, 0.5 }), "outside the narrow end (in the bounds)");
        CHECK(insidePiece(p, { 1.101, 0.1, 0.5 }, 0.003) == false && insidePiece(p, { 1.002, 0.0, 0.5 }, 0.003), "the margin widens it a few mm");
    }
    {
        // A concave piece (an L: a stone cut round a corner of an opening): the notch is outside.
        const BakePiece L = slab({ { 0, 0 }, { 2, 0 }, { 2, 1 }, { 1, 1 }, { 1, 2 }, { 0, 2 } }, 0, 0.3);
        CHECK(insidePiece(L, { 0.5, 0.15, 1.5 }) && !insidePiece(L, { 1.5, 0.15, 1.5 }), "concave: the notch is not inside");
        const PieceBakeStats s = bake({ L });
        CHECK(s.facesVisible == 8 && s.triangles == 2 * 4 + 6 * 2, "an L: two caps of 4 triangles and six sides");
        // A box filling the notch hides the two inner sides of the L.
        CHECK(bake({ L, slab({ { 1, 1 }, { 2, 1 }, { 2, 2 }, { 1, 2 } }, 0, 0.3) }).facesVisible == 8 - 2 + 6 - 2, "the notch filled: its two contacts go both ways");
    }
    {
        // A brick wall rendered both faces: 2 cm of plaster each side, a mortar core, bricks with 1 cm joints in it. Only
        // the bricks' faces at the ends and the top and bottom can be seen; the rest of every brick is buried.
        std::vector<BakePiece> p;
        const double L = 2.0, H = 0.6, t = 0.24, j = 0.01;
        p.push_back(slab({ { 0, 0 }, { L, 0 }, { L, H }, { 0, H } }, -t / 2 - 0.02, -t / 2, 1));   // plaster
        p.push_back(slab({ { 0, 0 }, { L, 0 }, { L, H }, { 0, H } }, t / 2, t / 2 + 0.02, 1));     // plaster
        const double rec = 0.008;   // the mortar is recessed from the faces that can be seen (ends, top, bottom)
        p.push_back(slab({ { rec, rec }, { L - rec, rec }, { L - rec, H - rec }, { rec, H - rec } }, -t / 2, t / 2, 2));   // mortar
        int bricks = 0;
        for (int r = 0; r < 8; ++r)
            for (double x = (r & 1) ? -0.125 : 0.0; x < L - 1e-9; x += 0.25) {
                const double xa = std::max(0.0, x + j / 2), xb = std::min(L, x + 0.25 - j / 2);
                const double ya = r * 0.075 + (r ? j / 2 : 0.0), yb = (r + 1) * 0.075 - (r < 7 ? j / 2 : 0.0);
                if (xb - xa < 0.02) continue;
                p.push_back(slab({ { xa, ya }, { xb, ya }, { xb, yb }, { xa, yb } }, -t / 2, t / 2, 3));
                ++bricks;
            }
        BakedMesh m;
        const PieceBakeStats s = bakePieces(p, m);
        int brickFaces = 0;
        for (size_t v = 0; v < m.piece.size(); v += 4) if (p[m.piece[v]].tag == 3) ++brickFaces;
        // Seen: the bricks' ends at the wall's ends, the beds of the bottom course and the tops of the top one, and the
        // faces looking into the recessed joints next to them. Not the faces against the plaster or the full joints.
        int ends = 0;
        for (size_t v = 0; v < m.piece.size(); v += 4)
            if (p[m.piece[v]].tag == 3 && std::abs(std::abs(m.normals[v].x) - 1.0f) < 1e-6f && (m.positions[v].x < 0.006f || m.positions[v].x > L - 0.006f)) ++ends;
        CHECK(ends == 16, "the bricks' ends at both ends of the wall are drawn (8 courses × 2)");
        CHECK(brickFaces < 2 * bricks, "rendered brick wall: under a third of the brick faces drawn");
        CHECK(s.facesVisible < bake(p, true).facesVisible / 3, "rendered brick wall: under a third of the faces drawn");
    }
    {
        // A slab far bigger than the pieces on it (the grid's big list): the pieces' beds on it are still found.
        std::vector<BakePiece> p{ boxPiece({ 0, 0, -0.5 }, kNoRot, { 400, 400, 1 }) };
        for (int i = 0; i < 10; ++i) p.push_back(boxPiece({ i * 0.3, 0, 0.1 }, kNoRot, { 0.2, 0.2, 0.2 }));
        CHECK(bake(p).facesVisible == 6 + 10 * 5, "pieces on a huge slab: each loses its bed");
    }
    {
        // Far from the origin: output relative to `origin`, still exact.
        BakedMesh m;
        PieceBakeOptions o;
        o.origin = { 6.4e6, 0, 0 };
        bakePieces({ boxPiece({ 6.4e6 + 1.0, 2, 3 }, kNoRot, { 1, 1, 1 }) }, m, o);
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (const glm::vec3& q : m.positions) { lo = glm::min(lo, q); hi = glm::max(hi, q); }
        CHECK(std::abs(lo.x - 0.5f) < 1e-6f && std::abs(hi.x - 1.5f) < 1e-6f, "positions relative to the origin");
        bool out = true;
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            const glm::vec3 a = m.positions[m.indices[t]], b = m.positions[m.indices[t + 1]], c = m.positions[m.indices[t + 2]];
            const glm::vec3 g = (a + b + c) / 3.0f - glm::vec3(1, 2, 3);
            if (glm::dot(glm::cross(b - a, c - a), g) <= 0.0f) out = false;
        }
        CHECK(out, "counter-clockwise seen from outside");
    }
}

} // namespace

HARUKA_REGISTER_TESTS({ "piece_bake_boxes", testBoxes }, { "piece_bake_prisms", testPrisms });

#include "Haruka/Game/Construction/PieceFile.h"
namespace {
void testFileAndUv() {
    beginTest("piece_file_uv");
    {
        PieceFile f;
        f.materials = { { 3, 0.5f }, { -1, 1.0f } };
        f.pieces = { boxPiece({ 1, 2, 3 }, kNoRot, { 0.25, 0.1, 0.075 }, 0), slab({ { 0, 0 }, { 2, 0 }, { 2, 1 }, { 1, 1 }, { 1, 2 }, { 0, 2 } }, 0, 0.3, 1) };
        const std::vector<uint8_t> b = writePieceFile(f);
        PieceFile g;
        std::string err;
        CHECK(parsePieceFile(b.data(), b.size(), g, err), "a written piece file reads back");
        bool same = g.materials.size() == 2 && g.materials[0].gltfMaterial == 3 && g.materials[0].tile == 0.5f && g.pieces.size() == 2 &&
                    g.pieces[1].capA.size() == 6 && g.pieces[1].tag == 1;
        for (size_t i = 0; same && i < 2; ++i)
            for (size_t k = 0; k < f.pieces[i].capA.size(); ++k)
                same = glm::length(g.pieces[i].capA[k] - f.pieces[i].capA[k]) < 1e-6 && glm::length(g.pieces[i].capB[k] - f.pieces[i].capB[k]) < 1e-6;
        CHECK(same, "and is the same pieces");
        CHECK(!parsePieceFile(b.data(), b.size() - 1, g, err) && !parsePieceFile(b.data() + 1, b.size() - 1, g, err), "a cut or wrong file is refused");
    }
    {
        // Planar UVs: on a wall face u runs along it and v up, in metres, continuous across two pieces of the face.
        BakedMesh m;
        bakePieces({ boxPiece({ 0.5, 0, 0.5 }, kNoRot, { 1, 0.2, 1 }), boxPiece({ 1.5, 0, 0.5 }, kNoRot, { 1, 0.2, 1 }) }, m);
        float uMin = 1e9f, uMax = -1e9f, vMin = 1e9f, vMax = -1e9f;
        for (size_t i = 0; i < m.positions.size(); ++i)
            if (m.normals[i].y < -0.99f) { uMin = std::min(uMin, m.uv[i].x); uMax = std::max(uMax, m.uv[i].x); vMin = std::min(vMin, m.uv[i].y); vMax = std::max(vMax, m.uv[i].y); }
        CHECK(std::abs((uMax - uMin) - 2.0f) < 1e-5f && std::abs(vMin) < 1e-5f && std::abs(vMax - 1.0f) < 1e-5f, "wall face: u along (2 m over both), v up (0..1)");
        bool tangentsOk = m.tangents.size() == m.positions.size();
        for (size_t i = 0; tangentsOk && i < m.positions.size(); ++i) tangentsOk = std::abs(glm::dot(m.tangents[i], m.normals[i])) < 1e-5f;
        CHECK(tangentsOk, "tangents lie in their faces");
    }
    {
        // A floor's top: u along the piece's length, whichever way it runs (a board's grain follows the board), and the
        // same sense for boards both ways so the texture tiles on; boards along x keep the old fixed axes.
        BakedMesh mx, my;   // up = +z (the default)
        bakePieces({ boxPiece({ 0, 0, 0 }, kNoRot, { 4, 0.2, 0.04 }) }, mx);
        bakePieces({ boxPiece({ 0, 0, 0 }, kNoRot, { 0.2, 4, 0.04 }) }, my);
        auto topSpan = [](const BakedMesh& m, glm::vec3& tan) {
            float uMin = 1e9f, uMax = -1e9f;
            for (size_t i = 0; i < m.positions.size(); ++i)
                if (m.normals[i].z > 0.99f) { uMin = std::min(uMin, m.uv[i].x); uMax = std::max(uMax, m.uv[i].x); tan = m.tangents[i]; }
            return uMax - uMin;
        };
        glm::vec3 tx{}, ty{};
        const float sx = topSpan(mx, tx), sy = topSpan(my, ty);
        CHECK(std::abs(sx - 4.0f) < 1e-5f && std::abs(sy - 4.0f) < 1e-5f, "a floor board's top: u runs its 4 m length, either way");
        CHECK(std::abs(tx.x - 1.0f) < 1e-6f && std::abs(ty.y - 1.0f) < 1e-6f, "its tangent along the board");
    }
    {
        // A file baked into parts by material: two bricks (material 0, tile 0.5) on a slab (material 1); y up (glTF).
        PieceFile f;
        f.materials = { { 7, 0.5f }, { 2, 1.0f } };
        f.pieces = { boxPiece({ 0.5, 0.5, 0 }, kNoRot, { 1, 1, 1 }, 0), boxPiece({ 1.5, 0.5, 0 }, kNoRot, { 1, 1, 1 }, 0),
                     boxPiece({ 1, -0.5, 0 }, kNoRot, { 4, 1, 4 }, 1) };
        PieceBakeStats st;
        const std::vector<BakedPart> parts = bakePieceFile(f, { 0, 1, 0 }, &st);
        CHECK(parts.size() == 2 && parts[0].gltfMaterial == 7 && parts[1].gltfMaterial == 2, "one part per material used, its glTF material");
        size_t tris = 0;
        for (const BakedPart& p : parts) tris += p.indices.size() / 3;
        CHECK(tris == (size_t)st.triangles && st.facesVisible == 6 + 4 + 4, "all the bake's triangles; bricks lose contact and bed faces");
        float vMax = 0.0f;
        for (size_t i = 0; i < parts[0].positions.size(); ++i) if (std::abs(parts[0].normals[i].z) > 0.99f) vMax = std::max(vMax, parts[0].uv[i].y);
        CHECK(std::abs(vMax - 2.0f) < 1e-5f, "UVs ÷ the material's tile (1 m up at 0.5 m a tile = 2)");
    }
}
} // namespace
HARUKA_REGISTER_TESTS({ "piece_file_uv", testFileAndUv });
