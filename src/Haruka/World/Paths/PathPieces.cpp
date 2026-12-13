/**
 * @file World/Paths/PathPieces.cpp
 * @brief Pieces laid along a path: the file, the placing, the chunked meshes. See PathPieces.h.
 */
#include "Haruka/World/Paths/PathPieces.h"

#include "Haruka/Core/Components/MeshRendererComponent.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Core/Scene/SceneManager.h"
#include "Haruka/Tools/ObjectTypes.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>

namespace Haruka::World::Paths {

// ── The file ────────────────────────────────────────────────────────────────────────────────────────────────────────

bool PathPiecesData::load(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    auto fail = [&](const char* why) { if (error) *error = path + ": " + why; return false; };
    if (!f) return fail("cannot open");
    char magic[4];
    uint32_t head[4];
    if (!f.read(magic, 4) || std::memcmp(magic, "HPP1", 4) != 0) return fail("not a path-pieces file (HPP1)");
    if (!f.read((char*)head, sizeof head) || head[0] < 1 || head[0] > 2) return fail("unknown version");
    const uint32_t nPath = head[1], nMat = head[2], nPieces = head[3];
    if (nPath < 2 || nMat == 0 || nMat > 255) return fail("bad header");
    S.resize(nPath);
    if (!f.read((char*)S.data(), 4 * (std::streamsize)nPath)) return fail("truncated path");
    mats.resize(nMat);
    for (Material& m : mats) {
        float v[6];
        if (!f.read((char*)v, sizeof v)) return fail("truncated materials");
        m.color = { v[0], v[1], v[2] }; m.bottom = v[3]; m.top = v[4]; m.variation = v[5];
    }
    pieces.clear(); verts.clear();
    pieces.reserve(nPieces); verts.reserve((size_t)nPieces * 4);
    for (uint32_t i = 0; i < nPieces; ++i) {
        uint8_t h[4];
        if (!f.read((char*)h, 4)) return fail("truncated pieces");
        Piece p;
        p.mat = std::min<uint8_t>(h[0], (uint8_t)(nMat - 1));
        p.first = (uint32_t)verts.size();
        if (h[1] == 0) {
            float r[4];
            if (!f.read((char*)r, sizeof r)) return fail("truncated piece");
            verts.push_back({ r[0], r[2] }); verts.push_back({ r[1], r[2] }); verts.push_back({ r[1], r[3] }); verts.push_back({ r[0], r[3] });
            p.count = 4;
        } else {
            for (int k = 0; k < h[1]; ++k) {
                float v[2];
                if (!f.read((char*)v, sizeof v)) return fail("truncated piece");
                verts.push_back({ v[0], v[1] });
            }
            p.count = h[1];
        }
        p.s0 = p.s1 = verts[p.first].x;
        for (uint32_t k = 0; k < p.count; ++k) { p.s0 = std::min(p.s0, verts[p.first + k].x); p.s1 = std::max(p.s1, verts[p.first + k].x); }
        pieces.push_back(p);
    }
    // Version 2: the GROUND to level besides the path's band (a road's junction corners), convex, in (s, o).
    ground.clear();
    if (head[0] >= 2) {
        uint32_t nGround = 0;
        if (!f.read((char*)&nGround, 4)) return fail("truncated ground");
        ground.resize(nGround);
        for (auto& g : ground) {
            uint8_t h[4];
            if (!f.read((char*)h, 4)) return fail("truncated ground");
            g.resize(h[0]);
            for (auto& v : g) if (!f.read((char*)&v, 8)) return fail("truncated ground");
        }
    }
    return true;
}

// ── Placing ─────────────────────────────────────────────────────────────────────────────────────────────────────────

glm::dvec3 PathPieces::place(const PathPiecesData& d, const std::vector<PathFrame>& f, double s, double o, double h,
                             glm::dvec3* up, glm::dvec3* fwd) {
    const size_t m = std::min(d.S.size(), f.size());
    if (m < 2) return m ? f[0].center : glm::dvec3(0.0);
    size_t i = (size_t)(std::upper_bound(d.S.begin(), d.S.begin() + (long)m, (float)s) - d.S.begin());
    i = std::clamp<size_t>(i, 1, m - 1) - 1;
    const double L = (double)d.S[i + 1] - (double)d.S[i];
    const double u = L > 1e-9 ? (s - (double)d.S[i]) / L : 0.0;   // beyond the ends: straight on
    const double uc = std::clamp(u, 0.0, 1.0);
    const glm::dvec3 c = f[i].center + (f[i + 1].center - f[i].center) * u;
    const glm::dvec3 l = glm::normalize(glm::mix(f[i].left, f[i + 1].left, uc));
    const glm::dvec3 n = glm::normalize(glm::mix(f[i].up, f[i + 1].up, uc));
    if (up) *up = n;
    if (fwd) *fwd = glm::normalize(f[i + 1].center - f[i].center);
    return c + l * o + n * h;
}

void PathPieces::buildMesh(const PathPiecesData& d, const std::vector<PathFrame>& f, size_t first, size_t end, int mat,
                           const glm::dvec3& origin, PathMesh& out) {
    out.origin = origin;
    end = std::min(end, d.pieces.size());
    std::vector<glm::dvec2> so;
    std::vector<glm::dvec3> top, bot, ups;
    for (size_t pi = first; pi < end; ++pi) {
        const PathPiecesData::Piece& p = d.pieces[pi];
        const PathPiecesData::Material& m = d.mats[p.mat];
        if (mat < 0 ? !m.flat() : (int)p.mat != mat) continue;
        // Its outline, each edge split where it crosses a path point: it follows the path between them.
        so.clear();
        for (uint32_t k = 0; k < p.count; ++k) {
            const glm::dvec2 a = d.verts[p.first + k], b = d.verts[p.first + (k + 1) % p.count];
            so.push_back(a);
            const double lo = std::min(a.x, b.x), hi = std::max(a.x, b.x);
            if (hi - lo < 1e-6) continue;
            auto i0 = std::upper_bound(d.S.begin(), d.S.end(), (float)(lo + 1e-4)), i1 = std::lower_bound(d.S.begin(), d.S.end(), (float)(hi - 1e-4));
            if (i0 >= i1) continue;
            std::vector<double> cuts(i0, i1);
            if (a.x > b.x) std::reverse(cuts.begin(), cuts.end());
            for (double s : cuts) so.push_back({ s, a.y + (b.y - a.y) * ((s - a.x) / (b.x - a.x)) });
        }
        const size_t n = so.size();
        if (n < 3) continue;
        top.resize(n); bot.resize(n); ups.resize(n);
        for (size_t k = 0; k < n; ++k) {
            top[k] = place(d, f, so[k].x, so[k].y, m.top, &ups[k]) - origin;
            bot[k] = top[k] - ups[k] * (double)(m.top - m.bottom);
        }
        // The top: a fan (the outline is convex in (s, o), counter-clockwise seen from above).
        const unsigned int base = (unsigned int)out.pos.size();
        for (size_t k = 0; k < n; ++k) { out.pos.push_back(glm::vec3(top[k])); out.nrm.push_back(glm::vec3(ups[k])); }
        for (size_t k = 1; k + 1 < n; ++k) out.idx.insert(out.idx.end(), { base, base + (unsigned)k, base + (unsigned)k + 1 });
        if (m.flat()) continue;
        // Its sides, facing out (the right of each counter-clockwise edge).
        for (size_t k = 0; k < n; ++k) {
            const size_t j = (k + 1) % n;
            const glm::dvec3 nr = glm::cross(top[j] - top[k], ups[k]);
            const double ln = glm::length(nr);
            if (ln < 1e-9) continue;
            const glm::vec3 nf = glm::vec3(nr / ln);
            const unsigned int b = (unsigned int)out.pos.size();
            out.pos.push_back(glm::vec3(top[k])); out.pos.push_back(glm::vec3(bot[k]));
            out.pos.push_back(glm::vec3(bot[j])); out.pos.push_back(glm::vec3(top[j]));
            for (int q = 0; q < 4; ++q) out.nrm.push_back(nf);
            out.idx.insert(out.idx.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
        }
    }
}

// ── Chunks ──────────────────────────────────────────────────────────────────────────────────────────────────────────

// Gone without touching the scene (it may be gone first, at exit): the objects in it are the scene's now; the others
// (near meshes never shown) go with it.
PathPieces::~PathPieces() { release(); }

void PathPieces::release() {
    m_chunks.clear();
    m_bed.reset();
    m_bedShown = false;
    m_data.reset();
    m_frames.reset();
    m_scene = nullptr;
}

std::shared_ptr<Core::Scene::SceneObject> PathPieces::makeObject(const std::string& name, const glm::vec3& color) const {
    auto o = std::make_shared<Core::Scene::SceneObject>();
    o->name = name;
    o->type = "Prop";
    o->objectType = Tools::classifyObjectType(o->type);
    o->scale = glm::dvec3(1.0);
    o->color = glm::dvec3(color);
    o->meshRenderer = std::make_shared<Core::Components::MeshRendererComponent>();
    return o;
}

bool PathPieces::init(std::shared_ptr<const PathPiecesData> data, std::vector<PathFrame> frames, const std::string& name,
                      Core::Scene::SceneManager* scene) {
    clear();
    if (!data || data->S.size() < 2 || frames.size() < 2) return false;
    // The frames matched to the design's path points (by fraction of length, if the world gave another count).
    if (frames.size() != data->S.size()) {
        std::vector<double> W(frames.size(), 0.0);
        for (size_t i = 1; i < frames.size(); ++i) W[i] = W[i - 1] + glm::length(frames[i].center - frames[i - 1].center);
        std::vector<PathFrame> g(data->S.size());
        for (size_t i = 0; i < g.size(); ++i) {
            const double w = W.back() * (data->length() > 0.0 ? data->S[i] / data->length() : 0.0);
            size_t k = (size_t)(std::upper_bound(W.begin(), W.end(), w) - W.begin());
            k = std::clamp<size_t>(k, 1, W.size() - 1) - 1;
            const double u = W[k + 1] > W[k] ? std::clamp((w - W[k]) / (W[k + 1] - W[k]), 0.0, 1.0) : 0.0;
            g[i].center = glm::mix(frames[k].center, frames[k + 1].center, u);
            g[i].left = glm::normalize(glm::mix(frames[k].left, frames[k + 1].left, u));
            g[i].up = glm::normalize(glm::mix(frames[k].up, frames[k + 1].up, u));
        }
        frames = std::move(g);
    }
    m_data = std::move(data);
    m_frames = std::make_shared<const std::vector<PathFrame>>(std::move(frames));
    m_name = name;
    m_scene = scene;
    const PathPiecesData& d = *m_data;
    const std::vector<PathFrame>& f = *m_frames;
    glm::dvec3 pathCol(0.0);
    double pathArea = 0.0;
    // The chunks: runs of pieces whose middles fall in the same kChunkM of path.
    for (size_t i = 0; i < d.pieces.size();) {
        const auto key = (long)std::floor(0.5 * (d.pieces[i].s0 + d.pieces[i].s1) / kChunkM);
        size_t j = i;
        while (j < d.pieces.size() && (long)std::floor(0.5 * (d.pieces[j].s0 + d.pieces[j].s1) / kChunkM) == key) ++j;
        Chunk c;
        c.first = i; c.end = j;
        // Its middle and reach; its average colour (by area) and the bed's; the size of its smaller pieces.
        double s0 = 1e30, s1 = -1e30, oMax = 0.0, areaAll = 0.0, areaBed = 0.0;
        glm::dvec3 col(0.0), bed(0.0);   // (and the path's, below)
        std::vector<std::vector<double>> sides(d.mats.size());
        for (size_t k = i; k < j; ++k) {
            const auto& p = d.pieces[k];
            s0 = std::min(s0, (double)p.s0); s1 = std::max(s1, (double)p.s1);
            double a = 0.0, o0 = 1e30, o1 = -1e30;
            for (uint32_t q = 0; q < p.count; ++q) {
                const glm::vec2 u = d.verts[p.first + q], v = d.verts[p.first + (q + 1) % p.count];
                a += 0.5 * ((double)u.x * v.y - (double)v.x * u.y);
                o0 = std::min(o0, (double)u.y); o1 = std::max(o1, (double)u.y);
            }
            a = std::abs(a);
            oMax = std::max({ oMax, std::abs(o0), std::abs(o1) });
            const auto& m = d.mats[p.mat];
            if (m.flat()) { bed += glm::dvec3(m.color) * a; areaBed += a; }
            else { col += glm::dvec3(m.color) * a; areaAll += a; sides[p.mat].push_back(std::min((double)(p.s1 - p.s0), o1 - o0)); }
        }
        // The far colour: the pieces over the bed where they cover it, the bed in the rest.
        const double cover = areaBed > 0.0 ? std::min(1.0, areaAll / areaBed) : 1.0;
        const glm::dvec3 pc = areaAll > 0.0 ? col / areaAll : (areaBed > 0.0 ? bed / areaBed : glm::dvec3(0.7));
        const glm::dvec3 bc = areaBed > 0.0 ? bed / areaBed : pc;
        c.farColor = glm::vec3(pc * cover + bc * (1.0 - cover));
        pathCol += glm::dvec3(c.farColor) * std::max(areaBed, 1e-9); pathArea += std::max(areaBed, 1e-9);
        c.bedColor = glm::vec3(bc);
        c.minPieceM = 1e30;
        for (auto& v : sides) if (!v.empty()) { std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); c.minPieceM = std::min(c.minPieceM, v[v.size() / 2]); }
        if (c.minPieceM > 1e29) c.minPieceM = 1.0;
        const glm::dvec3 a = place(d, f, s0, 0.0, 0.0), b = place(d, f, s1, 0.0, 0.0), mid = place(d, f, 0.5 * (s0 + s1), 0.0, 0.0);
        c.center = mid;
        c.radius = std::max({ glm::length(a - mid), glm::length(b - mid) }) + oMax + 1.0;
        c.objs.push_back(nullptr);   // (the bed is the path's: `m_bed`)
        for (size_t mi = 0; mi < d.mats.size(); ++mi) {
            c.objs.push_back(d.mats[mi].flat() ? nullptr : makeObject(m_name + "#" + std::to_string(m_chunks.size()) + "/" + std::to_string(mi), d.mats[mi].color));
            if (c.objs.back()) c.objs.back()->position = mid;
        }
        c.inScene.assign(c.objs.size(), 0);
        m_chunks.push_back(std::move(c));
        i = j;
    }
    m_bed = makeObject(m_name + "/bed", glm::vec3(pathArea > 0.0 ? pathCol / pathArea : glm::dvec3(0.7)));
    m_bed->position = place(d, f, 0.5 * d.length(), 0.0, 0.0);
    return true;
}

void PathPieces::clear() {
    if (m_scene && m_bed && m_bedShown) m_scene->removeObject(m_bed->name);
    m_bed.reset();
    m_bedShown = false;
    if (m_scene)
        for (Chunk& c : m_chunks)
            for (size_t k = 0; k < c.objs.size(); ++k) if (c.objs[k] && c.inScene[k]) m_scene->removeObject(c.objs[k]->name);
    m_chunks.clear();
    m_data.reset();
    m_frames.reset();
    m_scene = nullptr;
}

size_t PathPieces::nearCount() const {
    size_t n = 0;
    for (const Chunk& c : m_chunks) n += c.nearShown ? 1 : 0;
    return n;
}

void PathPieces::update(const glm::dvec3& eye, double pxPerRadian, double& budgetMs) {
    if (!m_data || !m_frames) return;
    constexpr double kNearPx = 4.0;   // its pieces this many pixels across: drawn one by one
    auto data = m_data;
    auto frames = m_frames;
    const auto t0 = std::chrono::steady_clock::now();
    auto spent = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    // 13-12: the worker builds the WHOLE CPU half (vertices, clusters, radius: `Mesh::buildSimple`); here only the
    // buffers are made. Clustering a chunk — or a whole road's bed — on this thread was the hitches when flying.
    auto upload = [&](Core::Scene::SceneObject& o, Renderer::Mesh::SimpleCpu&& m) {
        if (m.index.empty()) { o.meshRenderer->releaseMesh(); return; }
        o.meshRenderer->setMesh(std::move(m));
    };
    auto cpuHalf = [](PathMesh&& m) { return Renderer::Mesh::buildSimple(m.pos, m.nrm, std::move(m.idx)); };
    // The bed: the whole path's, once.
    if (!m_bedShown && m_bed) {
        if (!m_bedJob.valid()) {
            const size_t n = data->pieces.size();
            const glm::dvec3 origin = m_bed->position;
            m_bedJob = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [data, frames, n, origin, cpuHalf] {
                PathMesh m; buildMesh(*data, *frames, 0, n, -1, origin, m); return cpuHalf(std::move(m));
            });
        } else if (budgetMs - spent() > 0.0 && m_bedJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            Renderer::Mesh::SimpleCpu bed = m_bedJob.get();
            const bool any = !bed.index.empty();
            upload(*m_bed, std::move(bed));
            if (m_scene && any) m_scene->addLoadedObject(m_bed);
            m_bedShown = true;
        }
    }
    for (size_t ci = 0; ci < m_chunks.size(); ++ci) {
        Chunk& c = m_chunks[ci];
        const double dist = std::max(1.0, glm::length(eye - c.center) - c.radius);
        const double px = pxPerRadian * c.minPieceM / dist;
        if (!c.near && px >= kNearPx) c.near = true;
        else if (c.near && px < kNearPx / 1.25) c.near = false;

        if (c.near && !c.nearShown) {
            if (!c.job.valid()) {
                const size_t a = c.first, b = c.end, nm = data->mats.size();
                const glm::dvec3 origin = c.center;
                c.job = Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [data, frames, a, b, nm, origin, cpuHalf] {
                    std::vector<Renderer::Mesh::SimpleCpu> out(nm);
                    for (size_t mi = 0; mi < nm; ++mi) {
                        if (data->mats[mi].flat()) continue;
                        PathMesh m; buildMesh(*data, *frames, a, b, (int)mi, origin, m);
                        out[mi] = cpuHalf(std::move(m));
                    }
                    return out;
                });
            } else if (budgetMs - spent() > 0.0 && c.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                std::vector<Renderer::Mesh::SimpleCpu> meshes = c.job.get();
                for (size_t mi = 0; mi < meshes.size(); ++mi) {
                    auto& o = c.objs[1 + mi];
                    if (!o) continue;
                    const bool any = !meshes[mi].index.empty();
                    upload(*o, std::move(meshes[mi]));
                    if (m_scene && !c.inScene[1 + mi] && any) { m_scene->addLoadedObject(o); c.inScene[1 + mi] = 1; }   // once
                }
                c.nearShown = true;
            }
        } else if (!c.near) {
            if (c.job.valid() && c.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) c.job.get();   // not wanted any more
            if (c.nearShown) {
                for (size_t mi = 1; mi < c.objs.size(); ++mi)
                    if (c.objs[mi]) c.objs[mi]->meshRenderer->releaseMesh();   // stays in the scene, drawn by nobody
                c.nearShown = false;
            }
        }
    }
    budgetMs -= spent();
}

} // namespace Haruka::World::Paths
