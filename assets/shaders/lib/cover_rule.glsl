#ifndef HARUKA_COVER_RULE_GLSL
#define HARUKA_COVER_RULE_GLSL
// ================================================================================================
// LA REGLA DE LA CUBIERTA: cuánta hay de una capa (hierba…) en un punto. UNA función para quien la siembra
// (`ground_seed.comp`, una instancia por candidato) y para quien la pinta de lejos (`terrain_node.frag`, donde una
// brizna ya es menos de un píxel): la misma hierba en los dos, sin borde. Gemelo de CPU: `coverLayerRule` +
// `instanceDensity` (GroundCover.h, InstanceDensity.h).
// Necesita antes: lib/biome_soft.glsl, lib/world_noise.glsl, lib/instance_density.glsl.
// ================================================================================================

/// `softBand` (PropLayer.h): 1 dentro de [lo, hi], degradado `f` a cada lado.
float harukaCoverBand(const float v, const float lo, const float hi, const float f) {
    if (f <= 0.0) return (v >= lo && v <= hi) ? 1.0 : 0.0;
    if (v < lo) return smoothstep(lo - f, lo, v);
    if (v > hi) return smoothstep(hi + f, hi, v);
    return 1.0;
}

/// Las bandas de clima y forma de una capa: bandA (humedad, temperatura), bandB (pendiente, suavizado), bandC (cota).
float harukaCoverBands(const vec4 bandA, const vec4 bandB, const vec4 bandC, const float elevM, const float slope,
                       const float tempC, const float hum) {
    return harukaCoverBand(hum,   bandA.x, bandA.y, bandB.z)
         * harukaCoverBand(tempC, bandA.z, bandA.w, bandB.z)
         * harukaCoverBand(clamp(slope, 0.0, 1.0), bandB.x, bandB.y, bandB.z)
         * harukaCoverBand(elevM, bandC.x, bandC.y, bandB.w);
}

/// La regla (bandas × bioma suave × mancha × lo que deja crecer lo construido encima). Los parámetros son los de
/// `CoverLayerGpu`: bandA, bandB, bandC (cota, mancha), ids. Quien mira muchas capas en un punto (el terreno de lejos)
/// llama a las tres piezas y no repite el bioma ni la mancha.
float harukaCoverRule(const vec4 bandA, const vec4 bandB, const vec4 bandC, const uvec4 ids, const vec3 dir,
                      const double radiusM, const float elevM, const float slope, const float tempC, const float hum,
                      const float fertility) {
    float rule = harukaCoverBands(bandA, bandB, bandC, elevM, slope, tempC, hum);
    if (rule <= 0.0) return 0.0;
    rule *= harukaSoftBiomeWeight(elevM, slope, tempC, hum, ids.x);
    if (rule <= 0.0) return 0.0;
    rule *= harukaClumpFactor(dir, radiusM, bandC.z, bandC.w, int(ids.z));
    return rule * fertility;
}

#endif // HARUKA_COVER_RULE_GLSL
