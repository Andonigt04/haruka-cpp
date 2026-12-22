// ================================================================================================
// LO QUE PISA EL SUELO, EN LA GPU (GL y Vulkan)
//  1. `lib/plant_bend.glsl` (lo que usa prop_inst.vert) contra su gemelo de CPU (`World/Props/PlantBend.h`).
//  2. LA CADENA ENTERA: un peso estampado en el campo de verdad (`Renderer::GroundField`), leído con la MISMA búsqueda
//     que el vertex shader de los props, cae donde se estampó, con su fuerza y hacia donde iba; fuera no hay nada; y
//     se olvida como e^(−t/τ). Si un backend invirtiera la UV del campo, el peso aparecería en el sitio espejo.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Renderer/FallbackTexture.h"
#include "Haruka/Renderer/GroundField.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/World/Props/PlantBend.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {
// Corre la sonda: `in` ya lleva cabecera y puntos; devuelve 4 floats por punto.
std::vector<float> runProbe(PipelineHandle cp, const std::vector<float>& in, int n, TextureHandle field) {
    std::vector<float> res;
    const size_t bytes = (size_t)n * 4 * sizeof(float);
    BufferHandle out = g_dev->createBuffer(BufferUsage::Storage, bytes, nullptr, BufferMemory::Static);
    BufferHandle rb  = g_dev->createBuffer(BufferUsage::Storage, bytes, nullptr, BufferMemory::Readback);
    BufferHandle inB = g_dev->createBuffer(BufferUsage::Storage, in.size() * sizeof(float), in.data(), BufferMemory::Static);
    if (Context* ctx = g_dev->beginFrame()) {
        ctx->bindPipeline(cp);
        ctx->bindStorageBuffer(0, out);
        ctx->bindStorageBuffer(1, inB);
        ctx->bindTexture(21, field);
        ctx->dispatch((uint32_t)((n + 63) / 64), 1, 1);
        ctx->memoryBarrier();
        g_dev->endFrame();
    }
    copyThenWait(out, rb, 0, bytes);
    if (const float* v = (const float*)g_dev->mappedData(rb)) res.assign(v, v + (size_t)n * 4);
    g_dev->destroy(out); g_dev->destroy(rb); g_dev->destroy(inB);
    return res;
}
}

void testPlantBendParity()
{
    BEGIN("lo que pisa el suelo: la flexión de la GPU = su gemelo de CPU, y el peso cae en el campo donde se pisó (GL y Vulkan)");
    using namespace Haruka::World::Props;
    const std::string cs = Haruka::Renderer::Shader::baseDir() + "shaders/tests/plant_bend_probe.comp";
    PipelineDesc pd; pd.computePath = cs.c_str();
    PipelineHandle cp = g_dev->createPipeline(pd);
    CHECK(valid(cp), "pipeline de plant_bend_probe.comp creado");
    if (!valid(cp)) return;

    // ── 1. La flexión ──────────────────────────────────────────────────────────────────────────
    {
        const int n = 4096;
        std::vector<float> in(16 + (size_t)n * 16, 0.0f);
        in[0] = (float)n; in[1] = 0.0f;
        uint32_t seed = 2212u;
        auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
        struct Plant { float H, r, E; } kinds[] = { { 0.3f, 0.005f, 1e9f }, { 1.6f, 0.12f, 6e9f }, { 9.0f, 0.3f, 8e9f }, { 3.2f, 0.3f, 3e7f } };
        const float forces[] = { 2.0f, 30.0f, 785.0f, 98000.0f };
        for (int i = 0; i < n; ++i) {
            const Plant k = kinds[i % 4];
            const float F = forces[(i / 4) % 4];
            const glm::vec3 up = glm::normalize(glm::vec3(rnd() - 0.5f, 3.0f, rnd() - 0.5f));
            const glm::vec3 dir = glm::normalize(glm::cross(up, glm::vec3(rnd() - 0.5f, 0.0f, rnd() - 0.5f) + glm::vec3(0.01f, 0, 0)));
            const glm::vec3 root((rnd() - 0.5f) * 120.0f, (rnd() - 0.5f) * 6.0f, (rnd() - 0.5f) * 120.0f);
            const glm::vec3 p = root + up * (k.H * rnd()) + glm::vec3(rnd() - 0.5f, 0.0f, rnd() - 0.5f) * (0.4f * k.H);
            float* q = &in[16 + (size_t)i * 16];
            q[0] = p.x; q[1] = p.y; q[2] = p.z; q[3] = root.x; q[4] = root.y; q[5] = root.z;
            q[6] = up.x; q[7] = up.y; q[8] = up.z; q[9] = dir.x; q[10] = dir.y; q[11] = dir.z;
            q[12] = F; q[13] = k.H; q[14] = k.r; q[15] = k.E;
        }
        const std::vector<float> v = runProbe(cp, in, n, Haruka::Renderer::fallbackTexture(Haruka::Renderer::FallbackTex::White));
        CHECK(!v.empty(), "readback de la flexión");
        if (!v.empty()) {
            double worst = 0.0, worstRel = 0.0, moved = 0.0;
            for (int i = 0; i < n; ++i) {
                const float* q = &in[16 + (size_t)i * 16];
                const glm::vec3 p(q[0], q[1], q[2]);
                const glm::vec3 c = plantBend(p, glm::vec3(q[3], q[4], q[5]), glm::vec3(q[6], q[7], q[8]), glm::vec3(q[9], q[10], q[11]),
                                              q[12], q[13], q[14], q[15]);
                const double e = glm::length(glm::vec3(v[i * 4], v[i * 4 + 1], v[i * 4 + 2]) - c);
                worst = std::max(worst, e); worstRel = std::max(worstRel, e / q[13]);
                moved = std::max(moved, (double)glm::length(c - p));
            }
            std::printf("    %d puntos (hierba, arbusto, árbol, cactus × 2 N..98 kN): GPU − CPU ≤ %.2e m (%.2e de la altura) · el que más se mueve %.2f m\n",
                        n, worst, worstRel, moved);
            CHECK(worstRel < 1e-4 && moved > 0.1, "la GPU dobla cada planta como su gemelo de CPU");
        }
    }

    // ── 2. La cadena: peso → campo → lo que lee el vertex shader ───────────────────────────────
    {
        Haruka::Renderer::GroundField field;
        Haruka::Renderer::GroundField::Config c;   // la del juego: 512 × 0,25 m, τ = 5 s
        CHECK(field.init(g_dev, c), "el campo de empuje arranca");
        if (field.ready()) {
            const glm::dvec3 up = glm::normalize(glm::dvec3(0.2, 0.95, -0.1));
            const glm::dvec3 cam = up * (6371000.0 + 31.0);
            // Primer frame: ancla el marco. Luego, un personaje de 785 N a 10 m al ESTE y 6 al NORTE del centro (asimétrico:
            // un espejo en cualquier eje lo movería), andando hacia el norte.
            if (Context* ctx = g_dev->beginFrame()) { field.update(ctx, cam, up, 0.016f); g_dev->endFrame(); }
            const auto v0 = field.view();
            const glm::dvec3 foot = v0.anchor + v0.east * 10.0 + v0.north * 6.0 - up * 1.7;
            field.stamp(foot, 0.5f, glm::vec3(v0.north * 1.4), 0.785f, 0.0f);
            if (Context* ctx = g_dev->beginFrame()) { field.update(ctx, cam, up, 0.016f); g_dev->endFrame(); }
            g_dev->waitIdle();
            const auto v = field.view();
            CHECK(v.res == 512, "el campo tiene su marco");
            auto probeAt = [&](const std::vector<glm::dvec3>& pts) {
                std::vector<float> in(16 + pts.size() * 4, 0.0f);
                in[0] = (float)pts.size(); in[1] = 1.0f;
                const glm::vec3 o(v.anchor - cam);   // lo mismo que `PropSystemBase::makeParams`
                in[4] = o.x; in[5] = o.y; in[6] = o.z; in[7] = v.texelM;
                in[8] = (float)v.east.x; in[9] = (float)v.east.y; in[10] = (float)v.east.z; in[11] = (float)v.res;
                in[12] = (float)v.north.x; in[13] = (float)v.north.y; in[14] = (float)v.north.z;
                for (size_t i = 0; i < pts.size(); ++i) { const glm::vec3 r(pts[i] - cam); in[16 + i * 4] = r.x; in[17 + i * 4] = r.y; in[18 + i * 4] = r.z; }
                return runProbe(cp, in, (int)pts.size(), field.texture());
            };
            // Bajo el pie (a 0,1 m del centro, a la altura de la raíz de una planta), en el espejo E, en el espejo N y lejos.
            const std::vector<glm::dvec3> pts = {
                foot + v.east * 0.1, v.anchor - v.east * 10.0 + v.north * 6.0 - up * 1.7,
                v.anchor + v.east * 10.0 - v.north * 6.0 - up * 1.7, foot + v.east * 3.0 };
            const std::vector<float> r = probeAt(pts);
            CHECK(!r.empty(), "readback de la cadena");
            if (!r.empty()) {
                const glm::dvec3 dir(r[0], r[1], r[2]);
                std::printf("    bajo el pie: %.1f N hacia el norte %.4f · espejo Este %.1f N · espejo Norte %.1f N · a 3 m %.1f N\n",
                            r[3], glm::dot(dir, v.north), r[7], r[11], r[15]);
                CHECK(std::abs(r[3] - 785.0f) < 785.0f * 0.01f, "bajo el pie, su peso (785 N, al 1 % del half float)");
                CHECK(glm::dot(dir, v.north) > 0.98, "empuja hacia donde andaba (el norte; a 0,1 m del centro el borde apenas abre)");
                CHECK(r[7] == 0.0f && r[11] == 0.0f, "en los sitios ESPEJO no hay nada: la UV va igual en este backend");
                CHECK(r[15] == 0.0f, "fuera de la huella no empuja");
            }
            // Un frame sin pisar de τ segundos: queda e^-1.
            if (Context* ctx = g_dev->beginFrame()) { field.update(ctx, cam, up, c.pushRecoverS); g_dev->endFrame(); }
            g_dev->waitIdle();
            const std::vector<float> r2 = probeAt({ pts[0] });
            if (!r2.empty() && !r.empty()) {
                std::printf("    tras τ = %.0f s sin pisar: %.1f N (%.3f del peso; e^-1 = 0,368)\n", c.pushRecoverS, r2[3], r2[3] / r[3]);
                CHECK(std::abs(r2[3] / r[3] - 0.3679f) < 0.01f, "se olvida como e^(−t/τ)");
            }
            field.shutdown();
        }
    }
    g_dev->destroy(cp);
}
