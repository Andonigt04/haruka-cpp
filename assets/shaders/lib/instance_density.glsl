/**
 * @file instance_density.glsl
 * @brief Instancias que siguen una DENSIDAD CONTINUA, sin cortes. Gemelo de `World/Props/InstanceDensity.h`: mismas
 *        operaciones en el mismo orden (lee allí el porqué). Cualquier compute que siembre instancias lo usa.
 *
 *   densidad = clamp(regla × densidadCapa) × enterrado(buryM, espesor de arriba)
 *   peso     = clamp((densidad − umbral) / fade, 0, 1),  umbral = hash(semilla) ∈ [0, 1 − fade)
 */
#ifndef HARUKA_INSTANCE_DENSITY_GLSL
#define HARUKA_INSTANCE_DENSITY_GLSL

#define HARUKA_INSTANCE_FADE 0.15

float harukaInstanceBuried(const float buryM, const float thicknessM) {
    if (!(buryM > 0.0)) return 1.0;
    const float e0 = 0.25 * buryM, e1 = buryM;
    const float t = clamp((thicknessM - e0) / (e1 - e0), 0.0, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

float harukaInstanceDensity(const float rule, const float layerDensity, const float buryM, const float thicknessM) {
    return clamp(rule * layerDensity, 0.0, 1.0) * harukaInstanceBuried(buryM, thicknessM);
}

float harukaInstanceThreshold(uint seed) {
    uint h = seed;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return float(h >> 8) * (1.0 / 16777216.0) * (1.0 - HARUKA_INSTANCE_FADE);
}

float harukaInstanceWeight(const float density, const float threshold) {
    return clamp((density - threshold) / HARUKA_INSTANCE_FADE, 0.0, 1.0);
}

#endif // HARUKA_INSTANCE_DENSITY_GLSL
