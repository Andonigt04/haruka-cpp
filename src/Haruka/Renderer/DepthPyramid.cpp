#include "Haruka/Renderer/DepthPyramid.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "Haruka/Core/Logger.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/RHI/RHIContext.h"

namespace Haruka::Renderer {

namespace {
// = `PyramidParams` en depth_pyramid.comp (std140: mat4 y vec4/ivec4 de 16 B).
struct ParamsUBO {
    glm::mat4  viewProjRot;
    glm::vec4  right, up, fwd;
    glm::ivec4 src, lvl, lvlSrc;
};
static_assert(sizeof(ParamsUBO) == 64 + 6 * 16, "PyramidParams descuadrado (std140)");
}

bool DepthPyramid::init(RHI::Device* dev) {
    shutdown();
    m_dev = dev;
    if (!m_dev) return false;
    const std::string cs = Shader::baseDir() + "shaders/depth_pyramid.comp";
    RHI::PipelineDesc pd; pd.computePath = cs.c_str();
    m_pipe = m_dev->createPipeline(pd);
    if (!RHI::valid(m_pipe)) { m_dev = nullptr; return false; }
    // ⚠️ UN UBO POR PASE: en Vulkan reescribir el mismo UBO entre dispatches del frame hace que todos lean el último.
    for (auto& u : m_ubo) u = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    return true;
}

void DepthPyramid::shutdown() {
    if (!m_dev) return;
    for (auto& s : m_slots) { if (RHI::valid(s.buf)) m_dev->destroy(s.buf); s = Slot{}; }
    for (auto& u : m_ubo) { if (RHI::valid(u)) m_dev->destroy(u); u = {}; }
    if (RHI::valid(m_pyr)) m_dev->destroy(m_pyr);
    if (RHI::valid(m_depthRT)) m_dev->destroy(m_depthRT);
    if (RHI::valid(m_pipe)) m_dev->destroy(m_pipe);
    m_pyr = {}; m_depthRT = {}; m_pipe = {};
    m_srcW = m_srcH = m_levels = 0;
    m_map = World::OcclusionMap{};
    m_gpuView = GpuView{};
    m_dev = nullptr;
}

bool DepthPyramid::resize(int w, int h) {
    // La copia de la profundidad, muestreable (sin `depthAsTexture` es un renderbuffer: ver CloudPass).
    if (RHI::valid(m_depthRT)) m_dev->destroy(m_depthRT);
    RHI::RenderTargetDesc dd;
    dd.width = (uint32_t)w; dd.height = (uint32_t)h;
    dd.colorFormats = { RHI::Format::R32F };   // no se usa; el target necesita un color
    dd.colorFilter = RHI::Filter::Nearest;
    dd.hasDepth = true; dd.depthFormat = m_depthFmt; dd.depthAsTexture = true;
    m_depthRT = m_dev->createRenderTarget(dd);
    if (!RHI::valid(m_depthRT) || !RHI::valid(m_dev->getDepthTexture(m_depthRT))) {
        HARUKA_LOGW("Oclusion", "la copia de profundidad no es muestreable: sin recorte por oclusion");
        if (RHI::valid(m_depthRT)) m_dev->destroy(m_depthRT);
        m_depthRT = {};
        return false;
    }
    // Los niveles: la base a 1/kBaseDiv y luego a la mitad hasta 1×1 (o kMaxLevels).
    m_levels = 0;
    int lw = std::max(1, (w + kBaseDiv - 1) / kBaseDiv), lh = std::max(1, (h + kBaseDiv - 1) / kBaseDiv), off = 0;
    m_cpuLevel = -1;
    while (m_levels < kMaxLevels) {
        m_lw[m_levels] = lw; m_lh[m_levels] = lh; m_off[m_levels] = off;
        if (m_cpuLevel < 0 && lw <= kCpuMaxW) m_cpuLevel = m_levels;
        off += lw * lh; ++m_levels;
        if (lw == 1 && lh == 1) break;
        lw = std::max(1, (lw + 1) / 2); lh = std::max(1, (lh + 1) / 2);
    }
    if (m_cpuLevel < 0) m_cpuLevel = m_levels - 1;
    if (RHI::valid(m_pyr)) m_dev->destroy(m_pyr);
    m_pyr = m_dev->createBuffer(RHI::BufferUsage::Storage, (size_t)off * sizeof(float), nullptr, RHI::BufferMemory::Static);
    const size_t cpuBytes = (size_t)m_lw[m_cpuLevel] * m_lh[m_cpuLevel] * sizeof(float);
    for (auto& s : m_slots) {
        if (RHI::valid(s.buf)) m_dev->destroy(s.buf);
        s = Slot{};
        s.buf = m_dev->createBuffer(RHI::BufferUsage::Storage, cpuBytes, nullptr, RHI::BufferMemory::Readback);
    }
    m_srcW = w; m_srcH = h;
    m_map = World::OcclusionMap{};
    m_gpuView = GpuView{};   // the buffer is new: nothing in it yet
    HARUKA_LOGI("Oclusion", "piramide de distancias: escena %dx%d · base %dx%d · %d niveles · a la CPU el %d (%dx%d)",
                w, h, m_lw[0], m_lh[0], m_levels, m_cpuLevel, m_lw[m_cpuLevel], m_lh[m_cpuLevel]);
    return true;
}

void DepthPyramid::build(RHI::Context* ctx, RHI::RenderPassHandle scenePass, int w, int h, const World::ViewCull& view,
                         const glm::mat4& viewProjRot, double nearM) {
    if (!m_dev || !ctx || w <= 0 || h <= 0) return;
    // La copia exige el MISMO formato que la fuente: la escena en su target (D32F) o en el backbuffer (el de SDL).
    const RHI::Format fmt = RHI::valid(scenePass) ? RHI::Format::D32F : m_dev->backbufferDepthFormat();
    if (w != m_srcW || h != m_srcH || fmt != m_depthFmt || !RHI::valid(m_depthRT)) {
        m_depthFmt = fmt;
        if (!resize(w, h)) return;
    }
    // Un hueco libre del anillo; si los tres esperan a la GPU, este frame no se hace (el mapa sigue siendo el de antes).
    Slot* slot = nullptr;
    for (int k = 0; k < kRing && !slot; ++k) {
        Slot& s = m_slots[(m_next + k) % kRing];
        if (!s.pending) { slot = &s; m_next = (m_next + k + 1) % kRing; }
    }
    if (!slot) return;

    ctx->blitDepth(scenePass, m_depthRT, w, h);
    ctx->bindPipeline(m_pipe);
    ctx->bindTexture(1, m_dev->getDepthTexture(m_depthRT));
    ctx->bindStorageBuffer(2, m_pyr);
    for (int l = 0; l < m_levels; ++l) {
        ParamsUBO p{};
        p.viewProjRot = viewProjRot;
        p.right = glm::vec4(glm::vec3(view.right), (float)view.tanH);
        p.up = glm::vec4(glm::vec3(view.up), (float)view.tanV);
        p.fwd = glm::vec4(glm::vec3(view.viewDir), (float)nearM);
        p.src = glm::ivec4(w, h, l == 0 ? 0 : 1, 0);
        p.lvl = glm::ivec4(m_lw[l], m_lh[l], m_off[l], l > 0 ? m_off[l - 1] : 0);
        p.lvlSrc = glm::ivec4(l > 0 ? m_lw[l - 1] : 0, l > 0 ? m_lh[l - 1] : 0, 0, 0);
        m_dev->updateBuffer(m_ubo[l], 0, sizeof(p), &p);
        ctx->bindUniformBuffer(0, m_ubo[l]);
        ctx->dispatch((uint32_t)(m_lw[l] + 7) / 8, (uint32_t)(m_lh[l] + 7) / 8, 1);
        ctx->memoryBarrier(RHI::Barrier_Storage);   // solo compute → compute/copia
        if (l == m_cpuLevel) break;   // lo de más arriba no lo usa nadie todavía
    }
    m_gpuView.camPos = view.camPos; m_gpuView.viewDir = view.viewDir; m_gpuView.right = view.right; m_gpuView.up = view.up;
    m_gpuView.tanH = view.tanH; m_gpuView.tanV = view.tanV;
    m_gpuView.levels = m_cpuLevel + 1;
    m_gpuView.w = m_lw; m_gpuView.h = m_lh; m_gpuView.off = m_off;
    const size_t bytes = (size_t)m_lw[m_cpuLevel] * m_lh[m_cpuLevel] * sizeof(float);
    ctx->copyBuffer(m_pyr, slot->buf, (size_t)m_off[m_cpuLevel] * sizeof(float), 0, bytes);
    slot->fence = ctx->signalFence();
    slot->pending = true;
    World::OcclusionMap& v = slot->view;
    v.w = m_lw[m_cpuLevel]; v.h = m_lh[m_cpuLevel];
    v.camPos = view.camPos; v.viewDir = view.viewDir; v.right = view.right; v.up = view.up;
    v.tanH = view.tanH; v.tanV = view.tanV;
}

const World::OcclusionMap* DepthPyramid::latest(RHI::Context* ctx) {
    if (!m_dev || !ctx) return m_map.valid() ? &m_map : nullptr;
    // El MÁS NUEVO de los que ya llegaron: se recorre el anillo desde el más viejo.
    for (int k = 0; k < kRing; ++k) {
        Slot& s = m_slots[(m_next + k) % kRing];
        if (!s.pending || !ctx->waitFence(s.fence, 0)) continue;
        ctx->deleteFence(s.fence); s.fence = {}; s.pending = false;
        const float* d = (const float*)m_dev->mappedData(s.buf);
        if (!d) continue;
        World::OcclusionMap m = s.view;
        m.far.assign(d, d + (size_t)m.w * m.h);
        m_map = std::move(m);
    }
    return m_map.valid() ? &m_map : nullptr;
}

} // namespace Haruka::Renderer
