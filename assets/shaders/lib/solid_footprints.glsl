/**
 * @file solid_footprints.glsl
 * @brief WHERE A SOLID STANDS ON THE GROUND (a wall, a quay, a column, what the player builds): nothing grows there. Twin of
 *        `World/SolidFootprints::Snapshot::blocked` with radius 0; the layout is the one `SolidFootprints::packGpu` writes.
 *
 * Whoever includes this declares before: `layout(std430, binding = N) readonly buffer SolidFootprintsBuf { uint uSolids[]; };`
 *   [0] cells per side · [1] 1/cell · [2] half side (m) · [3] where the lists start · [4..6] east · [7] where the solids start
 *   [8..10] north · [11] how many · [16..] for each cell, where its list begins (relative to [3]), and one more
 *   solid, 16 words: 3 rows (metres from the anchor → its axes) · shape (0 = box) · box: half sides; shape: 1/scale
 *   shape: min x, min z, 1/cell, nx, nz, yMin, ySize, - · nx·nz spans (lo | hi << 16)
 */
#ifndef HARUKA_SOLID_FOOTPRINTS_GLSL
#define HARUKA_SOLID_FOOTPRINTS_GLSL

const float HARUKA_SOLID_SKIN_M = 0.15;   // = SolidFootprints::kSkinM

float harukaSolidF(uint i) { return uintBitsToFloat(uSolids[i]); }

/// Is there a solid on the ground point `p` (metres from the anchor), up to `h` metres above it? `up` = its vertical.
bool harukaSolidBlocks(vec3 p, vec3 up, float h) {
    const float inv = harukaSolidF(1u), halfM = harukaSolidF(2u);
    const vec3 e = vec3(harukaSolidF(4u), harukaSolidF(5u), harukaSolidF(6u)), n = vec3(harukaSolidF(8u), harukaSolidF(9u), harukaSolidF(10u));
    const ivec2 g = ivec2(floor((vec2(dot(p, e), dot(p, n)) + halfM) * inv));
    const int dim = int(uSolids[0]);
    if (any(lessThan(g, ivec2(0))) || any(greaterThanEqual(g, ivec2(dim)))) return false;
    const uint c = 16u + uint(g.y * dim + g.x), end = uSolids[c + 1u];
    for (uint k = uSolids[c]; k < end; ++k) {
        const uint s = uSolids[7] + uSolids[uSolids[3] + k] * 16u;
        vec3 l, d;
        for (uint r = 0u; r < 3u; ++r) {
            const vec3 row = vec3(harukaSolidF(s + r * 4u), harukaSolidF(s + r * 4u + 1u), harukaSolidF(s + r * 4u + 2u));
            l[r] = dot(row, p) + harukaSolidF(s + r * 4u + 3u);
            d[r] = dot(row, up);
        }
        const vec3 q = vec3(harukaSolidF(s + 13u), harukaSolidF(s + 14u), harukaSolidF(s + 15u));
        const uint sh = uSolids[s + 12u];
        if (sh == 0u) {   // a box: the plant as a vertical segment
            float t0 = -HARUKA_SOLID_SKIN_M, t1 = h;
            for (int i = 0; i < 3; ++i) {
                if (abs(d[i]) < 1e-6) { if (abs(l[i]) > q[i]) t1 = -1e9; continue; }
                const float a = (-q[i] - l[i]) / d[i], b = (q[i] - l[i]) / d[i];
                t0 = max(t0, min(a, b)); t1 = min(t1, max(a, b));
            }
            if (t0 <= t1) return true;
            continue;
        }
        const ivec2 m = ivec2(floor((l.xz - vec2(harukaSolidF(sh), harukaSolidF(sh + 1u))) * harukaSolidF(sh + 2u)));
        const int nx = int(uSolids[sh + 3u]);
        if (any(lessThan(m, ivec2(0))) || m.x >= nx || m.y >= int(uSolids[sh + 4u])) continue;
        const uint w = uSolids[sh + 8u + uint(m.y * nx + m.x)];
        const uint lo = w & 0xFFFFu, hi = w >> 16;
        if (lo > hi) continue;
        const vec2 y = harukaSolidF(sh + 5u) + harukaSolidF(sh + 6u) * vec2(lo, hi) / 65535.0;
        if (y.x < l.y + h * q.x && y.y > l.y - HARUKA_SOLID_SKIN_M * q.x) return true;
    }
    return false;
}

#endif // HARUKA_SOLID_FOOTPRINTS_GLSL
