# 🟢 TERRENO — EL 1 CM CUMPLIDO (2026-07-26). Y el "desaparece a veces" era AGUA FALSA

`render_collision_parity` dentro del keepRadius: **0.0001 m de media · 0.0003 m el peor · 0/200 fuera
de 1 cm** (venía de 0.0060 / 0.0177 / 34). Suite **19438 OK · 0 FALLOS** en frío y en caliente, y
también en una build **Release** (que es donde podía romperse en silencio, ver abajo). Detalle
completo y las trampas en memoria [[terreno-v3]].

**1. "El terreno desaparece a veces" = lagos-sello LEGACY que solo existían en la GPU.**
`terrain_gen.comp` conservaba de antes de F3 una rama de lagos por voronoi+hash que `sampleTerrainV2`
ya no tiene. Tallaba 60 m de cuenca solo en la malla y —lo grave— fijaba el nivel del lago en
`regionalElevKm` (una función del ruido de continentalidad, sin relación con la altura real) hasta
**1 km**, y para TODA la celda del hash (**~53 km de lado**). Con el terreno a 0.4 km eso es una lámina
de agua plana **600 m por encima del suelo**: el terreno desaparece debajo. Solo se emitía en chunks
finos → aparecía y desaparecía al refinar. Ahora el agua sale del CAMPO, igual que en la CPU.
⚠️ **Ningún test miraba el AGUA** — toda la escalera medía alturas. Nuevo guardián en `cpu_gpu_parity`
(hoy 0.0000 m), verificado no vacuo.

**2. El residuo de 6 mm NO era "ruido de float32 repartido"** (esa conclusión anterior era falsa): el
`sqrt`/`inversesqrt` de **double** del driver (Mesa/ACO) es ~**1e-8**, no IEEE, y ese desvío de la
dirección se multiplica por la escala del ruido. Arreglado con Newton sobre el recíproco
(`rsqrtExact`). ⚠️ **No rematar con Herón**: la división de double también es aproximada y empeora 50×.
**Regla: en el camino que casa con la CPU, en double solo `*`, `+` y `−`; raíces y divisiones, con
Newton.**

**3. `-ffast-math` era una mina.** Release compila con `-O3 -march=native -flto -ffast-math`, que
autoriza reasociar y fundir en FMA → la paridad se rompería **solo en Release**, con los tests (sin
`BUILD_TYPE`) en verde. Los ficheros del camino de altura llevan ya `-fno-fast-math -ffp-contract=off`.

**Lo que queda del terreno** (nada de esto bloquea): el meso sigue OFF por defecto — ya no mueve el
suelo (`giro` en frío 0.000 m) y ahora tampoco rompe el 1 cm, así que la decisión es solo si su detalle
compensa su coste. Y fuera del keepRadius el error sigue siendo de decímetros a metros **a propósito**
(ahí el LOD adelgaza); el 1 cm es el requisito donde se juega.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 824)._
