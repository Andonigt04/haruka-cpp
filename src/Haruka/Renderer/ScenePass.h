#pragma once
/**
 * @file Renderer/ScenePass.h
 * @brief EL PASE DE ESCENA como modulo: los OBJETOS de la escena (modelos, componentes de malla,
 *        primitivas; cada uno con su UBO por objeto y su material) y las PIEZAS DE CONSTRUCCION
 *        instanciadas (agrupadas por malla + material, un draw por grupo). Abre el render pass de
 *        escena sin clear (el cielo ya esta pintado) y lo deja abierto para que los props dibujen
 *        detras; el cierre lo hace quien llama. Vivia en `Application::passSceneObjects` (~290
 *        lineas) y el arranque en `passSceneSetup`.
 */
#include "Haruka/World/Props/LoadController.h"
#include <memory>
#include <string>
#include <vector>

#include "Haruka/Core/Scene/SceneRenderPolicy.h"   // RenderCommand
#include "Haruka/Renderer/GPUInstancing.h"
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/World/ViewCull.h"

namespace Haruka { namespace Core { class Camera; } namespace RHI { class Context; } }
namespace Haruka::World::Planet { class PlanetarySystem; }

namespace Haruka::Renderer {

class ClusterCull;
class DepthPyramid;

class ScenePass {
public:
    struct Frame {
        Core::Camera*         camera  = nullptr;
        World::Planet::PlanetarySystem*      planets = nullptr;    ///< la vertical del planeta para los personajes
        RHI::BufferHandle     perFrameUBO{};        ///< binding 0 (view/proj + luces)
        RHI::RenderPassHandle sceneTargetPass{};    ///< invalido = backbuffer
        uint32_t width = 1, height = 1;
        World::ViewCull view;                       ///< LA vista del frame (`Application::frameView()`)
    };
    /// Lo que mide menos que esto en pantalla no se dibuja (subpíxel).
    static constexpr double kMinPx = 1.0;
    /// THE ENGINE DECIDES THE LEVEL OF DETAIL (13-12, Andoni: "las casas no deciden lod eso lo hace el motor"): a model
    /// brings only its level files; the level is its size on screen against ONE threshold for all of them (`lodPx0()`:
    /// the finest from it, the next from `kLodStep` of it, below that the coarsest), and that threshold is moved by a
    /// closed loop on the GPU ms of the pass that draws them (`m_lodCtl`, budget scaled by the quality setting). A
    /// strong GPU sees the fine levels from farther; a slow one drops them sooner. No distances, nothing per object.
    static constexpr float  kLodPxMin = 100.0f, kLodPxMax = 4000.0f;   ///< the threshold's range (px of the diameter)
    static constexpr double kLodStep  = 0.24;                          ///< the next level's threshold, of the finest's
    static constexpr double kLodBudgetMs = 3.0;                        ///< at Medium quality (×1)
    /// The threshold now (px): the finest level of a model from this size on screen of its diameter.
    double lodPx0() const;
    /// TOTAL = lo que el frame podia dibujar antes de culling; RENDERED = lo que entro.
    struct DrawStats {
        int renderedDrawCalls = 0, renderedVertices = 0, renderedTriangles = 0;
        int totalDrawCalls = 0,    totalVertices = 0,    totalTriangles = 0;
    };

    ScenePass();    ///< out of line: members of types only the .cpp sees (`Gathered`, `ClusterCull`)
    ~ScenePass();
    void shutdown();
    void beginFrame() { if (m_instancing) m_instancing->beginFrame(); }

    /// Crea (o recrea, si cambia el look) el pipeline, abre el pass SIN clear y ata los UBO.
    /// `useFinalLook` = final.frag (HDR/bloom/SSAO/IBL/sombras) frente a preview.frag.
    void begin(RHI::Context* ctx, const Frame& f, bool useFinalLook);
    /// GATHER, before the scene's render pass opens (and after physics moved things): the cull of each object, the
    /// instanced batches and the GPU cluster cull of the meshes that come in clusters (`ClusterCull`: a dispatch, so it
    /// cannot run inside the pass in Vulkan). `pyramid` = what covered the previous frame (may be null).
    void prepare(RHI::Context* ctx, const Frame& f, const std::vector<Core::Scene::RenderCommand>& queue,
                 const DepthPyramid* pyramid);
    /// Los objetos de la cola + las piezas de construccion instanciadas. Deja atado `pso()`. Draws what `prepare`
    /// gathered this frame; without it (editor, tests), gathers here without the cluster cull.
    void drawObjects(RHI::Context* ctx, const Frame& f, const std::vector<Core::Scene::RenderCommand>& queue, DrawStats& st);

    /// The GPU cluster cull's last count (`ClusterCull`, every few frames): triangles seen of those queued, and the
    /// meshes it took this frame. 0/0 = nothing counted yet.
    void clusterStats(uint64_t& seenTris, uint64_t& queuedTris, size_t& jobs, uint64_t* commands = nullptr) const;
    RHI::PipelineHandle pso() const { return m_scenePSO; }        ///< para restaurarlo tras otro pase
    RHI::BufferHandle   perObjectUBO();                           ///< binding 1 (lo crea si falta)
    size_t hostBytes() const { return m_instancing ? m_instancing->hostBytes() : 0; }

private:
    RHI::OwnedPipeline m_scenePSO{};
    /// Los CUERPOS DEL CIELO (Sol, Luna): mismo shader, pero su luz se SUMA a la del aire que hay
    /// delante (el cielo ya pintado es esa luz dispersada). Ver `drawObjects`.
    RHI::OwnedPipeline m_skyBodyPSO{};
    RHI::OwnedPipeline m_glassPSO{};   ///< (29-11) CRISTAL: mezcla alfa, sin escribir profundidad, a dos caras
    bool                m_scenePSOFinalLook = false;
    RHI::OwnedBuffer   m_perObjectUBO{};
    /// UNO POR OBJETO DIBUJADO EN EL FRAME (crece, no se encoge). Ver `objectUBO`.
    std::vector<RHI::OwnedBuffer> m_objectUBOs;
    RHI::BufferHandle   objectUBO(size_t i);
    /// Piezas de construccion: mismo Vertex + stream de instancia; un draw por (malla, material).
    RHI::OwnedPipeline m_constInstPSO{};
    RHI::OwnedBuffer   m_constParamsUBO{};   // PropParams de la obra (binding 6, prop_inst.frag)
    std::unique_ptr<GPUInstancing> m_instancing;
    /// The loop of the levels of detail (see `lodPx0`). Starts where the old fixed 500 px was.
    struct Gathered;
    std::unique_ptr<Gathered> m_gathered;
    bool m_prepared = false;
    std::unique_ptr<ClusterCull> m_clusterCull;
    World::Props::LoadController m_lodCtl = [] { World::Props::LoadController c; c.detail = 0.564f; return c; }();
    void feedLodLoop();
};

} // namespace Haruka::Renderer
