#pragma once
/**
 * @file World/GroundStroke.h
 * @brief ONE CHANGE OF THE GROUND, as it is told to another machine: what `PlanetarySystem` does when somebody digs,
 *        fills, blasts or levels. The same few numbers give the same hole everywhere.
 */
#include <cstdint>
#include <functional>
#include <glm/glm.hpp>

namespace Haruka::World {

struct GroundStroke {
    /// The values travel and are stored by the server: never renumber them.
    enum class Op : uint8_t { Remove = 0, Add = 1, Crater = 7, Level = 100 };
    Op         op = Op::Remove;
    glm::dvec3 pos{0.0};      ///< centre (m, world)
    float      radiusM = 0.0f;
    float      amountM = 0.0f;   ///< Crater: depth · Level: target height over the base radius · Remove/Add: unused
};

/// Who shares the strokes of this player. It may round `s` to what it can send (so here and there are the same hole), and
/// returns the identity it travels with, or 0 = it is not shared.
using GroundShare = std::function<uint64_t(GroundStroke& s)>;

} // namespace Haruka::World
