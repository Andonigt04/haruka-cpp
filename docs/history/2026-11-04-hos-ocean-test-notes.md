# HOS ocean tests: what motivated each

- **Date:** 2026-11-04
- **Component:** tests (TestHosOcean)
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `tests/Physics/Fluid/TestHosOcean.cpp`:3

```
// Andoni, 2026-10-24: las columnas no valen en agua honda (kh > 3); el HOS tiene la dispersión exacta
// a cualquier kh y la no linealidad sale de las ecuaciones. Cada propiedad contra su solución conocida
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:165

```
// Medido (2026-10-24): con rotura 369 roturas y −46,5 % en 60 periodos; sin ella revienta; la baja
// 0 roturas y 0,0 %. ⚠️ Pendiente comparar la pérdida con canales (Tulin y Waseda 1999).
// Portadora en el modo 4 de 64: sus armónicos (hasta el 7º) quedan lejos de la cola, donde actúa el
// sumidero (ver `HosOcean::tailSink`). ⚠️ Con el modo 8 el 3er armónico caía en él y el sumidero
// hacía de rotura: con y sin rotura se perdía lo mismo, 36 % (medido).
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:397

```
// Medido (2026-10-24, `SPINUP_T=1500`, 857 s de CPU): g·t/U 865 / 1297 / 1500 → Hs 0,116 / 0,166 /
// 0,203 m (observado 0,109 / 0,148 / 0,165), λ pico 1,70 / 3,40 / 3,40 m (observado 1,66 / 2,50 /
// 2,89; va a saltos de modo). Antes de g·t/U ≈ 400 va con retraso: la semilla (en la Tierra, olas de
// cm con tensión superficial, que aquí no hay). En la suite va corto (g·t/U 100: que no reviente);
// con `SPINUP_T` ≥ 800 compara con lo observado. `SPINUP_N` puntos, `SPINUP_L` lado inicial en U²/g.
// ⚠️ La celda inicial no puede bajar de ~0,004·U²/g: con 0,002 (N 128 en 0,25·U²/g) la ola más corta
// que empuja el viento (c ≈ U/20) crece a ~0,4/s, más que lo que la rotura frena, y revienta en
// g·t/U ≈ 70 (medido). Con 0,004 (N 128 en 0,5·U²/g, pasos ω·h 2) aún revienta en g·t/U ≈ 216: la
// etapa inicial va al límite (la rotura llega justo). Con N 128, empezar en 1·U²/g (celda 0,008).
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:423

```
// quepa la cola corta, donde el viento mete la energía (Andoni 2026-10-24: N 128 → 256).
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:429

```
// CAOS CON SEMILLA, SOLO PARA EL EXPERIMENTO (Andoni 2026-10-25: "semilla pero temporal para
// tests"): en vez de la calma, ruido BLANCO —un valor al azar por punto, todos los modos por
// igual, ninguna forma de espectro— de Hs `SPINUP_SEED_HS`·U²/g, φs = 0. Para ver si la física
// olvida el principio y llega a lo observado igual que desde la calma.
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:491

```
// LA VALIDEZ DE LA SERIE (2026-10-25): la ola más corta de la malla, k_máx = π·N/L, con Hs
// encima: si k_máx·Hs pasa de `SPINUP_KH` (2) la serie de orden 3 diverge en la escala de la
// malla y revienta (medido: N 256 con celdas de 8 cm a k_máx·Hs ≈ 4,3 en g·t/U 600-680; el
// sumidero ×10 solo lo retrasaba). La malla tiene que engrosar a la vez que crece el mar.
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:1424

```
// EL MAR TIENE MEMORIA (2026-11-04, Andoni: "clima a ritmo físico" y el mar vivo con su pasado): un mar de temporal
// (el arrancado que sirve el juego, `bakes/hos_sea.bin`, a su viento) y luego el viento AMAINA. Las olas que dejó no
// se borran: el viento ya no las empuja (Plant: solo las más lentas que él) y se apagan por su propia física
// (rotura, viscosidad), que con olas poco empinadas es lenta — es el MAR DE FONDO. Nada de esto se le dice al mar:
// es el mismo HOS con el viento que cambia. El trozo crece con la regla del arranque (`needsDoubling`); amainando
// no dobla. CONTRAPRUEBA: lo que daba elegir el mar por el viento de ahora (las bandas de `OpenSea` hasta 04-11):
// el mar maduro del viento flojo, Hs 0,243·U²/g (SPM 1984).
// ⚠️ Levantar el temporal desde la calma o desde caos a N 64 en la suite NO sirve (medido 04-11: g·t/U 1 000 desde la
// calma → Hs 0,024 m contra 0,12 observado; con caos, g·t/U 300 → 0,007 m): el viento mete la energía en escalas que
// a esa malla apenas caben. Por eso parte del mar ya arrancado. `HOS_STORM_STATE=archivo` para otro.
```
