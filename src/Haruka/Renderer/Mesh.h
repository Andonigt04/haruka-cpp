#pragma once

#include <vector>
#include <string>
#include <glm/glm.hpp>
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/Renderer/MeshClusters.h"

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
    /// The mesh in clusters (`MeshClusters.h`): `index` is already in cluster order. Empty = drawn whole.
    MeshClusterSet            clusters;

    Mesh(std::vector<Vertex> vertex, std::vector<unsigned int> idx, std::vector<MeshTexture> textures,
         MeshClusterSet clusters = {});
    /// Ídem, with its buffers made EMPTY: the data goes up in slices by `uploadSome` (13-12: the finest level of a big
    /// building is a million triangles, ~100 ms in one go; uploaded across frames within the frame's budget).
    struct DeferUpload {};
    Mesh(std::vector<Vertex> vertex, std::vector<unsigned int> idx, std::vector<MeshTexture> textures,
         MeshClusterSet clusters, DeferUpload);
    Mesh(const std::vector<glm::vec3>& vertices,
         const std::vector<glm::vec3>& normals,
         const std::vector<unsigned int>& indices);
    /// The CPU half of a plain mesh (positions + normals): its full vertices, its clusters and its radius. Built on ANY
    /// thread (13-12: building it on the render thread — clusters included — was the hitches of a road coming near);
    /// `Mesh(SimpleCpu&&)` only creates the buffers.
    struct SimpleCpu { std::vector<Vertex> vertex; std::vector<unsigned int> index; MeshClusterSet clusters; float radius = 0.0f; };
    static SimpleCpu buildSimple(const std::vector<glm::vec3>& vertices, const std::vector<glm::vec3>& normals,
                                 std::vector<unsigned int> indices);
    explicit Mesh(SimpleCpu&& cpu);
    ~Mesh();

    Mesh(const Mesh&)            = delete;
    Mesh& operator=(const Mesh&) = delete;
    Mesh(Mesh&& o) noexcept;
    Mesh& operator=(Mesh&& o) noexcept;

    void drawRHI(Haruka::RHI::Context& ctx) const;
    /// Uploads up to `maxBytes` more of a deferred mesh (vertices first, then indices). True once all of it is up.
    bool uploadSome(size_t maxBytes);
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
    /// The clusters on the GPU (`ClusterCull`): per cluster 8 words = centre xyz, radius, firstIndex, indexCount, 0, 0.
    Haruka::RHI::BufferHandle clusterBuffer() const { return m_clusters; }

private:
    Haruka::RHI::OwnedBuffer m_vbo, m_ebo, m_clusters;
    bool isSimpleGeometry = false;
    size_t m_vUp = 0, m_iUp = 0;   ///< bytes of `vertex` / `index` already uploaded (deferred meshes)
    void createBuffers(bool withData);

    void setupMesh();
    void setupSimpleMesh(const std::vector<glm::vec3>& vertices,
                         const std::vector<glm::vec3>& normals,
                         const std::vector<unsigned int>& indices);
};

}} // namespace Haruka::Renderer

