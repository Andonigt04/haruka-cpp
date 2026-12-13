#include "ClusterCull.h"
#include "Haruka/Tools/Profiler.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "Haruka/Core/Logger.h"
#include "Haruka/Renderer/DepthPyramid.h"
#include "Haruka/Renderer/Mesh.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"

namespace Haruka::Renderer {

namespace {
struct CullUBO {                 // gemelo de `ClusterCullParams` (cluster_cull.comp), std140
    glm::vec4  plane[4];
    glm::vec4  fwd;
    glm::vec4  pyrRight, pyrUp, pyrFwd, pyrShift;
    glm::ivec4 lvl[8];
    glm::uvec4 job;
    glm::uvec4 job2;
};
static_assert(sizeof(CullUBO) == 304, "CullUBO must match the std140 block (lib/cluster_cull.glsl)");
constexpr uint32_t kCmdBytes = 20;   // DrawIndexedIndirect: count, instances, first index, vertex offset, first instance
}

bool ClusterCull::init(RHI::Device* dev) {
    shutdown();
    if (!dev) return false;
    m_dev = dev;
    if (!dev->supportsIndirectCount()) { m_dev = nullptr; return false; }   // logged by the device
    const std::string cs = Shader::baseDir() + "shaders/cluster_cull.comp";
    const std::string cc = Shader::baseDir() + "shaders/cluster_compact.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = dev->createPipeline(pd); }
    { RHI::PipelineDesc pd; pd.computePath = cc.c_str(); m_compact = dev->createPipeline(pd); }
    const uint32_t zero[4] = {};
    m_stats = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(zero), zero, RHI::BufferMemory::Dynamic);
    m_readback = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(zero), nullptr, RHI::BufferMemory::Readback);
    m_dummy = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(zero), zero, RHI::BufferMemory::Static);
    m_ready = RHI::valid(m_pipe) && RHI::valid(m_compact) && RHI::valid(m_stats) && RHI::valid(m_readback) && RHI::valid(m_dummy);
    if (!m_ready) {
        HARUKA_LOGW("ClusterCull", "no se pudo crear (compute %s): los modelos se dibujan enteros", RHI::valid(m_pipe) ? "ok" : "FALLO");
        shutdown();
    }
    return m_ready;
}

void ClusterCull::shutdown() {
    if (!m_dev) return;
    for (RHI::BufferHandle& b : m_ubos) if (RHI::valid(b)) m_dev->destroy(b);
    m_ubos.clear();
    for (RHI::BufferHandle* b : { &m_inst, &m_cmd, &m_vis, &m_stats, &m_readback, &m_dummy })
        if (RHI::valid(*b)) { m_dev->destroy(*b); *b = {}; }
    if (RHI::valid(m_pipe)) m_dev->destroy(m_pipe);
    if (RHI::valid(m_compact)) m_dev->destroy(m_compact);
    m_pipe = m_compact = {};
    m_instCap = m_cmdCap = m_visCap = m_countsCap = 0;
    for (int t = 0; t < kCountTurns; ++t) { if (RHI::valid(m_countsRing[t])) m_dev->destroy(m_countsRing[t]); m_countsRing[t] = {}; m_countsRingCap[t] = 0; }
    m_counts = {};   // (one of the turns)
    m_statsFence = {};
    m_counting = false;
    m_ready = m_ran = false;
    m_dev = nullptr;
}

void ClusterCull::begin() {
    m_jobs.clear();
    m_instCpu.clear();
    m_commands = 0;
    m_queuedTris = 0;
    m_ran = false;
}

int ClusterCull::add(const Mesh& mesh, const InstanceDataFloat* instances, size_t count) {
    if (!m_ready || !instances || count == 0 || mesh.clusters.empty() || !RHI::valid(mesh.clusterBuffer()) ||
        !RHI::valid(mesh.vertexBuffer()) || !RHI::valid(mesh.indexBuffer()))
        return -1;
    Job j;
    j.mesh = &mesh;
    j.clusters = (uint32_t)mesh.clusters.clusters.size();
    j.instances = (uint32_t)count;
    j.firstInstance = (uint32_t)m_instCpu.size();
    j.firstCommand = m_commands;
    m_instCpu.insert(m_instCpu.end(), instances, instances + count);
    m_commands += j.clusters * j.instances;
    m_queuedTris += (uint64_t)mesh.getTriangleCount() * count;
    m_jobs.push_back(j);
    return (int)m_jobs.size() - 1;
}

void ClusterCull::dispatch(RHI::Context* ctx, const World::ViewCull& view, const DepthPyramid* pyramid) {
    m_ran = false;
    if (!m_ready || !ctx || m_jobs.empty()) return;
    ++m_frame;
    // What the GPU counted, once its copy has landed (copy recorded in the frame + fence, as `DepthPyramid`: a device
    // copy read right away gave garbage in GL).
    if (m_counting && RHI::valid(m_statsFence) && ctx->waitFence(m_statsFence, 0)) {
        ctx->deleteFence(m_statsFence); m_statsFence = {};
        if (const uint32_t* rb = (const uint32_t*)m_dev->mappedData(m_readback)) { m_seenCmds = rb[0]; m_seenTris = rb[1]; }
        m_counting = false;
    }
    const bool count = !m_counting && (m_frame % kStatsEvery) == 1u;

    HARUKA_PROFILE("cluster.buffers");
    // The frame's buffers, grown when needed (the previous frame finished: the device waits in endFrame).
    const size_t instBytes = m_instCpu.size() * sizeof(InstanceDataFloat);
    const size_t countBytes = m_jobs.size() * sizeof(uint32_t);
    { HARUKA_PROFILE("cluster.grow");
    if (m_instCap < instBytes) {
        if (RHI::valid(m_inst)) m_dev->destroy(m_inst);
        m_instCap = instBytes + instBytes / 2 + 4096;
        m_inst = m_dev->createBuffer(RHI::BufferUsage::Storage, m_instCap, nullptr, RHI::BufferMemory::Dynamic);
    }
    const size_t cmdBytes = (size_t)m_commands * kCmdBytes;
    if (m_cmdCap < cmdBytes) {
        if (RHI::valid(m_cmd)) m_dev->destroy(m_cmd);
        m_cmdCap = cmdBytes + cmdBytes / 2 + 4096;
        m_cmd = m_dev->createBuffer(RHI::BufferUsage::Indirect, m_cmdCap, nullptr, RHI::BufferMemory::Static);
    }
    // One visibility word per thread (same numbering as the commands' worst case), one counter per job.
    const size_t visBytes = (size_t)m_commands * sizeof(uint32_t);
    if (m_visCap < visBytes) {
        if (RHI::valid(m_vis)) m_dev->destroy(m_vis);
        m_visCap = visBytes + visBytes / 2 + 4096;
        m_vis = m_dev->createBuffer(RHI::BufferUsage::Storage, m_visCap, nullptr, RHI::BufferMemory::Static);
    }
    {
        const int t = (int)(m_frame % kCountTurns);
        if (m_countsRingCap[t] < countBytes) {
            if (RHI::valid(m_countsRing[t])) m_dev->destroy(m_countsRing[t]);
            m_countsRingCap[t] = countBytes * 2 + 256;
            m_countsRing[t] = m_dev->createBuffer(RHI::BufferUsage::Indirect, m_countsRingCap[t], nullptr, RHI::BufferMemory::Dynamic);
        }
        m_counts = m_countsRing[t];
        m_countsCap = m_countsRingCap[t];
    }
    }
    if (!RHI::valid(m_inst) || !RHI::valid(m_cmd) || !RHI::valid(m_vis) || !RHI::valid(m_counts)) return;
    HARUKA_PROFILE("cluster.upload");
    m_dev->updateBuffer(m_inst, 0, instBytes, m_instCpu.data());
    {
        const std::vector<uint32_t> zeros(m_jobs.size(), 0u);
        m_dev->updateBuffer(m_counts, 0, countBytes, zeros.data());
    }
    if (count) {
        const uint32_t zero[4] = {};
        m_dev->updateBuffer(m_stats, 0, sizeof(zero), zero);
        m_statsQueuedTris = m_queuedTris;
        m_counting = true;
    }

    CullUBO u{};
    view.sidePlanes(u.plane);
    u.fwd = glm::vec4(glm::vec3(view.viewDir), 0.0f);
    const DepthPyramid::GpuView* pv = (pyramid && RHI::valid(pyramid->gpuBuffer()) && pyramid->gpuView().levels > 0)
                                    ? &pyramid->gpuView() : nullptr;
    if (pv) {
        u.pyrRight = glm::vec4(glm::vec3(pv->right), (float)pv->tanH);
        u.pyrUp    = glm::vec4(glm::vec3(pv->up), (float)pv->tanV);
        u.pyrFwd   = glm::vec4(glm::vec3(pv->viewDir), (float)std::min(pv->levels, 8));
        u.pyrShift = glm::vec4(glm::vec3(view.camPos - pv->camPos), count ? 1.0f : 0.0f);
        for (int l = 0; l < std::min(pv->levels, 8); ++l) u.lvl[l] = glm::ivec4(pv->w[(size_t)l], pv->h[(size_t)l], pv->off[(size_t)l], 0);
    } else {
        u.pyrShift.w = count ? 1.0f : 0.0f;
    }
    HARUKA_PROFILE("cluster.ubos");
    while (m_ubos.size() < m_jobs.size())
        m_ubos.push_back(m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(CullUBO), nullptr, RHI::BufferMemory::Dynamic));

    for (size_t i = 0; i < m_jobs.size(); ++i) {
        const Job& j = m_jobs[i];
        if (!RHI::valid(m_ubos[i])) return;
        u.job = glm::uvec4(j.clusters, j.instances, j.firstInstance, j.firstCommand);
        u.job2 = glm::uvec4((uint32_t)i, 0u, 0u, 0u);
        m_dev->updateBuffer(m_ubos[i], 0, sizeof(u), &u);
    }
    HARUKA_PROFILE("cluster.dispatch");
    // Pass 1: is each (instance, cluster) seen?
    ctx->bindPipeline(m_pipe);
    ctx->bindStorageBuffer(2, m_inst);
    ctx->bindStorageBuffer(5, pv ? pyramid->gpuBuffer() : m_dummy);
    ctx->bindStorageBuffer(6, m_vis);
    for (size_t i = 0; i < m_jobs.size(); ++i) {
        const Job& j = m_jobs[i];
        ctx->bindUniformBuffer(0, m_ubos[i]);
        ctx->bindStorageBuffer(1, j.mesh->clusterBuffer());
        ctx->dispatch((j.clusters * j.instances + 63u) / 64u, 1, 1);
    }
    ctx->memoryBarrier(RHI::Barrier_Storage);   // pass 2 reads every neighbour's word
    // Pass 2: the runs of seen clusters, one compact command each.
    ctx->bindPipeline(m_compact);
    ctx->bindStorageBuffer(2, m_inst);
    ctx->bindStorageBuffer(3, m_cmd);
    ctx->bindStorageBuffer(4, m_stats);
    ctx->bindStorageBuffer(6, m_vis);
    ctx->bindStorageBuffer(7, m_counts);
    for (size_t i = 0; i < m_jobs.size(); ++i) {
        const Job& j = m_jobs[i];
        ctx->bindUniformBuffer(0, m_ubos[i]);
        ctx->bindStorageBuffer(1, j.mesh->clusterBuffer());
        ctx->dispatch((j.clusters * j.instances + 63u) / 64u, 1, 1);
    }
    ctx->memoryBarrier();   // the draws read the commands and their count (indirect) and the instances (vertex stream)
    if (count) {
        ctx->copyBuffer(m_stats, m_readback, 0, 0, 2 * sizeof(uint32_t));
        m_statsFence = ctx->signalFence();
    }
    m_ran = true;
}

bool ClusterCull::draw(RHI::Context* ctx, int job, const Mesh& mesh, uint32_t instanceBinding) const {
    if (!m_ran || !ctx || job < 0 || (size_t)job >= m_jobs.size() || m_jobs[(size_t)job].mesh != &mesh) return false;
    const Job& j = m_jobs[(size_t)job];
    ctx->bindVertexBuffer(mesh.vertexBuffer(), 0);
    ctx->bindIndexBuffer(mesh.indexBuffer());
    if (instanceBinding != kNoInstanceStream) ctx->bindVertexBuffer(m_inst, instanceBinding, 0);
    ctx->drawIndexedIndirectCount(m_cmd, (size_t)j.firstCommand * kCmdBytes, m_counts, (size_t)job * sizeof(uint32_t),
                                  j.clusters * j.instances, kCmdBytes);
    return true;
}

} // namespace Haruka::Renderer
