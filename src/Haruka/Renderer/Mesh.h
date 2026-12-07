#pragma once

#include <vector>
#include <string>
#include <glm/glm.hpp>
#include "Haruka/RHI/RHITypes.h"

namespace Haruka { namespace RHI { class Context; } }

namespace Haruka { namespace Renderer {

#pragma pack(push, 1)
struct Vertex {
    glm::vec3 Position;
    glm::vec3 Normal;
    glm::vec2 TexCoords;
    glm::vec3 Tangent;
    glm::vec3 Bitangent;
};
#pragma pack(pop)

struct MeshTexture {
    unsigned int id;
    Haruka::RHI::TextureHandle rhiHandle;
    std::string type;
    std::string path;
};

class Mesh {
public:
    std::vector<Vertex>       vertex;
    std::vector<unsigned int> index;
    std::vector<MeshTexture>  textures;

    Mesh(std::vector<Vertex> vertex, std::vector<unsigned int> idx, std::vector<MeshTexture> textures);
    Mesh(const std::vector<glm::vec3>& vertices,
         const std::vector<glm::vec3>& normals,
         const std::vector<unsigned int>& indices);
    ~Mesh();

    Mesh(const Mesh&)            = delete;
    Mesh& operator=(const Mesh&) = delete;
    Mesh(Mesh&& o) noexcept;
    Mesh& operator=(Mesh&& o) noexcept;

    void drawRHI(Haruka::RHI::Context& ctx) const;
    size_t getIndexCount() const { return index.size(); }
    int getVertexCount() const { return static_cast<int>(vertex.size()); }
    int getTriangleCount() const { return static_cast<int>(index.size() / 3); }
    /// La textura de color de la malla (`texture_diffuse`: la del material o el 1×1 de su color), o inválida.
    Haruka::RHI::TextureHandle albedoTexture() const {
        for (const MeshTexture& t : textures) if (t.type == "texture_diffuse") return t.rhiHandle;
        return {};
    }

    Haruka::RHI::BufferHandle vertexBuffer() const { return m_vbo; }
    Haruka::RHI::BufferHandle indexBuffer()  const { return m_ebo; }

private:
    Haruka::RHI::BufferHandle m_vbo, m_ebo;
    bool isSimpleGeometry = false;

    void setupMesh();
    void setupSimpleMesh(const std::vector<glm::vec3>& vertices,
                         const std::vector<glm::vec3>& normals,
                         const std::vector<unsigned int>& indices);
};

}} // namespace Haruka::Renderer

