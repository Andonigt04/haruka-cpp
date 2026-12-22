// ================================================================================================
// EL VIENTO SOBRE LA VEGETACIÓN EN LA GPU: `lib/wind_sway.glsl` (lo que usa prop_inst.vert) contra su gemelo de CPU
// (`World/Props/WindSway.h`), número a número, en puntos del orden de los que ve el pase (cubierta a metros, árboles a
// kilómetros), con el marco del viento de una cámara de verdad.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Renderer/Shader.h"
#include "Haruka/World/Props/WindSway.h"

#include <cmath>
#include <cstdio>
#include <vector>

void testWindSwayParity()
{
    BEGIN("viento sobre la vegetación: la GPU calcula lo mismo que su gemelo de CPU (GL y Vulkan)");
    using namespace Haruka::World::Props;
    const std::string cs = Haruka::Renderer::Shader::baseDir() + "shaders/tests/wind_sway_probe.comp";
    PipelineDesc pd; pd.computePath = cs.c_str();
    PipelineHandle cp = g_dev->createPipeline(pd);
    CHECK(valid(cp), "pipeline de wind_sway_probe.comp creado");
    if (!valid(cp)) return;

    const glm::dvec3 up = glm::normalize(glm::dvec3(0.3, 0.9, -0.2));
    const glm::dvec3 east = glm::normalize(glm::cross(up, glm::dvec3(0, 0, 1)));
    const glm::vec3 wind = glm::vec3(east * 9.0 + glm::cross(east, up) * 4.0);
    const WindFrame w = windFrame(wind, up * (6371000.0 + 101.7), up, 4321.75);

    const int n = 4096;
    std::vector<float> in(16 + (size_t)n * 8, 0.0f);
    in[0] = (float)n;
    in[4] = wind.x; in[5] = wind.y; in[6] = wind.z;
    in[8] = w.dir.x; in[9] = w.dir.y; in[10] = w.dir.z; in[11] = w.offAlong;
    in[12] = w.side.x; in[13] = w.side.y; in[14] = w.side.z; in[15] = w.offSide;
    uint32_t seed = 2212u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
    for (int i = 0; i < n; ++i) {
        const float mag = (i % 3 == 0) ? 40.0f : (i % 3 == 1) ? 600.0f : 5000.0f;
        float* p = &in[16 + (size_t)i * 8];
        p[0] = (rnd() - 0.5f) * 2.0f * mag; p[1] = (rnd() - 0.5f) * 20.0f; p[2] = (rnd() - 0.5f) * 2.0f * mag;
        p[3] = rnd() * 4.0f;
        const glm::vec3 pu = glm::normalize(glm::vec3(up) + 0.3f * glm::vec3(rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f));
        p[4] = pu.x; p[5] = pu.y; p[6] = pu.z;
        p[7] = 1000.0f + rnd() * 3000.0f;
    }
    const size_t bytes = (size_t)n * 4 * sizeof(float);
    BufferHandle out = g_dev->createBuffer(BufferUsage::Storage, bytes, nullptr, BufferMemory::Static);
    BufferHandle rb  = g_dev->createBuffer(BufferUsage::Storage, bytes, nullptr, BufferMemory::Readback);
    BufferHandle inB = g_dev->createBuffer(BufferUsage::Storage, in.size() * sizeof(float), in.data(), BufferMemory::Static);
    if (Context* ctx = g_dev->beginFrame()) {
        ctx->bindPipeline(cp);
        ctx->bindStorageBuffer(0, out);
        ctx->bindStorageBuffer(1, inB);
        ctx->dispatch((uint32_t)((n + 63) / 64), 1, 1);
        ctx->memoryBarrier();
        g_dev->endFrame();
    }
    copyThenWait(out, rb, 0, bytes);
    const float* v = (const float*)g_dev->mappedData(rb);
    CHECK(v != nullptr, "readback de la sonda del viento");
    if (v) {
        double worstD = 0.0, worstG = 0.0, worstRel = 0.0;
        for (int i = 0; i < n; ++i) {
            const float* p = &in[16 + (size_t)i * 8];
            const glm::vec3 root(p[0], p[1], p[2]), pu(p[4], p[5], p[6]);
            const glm::vec3 d = windSway(w, root, pu, p[3], p[7]);
            const glm::vec3 g(v[i * 4], v[i * 4 + 1], v[i * 4 + 2]);
            const double e = glm::length(g - d);
            worstD = std::max(worstD, e);
            worstRel = std::max(worstRel, e / std::max(1e-3, (double)p[3]));
            worstG = std::max(worstG, (double)std::fabs(v[i * 4 + 3] - windGust(w, root)));
        }
        std::printf("    %d puntos: desplazamiento GPU − CPU ≤ %.2e m (%.2e por metro de altura) · racha ≤ %.2e\n", n, worstD, worstRel, worstG);
        CHECK(worstRel < 2e-3 && worstG < 2e-3, "la GPU dobla las plantas como su gemelo de CPU");
    }
    g_dev->destroy(out); g_dev->destroy(rb); g_dev->destroy(inB); g_dev->destroy(cp);
}
