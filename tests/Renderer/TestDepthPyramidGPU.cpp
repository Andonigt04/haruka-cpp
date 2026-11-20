// ================================================================================================
// LA OCLUSIÓN DEL RECORTE ÚNICO (Hi-Z, Renderer/DepthPyramid.h + World/ViewCull.h `OcclusionMap`), en la GPU.
//
// Un MURO a distancia plana conocida que tapa un rectángulo ASIMÉTRICO de la vista (para que un volteo en x o en y se
// note); el resto, cielo. Se dibuja con la proyección real de la cámara (reversed-Z infinita, con la Y de Vulkan dentro)
// en un target propio, se hace la pirámide y se baja el mapa. Lo que fija, en GL y en Vulkan:
//  1. las casillas enteras dentro del muro dan su distancia (±2 %) y las enteras fuera, cielo;
//  2. la orientación: un punto arriba a la izquierda del muro cae en el muro y uno abajo a la derecha, en el cielo;
//  3. la consulta (`sphereOccluded`) tapa una esfera detrás del muro y no una delante ni una al lado.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"
#include "Haruka/Core/Camera.h"
#include "Haruka/Renderer/DepthPyramid.h"
#include "Haruka/Renderer/Shader.h"

#include <cstddef>
#include <cstdio>
#include <vector>

using namespace Haruka::RHI;

void testDepthPyramid() {
    BEGIN("oclusion: la piramide de distancias (Hi-Z) de una profundidad conocida, y la consulta");
    const int W = 640, H = 360;
    const double D = 40.0, wx0 = -0.6, wx1 = 0.2, wy0 = -0.2, wy1 = 0.7;   // el muro, en ndc de la vista
    RenderTargetDesc d{};
    d.width = W; d.height = H;
    d.colorFormats = { Format::RGBA8 }; d.colorFilter = Filter::Nearest;
    d.hasDepth = true; d.depthFormat = Format::D32F;
    RenderPassHandle scene = g_dev->createRenderTarget(d);
    CHECK(valid(scene), "el target de la escena");
    if (!valid(scene)) return;

    Haruka::Core::Camera cam(Haruka::Tools::WorldPos(0.0, 0.0, 0.0));
    cam.setNearPlane(0.5f);
    const float aspect = (float)W / (float)H;
    const glm::mat4 vpRot = cam.getProjectionMatrix(aspect) * glm::mat4(glm::mat3(cam.getViewMatrix()));
    const Haruka::World::ViewCull v = Haruka::World::ViewCull::make(glm::dvec3(0.0), glm::dvec3(cam.getFront()),
                                                                    glm::radians((double)cam.zoom), aspect, H, glm::dvec3(cam.getUp()));
    // El muro: sus esquinas en la vista, a distancia plana D, proyectadas con la MISMA matriz que la escena.
    struct Vtx { float px, py, pz; float r, g, b; };
    auto corner = [&](double nx, double ny) {
        const glm::dvec3 p = (v.viewDir + v.right * (nx * v.tanH) + v.up * (ny * v.tanV)) * D;
        const glm::vec4 c = vpRot * glm::vec4(glm::vec3(p), 1.0f);
        return Vtx{ c.x / c.w, c.y / c.w, c.z / c.w, 1.0f, 1.0f, 1.0f };
    };
    const Vtx a = corner(wx0, wy0), b = corner(wx1, wy0), c = corner(wx1, wy1), e = corner(wx0, wy1);
    const Vtx verts[6] = { a, b, c, a, c, e };

    const std::string base = Haruka::Renderer::Shader::baseDir();
    const std::string vs = base + "shaders/tests/rhitest_vcolor.vert", fs = base + "shaders/tests/rhitest_vcolor.frag";
    PipelineDesc pd;
    pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
    pd.vertexLayout.strides = { (uint32_t)sizeof(Vtx) };
    pd.vertexLayout.attributes = { { 0, (uint32_t)offsetof(Vtx, px), Format::RGB32F, 0 }, { 2, (uint32_t)offsetof(Vtx, r), Format::RGB32F, 0 } };
    pd.topology = PrimitiveTopology::Triangles;
    pd.depth.test = true; pd.depth.write = true;   // reversed-Z: Greater (lo de por defecto)
    pd.blend.enable = false; pd.cull = CullMode::None;
    PipelineHandle pipe = g_dev->createPipeline(pd);
    BufferHandle vb = g_dev->createBuffer(BufferUsage::Vertex, sizeof(verts), verts);
    CHECK(valid(pipe) && valid(vb), "el pipeline del muro");

    Haruka::Renderer::DepthPyramid pyr;
    CHECK(pyr.init(g_dev), "la piramide se crea");
    const Haruka::World::OcclusionMap* map = nullptr;
    for (int frame = 0; frame < 12 && !map; ++frame) {
        if (Context* ctx = g_dev->beginFrame()) {
            if (frame == 0) {
                ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;   // reversed-Z: 0 = cielo
                ctx->beginRenderPass(scene, cv);
                ctx->setViewport(0, 0, W, H);
                ctx->bindPipeline(pipe); ctx->bindVertexBuffer(vb); ctx->draw(6);
                ctx->endRenderPass();
                pyr.build(ctx, scene, W, H, v, vpRot, 0.5);
            }
            map = pyr.latest(ctx);
        }
        g_dev->endFrame();
        pumpWindowEvents();
    }
    CHECK(map && map->valid(), "el mapa llega a la CPU");
    if (map && map->valid()) {
        int inN = 0, inBad = 0, outN = 0, outBad = 0;
        for (int j = 0; j < map->h; ++j) for (int i = 0; i < map->w; ++i) {
            const double x0 = -1.0 + 2.0 * i / map->w, x1 = -1.0 + 2.0 * (i + 1) / map->w;
            const double y0 = -1.0 + 2.0 * j / map->h, y1 = -1.0 + 2.0 * (j + 1) / map->h;
            const float fv = map->far[(size_t)j * map->w + i];
            // Medio texel de la escena de margen por el raster del borde.
            const double mx = 1.0 / W, my = 1.0 / H;
            if (x0 >= wx0 + mx && x1 <= wx1 - mx && y0 >= wy0 + my && y1 <= wy1 - my) { ++inN; inBad += std::abs(fv - D) > 0.02 * D; }
            else if (x1 <= wx0 - mx || x0 >= wx1 + mx || y1 <= wy0 - my || y0 >= wy1 + my) { ++outN; outBad += fv < 1e30f; }
        }
        auto at = [&](double nx, double ny) {
            const int i = std::clamp((int)((nx * 0.5 + 0.5) * map->w), 0, map->w - 1), j = std::clamp((int)((ny * 0.5 + 0.5) * map->h), 0, map->h - 1);
            return map->far[(size_t)j * map->w + i];
        };
        const float upLeft = at(-0.4, 0.5), downRight = at(0.5, -0.5);
        std::printf("    mapa %dx%d · casillas dentro del muro %d (mal %d) · fuera %d (mal %d) · arriba-izquierda %.2f m · abajo-derecha %.2e\n",
                    map->w, map->h, inN, inBad, outN, outBad, upLeft, downRight);
        CHECK(inN > 0 && inBad == 0, "dentro del muro, su distancia (2 %)");
        CHECK(outN > 0 && outBad == 0, "fuera, cielo");
        CHECK(std::abs(upLeft - D) < 0.02 * D && downRight > 1e30f, "la orientacion: arriba-izquierda en el muro, abajo-derecha en el cielo");
        auto sphereAt = [&](double nx, double ny, double f) { return v.camPos + (v.viewDir + v.right * (nx * v.tanH) + v.up * (ny * v.tanV)) * f; };
        const bool behind = map->sphereOccluded(sphereAt(-0.2, 0.2, 120.0), 2.0);
        const bool front = map->sphereOccluded(sphereAt(-0.2, 0.2, 20.0), 2.0);
        const bool aside = map->sphereOccluded(sphereAt(0.6, 0.2, 120.0), 2.0);
        std::printf("    esfera detras del muro: %s · delante: %s · al lado: %s\n", behind ? "tapada" : "visible", front ? "tapada" : "visible", aside ? "tapada" : "visible");
        CHECK(behind, "la esfera de detras del muro sale tapada");
        CHECK(!front && !aside, "CONTRAPRUEBA: ni la de delante ni la de al lado");
    }
    pyr.shutdown();
    g_dev->destroy(vb); g_dev->destroy(pipe); g_dev->destroy(scene);
}
