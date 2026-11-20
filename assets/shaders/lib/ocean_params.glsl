/**
 * @file ocean_params.glsl
 * @brief EL ESTADO DEL MAR, resuelto en la CPU y subido: la cota de la lámina (con la MAREA) y el reloj del mar.
 *        Gemelo de `TerrestrialPlanet::setOceanState` (`World/Water/SeaState.h`).
 *
 * Los trenes de olas, su fase, su ancla y su mar de fondo se fueron con el Gerstner (14-11): las olas son de la
 * física (columnas + mar abierto, `lib/node_surface_view.glsl` y `lib/open_sea.glsl`).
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
