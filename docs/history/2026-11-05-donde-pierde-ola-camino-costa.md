# Dónde se pierde la ola camino de la costa (2026-11-05)

`HARUKA_WATER_TRANSECT=<s>` (Planet.cpp): recorrido fijo desde la cámara hacia lo hondo. 31,0899 / 126,066, `HARUKA_HOS_WIND=15`, λp 36,5 m, 4 ventanas de 60 s,
log `build/crashlogs/transect_1105_2134.log`:

| tramo | fondo | celda | peso mar | relax | sd columnas | sd de lo que se dibuja |
|---|---|---|---|---|---|---|
| 0-150 m | 8-11 m | 4,4 m | 0 | **0** | 0,01-0,03 m | 0,03-0,04 m |
| 200-1 200 m | 12-40 m | 17,4 m | 1 | **0** | 0,01-0,10 m | 0,08-0,22 m |
| 1 600-6 400 m | 69-330 m | 70-279 m | 1 | **0** | ≤ 0,01 m | 0,08-0,23 m |

**El traspaso mar → columnas vale 0 en todo el recorrido.** `relaxTarget` pide a la vez kh ≥ 2 (fondo ≥ 11,6 m) y celda ≤ λ/4 (9 m); aquí las celdas de 4,4 m acaban a ~175 m,
con 11 m de fondo, y más allá ya son de 17,4 m: nunca se cumplen las dos. En esa misma frontera el mar deja de dibujarse (peso 1 → 0) y la ola cae de ~0,14 m a ~0,035 m de golpe.
El banco `columns_relax_coast` pasaba porque sus celdas son finas también en lo hondo.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4150)._
