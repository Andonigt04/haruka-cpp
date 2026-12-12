#pragma once
/**
 * @file PieceFile.h
 * @brief A model's PIECES as data, next to its mesh: `<model>.glb.pieces`. The loader bakes them (PieceBake.h: the
 * faces nobody sees go) and adds the result to the model in the materials of the `.glb` itself.
 *
 * Written by the plans editor (../haruka, `plans/plan_gltf.cpp`: walls laid in bricks, ashlar, voussoirs, their mortar
 * and plaster): every piece is kept, so what the game draws is the real build without its buried faces.
 *
 * FORMAT (little endian):
 *   "HKPIECE1"                                     8 bytes
 *   u32 materials;  per material: i32 glTF material index in the `.glb`, f32 tile (m per texture repeat)
 *   u32 pieces;     per piece:    u32 material, u32 k (corners per cap, ≥ 3), k × 3 f32 cap A, k × 3 f32 cap B
 * Positions in the `.glb`'s axes (glTF: +Y up), metres.
 *
 * GL-free.
 */
#include "Haruka/Game/Construction/PieceBake.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Haruka::Game::Construction {

struct PieceFile {
    struct Material { int gltfMaterial = -1; float tile = 1.0f; };
    std::vector<Material>  materials;
    std::vector<BakePiece> pieces;   ///< `tag` = index into `materials`
};

/// One material's share of a baked piece file: indexed, UVs already ÷ the material's tile.
struct BakedPart {
    int gltfMaterial = -1;
    std::vector<glm::vec3> positions, normals, tangents;
    std::vector<glm::vec2> uv;
    std::vector<uint32_t>  indices;
};
/// Bakes the file's pieces (PieceBake: no buried faces) and splits the result by material. `up`: +Y for glTF models.
std::vector<BakedPart> bakePieceFile(const PieceFile& f, const glm::dvec3& up, PieceBakeStats* stats = nullptr);

bool parsePieceFile(const uint8_t* data, size_t size, PieceFile& out, std::string& error);
bool readPieceFile(const std::string& path, PieceFile& out, std::string& error);
std::vector<uint8_t> writePieceFile(const PieceFile& f);

} // namespace Haruka::Game::Construction
