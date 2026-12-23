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

/// (longitud, latitud) en radianes. Quien pregunta por los dos mapas la saca UNA vez.
vec2 harukaLonLat(vec3 dir) {
    vec3 n = normalize(dir);
    return vec2(atan(n.z, n.x), asin(clamp(n.y, -1.0, 1.0)));
}

/**
 * @brief Cota de la lámina del LAGO HORNEADO en esa dirección, o el centinela si aquí no hay.
 *
 * ⚠️ NEAREST, NO BILINEAL, y es lo contrario de lo que hace el resto de campos de este motor. La
 * lámina de un lago es PLANA y su borde es un ESCALÓN contra la orilla: interpolar entre "hay lago a
 * 40 m" y "no hay lago" inventaría una rampa de agua subiendo por la ladera. Gemelo exacto de
 * `TerrestrialPlanet::lakeLevelAt`, que lo muestrea igual por la misma razón.
 */
float harukaBakedLakeLL(vec2 ll) {
    ivec2 sz = textureSize(uLakeTex, 0);
    if (sz.x <= 1 || sz.y <= 1) return HARUKA_NO_INLAND;
    vec2  uv = vec2(0.5 + ll.x * 0.1591549, 0.5 - ll.y * 0.3183099);   // = harukaEquirectUV
    ivec2 t  = ivec2(floor(uv * vec2(sz)));
    t.x = ((t.x % sz.x) + sz.x) % sz.x;          // longitud envuelve
    t.y = clamp(t.y, 0, sz.y - 1);               // latitud no
    float lv = texelFetch(uLakeTex, t, 0).r;
    return (lv > HARUKA_LAKE_DRY) ? lv : HARUKA_NO_INLAND;
}

float harukaBakedLakeAt(vec3 dir) { return harukaBakedLakeLL(harukaLonLat(dir)); }

/// ── THE FINE LAKE WINDOW ──────────────────────────────────────────────────────────────────
///
/// Lo que no cabe en el mapa global (casillas de 25,6 km): recuadros alrededor del observador, inundados sobre el terreno de verdad,
/// con lo de fuera de condicion de contorno (ver `World/Water/WaterFill.h`).
///
/// ⚠️ IT IS HERE, NOT ONLY IN PHYSICS: physics swimming in a lake the render does not draw would be
/// another answer to "is there water here?". `TerrestrialPlanet::lakeWindowLevelAt` is the EXACT twin.
///
/// VENTANAS ANIDADAS (`TerrestrialPlanet::kLakeWinCount`: 16, 64 y 256 km), apiladas en la textura: cada una es un cuadrado de `ancho`
/// texeles, de la fina a la gruesa. Manda la más alta: un nivel nunca pasa del verdadero (ver `WaterFill.h`).
const int HARUKA_LAKE_WINDOWS = 3;
layout(binding = 19) uniform sampler2D uLakeWinTex;
layout(std140, binding = 26) uniform LakeWindowParams {
    /// xy = centro (lon, lat) en radianes · zw = 1/(2·medio lado) para pasar a UV (0 = no hay).
    vec4 uLakeWin[HARUKA_LAKE_WINDOWS];
};

/// UV del punto dentro del recuadro `k`, o fuera de [0,1) si no cae en el.
vec2 harukaLakeWinUV(vec2 ll, int k) {
    float dLon = ll.x - uLakeWin[k].x;
    // La longitud envuelve: sin esto, un recuadro a caballo de ±π rechaza la mitad de si mismo.
    dLon -= 6.28318530717958647692 * floor(dLon / 6.28318530717958647692 + 0.5);
    return vec2(dLon * uLakeWin[k].z + 0.5, (ll.y - uLakeWin[k].y) * uLakeWin[k].w + 0.5);
}

float harukaWindowLakeLL(vec2 ll) {
    const ivec2 sz = textureSize(uLakeWinTex, 0);
    float best = HARUKA_NO_INLAND;
    if (sz.x <= 1 || sz.y <= 1) return best;   // 1x1 seco = no hay ventana
    const int n = min(sz.y / sz.x, HARUKA_LAKE_WINDOWS);
    for (int k = 0; k < n; ++k) {
        if (uLakeWin[k].z <= 0.0) continue;
        const vec2 uv = harukaLakeWinUV(ll, k);
        if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0) continue;
        const ivec2 t = clamp(ivec2(floor(uv * float(sz.x))), ivec2(0), ivec2(sz.x - 1));
        const float lv = texelFetch(uLakeWinTex, t + ivec2(0, k * sz.x), 0).r;
        if (lv > HARUKA_LAKE_DRY) best = max(best, lv);
    }
    return best;
}

float harukaWindowLakeAt(vec3 dir) { return harukaWindowLakeLL(harukaLonLat(dir)); }

/// La cota del lago que se dibuja en (lon, lat), o el centinela: el más alto de los dos mapas (`lakeDrawnLevelAt` en CPU).
float harukaLakeLevelLL(vec2 ll) { return max(harukaBakedLakeLL(ll), harukaWindowLakeLL(ll)); }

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
    return max(seaLevelM, harukaLakeLevelLL(harukaLonLat(dir)));
}

#endif // HARUKA_INLAND_WATER_GLSL
