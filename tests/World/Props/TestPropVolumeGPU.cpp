// ================================================================================================
// EL PROP DE LEJOS (PropVolumePass, prop_prefilter.*) CONTRA SU MALLA (prop_inst.*), los dos con los shaders del juego.
// Referencia: la malla con el zoom ×8 y promediada de 8×8 en 8×8 píxeles = lo que un píxel debería ver. El volumen se dibuja
// a su tamaño de verdad (16 px, donde releva a la malla; y 8 y 4 px). Cada uno sobre fondo negro y blanco: la diferencia es
// la cobertura. Se exige: la silueta tapa lo mismo, la luz es la misma con el Sol a cada lado, y el pie no queda enterrado.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Core/Camera.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/Tools/ProcGraph/PropMesh.h"
#include "Haruka/Tools/ProcGraph/TreeMesh.h"
#include "Haruka/World/Props/PropVolumePass.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using namespace Haruka::World::Props;
using Haruka::Tools::ProcGraph::TreeMeshData;

struct FrameUbo {
    glm::mat4 view, proj; glm::vec4 cam, sunDir, sunColor; int flags[8]; glm::vec4 moonDir, moonColor;
};
static_assert(sizeof(FrameUbo) == 240, "PerFrameData");

std::vector<PropVertex> vertsOf(const TreeMeshData& m) {
    std::vector<PropVertex> v;
    for (size_t i = 0; i < m.positions.size(); ++i) {
        PropVertex p; p.pos = m.positions[i];
        p.normal = glm::packSnorm3x10_1x2(glm::vec4(i < m.normals.size() ? m.normals[i] : glm::vec3(0, 1, 0), 0.0f));
        const glm::vec3 c = i < m.colors.size() ? m.colors[i] : glm::vec3(0.5f);
        p.color = glm::packUnorm4x8(glm::vec4(glm::min(c / 2.0f, glm::vec3(1.0f)), 0.5f));   // escala 2
        p.uv = glm::vec2(0.0f); v.push_back(p);
    }
    return v;
}
struct Img { std::vector<glm::vec4> px; int w = 0; };   // rgb premultiplicado · cobertura
} // namespace

void testPropVolumeScene()
{
    BEGIN("props de lejos: el volumen se ve como la malla (cobertura y luz, GL y Vulkan)");
    using namespace Haruka::Tools::ProcGraph;
    using Haruka::Renderer::InstanceDataFloat;
    const int W = 256;
    const bool isVk = g_dev->backend() == Backend::Vulkan;

    struct Case { const char* name; TreeMeshData m; };
    std::vector<Case> cases;
    for (auto [nm, st, h] : { std::tuple{ "frondosa", TreeStyle::Broadleaf, 9.0f }, std::tuple{ "conifera", TreeStyle::Conifer, 14.0f } }) {
        Graph g; const int node = g.emplaceNode<TreeMeshNode>(11, h, 0.25f, 1.0f, 6, 1.0f, st);
        g.compile(); Case c{ nm, {} }; bakeTreeMesh(g, node, c.m); cases.push_back(std::move(c));
    }
    cases.push_back({ "roca", bakeRockMesh(5, 1.0f, 0.72f) });

    PropVolumePass pass;
    PropMeanMaterial mat; mat.roughness = 0.6f;
    for (const Case& c : cases) pass.add(c.name, c.m, mat);
    pass.update(true);

    const std::string sd = Haruka::Renderer::Shader::baseDir() + "shaders/", vs = sd + "prop_inst.vert", fs = sd + "prop_inst.frag";
    PipelineDesc pd; pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
    appendPropVertexLayout(pd.vertexLayout, true);
    Haruka::Renderer::GPUInstancing::appendInstanceLayout(pd.vertexLayout, 1);
    pd.topology = PrimitiveTopology::Triangles; pd.depth.test = pd.depth.write = true; pd.cull = CullMode::Back;
    PipelineHandle mesh = g_dev->createPipeline(pd);
    CHECK(valid(mesh), "pipeline de malla creado");
    const uint8_t white[4] = { 255, 255, 255, 255 };
    TextureDesc td; td.width = td.height = 1; td.format = Format::RGBA8; td.filter = Filter::Nearest; td.wrap = Wrap::ClampToEdge; td.initialData = white;
    TextureHandle tex = g_dev->createTexture(td);
    Haruka::Renderer::GPUInstancing inst; inst.init(1000);
    BufferHandle pf = g_dev->createBuffer(BufferUsage::Uniform, sizeof(FrameUbo), nullptr, BufferMemory::Dynamic);
    BufferHandle ppB = g_dev->createBuffer(BufferUsage::Uniform, sizeof(PropParams), nullptr, BufferMemory::Dynamic);

    const glm::vec3 fwd = glm::normalize(glm::vec3(1.0f, -0.05f, 0.25f));
    const float dist = 600.0f;
    double worstCov = 0.0, worstPx = 0.0, worstLit = 0.0;
    for (const Case& cs : cases) {
        const int vi = pass.index(cs.name);
        const float size = pass.sizeM(vi);
        CHECK(size > 0.0f, "el volumen está horneado y subido");
        if (size <= 0.0f || !valid(mesh)) continue;
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (const glm::vec3& p : cs.m.positions) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
        const auto verts = vertsOf(cs.m);
        BufferHandle vb = g_dev->createBuffer(BufferUsage::Vertex, verts.size() * sizeof(PropVertex), verts.data());
        BufferHandle ib = g_dev->createBuffer(BufferUsage::Index, cs.m.indices.size() * sizeof(unsigned), cs.m.indices.data());
        const glm::quat q = glm::angleAxis(0.7f, glm::vec3(0, 1, 0));
        const glm::vec3 pos = fwd * dist - q * (0.5f * (lo + hi));

        auto shot = [&](bool volume, float sizePx, const glm::vec3& sun) {
            Img out; out.w = W; out.px.assign((size_t)W * W, glm::vec4(0.0f));
            std::vector<uint8_t> bg[2];
            const float focal = sizePx * dist / size;
            Haruka::Core::Camera cam(Haruka::Tools::WorldPos(0.0, 0.0, 0.0));
            cam.zoom = glm::degrees(2.0f * std::atan(0.5f * (float)W / focal));
            FrameUbo u{}; u.view = glm::lookAt(glm::vec3(0.0f), fwd, glm::vec3(0, 1, 0)); u.proj = cam.getProjectionMatrix(1.0f);
            u.sunDir = glm::vec4(sun, 0.0f); u.sunColor = glm::vec4(1.0f);
            PropParams pp{}; pp.matPBR = glm::vec4(0.0f, 0.6f, 1.0f, 0.0f); pp.flags = glm::vec4(focal, 1.0f, 1.0f, 0.0f);
            for (int b = 0; b < 2; ++b) {
                g_dev->updateBuffer(pf, 0, sizeof(u), &u); g_dev->updateBuffer(ppB, 0, sizeof(pp), &pp);
                bg[b].assign((size_t)W * W * 4, 0);
                if (Context* c = g_dev->beginFrame()) {
                    inst.beginFrame();
                    ClearValues cv; cv.color[0] = cv.color[1] = cv.color[2] = (float)b; cv.color[3] = 1.0f; cv.depth = 0.0f;
                    c->beginRenderPass({}, cv); c->setViewport(0, 0, W, W);
                    InstanceDataFloat d = InstanceDataFloat::make(pos, q, glm::vec3(1.0f), glm::vec3(1.0f));
                    if (volume) { d.breakMask = PropVolumePass::tag(0.0f, vi); pass.draw(c, inst, pf, pp, { d }); }
                    else {
                        c->bindPipeline(mesh); c->bindUniformBuffer(0, pf); c->bindUniformBuffer(6, ppB);
                        for (uint32_t t : { 0u, 1u, 2u, 3u, 4u, 21u }) c->bindTexture(t, tex);
                        c->bindVertexBuffer(vb, 0); c->bindIndexBuffer(ib);
                        inst.setInstances({ d }); inst.render(c, (uint32_t)cs.m.indices.size(), 1);
                    }
                    c->endRenderPass();
                    if (!isVk) g_dev->readPixels(0, 0, W, W, Format::RGBA8, bg[b].data());
                    g_dev->endFrame(); pumpWindowEvents();
                    if (isVk) g_dev->readPixels(0, 0, W, W, Format::RGBA8, bg[b].data());
                }
            }
            for (size_t i = 0; i < out.px.size(); ++i) {
                glm::vec3 k(bg[0][i * 4], bg[0][i * 4 + 1], bg[0][i * 4 + 2]), w(bg[1][i * 4], bg[1][i * 4 + 1], bg[1][i * 4 + 2]);
                out.px[i] = glm::vec4(k / 255.0f, 1.0f - glm::clamp((w.g - k.g) / 255.0f, 0.0f, 1.0f));
            }
            return out;
        };
        const glm::vec3 side = glm::normalize(glm::cross(fwd, glm::vec3(0, 1, 0)));
        for (float sizePx : { 16.0f, 8.0f, 4.0f }) {
            std::printf("    %-9s %2.0f px:", cs.name, sizePx);
            for (int si = 0; si < 3; ++si) {
                const char* nm[3] = { "Sol detrás", "de lado", "de frente" };
                const glm::vec3 sun = glm::normalize((si == 0 ? -fwd : si == 1 ? side : fwd) + glm::vec3(0, 0.6f, 0));
                setTestSkyLight(glm::dvec3(0.0, -6371002.0, 0.0), 6371000.0, glm::dvec3(sun));
                const Img R = shot(false, sizePx * 8.0f, sun), V = shot(true, sizePx, sun);
                // El mismo centro: el píxel (i,j) del volumen es el bloque de 8×8 alrededor del centro de la referencia.
                double cr = 0, cv = 0, err = 0; glm::dvec3 lr(0.0), lv(0.0);
                for (int j = 0; j < W / 8; ++j) for (int i = 0; i < W / 8; ++i) {
                    glm::vec4 a(0.0f);
                    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) a += R.px[(size_t)(j * 8 + y) * W + (size_t)(i * 8 + x)];
                    a /= 64.0f;
                    const int o = W / 2 - W / 16;
                    const glm::vec4 b = V.px[(size_t)(j + o) * W + (size_t)(i + o)];
                    cr += a.a; cv += b.a; err += std::abs(a.a - b.a); lr += glm::dvec3(a); lv += glm::dvec3(b);
                }
                const double cov = cv / std::max(cr, 1e-6), lit = (lv.g / std::max(cv, 1e-6)) / std::max(lr.g / std::max(cr, 1e-6), 1e-6);
                std::printf("  %s [tapa ×%.2f · píxel %.2f · luz ×%.2f]", nm[si], cov, err / std::max(cr, 1e-6), lit);
                CHECK(cr > 1.0, "la malla de referencia se ve");
                worstCov = std::max(worstCov, std::abs(cov - 1.0)); worstLit = std::max(worstLit, std::abs(std::log(std::max(lit, 1e-3))));
                if (sizePx > 10.0f) worstPx = std::max(worstPx, err / std::max(cr, 1e-6));
            }
            std::printf("\n");
        }
        g_dev->waitIdle(); g_dev->destroy(vb); g_dev->destroy(ib);
    }
    std::printf("    peor: cobertura %.0f %% · por píxel (16 px) %.2f · luz ×%.2f\n", worstCov * 100, worstPx, std::exp(worstLit));
    CHECK(worstCov < 0.10, "tapa lo mismo que la malla (±10 %)");
    CHECK(worstPx < 0.20, "en el relevo (16 px), píxel a píxel, menos de un 20 % de la silueta cambia");
    CHECK(std::exp(worstLit) < 1.15, "la luz es la de la malla (±15 %) con el Sol a cualquier lado");
    resetTestSkyLight();
    g_dev->waitIdle(); pass.shutdown();
    g_dev->destroy(mesh); g_dev->destroy(tex); g_dev->destroy(pf); g_dev->destroy(ppB);
}
