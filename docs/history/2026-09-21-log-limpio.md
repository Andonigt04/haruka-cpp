# 21-09 — LOG LIMPIO (Andoni: «limpia los logs de terreno y del selector de GPU, la detección, etc.»)

- El nivel por defecto del logger pasa de DEBUG a **INFO** (`Logger.cpp`): las trazas `[DEBUG]`
  (colliders de props, escalas, listas de GPU) salían en cada sesión. `HARUKA_LOG_LEVEL=debug` o
  `HARUKA_DIAG=1` las devuelven.
- GPU: cuatro bloques (pre-resolución, lista del VK, lista de la aplicación, elegida) → **una línea**
  `[RHI/VK] GPU = <elegida> (ajuste del juego|automatica|via HARUKA_VK_GPU) · vistas: a, b, c` más
  `Backend activo`. Swapchain extent/recreación e ImGui a DEBUG.
- Terreno/física/vox por frame o por reconstrucción → `HARUKA_LOGDIAG` (sólo con `HARUKA_DIAG=1`):
  `sel N -> dibujados`, anillo cercano (SIN suelo / publicado / suelo CERCANO / twist / escalón),
  paredes de cueva, chunks vox (generados, mallados, dibujados, syncVoxColliders, props retirados,
  ventana de recorte, trazos), `[Mar] celda del agua`.
- Detalle del arranque del planeta → DEBUG: capas «gana», capas decodificadas, pipelines, pasos de
  build (shaders/mesh/orilla/macro/bioma/altura ok), BakeCache cached/upload, bisección, NearGround,
  recorte volumétrico, paredes con la roca. Quedan a INFO: `build 'Earth': radius=…`, clima del
  planeta, `agua SI …`, array de terreno, pool de nodos, hierba, `init OK`, `[Mar] viento del mar`.
- Sin verificar: el log del juego con estos cambios (no se ha lanzado); nada del banco depende de
  DEBUG (`haruka_tests` 332 797 OK, `gl hierba` 15 OK después del cambio).

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3946)._
