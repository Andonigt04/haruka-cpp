/**
 * @file toon_shade.glsl
 * @brief LA iluminación de malla del motor: low-poly facetado sin costuras + cel suave.
 *
 * Sustituye las tres copias de `toonShade` (final.frag, prop_inst.frag, construction_inst.frag).
 * Lo que de verdad diferenciaba a esas copias (rim al 35 % en obra, sin especular en obra) NO era
 * divergencia sino MATERIAL, y por eso viaja en `HarukaToonParams` en vez de en tres funciones.
 *
 * El estilo low-poly (normal de cara, banda ancha, rim con la suave) vive en lib/lowpoly.glsl,
 * compartido con el terreno. Aquí solo está lo propio de las mallas.
 *
 * Incluye: lib/frame_ubo.glsl (sol, luna, ambiente, toggles), surface_shade.glsl y lowpoly.glsl.
 */
#ifndef HARUKA_TOON_SHADE_GLSL
#define HARUKA_TOON_SHADE_GLSL

#include "lib/frame_ubo.glsl"
#include "lib/toon_core.glsl"   // el cuerpo, con la luz como parámetro (+ surface_shade, lowpoly, sky_light)

/**
 * @brief Sombreado toon completo: difuso facetado + rim de silueta + especular, con la luz del frame.
 *
 * Esto NO es un BRDF PBR (el modelo es toon a propósito): la banda decide DÓNDE hay luz y sombra; la
 * CANTIDAD y el COLOR de esa luz son los del frame (`lib/sky_light.glsl`): el Sol tras el aire, la
 * Luna, el cielo y el suelo. ⚠️ Aquí ponía `baseColor * (0.80 + 0.25 * sunLightColor)` y un tinte de
 * sombra elegido: un objeto brillaba casi igual a mediodía que a medianoche.
 *
 * Devuelve color de PANTALLA (ver `harukaLit`): `baseColor` es un color de pantalla, como en todo el
 * motor.
 *
 * @param N        normal de ILUMINACIÓN (de `harukaLightingNormal`, con normal map si lo hay).
 * @param smoothN  normal interpolada, para el rim y el ambiente.
 * @param fromEye  posición relativa al ojo (la linterna, `harukaLamp`).
 */
vec3 harukaToonShade(vec3 baseColor, vec3 N, vec3 smoothN, vec3 L, vec3 V,
                     float metallic, float roughness, float ao, HarukaToonParams p, vec3 fromEye) {
    return harukaToonShadeLit(baseColor, N, smoothN, L, V, metallic, roughness, p,
                              HarukaToonLight(uSkySunGround.rgb, uSkyMoonGround.rgb,
                                              harukaSkyAmbient(smoothN, uSkyUp.xyz) * ao,
                                              harukaLamp(N, fromEye), uSkyAmbientUp.rgb));
}

#endif // HARUKA_TOON_SHADE_GLSL
