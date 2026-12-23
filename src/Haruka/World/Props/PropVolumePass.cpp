#include "Haruka/World/Props/PropVolumePass.h"

#include <chrono>

#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/Core/Logger.h"

namespace Haruka::World::Props {

void PropVolumePass::shutdown() {
    for (Item& it : m_items) if (it.baking.valid()) it.baking.wait();
    m_pso.reset(); m_vbo.reset(); m_ebo.reset(); m_ubo.reset(); m_volumes.reset(); m_bytes = 0;
    m_items.clear(); m_index.clear();
}

void PropVolumePass::add(const std::string& name, Tools::ProcGraph::TreeMeshData mesh, const PropMeanMaterial& mat) {
    if (has(name)) return;
    m_index.emplace(name, (int)m_items.size());
    Item it; it.mat = mat;
    it.baking = Core::Jobs::jobs().submit(Core::Jobs::Priority::Background,
                                          [m = std::move(mesh)] { return bakePropVolume(m, kVoxels, 4); });
    m_items.push_back(std::move(it));
}

void PropVolumePass::update(bool wait) {
    bool dirty = false;
    for (Item& it : m_items) {
        if (it.baking.valid()) {
            if (!wait && it.baking.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;   // se sube la tanda entera: cada subida rehace el buffer
            try { it.volume = it.baking.get(); }
            catch (const std::exception& e) { HARUKA_LOGE("PropVolume", "horneado abortado: %s", e.what()); }
            if (!it.volume.empty()) {
                const PropVolumeLevel& L = it.volume.levels.front();
                it.sizeM = (float)std::max({ L.dim.x, L.dim.y, L.dim.z }) * L.h;
            }
        }
        dirty |= it.sizeM > 0.0f && !it.uploaded;
    }
    if (!dirty) return;
    RHI::Device* dev = RHI::device();
    if (!dev) return;
    std::vector<PropVolumeEntry> e;
    for (const Item& it : m_items) e.push_back({ it.sizeM > 0.0f ? &it.volume : nullptr, it.mat });
    const std::vector<uint32_t> w = packPropVolumes(e);
    m_volumes.reset();
    m_bytes = w.size() * 4;
    m_volumes = dev->createBuffer(RHI::BufferUsage::Storage, m_bytes, w.data(), RHI::BufferMemory::Static);
    for (Item& it : m_items) it.uploaded = valid(m_volumes) && it.sizeM > 0.0f;
    HARUKA_LOGI("PropVolume", "%zu props como volumen de lejos · %.1f MB", m_items.size(), (double)m_bytes / 1048576.0);
}

void PropVolumePass::draw(RHI::Context* ctx, Renderer::GPUInstancing& inst, RHI::BufferHandle perFrameUBO,
                          const PropParams& params, const std::vector<Renderer::InstanceDataFloat>& data) {
    RHI::Device* dev = RHI::device();
    if (!ctx || !dev || data.empty() || !valid(m_volumes)) return;
    if (!valid(m_pso)) {
        const std::string vs = Renderer::Shader::baseDir() + "shaders/prop_prefilter.vert";
        const std::string fs = Renderer::Shader::baseDir() + "shaders/prop_prefilter.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
        pd.vertexLayout.strides = { (uint32_t)sizeof(glm::vec3) };
        pd.vertexLayout.rates   = { RHI::InputRate::Vertex };
        pd.vertexLayout.attributes = { { 0, 0, RHI::Format::RGB32F, 0 } };
        Renderer::GPUInstancing::appendInstanceLayout(pd.vertexLayout, 1);
        pd.topology = RHI::PrimitiveTopology::Triangles;
        pd.depth.test = true; pd.depth.write = true;
        pd.blend.enable = true; pd.blend.mode = RHI::BlendMode::Alpha;
        pd.cull = RHI::CullMode::Back;
        m_pso = dev->createPipeline(pd);
        if (!valid(m_pso)) { HARUKA_LOGE("PropVolume", "no se pudo crear el pipeline"); return; }
        glm::vec3 v[8];
        for (int i = 0; i < 8; ++i) v[i] = glm::vec3((float)(i & 1), (float)((i >> 1) & 1), (float)((i >> 2) & 1));
        // Caras hacia fuera, antihorarias (como las mallas de los props).
        const uint32_t ix[36] = { 0,2,3, 0,3,1,  4,5,7, 4,7,6,  0,1,5, 0,5,4,  2,6,7, 2,7,3,  0,4,6, 0,6,2,  1,3,7, 1,7,5 };
        m_vbo = dev->createBuffer(RHI::BufferUsage::Vertex, sizeof(v), v);
        m_ebo = dev->createBuffer(RHI::BufferUsage::Index, sizeof(ix), ix);
        m_ubo = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(PropParams), nullptr, RHI::BufferMemory::Dynamic);
    }
    dev->updateBuffer(m_ubo, 0, sizeof(params), &params);
    ctx->bindPipeline(m_pso);
    ctx->bindUniformBuffer(0, perFrameUBO);
    ctx->bindUniformBuffer(6, m_ubo);
    ctx->bindStorageBuffer(12, m_volumes);
    ctx->bindVertexBuffer(m_vbo, 0);
    ctx->bindIndexBuffer(m_ebo);
    // Por lotes de lo que admite el instancer, en orden: lo de delante sigue dibujándose lo último.
    const size_t cap = (size_t)std::max(inst.getMaxInstances(), 1);
    std::vector<Renderer::InstanceDataFloat> part;
    for (size_t b = 0; b < data.size(); b += cap) {
        part.assign(data.begin() + (std::ptrdiff_t)b, data.begin() + (std::ptrdiff_t)std::min(b + cap, data.size()));
        inst.setInstances(part);
        inst.render(ctx, 36, 1);
    }
}

} // namespace Haruka::World::Props
