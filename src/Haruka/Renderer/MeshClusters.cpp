#include "MeshClusters.h"

#include <algorithm>

#include <meshoptimizer.h>

#include "Haruka/Core/Jobs/JobSystem.h"

namespace Haruka::Renderer {

namespace {
struct Block { std::vector<MeshCluster> clusters; std::vector<uint32_t> indices; };

// The clusters of the triangles [t0, t1) of `indices`, with their indices in cluster order (firstIndex relative to the
// block). meshoptimizer's own work.
Block buildBlock(const float* positions, size_t vertexCount, size_t strideBytes, const uint32_t* indices, size_t t0, size_t t1) {
    Block b;
    const size_t nIdx = (t1 - t0) * 3;
    const uint32_t* idx = indices + t0 * 3;
    const size_t maxM = meshopt_buildMeshletsBound(nIdx, MeshClusterSet::kMaxVerts, MeshClusterSet::kMaxTris);
    std::vector<meshopt_Meshlet> mls(maxM);
    std::vector<unsigned int> mlVerts(maxM * MeshClusterSet::kMaxVerts);
    std::vector<unsigned char> mlTris(maxM * MeshClusterSet::kMaxTris * 3);
    // cone_weight 0.25: clusters a bit more coherent in normal at a small cost in sphere size (meshoptimizer's advice).
    const size_t n = meshopt_buildMeshlets(mls.data(), mlVerts.data(), mlTris.data(), idx, nIdx, positions, vertexCount,
                                           strideBytes, MeshClusterSet::kMaxVerts, MeshClusterSet::kMaxTris, 0.25f);
    b.indices.reserve(nIdx);
    b.clusters.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const meshopt_Meshlet& m = mls[i];
        const meshopt_Bounds bd = meshopt_computeMeshletBounds(&mlVerts[m.vertex_offset], &mlTris[m.triangle_offset],
                                                               m.triangle_count, positions, vertexCount, strideBytes);
        MeshCluster c;
        c.center = glm::vec3(bd.center[0], bd.center[1], bd.center[2]);
        c.radius = bd.radius;
        c.coneApex = glm::vec3(bd.cone_apex[0], bd.cone_apex[1], bd.cone_apex[2]);
        c.coneAxis = glm::vec3(bd.cone_axis[0], bd.cone_axis[1], bd.cone_axis[2]);
        c.coneCutoff = bd.cone_cutoff;
        c.firstIndex = (uint32_t)b.indices.size();
        for (size_t t = 0; t < (size_t)m.triangle_count * 3; ++t)
            b.indices.push_back(mlVerts[m.vertex_offset + mlTris[m.triangle_offset + t]]);
        c.indexCount = (uint32_t)b.indices.size() - c.firstIndex;
        b.clusters.push_back(c);
    }
    return b;
}
} // namespace

MeshClusterSet buildMeshClusters(const float* positions, size_t vertexCount, size_t strideBytes,
                                 std::vector<uint32_t>& indices) {
    MeshClusterSet set;
    const size_t tris = indices.size() / 3;
    if (!positions || vertexCount == 0 || tris < MeshClusterSet::kMinTris || indices.size() % 3 != 0) return set;

    // A big mesh in BLOCKS of consecutive triangles, split at the same time (13-12: the Union's 4.65 M triangles took
    // 3.4 s on one thread). A cluster never crosses a block; the triangles keep their order, so a block is about one
    // region of the mesh. Each block costs meshoptimizer a pass over the vertex count: not too many of them.
    const unsigned workers = std::max(1u, Core::Jobs::jobs().workerCount() + 1u);
    const size_t blockTris = std::max<size_t>(65536, (tris + 2 * workers - 1) / (2 * workers));
    const size_t nBlocks = (tris + blockTris - 1) / blockTris;
    std::vector<Block> blocks(nBlocks);
    auto one = [&](size_t k) {
        blocks[k] = buildBlock(positions, vertexCount, strideBytes, indices.data(), k * blockTris, std::min(tris, (k + 1) * blockTris));
    };
    if (nBlocks == 1) one(0);
    else Core::Jobs::jobs().parallelFor(0, nBlocks, one);

    std::vector<uint32_t> reordered;
    reordered.reserve(indices.size());
    size_t total = 0;
    for (const Block& b : blocks) total += b.clusters.size();
    set.clusters.reserve(total);
    for (Block& b : blocks) {
        const uint32_t base = (uint32_t)reordered.size();
        for (MeshCluster c : b.clusters) { c.firstIndex += base; set.clusters.push_back(c); }
        reordered.insert(reordered.end(), b.indices.begin(), b.indices.end());
    }
    if (reordered.size() != indices.size()) { set.clusters.clear(); return set; }   // never lose a triangle
    indices.swap(reordered);
    return set;
}

} // namespace Haruka::Renderer
