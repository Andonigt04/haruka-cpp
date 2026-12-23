#include "Haruka/World/Props/PropModel.h"

#include "Haruka/Core/AssetPaths.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Core/Logger.h"

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <numeric>
#include <unordered_map>

namespace Haruka::World::Props {
namespace {

using Tools::ProcGraph::TreeMeshData;
using Tools::ProcGraph::TreePart;
using Tools::ProcGraph::TreePartKind;

float distToLine(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b) {
    const glm::vec3 ab = b - a;
    const float l2 = glm::dot(ab, ab), t = l2 > 0.0f ? glm::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
    return glm::length(a + ab * t - p);
}

glm::vec3 vec(const nlohmann::json& j) { return { j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>() }; }

void addNode(const aiNode* node, const aiScene* scene, const aiMatrix4x4& parent, TreeMeshData& out) {
    const aiMatrix4x4 m = parent * node->mTransformation;
    aiMatrix3x3 nm(m); nm.Inverse().Transpose();
    for (unsigned k = 0; k < node->mNumMeshes; ++k) {
        const aiMesh* mesh = scene->mMeshes[node->mMeshes[k]];
        const aiMaterial* mat = scene->mMaterials[mesh->mMaterialIndex];
        int twoSided = 0; mat->Get(AI_MATKEY_TWOSIDED, twoSided);
        // 0 = wood (it collides), 1 = foliage: what is seen from both sides is a sheet, and one walks through it.
        const unsigned char kind = twoSided ? 1 : 0;
        const unsigned base = (unsigned)out.positions.size();
        for (unsigned i = 0; i < mesh->mNumVertices; ++i) {
            const aiVector3D p = m * mesh->mVertices[i];
            aiVector3D n = mesh->HasNormals() ? nm * mesh->mNormals[i] : aiVector3D(0, 1, 0);
            n.NormalizeSafe();
            out.positions.push_back({ p.x, p.y, p.z });
            out.normals.push_back({ n.x, n.y, n.z });
            const aiColor4D c = mesh->HasVertexColors(0) ? mesh->mColors[0][i] : aiColor4D(1, 1, 1, 1);
            out.colors.push_back({ c.r, c.g, c.b });
            out.uvs.push_back(mesh->HasTextureCoords(0) ? glm::vec2(mesh->mTextureCoords[0][i].x, mesh->mTextureCoords[0][i].y) : glm::vec2(0.0f));
            out.materialId.push_back(kind);
        }
        for (unsigned f = 0; f < mesh->mNumFaces; ++f) {
            const aiFace& face = mesh->mFaces[f];
            if (face.mNumIndices != 3) continue;
            const unsigned a = base + face.mIndices[0], b = base + face.mIndices[1], c = base + face.mIndices[2];
            out.indices.insert(out.indices.end(), { a, b, c });
            // The passes cull back faces, so a sheet carries its other side. Same vertices, hence same light on both.
            if (twoSided) out.indices.insert(out.indices.end(), { a, c, b });
        }
    }
    for (unsigned i = 0; i < node->mNumChildren; ++i) addNode(node->mChildren[i], scene, m, out);
}

} // namespace

bool PropModel::readShape(const std::string& path) {
    std::ifstream in(path);
    if (!in) { HARUKA_LOGE("PropModel", "%s: no such file", path.c_str()); return false; }
    try {
        const nlohmann::json j = nlohmann::json::parse(in);
        height = j.at("height_m").get<float>();
        trunkR = j.at("trunk_radius_m").get<float>();
        youngPa = j.value("young_pa", youngPa);
        // THE TRUNK IS ONE PART (it falls whole): the cone from its first stretch to its last. The mesh follows the real curve.
        std::vector<glm::vec3> ta, tb; std::vector<float> tr;
        Branch own;
        std::vector<TreePart> limbs;
        for (const auto& p : j.at("parts")) {
            const glm::vec3 a = vec(p.at("a")), b = vec(p.at("b"));
            const float r = p.at("r").get<float>();
            if (p.at("part").get<std::string>() == "trunk") { ta.push_back(a); tb.push_back(b); tr.push_back(r); own.lines.push_back({ a, b }); continue; }
            Branch br; br.lines.push_back({ a, b });
            if (p.contains("forks")) for (const auto& f : p["forks"]) br.lines.push_back({ vec(f.at("a")), vec(f.at("b")) });
            if (p.value("solid", false) && (int)limbs.size() + 1 < kMaxParts) {
                TreePart t; t.kind = TreePartKind::Branch; t.a = a; t.b = b; t.radiusA = r * 1.25f; t.radiusB = r * 0.5f;
                limbs.push_back(t);
                br.part = (int)limbs.size();
            }
            m_branches.push_back(std::move(br));
        }
        if (ta.empty() || !(height > 0.0f)) throw std::runtime_error("no trunk");
        m_branches.push_back(std::move(own));
        TreePart trunk; trunk.a = ta.front(); trunk.b = tb.back(); trunk.radiusA = trunkR; trunk.radiusB = tr.back() * 0.8f;
        skeleton.parts.push_back(trunk);
        skeleton.parts.insert(skeleton.parts.end(), limbs.begin(), limbs.end());
        skeleton.height = height; skeleton.trunkH = trunk.b.y; skeleton.trunkR = trunkR;
    } catch (const std::exception& e) {
        HARUKA_LOGE("PropModel", "%s: %s", path.c_str(), e.what());
        return false;
    }
    return true;
}

// Whose is each piece: the pieces are what is joined by an edge (vertices at the same place are one: a seam splits them), and
// no triangle may belong to two parts, or breaking one would stretch it.
void PropModel::givePieces(TreeMeshData& m) const {
    const size_t n = m.positions.size();
    std::vector<uint32_t> up(n);
    std::iota(up.begin(), up.end(), 0u);
    auto root = [&](uint32_t i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; };
    struct Key { float x, y, z; bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; } };
    struct Hash { size_t operator()(const Key& k) const { uint32_t w[3]; std::memcpy(w, &k, 12); return (w[0] * 73856093u) ^ (w[1] * 19349663u) ^ (w[2] * 83492791u); } };
    std::unordered_map<Key, uint32_t, Hash> at;
    at.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        const auto [it, fresh] = at.try_emplace(Key{ m.positions[i].x + 0.0f, m.positions[i].y + 0.0f, m.positions[i].z + 0.0f }, i);
        if (!fresh) up[root(i)] = root(it->second);
    }
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) { up[root(m.indices[t])] = root(m.indices[t + 1]); up[root(m.indices[t + 1])] = root(m.indices[t + 2]); }

    std::vector<glm::vec3> sum(n, glm::vec3(0.0f)); std::vector<uint32_t> count(n, 0u);
    for (uint32_t i = 0; i < n; ++i) { const uint32_t r = root(i); sum[r] += m.positions[i]; ++count[r]; }
    std::vector<unsigned char> part(n, 0);
    for (uint32_t r = 0; r < n; ++r) {
        if (count[r] == 0) continue;
        const glm::vec3 c = sum[r] / (float)count[r];
        float best = 1e30f;
        for (const Branch& b : m_branches)
            for (const auto& [p, q] : b.lines)
                if (const float d = distToLine(c, p, q); d < best) { best = d; part[r] = (unsigned char)b.part; }
    }
    m.partId.resize(n);
    for (uint32_t i = 0; i < n; ++i) m.partId[i] = part[root(i)];
}

void PropModel::readMeshes(const std::string& dir, const std::string& name) {
    const auto t0 = std::chrono::steady_clock::now();
    for (int l = 0; l < kLods; ++l) {
        const std::string path = dir + name + (l ? "_lod" + std::to_string(l) : std::string()) + ".glb";
        Assimp::Importer importer;
        const aiScene* scene = importer.ReadFile(path, aiProcess_Triangulate | aiProcess_GenSmoothNormals);
        if (!scene || !scene->mRootNode) {
            HARUKA_LOGE("PropModel", "%s: %s", path.c_str(), importer.GetErrorString());
            if (l > 0) m_mesh[l] = m_mesh[l - 1];   // a missing far level: the one before it
            continue;
        }
        addNode(scene->mRootNode, scene, aiMatrix4x4(), m_mesh[l]);
        givePieces(m_mesh[l]);
    }
    HARUKA_LOGI("PropModel", "%s: %.0f ms, %zu / %zu / %zu triangles, %zu parts", name.c_str(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                m_mesh[0].triangleCount(), m_mesh[1].triangleCount(), m_mesh[2].triangleCount(), skeleton.parts.size());
}

bool PropModel::ready() const { return !m_loading.valid() || m_loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }

const TreeMeshData& PropModel::mesh(int lod) const {
    if (m_loading.valid()) m_loading.wait();
    return m_mesh[std::clamp(lod, 0, kLods - 1)];
}

std::unique_ptr<PropModel> PropModel::load(const std::string& dir, const std::string& name) {
    auto m = std::make_unique<PropModel>();
    if (!m->readShape(dir + name + ".collider.json")) return nullptr;
    m->readMeshes(dir, name);
    return m->m_mesh[0].positions.empty() ? nullptr : std::move(m);
}

const PropModel* PropModel::find(const std::string& protoName) {
    if (protoName.empty() || protoName.rfind("clump#", 0) == 0) return nullptr;
    const std::string name = protoName.substr(0, protoName.find('#'));
    static std::mutex mx;
    static std::unordered_map<std::string, std::unique_ptr<PropModel>> all;   // a nullptr = looked for, and not there
    std::lock_guard<std::mutex> lk(mx);
    if (auto it = all.find(name); it != all.end()) return it->second.get();
    const std::string dir = Core::AssetPaths::projectRoot() + "assets/models/props/";
    std::unique_ptr<PropModel> m;
    std::error_code ec;
    if (std::filesystem::exists(dir + name + ".glb", ec)) {
        m = std::make_unique<PropModel>();
        if (m->readShape(dir + name + ".collider.json"))
            m->m_loading = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [p = m.get(), dir, name] { p->readMeshes(dir, name); }).share();
        else m.reset();
    }
    return all.emplace(name, std::move(m)).first->second.get();
}

} // namespace Haruka::World::Props
