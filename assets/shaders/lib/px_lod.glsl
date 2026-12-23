/**
 * @file px_lod.glsl
 * @brief LA LEY DE DETALLE POR PÍXELES en la GPU: gemelo EXACTO de `World/Props/PxLod.h` (léelo
 *        allí: por qué no hay radios y cómo se conserva la cobertura al ralear).
 *
 * `L` = (focalPx, widthM, thrPx, tallM), el mismo orden que el struct de C++, para subirlo como
 * un vec4 tal cual.
 */
#ifndef HARUKA_PX_LOD_GLSL
#define HARUKA_PX_LOD_GLSL

const float HARUKA_PX_WHOLE = 1.75, HARUKA_PX_MIN_TALL = 1.5;   // = kPxWhole, kPxMinTall

float pxFullM (vec4 L)          { return L.y * L.x / max(L.z, 1e-3); }
float pxWholeM(vec4 L)          { return HARUKA_PX_WHOLE * pxFullM(L); }
float pxReachM(vec4 L)          { return max(L.w * L.x / HARUKA_PX_MIN_TALL, 1.5 * pxWholeM(L)); }
float pxWiden (vec4 L, float d) { return max(d / pxFullM(L), 1.0); }
float pxFade  (vec4 L, float d) {
    const float reach = pxReachM(L), t = clamp((d - reach) / (-0.3 * reach), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
float pxCover (vec4 L, float d) { return min(1.0, pxWholeM(L) / max(d, 1e-3)) * pxFade(L, d); }
float pxCount (vec4 L, uint perGroup, float d) {
    const float w = pxWiden(L, d);
    return float(perGroup) * min(1.0, pxWholeM(L) / max(d, 1e-3)) / w * (1.0 + 0.18 * clamp((1.3 - w) / 0.3, 0.0, 1.0));
}
float pxAlpha (vec4 L, uint perGroup, float rank, float d) {
    const float n = pxCount(L, perGroup, d);
    return clamp(0.5 + (n - rank) / (0.3 * n), 0.0, 1.0) * pxFade(L, d);
}

#endif // HARUKA_PX_LOD_GLSL
