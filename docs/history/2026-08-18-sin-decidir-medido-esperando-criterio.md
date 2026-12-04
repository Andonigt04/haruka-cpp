# 🤔 Sin decidir (2026-08-18) — medido, esperando criterio

**El maestro de biomas se hornea a 25× lo que se sube.** `upload 18750x9375 -> 3750x1875`: se evalúan
25 píxeles por cada uno que llega a la GPU. Son **14,6 s de los 21 s** del arranque en frío.
Hornearlo a la resolución de subida lo dejaría en <1 s (arranque ~6 s), a cambio de perder el maestro
que el streaming futuro querría y de re-hornear al subir la calidad de terreno.

**393 líneas de solver a mano** (`integrateForces`, `broadPhaseAABB`, `detectCollisions`,
`resolveCollisions`, `resolveStaticCollisions`) = el **19 % de `PhysicsEngine.cpp`**, alcanzables
solo con `HARUKA_JOLT=0`. No es código muerto por accidente, pero obliga a hacer cada cambio dos veces
o se pudre en silencio — y Jolt cuesta 0,02 ms/frame.

**Escalones en las costuras de la colisión lejana**, medidos y publicados en cada rebuild:
`0.5 km:0.51 m · 2.0 km:2.38 m · 8.2 km:9.07 m · 131.1 km:113.63 m`. El arreglo acordado (sin
implementar) es **costura bloqueada**: sustituir la altura de los nodos del borde exterior del anillo
fino por la interpolación lineal de sus dos vecinos gruesos — el valor que `terrainRingSeamStep` ya
calcula para MEDIR el error. Toca solo el perímetro y la sonda existente lo verifica (pasaría a
`0.00 m`). ⚠️ Baja la fidelidad para ganar continuidad. Alternativa de fondo: los anillos lejanos
sobran el día que haya raycast contra la función de altura.

**Un test que vigile los `.spv`.** Un fallo de compilación a SPIR-V es invisible: el motor cae al GLSL
del driver, se ve igual y los tests pasan. Comparar `assets/shaders/**` contra los `.spv` del build
sería barato y taparía un agujero real.

**Tres duplicados exactos de shader sin fusionar** (cosmético, 6 ficheros → 3):
`planet/clipmap.vert` = `planet/ocean.vert` · `equirect_to_cubemap.vert` =
`irradiance_convolution.vert` = `prefilter_env.vert` · `screenquad.vert` = `brdf_lut.vert`.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3553)._
