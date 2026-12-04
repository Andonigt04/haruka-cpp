# 2026-11-27 — el líquido de serie; fuera la franja y las columnas

- **Tirones p98 ~170-200 ms en el juego** = `LiquidLevels::plan` (130-150 ms de CPU cada segundo): probaba uno a uno los pasos de
  "pedir el doble" (~3 800 disposiciones con ~350 peticiones). Ahora bisección sobre la secuencia de pasos + uniones sin reiniciar:
  0,45 ms, la MISMA disposición (60 presupuestos sobre las peticiones reales: 0 diferencias). Test CPU `liquid_levels_plan_cost`.
- **Picos facetados** = el dibujo: la normal de los niveles integrados salía de la bilineal (salta en cada borde de columna).
  `iso_mesh.vert` `colGrad`: normal continua.
- **El presupuesto del líquido se medía mal dos veces**: (1) `planCells` cobraba 2^L pasos por paso de la raíz y los integrados
  van a x1 (32 pasos reales en el 3D de 0,48 m, no 256) → usaba 1,6-2 ms de 7,5 y no ponía 3D; (2) `LiquidSea` planificaba con
  1/60 fijo y a 31 fps se pasaba (9,4-10,8 ms) sin recortar. Ahora con los pasos medidos (producto de `ratio`) y el frame real.
- **`ApicFluidCalmFoam`**: el caso marginal de 20 cm rompía de verdad (Weggel, playa 1:56 sin escalones desde las celdas
  cortadas) → 12 cm; el tubo antes del vuelco: aire con agua encima POR ENCIMA del reposo = vuelco (el labio).
- **El líquido `LiquidSea` de serie** (Andoni: "nueva por defecto y quitar la antigua"); **borrados** `LiquidPatch` (la franja),
  `WaterColumns`, `PlanetWater`, `GpuWaterColumns`, `GpuSparseSolver`, `water_columns*.comp`, `sparse_bicgstab.comp`,
  `lib/bicgstab.glsl`, `lib/node_surface_view.glsl`, el arranque acelerado del agua, la relajación del mar abierto hacia las
  columnas y sus tests. El mar abierto corre solo; fuera del líquido, cota = marea + mar abierto entero; el líquido lee la
  velocidad de fuera del mar abierto (antes, dentro de su zona, leía la suya). Probado y quitado: dejar de refinar columnas bajo
  el líquido (peor en A/B ×2: su lazo de ms gastaba fuera lo liberado). Juego en la rompiente: 23,2 → 18,6 ms, p95 38 → 20 ms.
  Copia de lo borrado (con los cambios sin commit): `build/backup_2711/`.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4756)._
