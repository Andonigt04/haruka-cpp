#pragma once
/**
 * @file PieceMesh.h
 * @brief LA MALLA DE UN TROZO: la del prototipo del que salió, recortada por los planos de su rotura y TAPADA en cada
 *        corte (la cara interior: la madera del tocón, la piedra de dentro). Pura y en CPU: se hace una vez por trozo.
 *
 * Una sola regla para madera y roca: un trozo es la malla original ∩ unos semiespacios.
 *  · Madera (`WoodPiece`): se quedan las partes del esqueleto que tiene el trozo, y cada tramo parcial se recorta por
 *    los planos perpendiculares a su eje en t0 y t1, solo en los triángulos de ESA parte.
 *  · Roca (`ConvexPiece`): todos sus planos, en todos los triángulos (los de la envolvente inicial no tocan la malla).
 * La tapa de cada plano sale de los puntos donde el plano corta la CORTEZA (materialId 0; el follaje se recorta sin
 * tapa): su envolvente convexa en el plano, recortada a su vez por los demás planos que le tocan.
 */
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Tools/ProcGraph/TreeMesh.h"
#include "Haruka/World/Materials/Fracture.h"

namespace Haruka::World::Props {

/** @brief Semiespacio que se QUEDA: n·x ≤ d. `partId` ≥ 0 = solo para los triángulos de esa parte; -1 = para todos. */
struct ClipPlane { glm::dvec3 n{0.0, 1.0, 0.0}; double d = 0.0; int partId = -1; };

/** @brief Recorta `src` (escalada por `scale`, el marco del trozo) y tapa los cortes con `capColor`. `keepParts`
 *  vacío = todas las partes. */
Haruka::Tools::ProcGraph::TreeMeshData slicePieceMesh(const Haruka::Tools::ProcGraph::TreeMeshData& src, const glm::vec3& scale,
                                                      const std::vector<int>& keepParts, const std::vector<ClipPlane>& planes,
                                                      const glm::vec3& capColor);

/// Los planos y partes de un trozo de madera / de roca, en su marco.
void woodPieceClip(const Materials::WoodPiece& w, std::vector<int>& keepParts, std::vector<ClipPlane>& planes);
void rockPieceClip(const Materials::ConvexPiece& r, std::vector<ClipPlane>& planes);

} // namespace Haruka::World::Props
