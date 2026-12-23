#pragma once
/**
 * @file ClusterCull.h
 * @brief THE PARTS OF ONE MESH THAT ARE SEEN, decided on the GPU: for each queued (mesh, instances), one compute thread
 *        per (instance, cluster) runs the frame's cull (`World/ViewCull.h`: the view pyramid + what covers the scene,
 *        the previous frame's distance pyramid from `DepthPyramid`); a second pass joins the visible clusters that come
 *        one after another (they are contiguous in the index buffer) into ONE command each, written compact with a
 *        counter. The draw is one multi-draw indirect per mesh with the count read on the GPU.
 *
 * 13-12 (Andoni: "mira lo de coste de comandos"): the first version wrote one command per (instance, cluster), seen or
 * not — 144 k commands a frame for the Union alone, the GPU front end walking all of them, and the seen ones draws of
 * 124 triangles. Joined and compacted: 0.8-2.7 k (measured on the CPU twin, `capital_lod0_clusters`).
 *
 * 13-12 (culling plan step 1, measured in `capital_lod0_clusters`): the Union at LOD0 drawn whole is 4.65 M triangles;
 * with the cluster cull 7-19 % of them seen from close outside, 16 % inside. The same cull on the CPU cost 3-7 ms per
 * building, so it runs here. Generic: any mesh with clusters (`Mesh::clusters`), no per-feature code.
 *
 * Use, each frame: `begin` → `add` per mesh → `dispatch` (OUTSIDE any render pass: a dispatch inside one is illegal in
 * Vulkan) → `draw` per job inside the scene pass.
 */
#include <cstddef>
#include <cstdint>
#include <vector>

#include "Haruka/Renderer/GPUInstancing.h"
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/World/ViewCull.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Renderer {

class Mesh;
class DepthPyramid;

class ClusterCull {
public:
    ~ClusterCull() { shutdown(); }
    bool init(RHI::Device* dev);
    void shutdown();
    bool ready() const { return m_ready; }

    /// Forget the previous frame's jobs.
    void begin();
    /// Queue a mesh with clusters and its instances (camera-relative, like the instanced pass). Returns the job, or −1
    /// (no clusters, nothing to draw, or not initialised): the caller draws the mesh whole as before.
    int add(const Mesh& mesh, const InstanceDataFloat* instances, size_t count);
    /// Runs every queued job. OUTSIDE any render pass. `pyramid` may be null (then only the view pyramid).
    void dispatch(RHI::Context* ctx, const World::ViewCull& view, const DepthPyramid* pyramid);
    /// Draws a job's clusters that passed (binds the mesh, the instance stream at `instanceBinding`, one indirect draw).
    /// The pipeline and material are the caller's. False if the job did not run (draw the mesh whole).
    /// `kNoInstanceStream`: the pipeline reads no instance stream (a lone object with its own UBO): none is bound.
    bool draw(RHI::Context* ctx, int job, const Mesh& mesh, uint32_t instanceBinding) const;
    static constexpr uint32_t kNoInstanceStream = ~0u;
    bool ranThisFrame() const { return m_ran; }

    /// What the GPU counted a few frames ago (every `kStatsEvery` frames): triangles seen of those queued.
    uint64_t seenTriangles() const { return m_seenTris; }
    uint64_t commands() const { return m_seenCmds; }   ///< draw commands the GPU wrote (same count)
    uint64_t queuedTriangles() const { return m_statsQueuedTris; }
    size_t jobs() const { return m_jobs.size(); }
    static constexpr uint32_t kStatsEvery = 15;

private:
    struct Job {
        const Mesh* mesh = nullptr;
        uint32_t clusters = 0, instances = 0, firstInstance = 0, firstCommand = 0;
    };
    RHI::Device* m_dev = nullptr;
    bool m_ready = false, m_ran = false;
    RHI::OwnedPipeline m_pipe{}, m_compact{};
    std::vector<RHI::OwnedBuffer> m_ubos;   ///< one per job: in Vulkan a UBO rewritten between dispatches reads the last
    RHI::OwnedBuffer m_inst{}, m_cmd{}, m_vis{}, m_stats{}, m_readback{}, m_dummy{};
    RHI::BufferHandle m_counts{};   ///< this frame's turn of `m_countsRing`
    size_t m_instCap = 0, m_cmdCap = 0, m_visCap = 0, m_countsCap = 0;
    // The per-job counters, in TURNS (13-12): the CPU zeroes them each frame, and an indirect buffer is not versioned by
    // the device — writing the one the GPU still reads waited for that frame (80-124 ms hitches while playing). Three:
    // the one written was last used three frames ago. `m_counts` = this frame's.
    static constexpr int kCountTurns = 3;
    RHI::OwnedBuffer m_countsRing[kCountTurns]{};
    size_t m_countsRingCap[kCountTurns]{};
    std::vector<InstanceDataFloat> m_instCpu;
    std::vector<Job> m_jobs;
    uint32_t m_commands = 0;
    uint64_t m_frame = 0, m_queuedTris = 0, m_statsQueuedTris = 0, m_seenTris = 0, m_seenCmds = 0;
    bool m_counting = false;
    RHI::FenceHandle m_statsFence{};
};

} // namespace Haruka::Renderer
