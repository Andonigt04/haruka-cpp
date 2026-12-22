/**
 * @file wind_sway.glsl
 * @brief EL VIENTO SOBRE LA VEGETACIÓN, en el MUNDO: se dobla hacia donde sopla y la fuerza sigue un campo de RACHAS
 *        anclado al mundo que viaja con el viento. Gemelo de `World/Props/WindSway.h` (lee allí el porqué y cómo se
 *        ancla sin perder precisión). Lo usa `prop_inst.vert`; los datos llegan en `PropParams` (`lib/prop_params.glsl`).
 */
#ifndef HARUKA_WIND_SWAY_GLSL
#define HARUKA_WIND_SWAY_GLSL

#define HARUKA_GUST_PERIOD_M 512.0

/// `rootRel` = raíz de la planta relativa a la cámara · `dir`/`side` (+ desfases en .w) de `windFrame`.
float harukaWindGust(const vec4 gustDir, const vec4 gustSide, const vec3 rootRel) {
    const float K = 6.28318530718 / HARUKA_GUST_PERIOD_M;
    const float a = dot(rootRel, gustDir.xyz) + gustDir.w;
    const float s = dot(rootRel, gustSide.xyz) + gustSide.w;
    return 0.55 + 0.25 * sin(K * 16.0 * a + 0.6 * sin(K * 7.0 * s))
                + 0.20 * sin(K * 40.0 * a + K * 8.0 * s);
}

/// Desplazamiento (m, mundo) de un punto a `hM` metros sobre el pie de una planta de vertical `up`.
vec3 harukaWindSway(const vec3 wind, const vec4 gustDir, const vec4 gustSide, const vec3 rootRel, const vec3 up,
                    const float hM, const float timeS) {
    const float K = 6.28318530718 / HARUKA_GUST_PERIOD_M;
    const float wspd = clamp(length(wind) / 12.0, 0.15, 1.6);
    const float g = harukaWindGust(gustDir, gustSide, rootRel);
    const float a = dot(rootRel, gustDir.xyz) + gustDir.w;
    const float s = dot(rootRel, gustSide.xyz) + gustSide.w;
    const float flutter = sin(6.0 * timeS + K * 97.0 * a + K * 61.0 * s);
    vec3 dh = gustDir.xyz - up * dot(gustDir.xyz, up);
    dh = dot(dh, dh) > 1e-6 ? normalize(dh) : gustSide.xyz;
    const vec3 sh = cross(up, dh);
    return hM * wspd * (dh * (0.04 + 0.08 * g) + sh * (0.025 * flutter));
}

#endif // HARUKA_WIND_SWAY_GLSL
