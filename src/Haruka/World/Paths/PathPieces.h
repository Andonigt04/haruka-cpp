#pragma once
/**
 * @file World/Paths/PathPieces.h
 * @brief PIECES LAID ALONG A PATH (13-12): a road's stones, a quay's setts, a track's sleepers — any pieces designed in
 * PATH COORDINATES (s along the path, o across it, h over it) and laid on a path the world gives (its points on the
 * ground). The design comes from a file (`HPP1`, written by the editor's plans: `plan_roads.h`); the world only says where
 * the path lies (`PathFrame` per path point: on a road, the levelled bed). A piece bends with the path: on a curve it is a
 * trapezoid, the joints keep their width.
 *
 * Always: its FLAT pieces (a road's bed), ONE mesh for the whole path, of its pieces' average colour (what the eye
 * resolves from afar; in the joints, near, it reads as mortar). 13-12: one bed per chunk was ~2 300 objects for the
 * capital — a draw and a cluster job each, 20 ms of CPU. By CHUNKS of the path (`kChunkM` along it), near — while its
 * smallest pieces are a few pixels on screen (`update`: px, not distance rings) — every other piece is drawn, its top
 * and its sides, one mesh per material. The near meshes are built on the job pool and uploaded within a time budget per frame;
 * a chunk that goes far again drops them.
 *
 * Generic: it knows no roads. Its scene objects are plain mesh objects (`MeshRendererComponent`).
 */
#include <glm/glm.hpp>
#include "Haruka/Renderer/Mesh.h"

#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace Haruka::Core::Scene { class SceneManager; struct SceneObject; }

namespace Haruka::World::Paths {

/// The design: what a path-pieces file holds.
struct PathPiecesData {
    struct Material { glm::vec3 color{ 0.7f }; float bottom = 0.0f, top = 0.0f, variation = 0.0f; bool flat() const { return top <= bottom; } };
    struct Piece { uint8_t mat = 0; uint8_t count = 0; uint32_t first = 0; float s0 = 0, s1 = 0; };   ///< corners in `verts`
    std::vector<float>     S;          ///< arc length of each path point (the design's)
    std::vector<Material>  mats;
    std::vector<Piece>     pieces;     ///< sorted by their middle s
    std::vector<glm::vec2> verts;      ///< (s, o) corners, counter-clockwise
    /// GROUND to level besides the path's band (version 2: a road's junction corners): convex polygons in (s, o). The
    /// world that lays the path levels them with it (a road system: at its bed there).
    std::vector<std::vector<glm::vec2>> ground;

    bool load(const std::string& path, std::string* error = nullptr);
    double length() const { return S.empty() ? 0.0 : S.back(); }
};

/// Where a path point lies in the world: its point (on the ground it is laid on), its left (+o) and its up (+h). Unit.
struct PathFrame { glm::dvec3 center{ 0.0 }, left{ 1.0, 0.0, 0.0 }, up{ 0.0, 1.0, 0.0 }; };

/// A mesh as plain arrays (what `MeshRendererComponent::setMesh` takes), relative to `origin`.
struct PathMesh {
    std::vector<glm::vec3> pos, nrm;
    std::vector<unsigned int> idx;
    glm::dvec3 origin{ 0.0 };
    bool empty() const { return idx.empty(); }
};

class PathPieces {
public:
    static constexpr double kChunkM = 32.0;

    PathPieces() = default;
    ~PathPieces();
    PathPieces(const PathPieces&) = delete;
    PathPieces& operator=(const PathPieces&) = delete;

    /** @brief The design and where its path lies (`frames.size()` == the design's path points; otherwise they are
     *  matched by arc length). Its objects go into `scene` named `name#chunk/…`. */
    bool init(std::shared_ptr<const PathPiecesData> data, std::vector<PathFrame> frames, const std::string& name,
              Core::Scene::SceneManager* scene);
    /// Removes its objects from the scene.
    void clear();
    /// Forgets everything WITHOUT touching the scene (it may be gone): what is in it stays the scene's.
    void release();

    /** @brief Per frame: which chunks are near (`pxPerRadian` = viewport height / (2·tan(fov/2))), their meshes built on
     *  the pool and uploaded while `budgetMs` lasts (it is spent: shared by every path). */
    void update(const glm::dvec3& eye, double pxPerRadian, double& budgetMs);

    size_t chunkCount() const { return m_chunks.size(); }
    size_t nearCount() const;
    size_t pieceCount() const { return m_data ? m_data->pieces.size() : 0; }

    // ── Pure (tests) ──────────────────────────────────────────────────────────────────────────────────────────────────
    /// The world point at (s, o, h).
    static glm::dvec3 place(const PathPiecesData& d, const std::vector<PathFrame>& f, double s, double o, double h,
                            glm::dvec3* up = nullptr, glm::dvec3* fwd = nullptr);
    /// Pieces [first, end) of material `mat` (each with its top and sides; a flat one its top) relative to `origin`.
    /// `mat` < 0: every FLAT piece (the bed), whatever its material.
    static void buildMesh(const PathPiecesData& d, const std::vector<PathFrame>& f, size_t first, size_t end, int mat,
                          const glm::dvec3& origin, PathMesh& out);

private:
    struct Chunk {
        size_t first = 0, end = 0;          // pieces
        glm::dvec3 center{ 0.0 };
        double radius = 0.0, minPieceM = 1.0;
        glm::vec3 farColor{ 0.7f }, bedColor{ 0.7f };
        bool near = false;          // wanted near
        bool nearShown = false;     // its pieces are drawn
        std::future<std::vector<Renderer::Mesh::SimpleCpu>> job;   // the near meshes, one per material (built: only uploaded here)
        std::vector<std::shared_ptr<Core::Scene::SceneObject>> objs;   // [0] the bed, then one per material
        std::vector<char> inScene;                                       // added to the scene (once)
    };
    std::shared_ptr<Core::Scene::SceneObject> makeObject(const std::string& name, const glm::vec3& color) const;

    std::shared_ptr<const PathPiecesData> m_data;
    std::shared_ptr<const std::vector<PathFrame>> m_frames;
    std::vector<Chunk> m_chunks;
    std::shared_ptr<Core::Scene::SceneObject> m_bed;   // the whole path's flat pieces
    std::future<Renderer::Mesh::SimpleCpu> m_bedJob;
    bool m_bedShown = false;
    std::string m_name;
    Core::Scene::SceneManager* m_scene = nullptr;
};

} // namespace Haruka::World::Paths
