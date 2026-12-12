// ================================================================================================
// Tests of the POLAR FILTER (World/Terrain/PolarFilter.h): an equirect map made isotropic near the poles, as the
// elevation PNG is on load. One height at each pole, mid latitudes untouched, each row's mean kept, no seam.
// ================================================================================================
#include "Common/TestCommon.h"

#include "Haruka/World/Terrain/PolarFilter.h"

#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace {
void testPolarFilter() {
    beginTest("terrain_polar_filter");
    const int W = 2048, H = 1024;
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> d(0, 65535);
    std::vector<uint16_t> m((size_t)W * H * 4);
    for (auto& v : m) v = (uint16_t)d(rng);
    const std::vector<uint16_t> before = m;
    const int rows = Haruka::World::Terrain::polarIsotropicFilter(m.data(), W, H, 4);
    auto rowStats = [&](const std::vector<uint16_t>& a, int y, double& mean, double& var) {
        mean = 0.0; var = 0.0;
        for (int x = 0; x < W; ++x) mean += a[((size_t)y * W + x) * 4];
        mean /= W;
        for (int x = 0; x < W; ++x) { const double e = a[((size_t)y * W + x) * 4] - mean; var += e * e; }
        var /= W;
    };
    double m0, v0, m1, v1;
    rowStats(m, 0, m0, v0);
    rowStats(m, H - 1, m1, v1);
    CHECK(std::sqrt(v0) < 1.0 && std::sqrt(v1) < 1.0, "the pole rows are ONE height (whole-row average)");
    bool midSame = true;
    const int y70 = (int)((0.5 - 70.0 / 180.0) * H) + 2;   // just south of 70° N
    for (int y = y70; y < H - y70 && midSame; ++y)
        for (int x = 0; x < W; ++x) if (m[((size_t)y * W + x) * 4] != before[((size_t)y * W + x) * 4]) { midSame = false; break; }
    CHECK(midSame, "below ~70° nothing changes (mid-latitude detail kept)");
    bool meansKept = true;
    for (int y = 0; y < H && meansKept; ++y) { double a, va, b, vb; rowStats(m, y, a, va); rowStats(before, y, b, vb); meansKept = std::abs(a - b) < 1.0; }
    CHECK(meansKept, "each row keeps its mean");
    // No seam where it starts: the roughness (std along the row) falls smoothly with latitude, never jumps.
    double prev = -1.0, worstJump = 0.0;
    const int y85 = (int)((0.5 - 85.0 / 180.0) * H);   // past 85° the circles shrink fast: geometry, not a seam
    for (int y = H / 2; y >= y85; --y) {
        double a, va; rowStats(m, y, a, va);
        const double s = std::sqrt(va);
        if (prev > 0.0) worstJump = std::max(worstJump, (prev - s) / prev);
        prev = s;
    }
    std::printf("    %d rows filtered; worst drop of roughness between neighbour rows %.1f %%\n", rows, 100.0 * worstJump);
    CHECK(rows > 0 && rows < H / 4, "only the polar caps are filtered");
    CHECK(worstJump < 0.25, "no seam: the roughness falls gradually toward the pole");
}
} // namespace

HARUKA_REGISTER_TESTS({ "terrain_polar_filter", testPolarFilter });
