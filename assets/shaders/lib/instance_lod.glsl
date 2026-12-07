/**
 * @file instance_lod.glsl
 * @brief Fade of an instance by its LEVEL in a nested scatter, per frame on the GPU.
 *
 * A scatter that fills distance by pixels (not by rings) tags each instance with a KIND and a LEVEL,
 * in the high bits of the instance's break mask (`iBreakMask`, bits 0-15 stay the mask):
 *   bits 16-17 kind: 0 = no level (always whole) · 1 = individual · 2 = aggregate (a mass per cell)
 *   bits 18-22 level of the cell (cube-face quadtree level).
 * The CPU emits a SUPERSET (it re-scatters every few tens of metres); the exact weight is computed
 * here from the distance of THIS frame, so nothing pops between scatters.
 *
 *   lodA = (k, ind0, ind1, range): continuous level wanted at distance d is t(d) = k − log2(d);
 *          individuals are whole before ind0 and gone after ind1; everything fades out over the
 *          last 10 % of `range` (0 = no range).
 *   lodB = (lTop, lMax, 0, 0): coarsest and finest aggregate levels emitted.
 * An aggregate of level L weighs a tent 1 − |t − L| (parent and children sum to 1), times the
 * individuals' fade-out. Needs `lib/instance.glsl` first.
 */
#ifndef HARUKA_INSTANCE_LOD_GLSL
#define HARUKA_INSTANCE_LOD_GLSL

uint  harukaInstanceLodKind()  { return (uint(iBreakMask) >> 16) & 3u; }
float harukaInstanceLodLevel() { return float((uint(iBreakMask) >> 18) & 31u); }

/// Weight 0..1 of this instance at distance `d` (m) from the eye.
float harukaInstanceLodFade(float d, vec4 lodA, vec4 lodB) {
    const uint kind = harukaInstanceLodKind();
    if (kind == 0u || lodA.x <= 0.0) return 1.0;
    const float ind = smoothstep(lodA.y, lodA.z, d);   // 0 near → 1 past the individuals
    float a;
    if (kind == 1u) {
        a = 1.0 - ind;
    } else {
        const float t = clamp(lodA.x - log2(max(d, 1.0)), lodB.x, lodB.y);
        a = clamp(1.0 - abs(t - harukaInstanceLodLevel()), 0.0, 1.0) * ind;
    }
    if (lodA.w > 0.0) a *= clamp((lodA.w - d) / (0.1 * lodA.w), 0.0, 1.0);
    return a;
}

#endif // HARUKA_INSTANCE_LOD_GLSL
