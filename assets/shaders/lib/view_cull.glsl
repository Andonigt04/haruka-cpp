/**
 * @file view_cull.glsl
 * @brief EL RECORTE DE LA VISTA en la GPU: gemelo de `World/ViewCull.h` (léelo allí). Los planos los
 *        da `ViewCull::sidePlanes` (relativos al ojo, normales HACIA DENTRO y normalizadas, w = 0), así
 *        que la distancia de un punto al plano es dot(p, n) y una esfera está fuera si alguna < −r.
 *        Orden: 0 izquierda · 1 derecha · 2 abajo · 3 arriba. Un solo recorte para todos los pases.
 */
#ifndef HARUKA_VIEW_CULL_GLSL
#define HARUKA_VIEW_CULL_GLSL

/// ¿La esfera (centro relativo al ojo, radio) está ENTERA fuera de los 4 planos laterales? Conservador.
bool vcOutsidePlanes(vec4 plane[4], vec3 rel, float radius) {
    for (int i = 0; i < 4; ++i) if (dot(rel, plane[i].xyz) < -radius) return true;
    return false;
}

/// LO QUE TAPA, en la GPU: gemelo de `World::OcclusionMap::sphereOccluded` sobre la pirámide entera de
/// `Renderer/DepthPyramid` (`gpuBuffer`: floats, niveles uno tras otro; por casilla la distancia PLANA de lo más
/// lejano dibujado). `rel` = centro relativo al ojo CON EL QUE SE HIZO la pirámide. Se elige el nivel más fino en el
/// que el rectángulo de la esfera cubre ≤ 4×4 casillas (los índices de un nivel son los de la base desplazados, así
/// que el rectángulo nunca se encoge). Conservador: lo que asoma por el borde o toca el ojo, no.
/// `lvl[i]` = (ancho, alto, desplazamiento, -) del nivel i; `nLevels` los construidos.
#ifdef HARUKA_VIEW_CULL_PYRAMID
bool vcOccluded(vec3 rel, float radius, vec3 right, vec3 up, vec3 fwd, float tanH, float tanV,
                ivec4 lvl[8], int nLevels) {
    const float kRel = 0.02, kAbs = 1.0;   // los márgenes de OcclusionMap (otro frame, casillas gruesas)
    if (nLevels <= 0) return false;
    const float f = dot(rel, fwd), x = dot(rel, right), y = dot(rel, up);
    const float fa = f - radius, fb = f + radius;
    if (!(fa > kAbs)) return false;
    const float x0 = min((x - radius) / fa, (x - radius) / fb) / tanH, x1 = max((x + radius) / fa, (x + radius) / fb) / tanH;
    const float y0 = min((y - radius) / fa, (y - radius) / fb) / tanV, y1 = max((y + radius) / fa, (y + radius) / fb) / tanV;
    if (x0 < -1.0 || x1 > 1.0 || y0 < -1.0 || y1 > 1.0) return false;
    const ivec2 b0 = ivec2(clamp(floor((vec2(x0, y0) * 0.5 + 0.5) * vec2(lvl[0].xy)), vec2(0.0), vec2(lvl[0].xy - 1)));
    const ivec2 b1 = ivec2(clamp(floor((vec2(x1, y1) * 0.5 + 0.5) * vec2(lvl[0].xy)), vec2(0.0), vec2(lvl[0].xy - 1)));
    for (int L = 0; L < nLevels && L < 8; ++L) {
        const ivec2 a0 = min(b0 >> L, lvl[L].xy - 1), a1 = min(b1 >> L, lvl[L].xy - 1);
        if (a1.x - a0.x > 3 || a1.y - a0.y > 3) continue;
        float m = 0.0;
        for (int j = a0.y; j <= a1.y; ++j)
            for (int i = a0.x; i <= a1.x; ++i) m = max(m, uVcPyramid[lvl[L].z + j * lvl[L].x + i]);
        return fa > m * (1.0 + kRel) + kAbs;
    }
    return false;
}
#endif

#endif
