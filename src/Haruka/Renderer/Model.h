#pragma once
#include <functional>

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <map>
#include <memory>
#include <vector>
#include <string>

#include "Haruka/RHI/RHIOwned.h"
#include "Mesh.h"
#include "Haruka/Game/Construction/PieceBake.h"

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
    struct Part { std::vector<Vertex> v; std::vector<unsigned int> idx; std::vector<Tex> tex; MeshClusterSet clusters; };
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
    /// A model to upload IN STEPS (13-12): nothing is uploaded yet; `uploadStep` goes on until it says done. A building's
    /// finest level (a million triangles, ~100 ms) uploaded in one frame was the hitches when playing in the capital.
    static std::unique_ptr<Model> deferred(ModelCpu&& cpu);
    /// Uploads for about `budgetMs` (at least one slice: it always advances). True once all of it is on the GPU; the
    /// model is not drawn before (its caller publishes it then). Render thread.
    bool uploadStep(double budgetMs);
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
    std::vector<RHI::OwnedTexture> textures_loaded;   ///< every texture this model created (destroyed with it)

    glm::vec3 m_min{0.0f}, m_max{0.0f};
    bool      m_hasBounds = false;

    void upload(ModelCpu&& cpu);
    Model() = default;
    std::unique_ptr<ModelCpu> m_cpu;                               ///< what is still to upload (deferred)
    std::map<std::string, ModelCpu::Image>::iterator m_nextImage;
    std::map<std::string, MeshTexture> m_made;
    size_t m_nextPart = 0;
    double m_uploadMs = 0.0;
    static std::unique_ptr<ModelCpu> loadCpuParts(const std::string& path);   ///< `loadCpu` before the clusters
};

// ── PROCEDURAL MODELS ──────────────────────────────────────────────────────────────────────────────────────────────
// A model path no file holds: its CPU half is made by a BUILDER, on the worker that loads it like any `.glb`
// (`Model::loadCpu`). So what is generated at run time (a road laid stone by stone) has levels of detail like a
// building: an object lists the paths in `lod.assets`, the engine picks the level by its size on screen and builds the
// fine one only when it is wanted. Thread-safe.
using ModelBuilder = std::function<std::unique_ptr<ModelCpu>()>;
void registerProceduralModel(const std::string& path, ModelBuilder builder);
void unregisterProceduralModel(const std::string& path);
bool isProceduralModel(const std::string& path);

/// The look of one material of a model made of PIECES (`modelCpuFromPieces`): its colour, metres per texture repeat, and
/// how much each stone's tone varies (0 = flat colour; the texture is a stone-sized grain over the colour).
struct PieceLook { glm::vec3 color{ 0.8f }; float tile = 2.0f; float grain = 0.0f; uint32_t seed = 1; };
/// A model from pieces (`Game/Construction/PieceBake.h`, `tag` = index into `looks`): baked without the faces nobody
/// sees, one part per material. `up`: the model's up (glTF: +Y). Any thread.
std::unique_ptr<ModelCpu> modelCpuFromPieces(const std::vector<Haruka::Game::Construction::BakePiece>& pieces,
                                             const std::vector<PieceLook>& looks, const glm::dvec3& up, const std::string& path);

}} // namespace Haruka::Renderer

