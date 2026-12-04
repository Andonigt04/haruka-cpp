# 📋 Shaders en lista — desactualizados o huérfanos, sin sustituto (2026-10-18)

El terreno de respaldo de `planet/` se borró (teselado, biomas, anillo cercano, `textured.frag`,
`wire.*`, `terrain_cull.comp` y el ajuste `GpuPatchCull`); queda `planet/simple.vert/.frag` como respaldo
básico con `HARUKA_TERRAIN_V5=0`. Lo de abajo NO se borra: es estándar o útil y nada lo sustituye hoy.

| Qué | Estado | Decidir |
|---|---|---|
| **IBL** (`cube_capture.vert`, `equirect_to_cubemap`, `irradiance_convolution`, `prefilter_env`, `brdf_lut`) | La clase existe pero `_ibl` nunca se crea; solo lo compilan los tests. El ambiente difuso ya sale de `sky_light`; el **reflejo especular del entorno** no lo da nadie | Conectarlo al cielo físico o borrarlo |
| `lib/sky_sh.glsl` | Ambiente en armónicos esféricos (gemelo de `SkyAmbient`). Solo lo usaba `biome.frag`; ahora solo un test | Usarlo en el v5/props o borrarlo |
| `lib/prop_layer_debug.glsl` | Vista de SPAWN del editor (dónde nace cada capa de props). Solo la tenía `biome.frag`; el v5 no la tiene | Portarla a `terrain_node.frag` |
| `lib/terrain_deform.glsl` | Gemelo GLSL de `TerrainDeform.h`; no lo incluye ningún shader | Usarlo o borrarlo |
| Tests `TerrainLighting` / `TerrainShadow` | Medían que el terreno responde al Sol y recibe sombra, sobre `biome.frag`. Borrados con él; **el v5 no tiene equivalente** | Portarlos al pase de nodos |
| Bloque `ClipParams` (binding 13) y anclas del anillo en `Planet::render` | Restos del clipmap: ya no los lee ningún shader | Limpiar el C++ |
| `TestWaterGPU.cpp`: la función del mar con `planet/ocean_far.vert` | Sin uso desde 5025b4f y sus shaders no existen | Borrar |

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 2096)._
