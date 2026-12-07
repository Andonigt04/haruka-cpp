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
#include <memory>
#include <string>
#include <vector>

#include "Haruka/Core/Scene/SceneRenderPolicy.h"   // RenderCommand
#include "Haruka/Renderer/GPUInstancing.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/World/ViewCull.h"

namespace Haruka { namespace Core { class Camera; } namespace RHI { class Context; } }
namespace Haruka::World::Planet { class PlanetarySystem; }

namespace Haruka::Renderer {

class ScenePass {
public:
    /// Un LOTE de instancias de un modelo que aporta un sistema (asentamientos…), ya recortado por la
    /// vista (`World::ViewCull`) y con su LOD elegido: entra en el pase instanciado de la escena. Cada
    /// malla del modelo se dibuja con SU material (`Mesh::albedoTexture`). Instancias cámara-relativas.
    struct ModelBatch {
        std::string modelPath;
        int primitive = -1;   ///< o una PRIMITIVA (`Tools::PrimitiveType`, lado 1 centrada), con el color de la instancia
        std::vector<InstanceDataFloat> instances;
    };
    struct Frame {
        Core::Camera*         camera  = nullptr;
        World::Planet::PlanetarySystem*      planets = nullptr;    ///< la vertical del planeta para los personajes
        RHI::BufferHandle     perFrameUBO{};        ///< binding 0 (view/proj + luces)
        RHI::RenderPassHandle sceneTargetPass{};    ///< invalido = backbuffer
        uint32_t width = 1, height = 1;
        World::ViewCull view;                       ///< LA vista del frame (`Application::frameView()`)
        const std::vector<ModelBatch>* batches = nullptr;   ///< lotes de otros sistemas (ver `ModelBatch`)
    };
    /// Lo que mide menos que esto en pantalla no se dibuja (subpíxel).
    static constexpr double kMinPx = 1.0;
    /// TOTAL = lo que el frame podia dibujar antes de culling; RENDERED = lo que entro.
    struct DrawStats {
        int renderedDrawCalls = 0, renderedVertices = 0, renderedTriangles = 0;
        int totalDrawCalls = 0,    totalVertices = 0,    totalTriangles = 0;
    };

    ~ScenePass();
    void shutdown();
    void beginFrame() { if (m_instancing) m_instancing->beginFrame(); }

    /// Crea (o recrea, si cambia el look) el pipeline, abre el pass SIN clear y ata los UBO.
    /// `useFinalLook` = final.frag (HDR/bloom/SSAO/IBL/sombras) frente a preview.frag.
    void begin(RHI::Context* ctx, const Frame& f, bool useFinalLook);
    /// Los objetos de la cola + las piezas de construccion instanciadas. Deja atado `pso()`.
    void drawObjects(RHI::Context* ctx, const Frame& f, const std::vector<Core::Scene::RenderCommand>& queue, DrawStats& st);

    RHI::PipelineHandle pso() const { return m_scenePSO; }        ///< para restaurarlo tras otro pase
    RHI::BufferHandle   perObjectUBO();                           ///< binding 1 (lo crea si falta)
    size_t hostBytes() const { return m_instancing ? m_instancing->hostBytes() : 0; }

private:
    RHI::PipelineHandle m_scenePSO{};
    /// Los CUERPOS DEL CIELO (Sol, Luna): mismo shader, pero su luz se SUMA a la del aire que hay
    /// delante (el cielo ya pintado es esa luz dispersada). Ver `drawObjects`.
    RHI::PipelineHandle m_skyBodyPSO{};
    RHI::PipelineHandle m_glassPSO{};   ///< (29-11) CRISTAL: mezcla alfa, sin escribir profundidad, a dos caras
    bool                m_scenePSOFinalLook = false;
    RHI::BufferHandle   m_perObjectUBO{};
    /// UNO POR OBJETO DIBUJADO EN EL FRAME (crece, no se encoge). Ver `objectUBO`.
    std::vector<RHI::BufferHandle> m_objectUBOs;
    RHI::BufferHandle   objectUBO(size_t i);
    /// Piezas de construccion: mismo Vertex + stream de instancia; un draw por (malla, material).
    RHI::PipelineHandle m_constInstPSO{};
    RHI::BufferHandle   m_constParamsUBO{};   // PropParams de la obra (binding 6, prop_inst.frag)
    std::unique_ptr<GPUInstancing> m_instancing;
};

} // namespace Haruka::Renderer
