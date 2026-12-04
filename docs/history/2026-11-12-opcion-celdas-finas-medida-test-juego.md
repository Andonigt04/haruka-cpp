# Opción A (celdas finas) medida en un test, no en el juego (2026-11-12)

Andoni eligió A para el rizo, "pero el performance tiene que ser decente", y pidió tests reales en vez de pasadas por el juego.
Test de GPU `ColumnsFineCoast` (`haruka_tests_rhi vk ColumnsFineCoast`, log `build/crashlogs/finecoast_1112_2255.log`):
- **Montaje**: el lecho es el del transecto medido (31,0899 / 126,066: de 0,94 m en la orilla a 17,7 m a 1,2 km) en una franja de 1,3 km × 140 m (0,18 km²).
  El mar entra con la regla de `OpenSea::relaxTarget`: JONSWAP de 15 m/s, Hs 0,68 m, λp 36 m. Encima hay viento de 15 m/s.
  El paso es asíncrono y repartido por el pool, como `PlanetWater`, y se mide con los scopes `agua.columnas`.
- **Resultados**, con los 150 últimos s de 300 (CPU medida sin el mar de fuera, `COLUMNS_FINE_NORELAX=1`):

| celda | GPU ms/paso (NH) | GPU ms/frame a 60 fps | CPU ms/paso | Hs a 1 m de fondo | \|u\| rms a 1 m | pendiente rms a 1 m | rompen |
|---|---|---|---|---|---|---|---|
| 4,3 m | 2,56 (2,04) | 0,43 | 1,1 | 0,276 m | 0,11 m/s | 0,015 | 0 |
| 2,2 m | 7,44 (6,08) | 1,24 | 2,5 | 0,262 m | 0,17 m/s | 0,022 | 0 |
| 1,1 m | 27,8 (22,1) | 4,64 | 8,5 | 0,320 m | 0,23 m/s | 0,035 | 0 |

- **La altura de la ola en la orilla casi no depende de la celda**. Pasa de 0,68 m mar adentro a ~0,4 m a 8 m de fondo y a 0,3 m a 1 m (H/h 0,3, lejos de romper).
  Las celdas finas doblan la velocidad y la pendiente, pero **con ningún tamaño hay rotura ni rizo**: lo que falta es mar que entre en las columnas, no resolución.
- **Coste**: el NH es el 75-80 % de la GPU. A 1 m, solo 0,18 km² ya gastan más que todo el presupuesto del agua (4 ms). A 2 m cabe.
- **CPU**: `refreshGusts` (Phillips) evalúa por celda octavas de ruido hasta 2 celdas, aunque `phillips` sea 0, cada ~0,19 s.
  A 1 m eran 25 ms en serie, unos 5 con el pool. Es lo más caro de la CPU del paso fino.
- **Dónde se pierde la ola** (mismo test, celda de 2 m, una sola ola de λ 36 m y Hs 0,68 m con `COLUMNS_FINE_MONO=36`):
  - Con todo encendido: 0,68 m a 14 m de fondo, 0,51 a 8, 0,41 a 4 y 0,28 a 1. La teoría lineal (asomeramiento) da ~0,75 a 1 m.
  - Sin rozamiento, sin viento, con `HARUKA_NH_SKIP=0` o con la tolerancia NH a 1e-8: igual.
  - **Sin advección**: 0,68 / 0,57 / 0,58 / **0,65** m.
  - **La causa es la advección del momento**: toma la velocidad de la celda de aguas arriba (primer orden), con una viscosidad numérica ν ≈ |u|·dx/2 ≈ 0,15 m²/s.
    En los ~300 s que tarda en cruzar, deja la ola en ~0,3 de su amplitud. Es la caída "a un tercio entre 14 y 6 m" que se vio en el juego.
  - Una ola de λ 20 m muere entera (0,54 → 0,02 m) en los 160 m entre 14 y 11 m de fondo: kh 3,6-4,4, fuera de lo que vale una capa.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4184)._
