#include "MeshRendererComponent.h"
#include <algorithm>
#include <cstdio>
#include "Haruka/Renderer/Shader.h"
#include "Haruka/Renderer/SimpleMesh.h"
#include "Haruka/RHI/RHIDevice.h"
#include "imgui.h"

namespace Haruka::Core::Components {

MeshRendererComponent::MeshRendererComponent()
    : mesh(nullptr), meshPath(""), materialPath("") {}

MeshRendererComponent::~MeshRendererComponent() = default;

// Actualiza tanto recurso residente como copia fuente en CPU.
void MeshRendererComponent::setMesh(const std::vector<glm::vec3>& vertices,
                                    const std::vector<glm::vec3>& normals,
                                    const std::vector<glm::vec3>& colors,
                                    const std::vector<unsigned int>& indices) {
    mesh = std::make_shared<Renderer::Mesh>(vertices, normals, indices);
    sourceVertices = vertices;
    sourceNormals = normals;
    sourceColors = colors;
    sourceIndices = indices;
    cachedVertexCount = static_cast<int>(vertices.size());
    cachedTriangleCount = static_cast<int>(indices.size() / 3);
    cachedBoundsRadius = 0.0f;
    for (const auto& v : vertices) cachedBoundsRadius = std::max(cachedBoundsRadius, glm::length(v));
}

void MeshRendererComponent::setMesh(Renderer::Mesh::SimpleCpu&& cpu) {
    cachedVertexCount = static_cast<int>(cpu.vertex.size());
    cachedTriangleCount = static_cast<int>(cpu.index.size() / 3);
    cachedBoundsRadius = cpu.radius;
    sourceVertices.clear(); sourceNormals.clear(); sourceColors.clear(); sourceIndices.clear();
    mesh = std::make_shared<Renderer::Mesh>(std::move(cpu));
}

// Libera sólo el recurso de malla residente.
void MeshRendererComponent::releaseMesh() {
    mesh.reset();
}

// Dibuja únicamente cuando existe malla válida.
void MeshRendererComponent::render(Renderer::Shader& shader) const {
    if (mesh) {
        if (Haruka::RHI::Device* dev = Haruka::RHI::device())
            mesh->drawRHI(*dev->beginFrame());
    }
}

void MeshRendererComponent::renderRHI(Haruka::RHI::Context& ctx) const {
    if (mesh) mesh->drawRHI(ctx);
}

// Herramientas editor-only para inspección/edición de rutas asociadas.
void MeshRendererComponent::renderInspector() {
    ImGui::Text("Mesh Renderer");
    char meshBuffer[128] = {};
    std::snprintf(meshBuffer, sizeof(meshBuffer), "%s", meshPath.c_str());   // strcpy desbordaba con rutas de >=128
    if (ImGui::InputText("Mesh##path", meshBuffer, 128)) {
        meshPath = meshBuffer;
    }
    
    char matBuffer[128] = {};
    std::snprintf(matBuffer, sizeof(matBuffer), "%s", materialPath.c_str());   // strcpy desbordaba con rutas de >=128
    if (ImGui::InputText("Material##path", matBuffer, 128)) {
        materialPath = matBuffer;
    }
}
} // namespace Haruka::Core::Components
