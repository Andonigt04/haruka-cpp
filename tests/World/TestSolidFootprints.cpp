// ================================================================================================
// NOTHING GROWS WHERE A SOLID STANDS (World/SolidFootprints.h), and what is a SHEET has no sky rim (meshSheetFraction).
// The shapes are hand-made: a wall, an arch, a house with no underside, a slab in the air, a turned box.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/Props/PropVolume.h"
#include "Haruka/World/SolidFootprints.h"

#include <chrono>
#include <cstdio>

namespace {
using Haruka::World::SolidFootprints;
struct M { std::vector<glm::vec3> p; std::vector<uint32_t> i; };
void block(M& m, glm::vec3 lo, glm::vec3 hi, bool underside = true) {
    const uint32_t b = (uint32_t)m.p.size();
    for (int i = 0; i < 8; ++i) m.p.push_back({ i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z });
    for (uint32_t t : { 0,2,1, 1,2,3, 4,5,6, 5,7,6, 2,6,3, 3,6,7, 0,4,2, 2,4,6, 1,3,5, 3,7,5 }) m.i.push_back(b + t);
    if (underside) for (uint32_t t : { 0,1,4, 1,5,4 }) m.i.push_back(b + t);
}
std::shared_ptr<const SolidFootprints::Snapshot> world(const M& m, double scale = 1.0) {
    const auto sh = std::make_shared<const SolidFootprints::Shape>(SolidFootprints::bakeShape(m.p, m.i));
    return SolidFootprints::build({ SolidFootprints::solidOf(SolidFootprints::Mesh{ "", glm::dvec3(1.0e8, 0.0, 0.0), glm::dmat3(1.0), scale }, sh) }, 1);
}
const glm::dvec3 kUp(0, 1, 0);
bool at(const std::shared_ptr<const SolidFootprints::Snapshot>& s, double x, double y, double z, double r = 0.0, double y0 = 0.0, double y1 = 1.0) {
    return s->blocked(glm::dvec3(1.0e8 + x, y, z), kUp, r, y0, y1);
}
} // namespace

static void test_solid_footprints()
{
    beginTest("nothing grows where a solid stands: wall, arch, open house, box");
    M arch; block(arch, { -4, -2, -1 }, { -2, 4, 1 }); block(arch, { 2, -2, -1 }, { 4, 4, 1 }); block(arch, { -4, 4, -1 }, { 4, 6, 1 });
    const auto a = world(arch);
    CHECK(at(a, -3, 0, 0) && at(a, 3, 0, 0.9), "under the pillars nothing grows");
    CHECK(!at(a, 0, 0, 0), "under the arch it does");
    CHECK(at(a, 0, 0, 0, 0.0, 0.0, 6.0), "but not a tree as tall as the arch");
    CHECK(!at(a, -3, 0, 2.0) && at(a, -3, 0, 2.0, 1.5), "2 m away: a plant fits, a trunk with its crown of 1.5 m does not");
    CHECK(!at(a, -3, 7, 0), "the ground over it (buried) grows");
    CHECK(at(world(arch, 2.0), -6, 0, 0) && !at(world(arch, 2.0), -3, 0, 0), "the scale of the object counts");

    M house; block(house, { -5, -0.5f, -5 }, { 5, 6, 5 }, false);
    CHECK(at(world(house), 0, 0, 0), "a house with no underside still covers its ground");
    M quay; block(quay, { -5, -3, -5 }, { 5, -0.05f, 5 });
    CHECK(at(world(quay), 0, 0, 0), "paving level with the ground counts");
    M roof; block(roof, { -5, 3, -5 }, { 5, 3.2f, 5 });
    CHECK(!at(world(roof), 0, 0, 0), "a slab in the air does not");

    const glm::dmat3 rot(glm::normalize(glm::dvec3(1, 0, 1)), kUp, glm::normalize(glm::dvec3(-1, 0, 1)));
    const auto b = SolidFootprints::build({ SolidFootprints::solidOf(SolidFootprints::Box{ { 0, 1, 0 }, { 3, 1, 0.2 }, rot }) }, 1);
    CHECK(b->blocked({ 1.8, 0, 1.8 }, kUp, 0, 0, 1) && !b->blocked({ 1.8, 0, -1.8 }, kUp, 0, 0, 1), "a turned wall of the player, along it and across");
    CHECK(!b->blocked({ 1.8, 0, 1.8 }, kUp, 0, 0, 1, false), "and it can be left out (the crown of a tree next to it)");

    // The cost of asking, with a city.
    std::vector<SolidFootprints::Solid> city;
    const auto sh = std::make_shared<const SolidFootprints::Shape>(SolidFootprints::bakeShape(arch.p, arch.i));
    for (int k = 0; k < 6000; ++k) city.push_back(SolidFootprints::solidOf(SolidFootprints::Mesh{ "", { (k % 80) * 15.0, 0.0, (k / 80) * 15.0 }, glm::dmat3(1.0), 1.0 }, sh));
    const auto t0 = std::chrono::steady_clock::now();
    const auto c = SolidFootprints::build(std::move(city), 1);
    const auto t1 = std::chrono::steady_clock::now();
    size_t hit = 0;
    for (int64_t k = 0; k < 100000; ++k) hit += c->blocked({ (k * 7919 % 12000) * 0.1, 0.0, (k * 104729 % 11000) * 0.1 }, kUp, 0.3, 0.0, 8.0);
    const auto t2 = std::chrono::steady_clock::now();
    std::vector<uint32_t> pack; SolidFootprints::packGpu(*c, { 600, 0, 500 }, kUp, 256.0, pack);
    const auto t3 = std::chrono::steady_clock::now();
    auto ms = [](auto x, auto y) { return std::chrono::duration<double, std::milli>(y - x).count(); };
    std::printf("    6000 solids: %.1f ms to build · %.0f ns per question (%zu of 100000 blocked) · %.1f ms and %.2f MB for the GPU\n",
                ms(t0, t1), ms(t1, t2) * 10.0, hit, ms(t2, t3), pack.size() * 4.0 / 1048576.0);
    CHECK(hit > 1000 && ms(t1, t2) < 1000.0, "asking is cheap");
}

static void test_mesh_sheet_fraction()
{
    beginTest("the sky rim is for volumes: grass is all sheets, a rock has none");
    using namespace Haruka::Tools::ProcGraph;
    for (float detail : { 1.0f, 0.45f }) {
        Graph g; TreeMeshData m;
        const int n = g.emplaceNode<TreeMeshNode>(7, 1.2f, 0.02f, 0.0f, 3, detail, TreeStyle::Grass);
        g.compile(); bakeTreeMesh(g, n, m);
        const float f = Haruka::World::Props::meshSheetFraction(m);
        std::printf("    grass at detail %.2f: %.3f\n", detail, f);
        CHECK(f > 0.99f, "every blade has its other side");
    }
    M b; block(b, { 0, 0, 0 }, { 1, 1, 1 });
    TreeMeshData m; m.positions = b.p; m.indices.assign(b.i.begin(), b.i.end());
    CHECK(Haruka::World::Props::meshSheetFraction(m) == 0.0f, "a closed solid has none");
}

HARUKA_REGISTER_TESTS(
    { "solid_footprints", test_solid_footprints },
    { "mesh_sheet_fraction", test_mesh_sheet_fraction });
