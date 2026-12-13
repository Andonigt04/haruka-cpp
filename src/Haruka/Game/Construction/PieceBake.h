#pragma once
/**
 * @file PieceBake.h
 * @brief A build made of PIECES (planks, bricks, ashlar, voussoirs, plates) as ONE mesh WITHOUT THE FACES NOBODY CAN SEE.
 *
 * A wall laid in bricks, a hull planked in boards, a fortress of ashlar: thousands of pieces, and most faces of each are
 * buried — against the next piece, the mortar, the plaster over it. Sent as they are, the GPU rasterizes all of them and
 * the neighbour covers them. This drops them BEFORE they exist: every face of every piece is sampled and the face goes
 * only if ALL its samples are inside some other piece. A face seen even in part stays whole (no holes).
 *
 * What it is NOT: view culling. A buried face is not seen from ANY camera, so it is decided once, here. What a camera
 * does not see (frustum, horizon, what the drawn frame covers) is World/ViewCull.h, every frame, on the baked mesh like
 * on anything else. Faces with air behind them (a hull's inside seen from the hold) are not buried: they stay.
 *
 * The pieces stay as data: the bake is only what is DRAWN. The structure (anchors, breaking, rigid islands) keeps every
 * piece (Construction.h; "merge while asleep, split on impact", docs/archivo/PLAN_CONSTRUCCION.md §3).
 *
 * GL-free and deterministic (same pieces → same mesh).
 */
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <vector>

namespace Haruka::Game::Construction {

/** @brief One piece: a prism between two PARALLEL flat caps, `capA[i]` and `capB[i]` the same corner on each (≥ 3 corners,
 *  same count, either winding, any shape — a brick cut by an arch is its outline). A box is 4 + 4 corners. */
struct BakePiece {
    std::vector<glm::dvec3> capA, capB;
    uint32_t tag = 0;   ///< the caller's (a colour, a material): every vertex of the piece carries its index, see BakedMesh
};

/// A box as a piece: `size` full extents, centred at `center`, turned by `rot`.
BakePiece boxPiece(const glm::dvec3& center, const glm::dquat& rot, const glm::dvec3& size, uint32_t tag = 0);

/// The visible faces, flat-shaded (each face its own vertices), counter-clockwise seen from outside.
/// UV: PLANAR, in metres, from the absolute position (before `origin`), so the texture runs on across neighbouring pieces
/// of the same face: a wall face → u along it (horizontal), v up; a floor or ceiling → u along its longest edge (a
/// board's grain follows the board), v across. Divide by the material's tile. `tangents` is the u direction (for normal maps).
struct BakedMesh {
    std::vector<glm::vec3> positions, normals;   ///< relative to PieceBakeOptions::origin
    std::vector<glm::vec2> uv;
    std::vector<glm::vec3> tangents;
    std::vector<uint32_t>  piece;                ///< per vertex: index of its piece in the input
    std::vector<uint32_t>  indices;
};

struct PieceBakeOptions {
    bool       keepBuried = false;    ///< the COUNTERPROOF: every face of every piece (same mesh otherwise)
    /// How far out of a face a sample is asked about (m). On the face it belongs to both pieces. MUST exceed touchMargin:
    /// a neighbour FLUSH with the face (a mortar core level with the bricks' ends) must not count as covering it — the
    /// probe lands just past that neighbour's widened border. Gaps up to probeOut + touchMargin count as touching.
    double     probeOut = 0.004;
    double     touchMargin = 0.001;   ///< a neighbour counts this much bigger: TOUCHING pieces share a plane, they do not overlap
    double     edgeInset = 0.002;     ///< samples this close to a face's edges (a sliver seen at an edge keeps the face)
    glm::dvec3 origin{ 0.0 };         ///< subtracted from the output positions (keeps floats precise far from 0)
    glm::dvec3 up{ 0.0, 0.0, 1.0 };   ///< "up" for the UVs (glTF models: +Y)
};

struct PieceBakeStats {
    int    pieces = 0, facesTotal = 0, facesVisible = 0, triangles = 0, vertices = 0;
    double ms = 0.0;
};

/// Bakes the pieces into `out` (cleared first). Pieces with fewer than 3 corners or different counts are skipped.
PieceBakeStats bakePieces(const std::vector<BakePiece>& pieces, BakedMesh& out, const PieceBakeOptions& opt = {});

/// Is `p` inside piece `piece` (widened by `margin`)? The test the bake uses, exposed for tests and callers.
bool insidePiece(const BakePiece& piece, const glm::dvec3& p, double margin = 0.0);

} // namespace Haruka::Game::Construction
