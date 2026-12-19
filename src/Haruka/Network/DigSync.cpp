// Nothing here without the network, like EntitySync.cpp: the DGS headers only exist with HARUKA_NETWORK.
#ifdef HARUKA_NETWORK
#include "Haruka/Network/DigSync.h"

#include <chrono>
#include <random>

namespace Haruka::Network {

uint64_t DigSync::submit(World::GroundStroke& s) {
    static std::mt19937_64 rng = [] { std::random_device d; return std::mt19937_64(((uint64_t)d() << 32) ^ d()); }();
    uint64_t id = 0;
    while (id == 0) id = rng();
    const DigCell c = digCellOf(s.pos, kChunkM);
    const DigRecord r = encodeDig(s, id, c, kChunkM);
    if (!decodeDig(r, c.chunk, kChunkM, s)) return 0;   // and from here on it is what the others will have

    Pending p;
    p.id = id;
    for (int i = 0; i < 3; ++i) {
        p.chunk[i] = c.chunk[i];
        // The CENTRE of the cell, not the hole: all the segments of a log must come in and out of sight together.
        p.pos[i] = (float)((c.cell[i] + 0.5) * kChunkM / kDigCells);
    }
    const DGS::LogHead h{ DGS::kLogMagic, 4, (uint8_t)sizeof(DigRecord), 0, 0 };
    const uint8_t key[4] = { 'G', c.cell[0], c.cell[1], c.cell[2] };
    std::memcpy(p.data, &h, sizeof(h));
    std::memcpy(p.data + sizeof(h), key, 4);
    std::memcpy(p.data + sizeof(h) + 4, &r, sizeof(r));
    m_pending.push_back(std::move(p));
    m_applied.insert(id);
    return id;
}

void DigSync::drop(size_t i, const Retract& retract) {
    const uint64_t id = m_pending[i].id;
    m_pending.erase(m_pending.begin() + (std::ptrdiff_t)i);
    m_applied.erase(id);
    m_rejected.push_back(id);
    if (retract) retract(id);
}

void DigSync::pump(double nowS, const Send& send, const Retract& retract) {
    for (size_t i = 0; i < m_pending.size();) {
        Pending& p = m_pending[i];
        if (nowS < p.nextS) { ++i; continue; }
        if (p.tries >= kTries) { drop(i, retract); continue; }
        Request q{ { p.chunk[0], p.chunk[1], p.chunk[2] }, { p.pos[0], p.pos[1], p.pos[2] }, p.data, (uint16_t)sizeof(p.data) };
        if (const uint32_t req = send(q)) { p.requests.push_back(req); ++p.tries; }
        p.nextS = nowS + kRetryS;
        ++i;
    }
}

bool DigSync::onAck(uint32_t requestId, bool accepted, const Retract& retract) {
    for (size_t i = 0; i < m_pending.size(); ++i) {
        const auto& rq = m_pending[i].requests;
        if (std::find(rq.begin(), rq.end(), requestId) == rq.end()) continue;
        if (accepted) m_pending.erase(m_pending.begin() + (std::ptrdiff_t)i);
        else drop(i, retract);
        return true;
    }
    return false;
}

bool DigSync::receive(const int32_t chunk[3], const uint8_t* data, size_t n) {
    DGS::LogView v;
    if (!DGS::parseLog(data, n, v)) return false;
    if (!isDigLog(v)) return true;
    std::vector<int32_t> key{ chunk[0], chunk[1], chunk[2], v.key[1], v.key[2], v.key[3] };
    Log& log = m_logs[key];
    for (int i = 0; i < 3; ++i) log.chunk[i] = chunk[i];
    Segment& s = log.segments[v.head.segment];
    // The same log comes back every few seconds. Segments only grow, so a shorter one is an old datagram.
    if (n < s.bytes.size() || (n == s.bytes.size() && std::memcmp(s.bytes.data(), data, n) == 0)) return true;
    s.bytes.assign(data, data + n);
    s.done = false; s.next = 0;   // from the start: a merge on the server may have put records in front. `m_applied` skips the rest
    m_work = true;
    return true;
}

int DigSync::apply(double budgetMs, const Apply& apply) {
    if (!m_work) return 0;
    const auto t0 = std::chrono::steady_clock::now();
    int done = 0;
    for (auto& [key, log] : m_logs) {
        uint16_t expected = 0;
        for (auto& [seg, s] : log.segments) {
            // IN ORDER: a hole filled later must not be filled first and dug afterwards.
            if (seg != expected) break;   // the one it lacks will wake this up
            ++expected;
            if (s.done) continue;
            DGS::LogView v;
            if (!DGS::parseLog(s.bytes.data(), s.bytes.size(), v)) { s.done = true; continue; }
            while (s.next < v.count) {
                if (done > 0 && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() >= budgetMs) return done;
                DigRecord r;
                std::memcpy(&r, v.record(s.next++), sizeof(r));
                World::GroundStroke g;
                if (!decodeDig(r, log.chunk, kChunkM, g) || !m_applied.insert(r.id).second) continue;
                apply(g, r.id);
                ++done;
            }
            s.done = true;
        }
    }
    m_work = false;
    return done;
}

void DigSync::groundReset() {
    m_applied.clear();
    for (const Pending& p : m_pending) m_applied.insert(p.id);
    for (auto& [k, log] : m_logs) for (auto& [n, s] : log.segments) { s.done = false; s.next = 0; m_work = true; }
}

void DigSync::clear() {
    m_pending.clear(); m_logs.clear(); m_applied.clear(); m_rejected.clear();
    m_work = false;
}

} // namespace Haruka::Network
#endif // HARUKA_NETWORK
