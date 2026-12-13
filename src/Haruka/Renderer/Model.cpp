#include "Model.h"

#include <iostream>
#include <cmath>
#include <cstdio>
#include "stb_image.h"
#include "Haruka/Tools/ErrorReporter.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/Renderer/GPUInstancing.h"
#include "Haruka/Game/Construction/PieceFile.h"
#include "Haruka/Core/Logger.h"
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <chrono>

namespace Haruka { namespace Renderer {

Model::~Model() {
    RHI::Device* dev = RHI::device();
    if (!dev) return;
    for (auto& t : textures_loaded) {
        if (RHI::valid(t.rhiHandle))
            dev->destroy(t.rhiHandle);
    }
}

static glm::mat4 aiToGlm(const aiMatrix4x4& m) {
    return glm::mat4(
        m.a1, m.b1, m.c1, m.d1,
        m.a2, m.b2, m.c2, m.d2,
        m.a3, m.b3, m.c3, m.d3,
        m.a4, m.b4, m.c4, m.d4);
}

void Model::drawRHI(Haruka::RHI::Context& ctx) {
    for (auto& m : meshes) m.drawRHI(ctx);
}

void Model::drawInstancedRHI(Haruka::RHI::Context& ctx, Haruka::Renderer::GPUInstancing& inst,
                             uint32_t instanceBinding) {
    for (const auto& m : meshes) {
        if (m.getIndexCount() == 0) continue;
        if (!Haruka::RHI::valid(m.vertexBuffer()) || !Haruka::RHI::valid(m.indexBuffer())) continue;
        ctx.bindVertexBuffer(m.vertexBuffer(), 0);
        ctx.bindIndexBuffer(m.indexBuffer());
        inst.render(&ctx, (uint32_t)m.getIndexCount(), instanceBinding);
    }
}

void Model::drawInstancedRHI(Haruka::RHI::Context& ctx, Haruka::Renderer::GPUInstancing& inst,
                             uint32_t instanceBinding, const std::function<void(const Mesh&)>& perMesh) {
    for (const auto& m : meshes) {
        if (m.getIndexCount() == 0) continue;
        if (!Haruka::RHI::valid(m.vertexBuffer()) || !Haruka::RHI::valid(m.indexBuffer())) continue;
        if (perMesh) perMesh(m);
        ctx.bindVertexBuffer(m.vertexBuffer(), 0);
        ctx.bindIndexBuffer(m.indexBuffer());
        inst.render(&ctx, (uint32_t)m.getIndexCount(), instanceBinding);
    }
}

Model::Model(const std::string& path) {
    std::unique_ptr<ModelCpu> cpu = loadCpu(path);
    upload(std::move(*cpu));
}

Model::Model(ModelCpu&& cpu) { upload(std::move(cpu)); }

namespace {

// One image decoded to pixels (no GPU): embedded in the file (`*N`) or next to it (then `assets/textures/`).
// Embedded compressed images are flipped vertically as before; stb's flip flag is per thread here.
bool decodeImage(const std::string& name, const std::string& directory, const aiScene* scene, ModelCpu::Image& out,
                 std::string& error) {
    int w = 0, h = 0, n = 0;
    unsigned char* data = nullptr;
    if (!name.empty() && name[0] == '*') {
        const int index = std::atoi(name.c_str() + 1);
        if (!scene || index < 0 || (unsigned)index >= scene->mNumTextures) { error = "Texture index out of range: " + name; return false; }
        const aiTexture* tex = scene->mTextures[index];
        if (tex->mHeight == 0) {
            stbi_set_flip_vertically_on_load_thread(1);
            data = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(tex->pcData), (int)tex->mWidth, &w, &h, &n, 0);
            stbi_set_flip_vertically_on_load_thread(0);
        } else {
            const unsigned char* raw = reinterpret_cast<const unsigned char*>(tex->pcData);
            out.w = (int)tex->mWidth; out.h = (int)tex->mHeight; out.comp = 4;
            out.px.assign(raw, raw + (size_t)out.w * out.h * 4);
            return true;
        }
    } else {
        stbi_set_flip_vertically_on_load_thread(0);
        data = stbi_load((directory + "/" + name).c_str(), &w, &h, &n, 0);
        if (!data) data = stbi_load(("assets/textures/" + name).c_str(), &w, &h, &n, 0);
    }
    if (!data) { error = "Failed to load texture: " + name; return false; }
    out.w = w; out.h = h; out.comp = n;
    out.px.assign(data, data + (size_t)w * h * n);
    stbi_image_free(data);
    return true;
}

// The textures of one material, as keys into `cpu.images` (decoding each image once): the first texture type of each
// kind that loads, like before; no colour texture → a 1×1 of the material's colour (glTF `baseColorFactor`).
std::vector<ModelCpu::Tex> materialTextures(aiMaterial* material, const aiScene* scene, const std::string& directory, ModelCpu& cpu) {
    std::vector<ModelCpu::Tex> out;
    auto tryLoad = [&](const std::vector<aiTextureType>& types, const char* uniformName) {
        for (aiTextureType type : types) {
            bool any = false;
            for (unsigned i = 0; i < material->GetTextureCount(type); ++i) {
                aiString str;
                material->GetTexture(type, i, &str);
                const std::string key = str.C_Str();
                auto it = cpu.images.find(key);
                if (it == cpu.images.end()) {
                    ModelCpu::Image img;
                    std::string err;
                    if (!decodeImage(key, directory, scene, img, err)) { cpu.errors.push_back(err); continue; }
                    it = cpu.images.emplace(key, std::move(img)).first;
                }
                out.push_back({ uniformName, key });
                any = true;
            }
            if (any) return true;
        }
        return false;
    };
    if (!tryLoad({ aiTextureType_BASE_COLOR, aiTextureType_DIFFUSE }, "texture_diffuse")) {
        // ⚠️ SIN TEXTURA, EL COLOR DEL MATERIAL (glTF `baseColorFactor`). Se perdía: la malla salía con
        // el gris del objeto. Una textura 1×1 de ese color hace que quien ata la albedo de la malla
        // (el pase instanciado por malla) la vea sin un camino aparte. Blanco = como si no hubiera.
        aiColor4D c(1.0f, 1.0f, 1.0f, 1.0f);
        if (material->Get(AI_MATKEY_BASE_COLOR, c) != AI_SUCCESS)
            material->Get(AI_MATKEY_COLOR_DIFFUSE, c);
        const glm::vec3 col = glm::clamp(glm::vec3(c.r, c.g, c.b), glm::vec3(0.0f), glm::vec3(1.0f));
        if (glm::any(glm::lessThan(col, glm::vec3(0.999f)))) {
            const uint8_t px[4] = { (uint8_t)std::lround(col.r * 255.0f), (uint8_t)std::lround(col.g * 255.0f),
                                    (uint8_t)std::lround(col.b * 255.0f), 255 };
            char key[32];
            std::snprintf(key, sizeof(key), "color:%02x%02x%02x", px[0], px[1], px[2]);
            if (!cpu.images.count(key)) {
                ModelCpu::Image img;
                img.w = img.h = 1; img.comp = 4; img.nearest = true; img.mips = false;
                img.px.assign(px, px + 4);
                cpu.images.emplace(key, std::move(img));
            }
            out.push_back({ "texture_diffuse", key });
        }
    }
    tryLoad({ aiTextureType_NORMALS, aiTextureType_HEIGHT }, "texture_normal");
    tryLoad({ aiTextureType_SPECULAR }, "texture_specular");
    tryLoad({ aiTextureType_UNKNOWN }, "texture_metallic_roughness");
    tryLoad({ aiTextureType_METALNESS }, "texture_metallic");
    tryLoad({ aiTextureType_DIFFUSE_ROUGHNESS, aiTextureType_SHININESS }, "texture_roughness");
    tryLoad({ aiTextureType_AMBIENT_OCCLUSION, aiTextureType_LIGHTMAP, aiTextureType_AMBIENT }, "texture_ao");
    tryLoad({ aiTextureType_EMISSIVE, aiTextureType_EMISSION_COLOR }, "texture_emissive");
    return out;
}

void addPart(ModelCpu& cpu, std::vector<Vertex>&& v, std::vector<unsigned int>&& idx, std::vector<ModelCpu::Tex>&& tex) {
    for (const Vertex& x : v) { cpu.min = glm::min(cpu.min, x.Position); cpu.max = glm::max(cpu.max, x.Position); cpu.hasBounds = true; }
    cpu.parts.push_back({ std::move(v), std::move(idx), std::move(tex) });
}

void processNode(aiNode* node, const aiScene* scene, const glm::mat4& parentTransform, const std::string& directory,
                 std::map<unsigned, std::vector<ModelCpu::Tex>>& matTex, ModelCpu& cpu) {
    const glm::mat4 nodeTransform = parentTransform * aiToGlm(node->mTransformation);
    const glm::mat3 normalMat = glm::transpose(glm::inverse(glm::mat3(nodeTransform)));
    for (unsigned n = 0; n < node->mNumMeshes; ++n) {
        const aiMesh* mesh = scene->mMeshes[node->mMeshes[n]];
        std::vector<Vertex> vertices(mesh->mNumVertices);
        for (unsigned i = 0; i < mesh->mNumVertices; ++i) {
            Vertex& vertex = vertices[i];
            vertex = Vertex{};
            vertex.Position = glm::vec3(nodeTransform * glm::vec4(mesh->mVertices[i].x, mesh->mVertices[i].y, mesh->mVertices[i].z, 1.0f));
            if (mesh->HasNormals())
                vertex.Normal = glm::normalize(normalMat * glm::vec3(mesh->mNormals[i].x, mesh->mNormals[i].y, mesh->mNormals[i].z));
            vertex.TexCoords = mesh->mTextureCoords[0] ? glm::vec2(mesh->mTextureCoords[0][i].x, mesh->mTextureCoords[0][i].y)
                                                       : glm::vec2(0.0f);
            if (mesh->mTangents) {
                vertex.Tangent   = glm::normalize(glm::mat3(nodeTransform) * glm::vec3(mesh->mTangents[i].x, mesh->mTangents[i].y, mesh->mTangents[i].z));
                vertex.Bitangent = glm::normalize(glm::mat3(nodeTransform) * glm::vec3(mesh->mBitangents[i].x, mesh->mBitangents[i].y, mesh->mBitangents[i].z));
            }
        }
        std::vector<unsigned int> indices;
        indices.reserve((size_t)mesh->mNumFaces * 3);
        for (unsigned i = 0; i < mesh->mNumFaces; ++i)
            for (unsigned j = 0; j < mesh->mFaces[i].mNumIndices; ++j) indices.push_back(mesh->mFaces[i].mIndices[j]);
        auto it = matTex.find(mesh->mMaterialIndex);
        if (it == matTex.end())
            it = matTex.emplace(mesh->mMaterialIndex, materialTextures(scene->mMaterials[mesh->mMaterialIndex], scene, directory, cpu)).first;
        std::vector<ModelCpu::Tex> tex = it->second;
        addPart(cpu, std::move(vertices), std::move(indices), std::move(tex));
    }
    for (unsigned i = 0; i < node->mNumChildren; ++i) processNode(node->mChildren[i], scene, nodeTransform, directory, matTex, cpu);
}

} // namespace

namespace {
std::mutex g_procMutex;
std::unordered_map<std::string, ModelBuilder> g_procBuilders;
} // namespace

void registerProceduralModel(const std::string& path, ModelBuilder builder) {
    std::lock_guard<std::mutex> lk(g_procMutex);
    g_procBuilders[path] = std::move(builder);
}
void unregisterProceduralModel(const std::string& path) {
    std::lock_guard<std::mutex> lk(g_procMutex);
    g_procBuilders.erase(path);
}
bool isProceduralModel(const std::string& path) {
    std::lock_guard<std::mutex> lk(g_procMutex);
    return g_procBuilders.count(path) != 0;
}

std::unique_ptr<ModelCpu> modelCpuFromPieces(const std::vector<Haruka::Game::Construction::BakePiece>& pieces,
                                             const std::vector<PieceLook>& looks, const glm::dvec3& up, const std::string& path) {
    namespace GC = Haruka::Game::Construction;
    auto cpu = std::make_unique<ModelCpu>();
    cpu->path = path;
    GC::PieceFile pf;
    for (size_t k = 0; k < looks.size(); ++k) pf.materials.push_back({ (int)k, looks[k].tile });
    pf.pieces = pieces;
    GC::PieceBakeStats st;
    for (GC::BakedPart& part : GC::bakePieceFile(pf, up, &st)) {
        if (part.gltfMaterial < 0 || (size_t)part.gltfMaterial >= looks.size()) continue;
        const PieceLook& L = looks[(size_t)part.gltfMaterial];
        // Its texture: the colour, and with `grain` a 64² tile of stone-sized patches of tone (one value per 8² texels:
        // with `tile` = 2 m, a 25 cm patch), so laid stones do not read as one painted block.
        char key[48];
        std::snprintf(key, sizeof(key), "piece:%02x%02x%02x:%03d:%u", (int)std::lround(L.color.r * 255.0f), (int)std::lround(L.color.g * 255.0f),
                      (int)std::lround(L.color.b * 255.0f), (int)std::lround(L.grain * 100.0f), L.seed);
        if (!cpu->images.count(key)) {
            ModelCpu::Image img;
            const int n = L.grain > 0.0f ? 64 : 1;
            img.w = img.h = n; img.comp = 4; img.nearest = n == 1; img.mips = n > 1;
            img.px.resize((size_t)n * n * 4);
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x) {
                    uint32_t hsh = (uint32_t)((x / 8) * 73856093u) ^ (uint32_t)((y / 8) * 19349663u) ^ (L.seed * 83492791u);
                    hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15;
                    const float v = 1.0f + L.grain * (((float)(hsh & 1023u) / 1023.0f) * 2.0f - 1.0f);
                    for (int c = 0; c < 3; ++c) img.px[((size_t)y * n + x) * 4 + c] = (uint8_t)std::lround(std::clamp(L.color[c] * v, 0.0f, 1.0f) * 255.0f);
                    img.px[((size_t)y * n + x) * 4 + 3] = 255;
                }
            cpu->images.emplace(key, std::move(img));
        }
        std::vector<Vertex> vs(part.positions.size());
        for (size_t i = 0; i < vs.size(); ++i) {
            Vertex& v = vs[i];
            v.Position = part.positions[i];
            v.Normal = part.normals[i];
            v.TexCoords = part.uv[i];
            v.Tangent = part.tangents[i];
            v.Bitangent = glm::cross(v.Normal, v.Tangent);
        }
        addPart(*cpu, std::move(vs), std::vector<unsigned int>(part.indices.begin(), part.indices.end()), { { "texture_diffuse", key } });
    }
    cpu->ok = true;
    return cpu;
}

// EVERY PART IN CLUSTERS (`MeshClusters.h`), on the loading worker: the index buffer is reordered so each cluster is a
// range of it, and the GPU cull (`ClusterCull`) can drop the parts of one object that are off screen or covered. Small
// parts stay whole. Any model, generic.
static void clusterParts(ModelCpu& cpu) {
    for (ModelCpu::Part& p : cpu.parts)
        if (!p.v.empty())
            p.clusters = buildMeshClusters(&p.v[0].Position.x, p.v.size(), sizeof(Vertex), p.idx);
}

std::unique_ptr<ModelCpu> Model::loadCpu(const std::string& path) {
    std::unique_ptr<ModelCpu> cpu = loadCpuParts(path);
    if (cpu) clusterParts(*cpu);
    return cpu;
}

std::unique_ptr<ModelCpu> Model::loadCpuParts(const std::string& path) {
    {   // a procedural model: its builder, here (on the loading worker), outside the lock
        ModelBuilder b;
        { std::lock_guard<std::mutex> lk(g_procMutex); if (auto it = g_procBuilders.find(path); it != g_procBuilders.end()) b = it->second; }
        if (b) {
            std::unique_ptr<ModelCpu> cpu = b();
            if (!cpu) { cpu = std::make_unique<ModelCpu>(); cpu->path = path; cpu->errors.push_back("procedural model built nothing"); }
            return cpu;
        }
    }
    auto cpu = std::make_unique<ModelCpu>();
    cpu->path = path;
    Assimp::Importer importer;
    const aiScene* scene = importer.ReadFile(path, aiProcess_Triangulate | aiProcess_GenSmoothNormals | aiProcess_CalcTangentSpace);
    if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode) {
        cpu->errors.push_back(std::string("Assimp error: ") + importer.GetErrorString());
        return cpu;
    }
    const std::string directory = path.substr(0, path.find_last_of('/'));
    std::map<unsigned, std::vector<ModelCpu::Tex>> matTex;   // a material's textures, decoded once
    processNode(scene->mRootNode, scene, glm::mat4(1.0f), directory, matTex, *cpu);

    // ── PIECES next to the model (`<path>.pieces`, Game/Construction/PieceFile.h) ─────────────────────────────
    // A build kept as its pieces (bricks, ashlar, mortar, plaster): baked here without the faces nobody can see,
    // one mesh per material of the model's own `.glb`. Planar UVs in metres ÷ the material's tile.
    namespace GC = Haruka::Game::Construction;
    const std::string piecesPath = path + ".pieces";
    if (std::filesystem::exists(piecesPath)) {
        GC::PieceFile pf;
        std::string err;
        if (!GC::readPieceFile(piecesPath, pf, err)) cpu->errors.push_back(piecesPath + ": " + err);
        else {
            GC::PieceBakeStats st;
            for (GC::BakedPart& part : GC::bakePieceFile(pf, glm::dvec3(0.0, 1.0, 0.0), &st)) {   // glTF: +Y up
                std::vector<Vertex> vs(part.positions.size());
                for (size_t i = 0; i < vs.size(); ++i) {
                    Vertex& v = vs[i];
                    v.Position = part.positions[i];
                    v.Normal = part.normals[i];
                    v.TexCoords = part.uv[i];
                    v.Tangent = part.tangents[i];
                    v.Bitangent = glm::cross(v.Normal, v.Tangent);
                }
                std::vector<ModelCpu::Tex> tex;
                if (part.gltfMaterial >= 0 && (unsigned)part.gltfMaterial < scene->mNumMaterials) {
                    auto it = matTex.find((unsigned)part.gltfMaterial);
                    if (it == matTex.end())
                        it = matTex.emplace((unsigned)part.gltfMaterial,
                                            materialTextures(scene->mMaterials[part.gltfMaterial], scene, directory, *cpu)).first;
                    tex = it->second;
                }
                addPart(*cpu, std::move(vs), std::vector<unsigned int>(part.indices.begin(), part.indices.end()), std::move(tex));
            }
            HARUKA_LOGI("Model", "%s: %d pieces, %d of %d faces seen, %d triangles, %.1f ms",
                        piecesPath.c_str(), st.pieces, st.facesVisible, st.facesTotal, st.triangles, st.ms);
        }
    }
    cpu->ok = true;
    return cpu;
}

std::unique_ptr<Model> Model::deferred(ModelCpu&& cpu) {
    std::unique_ptr<Model> m(new Model());
    for (const std::string& e : cpu.errors)
        HARUKA_RENDERER_ERROR(Tools::ErrorCode::MODEL_LOAD_FAILED, cpu.path + ": " + e);
    m->m_min = cpu.min; m->m_max = cpu.max; m->m_hasBounds = cpu.hasBounds;
    m->m_cpu = std::make_unique<ModelCpu>(std::move(cpu));
    m->m_nextImage = m->m_cpu->images.begin();
    m->meshes.reserve(m->m_cpu->parts.size());
    return m;
}

void Model::upload(ModelCpu&& cpu) {
    std::unique_ptr<Model> m = deferred(std::move(cpu));
    m->uploadStep(1e30);
    meshes = std::move(m->meshes);
    textures_loaded = std::move(m->textures_loaded);
    m_min = m->m_min; m_max = m->m_max; m_hasBounds = m->m_hasBounds;
}

bool Model::uploadStep(double budgetMs) {
    if (!m_cpu) return true;
    // A slice of a big mesh: ~1-2 ms of copy (staging + memcpy) on the machines measured.
    constexpr size_t kSliceBytes = 4u << 20;
    const auto t0 = std::chrono::steady_clock::now();
    auto spent = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    auto out = [&] { m_uploadMs += spent(); return false; };
    ModelCpu& cpu = *m_cpu;
    RHI::Device* dev = RHI::device();
    for (; m_nextImage != cpu.images.end(); ) {
        if (spent() >= budgetMs) return out();
        auto& [key, img] = *m_nextImage++;
        if (!dev || img.px.empty()) continue;
        RHI::TextureDesc td;
        td.width = (uint32_t)img.w; td.height = (uint32_t)img.h;
        td.format = (img.comp == 1) ? RHI::Format::R8 : (img.comp == 4) ? RHI::Format::RGBA8 : RHI::Format::RGB8;
        td.filter = img.nearest ? RHI::Filter::Nearest : RHI::Filter::Linear;
        td.wrap = RHI::Wrap::Repeat;
        td.mipmaps = img.mips;
        td.initialData = img.px.data();
        MeshTexture t;
        t.rhiHandle = dev->createTexture(td);
        // El handle RHI decide, no el id nativo: en Vulkan `nativeTexture` es SIEMPRE 0 y por un
        // `textureID != 0` toda textura de modelo (archivo o embebida en el .glb) se tiraba — las
        // mallas salían con el blanco de reserva (test ScenePassModelBatch, el damero).
        if (!RHI::valid(t.rhiHandle)) { HARUKA_RENDERER_ERROR(Tools::ErrorCode::TEXTURE_LOAD_FAILED, cpu.path + ": " + key); continue; }
        t.id = dev->nativeTexture(t.rhiHandle);
        t.path = key;
        m_made.emplace(key, t);
        textures_loaded.push_back(t);
        img.px = {};   // on the GPU now
    }
    while (m_nextPart < cpu.parts.size()) {
        if (meshes.size() == m_nextPart) {
            ModelCpu::Part& p = cpu.parts[m_nextPart];
            std::vector<MeshTexture> tex;
            for (const ModelCpu::Tex& k : p.tex) {
                auto it = m_made.find(k.key);
                if (it == m_made.end()) continue;
                MeshTexture t = it->second;
                t.type = k.type;
                tex.push_back(t);
            }
            meshes.push_back(Mesh(std::move(p.v), std::move(p.idx), std::move(tex), std::move(p.clusters), Mesh::DeferUpload{}));
        }
        bool done = false;
        while (!(done = meshes.back().uploadSome(kSliceBytes)))
            if (spent() >= budgetMs) return out();
        ++m_nextPart;
        if (m_nextPart < cpu.parts.size() && spent() >= budgetMs) return out();
    }
    m_uploadMs += spent();
    if (m_uploadMs > 2.0)
        HARUKA_LOGI("Model", "%s: uploaded %zu meshes, %zu textures in %.1f ms", cpu.path.c_str(), meshes.size(), textures_loaded.size(), m_uploadMs);
    m_made.clear();
    m_cpu.reset();
    return true;
}

unsigned int TextureFromFile(const char *path, const std::string &directory, const aiScene *scene,
                              Haruka::RHI::TextureHandle* outHandle) {
    std::string filename = std::string(path);
    unsigned int textureID = 0;

    int width, height, nrComponents;
    unsigned char *data = nullptr;
    bool needsFree = false;

    if (filename[0] == '*')
    {
        if (!scene) return 0;
        int index = std::stoi(filename.substr(1));

        if (index >= scene->mNumTextures) {
            HARUKA_RENDERER_ERROR(Tools::ErrorCode::TEXTURE_LOAD_FAILED,
                "Texture index out of range: " + std::to_string(index));
            return 0;
        }

        aiTexture* tex = scene->mTextures[index];

        if (tex->mHeight == 0)
        {
            stbi_set_flip_vertically_on_load(true);
            data = stbi_load_from_memory(reinterpret_cast<unsigned char*>(tex->pcData), tex->mWidth, &width, &height, &nrComponents, 0);
            stbi_set_flip_vertically_on_load(false);
            needsFree = true;
        }
        else
        {
            data = reinterpret_cast<unsigned char*>(tex->pcData);
            width = tex->mWidth;
            height = tex->mHeight;
            nrComponents = 4;
            needsFree = false;
        }
    }
    else
    {
        stbi_set_flip_vertically_on_load(false);

        std::string fullPath = directory + "/" + filename;
        data = stbi_load(fullPath.c_str(), &width, &height, &nrComponents, 0);
        needsFree = true;

        if (!data)
        {
            std::string fallbackPath = "assets/textures/" + filename;
            data = stbi_load(fallbackPath.c_str(), &width, &height, &nrComponents, 0);
        }
    }

    if (data) {
        RHI::Device* dev = RHI::device();
        RHI::TextureDesc td;
        td.width = width; td.height = height;
        td.format = (nrComponents == 1) ? RHI::Format::R8
                  : (nrComponents == 4) ? RHI::Format::RGBA8 : RHI::Format::RGB8;
        td.filter = RHI::Filter::Linear; td.wrap = RHI::Wrap::Repeat; td.mipmaps = true;
        td.initialData = data;
        RHI::TextureHandle handle = dev->createTexture(td);
        textureID = dev->nativeTexture(handle);
        if (outHandle) *outHandle = handle;
        if (needsFree) stbi_image_free(data);
        // El ÉXITO no se anuncia: cargar una textura es lo normal, y con `*0`/`*1` como nombre (las
        // embebidas del .glb) la línea ni siquiera decía cuál era. El FALLO sí se reporta, justo abajo.
        return textureID;
    }

    HARUKA_RENDERER_ERROR(Tools::ErrorCode::TEXTURE_LOAD_FAILED,
        std::string("Failed to load texture: ") + path);
    return 0;
}

}} // namespace Haruka::Renderer
