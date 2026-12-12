#pragma once
/**
 * @file PolarFilter.h
 * @brief An EQUIRECTANGULAR map made isotropic near the poles: each row smoothed along the longitude so that its
 *        east-west detail is no finer than its north-south one.
 *
 * ⚠️ WHY. A rectangle wrapped on a sphere: a row of W texels covers the whole circle of its latitude, so near a pole
 * its texels are metres apart east-west while the rows stay ~2.4 km apart north-south (8192×4096 on the Earth). On an
 * isotropic mesh (the cube sphere) that reads as SPIKES running to the pole, and AT the pole the height depends on the
 * longitude (a jump). The data there is not real detail, it is the map's shape.
 *
 * HOW. Row y at latitude φ: one texel is cos φ as wide as it is tall, so 1/cos φ texels make a square. Each row gets a
 * box filter (wrapping) of width w = 1/cos φ − (`startRatio` − 1): none below the latitude where the ratio reaches
 * `startRatio` (70.5° for 3: the real detail of mid latitudes is kept), growing smoothly toward the pole; the two
 * polar rows are their whole-row mean (one height AT the pole). Row means are kept. Fractional widths are exact (prefix sums, linear ends).
 *
 * GL-free; tested by `terrain_polar_filter`.
 */
#include <algorithm>
#include <cmath>
#include <type_traits>
#include <vector>

namespace Haruka::World::Terrain {

/// `data[y * stride * W + x * stride]` (one channel of `stride`), W × H, row 0 = north. Returns the rows changed.
template <class T>
int polarIsotropicFilter(T* data, int W, int H, int stride = 1, double startRatio = 3.0, double scale = 1.0) {
    if (!data || W < 2 || H < 2) return 0;
    int changed = 0;
    std::vector<double> row((size_t)W), pre((size_t)W * 3 + 1);
    for (int y = 0; y < H; ++y) {
        const double lat = (0.5 - (y + 0.5) / H) * 3.14159265358979323846;
        const double c = std::cos(lat);
        const double ratio = c > 1e-12 ? 1.0 / c : 1e12;
        // The two polar rows (half a texel from the pole) are ONE value: the sampler clamps past them, so the pole
        // itself gets a single height whatever the longitude (no jump at the pole).
        const bool poleRow = y == 0 || y == H - 1;
        const double w = poleRow ? (double)W : std::min(ratio - (startRatio - 1.0), (double)W);   // box width in texels
        if (w <= 1.0 + 1e-9) continue;
        for (int x = 0; x < W; ++x) row[(size_t)x] = (double)data[((size_t)y * W + x) * stride] * scale;
        // Prefix sums over three copies of the row (wraps without branches).
        pre[0] = 0.0;
        for (int i = 0; i < 3 * W; ++i) pre[(size_t)i + 1] = pre[(size_t)i] + row[(size_t)(i % W)];
        auto F = [&](double s) {   // integral of the row (piecewise constant) from texel 0 of the first copy to s
            s = std::clamp(s, 0.0, 3.0 * W);
            const int i = std::min((int)std::floor(s), 3 * W - 1);
            return pre[(size_t)i] + row[(size_t)(i % W)] * (s - i);
        };
        for (int x = 0; x < W; ++x) {
            const double centre = W + x + 0.5;   // texel x of the middle copy
            const double v = (F(centre + 0.5 * w) - F(centre - 0.5 * w)) / w;
            if constexpr (std::is_integral_v<T>) data[((size_t)y * W + x) * stride] = (T)std::lround(v / scale);
            else data[((size_t)y * W + x) * stride] = (T)(v / scale);
        }
        ++changed;
    }
    return changed;
}

} // namespace Haruka::World::Terrain
