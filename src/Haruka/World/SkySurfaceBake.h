#pragma once
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace Haruka::World {

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  THE GROUND UNDER THE SKY BAKE: what the weather needs from each sky texel (humidity, temperature, sea share,
//  ground height), on the engine's equirect grid (`CloudPass` bakes the sky at 256 x 128, ~156 km a texel).
//
//  ⚠️ THE SEA IS A SHARE OF THE TEXEL, not one point. One sample per texel centre made every texel all sea or all
//  land, and since the convection (`convectionAt`) treats them very differently (cumulus over land by day, almost
//  none over sea) the coast came out as TEXEL STEPS: from orbit, blue patches with straight edges in the grey of the
//  land cumulus (Andoni 12-12, test `cloud_formation` §8). The texels on a coast (a neighbour with the other kind of
//  surface) are sampled `sub x sub` times and keep the share of sea and the mean ground; the rest keep their centre,
//  so the cost grows only with the length of the coasts (the whole field took ~25 ms on the render thread).
// ═══════════════════════════════════════════════════════════════════════════════════════════════

struct SurfacePoint {
    float humidity = 0.5f;
    float tempC    = 15.0f;
    float groundM  = 0.0f;   ///< ground height above sea level (m, >= 0)
    bool  sea      = false;
};

/// The direction from the planet centre of equirect texel coordinates (x, y in texels, may be fractional).
inline glm::dvec3 skyTexelDir(double x, double y, int W, int H) {
    const double kPi = 3.14159265358979323846;
    const double lat = (0.5 - y / H) * kPi;
    const double lon = (x / W - 0.5) * 2.0 * kPi;
    return glm::dvec3(std::cos(lat) * std::cos(lon), std::sin(lat), std::cos(lat) * std::sin(lon));
}

/// Fills the four fields (W x H each). `sample(dir)` returns the `SurfacePoint` of a direction from the planet centre.
/// `sub` = samples per side on coastal texels (1 = the old single point). Returns how many texels were coastal.
template <class Sample>
int bakeSurfaceFields(int W, int H, int sub, Sample&& sample,
                      std::vector<float>& humidity, std::vector<float>& tempC,
                      std::vector<float>& water, std::vector<float>& groundM) {
    const size_t n = (size_t)W * H;
    humidity.assign(n, 0.5f); tempC.assign(n, 15.0f); water.assign(n, 0.0f); groundM.assign(n, 0.0f);
    std::vector<unsigned char> sea(n, 0);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const SurfacePoint p = sample(skyTexelDir(x + 0.5, y + 0.5, W, H));
            const size_t i = (size_t)y * W + x;
            humidity[i] = p.humidity; tempC[i] = p.tempC; groundM[i] = std::max(p.groundM, 0.0f);
            sea[i] = p.sea ? 1 : 0; water[i] = p.sea ? 1.0f : 0.0f;
        }
    if (sub <= 1) return 0;
    int coastal = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const size_t i = (size_t)y * W + x;
            bool coast = false;
            for (int dy = -1; dy <= 1 && !coast; ++dy)
                for (int dx = -1; dx <= 1 && !coast; ++dx) {
                    const int yy = std::clamp(y + dy, 0, H - 1), xx = ((x + dx) % W + W) % W;   // longitude wraps
                    coast = sea[(size_t)yy * W + xx] != sea[i];
                }
            if (!coast) continue;
            ++coastal;
            float wSum = 0.0f, gSum = 0.0f;
            for (int j = 0; j < sub; ++j)
                for (int k = 0; k < sub; ++k) {
                    const SurfacePoint p = sample(skyTexelDir(x + (k + 0.5) / sub, y + (j + 0.5) / sub, W, H));
                    wSum += p.sea ? 1.0f : 0.0f;
                    gSum += std::max(p.groundM, 0.0f);
                }
            water[i]   = wSum / (float)(sub * sub);
            groundM[i] = gSum / (float)(sub * sub);
        }
    return coastal;
}

} // namespace Haruka::World
