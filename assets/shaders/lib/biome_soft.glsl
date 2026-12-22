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
float harukaBiomeOn(const uint mask, const uint b) { return ((mask >> b) & 1u) != 0u ? 1.0 : 0.0; }

/// `e` cota (m) · `sl` pendiente (rad) · `t` °C · `h` humedad [0,1].
float harukaSoftBiomeWeight(const float e, const float sl, const float t, const float h, const uint mask) {
    const float fT = 1.0, fH = 0.02, fS = 0.03, fSea = 0.5, fBeach = 1.5, fHigh = 40.0;
    float acc = 0.0;
    const float pSea = 1.0 - harukaBiomeS(e, 0.0, fSea);
    const float pDeep = 1.0 - harukaBiomeS(e, -4000.0, fHigh);
    acc += pSea * (pDeep * harukaBiomeOn(mask, 1u) + (1.0 - pDeep) * harukaBiomeOn(mask, 0u));
    float r = 1.0 - pSea;
    const float pCliff = harukaBiomeS(sl, 0.55, fS);
    acc += r * pCliff * harukaBiomeOn(mask, 18u);   r *= 1.0 - pCliff;
    const float pFrozen = 1.0 - harukaBiomeS(t, -12.0, fT);
    const float pIce = harukaBiomeS(e, 2000.0, fHigh);
    acc += r * pFrozen * (pIce * harukaBiomeOn(mask, 17u) + (1.0 - pIce) * harukaBiomeOn(mask, 16u));   r *= 1.0 - pFrozen;
    const float pBeach = (1.0 - harukaBiomeS(e, 6.0, fBeach)) * (1.0 - harukaBiomeS(sl, 0.25, fS));
    acc += r * pBeach * harukaBiomeOn(mask, 2u);    r *= 1.0 - pBeach;
    const float pAlp = harukaBiomeS(e, 3000.0, fHigh) * (1.0 - harukaBiomeS(t, 5.0, fT));
    acc += r * pAlp * harukaBiomeOn(mask, 15u);     r *= 1.0 - pAlp;
    const float pT0 = 1.0 - harukaBiomeS(t, 0.0, fT);
    acc += r * pT0 * harukaBiomeOn(mask, 3u);       r *= 1.0 - pT0;
    const float pArid = 1.0 - harukaBiomeS(h, 0.25, fH);
    {
        const float a = r * pArid, d = harukaBiomeS(t, 15.0, fT), sh = harukaBiomeS(t, 5.0, fT);
        acc += a * (d * harukaBiomeOn(mask, 13u) + (1.0 - d) * (sh * harukaBiomeOn(mask, 12u) + (1.0 - sh) * harukaBiomeOn(mask, 3u)));
    }
    r *= 1.0 - pArid;
    const float pWet = harukaBiomeS(h, 0.75, fH);
    {
        const float a = r * pWet, tr = harukaBiomeS(t, 18.0, fT), te = harukaBiomeS(t, 11.0, fT);
        acc += a * (tr * harukaBiomeOn(mask, 8u) + (1.0 - tr) * (te * harukaBiomeOn(mask, 7u) + (1.0 - te) * harukaBiomeOn(mask, 5u)));
    }
    r *= 1.0 - pWet;
    const float pMoist = harukaBiomeS(h, 0.42, fH);
    {
        const float a = r * pMoist, tr = harukaBiomeS(t, 18.0, fT), te = harukaBiomeS(t, 11.0, fT);
        acc += a * (tr * harukaBiomeOn(mask, 9u) + (1.0 - tr) * (te * harukaBiomeOn(mask, 6u) + (1.0 - te) * harukaBiomeOn(mask, 4u)));
    }
    r *= 1.0 - pMoist;
    const float pSemi = harukaBiomeS(h, 0.32, fH);
    {
        const float a = r * pSemi, tr = harukaBiomeS(t, 18.0, fT), te = harukaBiomeS(t, 11.0, fT);
        acc += a * (tr * harukaBiomeOn(mask, 10u) + (1.0 - tr) * (te * harukaBiomeOn(mask, 11u) + (1.0 - te) * harukaBiomeOn(mask, 3u)));
    }
    r *= 1.0 - pSemi;
    const float med = harukaBiomeS(t, 15.0, fT);
    acc += r * (med * harukaBiomeOn(mask, 14u) + (1.0 - med) * harukaBiomeOn(mask, 12u));
    return acc;
}

#endif // HARUKA_BIOME_SOFT_GLSL
