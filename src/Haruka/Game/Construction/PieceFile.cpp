#include "Haruka/Game/Construction/PieceFile.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace Haruka::Game::Construction {

namespace {
const char kMagic[8] = { 'H', 'K', 'P', 'I', 'E', 'C', 'E', '1' };

struct Reader {
    const uint8_t* p; size_t n, at = 0;
    template <class T> bool get(T& v) {
        if (n - at < sizeof(T)) return false;
        std::memcpy(&v, p + at, sizeof(T));
        at += sizeof(T);
        return true;
    }
};
template <class T> void put(std::vector<uint8_t>& out, const T& v) {
    const uint8_t* b = (const uint8_t*)&v;
    out.insert(out.end(), b, b + sizeof(T));
}
} // namespace

bool parsePieceFile(const uint8_t* data, size_t size, PieceFile& out, std::string& error) {
    out = PieceFile{};
    if (size < 8 || std::memcmp(data, kMagic, 8) != 0) { error = "not a piece file"; return false; }
    Reader r{ data, size, 8 };
    uint32_t nm = 0;
    if (!r.get(nm) || nm > (size - r.at) / 8) { error = "truncated (materials)"; return false; }
    out.materials.resize(nm);
    for (PieceFile::Material& m : out.materials)
        if (!r.get(m.gltfMaterial) || !r.get(m.tile)) { error = "truncated (materials)"; return false; }
    uint32_t np = 0;
    if (!r.get(np) || np > (size - r.at) / 8) { error = "truncated (pieces)"; return false; }
    out.pieces.reserve(np);
    for (uint32_t i = 0; i < np; ++i) {
        uint32_t mat = 0, k = 0;
        if (!r.get(mat) || !r.get(k)) { error = "truncated (piece)"; return false; }
        if (mat >= nm) { error = "piece with an unknown material"; return false; }
        if (k < 3 || k > (size - r.at) / 24) { error = "piece with a bad corner count"; return false; }
        BakePiece p;
        p.tag = mat;
        p.capA.resize(k); p.capB.resize(k);
        for (int c = 0; c < 2; ++c)
            for (glm::dvec3& q : c ? p.capB : p.capA) {
                float x, y, z;
                if (!r.get(x) || !r.get(y) || !r.get(z)) { error = "truncated (corners)"; return false; }
                q = glm::dvec3(x, y, z);
            }
        out.pieces.push_back(std::move(p));
    }
    if (r.at != size) { error = "trailing bytes"; return false; }
    return true;
}

std::vector<BakedPart> bakePieceFile(const PieceFile& f, const glm::dvec3& up, PieceBakeStats* stats) {
    PieceBakeOptions o;
    o.up = up;
    BakedMesh b;
    const PieceBakeStats st = bakePieces(f.pieces, b, o);
    if (stats) *stats = st;
    std::vector<BakedPart> parts(f.materials.size());
    std::vector<int64_t> remap(b.positions.size(), -1);   // a face's vertices belong to one piece, so to one part
    for (size_t t = 0; t + 2 < b.indices.size(); t += 3) {
        const uint32_t mat = f.pieces[b.piece[b.indices[t]]].tag;
        BakedPart& p = parts[mat];
        const float tile = f.materials[mat].tile > 1e-6f ? f.materials[mat].tile : 1.0f;
        for (int k = 0; k < 3; ++k) {
            const uint32_t i = b.indices[t + (size_t)k];
            if (remap[i] < 0) {
                remap[i] = (int64_t)p.positions.size();
                p.positions.push_back(b.positions[i]);
                p.normals.push_back(b.normals[i]);
                p.tangents.push_back(b.tangents[i]);
                p.uv.push_back(b.uv[i] / tile);
            }
            p.indices.push_back((uint32_t)remap[i]);
        }
    }
    for (size_t m = 0; m < parts.size(); ++m) parts[m].gltfMaterial = f.materials[m].gltfMaterial;
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const BakedPart& p) { return p.indices.empty(); }), parts.end());
    return parts;
}

bool readPieceFile(const std::string& path, PieceFile& out, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { error = "cannot open " + path; return false; }
    const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return parsePieceFile(b.data(), b.size(), out, error);
}

std::vector<uint8_t> writePieceFile(const PieceFile& f) {
    std::vector<uint8_t> out(kMagic, kMagic + 8);
    put(out, (uint32_t)f.materials.size());
    for (const PieceFile::Material& m : f.materials) { put(out, m.gltfMaterial); put(out, m.tile); }
    put(out, (uint32_t)f.pieces.size());
    for (const BakePiece& p : f.pieces) {
        put(out, p.tag);
        put(out, (uint32_t)p.capA.size());
        for (int c = 0; c < 2; ++c)
            for (const glm::dvec3& q : c ? p.capB : p.capA) { put(out, (float)q.x); put(out, (float)q.y); put(out, (float)q.z); }
    }
    return out;
}

} // namespace Haruka::Game::Construction
