/**
 * @file inland_water.glsl
 * @brief AGUA INTERIOR (ríos y lagos) como CAMPO, para que la dibuje la MISMA superficie del mar.
 *
 * ⚠️ ESTA ES LA LECCIÓN CARA. Había tres sistemas dibujando agua —la esfera del océano, una lámina
 * de 96×96 con celdas de 4,4 m y un composite de partículas en espacio de pantalla—, cada uno con su
 * malla, su shader y su propia respuesta a "¿aquí hay agua?". Ninguna coincidía con las otras, y
 * apagar una no quitaba el agua porque siempre quedaba otra. Se borraron las dos malas.
 *
 * Lo que queda es UNA superficie (la del mar) y UNA pregunta:
 *
 *     profundidad = nivel del agua − cota del suelo
 *
 * Para el mar el nivel es 0 (el campo de alturas ya viene desplazado para que el nivel del mar sea
 * la cota 0). Para un lago, el del lago horneado (`WaterFill`, global y ventana fina). Lo DINÁMICO
 * (lluvia, ríos, charcos) lo lleva el líquido `LiquidSea` en su zona (27-11: el parche de aguas
 * someras de 420 m, `ShallowWaterSim`, se quitó).
 */
#ifndef HARUKA_INLAND_WATER_GLSL
#define HARUKA_INLAND_WATER_GLSL

/// ── THE WORLD'S LAKES, BAKED WITH THE PLANET ───────────────────────────────────────────────
///
/// Sheet height per equirect texel, same lattice as `uHeightTex`, from `bakeWaterMap` (fills the WHOLE
/// planet's basins once): it exists everywhere, does not depend on the observer (clients agree) and has
/// no BORDER for water to leak through. Where the dynamic liquid is, it rules (rain, flow, a bursting
/// dam); this field is the ground under it. R = sheet height.
layout(binding = 18) uniform sampler2D uLakeTex;
/// Gemelo de `Haruka::Planet::WATER_FILL_DRY`. Cualquier cosa por debajo es "aquí no hay lago".
const float HARUKA_LAKE_DRY = -1.0e30;

/// Centinela de "sin agua interior aquí". Gemelo de `TerrestrialPlanet::kNoInlandWater`.
const float HARUKA_NO_INLAND = -1e9;

/**
 * @brief Cota de la lámina del LAGO HORNEADO en esa dirección, o el centinela si aquí no hay.
 *
 * ⚠️ NEAREST, NO BILINEAL, y es lo contrario de lo que hace el resto de campos de este motor. La
 * lámina de un lago es PLANA y su borde es un ESCALÓN contra la orilla: interpolar entre "hay lago a
 * 40 m" y "no hay lago" inventaría una rampa de agua subiendo por la ladera. Gemelo exacto de
 * `TerrestrialPlanet::lakeLevelAt`, que lo muestrea igual por la misma razón.
 */
float harukaBakedLakeAt(vec3 dir) {
    ivec2 sz = textureSize(uLakeTex, 0);
    if (sz.x <= 1 || sz.y <= 1) return HARUKA_NO_INLAND;
    vec2  uv = harukaEquirectUV(dir);
    ivec2 t  = ivec2(floor(uv * vec2(sz)));
    t.x = ((t.x % sz.x) + sz.x) % sz.x;          // longitud envuelve
    t.y = clamp(t.y, 0, sz.y - 1);               // latitud no
    float lv = texelFetch(uLakeTex, t, 0).r;
    return (lv > HARUKA_LAKE_DRY) ? lv : HARUKA_NO_INLAND;
}

/// ── THE FINE LAKE WINDOW ──────────────────────────────────────────────────────────────────
///
/// ⚠️ `uLakeTex` NO PUEDE TENER LAGOS y esta medido: es una equirect de 512, o sea **78,2 km por
/// texel** en la Tierra. Una cuenca menor que eso no existe en el — da mares interiores. Esta es la
/// segunda mitad: un recuadro de ±8 km alrededor del observador, inundado sobre el terreno de verdad
/// a 62 m/texel, con el campo global de condicion de contorno (ver `core/planet/water_fill.h`).
///
/// ⚠️ IT IS HERE, NOT ONLY IN PHYSICS: physics swimming in a lake the render does not draw would be
/// another answer to "is there water here?". `TerrestrialPlanet::lakeWindowLevelAt` is the EXACT twin.
layout(binding = 19) uniform sampler2D uLakeWinTex;
layout(std140, binding = 26) uniform LakeWindowParams {
    /// xy = centro (lon, lat) en radianes · zw = 1/(2·medio lado) para pasar a UV.
    vec4 uLakeWin;
};

/// UV del punto dentro del recuadro, o fuera de [0,1) si no cae en el.
vec2 harukaLakeWinUV(vec3 dir) {
    vec3  n   = normalize(dir);
    float lat = asin(clamp(n.y, -1.0, 1.0));
    float lon = atan(n.z, n.x);
    float dLon = lon - uLakeWin.x;
    // La longitud envuelve: sin esto, un recuadro a caballo de ±π rechaza la mitad de si mismo.
    dLon -= 6.28318530717958647692 * floor(dLon / 6.28318530717958647692 + 0.5);
    return vec2(dLon * uLakeWin.z + 0.5, (lat - uLakeWin.y) * uLakeWin.w + 0.5);
}

float harukaWindowLakeAt(vec3 dir) {
    ivec2 sz = textureSize(uLakeWinTex, 0);
    if (sz.x <= 1 || sz.y <= 1) return HARUKA_NO_INLAND;   // 1x1 seco = no hay ventana
    vec2 uv = harukaLakeWinUV(dir);
    if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0) return HARUKA_NO_INLAND;
    ivec2 t = clamp(ivec2(floor(uv * vec2(sz))), ivec2(0), sz - 1);
    float lv = texelFetch(uLakeWinTex, t, 0).r;
    return (lv > HARUKA_LAKE_DRY) ? lv : HARUKA_NO_INLAND;
}

/**
 * @brief LA cota del agua en un punto: mar, lago horneado, ventana fina o parche dinámico. Una sola
 *        respuesta.
 *
 * El orden importa y es el de "quién sabe más": el parche gana donde existe porque lleva lo dinámico
 * (una crecida, una presa), la ventana fina sabe más que el campo global del mismo sitio (62 m/téxel
 * contra 78 km), el campo global cubre el resto del planeta, y el mar es el suelo. `max` de los
 * cuatro, con centinelas por debajo de todo, hace exactamente eso sin ramas.
 */
float harukaWaterLevelAt(vec3 posRelEye, vec3 dir, float seaLevelM, float groundH) {
    // (27-11: el parche de agua dinámica — `ShallowWaterSim` — se quitó: lo dinámico es el líquido `LiquidSea`, que manda en su zona.)
    return max(seaLevelM, max(harukaBakedLakeAt(dir), harukaWindowLakeAt(dir)));
}

#endif // HARUKA_INLAND_WATER_GLSL
