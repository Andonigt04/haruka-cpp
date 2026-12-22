#pragma once
/**
 * @file InstanceDensity.h
 * @brief Instancias que siguen una DENSIDAD CONTINUA, sin cortes: cuánta hay en un punto y cuánto se ve cada una.
 *        Gemelo de `assets/shaders/lib/instance_density.glsl` (mismas operaciones, en el mismo orden).
 *
 * ── POR QUÉ ASÍ (docs/guides/MATERIALES.md, "La vegetación, sobre el campo") ─────────────────────────────────
 * Una mancha de hierba "aquí sí, allí no" tiene que ser una densidad que sube y baja suave, no una celda que dice sí
 * y la de al lado no. Y donde la densidad baja, las instancias no se cortan en un borde: cada una tiene su UMBRAL
 * propio (un hash suyo) y, cuando la densidad pasa por debajo, se ENCOGE hasta desaparecer a lo largo de `fade`.
 *
 *   densidad = regla de la capa (clima y forma, `PropLayer::coverage`) × mancha (`clumpFactor`) × `density`
 *              × lo que AGUANTA ENCIMA (`buryM` frente al espesor del material de arriba del campo de suelo)
 *   peso     = clamp((densidad − umbral) / fade, 0, 1)        umbral ∈ [0, 1 − fade)
 *
 * Con densidad d se ven (peso > 0) d / (1 − fade) de las instancias, y del todo (peso 1) (d − fade) / (1 − fade);
 * con d = 1, todas enteras. Como la densidad es continua en el espacio, el peso de cada instancia también: nada
 * aparece ni desaparece de golpe al moverse por el mundo ni al nevar.
 *
 * Sin estado y sin cámara: el detalle por píxeles y presupuesto de ms decide CUÁNTOS candidatos se miran, nunca cuál
 * se ve en un sitio (eso solo depende del mundo).
 */
#include <algorithm>
#include <cstdint>

namespace Haruka::World::Props {

/// La parte de la densidad a lo largo de la cual una instancia crece de nada a entera.
constexpr float kInstanceFade = 0.15f;

/// [0,1]: cuánto deja crecer lo que hay encima. `buryM` = espesor con el que ya no se ve (0 = no le afecta); empieza a
/// perderse a una cuarta parte de él. Smoothstep, como el GLSL.
inline float instanceBuried(float buryM, float thicknessM) {
    if (!(buryM > 0.0f)) return 1.0f;
    const float e0 = 0.25f * buryM, e1 = buryM;
    const float t = std::clamp((thicknessM - e0) / (e1 - e0), 0.0f, 1.0f);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

/// La densidad [0,1] en un punto: `rule` = regla de clima/forma × mancha (lo que ya da la capa), `layerDensity` =
/// `PropLayer::density`, y el campo de suelo (espesor del material de arriba).
inline float instanceDensity(float rule, float layerDensity, float buryM, float thicknessM) {
    return std::clamp(rule * layerDensity, 0.0f, 1.0f) * instanceBuried(buryM, thicknessM);
}

/// El umbral propio de una instancia, de su semilla (cualquier hash de 32 bits del mundo): [0, 1 − fade).
inline float instanceThreshold(uint32_t seed) {
    // El mismo mezclado que `harukaInstanceThreshold` (lib/instance_density.glsl): enteros, igual en CPU y GPU.
    uint32_t h = seed;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return float(h >> 8) * (1.0f / 16777216.0f) * (1.0f - kInstanceFade);
}

/// Cuánto se ve la instancia [0,1] (multiplica su escala): 0 por debajo de su umbral, entera a `fade` por encima.
inline float instanceWeight(float density, float threshold) {
    return std::clamp((density - threshold) / kInstanceFade, 0.0f, 1.0f);
}

} // namespace Haruka::World::Props
