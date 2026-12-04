# ✅ LA VOLUTA SALE (2026-09-07) — y lo que la desbloqueó fue CONCENTRAR, no apretar

Historia completa porque las dos hipótesis intermedias eran falsas y las dos llegaron a escribirse aquí:

1. ❌ *"el adelanto de cresta vive en `sin φ = 0` y no puede mover el jacobiano"*. **FALSO**: el
   desplazamiento es `H·cos φ·(1+g·cos φ)` y su derivada `−H·sin φ·(1+2g·cos φ)` — entra por el producto.
2. ✅ Había un **error de derivada** real: se acumulaba `(1+g·cos φ)` en vez de `(1+2g·cos φ)`, o sea
   la mitad del efecto del adelanto, en la magnitud que decide si la ola rompe. Arreglado en los dos
   gemelos (alimenta también la NORMAL) y verificado contra la derivada numérica de
   `oceanDisplacement` — el gemelo del desplazamiento completo, que tampoco existía y es lo que
   permite que la fórmula deje de ser su propio juez: `peor |analítico − divergencia| = 0,0004`.
3. ❌ *"la voluta se descarta: haría falta ×8 de escarpado, y `OCEAN_MIN_QUAD_M = 4 m` no la
   representa"*. **Las dos partes eran falsas.** El techo de 4 m era del **clipmap borrado**; el
   `quadM` sale ahora del nodo del quadtree. Y el ×8 salía de intentar que UN tren plegase contra los
   otros siete.

**La causa real, medida con los autovalores del mapa horizontal** (playa 1:20, peor punto):

```
              lambda1  lambda2    det
 12,0 m        0,673    0,746    0,502
  8,0 m        0,286    0,552    0,158
  5,0 m        0,192    0,722    0,138
```

El escarpado por divergencia ya pasaba de 1 (`max(1−jac) = 1,162` a 8 m): compresión sobraba. Pero se
**repartía entre las dos direcciones**, y un determinante no se anula así — hace falta que UN autovalor
cruce el cero. La refracción alinea los trenes sólo en parte (un tren oblicuo de 70° entra a 38° con
5 m de fondo, no a 0°).

**`oceanBreakerGain` / `harukaBreakerGain`**: refuerza el semieje horizontal del **tren 0 refractado** —
crestas paralelas a la orilla, como se organiza un surf real — en vez de repartir más entre los ocho.
Gateado por el índice de rompiente arrancando en el **0,78 clásico** (no en el 0,60 del adelanto:
peraltarse es una cosa y volcar es otra). Resultado:

```
                max(1-jac)   min(det)   horiz max
OCEANO 12 m       0,580       0,502      3,028 m   <- sin tocar, el refuerzo no llega
OCEANO  5 m       1,458      -0,121      9,787 m   <- PLIEGA  (lambda = -0,127 y 0,948)
OCEANO  3 m       1,355      -0,086      7,564 m   <- PLIEGA
CHARCA 0,30 m     0,403       0,601      0,879 m   <- IDENTICA a antes de todo esto
```

⚠️ **Y sin refracción NO pliega** (det +0,064 contra −0,055 con ella). Las dos mitades juntas son lo
que demuestra que el mecanismo es la CONCENTRACIÓN y no simplemente más compresión; las dos están
fijadas como CHECK.

⚠️ **La regresión de 2026-08-29 no puede volver, y está medida como guarda en `ocean_break_fold`**: el
índice de rompiente no llega a 0,78 en una charca, y el refuerzo es una FRACCIÓN de `oceanHorizAmp`,
que ya escala con la amplitud. Charca de 30 cm con fetch de 100 m: horizontal máx **0,879 m** sobre
celdas de 4,4 m, determinante **+0,609**.

⚠️ **A 1,2 m de fondo NO pliega, y es correcto**: ahí el límite de rompiente ya ha aplastado la
amplitud (`Σamp ≤ 0,55·d`). La voluta vive en la BARRA, no en la orilla — donde rompe una ola de verdad.

⚠️ **EL COSTE, sin verificar en pantalla**: el desplazamiento horizontal pasa de 5,66 a **9,79 m** a 5 m
de fondo (~15 % de la longitud de onda local, geométricamente plausible para una cresta que se lanza).
Nadie ha mirado si la malla del agua lo lleva sin estirones visibles.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3429)._
