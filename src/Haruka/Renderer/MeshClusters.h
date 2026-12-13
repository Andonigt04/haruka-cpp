#pragma once
/**
 * @file MeshClusters.h
 * @brief ANY MESH IN SMALL PIECES (clusters of ≤ kMaxTris triangles), each with its sphere and its normal cone, so the
 *        cull (`World/ViewCull.h`) can drop the parts of ONE object that are off screen, facing away or covered,
 *        instead of the whole object or nothing.
 *
 * 13-12 (approved plan): a building at LOD0 is millions of triangles in one object; the whole-object cull keeps all of
 * them while any corner shows. Generic: nothing knows what the mesh is (house, tree, rock, grass prop).
 *
 * The clusters are built once per mesh on load (any thread, no GPU) with meshoptimizer, and the index buffer is
 * REORDERED so each cluster's triangles are contiguous: a cluster is a range `[firstIndex, firstIndex + indexCount)` of
 * the same index buffer, drawable with an ordinary (indirect) indexed draw. Same triangles, other order.
 */
#include <cstddef>
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

namespace Haruka::Renderer {

struct MeshCluster {
    glm::vec3 center{ 0.0f };   ///< sphere around the cluster's triangles (mesh space)
    float     radius = 0.0f;
    glm::vec3 coneApex{ 0.0f }; ///< normal cone (meshoptimizer): every face is back-facing from any eye where
    float     coneCutoff = 1.0f;///<   dot(normalize(apex - eye), axis) >= cutoff; cutoff 1 = no cone (never culled)
    glm::vec3 coneAxis{ 0.0f, 0.0f, 1.0f };
    uint32_t  firstIndex = 0, indexCount = 0;
};

struct MeshClusterSet {
    static constexpr size_t kMaxVerts = 64, kMaxTris = 124;
    /// Below this many triangles a mesh is not split: a whole-object test already decides it, and each cluster costs a
    /// draw command.
    static constexpr size_t kMinTris = 4 * kMaxTris;
    std::vector<MeshCluster> clusters;
    bool empty() const { return clusters.empty(); }
};

/// Splits the mesh (`positions`: `vertexCount` float3 at `strideBytes`) and REORDERS `indices` (triangle list) so each
/// cluster is one contiguous range. Meshes under `kMinTris` triangles are left as they are (empty set). Any thread.
MeshClusterSet buildMeshClusters(const float* positions, size_t vertexCount, size_t strideBytes,
                                 std::vector<uint32_t>& indices);

/// Clusters that pass a test, as index ranges with neighbours MERGED (consecutive visible clusters are one range):
/// fewer draw commands. `visible(i)` says whether cluster i is drawn.
template <class Visible>
void visibleClusterRanges(const MeshClusterSet& set, Visible&& visible, std::vector<glm::uvec2>& out) {
    out.clear();
    for (size_t i = 0; i < set.clusters.size(); ++i) {
        if (!visible(i)) continue;
        const MeshCluster& c = set.clusters[i];
        if (!out.empty() && out.back().x + out.back().y == c.firstIndex) out.back().y += c.indexCount;
        else out.push_back(glm::uvec2(c.firstIndex, c.indexCount));
    }
}

} // namespace Haruka::Renderer
