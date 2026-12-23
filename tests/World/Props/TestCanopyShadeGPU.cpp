// ================================================================================================
// LA HIERBA DE LEJOS TIENE LA LUZ DE LAS MATAS (`lib/canopy_shade.glsl`, terrain_node.frag). Donde acaban las matas el
// terreno pinta el manto; si su claridad no es la de ellas se ve un corte y lo de detrás parece suelo pelado (22-12: 35/56/23
// contra 83/119/45 a contraluz). Referencia: las caras de la malla de hierba, una a una, con la función de prop_inst.frag.
// Casos: el Sol alto, medio y bajo × mirar hacia él, de lado y de espaldas × la mata tal cual y ensanchada al tope.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Renderer/Shader.h"
#include "Haruka/Tools/ProcGraph/TreeMesh.h"

#include <cmath>
#include <cstdio>
#include <vector>

void testCanopyShade()
{
    BEGIN("hierba de lejos: el manto que pinta el terreno tiene la luz de las matas (GL y Vulkan)");
    using namespace Haruka::Tools::ProcGraph;
    const std::string cs = Haruka::Renderer::Shader::baseDir() + "shaders/tests/canopy_shade_probe.comp";
    PipelineDesc pd; pd.computePath = cs.c_str();
    PipelineHandle cp = g_dev->createPipeline(pd);
    CHECK(valid(cp), "pipeline de canopy_shade_probe.comp creado");
    if (!valid(cp)) return;

    Graph g; TreeMeshData m;
    const int node = g.emplaceNode<TreeMeshNode>(7, 1.2f, 0.02f, 0.0f, 3, 1.0f, TreeStyle::Grass);
    g.compile(); bakeTreeMesh(g, node, m);
    std::vector<float> tris; double area = 0.0, ny = 0.0;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const glm::vec3 c = glm::cross(m.positions[m.indices[t + 1]] - m.positions[m.indices[t]], m.positions[m.indices[t + 2]] - m.positions[m.indices[t]]);
        const float A = 0.5f * glm::length(c);
        if (A <= 0.0f) continue;
        const glm::vec3 n = c / (2.0f * A);
        tris.insert(tris.end(), { n.x, n.y, n.z, A }); area += A; ny += A * std::abs(n.y);
    }
    CHECK(area > 0.0, "la malla de hierba tiene superficie");
    if (area <= 0.0) { g_dev->destroy(cp); return; }

    const double R = 6371000.0;
    const glm::dvec3 up(0.0, 1.0, 0.0);
    double worst = 0.0, worstFlat = 0.0;
    for (double sunDeg : { 60.0, 30.0, 10.0 }) {
        const double s = glm::radians(sunDeg);
        setTestSkyLight(-up * (R + 1.7), R, glm::normalize(glm::dvec3(std::cos(s), std::sin(s), 0.0)));
        struct View { const char* name; glm::vec3 V; float widen; };
        std::vector<View> views;
        for (float w : { 1.0f, 3.5f }) {
            views.push_back({ "hacia el Sol",  { -1.0f, 0.03f, 0.0f }, w });   // V va del punto AL ojo
            views.push_back({ "de lado",       { 0.0f, 0.03f, 1.0f }, w });
            views.push_back({ "de espaldas",   { 1.0f, 0.03f, 0.0f }, w });
        }
        std::vector<float> in(12, 0.0f);
        in[0] = (float)views.size(); in[1] = (float)(tris.size() / 4); in[2] = (float)(ny / area);
        in[4] = 0.36f; in[5] = 0.56f; in[6] = 0.20f; in[8] = 0.0f; in[9] = 0.5f; in[10] = 1.0f;
        for (const View& v : views) in.insert(in.end(), { v.V.x, v.V.y, v.V.z, v.widen });
        in.insert(in.end(), tris.begin(), tris.end());
        const size_t bytes = views.size() * 12 * sizeof(float);
        BufferHandle out = g_dev->createBuffer(BufferUsage::Storage, bytes, nullptr, BufferMemory::Static);
        BufferHandle rb  = g_dev->createBuffer(BufferUsage::Storage, bytes, nullptr, BufferMemory::Readback);
        BufferHandle inB = g_dev->createBuffer(BufferUsage::Storage, in.size() * sizeof(float), in.data(), BufferMemory::Static);
        if (Context* ctx = g_dev->beginFrame()) {
            ctx->bindPipeline(cp);
            ctx->bindStorageBuffer(0, out);
            ctx->bindStorageBuffer(1, inB);
            ctx->dispatch((uint32_t)views.size(), 1, 1);
            ctx->memoryBarrier();
            g_dev->endFrame();
        }
        copyThenWait(out, rb, 0, bytes);
        const float* v = (const float*)g_dev->mappedData(rb);
        CHECK(v != nullptr, "readback del manto");
        for (size_t i = 0; v && i < views.size(); ++i) {
            const float* c = v + i * 12;
            const double rc = c[1] / std::max(c[5], 1e-4f), rf = c[9] / std::max(c[5], 1e-4f);   // el verde manda
            std::printf("    Sol %2.0f° · %-12s · ensanche %.1f: malla %.3f · manto %.3f (×%.2f) · suelo teñido %.3f (×%.2f)\n",
                        sunDeg, views[i].name, views[i].widen, c[5], c[1], rc, c[9], rf);
            CHECK(c[5] > 0.0f, "la malla recibe luz");
            worst = std::max(worst, std::abs(std::log(rc))); worstFlat = std::max(worstFlat, std::abs(std::log(rf)));
        }
        g_dev->destroy(out); g_dev->destroy(rb); g_dev->destroy(inB);
    }
    std::printf("    peor salto en el borde: manto ×%.2f · suelo teñido ×%.2f\n", std::exp(worst), std::exp(worstFlat));
    CHECK(std::exp(worst) < 1.15, "de la mata al manto la claridad cambia menos de un 15 %");
    resetTestSkyLight();
    g_dev->destroy(cp);
}
