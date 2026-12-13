#include <cstring>
#include "Mesh.h"

#include <utility>
#include <cmath>
#include "Haruka/Tools/ErrorReporter.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIContext.h"
#include <cstdio>
#include "Haruka/Core/Logger.h"

namespace Haruka { namespace Renderer {

Mesh::Mesh(std::vector<Vertex> vertex, std::vector<unsigned int> idx, std::vector<MeshTexture> textures,
           MeshClusterSet clusters) {
    if (vertex.empty()) {
        HARUKA_RENDERER_ERROR(Tools::ErrorCode::MODEL_LOAD_FAILED, "Empty vertex list when creating mesh");
        return;
    }
    this->vertex = std::move(vertex);   // (moved: a big building's vertices were copied twice, tens of MB)
    this->index = std::move(idx);
    this->textures = std::move(textures);
    this->clusters = std::move(clusters);
    this->isSimpleGeometry = false;
    setupMesh();
}

Mesh::Mesh(std::vector<Vertex> vertex, std::vector<unsigned int> idx, std::vector<MeshTexture> textures,
           MeshClusterSet clusters, DeferUpload) {
    if (vertex.empty()) {
        HARUKA_RENDERER_ERROR(Tools::ErrorCode::MODEL_LOAD_FAILED, "Empty vertex list when creating mesh");
        return;
    }
    this->vertex = std::move(vertex);
    this->index = std::move(idx);
    this->textures = std::move(textures);
    this->clusters = std::move(clusters);
    createBuffers(false);
}

bool Mesh::uploadSome(size_t maxBytes) {
    RHI::Device* dev = RHI::device();
    if (!dev || !RHI::valid(m_vbo)) return true;
    const size_t vBytes = vertex.size() * sizeof(Vertex), iBytes = index.size() * sizeof(unsigned int);
    if (m_vUp < vBytes) {
        const size_t n = std::min(maxBytes, vBytes - m_vUp);
        dev->updateBuffer(m_vbo, m_vUp, n, (const char*)vertex.data() + m_vUp);
        m_vUp += n;
        return false;
    }
    if (m_iUp < iBytes && RHI::valid(m_ebo)) {
        const size_t n = std::min(maxBytes, iBytes - m_iUp);
        dev->updateBuffer(m_ebo, m_iUp, n, (const char*)index.data() + m_iUp);
        m_iUp += n;
        return m_iUp >= iBytes;
    }
    return true;
}

Mesh::Mesh(const std::vector<glm::vec3>& vertices,
           const std::vector<glm::vec3>& normals,
           const std::vector<unsigned int>& indices) {
    this->isSimpleGeometry = true;
    this->textures.clear();
    setupSimpleMesh(vertices, normals, indices);
}

static void releaseMeshBuffers(Haruka::RHI::BufferHandle vbo, Haruka::RHI::BufferHandle ebo,
                               Haruka::RHI::BufferHandle clusters) {
    using namespace Haruka;
    if (RHI::Device* dev = RHI::device()) {
        if (RHI::valid(vbo)) dev->destroy(vbo);
        if (RHI::valid(ebo)) dev->destroy(ebo);
        if (RHI::valid(clusters)) dev->destroy(clusters);
    }
}

Mesh::~Mesh() {
    releaseMeshBuffers(m_vbo, m_ebo, m_clusters);
}

Mesh::Mesh(Mesh&& o) noexcept
    : vertex(std::move(o.vertex)), index(std::move(o.index)), textures(std::move(o.textures)),
      clusters(std::move(o.clusters)),
      m_vbo(o.m_vbo), m_ebo(o.m_ebo), m_clusters(o.m_clusters),
      isSimpleGeometry(o.isSimpleGeometry), m_vUp(o.m_vUp), m_iUp(o.m_iUp) {
    o.m_vbo = o.m_ebo = o.m_clusters = {};
}

Mesh& Mesh::operator=(Mesh&& o) noexcept {
    if (this != &o) {
        releaseMeshBuffers(m_vbo, m_ebo, m_clusters);
        vertex = std::move(o.vertex); index = std::move(o.index); textures = std::move(o.textures);
        clusters = std::move(o.clusters);
        m_vbo = o.m_vbo; m_ebo = o.m_ebo; m_clusters = o.m_clusters;
        isSimpleGeometry = o.isSimpleGeometry;
        m_vUp = o.m_vUp; m_iUp = o.m_iUp;
        o.m_vbo = o.m_ebo = o.m_clusters = {};
    }
    return *this;
}

void Mesh::drawRHI(Haruka::RHI::Context& ctx) const {
    if (index.empty()) return;
    if (!RHI::valid(m_vbo) || !RHI::valid(m_ebo)) {
        static bool s_warned = false;
        if (!s_warned) {
            HARUKA_LOGW("Mesh", "drawRHI con buffers INVALIDOS (vbo=%u ebo=%u, %zu idx) "
                        "-> el draw se salta", m_vbo.id, m_ebo.id, index.size());
            s_warned = true;
        }
        return;
    }
    ctx.bindVertexBuffer(m_vbo);
    ctx.bindIndexBuffer(m_ebo);
    ctx.drawIndexed(static_cast<uint32_t>(index.size()));
}

void Mesh::setupMesh() { createBuffers(true); }

void Mesh::createBuffers(bool withData) {
    RHI::Device* dev = RHI::device();
    const size_t vBytes = vertex.size() * sizeof(Vertex), iBytes = index.size() * sizeof(unsigned int);
    m_vbo = dev->createBuffer(RHI::BufferUsage::Vertex, vBytes, withData ? vertex.data() : nullptr);
    m_ebo = dev->createBuffer(RHI::BufferUsage::Index,  iBytes, withData && iBytes ? index.data() : nullptr);
    m_vUp = withData ? vBytes : 0;
    m_iUp = withData ? iBytes : 0;
    if (!clusters.empty()) {
        std::vector<float> g(clusters.clusters.size() * 8, 0.0f);
        for (size_t i = 0; i < clusters.clusters.size(); ++i) {
            const MeshCluster& c = clusters.clusters[i];
            float* o = &g[i * 8];
            o[0] = c.center.x; o[1] = c.center.y; o[2] = c.center.z; o[3] = c.radius;
            std::memcpy(&o[4], &c.firstIndex, 4);
            std::memcpy(&o[5], &c.indexCount, 4);
        }
        m_clusters = dev->createBuffer(RHI::BufferUsage::Storage, g.size() * sizeof(float), g.data());
    }
}

void Mesh::setupSimpleMesh(const std::vector<glm::vec3>& vertices,
                           const std::vector<glm::vec3>& normals,
                           const std::vector<unsigned int>& indices) {
    SimpleCpu cpu = buildSimple(vertices, normals, indices);
    vertex = std::move(cpu.vertex);
    index = std::move(cpu.index);
    clusters = std::move(cpu.clusters);
    setupMesh();
}

Mesh::Mesh(SimpleCpu&& cpu) {
    isSimpleGeometry = true;
    if (cpu.vertex.empty()) return;
    vertex = std::move(cpu.vertex);
    index = std::move(cpu.index);
    clusters = std::move(cpu.clusters);
    setupMesh();
}

Mesh::SimpleCpu Mesh::buildSimple(const std::vector<glm::vec3>& vertices, const std::vector<glm::vec3>& normals,
                                  std::vector<unsigned int> indices) {
    SimpleCpu out;
    std::vector<Vertex>& vertex = out.vertex;
    vertex.reserve(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        Vertex v{};
        v.Position  = vertices[i];
        v.Normal    = (i < normals.size()) ? normals[i] : glm::vec3(0.0f, 1.0f, 0.0f);
        // UV por PROYECCIÓN DE CAJA (eje dominante de la normal → las otras dos coordenadas).
        // `PrimitiveShapes` no genera UV, y dejarlas a (0,0) hacía que cualquier textura de
        // material sobre un cubo/esfera/plano se resolviera a UN SOLO téxel: el objeto salía de
        // color plano y parecía que el material no se estaba aplicando. No es un desplegado
        // bueno (hay costura en las aristas), pero es continuo dentro de cada cara.
        {
            const glm::vec3& n = v.Normal;
            const glm::vec3 a(std::abs(n.x), std::abs(n.y), std::abs(n.z));
            if (a.x >= a.y && a.x >= a.z)      v.TexCoords = glm::vec2(v.Position.z, v.Position.y);
            else if (a.y >= a.z)               v.TexCoords = glm::vec2(v.Position.x, v.Position.z);
            else                               v.TexCoords = glm::vec2(v.Position.x, v.Position.y);
            v.TexCoords += glm::vec2(0.5f);   // primitivas centradas en el origen → UV a [0,1]
        }
        v.Tangent   = glm::vec3(1.0f, 0.0f, 0.0f);
        v.Bitangent = glm::vec3(0.0f, 1.0f, 0.0f);
        vertex.push_back(v);
    }
    out.index = std::move(indices);
    // A big mesh of its own (a ship's hull, a road's bed) goes in clusters like any model's: the GPU cull draws only the
    // parts in view (`ClusterCull`). Small ones (primitives, most parts) stay whole (`kMinTris`).
    if (!vertex.empty())
        out.clusters = buildMeshClusters(&vertex[0].Position.x, vertex.size(), sizeof(Vertex), out.index);
    for (const Vertex& v : vertex) out.radius = std::max(out.radius, glm::length(v.Position));
    return out;
}

}} // namespace Haruka::Renderer
