// The dug ground, shared: client queue, order of arrival, refusals; and the rules module, which has to know about pits.
#include "Common/TestCommon.h"
#if defined(HARUKA_NETWORK)
#include "Haruka/Network/DigSync.h"
#include "include/dgs/game_module.h"
#include <dlfcn.h>
#include <string>

using namespace Haruka;
using Network::DigSync;
using Op = World::GroundStroke::Op;

namespace {
/// A zone in a few lines: accepts and appends.
struct FakeZone {
    std::vector<DGS::EntityTransfer> world;
    uint32_t next = 1;
    uint32_t take(const DigSync::Request& q) {
        DGS::EntityTransfer e{};
        e.chunkX = q.chunk[0]; e.chunkY = q.chunk[1]; e.chunkZ = q.chunk[2];
        e.state = DGS::STATE_WORLD_OWNED; e.dataSize = q.size;
        std::memcpy(e.data, q.data, q.size);
        DGS::appendToLog(world, e, false);
        return next++;
    }
    void tell(DigSync& c, size_t i) const { const auto& e = world[i]; const int32_t ch[3] = { e.chunkX, e.chunkY, e.chunkZ }; c.receive(ch, e.data, e.dataSize); }
};
}

void test_dig_sync() {
    beginTest("dug ground shared: one log, in order, once each");
    FakeZone zone;
    DigSync a, b;
    int retracted = 0;
    const DigSync::Retract undo = [&](uint64_t) { ++retracted; };
    const glm::dvec3 spot(6371234.5678901, -2345.25, 812.125);

    std::vector<uint64_t> ids; std::vector<glm::dvec3> where;
    for (int i = 0; i < 100; ++i) {
        World::GroundStroke s{ i % 3 ? Op::Remove : Op::Add, spot + glm::dvec3(0.1 * i, 0, 0), 0.25f, 0.0f };
        const glm::dvec3 asked = s.pos;
        ids.push_back(a.submit(s)); where.push_back(s.pos);
        if (i == 0) CHECK(ids[0] != 0 && glm::length(s.pos - asked) < 1e-4, "rounded to the wire: less than 0.1 mm");
    }
    a.pump(0.0, [&](const DigSync::Request& q) { return zone.take(q); }, undo);
    CHECK(zone.world.size() >= 3, "a hundred scoops are a few objects, not a hundred");
    for (uint32_t r = 1; r < zone.next; ++r) CHECK(a.onAck(r, true, undo), "its verdicts are recognised");
    CHECK(a.pending() == 0 && !a.onAck(9999, true, undo), "and the game's are left alone");

    // B hears the segments BACKWARDS: nothing until the first, then all in order.
    std::vector<uint64_t> got; std::vector<glm::dvec3> gotAt;
    const DigSync::Apply dig = [&](const World::GroundStroke& s, uint64_t id) { got.push_back(id); gotAt.push_back(s.pos); };
    for (size_t i = zone.world.size(); i-- > 1;) zone.tell(b, i);
    b.apply(1e9, dig);
    const size_t early = got.size();
    zone.tell(b, 0);
    b.apply(1e9, dig);
    CHECK(early == 0 || early < 100, "what follows waits for what came before");
    CHECK(got == ids && gotAt == where, "all, in the order they were dug, in exactly the same place");
    for (size_t i = 0; i < zone.world.size(); ++i) { zone.tell(a, i); zone.tell(b, i); }
    got.clear();
    CHECK(a.apply(1e9, dig) == 0 && b.apply(1e9, dig) == 0, "the periodic resend digs nothing, nor do mine when they return");
    b.groundReset();
    CHECK(b.apply(1e9, dig) == 100, "another save loaded: all of them again");
    b.groundReset(); got.clear();
    int frames = 0;
    while (b.apply(0.0, dig) > 0) ++frames;
    CHECK(frames == 100 && got.size() == 100, "with no time left it still advances one per frame");

    // Refused, and never answered.
    World::GroundStroke s{ Op::Crater, spot, 1.0f, 0.5f };
    const uint64_t no = a.submit(s);
    uint32_t req = 0;
    a.pump(100.0, [&](const DigSync::Request&) { return req = 5000; }, undo);
    CHECK(a.onAck(req, false, undo) && retracted == 1 && a.takeRejected() == std::vector<uint64_t>{ no }, "a no takes it back and tells the game");
    a.submit(s);
    int sent = 0;
    for (double t = 200.0; t < 400.0; t += 0.5) a.pump(t, [&](const DigSync::Request&) { ++sent; return 6000u + sent; }, undo);
    CHECK(sent == DigSync::kTries && retracted == 2 && a.pending() == 0, "silence is asked again a few times, and then it is a no");
    a.submit(s);
    for (double t = 500.0; t < 600.0; t += 0.5) a.pump(t, [&](const DigSync::Request&) { return 0u; }, undo);
    CHECK(a.pending() == 1 && retracted == 2, "without a zone yet, it waits");

    World::GroundStroke bad{ Op::Remove, spot, 500.0f, 0.0f };
    CHECK(a.submit(bad) == 0, "what does not fit the wire is not shared");
    const char* model = "assets/models/rock.glb";
    const int32_t ch[3] = { 0, 0, 0 };
    CHECK(!a.receive(ch, (const uint8_t*)model, strlen(model)), "a dropped item is not a log");
}

void test_dig_log_restore() {
    beginTest("dug ground: the stored log and the one opened meanwhile become one");
    FakeZone old, live;
    DigSync c;
    for (int i = 0; i < 40; ++i) { World::GroundStroke s{ Op::Remove, glm::dvec3(10.0 + i * 0.1, 10, 10), 0.25f, 0.0f }; c.submit(s); }
    c.pump(0.0, [&](const DigSync::Request& q) { return old.take(q); }, {});
    for (int i = 0; i < 3; ++i) { World::GroundStroke s{ Op::Remove, glm::dvec3(20.0 + i, 10, 10), 0.25f, 0.0f }; c.submit(s); }
    c.pump(0.0, [&](const DigSync::Request& q) { return live.take(q); }, {});
    for (const auto& e : old.world) if (!DGS::restoreLog(live.world, e)) live.world.push_back(e);
    size_t n = 0; DGS::LogView v;
    for (const auto& e : live.world) if (DGS::parseLog(e.data, e.dataSize, v)) n += v.count;
    CHECK(n == 43, "no scoop lost, none repeated");
}

void test_dig_rules() {
    beginTest("rules: whoever goes down into a dug pit is not thrown out");
#ifdef HARUKA_RULES_LIB
    void* h = dlopen(HARUKA_RULES_LIB, RTLD_NOW);
#else
    void* h = dlopen("libharuka_rules.so", RTLD_NOW);
#endif
    CHECK(h != nullptr, "rules module loaded");
    if (!h) return;
    auto entry = (const DGS::GameModule* (*)())dlsym(h, "dgs_game_module_v1");
    const DGS::GameModule* m = entry ? entry() : nullptr;
    CHECK(m != nullptr, "entry point");
    if (!m) { dlclose(h); return; }
    DGS::WorldQuery w{};
    const double R = 6371000.0;
    w.planetRadius = R; w.seed = 1; w.reliefStrength = 1.0f;
    w.chunkSizeX = w.chunkSizeY = w.chunkSizeZ = 1000.0f;
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    const glm::dvec3 side = glm::normalize(glm::cross(up, glm::dvec3(0, 1, 0)));
    const auto standsAt = [&](DGS::ZoneHandle z, const glm::dvec3& p) {
        DGS::EntityTransfer e{};
        int32_t* ch[3] = { &e.chunkX, &e.chunkY, &e.chunkZ };
        for (int i = 0; i < 3; ++i) { *ch[i] = (int32_t)std::floor(p[i] / 1000.0); e.pos[i] = (float)(p[i] - *ch[i] * 1000.0); }
        DGS::MoveSample s{}; s.now = &e; s.maxSpeed = 5.0f; s.dtSeconds = 1.0f / 60.0f;
        s.lastGX = (float)p.x; s.lastGY = (float)p.y; s.lastGZ = (float)p.z;
        return m->validateMove(z, &s, &w) == 1;
    };
    DigSync client;
    struct Blob { DGS::ActionHeader h; uint8_t d[DGS::kLogMaxBytes]; } blob{};
    uint16_t size = 0;
    const auto ask = [&](DGS::ZoneHandle z, const World::GroundStroke& want, uint16_t verb, uint8_t wrongCell = 0) {
        World::GroundStroke s = want;
        client.submit(s);
        int verdict = -1;
        client.pump(1e6, [&](const DigSync::Request& q) {
            blob.h = {}; blob.h.verb = verb; blob.h.amount = 1.0f;
            for (int i = 0; i < 3; ++i) blob.h.at[i] = (float)(q.chunk[i] * 1000.0 + q.pos[i]);
            std::memcpy(blob.d, q.data, q.size);
            blob.d[9] ^= wrongCell;
            size = (uint16_t)(sizeof(blob.h) + q.size);
            verdict = m->validateAction(z, 1u, (const uint8_t*)&blob, size, &w);
            return 1u;
        }, {});
        client.clear();
        return verdict;
    };
    DGS::ZoneHandle z = m->createZone(&w), z2 = m->createZone(&w);
    const glm::dvec3 bottom = up * (R - 8.0);
    CHECK(!standsAt(z, bottom), "8 m under untouched ground: noclip");
    for (int i = 0; i <= 8; ++i) CHECK(ask(z, { Op::Remove, up * (R - i), 1.5f, 0.0f }, DGS::ACT_APPEND) == 1, "the scoops of a shaft are accepted");
    CHECK(standsAt(z, bottom), "8 m down the shaft: legitimate");
    CHECK(!standsAt(z, up * (R - 20.0)), "under its bottom: noclip");
    CHECK(!standsAt(z, (up + side * (400.0 / R)) * (R - 8.0)), "and 400 m away too");
    CHECK(!standsAt(z2, bottom), "another zone knows nothing...");
    CHECK(m->validateAction(z2, 0u, (const uint8_t*)&blob, size, &w) == 1, "...until it is told");
    blob.h.verb = DGS::ACT_RESTORE;
    m->validateAction(z2, 0u, (const uint8_t*)&blob, size, &w);
    CHECK(standsAt(z2, bottom), "a restarted module is told what the world already had");
    CHECK(ask(z, { Op::Remove, up * R, 1.0f, 0.0f }, DGS::ACT_APPEND, 1) == 0, "writing in another cell's log: no");
    World::GroundStroke s{ Op::Remove, up * R, 1.0f, 0.0f };
    const auto c = Network::digCellOf(s.pos, 1000.0);
    Network::DigRecord r = Network::encodeDig(s, 1, c, 1000.0);
    World::GroundStroke out;
    CHECK(Network::decodeDig(r, c.chunk, 1000.0, out), "a sane record");
    r.radiusM = 1000.0f;                 CHECK(!Network::decodeDig(r, c.chunk, 1000.0, out), "nobody digs a kilometre at once");
    r.radiusM = NAN;                     CHECK(!Network::decodeDig(r, c.chunk, 1000.0, out), "nor NaN");
    r.radiusM = 1.0f; r.op = 42;         CHECK(!Network::decodeDig(r, c.chunk, 1000.0, out), "nor an unknown operation");
    m->destroyZone(z); m->destroyZone(z2);
    dlclose(h);
}

HARUKA_REGISTER_TESTS(
    { "dig_sync", test_dig_sync },
    { "dig_log_restore", test_dig_log_restore },
    { "dig_rules", test_dig_rules });
#endif
