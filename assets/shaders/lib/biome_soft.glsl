/**
 * @file biome_soft.glsl
 * @brief EL CLASIFICADOR DE BIOMAS, SUAVE: cuánto de los biomas de `mask` es un punto [0,1]. Gemelo de
 *        `softBiomeWeight` (World/Planet/Biomes.h): mismo árbol que `classifyBiome`, cada corte `x > c` como
 *        `smoothstep(c − f, c + f, x)`. Lejos de los umbrales da el bioma de siempre; cerca, un reparto continuo.
 *        Bit de `mask` = índice de `Biome` (0 Ocean, 1 DeepOcean, 2 Beach, 3 Tundra, 4 Taiga, 5 BorealForest,
 *        6 TemperateForest, 7 TemperateRainforest, 8 TropicalRainforest, 9 TropicalSeasonalForest, 10 Savanna,
 *        11 Grassland, 12 Shrubland, 13 Desert, 14 Mediterranean, 15 AlpineTundra, 16 Snow, 17 Ice, 18 Cliff).
 */
#ifndef HARUKA_BIOME_SOFT_GLSL
#define HARUKA_BIOME_SOFT_GLSL

float harukaBiomeS(const float x, const float c, const float w) {
    const float t = clamp((x - (c - w)) / (2.0 * w), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

#define HARUKA_BIOMES 19

/// TODOS los biomas de un punto de una vez: su peso en `w` (suman 1) y qué bits tienen alguno (casi siempre uno o dos).
/// `e` cota (m) · `sl` pendiente (rad) · `t` °C · `h` humedad [0,1].
uint harukaSoftBiomes(const float e, const float sl, const float t, const float h, out float w[HARUKA_BIOMES]) {
    for (int i = 0; i < HARUKA_BIOMES; ++i) w[i] = 0.0;
    const float fT = 1.0, fH = 0.02, fS = 0.03, fSea = 0.5, fBeach = 1.5, fHigh = 40.0;
    const float pSea = 1.0 - harukaBiomeS(e, 0.0, fSea);
    const float pDeep = 1.0 - harukaBiomeS(e, -4000.0, fHigh);
    w[1] = pSea * pDeep; w[0] = pSea * (1.0 - pDeep);
    float r = 1.0 - pSea;
    const float pCliff = harukaBiomeS(sl, 0.55, fS);
    w[18] = r * pCliff;   r *= 1.0 - pCliff;
    const float pFrozen = 1.0 - harukaBiomeS(t, -12.0, fT);
    const float pIce = harukaBiomeS(e, 2000.0, fHigh);
    w[17] = r * pFrozen * pIce; w[16] = r * pFrozen * (1.0 - pIce);   r *= 1.0 - pFrozen;
    const float pBeach = (1.0 - harukaBiomeS(e, 6.0, fBeach)) * (1.0 - harukaBiomeS(sl, 0.25, fS));
    w[2] = r * pBeach;    r *= 1.0 - pBeach;
    const float pAlp = harukaBiomeS(e, 3000.0, fHigh) * (1.0 - harukaBiomeS(t, 5.0, fT));
    w[15] = r * pAlp;     r *= 1.0 - pAlp;
    const float pT0 = 1.0 - harukaBiomeS(t, 0.0, fT);
    w[3] = r * pT0;       r *= 1.0 - pT0;
    const float pArid = 1.0 - harukaBiomeS(h, 0.25, fH);
    {
        const float a = r * pArid, d = harukaBiomeS(t, 15.0, fT), sh = harukaBiomeS(t, 5.0, fT);
        w[13] = a * d; w[12] += a * (1.0 - d) * sh; w[3] += a * (1.0 - d) * (1.0 - sh);
    }
    r *= 1.0 - pArid;
    const float pWet = harukaBiomeS(h, 0.75, fH);
    {
        const float a = r * pWet, tr = harukaBiomeS(t, 18.0, fT), te = harukaBiomeS(t, 11.0, fT);
        w[8] = a * tr; w[7] = a * (1.0 - tr) * te; w[5] = a * (1.0 - tr) * (1.0 - te);
    }
    r *= 1.0 - pWet;
    const float pMoist = harukaBiomeS(h, 0.42, fH);
    {
        const float a = r * pMoist, tr = harukaBiomeS(t, 18.0, fT), te = harukaBiomeS(t, 11.0, fT);
        w[9] = a * tr; w[6] = a * (1.0 - tr) * te; w[4] = a * (1.0 - tr) * (1.0 - te);
    }
    r *= 1.0 - pMoist;
    const float pSemi = harukaBiomeS(h, 0.32, fH);
    {
        const float a = r * pSemi, tr = harukaBiomeS(t, 18.0, fT), te = harukaBiomeS(t, 11.0, fT);
        w[10] = a * tr; w[11] = a * (1.0 - tr) * te; w[3] += a * (1.0 - tr) * (1.0 - te);
    }
    r *= 1.0 - pSemi;
    const float med = harukaBiomeS(t, 15.0, fT);
    w[14] = r * med; w[12] += r * (1.0 - med);
    uint present = 0u;
    for (int i = 0; i < HARUKA_BIOMES; ++i) if (w[i] > 0.0) present |= 1u << uint(i);
    return present;
}

/// Cuánto de ese punto es de los biomas de `mask`.
float harukaBiomeShare(const float w[HARUKA_BIOMES], const uint present, const uint mask) {
    float acc = 0.0;
    for (uint m = mask & present; m != 0u; m &= m - 1u) acc += w[findLSB(m)];
    return acc;
}

/// Lo mismo para UNA máscara.
float harukaSoftBiomeWeight(const float e, const float sl, const float t, const float h, const uint mask) {
    float w[HARUKA_BIOMES];
    const uint present = harukaSoftBiomes(e, sl, t, h, w);   // ⚠️ aparte: dentro de la llamada, `w` se copiaría ANTES de llenarse
    return harukaBiomeShare(w, present, mask);
}

#endif // HARUKA_BIOME_SOFT_GLSL
