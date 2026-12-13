/**
 * @file MeshRendererComponent.h
 * @brief CPU-side mesh cache + GPU-resident `SimpleMesh` for draw calls.
 */
#pragma once

#include <glm/glm.hpp>
#include <vector>
#include <memory>
#include <string>
#include "Haruka/Renderer/SimpleMesh.h"

namespace Haruka { namespace RHI { class Context; } }
namespace Haruka { namespace Renderer { class Shader; } }

namespace Haruka::Core::Components {

/**
 * @brief Simple mesh renderer with source-data cache.
 *
 * Keeps a CPU copy of vertices/normals/indices for editing,
 * plus a resident `SimpleMesh` resource for drawing.
 */
class MeshRendererComponent {
public:
    MeshRendererComponent();
    ~MeshRendererComponent();

    /** @brief Replaces the current mesh and updates CPU/resident caches. */
    void setMesh(const std::vector<glm::vec3>& vertices, const std::vector<glm::vec3>& normals, const std::vector<glm::vec3>& colors, const std::vector<unsigned int>& indices);
    /// Ídem from a mesh whose CPU half was built on a worker (`Mesh::buildSimple`): here only its buffers are made.
    void setMesh(Renderer::Mesh::SimpleCpu&& cpu);

    /** @brief Releases the resident mesh from renderer/GPU memory. */
    void releaseMesh();
    /** @brief Returns true when a resident mesh is available. */
    bool isResident() const { return mesh != nullptr; }
    /// (28-11) Lo más lejos que llega la malla desde su origen (m, en su escala 1): la esfera que la contiene, para el recorte por vista.
    float boundsRadius() const { return cachedBoundsRadius; }
    
    /** @brief Issues a draw call when a resident mesh exists. */
    void render(Renderer::Shader& shader) const;
    /** @brief Ruta PSO/Context (el pipeline lo bindea el llamador). Ver Mesh::drawRHI. */
    void renderRHI(Haruka::RHI::Context& ctx) const;
    /** @brief Inspector ImGui de rutas auxiliares. */
    void renderInspector();
    
    /** @brief Returns shared resident mesh pointer. */
    std::shared_ptr<Renderer::Mesh> getMesh() const { return mesh; }
    /** @brief Cached vertex count of the last assigned mesh. */
    int getVertexCount() const { return cachedVertexCount; }
    /** @brief Cached triangle count of the last assigned mesh. */
    int getTriangleCount() const { return cachedTriangleCount; }
    /** @brief Resident vertex count, if mesh exists. */
    int getResidentVertexCount() const { return mesh ? mesh->getVertexCount() : 0; }
    /** @brief Resident triangle count, if mesh exists. */
    int getResidentTriangleCount() const { return mesh ? mesh->getTriangleCount() : 0; }
    /** @brief CPU source data for editing workflows. */
    const std::vector<glm::vec3>& getSourceVertices() const { return sourceVertices; }
    /** @brief CPU source normals. */
    const std::vector<glm::vec3>& getSourceNormals() const { return sourceNormals; }
    /** @brief CPU source colors. */
    const std::vector<glm::vec3>& getSourceColors() const { return sourceColors; }
    /** @brief CPU source indices. */
    const std::vector<unsigned int>& getSourceIndices() const { return sourceIndices; }
    
private:
    std::shared_ptr<Renderer::Mesh> mesh;
    std::string meshPath;
    std::string materialPath;
    int cachedVertexCount = 0;
    float cachedBoundsRadius = 0.0f;   ///< `boundsRadius`
    int cachedTriangleCount = 0;
    std::vector<glm::vec3> sourceVertices;
    std::vector<glm::vec3> sourceNormals;
    std::vector<glm::vec3> sourceColors;
    std::vector<unsigned int> sourceIndices;
};

} // namespace Haruka::Core::Components
   // back-compat alias (migration)