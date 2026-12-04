# 20-09 — «el viento me mueve solo»: no era el viento, era el frame (CERRADO con números)

Sonda `HARUKA_WIND_DIAG=1`: deriva 0,000 m/s parado, pies en el suelo 90-100 %. Lo que pasaba era
el frame: 67-98 ms. Volcado de GPU (`HARUKA_PROF_LOG=120 HARUKA_NO_VSYNC=1`, costa): `v5.agua`
10-16 ms, nubes 11-30, terreno seco 5-9, `compute.prepare` 14 a ráfagas.

- **Nubes: 64 → 24 pasos** (`HARUKA_CLOUD_STEPS`). Medido contra 256 pasos: 1,2 → 2,4/255; alcance
  igual; **el Sol igual** (r 0,202/0,206, fase ×1,10, exigido ahora por el banco 6-L). En juego 16 → 9-11 ms.
- **Nubes: rayas horizontales** (ya estaban): planos de muestreo coherentes anclados en la cámara.
  Muestreo estratificado por tramo en `cloud_vol.frag`. Andoni: «ya no está». `HARUKA_CLOUD_PNG=<dir>`
  vuelca la vista rasante desde el suelo (el banco no la tenía y no las veía).
- **Agua: 98 % vértice** (A/B de viewport en el banco, `agua.costa_*`). Desglose a 256²: suelo de
  vértices 34 %, Gerstner 28 %, ruidos 9 %, pendiente del fondo 8 %, dir fp64 8 %. Hecho: ruidos
  ×3 → ×1 (`harukaTerrainDetailNoises`, bit a bit igual): 5,39 → 4,62 ms. `WATERFIX=0` demostró
  que los parches de costa NO son el coste. Lo que queda es número de vértices: sólo se baja
  dibujando el agua con menos vértices que el terreno donde las olas no los necesitan.
  **HECHO (20-09, tarde) — el agua tiene su propia zancada por nodo** (`Water::waveQuadMinM` = 2 m y
  `Water::waveVertexPx` = 2 px; `HARUKA_WATER_QUAD_MIN` / `HARUKA_WATER_VERTEX_PX` para medir, 0 =
  como antes). Nunca más fina que la del terreno; la física no cambia porque lee el quad DIBUJADO
  (`waterQuadAt`, que ahora devuelve el del agua). Medido intercalado (3+3, banco de costa 256²):
  VK 6,16 → 5,37 ms (−13 %); GL 4,73 con lo nuevo; 11 de 92 nodos con más zancada que el terreno.
  El histograma nuevo del banco (`nodos de agua … por zancada`) dice DÓNDE están los vértices: 58
  de los 92 nodos a zancada 2 (nivel 14, quads de 5-10 m, sub-píxel a 256²), y el tope ahí lo pone
  la ley del terreno (constante 8/errorPx + colisión), no las olas. **Lo que NO se hizo, medido**:
  un tope fijo de zancada 4 da −60 % (1,97 ms) pero mata el tren de 137 m visto desde 5 km (7 px
  allí; el test «la ola viaja» cae) y baja la rugosidad de 0,68 a 0,24 desde 200 m; con 8, −78 % y
  negros en la línea del mar. En el juego (1080p) el grueso son niveles 14-16 a zancada 4 entre
  150 m y 3 km: 2,4-4,8 m de quad = 3,6 vértices por ola de 8,7 m, el mínimo visual para el tren
  más corto, que allí mide 10-60 px. Bajar más = perder trenes visibles: decisión de Andoni con los
  dos mandos y `HARUKA_PROF_LOG` (`v5.agua`). La salida estructural de verdad sería llevar los
  trenes cortos a la NORMAL (por píxel) y dejar la geometría a los largos con malla ×4 más gruesa —
  pero la altura de la física ya no sería la dibujada en ±0,3 m (los trenes cortos), y eso es
  disparidad: no se toca sin que él lo decida.
- ⚠️ `tests/baseline/` ha desaparecido del árbol de trabajo (20-09, 21:02; `git status` lo da
  como borrado, y `.gitignore` tiene `test/baseline/` —sin la «s»—). Sin él `baselineMetric` no
  comprueba nada: el banco pasó de 460 a 420 comprobaciones (−37 en nubes, −1 en RHI, agua y
  escena). Los valores aprobados hoy (`agua.costa_ms`, `nubes.pase_24pasos_ms_1080p`) estaban
  sólo en esos ficheros sin commit. `git checkout -- tests/baseline` recupera los de HEAD; los de
  hoy están en las notas de esta sesión (VK agua.costa 4,618 · costa_vertice 4,617 ·
  nubes 24 pasos 293,1 · 64 pasos 580,3; GL 5,686 · 5,553 · 423,1).
- `compute.prepare` 14 ms a ráfagas = 170 nodos × 0,08 ms del presupuesto elástico (por diseño, ver
  `init` del renderer: «la fidelidad depende de esta tasa»). No tocado.
- ✅ El banco de Vulkan se colgaba 2 de 7 tandas (`vkQueueSubmit = -4`, device lost). CERRADO
  (20-09, tarde): era la **cache de shaders en disco de NVIDIA** (`__GL_SHADER_DISK_CACHE`, driver
  615.71.09). Reproductor `vk NodeWaterDraws` 35 % / `vk TerrainNodeCoverage` 40 %, siempre en el 2.º
  o 3.º frame de un renderer nuevo, 4,3 s de `vkDeviceWaitIdle` y -4 (o bloqueo mudo). Con la cache
  apagada 0/20 intercalado con 5/10 con ella; con una cache nueva y vacía la corrida que la escribe
  pasa y las que la leen cuelgan 2/12 (el driver cargando el pipeline, no una entrada corrupta).
  Descartado con ≥10 corridas cada uno: contenido (instancias bit a bit iguales al frame anterior),
  pase de agua, cosido, partición somera, present mode, Wayland/X11, barreras, reuso del command
  buffer, anillo de descriptores, timestamps. RADV 0/10. El banco la apaga en `main`
  (`HARUKA_NV_SHADER_CACHE=1` para volver a medirlo). **El juego NO se ha tocado**: si cuelga al
  arrancar en Vulkan, es esto (`__GL_SHADER_DISK_CACHE=0 ./build/bin/survival`). De paso, dos
  hazards reales que la validación de sincronización sacó y que NO eran la causa: la dependencia de
  subpase sin la profundidad (WAW del clear) y `renderFinished` único para todo el swapchain (VUID
  00067) → uno por imagen. `endFrame` ahora loguea el resultado de `vkDeviceWaitIdle`, el frame y
  los ms.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3758)._
