/**
 * @file SolidFootprints.h
 * @brief WHERE A SOLID STANDS ON THE GROUND: nothing grows there. Every solid the physics knows counts (a wall, a quay, a
 *        column, a house, a piece the player placed) without being marked by hand: its own collision shape says where it rests.
 *
 * A platform that levels the ground already says what covers it (`TerrainPads::surfaceAt` → `fertility`). A solid that only
 * STANDS on the terrain said nothing, and plants came out through it.
 *
 *   · MESH: baked once per file, on a worker, into a grid seen from above (`Shape`): for each cell, the height span of its
 *     LOWEST solid (a vertical ray through the closed mesh). An arch lets plants grow under it, its pillars do not.
 *   · BOX: tested as it is.
 *
 * One rule, two readers: `Snapshot::blocked` (trees, on the CPU) and `lib/solid_footprints.glsl` (`ground_seed.comp`), which
 * reads what `packGpu` writes. Readers get an immutable `Snapshot`: the scatter worker keeps its own while a new one is made.
 */
#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Haruka::World {

class SolidFootprints {
public:
    static constexpr float kSkinM   = 0.15f;   ///< a top this little under the ground still counts (paving level with it)
    static constexpr float kMarginM = 0.25f;   ///< free strip around a solid (half a tuft)
    static constexpr double kMaxQueryM = 8.0;  ///< largest `radius` of `blocked`

    /// A mesh seen from above, in its own axes (+Y up, unscaled). `span` = lo | hi << 16, over [yMin, yMin + ySize]; lo > hi = nothing.
    struct Shape {
        glm::vec2 min{ 0.0f };
        float cell = 0.25f, yMin = 0.0f, ySize = 1.0f;
        int nx = 0, nz = 0;
        std::vector<uint32_t> span;
        static constexpr uint32_t kEmpty = 0x0000FFFFu;
        bool spanAt(int x, int z, float& lo, float& hi) const {
            if (x < 0 || z < 0 || x >= nx || z >= nz) return false;
            const uint32_t s = span[(size_t)z * nx + x];
            if ((s & 0xFFFFu) > (s >> 16)) return false;
            lo = yMin + ySize * (float)(s & 0xFFFFu) / 65535.0f; hi = yMin + ySize * (float)(s >> 16) / 65535.0f;
            return true;
        }
    };
    static Shape bakeShape(const std::vector<glm::vec3>& pos, const std::vector<uint32_t>& idx);

    struct Mesh { std::string path; glm::dvec3 pos{ 0.0 }; glm::dmat3 rot{ 1.0 }; double scale = 1.0; };
    struct Box  { glm::dvec3 center{ 0.0 }, half{ 0.5 }; glm::dmat3 rot{ 1.0 };
                  bool operator==(const Box& o) const { return center == o.center && half == o.half && rot == o.rot; } };

    struct Solid { glm::dvec3 pos{ 0.0 }, half{ 0.0 }; glm::dmat3 rot{ 1.0 }; double scale = 1.0, reach = 0.0; std::shared_ptr<const Shape> shape; };
    struct Snapshot {
        std::vector<Solid> solids;
        std::unordered_map<uint64_t, std::vector<uint32_t>> grid;   ///< 32 m cubes → solids that reach them
        uint64_t version = 0;

        /// Is there anything at all around `p`? Cheap: ask this first.
        bool anyNear(const glm::dvec3& p) const;
        /** @brief Is there a solid within `radius` (≤ `kMaxQueryM`) of `p`, between `y0` and `y1` metres above it? `p` = the
         *  point of the ground, `up` = its vertical. `placed` = false leaves out the boxes (what the player puts down). */
        bool blocked(const glm::dvec3& p, const glm::dvec3& up, double radius, double y0, double y1, bool placed = true) const;
    };

    /// A solid ready for a snapshot, and the snapshot of a list of them.
    static Solid solidOf(const Mesh& m, std::shared_ptr<const Shape> shape);
    static Solid solidOf(const Box& b);
    static std::shared_ptr<const Snapshot> build(std::vector<Solid> solids, uint64_t version);

    /// The scene's meshes, all of them (or only the new ones, `append`). Their files are read on the workers.
    void setMeshes(std::vector<Mesh> meshes, bool append);
    /// The boxes of the world. Nothing happens if they are the same.
    void setBoxes(std::vector<Box> boxes);
    /// Once a frame: when something changed and the shapes it needs are read, a worker makes the new snapshot (a city is
    /// thousands of solids: 20 ms) and a later call publishes it.
    void update();
    std::shared_ptr<const Snapshot> snapshot() const { return m_snap; }   ///< never null; keep it as long as needed
    void clear();

    /** @brief The solids within `halfM` of `anchor` (a square in its tangent plane) for the shader, layout in
     *  `lib/solid_footprints.glsl`. Any thread. */
    static void packGpu(const Snapshot& s, const glm::dvec3& anchor, const glm::dvec3& up, double halfM, std::vector<uint32_t>& out);

private:
    struct Loading { std::shared_future<std::shared_ptr<const Shape>> job; std::shared_ptr<const Shape> shape; bool done = false; };
    std::shared_ptr<const std::vector<Mesh>> m_meshes = std::make_shared<std::vector<Mesh>>();   ///< shared with the job that builds
    std::future<std::shared_ptr<const Snapshot>> m_building;
    std::vector<Box>  m_boxes;
    std::unordered_map<std::string, Loading> m_shapes;
    std::shared_ptr<const Snapshot> m_snap = std::make_shared<Snapshot>();
    size_t   m_pending = 0;
    bool     m_dirty = false;
    uint64_t m_version = 0;
};

} // namespace Haruka::World
