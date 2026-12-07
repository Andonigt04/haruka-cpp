// ================================================================================================
// Pattern nodes (ProcPattern.h) and periodic noise: what a tiling texture needs.
// CPU-only, header-only code.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <set>

#include "Haruka/Tools/ProcGraph/ProcGraph.h"
#include "Haruka/Tools/ProcGraph/ProcMath.h"
#include "Haruka/Tools/ProcGraph/ProcNoise.h"
#include "Haruka/Tools/ProcGraph/ProcPattern.h"
#include "Haruka/Tools/ProcGraph/ProcTexture.h"

using namespace Haruka::Tools::ProcGraph;

namespace {
// The largest difference of output `out` of `node` between (x, y) and (x + T, y), (x, y + T) over a grid of samples.
float seamError(Graph& g, int node, int out, float T) {
    float worst = 0.0f;
    for (int i = 0; i < 23; ++i)
        for (int j = 0; j < 23; ++j) {
            const float x = -1.3f * T + (float)i * T * 0.137f, y = 0.71f * T + (float)j * T * 0.119f;
            const float v = g.evaluate(node, out, x, y, 0).asFloat();
            worst = std::max(worst, std::abs(v - g.evaluate(node, out, x + T, y, 0).asFloat()));
            worst = std::max(worst, std::abs(v - g.evaluate(node, out, x, y + T, 0).asFloat()));
            worst = std::max(worst, std::abs(v - g.evaluate(node, out, x + 3.0f * T, y - 2.0f * T, 0).asFloat()));
        }
    return worst;
}
} // namespace

void test_procpattern_periodic_noise() {
    beginTest("procpattern_periodic_noise");
    // Off, the periodic Perlin IS perlin(): the planet bake and every existing graph are untouched.
    bool same = true;
    for (int i = 0; i < 400; ++i) {
        const float x = -37.1f + 0.731f * i, y = 11.9f - 0.377f * i, z = 0.25f * (i % 7);
        if (PerlinNode::perlinPeriodic(x, y, z, 5, 0, 0) != PerlinNode::perlin(x, y, z, 5)) same = false;
    }
    CHECK(same, "perlinPeriodic with no period == perlin, bit for bit");
    Graph g0;
    const int plain = g0.emplaceNode<PerlinNode>(3, 7.0f);
    CHECK(g0.compile(), "compiles");
    // (Its seed is the constructor's plus its Seed input's, whose default is the same: 3 + 3.)
    CHECK(g0.evaluate(plain, 0, 12.3f, 4.5f, 0).asFloat() == PerlinNode::perlin(12.3f / 7.0f, 4.5f / 7.0f, 0.0f, 6), "Perlin node without period: as before");

    const float T = 256.0f;
    Graph g;
    const int per = g.emplaceNode<PerlinNode>(3, 30.0f, T);   // 30 → 8.53 cells: fitted to 9
    const int fbm = g.emplaceNode<FBMNode>(5, 2.0f, 0.5f, FBMNode::Mode::Sum, 2);
    static_cast<FBMNode*>(g.node(fbm))->setNoiseFn(PerlinNode::perlin);
    static_cast<FBMNode*>(g.node(fbm))->setPeriodic(T, PerlinNode::perlinPeriodic);
    const int vor = g.emplaceNode<VoronoiNode>(4, 40.0f, VoronoiNode::Metric::Euclidean, VoronoiNode::Output::F1, T);
    const int edge = g.emplaceNode<VoronoiEdgeNode>(6, 25.0f, VoronoiNode::Metric::Euclidean, T);
    static_cast<FBMNode*>(g.node(fbm))->setScale(1.0f / 32.0f);   // a frequency: 1/32 per unit
    CHECK(g.compile(), "compiles");
    CHECK(seamError(g, per, 0, T) < 1e-4f, "Perlin with a period: no seam");
    CHECK(seamError(g, fbm, 0, T) < 1e-4f, "FBM with a period: no seam, every octave");
    CHECK(seamError(g, vor, 0, T) < 1e-4f && seamError(g, vor, 1, T) < 1e-6f, "Voronoi with a period: distance and cell");
    CHECK(seamError(g, edge, 0, T) < 1e-4f, "Voronoi edge with a period");
    // And it is still noise (not a constant).
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 64; ++i) { const float v = g.evaluate(per, 0, i * 3.7f, i * 2.3f, 0).asFloat(); lo = std::min(lo, v); hi = std::max(hi, v); }
    CHECK(hi - lo > 0.3f, "periodic Perlin still varies");
}

void test_procpattern_bricks() {
    beginTest("procpattern_bricks");
    Graph g;
    const int b = g.emplaceNode<BricksNode>(64.0f, 32.0f, 0.5f, 0.0f, 2.0f, 0.0f, 1);
    CHECK(g.compile(), "compiles");
    auto mask = [&](float x, float y) { return g.evaluate(b, 0, x, y, 0).asFloat(); };
    CHECK(mask(32, 16) == 1.0f && mask(0.5f, 16) == 0.0f && mask(32, 0.5f) == 0.0f, "face 1, joints 0 (row 0: joints at x = 0, 64…)");
    CHECK(mask(32.5f, 48) == 0.0f && mask(0.5f, 48) == 1.0f, "running bond: row 1 shifted half a brick");
    CHECK(std::abs(g.evaluate(b, 2, 16, 8, 0).asFloat() - 0.25f) < 1e-6f && std::abs(g.evaluate(b, 3, 16, 8, 0).asFloat() - 0.25f) < 1e-6f, "U, V across the brick");
    CHECK(g.evaluate(b, 1, 10, 10, 0).asFloat() == g.evaluate(b, 1, 50, 20, 0).asFloat() &&
          g.evaluate(b, 1, 10, 10, 0).asFloat() != g.evaluate(b, 1, 70, 10, 0).asFloat(), "Cell: one value per brick");

    Graph gb;
    const int bev = gb.emplaceNode<BricksNode>(64.0f, 32.0f, 0.5f, 0.0f, 2.0f, 4.0f, 1);
    gb.compile();
    const float m3 = gb.evaluate(bev, 0, 32, 3.0f, 0).asFloat();
    CHECK(std::abs(m3 - 0.5f) < 1e-6f, "bevel: half-way 2 units past the joint's edge");

    // Periodic: 60 × 30 in 256 → 4 × 9 pieces of 64 × 28.44; seamless; 36 distinct pieces.
    const float T = 256.0f;
    Graph gp;
    const int p = gp.emplaceNode<BricksNode>(60.0f, 30.0f, 0.5f, 0.3f, 2.0f, 2.0f, 9, T);
    gp.compile();
    bool seamless = true;
    for (int o = 0; o < 5; ++o) if (seamError(gp, p, o, T) > 1e-3f) seamless = false;
    CHECK(seamless, "with a period every output repeats (even with jitter)");
    std::set<float> cells;
    for (int i = 0; i < 64; ++i) for (int j = 0; j < 64; ++j) cells.insert(gp.evaluate(p, 1, i * 4.0f + 1.0f, j * 4.0f + 1.0f, 0).asFloat());
    CHECK(cells.size() == 36, "4 × 9 pieces fill the period");
}

void test_procpattern_glyphs() {
    beginTest("procpattern_glyphs");
    Graph g;
    const int none = g.emplaceNode<GlyphsNode>(32.0f, 0.0f, 4, 0.1f, 3);
    const int all = g.emplaceNode<GlyphsNode>(32.0f, 1.0f, 4, 0.1f, 3);
    const int twin = g.emplaceNode<GlyphsNode>(32.0f, 1.0f, 4, 0.1f, 3);
    CHECK(g.compile(), "compiles");
    int inkNone = 0, inkAll = 0, cellsWithInk = 0, differ = 0;
    for (int ci = 0; ci < 8; ++ci)
        for (int cj = 0; cj < 8; ++cj) {
            int here = 0;
            for (int i = 0; i < 16; ++i)
                for (int j = 0; j < 16; ++j) {
                    const float x = ci * 32.0f + i * 2.0f + 1.0f, y = cj * 32.0f + j * 2.0f + 1.0f;
                    if (g.evaluate(none, 0, x, y, 0).asFloat() > 0.5f) ++inkNone;
                    const float a = g.evaluate(all, 0, x, y, 0).asFloat();
                    if (a > 0.5f) { ++inkAll; ++here; }
                    if (a != g.evaluate(twin, 0, x, y, 0).asFloat()) ++differ;
                }
            if (here > 0) ++cellsWithInk;
        }
    CHECK(inkNone == 0, "density 0: no marks");
    CHECK(cellsWithInk == 64, "density 1: a glyph in every cell");
    const float cover = inkAll / (64.0f * 256.0f);
    CHECK(cover > 0.03f && cover < 0.4f, "strokes, not blots (ink covers 3–40 % of a cell)");
    CHECK(differ == 0, "deterministic");
    // Inside the cell's margin: nothing on the cell borders (the glyphs never touch).
    bool border = false;
    for (int i = 0; i < 64; ++i) if (g.evaluate(all, 0, 32.0f * (i % 8) + 0.5f, i * 4.0f + 0.5f, 0).asFloat() > 0.0f) border = true;
    CHECK(!border, "no ink on the cell borders");
    Graph gp;
    const int p = gp.emplaceNode<GlyphsNode>(30.0f, 0.6f, 5, 0.12f, 4, 256.0f);
    gp.compile();
    CHECK(seamError(gp, p, 0, 256.0f) < 1e-3f && seamError(gp, p, 1, 256.0f) < 1e-6f, "with a period: seamless");
}

void test_procpattern_ramp_rgb() {
    beginTest("procpattern_ramp_rgb");
    Graph g;
    const int f = g.emplaceNode<ConstNode>(0.25f);
    const int r = g.emplaceNode<ColorRampRGBNode>(std::vector<ColorStopRGB>{ { 1.0f, 0, 0, 1 }, { 0.0f, 1, 0, 0 } });
    g.connect(f, 0, r, 0);
    CHECK(g.compile(), "compiles");
    const Value v = g.evaluate(r, 0, 0, 0, 0);
    CHECK(v.type == DataType::Vec3 && std::abs(v.data[0] - 0.75f) < 1e-6f && v.data[1] == 0.0f && std::abs(v.data[2] - 0.25f) < 1e-6f,
          "a quarter of the way from red to blue (stops sorted)");
    Graph g2;
    const int big = g2.emplaceNode<ConstNode>(7.0f);
    const int r2 = g2.emplaceNode<ColorRampRGBNode>(std::vector<ColorStopRGB>{ { 0.2f, 0.1f, 0.2f, 0.3f }, { 0.6f, 0.9f, 0.8f, 0.7f } });
    g2.connect(big, 0, r2, 0);
    g2.compile();
    const Value c = g2.evaluate(r2, 0, 0, 0, 0);
    CHECK(c.data[0] == 0.9f && c.data[1] == 0.8f && c.data[2] == 0.7f, "past the last stop: its colour");
    // Baked: a colour texture is opaque when the alpha channel is not read (channelMapping[3] = −1).
    const int cmap[4] = { 0, 1, 2, -1 };
    const RGBAImage img = evaluateToRGBA(g, r, 0, 4, 4, 0, 0, 1, cmap);
    CHECK(img.pixels[3] == 255 && img.pixels[0] == (uint8_t)(0.75f * 255.0f), "baked RGB, opaque");
}

HARUKA_REGISTER_TESTS(
    { "procpattern_periodic_noise", test_procpattern_periodic_noise },
    { "procpattern_bricks", test_procpattern_bricks },
    { "procpattern_glyphs", test_procpattern_glyphs },
    { "procpattern_ramp_rgb", test_procpattern_ramp_rgb });
