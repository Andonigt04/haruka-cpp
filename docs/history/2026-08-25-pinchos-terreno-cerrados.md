# ✅ Sesión del 2026-08-25 — los pinchos del terreno, cerrados

Andoni los reportó y sobrevivieron a nueve causas medidas y descartadas. **La causa era de precisión y
ningún test podía verla: todos calculan en double.** Lo destapó mirar el VS Output en RenderDoc
(los pinchos estaban en la GEOMETRÍA) y medir el período de la estría sobre el PNG.

| qué | antes | ahora |
|---|---|---|
| **Dirección del vértice en FLOAT** (`terrain_node.vert` usaba `harukaCubeFaceToDirF`, el compute la de double) | **0,2148 m = 36 % del téxel**, ruido a la frecuencia de la malla | double, y el producto de magnitud planetaria también |
| Grietas entre nodos (T-junction del cosido) | 8-21 px en 7 encuadres | **0 en los 7** |
| Escalón entre niveles | 2,747 m | **0,785 m** (mapa del ABUELO en el hueco) |
| Grieta del morph por nodo | 10,07 m | **0 exacto** (morph por VÉRTICE) |
| Corrugado del sombreado | marco tangente inventado | ejes reales del téxel |
| Suelo de colisión reesculpiéndose al andar | ancla saltaba 3,785 m = **0,430 de celda** | **0,000 de celda** |

**Reglas que salieron de los intentos fallidos, y conviene no volver a romperlas:**

1. **El morph tiene que ser función SOLO de (nivel, posición del vértice).** En cuanto mira a los
   vecinos, dos nodos del mismo nivel con vecindarios distintos evalúan distinto el punto que
   comparten. Cinco parches murieron por esto (rampas, estrechamiento, apagado junto a vecino fino,
   clamp de arista, mapa por stride sin ajustar el morph).
2. **Un gemelo en double no puede medir un fallo de precisión float.** Es estructural: el instrumento
   y el fallo viven en aritméticas distintas.
3. **Un cambio que deja los números EXACTAMENTE iguales es un no-op.** Pasó dos veces en la sesión.
4. **¿Sobre cuántos puntos se ha medido?** El test de grietas daba 0 con UN encuadre (1030 m) y 21 con
   siete — la altitud que se medía era la más limpia de todas.

**Borrado por medida:** el morph por ARISTA entero (2,747 m con y sin él; 8/11 px en GPU antes y
después). Eran dos capas de parche que no cerraban nada.

**Herramientas nuevas:** vista de depuración **5** (nivel/cara/stride exactos por píxel, para leer con
`readPixels` y atribuir un agujero) y **6** (la normal como color). `HARUKA_CHAR_STEPUP` /
`HARUKA_CHAR_STEPDOWN` para A/B-ear el controlador sin recompilar. El autotest del alambre de colisión
ahora dice **dónde** está el peor vértice, no solo cuánto.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 910)._
