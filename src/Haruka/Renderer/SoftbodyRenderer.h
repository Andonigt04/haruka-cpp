/**
 * @file SoftbodyRenderer.h
 * @brief Renders XPBD softbodies by streaming particle positions into a dynamic
 *        VBO each frame (Fase B). Self-contained (own pipeline/VBO/shader), drawn from
 *        the game's onRenderWorld hook — decoupled like the water/terrain renderers.
 *
 * Positions are camera-relative (particle.origin - cameraPos + localPos), so the
 * vertex shader only needs view-rotation + projection, matching the planet/water
 * convention and staying float-safe at planetary distances.
 */
#pragma once

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/Physics/XPBD/Softbody.h"
#include "Haruka/Tools/MathTypes.h"

namespace Haruka { namespace Renderer { class Shader; } }

namespace Haruka::Renderer {

class SoftBodyRenderer {
public:
    SoftBodyRenderer() = default;
    ~SoftBodyRenderer();

    /** @brief Registra un cuerpo blando para dibujarlo. Devuelve un id para `remove`. */
    int  add(const Physics::XPBD::SoftBodyHandle& handle, Physics::XPBD::XPBDSolver* solver,
             const glm::vec3& color = glm::vec3(0.8f, 0.2f, 0.25f));
    /**
     * @brief Una MALLA DE AUTOR que se dibuja con las posiciones de la tela (la piel de una criatura
     * hecha en Blender). Los vértices de DIBUJO no son las partículas: Blender parte un vértice en cada
     * costura de UV y la física necesita uno solo por punto, así que cada vértice de dibujo dice de qué
     * partícula toma la posición (`vertexParticle`, índice GLOBAL del solver). La normal sale de la
     * tela de ese frame, sumada por partícula: una costura de UV no se ve como una arista.
     */
    struct MeshDraw {
        std::vector<int>       vertexParticle;   ///< vértice de dibujo → partícula
        std::vector<glm::vec2> uv;               ///< por vértice de dibujo (vacío = sin textura)
        std::vector<glm::vec3> color;            ///< por vértice de dibujo (vacío = blanco)
        std::vector<uint32_t>  indices;          ///< triángulos sobre los vértices de dibujo
        std::string            texture;          ///< PNG del color base (vacío = sólo color por vértice)
        std::string            normalMap;        ///< PNG del relieve, espacio tangente (vacío = sin relieve)
        std::string            roughnessMap;     ///< PNG de la rugosidad, canal R (vacío = 0,55)
        glm::vec3              tint{1.0f};
    };
    int  addMesh(const MeshDraw& md, Physics::XPBD::XPBDSolver* solver);
    /** @brief La misma malla, con las posiciones (mundo) de quien la mueve: una piel pegada a sus huesos.
     *  `points` debe vivir mientras se dibuje; `vertexParticle` indexa en él. */
    int  addMesh(const MeshDraw& md, const std::vector<glm::dvec3>* points);
    /** @brief Deja de dibujarlo y libera sus buffers (lo que dibuja una criatura muere con ella). */
    void remove(int id);

    void render(const Tools::WorldPos& cameraPos);

    void clear();

private:
    struct Entry {
        Physics::XPBD::SoftBodyHandle handle;
        Physics::XPBD::XPBDSolver*    solver = nullptr;
        glm::vec3            color{0.8f};
        Haruka::RHI::OwnedBuffer hVbo, hEbo;
        /// ⚠️ ONE COLOUR UBO PER ENTRY: in Vulkan the buffer is read when the frame EXECUTES, so a single
        /// rewritten UBO gives every entry the last colour. See docs/history/2026-10-19-vulkan-one-ubo-rewritten-per-draw.md
        Haruka::RHI::OwnedBuffer hParams;
        int id = 0;
        std::vector<float> cpuVerts;
        bool initialized = false;
        // ── modo MALLA (addMesh) ──
        bool                     mesh = false;
        MeshDraw                 md;
        Haruka::RHI::OwnedTexture tex, texNormal, texRough;   ///< las de `md` (las que falten: un blanco de 1x1)
        const std::vector<glm::dvec3>* points = nullptr;      ///< posiciones de fuera (addMesh con puntos)
    };
    std::vector<Entry> m_entries;
    Haruka::RHI::OwnedPipeline m_pso;
    Haruka::RHI::OwnedPipeline m_psoMesh;   ///< softbody_mesh.vert/frag: posición, normal, uv, color
    Haruka::RHI::OwnedTexture  m_white;     ///< 1x1 blanco: la malla sin textura (nunca un descriptor sin atar)
    Haruka::RHI::OwnedBuffer   m_paramsUBO; // (ya no se usa para dibujar: ver Entry::hParams)
    int m_nextId = 1;

    void ensurePSO();
    void ensureMeshPSO();
    void uploadEntry(Entry& e, const Tools::WorldPos& cameraPos);
    void uploadMesh(Entry& e, const Tools::WorldPos& cameraPos);
    bool drawable(const Entry& e) const { return e.initialized && (e.solver || e.points); }
};

} // namespace Haruka::Renderer

