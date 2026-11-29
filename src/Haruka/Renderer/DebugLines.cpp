#include "Haruka/Renderer/DebugLines.h"

#include "Haruka/Core/Logger.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace Haruka::Renderer {

DebugLines::~DebugLines() { shutdown(); }

void DebugLines::shutdown() {
    if (RHI::Device* dev = RHI::device()) {
        for (auto& [k, b] : m_batches) {
            if (RHI::valid(b.vb))  dev->destroy(b.vb);
            if (RHI::valid(b.ubo)) dev->destroy(b.ubo);
        }
        if (RHI::valid(m_pso)) dev->destroy(m_pso);
    }
    m_batches.clear();
    m_pso = {};
}

DebugLines::ColorKey DebugLines::key(const glm::vec4& c) {
    auto q = [](float v) { return (uint32_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); };
    return { (q(c.r) << 24) | (q(c.g) << 16) | (q(c.b) << 8) | q(c.a) };
}

DebugLines::Batch& DebugLines::batch(const glm::vec4& c) { return m_batches[key(c)]; }

void DebugLines::clear(const glm::dvec3& eye) {
    m_eye = eye;
    for (auto& [k, b] : m_batches) b.verts.clear();   // los buffers se quedan: se reutilizan
}

void DebugLines::line(const glm::dvec3& a, const glm::dvec3& b, const glm::vec4& color) {
    Batch& bt = batch(color);
    // La resta en DOUBLE, el resultado en float: la precisión que importa es la de cerca del ojo.
    bt.verts.push_back(glm::vec3(a - m_eye));
    bt.verts.push_back(glm::vec3(b - m_eye));
}

void DebugLines::box(const glm::dvec3& mn, const glm::dvec3& mx, const glm::vec4& color) {
    const glm::dvec3 c[8] = {
        { mn.x, mn.y, mn.z }, { mx.x, mn.y, mn.z }, { mx.x, mx.y, mn.z }, { mn.x, mx.y, mn.z },
        { mn.x, mn.y, mx.z }, { mx.x, mn.y, mx.z }, { mx.x, mx.y, mx.z }, { mn.x, mx.y, mx.z } };
    static const int e[12][2] = { {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7} };
    for (const auto& k : e) line(c[k[0]], c[k[1]], color);
}

void DebugLines::cross(const glm::dvec3& p, double size, const glm::vec4& color) {
    const double h = 0.5 * size;
    line(p - glm::dvec3(h, 0, 0), p + glm::dvec3(h, 0, 0), color);
    line(p - glm::dvec3(0, h, 0), p + glm::dvec3(0, h, 0), color);
    line(p - glm::dvec3(0, 0, h), p + glm::dvec3(0, 0, h), color);
}

size_t DebugLines::vertexCount() const {
    size_t n = 0;
    for (const auto& [k, b] : m_batches) n += b.verts.size();
    return n;
}

void DebugLines::draw(RHI::Context* ctx, const glm::mat4& projViewRot) {
    RHI::Device* dev = RHI::device();
    if (!ctx || !dev) return;
    // Una sola oportunidad para el pipeline (como CollisionWire): si falla, no se reintenta cada frame.
    if (!RHI::valid(m_pso) && !m_psoTried) {
        m_psoTried = true;
        const std::string vs = Shader::baseDir() + "shaders/debug_lines.vert";
        const std::string fs = Shader::baseDir() + "shaders/debug_lines.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath   = vs.c_str();
        pd.fragmentPath = fs.c_str();
        pd.vertexLayout.strides    = { (uint32_t)sizeof(glm::vec3) };
        pd.vertexLayout.attributes = { { 0, 0, RHI::Format::RGB32F, 0 } };
        pd.topology   = RHI::PrimitiveTopology::Lines;
        pd.depth.test = false; pd.depth.write = false;   // sin geometría que tape: todo visible
        pd.cull       = RHI::CullMode::None;
        pd.blend.enable = false;
        m_pso = dev->createPipeline(pd);
        HARUKA_LOGI("DebugLines", "pipeline: %s", RHI::valid(m_pso) ? "ok" : "FALLO");
    }
    if (!RHI::valid(m_pso)) return;

    ctx->bindPipeline(m_pso);
    for (auto& [k, b] : m_batches) {
        if (b.verts.empty()) continue;
        const size_t bytes = b.verts.size() * sizeof(glm::vec3);
        if (!RHI::valid(b.vb)) {
            b.vb = dev->createBuffer(RHI::BufferUsage::Vertex, bytes, b.verts.data(), RHI::BufferMemory::Stream);
            b.vbBytes = bytes;
        } else {
            dev->uploadBuffer(b.vb, bytes, b.verts.data());   // Stream: cambia de tamaño cada frame
            b.vbBytes = bytes;
        }
        if (!RHI::valid(b.ubo))
            b.ubo = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(glm::mat4) + sizeof(glm::vec4),
                                      nullptr, RHI::BufferMemory::Dynamic);
        const glm::vec4 color(((k.rgba >> 24) & 255) / 255.0f, ((k.rgba >> 16) & 255) / 255.0f,
                              ((k.rgba >> 8) & 255) / 255.0f, (k.rgba & 255) / 255.0f);
        struct { glm::mat4 vp; glm::vec4 color; } u{ projViewRot, color };
        dev->updateBuffer(b.ubo, 0, sizeof(u), &u);
        ctx->bindUniformBuffer(0, b.ubo);
        ctx->bindVertexBuffer(b.vb, 0);
        ctx->draw((uint32_t)b.verts.size());
    }
}

} // namespace Haruka::Renderer
