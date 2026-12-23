/**
 * @file instance_rotate.glsl
 * @brief El giro por cuaternión de las instancias, suelto: lo usa el vertex (`lib/instance.glsl`, que además declara el
 *        stream) y el fragment que necesita llevar algo del espacio de la instancia al mundo.
 */
#ifndef HARUKA_INSTANCE_ROTATE_GLSL
#define HARUKA_INSTANCE_ROTATE_GLSL

/// Gira `v` por el cuaternión unitario `q` (forma de Rodrigues, 2 productos cruz).
vec3 harukaQuatRotate(vec4 q, vec3 v) {
    vec3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

#endif // HARUKA_INSTANCE_ROTATE_GLSL
