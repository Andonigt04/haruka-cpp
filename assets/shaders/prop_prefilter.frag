/**
 * @file prop_prefilter.frag
 * @brief Lo que un PÍXEL ve de un prop de lejos (`prop_prefilter.vert`): 4 rayos repartidos en el píxel por vóxeles de medio
 *        píxel → cuánto tapa, de qué color y hacia dónde mira; y la MISMA luz que la malla (`harukaToonShade`). Sale con su
 *        cobertura en alfa: el borde es una fracción de píxel, no un sí o no que parpadea.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

#include "lib/toon_shade.glsl"
#include "lib/aerial.glsl"
#include "lib/prop_params.glsl"
#include "lib/instance_rotate.glsl"
#include "lib/prop_volume.glsl"

layout(location = 0) out vec4 FragColor;
// La caja se dibuja por su cara de DELANTE y aquí se da la profundidad de lo que de verdad se toca (siempre más lejos:
// con reversed-Z, menor), así que la GPU sigue descartando antes de sombrear.
layout(depth_less) out float gl_FragDepth;

layout(location = 0) in vec3 LocalPos;
layout(location = 1) flat in vec3 LocalEye;
layout(location = 2) flat in ivec2 Which;
layout(location = 3) flat in vec4 Quat;
layout(location = 4) flat in vec3 Scale;
layout(location = 5) flat in vec3 Tint;
layout(location = 6) flat in vec3 AerialT;
layout(location = 7) flat in vec3 AerialS;
layout(location = 8) flat in float Fade;

void main() {
    const vec3 px = dFdx(LocalPos), py = dFdy(LocalPos), d = LocalPos - LocalEye;
    const PropVolLevel L = pvLevel(uint(Which.x), Which.y);
    const PropVolDir   D = pvDirection(normalize(d), L.h);
    vec3 col = vec3(0.0), nrm = vec3(0.0); float a = 0.0, hit = 0.0;
    a += pvTrace(L, D, LocalEye, d - 0.25 * px - 0.25 * py, col, nrm, hit);
    a += pvTrace(L, D, LocalEye, d + 0.25 * px - 0.25 * py, col, nrm, hit);
    a += pvTrace(L, D, LocalEye, d - 0.25 * px + 0.25 * py, col, nrm, hit);
    a += pvTrace(L, D, LocalEye, d + 0.25 * px + 0.25 * py, col, nrm, hit);
    if (a < 4.0 * (1.0 / 64.0)) discard;
    col /= a; nrm /= a; hit /= a; a *= 0.25;
    // `d` llega a la cara de delante (t = 1); la profundidad es A + B/z y z crece con t.
    const float pz = projection[2][2];
    gl_FragDepth = min((gl_FragCoord.z + pz) / max(hit, 1.0) - pz, gl_FragCoord.z);

    const uint H = uint(Which.x) * PV_HEADER;
    const vec3 base = col * Tint * vec3(pvF(H + 4u), pvF(H + 5u), pvF(H + 6u));
    const vec3 fromEye = harukaQuatRotate(Quat, Scale * d);
    const vec3 V = normalize(-fromEye), Ls = normalize(sunDirection);
    // LA NORMAL MEDIA Y SU DISPERSIÓN: |nrm| = 1 es una cara; cuanto menos, más caras distintas hay en el píxel. La luz no es
    // lineal en la normal: se evalúa en 4 repartidas alrededor de la media y se promedia.
    const float r  = min(length(nrm), 1.0);
    const vec3  Nm = harukaQuatRotate(Quat, nrm / Scale);
    const vec3  A  = normalize(normalize(Nm + V * 1e-3) * r + V * (1.0 - r));
    const vec3  t1 = normalize(cross(A, abs(A.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0))), t2 = cross(A, t1);
    const float sp = sqrt(max(1.0 - r * r, 0.0)), ax = max(r, 0.35);
    const HarukaToonParams tp = HarukaToonParams(u_material.x, u_flags.y, u_flags.z, u_material.y, u_material.z);
    vec3 lit = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        const vec3 e = ((i & 1) == 0 ? t1 : t2) * (i < 2 ? sp : -sp);
        const vec3 N = normalize(A * ax + e);
        lit += harukaToonShade(base, N, N, Ls, V, pvF(H + 8u), pvF(H + 9u), pvF(H + 7u), tp, fromEye);
    }
    FragColor = vec4(harukaAerialApply(harukaOutputTonemap(lit * 0.25), AerialT, AerialS), a * Fade);
}
