/**
 * @file canopy_shade.glsl
 * @brief UN MANTO DE HOJAS QUE YA NO SE DISTINGUEN (menos de un píxel cada una): cuánto suelo tapa y de qué color se ve.
 *        Vale para cualquier cubierta de hojas de pie; no sabe de hierba.
 *
 * ⚠️ POR QUÉ NO BASTA CON TEÑIR EL SUELO: una hoja está DE PIE. Bajo la luz del suelo (normal hacia arriba) el prado
 * lejano salía el doble de claro que las matas de delante (35/56/23 contra 83/119/45 a contraluz, 22-12) y se leía como
 * terreno pelado. Aquí se promedia la MISMA luz de las matas (`harukaToonShadeLit`) sobre las caras que se ven.
 */
#ifndef HARUKA_CANOPY_SHADE_GLSL
#define HARUKA_CANOPY_SHADE_GLSL

#include "lib/toon_core.glsl"

/**
 * @brief Fracción de suelo que tapan las hojas mirando con `cosV` = |vista · vertical| (Beer-Lambert): `leafArea` = m² de
 * hoja (una cara) por m² de suelo · `ny` = |componente vertical| media de sus normales. El área que proyecta una hoja de
 * rumbo cualquiera es (2/π)·sinV·√(1−ny²) (+ su parte tumbada, ny·cosV), y el camino crece como 1/cosV: de canto lo tapa todo.
 */
float harukaCanopyCover(float leafArea, float ny, float cosV) {
    const float c = clamp(cosV, 0.02, 1.0), s = sqrt(1.0 - c * c);
    const float g = 0.6366198 * s * sqrt(max(1.0 - ny * ny, 0.0)) + ny * c;
    return 1.0 - exp(-leafArea * g / c);
}

/**
 * @brief El color de PANTALLA del manto: 4 rumbos de hoja de la mitad que mira al ojo, pesados por lo que cada una ocupa
 * en la imagen (N·V). A contraluz se ven las caras en sombra; con el Sol detrás, las iluminadas.
 * `mat` = (metallic, roughness, ao) del prototipo · `f`, `h` = `harukaSkyCoords(up)` y altura (m) del punto.
 */
vec3 harukaCanopyShade(vec3 leaf, float ny, vec3 mat, vec3 V, vec3 up, vec2 f, float h, vec3 fromEye) {
    const vec3  L    = normalize(uSkySunDir.xyz);
    const vec3  sun  = harukaSunAtF(f, h), moon = harukaMoonAtF(f, h);
    // El ambiente es lineal en N·up: se evalúa arriba y abajo una vez y se interpola por hoja.
    const vec3  skyUp = harukaSkyAmbientAtF(up, up, f, h), skyDn = harukaSkyAmbientAtF(-up, up, f, h);
    vec3 hv = V - up * dot(V, up);                       // el ojo, en el plano del suelo
    if (dot(hv, hv) < 1e-6) hv = abs(up.y) < 0.99 ? cross(up, vec3(0.0, 1.0, 0.0)) : cross(up, vec3(1.0, 0.0, 0.0));
    hv = normalize(hv);
    const vec3  sd = cross(up, hv);
    const float nh = sqrt(max(1.0 - ny * ny, 0.0));
    const HarukaToonParams p = HarukaToonParams(1.0, 0.0, 1.0, 0.0, 0.0);   // = `PropSystemBase::makeParams` con una malla de LÁMINAS: sin rim
    const vec4 az[2] = vec4[2](vec4(0.9238795, 0.3826834, 0.9238795, -0.3826834),
                               vec4(0.3826834, 0.9238795, 0.3826834, -0.9238795));   // ±22,5° y ±67,5°
    vec3 sum = vec3(0.0); float ws = 0.0;
    for (int i = 0; i < 4; ++i) {
        const vec2 a = (i & 1) == 0 ? az[i >> 1].xy : az[i >> 1].zw;
        const float t = (i == 0 || i == 3) ? ny : -ny;   // las dos caras: tantas miran algo arriba como algo abajo
        const vec3  N = (hv * a.x + sd * a.y) * nh + up * t;
        const float w = max(dot(N, V), 0.0);
        if (w <= 0.0) continue;
        const HarukaToonLight li = HarukaToonLight(sun, moon, mix(skyDn, skyUp, 0.5 + 0.5 * t) * mat.z, harukaLamp(N, fromEye), skyUp);
        sum += w * harukaToonShadeLit(leaf, N, N, L, V, mat.x, mat.y, p, li);
        ws  += w;
    }
    return ws > 0.0 ? clamp(sum / ws, 0.0, 1.0) : leaf;
}

#endif // HARUKA_CANOPY_SHADE_GLSL
