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

#endif
