#pragma once
/**
 * @file Network/DigRecord.h
 * @brief A `GroundStroke` ON THE WIRE: 32 bytes, one record of the DGS log (log_entity.h) of the 125 m cell it falls in.
 *        Client and rules module read it with this same code.
 */
#include <algorithm>
#include <cmath>
#include <cstring>
#include "Haruka/World/GroundStroke.h"
#include "include/dgs/log_entity.h"

namespace Haruka::Network {

struct DigRecord {
    uint64_t id = 0;
    float    pos[3] = { 0, 0, 0 };   ///< from the corner of the DGS chunk
    float    radiusM = 0.0f;
    float    amountM = 0.0f;
    uint8_t  op = 0;
    uint8_t  pad[3] = { 0, 0, 0 };
};
static_assert(sizeof(DigRecord) == 32, "wire format");

/// Where a stroke is logged: the DGS chunk and one of its 8×8×8 cells.
struct DigCell { int32_t chunk[3] = { 0, 0, 0 }; uint8_t cell[3] = { 0, 0, 0 }; };

constexpr int    kDigCells      = 8;
constexpr double kDigMaxRadiusM = 64.0;    ///< nothing in the game moves more ground at once
constexpr double kDigMaxLevelM  = 2.0e4;

inline DigCell digCellOf(const glm::dvec3& p, double chunkM) {
    DigCell c;
    for (int i = 0; i < 3; ++i) {
        c.chunk[i] = (int32_t)std::floor(p[i] / chunkM);
        c.cell[i]  = (uint8_t)std::clamp((int)std::floor((p[i] - c.chunk[i] * chunkM) / (chunkM / kDigCells)), 0, kDigCells - 1);
    }
    return c;
}

inline DigRecord encodeDig(const World::GroundStroke& s, uint64_t id, const DigCell& c, double chunkM) {
    DigRecord r;
    r.id = id;
    for (int i = 0; i < 3; ++i) r.pos[i] = (float)(s.pos[i] - c.chunk[i] * chunkM);
    r.radiusM = s.radiusM; r.amountM = s.amountM; r.op = (uint8_t)s.op;
    return r;
}

/// The stroke, or false if it is not one that a legitimate client can give.
inline bool decodeDig(const DigRecord& r, const int32_t chunk[3], double chunkM, World::GroundStroke& s) {
    using Op = World::GroundStroke::Op;
    if (r.id == 0 || !std::isfinite(r.radiusM) || !(r.radiusM > 0.0f) || r.radiusM > kDigMaxRadiusM || !std::isfinite(r.amountM)) return false;
    for (float v : r.pos) if (!std::isfinite(v) || v < -1.0f || v > chunkM + 1.0) return false;
    s.op = (Op)r.op;
    switch (s.op) {
        case Op::Remove: case Op::Add: break;
        case Op::Crater: if (!(r.amountM > 0.0f) || r.amountM > kDigMaxRadiusM) return false; break;
        case Op::Level:  if (std::fabs(r.amountM) > kDigMaxLevelM) return false; break;
        default: return false;
    }
    for (int i = 0; i < 3; ++i) s.pos[i] = chunk[i] * chunkM + (double)r.pos[i];
    s.radiusM = r.radiusM; s.amountM = r.amountM;
    return true;
}

/// Is this DGS log one of dug ground? Its key is 'G' + the cell.
inline bool isDigLog(const DGS::LogView& v) { return v.head.keyLen == 4 && v.key[0] == 'G' && v.head.recLen == sizeof(DigRecord); }

} // namespace Haruka::Network
