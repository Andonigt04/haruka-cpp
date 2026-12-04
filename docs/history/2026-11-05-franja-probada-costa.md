# La franja, probada en la costa (2026-11-05)

`LiquidPatch` es ahora una franja periódica de través: largo = media ola de pico (12-60 m), X hacia donde sube el fondo (o con el viento),
ancho = lo que dé el presupuesto (`kBudgetMs` 24, `HARUKA_LIQUID_BUDGET_MS`). `HARUKA_LIQUID_PROBE=<carpeta>` mide el bolsillo de aire sin parar el
frame. Con `HARUKA_HOS_WIND=15`, logs `build/crashlogs/strip_*`:
- **31,0899 / 126,066**: franja de 18,4 m de largo y 128 520 celdas de 0,12 m (4,8 m de ancho) a ~22 ms de GPU, estable. **0 rizos.**
  Calado 8,3 m: el lecho no entra en la franja y el fondo es el falso (1,5 m). Cota en el borde −0,03..+0,04 m frente a rms 0,19 m del mar abierto.
- **31,08 / 126,10**: terreno a +2 m, sin agua: no se crea franja. `[Agua]` da "cota nan" en seco.
- El medidor no ha saltado nunca en el juego: no está comprobado con un rizo de verdad.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4140)._
