#pragma once
/**
 * @file Network/DigSync.h
 * @brief THE GROUND, THE SAME FOR EVERYBODY. What this player digs is drawn at once and told to the server until it
 *        answers; what the server's logs bring (others' digging, or yours from another day) is applied in their order,
 *        each stroke once. A "no" takes the stroke back.
 *
 * Knows neither the socket nor the planet: both come in as functions, so it is tested without them.
 */
#include <cstdint>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "Haruka/Network/DigRecord.h"

namespace Haruka::Network {

class DigSync {
public:
    static constexpr double kChunkM  = 1000.0;   ///< the DGS chunk of this engine (`Units::KM`)
    static constexpr double kRetryS  = 2.0;
    static constexpr int    kTries   = 6;        ///< unanswered: nobody else has that hole, so neither do you

    struct Request { int32_t chunk[3]; float pos[3]; const uint8_t* data; uint16_t size; };
    using Send    = std::function<uint32_t(const Request&)>;   ///< → requestId, 0 = could not be sent yet
    using Apply   = std::function<void(const World::GroundStroke&, uint64_t id)>;
    using Retract = std::function<void(uint64_t id)>;

    /// This player has just dug: rounds `s` to the wire and returns its identity. It leaves with the next `pump`.
    uint64_t submit(World::GroundStroke& s);
    /// Sends what is waiting and gives up on what nobody answers.
    void pump(double nowS, const Send& send, const Retract& retract);
    /// The server's answer to `requestId`. @return false if it was not about digging.
    bool onAck(uint32_t requestId, bool accepted, const Retract& retract);
    /// A world object's payload. @return true if it is a log, of digging or not: it is nothing to draw.
    bool receive(const int32_t chunk[3], const uint8_t* data, size_t n);
    /// Applies what has arrived, at least one stroke and up to `budgetMs`. @return strokes applied.
    int  apply(double budgetMs, const Apply& apply);
    /// The ground was reloaded (another save): everything received has to be applied again.
    void groundReset();
    /// Another server, or none.
    void clear();
    /// Strokes the server did not accept since the last call: the game gives back what they moved.
    std::vector<uint64_t> takeRejected() { std::vector<uint64_t> o; o.swap(m_rejected); return o; }
    size_t pending() const { return m_pending.size(); }

private:
    struct Pending { uint64_t id; int32_t chunk[3]; float pos[3]; uint8_t data[sizeof(DGS::LogHead) + 4 + sizeof(DigRecord)];
                     std::vector<uint32_t> requests; double nextS = 0.0; int tries = 0; };
    struct Segment { std::vector<uint8_t> bytes; bool done = false; size_t next = 0; };
    struct Log     { int32_t chunk[3] = { 0, 0, 0 }; std::map<uint16_t, Segment> segments; };
    void drop(size_t i, const Retract& retract);

    std::vector<Pending>                m_pending;
    std::map<std::vector<int32_t>, Log> m_logs;      ///< chunk + key
    std::unordered_set<uint64_t>        m_applied;
    std::vector<uint64_t>               m_rejected;
    bool m_work = false;                             ///< something in `m_logs` is not applied yet
};

} // namespace Haruka::Network
