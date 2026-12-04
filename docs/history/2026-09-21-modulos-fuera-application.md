# 21-09 — MÓDULOS FUERA DE `application_*` (Andoni: «ya tengo el renderer; los módulos están todos en application_*»)

Plan acordado: `core/` = lo indispensable; `renderer/` = piezas + pases; `world/` (nueva) = planeta
y lo que hay encima (hoy `core/terrain` + `core/planet` + `game/`); `physics/ audio/ net/ ui/ scene/`
igual. Primero sacar los ★ de `ApplicationRender.cpp` sin mover ficheros; después UN commit de
`git mv` a `world/`.

**★ 1/5 hecho — props** (`src/Haruka/World/Props/prop_system.{h,cpp}`, 1 220 líneas): scatter global,
registro, mallas/materiales de prototipo, pase instanciado (cull, LOD, buckets), sombras, colliders
por parte, `breakAt`, estado persistente. `Application` reenvía en una línea (`breakPropAt`,
`propRegistry`, `serializePropState`…): Survival no cambia. `renderer/fallback_texture.*` para las
texturas de relleno (las usan props y construcción). Cifras: `ApplicationRender.cpp` 4 751 → 3 500;
`Application.h` 1 025 → 885 (18 miembros `m_prop*` → 1 `m_props`). Los props tienen ahora SU
`GPUInstancing` (antes compartían el de construcción): +1,9 MB host, y `beginFrame` propio.

**Sin verificar**: el juego no se ha lanzado con el corte (el banco RHI no tiene `Application`, así
que el pase de props sólo está probado por compilación; `gl hierba|nube` 147 OK, juego compila).
Riesgo concreto: el orden `beginFrame` → `refreshScatter` → `draw` es el mismo, pero el anillo de
instancias es otro objeto.

**★ 2/5 nubes** → `renderer/cloud_pass.{h,cpp}` (855 líneas): horneado del cielo en hilo, fundido,
deriva integrada, marcha a 1/N, composición. `CloudPass::enabled()` es lo que consulta el pase Y
el conmutador de `sky.frag`. `m_volumetricClouds` (24 miembros `m_cloud*`) → `m_clouds`.
**★ 3/5 post** → `renderer/post_pass.{h,cpp}` (301): `begin(w,h,editor)` decide escala/FXAA/bloom
y crea el target; `composite()` al final. `renderBloom`, `setupQuad`, `_postScene`, `m_bloom*`,
`m_present*`, `m_quadBuf` y los cuatro `RenderTarget` legacy sin uso se van.
**★ 4/5 alambre** → `renderer/collision_wire.{h,cpp}` (~380): la malla de Jolt + OBB/conos/mallas
de props + el autotest contra la función de altura. Queda en Application `renderMaterialPreview`
(102 líneas, editor: comparte los UBO de escena) y el diagnóstico de emisores.
**★ 5/5 red** → `net/entity_sync.{h,cpp}`: crear/mover/caducar entidades remotas en la escena,
`adoptWorldObject`, uuid local. `ApplicationNetwork.cpp` (126) se queda: son los reenvíos a
`DGS::Client`. Compila a nada sin `HARUKA_NETWORK`.

Cifras finales de la fase ★: `ApplicationRender.cpp` **4 751 → 2 024**, `Application.h`
**1 025 → 810**; `renderFrameContent` sigue en 1 380 líneas (cielo, escena, construcción, sombras,
terreno, fluido, lluvia — la LISTA de pases todavía es esta función). Sin verificar en el juego
(compila; `haruka_tests` 332 797 OK, `haruka_tests_rhi gl nube|hierba|agua` 219 OK).

**`git mv` a `world/` HECHO** (56 renombrados, en el índice; 95 ficheros con includes reescritos en
motor, tests, Survival y el editor `haruka/`; CMake de `haruka_simbase` actualizado):
```
src/Haruka/World/            weather_system, world_system(_provider), cloud_column, cloud_motion, ground_layer, noise_generator
src/Haruka/World/Planet/     planet, planetary_system, planet_fields, planet_geology, biomes, climate, geology, orbit, soi
src/Haruka/World/Terrain/    terrain_node*, terrain_lod/grid/detail/material/strata/deform/sample, base_field, cube_sphere, bake_util
src/Haruka/World/Water/      ocean_wave, water_fill
src/Haruka/World/Vox/        vox_world, cave_system, island_system
src/Haruka/World/Props/      prop_system, prop_*, zone_shape, instanced_object, prop_assembler, terrain_prop_field
```
`core/` queda con lo indispensable (+ scene/, components/, cache/, sky_ambient, propagation);
`game/` con character, spawn_system, construction/, inventory/, ports/, prefab/. Los renderers de
mundo (terrain_renderer, vox_renderer, grass_renderer, fluid_*) se quedan en `renderer/`.
Verificado: motor y juego compilan, `haruka_tests` 332 797 OK, `gl nube|hierba` 147 OK. El editor
`haruka/` tiene los includes cambiados pero NO se ha compilado (ya no compilaba antes).

**`renderFrameContent` ES LA LISTA** (25 líneas): `frameBegin → passCompute → passSky →
passSceneSetup → passSceneObjects → passProps → passPlanetUpdate → passShadows → passPlanet →
passGameWorld → passPrecipitation → passFluid → passClouds → post.composite → frameEnd`. Cada pase
es una función miembro con su trozo (el mayor, `passSceneObjects`, 288 líneas) y `RenderFrame`
lleva lo compartido (tamaño, target, contexto de escena, UBO por frame, contadores). Los `static`
de bloque pasan a `static` de función: mismo significado. Un cambio de semántica a propósito:
sin escena, `_iTotalDrawCalls` sigue siendo el tamaño de la cola (antes también). Sin verificar
en el juego (compila; `gl nube|hierba` 147 OK). Convertir cada `pass*` en clase es ya mecánico.
**Y tres pases más como módulo**: `renderer/sky_pass` (el fondo + `SkyPass::weather()`: lluvia,
nieve, viento, mojado y nieve acumulada integrados, aire — lo escribe sólo el cielo, lo leen
lluvia/fluido/nubes/props/sombras; `getSnowAccum`/`getGroundWetness` reenvían),
`renderer/shadow_pass` (sombra del sol + máscara cenital + `setGroundWet`; `skyMaskTexture()` para
la lluvia, `shadowReady()` para el UBO) y `World/Water/fluid_bridge` (las lambdas del `FluidHost`
que capturaban `this`, ahora `[ps]`). `ApplicationRender.cpp` 2 024 → **1 650**; `Application.h`
53 miembros. Compila motor y juego; `gl nube|hierba|agua` 219 OK; juego sin lanzar.
**Y cuatro más** (Andoni: «sigue con el mover líneas»): `renderer/scene_pass` (objetos +
construcción instanciada, 460 líneas; abre el pass sin clear y lo deja abierto para los props;
`pso()`/`perObjectUBO()` para props y preview), `Renderer/SceneUBO.h` (PerFrame/PerObject UBO +
bits de material, compartidos), `World/Vox/vox_system` (cuevas → Jolt + anillo del suelo cercano),
`renderer/frame_lights` (sol, luna, ambiente SH → UBO y planeta; diagnóstico de estrellas). Se fue
`_mainShader` (se creaba y nadie lo usaba). `ApplicationRender.cpp` **4 751 → 963**, `Application.h`
171 → 48 miembros. Test `net_entity_visible` actualizado a la primitiva `CHARACTER`. Compila motor y
juego; `haruka_tests` 332 805 OK; `gl nube|hierba|agua` 219 OK; juego sin lanzar.
Queda en `Application` lo de la aplicación: `frameBegin` (tamaño, post, near, clear), el resto de
`passSceneSetup` (flags de features, el `advance` de la física), `passPlanet` (orden terreno +
alambre + stats), precipitación (45 líneas), `renderMaterialPreview` (editor), `buildRenderQueue`.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3965)._
