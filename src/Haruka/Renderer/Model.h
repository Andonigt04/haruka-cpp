#pragma once
#include <functional>

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <map>
#include <memory>
#include <vector>
#include <string>

#include "Mesh.h"

namespace Haruka { namespace RHI { class Context; } }
namespace Haruka { namespace Renderer { class GPUInstancing; } }

namespace Haruka { namespace Renderer {

unsigned int TextureFromFile(const char *path, const std::string &directory, const aiScene *scene,
                             Haruka::RHI::TextureHandle* outHandle = nullptr);

/// Everything a model needs that does NOT touch the GPU: the meshes' vertices, their textures decoded to pixels, the
/// baked pieces. Built on ANY thread by `Model::loadCpu` (Assimp, the piece bake and the PNG decoding are the slow part:
/// a settlement building took 40-630 ms on the render thread); `Model(ModelCpu)` only uploads it.
struct ModelCpu {
    struct Image { std::vector<unsigned char> px; int w = 0, h = 0, comp = 0; bool nearest = false, mips = true; };
    struct Tex { std::string type, key; };              ///< sampler name (`texture_diffuse`…) and the key into `images`
    struct Part { std::vector<Vertex> v; std::vector<unsigned int> idx; std::vector<Tex> tex; };
    std::string path;
    std::vector<Part> parts;
    std::map<std::string, Image> images;                ///< by the material's texture path (`*0` = embedded) or `color:rrggbb`
    std::vector<std::string> errors;                    ///< reported when uploaded (on the thread that owns the reporter)
    glm::vec3 min{ 1e30f }, max{ -1e30f };
    bool hasBounds = false, ok = false;
};

class Model
{
public:
    Model(const std::string &path);
    explicit Model(ModelCpu&& cpu);                     ///< uploads what `loadCpu` built (render thread)
    ~Model();
    /// The CPU half of loading `path`: thread-safe, no GPU (see ModelCpu).
    static std::unique_ptr<ModelCpu> loadCpu(const std::string& path);

    void drawRHI(Haruka::RHI::Context& ctx);
    void drawInstancedRHI(Haruka::RHI::Context& ctx, Haruka::Renderer::GPUInstancing& inst,
                          uint32_t instanceBinding = 1);
    /// Ídem, llamando a `perMesh(malla)` antes de cada draw: para atar el MATERIAL DE CADA MALLA
    /// (`Mesh::albedoTexture`) cuando el grupo no trae uno propio.
    void drawInstancedRHI(Haruka::RHI::Context& ctx, Haruka::Renderer::GPUInstancing& inst,
                          uint32_t instanceBinding, const std::function<void(const Mesh&)>& perMesh);

    int getVertexCount() const {
        int total = 0;
        for (const auto& mesh : meshes) total += mesh.getVertexCount();
        return total;
    }
    int getTriangleCount() const {
        int total = 0;
        for (const auto& mesh : meshes) total += mesh.getTriangleCount();
        return total;
    }

    bool      hasBounds()  const { return m_hasBounds; }
    glm::vec3 boundsMin()  const { return m_min; }
    glm::vec3 boundsMax()  const { return m_max; }

    const std::vector<Mesh>& getMeshes() const { return meshes; }
private:
    std::vector<Mesh> meshes;
    std::vector<MeshTexture> textures_loaded;   ///< every texture this model created (destroyed with it)

    glm::vec3 m_min{0.0f}, m_max{0.0f};
    bool      m_hasBounds = false;

    void upload(ModelCpu&& cpu);
};

}} // namespace Haruka::Renderer

