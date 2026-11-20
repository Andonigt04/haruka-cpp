#include "Haruka/Renderer/GpuCellSort.h"

#include <string>
#include <vector>

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

namespace Haruka::Renderer {

namespace {
enum Op { OP_CLEAR = 0, OP_COUNT, OP_SCAN, OP_SCATTER };   // mismo orden que `cell_sort.comp`
}

bool GpuCellSort::init(RHI::Device* dev, const Config& cfg) {
    shutdown();
    if (!dev || cfg.records <= 0 || cfg.stride <= 0) return false;
    m_dev = dev;
    m_cfg = cfg;
    const std::string cs = Shader::baseDir() + "shaders/cell_sort.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = m_dev->createPipeline(pd); }
    if (!RHI::valid(m_pipe)) { m_dev = nullptr; return false; }
    m_bins_n = cfg.nx * cfg.ny * cfg.nz + 1;   // + el de los muertos
    const std::vector<uint32_t> zero((size_t)m_bins_n, 0u);
    m_bins = m_dev->createBuffer(RHI::BufferUsage::Storage, zero.size() * sizeof(uint32_t), zero.data(), RHI::BufferMemory::Static);
    const int32_t per = (cfg.periodic[0] ? 1 : 0) | (cfg.periodic[1] ? 2 : 0) | (cfg.periodic[2] ? 4 : 0);
    for (int op = 0; op < 4; ++op) {   // un UBO fijo por operación (Vulkan: no se cambia entre dispatches del frame)
        ParamsUBO u{ { op, cfg.records, cfg.stride, m_bins_n }, { cfg.nx, cfg.ny, cfg.nz, per }, { cfg.dx, 0.0f, 0.0f, 0.0f } };
        m_ubo[op] = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(u), &u, RHI::BufferMemory::Static);
    }
    return RHI::valid(m_bins);
}

void GpuCellSort::shutdown() {
    if (!m_dev) return;
    for (auto& b : m_ubo) { if (RHI::valid(b)) m_dev->destroy(b); b = {}; }
    if (RHI::valid(m_bins)) m_dev->destroy(m_bins);
    if (RHI::valid(m_pipe)) m_dev->destroy(m_pipe);
    m_bins = {}; m_pipe = {};
    m_dev = nullptr;
}

void GpuCellSort::sort(RHI::Context* ctx, RHI::BufferHandle in, RHI::BufferHandle out) {
    if (!ready() || !ctx) return;
    ctx->bindPipeline(m_pipe);
    ctx->bindStorageBuffer(1, in);
    ctx->bindStorageBuffer(2, out);
    ctx->bindStorageBuffer(3, m_bins);
    auto run = [&](int op, uint32_t threads) {
        ctx->bindUniformBuffer(0, m_ubo[op]);
        ctx->dispatch((threads + 255u) / 256u, 1, 1);
        ctx->memoryBarrier(RHI::Barrier_Storage);
    };
    run(OP_CLEAR, (uint32_t)m_bins_n);
    run(OP_COUNT, (uint32_t)m_cfg.records);
    run(OP_SCAN, 256);   // un grupo
    run(OP_SCATTER, (uint32_t)m_cfg.records);
}

} // namespace Haruka::Renderer
