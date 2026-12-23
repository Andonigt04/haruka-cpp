#include "Haruka/World/SolidFootprints.h"

#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Core/Logger.h"

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace Haruka::World {
namespace {

constexpr double kGridM = 32.0;
constexpr int    kMaxCells = 512;      ///< per side of a shape: a larger mesh gets larger cells
constexpr float  kJoinM = 0.3f;        ///< two solids of a column this close are one

int64_t gridCoord(double v) { return (int64_t)std::floor(v / kGridM); }
uint64_t gridKey(int64_t x, int64_t y, int64_t z) {
    return ((uint64_t)x * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)y * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)z * 0x165667B19E3779F9ull);
}

void addNode(const aiNode* node, const aiScene* scene, const aiMatrix4x4& parent, std::vector<glm::vec3>& pos, std::vector<uint32_t>& idx) {
    const aiMatrix4x4 m = parent * node->mTransformation;
    for (unsigned k = 0; k < node->mNumMeshes; ++k) {
        const aiMesh* mesh = scene->mMeshes[node->mMeshes[k]];
        const uint32_t base = (uint32_t)pos.size();
        for (unsigned i = 0; i < mesh->mNumVertices; ++i) { const aiVector3D p = m * mesh->mVertices[i]; pos.push_back({ p.x, p.y, p.z }); }
        for (unsigned f = 0; f < mesh->mNumFaces; ++f)
            if (mesh->mFaces[f].mNumIndices == 3) for (int j = 0; j < 3; ++j) idx.push_back(base + mesh->mFaces[f].mIndices[j]);
    }
    for (unsigned i = 0; i < node->mNumChildren; ++i) addNode(node->mChildren[i], scene, m, pos, idx);
}

std::shared_ptr<const SolidFootprints::Shape> readShape(const std::string& path) {
    Assimp::Importer importer;
    const aiScene* scene = importer.ReadFile(path, aiProcess_Triangulate);
    if (!scene || !scene->mRootNode) { HARUKA_LOGE("SolidFootprints", "%s: %s", path.c_str(), importer.GetErrorString()); return nullptr; }
    std::vector<glm::vec3> pos; std::vector<uint32_t> idx;
    addNode(scene->mRootNode, scene, aiMatrix4x4(), pos, idx);
    auto s = std::make_shared<SolidFootprints::Shape>(SolidFootprints::bakeShape(pos, idx));
    return s->nx > 0 ? s : nullptr;
}

/// Does the segment `p + d·t`, t in [t0, t1], touch the box of half sides `h`?
bool segmentInBox(const glm::dvec3& p, const glm::dvec3& d, double t0, double t1, const glm::dvec3& h) {
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-9) { if (std::abs(p[i]) > h[i]) return false; continue; }
        const double a = (-h[i] - p[i]) / d[i], b = (h[i] - p[i]) / d[i];
        t0 = std::max(t0, std::min(a, b)); t1 = std::min(t1, std::max(a, b));
    }
    return t0 <= t1;
}

} // namespace

SolidFootprints::Shape SolidFootprints::bakeShape(const std::vector<glm::vec3>& pos, const std::vector<uint32_t>& idx) {
    Shape s;
    if (pos.empty() || idx.size() < 3) return s;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const glm::vec3& p : pos) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
    const float sizeX = hi.x - lo.x, sizeZ = hi.z - lo.z;
    s.cell = std::max({ std::clamp(std::min(sizeX, sizeZ) / 8.0f, 0.05f, 0.25f), sizeX / (kMaxCells - 16), sizeZ / (kMaxCells - 16) });
    const int pad = std::min(6, (int)std::ceil(kMarginM / s.cell));   // the margin around it is part of the shape
    s.min = glm::vec2(lo.x, lo.z) - (float)pad * s.cell;
    s.nx = (int)std::ceil(sizeX / s.cell) + 2 * pad; s.nz = (int)std::ceil(sizeZ / s.cell) + 2 * pad;
    s.nx = std::max(s.nx, 1); s.nz = std::max(s.nz, 1);
    s.yMin = lo.y; s.ySize = std::max(hi.y - lo.y, 1e-3f);

    struct Hit { float y; int turn; };   // +1 = into the solid going up (a face that looks down), −1 = out of it
    std::vector<std::vector<Hit>> col((size_t)s.nx * s.nz);
    for (size_t t = 0; t + 2 < idx.size(); t += 3) {
        const glm::vec3 &a = pos[idx[t]], &b = pos[idx[t + 1]], &c = pos[idx[t + 2]];
        const double den = (double)(b.z - a.z) * (c.x - a.x) - (double)(b.x - a.x) * (c.z - a.z);   // = the normal's y (twice the area)
        if (std::abs(den) < 1e-9) continue;
        const float x0 = std::min({ a.x, b.x, c.x }), x1 = std::max({ a.x, b.x, c.x }), z0 = std::min({ a.z, b.z, c.z }), z1 = std::max({ a.z, b.z, c.z });
        const int i0 = std::max(0, (int)std::ceil((x0 - s.min.x) / s.cell - 0.5f)), i1 = std::min(s.nx - 1, (int)std::floor((x1 - s.min.x) / s.cell - 0.5f));
        const int j0 = std::max(0, (int)std::ceil((z0 - s.min.y) / s.cell - 0.5f)), j1 = std::min(s.nz - 1, (int)std::floor((z1 - s.min.y) / s.cell - 0.5f));
        for (int j = j0; j <= j1; ++j) for (int i = i0; i <= i1; ++i) {
            // Off the round values: a ray through an edge two triangles share would count it twice.
            const double x = s.min.x + (i + 0.5) * s.cell + 1.37e-4, z = s.min.y + (j + 0.5) * s.cell + 0.91e-4;
            const double u = ((z - a.z) * (c.x - a.x) - (x - a.x) * (c.z - a.z)) / den;
            const double v = ((double)(b.z - a.z) * (x - a.x) - (double)(b.x - a.x) * (z - a.z)) / den;
            if (u < 0.0 || v < 0.0 || u + v > 1.0) continue;
            col[(size_t)j * s.nx + i].push_back({ (float)(a.y + u * (b.y - a.y) + v * (c.y - a.y)), den > 0.0 ? -1 : 1 });
        }
    }

    // The lowest solid of each column.
    std::vector<glm::vec2> raw(col.size(), glm::vec2(1.0f, -1.0f));
    for (size_t k = 0; k < col.size(); ++k) {
        std::vector<Hit>& h = col[k];
        if (h.empty()) continue;
        std::sort(h.begin(), h.end(), [](const Hit& a, const Hit& b) { return a.y != b.y ? a.y < b.y : a.turn > b.turn; });
        glm::vec2 out(1.0f, -1.0f);
        int depth = 0; float from = 0.0f; bool any = false;
        auto close = [&](float a, float b) {   // false = it is another solid, higher up
            if (any && a - out.y > kJoinM) return false;
            out = any ? glm::vec2(out.x, std::max(out.y, b)) : glm::vec2(a, b);
            any = true; return true;
        };
        bool more = true;
        for (size_t i = 0; i < h.size() && more; ++i) {
            if (h[i].turn > 0) { if (depth++ == 0) from = h[i].y; }
            else if (depth > 0) { if (--depth == 0) more = close(from, h[i].y); }
            else if (!any) more = close(s.yMin, h[i].y);   // no underside (a house open below): solid down to its foot
        }
        if (more && depth > 0) close(from, h.back().y);
        raw[k] = out;
    }
    // The margin: each cell takes what stands within `kMarginM`.
    s.span.assign(col.size(), Shape::kEmpty);
    auto q = [&](float y) { return (uint32_t)std::clamp(std::lround((y - s.yMin) / s.ySize * 65535.0f), 0L, 65535L); };
    for (int j = 0; j < s.nz; ++j) for (int i = 0; i < s.nx; ++i) {
        glm::vec2 m(1.0f, -1.0f); bool any = false;
        for (int dj = -pad; dj <= pad; ++dj) for (int di = -pad; di <= pad; ++di) {
            const int x = i + di, z = j + dj;
            if (x < 0 || z < 0 || x >= s.nx || z >= s.nz || (float)(di * di + dj * dj) > (float)(pad * pad) + 0.5f) continue;
            const glm::vec2 r = raw[(size_t)z * s.nx + x];
            if (r.x > r.y) continue;
            m = any ? glm::vec2(std::min(m.x, r.x), std::max(m.y, r.y)) : r; any = true;
        }
        if (any) s.span[(size_t)j * s.nx + i] = q(m.x) | (q(m.y) << 16);
    }
    return s;
}

bool SolidFootprints::Snapshot::anyNear(const glm::dvec3& p) const {
    return !grid.empty() && grid.count(gridKey(gridCoord(p.x), gridCoord(p.y), gridCoord(p.z))) != 0;
}

bool SolidFootprints::Snapshot::blocked(const glm::dvec3& p, const glm::dvec3& up, double radius, double y0, double y1, bool placed) const {
    const auto it = grid.find(gridKey(gridCoord(p.x), gridCoord(p.y), gridCoord(p.z)));
    if (it == grid.end()) return false;
    radius = std::min(radius, kMaxQueryM);
    for (const uint32_t si : it->second) {
        const Solid& s = solids[si];
        const glm::dvec3 d = p - s.pos;
        const double reachM = s.reach + radius + std::max(std::abs(y0), std::abs(y1));
        if (glm::dot(d, d) > reachM * reachM) continue;
        const glm::dvec3 l = (d * s.rot) / s.scale;   // d · R = Rᵀ · d
        if (!s.shape) {
            if (placed && segmentInBox(l, up * s.rot, y0 - kSkinM, y1, s.half + glm::dvec3(radius + kMarginM))) return true;
            continue;
        }
        const Shape& sh = *s.shape;
        const double r = radius / s.scale, a = l.y + (y0 - kSkinM) / s.scale, b = l.y + y1 / s.scale;
        const double cx = (l.x - sh.min.x) / sh.cell, cz = (l.z - sh.min.y) / sh.cell, rc = r / sh.cell;
        for (int z = std::max(0, (int)std::floor(cz - rc)); z <= std::min(sh.nz - 1, (int)std::floor(cz + rc)); ++z)
            for (int x = std::max(0, (int)std::floor(cx - rc)); x <= std::min(sh.nx - 1, (int)std::floor(cx + rc)); ++x) {
                const double ex = std::max(std::abs(x + 0.5 - cx) - 0.5, 0.0), ez = std::max(std::abs(z + 0.5 - cz) - 0.5, 0.0);
                float lo, hi;
                if (ex * ex + ez * ez <= rc * rc && sh.spanAt(x, z, lo, hi) && lo < b && hi > a) return true;
            }
    }
    return false;
}

void SolidFootprints::setMeshes(std::vector<Mesh> meshes, bool append) {
    for (const Mesh& m : meshes) {
        auto [it, isNew] = m_shapes.try_emplace(m.path);
        if (!isNew) continue;
        it->second.job = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [path = m.path] { return readShape(path); }).share();
        ++m_pending;
    }
    if (append) meshes.insert(meshes.begin(), m_meshes->begin(), m_meshes->end());
    m_meshes = std::make_shared<const std::vector<Mesh>>(std::move(meshes));
    m_dirty = true;
}

void SolidFootprints::setBoxes(std::vector<Box> boxes) {
    if (boxes == m_boxes) return;
    m_boxes = std::move(boxes);
    m_dirty = true;
}

void SolidFootprints::clear() {
    if (m_meshes->empty() && m_boxes.empty()) return;
    m_meshes = std::make_shared<std::vector<Mesh>>(); m_boxes.clear();
    m_dirty = true;
}

void SolidFootprints::update() {
    if (m_pending)
        for (auto& [path, l] : m_shapes) {
            if (l.done || l.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
            l.shape = l.job.get(); l.done = true; --m_pending;
        }
    if (m_building.valid()) {
        if (m_building.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        m_snap = m_building.get();
    }
    if (!m_dirty || m_pending) return;   // once, with everything read: each snapshot makes the props be sown again
    m_dirty = false;
    std::unordered_map<std::string, std::shared_ptr<const Shape>> shapes;
    for (const auto& [path, l] : m_shapes) if (l.shape) shapes.emplace(path, l.shape);
    m_building = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming,
        [meshes = m_meshes, boxes = m_boxes, shapes = std::move(shapes), version = ++m_version] {
            std::vector<Solid> solids;
            solids.reserve(meshes->size() + boxes.size());
            for (const Mesh& m : *meshes)
                if (auto it = shapes.find(m.path); it != shapes.end() && m.scale > 0.0) solids.push_back(solidOf(m, it->second));
            for (const Box& b : boxes) solids.push_back(solidOf(b));
            HARUKA_LOGI("SolidFootprints", "%zu solids (%zu boxes), %zu shapes: nothing grows where they stand", solids.size(), boxes.size(), shapes.size());
            return build(std::move(solids), version);
        });
}

SolidFootprints::Solid SolidFootprints::solidOf(const Mesh& m, std::shared_ptr<const Shape> sh) {
    const glm::dvec2 a(sh->min), b = a + glm::dvec2(sh->nx, sh->nz) * (double)sh->cell, wide = glm::max(glm::abs(a), glm::abs(b));
    const double y = std::max(std::abs(sh->yMin), std::abs(sh->yMin + sh->ySize));
    return { m.pos, glm::dvec3(0.0), m.rot, m.scale, glm::length(glm::dvec3(wide, y)) * m.scale, std::move(sh) };
}

SolidFootprints::Solid SolidFootprints::solidOf(const Box& b) {
    return { b.center, b.half, b.rot, 1.0, glm::length(b.half) + kMarginM, nullptr };
}

std::shared_ptr<const SolidFootprints::Snapshot> SolidFootprints::build(std::vector<Solid> solids, uint64_t version) {
    auto s = std::make_shared<Snapshot>();
    s->version = version;
    s->solids = std::move(solids);
    for (uint32_t i = 0; i < s->solids.size(); ++i) {
        const Solid& o = s->solids[i];
        const double r = o.reach + kMaxQueryM;
        for (int64_t z = gridCoord(o.pos.z - r); z <= gridCoord(o.pos.z + r); ++z)
            for (int64_t y = gridCoord(o.pos.y - r); y <= gridCoord(o.pos.y + r); ++y)
                for (int64_t x = gridCoord(o.pos.x - r); x <= gridCoord(o.pos.x + r); ++x) s->grid[gridKey(x, y, z)].push_back(i);
    }
    return s;
}

void SolidFootprints::packGpu(const Snapshot& s, const glm::dvec3& anchor, const glm::dvec3& up, double halfM, std::vector<uint32_t>& out) {
    constexpr uint32_t kDim = 64, kHead = 16, kSolid = 16;
    out.assign(kHead + kDim * kDim + 1, 0u);
    auto bits = [](double v) { const float f = (float)v; uint32_t u; std::memcpy(&u, &f, 4); return u; };
    const glm::dvec3 e = glm::normalize(std::abs(up.y) < 0.99 ? glm::cross(up, glm::dvec3(0, 1, 0)) : glm::cross(up, glm::dvec3(1, 0, 0)));
    const glm::dvec3 n = glm::cross(up, e);
    const double cell = 2.0 * halfM / kDim;
    std::vector<uint32_t> used;
    std::vector<std::vector<uint32_t>> bins(kDim * kDim);
    for (uint32_t i = 0; i < s.solids.size(); ++i) {
        const glm::dvec3 d = s.solids[i].pos - anchor;
        const double x = glm::dot(d, e) + halfM, z = glm::dot(d, n) + halfM, r = s.solids[i].reach + 1.0;
        if (std::abs(glm::dot(d, up)) > halfM + r || x + r < 0.0 || z + r < 0.0 || x - r >= 2.0 * halfM || z - r >= 2.0 * halfM) continue;
        const int x0 = std::max(0, (int)std::floor((x - r) / cell)), x1 = std::min((int)kDim - 1, (int)std::floor((x + r) / cell));
        const int z0 = std::max(0, (int)std::floor((z - r) / cell)), z1 = std::min((int)kDim - 1, (int)std::floor((z + r) / cell));
        for (int b = z0; b <= z1; ++b) for (int a = x0; a <= x1; ++a) bins[(size_t)b * kDim + a].push_back((uint32_t)used.size());
        used.push_back(i);
    }
    const uint32_t listAt = (uint32_t)out.size();
    for (uint32_t k = 0; k < kDim * kDim; ++k) { out[kHead + k] = (uint32_t)out.size() - listAt; out.insert(out.end(), bins[k].begin(), bins[k].end()); }
    out[kHead + kDim * kDim] = (uint32_t)out.size() - listAt;
    const uint32_t solidsAt = (uint32_t)out.size();
    out.resize(out.size() + used.size() * kSolid, 0u);
    std::unordered_map<const Shape*, uint32_t> where;
    for (size_t u = 0; u < used.size(); ++u) {
        const Solid& o = s.solids[used[u]];
        const glm::dvec3 t = ((anchor - o.pos) * o.rot) / o.scale;
        const size_t at = solidsAt + u * kSolid;
        for (int r = 0; r < 3; ++r) {   // row r: metres of the world from the anchor → axis r of the solid
            for (int c = 0; c < 3; ++c) out[at + r * 4 + c] = bits(o.rot[r][c] / o.scale);
            out[at + r * 4 + 3] = bits(t[r]);
        }
        uint32_t shapeAt = 0u;   // 0 = a box
        if (o.shape) {
            auto [it, isNew] = where.try_emplace(o.shape.get(), (uint32_t)out.size());
            if (isNew) {
                const Shape& sh = *o.shape;
                const uint32_t head[8] = { bits(sh.min.x), bits(sh.min.y), bits(1.0 / sh.cell), (uint32_t)sh.nx, (uint32_t)sh.nz, bits(sh.yMin), bits(sh.ySize), 0u };
                out.insert(out.end(), head, head + 8);
                out.insert(out.end(), sh.span.begin(), sh.span.end());
            }
            shapeAt = it->second;
        }
        out[at + 12] = shapeAt;
        for (int k = 0; k < 3; ++k) out[at + 13 + k] = o.shape ? bits(1.0 / o.scale) : bits(o.half[k] + kMarginM);
    }
    out[0] = kDim; out[1] = bits(1.0 / cell); out[2] = bits(halfM); out[3] = listAt; out[7] = solidsAt; out[11] = (uint32_t)used.size();
    for (int k = 0; k < 3; ++k) { out[4 + k] = bits(e[k]); out[8 + k] = bits(n[k]); }
}

} // namespace Haruka::World
