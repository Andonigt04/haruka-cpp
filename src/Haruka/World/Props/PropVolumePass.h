#pragma once
/**
 * @file PropVolumePass.h
 * @brief DIBUJA PROPS DE LEJOS COMO SU VOLUMEN PREFILTRADO (`PropVolume.h`): los volúmenes de todos los prototipos en un
 *        buffer y UN dibujo con todas las instancias, de lejos a cerca. No sabe qué prop es ni de dónde sale la instancia.
 *
 * ⚠️ VA DESPUÉS DEL TERRENO Y EL AGUA: el borde sale con su cobertura en alfa y se mezcla con lo que ya haya detrás.
 */
#include "Haruka/RHI/RHIOwned.h"
#include <cstdint>
#include <future>
#include <string>
#include <unordered_map>
#include <vector>

#include "Haruka/Renderer/GPUInstancing.h"
#include "Haruka/World/Props/PropGpu.h"
#include "Haruka/World/Props/PropVolume.h"

namespace Haruka::World::Props {

class PropVolumePass {
public:
    /// Vóxeles en el lado más largo del nivel fino. Con vóxel = medio píxel, el volumen vale hasta `kVoxels/2` píxeles.
    static constexpr int kVoxels = 32;
    static constexpr float kMaxPx = 0.5f * (float)kVoxels;

    ~PropVolumePass() { shutdown(); }
    void shutdown();

    /** @brief Da de alta un prop (una vez por nombre): su volumen se hornea en un worker. Hasta que esté, `sizeM` da 0. */
    void add(const std::string& name, Tools::ProcGraph::TreeMeshData mesh, const PropMeanMaterial& mat);
    bool has(const std::string& name) const { return m_index.count(name) != 0; }
    /** @brief Recoge lo horneado y sube el buffer si cambió. Una vez por frame, antes de `sizeM`. `wait` = esperar (tests). */
    void update(bool wait = false);
    /// Índice del prop en el buffer (-1 = no está dado de alta) y su lado más largo a escala 1 (0 = aún sin volumen).
    int   index(const std::string& name) const { auto it = m_index.find(name); return it == m_index.end() ? -1 : it->second; }
    float sizeM(int i) const { return i >= 0 && i < (int)m_items.size() && m_items[(size_t)i].uploaded ? m_items[(size_t)i].sizeM : 0.0f; }
    size_t gpuBytes() const { return m_bytes; }

    /// La máscara de una instancia para este pase: bits 0-15 = qué prop, los altos (nivel del scatter) como estaban.
    static float tag(float breakMask, int index) { return (float)(((uint32_t)breakMask & ~0xFFFFu) | ((uint32_t)index & 0xFFFFu)); }

    /** @brief Dibuja las instancias YA ORDENADAS de lejos a cerca (`breakMask` = `tag`). `params.flags.x` = focal en px. */
    void draw(RHI::Context* ctx, Renderer::GPUInstancing& inst, RHI::BufferHandle perFrameUBO, const PropParams& params,
              const std::vector<Renderer::InstanceDataFloat>& data);

private:
    struct Item {
        PropMeanMaterial mat; PropVolume volume; std::future<PropVolume> baking; float sizeM = 0.0f; bool uploaded = false;
    };
    std::vector<Item> m_items;
    std::unordered_map<std::string, int> m_index;
    RHI::OwnedPipeline m_pso{};
    RHI::OwnedBuffer   m_vbo{}, m_ebo{}, m_ubo{}, m_volumes{};
    size_t m_bytes = 0;
};

} // namespace Haruka::World::Props
