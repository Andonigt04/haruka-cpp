/**
 * @file instance_lod.glsl
 * @brief OPACITY of an instance by its RANK in a nested scatter, per frame on the GPU. Never its size: far away there are
 *        fewer props, always the same ones, each at its place and at its real size.
 *
 * Each instance carries a KIND and a RANK in the high bits of its break mask (`iBreakMask`, bits 0-15 stay the mask):
 *   bits 16-17 kind: 0 = no rank (always whole) · 1 = ranked · 2 = opacity given by the seeding pass (bits 18-23, 0..63)
 *   bits 18-22 rank: the coarsest cube-face quadtree level whose cell this prop stands for (see `PropPixelLod`).
 * The CPU emits a SUPERSET (it re-scatters every few tens of metres); the exact weight is computed here from the distance
 * of THIS frame, so nothing pops between scatters.
 *
 *   lodA = (k, -, -, range): the level wanted at distance d is t(d) = k − log2(d); all props of rank r are whole while r ≤ t
 *          and all gone one octave farther. In between EACH ONE LEAVES AT ITS OWN DISTANCE (its hash) and quickly
 *          (`harukaOwnFade`): fading them all together over the octave left most trees half transparent (23-12). The share
 *          still drawn is the same, and it is what the terrain counts on (`lib/rank_lod.glsl`). Everything fades out over the last 10 % of `range` (0 = no range).
 *   lodB = (lTop, -, -, -): the coarsest rank; it stays up to the range.
 * Twin of `propNestedWeight` (PropScatter.h). Needs `lib/instance.glsl` first.
 */
#ifndef HARUKA_INSTANCE_LOD_GLSL
#define HARUKA_INSTANCE_LOD_GLSL

/// Of the props that are leaving, how many are half gone at a time. ⚠️ TWIN of `kOwnFade` (PropScatter.h).
const float HARUKA_OWN_FADE = 0.15;
/// Opacity of the one whose place in the queue is `own` (0..1, uniform) when the share `keep` of them is still drawn.
/// Its mean over `own` is `keep` (± a few %). ⚠️ TWIN of `propOwnFade` (PropScatter.h).
float harukaOwnFade(float keep, float own) {
    return clamp((keep * (1.0 + HARUKA_OWN_FADE) - own) / HARUKA_OWN_FADE, 0.0, 1.0);
}
/// The place of this instance in the queue: from its own turn and size, which never change (not from its position, relative to the eye).
float harukaInstanceOwn() {
    uint h = floatBitsToUint(iScale.y) * 0x9E3779B1u ^ packSnorm2x16(iRot.xy) * 0x85EBCA77u ^ packSnorm2x16(iRot.zw) * 0xC2B2AE3Du;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return (float(h & 0xFFFFu) + 0.5) / 65536.0;
}

/// Opacity 0..1 of this instance at distance `d` (m) from the eye.
float harukaInstanceLodFade(float d, vec4 lodA, vec4 lodB) {
    const uint tag = uint(iBreakMask) >> 16;
    if ((tag & 3u) == 2u) return float((tag >> 2) & 63u) / 63.0;
    if ((tag & 3u) == 0u || lodA.x <= 0.0) return 1.0;
    const float rank = float((tag >> 2) & 31u);
    float a = rank <= lodB.x ? 1.0 : harukaOwnFade(clamp(lodA.x - log2(max(d, 1.0)) - rank + 1.0, 0.0, 1.0), harukaInstanceOwn());
    if (lodA.w > 0.0) a *= clamp((lodA.w - d) / (0.1 * lodA.w), 0.0, 1.0);
    return a;
}

/// Does this instance bring its own opacity (drawn blended)?
bool harukaInstanceBlended() { return ((uint(iBreakMask) >> 16) & 3u) == 2u; }

#endif // HARUKA_INSTANCE_LOD_GLSL
