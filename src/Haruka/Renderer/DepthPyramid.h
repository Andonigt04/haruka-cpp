#pragma once
/**
 * @file DepthPyramid.h
 * @brief LO QUE TAPA LA ESCENA, para el recorte por oclusión (Hi-Z) de `World/ViewCull.h`.
 *
 * Andoni, 2026-11-15: "haz el culling" — la oclusión tenía que entrar en el MISMO sistema de recorte (`ViewCull`), no
 * ser un recorte aparte. Tras dibujar la escena se copia su profundidad (`blitDepth`, como las nubes) y un compute
 * genérico (`depth_pyramid.comp`) hace la pirámide de DISTANCIAS: por casilla, lo más lejano que se dibujó. Un nivel
 * grueso (≤ `kCpuMaxW` de ancho) baja a la CPU sin parar el frame (anillo de `kRing` buffers de lectura con fence) y se
 * publica como `World::OcclusionMap`, con la vista de su frame: lo consultan todos por `ViewCull::sphereOccluded`.
 *
 * Retraso: el mapa es de uno o dos frames antes. La consulta es conservadora (margen, y lo que se sale del mapa no se
 * recorta). Lo nuevo que aparece detrás de algo que se aparta se ve un frame tarde como mucho.
 */
#include <array>
#include <cstdint>
#include <glm/glm.hpp>

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/World/ViewCull.h"

namespace Haruka::Renderer {

class DepthPyramid {
public:
    static constexpr int kBaseDiv = 8;      ///< la base: una casilla por 8×8 píxeles de la escena
    static constexpr int kCpuMaxW = 128;    ///< el nivel que baja a la CPU: el primero que quepa en este ancho
    static constexpr int kMaxLevels = 8;
    static constexpr int kRing = 3;

    ~DepthPyramid() { shutdown(); }
    bool init(RHI::Device* dev);
    void shutdown();
    /// Tras dibujar la escena (fuera de un render pass): copia su profundidad (`scenePass`, `w`×`h`) y graba la pirámide
    /// y la bajada del nivel de la CPU. `view` y `viewProjRot` (proyección·vista, solo giro) son los de ESE frame;
    /// `nearM` su plano cercano (reversed-Z infinito: distancia = near / z).
    void build(RHI::Context* ctx, RHI::RenderPassHandle scenePass, int w, int h, const World::ViewCull& view,
               const glm::mat4& viewProjRot, double nearM);
    /// Recoge la bajada que haya terminado (sin esperar) y devuelve el mapa más reciente (o null si aún no hay).
    const World::OcclusionMap* latest(RHI::Context* ctx);
    /// La pirámide entera en la GPU (para los que recorten allí): buffer de floats, niveles uno detrás de otro.
    RHI::BufferHandle gpuBuffer() const { return m_pyr; }
    /// What `gpuBuffer` holds NOW (for a GPU cull at the start of the next frame): the view it was built with and its
    /// levels (only those built: up to the CPU's). `levels == 0` = nothing yet.
    struct GpuView {
        glm::dvec3 camPos{ 0.0 }, viewDir{ 0.0, 0.0, -1.0 }, right{ 1.0, 0.0, 0.0 }, up{ 0.0, 1.0, 0.0 };
        double tanH = 1.0, tanV = 1.0;
        int levels = 0;
        std::array<int, kMaxLevels> w{}, h{}, off{};
    };
    const GpuView& gpuView() const { return m_gpuView; }
    bool ready() const { return m_map.valid(); }

private:
    struct Slot {
        RHI::OwnedBuffer buf{};
        RHI::FenceHandle fence{};
        bool pending = false;
        World::OcclusionMap view;   ///< la vista con la que se hizo (los datos llegan al saltar la fence)
    };
    bool resize(int w, int h);

    RHI::Device* m_dev = nullptr;
    RHI::OwnedPipeline m_pipe{};
    RHI::OwnedRenderPass m_depthRT{};
    RHI::Format m_depthFmt = RHI::Format::D32F;
    RHI::OwnedBuffer m_pyr{};
    std::array<RHI::OwnedBuffer, kMaxLevels> m_ubo{};
    std::array<Slot, kRing> m_slots{};
    int m_next = 0;
    int m_srcW = 0, m_srcH = 0, m_levels = 0, m_cpuLevel = 0;
    std::array<int, kMaxLevels> m_lw{}, m_lh{}, m_off{};
    World::OcclusionMap m_map;
    GpuView m_gpuView;
};

} // namespace Haruka::Renderer
