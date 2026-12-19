#pragma once
/**
 * @file Network/PlacedPiece.h
 * @brief A CONSTRUCTION PIECE IN THE WORLD FEED. The zone stores what the client asked for (`DGS::PlaceAction`: type and
 *        exact pose) as the payload of the entity, so a neighbour can rebuild it to the millimetre. The entity's own
 *        position cannot: it carries a yaw and no type.
 */
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "include/dgs/game_module.h"

namespace Haruka::Network {

/// A piece that appeared in the feed, or (`gone`) stopped being in it: removed, or out of the interest radius.
struct PlacedPiece {
    uint32_t   uuid = 0;
    bool       gone = false;
    uint16_t   typeId = 0;
    glm::dvec3 position{0.0};                 ///< centre of its box (m, world)
    glm::dquat orientation{1.0, 0.0, 0.0, 0.0};
};

/// Reads a world object's payload as a piece. A dropped item's payload is its model path, TEXT: it can have the same
/// length, but never the zero `pad` bytes.
inline bool parsePlacedPiece(const uint8_t* data, std::size_t n, PlacedPiece& out) {
    DGS::PlaceAction p{};
    if (!data || n != sizeof(p)) return false;
    std::memcpy(&p, data, sizeof(p));
    if (p.pad != 0) return false;
    for (double v : p.pos)  if (!std::isfinite(v)) return false;
    for (double v : p.quat) if (!std::isfinite(v)) return false;
    const glm::dquat q(p.quat[3], p.quat[0], p.quat[1], p.quat[2]);
    const double len = glm::length(q);
    if (!(len > 1e-9)) return false;
    out.typeId = p.typeId;
    out.position = glm::dvec3(p.pos[0], p.pos[1], p.pos[2]);
    out.orientation = q / len;
    return true;
}

} // namespace Haruka::Network
