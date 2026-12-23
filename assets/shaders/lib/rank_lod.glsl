/**
 * @file rank_lod.glsl
 * @brief The share of ranked props (`PropPixelLod`) still drawn at a distance: what is missing is painted by the terrain.
 *        Mean of `harukaInstanceLodFade` over the ranks. Twin of `propNestedKept` (PropScatter.h).
 */
#ifndef HARUKA_RANK_LOD_GLSL
#define HARUKA_RANK_LOD_GLSL

/// `rank` = (k, finest rank, coarsest rank, range m); k = 0: nothing is thinned.
float harukaRankKept(vec4 rank, float d) {
    if (rank.x <= 0.0) return 1.0;
    const float t = clamp(rank.x - log2(max(d, 1.0)), rank.z, rank.y), m = floor(t);
    float a = min(1.0, exp2(2.0 * (m - rank.y)) * (1.0 + 3.0 * (t - m)));
    if (rank.w > 0.0) a *= clamp((rank.w - d) / (0.1 * rank.w), 0.0, 1.0);
    return a;
}

#endif // HARUKA_RANK_LOD_GLSL
