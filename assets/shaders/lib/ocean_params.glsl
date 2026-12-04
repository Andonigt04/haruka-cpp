/**
 * @file ocean_params.glsl
 * @brief EL ESTADO DEL MAR, resuelto en la CPU y subido: la cota de la lámina (con la MAREA) y el reloj del mar.
 *        Gemelo de `TerrestrialPlanet::setOceanState` (`World/Water/SeaState.h`).
 *
 * Waves come from physics (the liquid `LiquidSea` and the open sea, `lib/open_sea.glsl`).
 */
#ifndef HARUKA_OCEAN_PARAMS_GLSL
#define HARUKA_OCEAN_PARAMS_GLSL

layout(std140, binding = 29) uniform OceanParams {
    /// x = cota de la lámina sobre el nivel del mar base (m), MAREA INCLUIDA.
    /// y = 1 si el bloque trae datos válidos; 0 = el mar a su cota base.
    /// z = el reloj del mar (s).
    vec4 uOceanMisc;
};

/// La cota de la lámina en reposo (m), con la marea. 0 si nadie publicó estado.
float harukaSeaLevelM() { return (uOceanMisc.y > 0.5) ? uOceanMisc.x : 0.0; }

#endif // HARUKA_OCEAN_PARAMS_GLSL
