# HECHO (a falta de mirarlo): CÍRCULOS EN EL TERRENO (19-09, «no es de agua sino de terreno»)

**La raíz, medida** (`terrain_node_stride_ramp_continuity`, CPU sobre los mismos mapas que dibuja
la GPU; `testStrideRingsOnLand` en el banco): el corte de octavas era un **diente de sierra en la
distancia**. Dos dientes:

1. **Zancada** (150 y 300 m): el vértice pasaba de su mapa al del padre y al del abuelo de golpe.
   En el nivel 17 vale 1,8 cm y 8 cm de relieve, 0,010 / 0,027 de pendiente: tenue.
2. **Nivel** (614 m, 1,2 km, 2,5 km, 4,9 km…): con zancada 4 el corte es 4×téxel, y el téxel se
   dobla por nivel; dentro de cada banda el corte iba de 16 px a 8 px y en la frontera volvía a 16.
   A 1 228 m se llevaba el 85 % de la octava de 22 m (**0,38 m**; bultos de 19 px a 1080p). Con el
   morph apagado (30-08) nada lo suavizaba. Fronteras de nodos (cuadrados de 152 m a 1,2 km) que a
   esa distancia se leen como circunferencias. Escalón medido hijo-contra-padre en el mismo vértice:
   **0,131 m de media, 0,958 el peor** (400–3 000 m).

**Hecho — el corte continuo** (`nodeStrideMapF`, gemelos en `terrain_node.vert` y
`terrain_node_water.vert`; `TERRAIN_NODE_STRIDE_RAMP`): el mapa que lee cada vértice es un índice
FRACCIONARIO por su distancia. Cerca (< 300 m) es la ley de zancada con el tope de cerca hecho rampa
(25 % del radio). Lejos, el espaciado del mapa mide `vertexPx` píxeles a cualquier distancia:
`f = log2(vertexPx / téxel_px)`; en la frontera el hijo lee 8×téxel = el 4×téxel del padre. Para eso
el vértice lee hasta el **tatarabuelo** (k = 4; `IN.misc.zw`): el nivel se decide por el punto más
cercano del nodo y `f` va por vértice, así que la esquina lejana de una hoja pide hasta 3,43 (con
k = 3 quedaba un escalón de 0,075 m). La normal va al paso del MAPA, no de la malla (el mismo mapa
daba rugosidad 0,31 a zancada 1 y 0,55 a zancada 4). Resultado: **escalón en las fronteras de nivel
0,0000 m** (hijo y padre leen el mismo mapa en el mismo punto). GPU = CPU comprobado con las
vistas 12 (mapa leído) y 13 (distancia): residuo 0,30 contra la ley, 1,01 sin la rampa.

**Lo que cuesta**: es la opción (A), «el lado grueso del diente en todas partes»: más allá de 300 m
la mitad lejana de cada banda pierde una octava antes que antes (a 1,2 km hasta 0,38 m = 0,3 px; a
4,9 km 3,8 m = 0,8 px). Bajo los pies y hasta 300 m no cambia nada (medido: idéntico bit a bit fuera
de las rampas de 112–150 y 225–300 m, donde añade ≤ 12 cm). **`vertexPx` es el mando**: con
`HARUKA_TERRAIN_V5_VERTPX=4` es la opción (B), el lado fino (×3,5 triángulos, 22 ms medidos en su
día), sin tocar código. `HARUKA_TERRAIN_V5_STRIDE_RAMP=0` devuelve el escalón de zancada (no el de
nivel). Vistas: `HARUKA_TERRAIN_V5_DEBUG=12` mapa leído, `=13` distancia.

**Dos bugs que salieron al mirarlo (20-09)**:
- Los nodos **caídos a ancestro** leían el ancestro crudo sin la ley: contra un vecino bien dibujado,
  0,317 m de media / 1,46 el peor de desnivel en la frontera (Andoni: «el desnivel de geometría…
  como que no ha sido adrede»). Ahora un caído mide la ley desde su mapa base (`f − kUp`) y lee los
  ancestros `kUp + S`: idéntico a lo que dibujaría con sus datos (0,0000 m).
- La ley medía la distancia a la **esfera lisa** (`dir·R`), no al terreno: con el terreno a +286 m el
  vértice creía estar a 339 m estando a 59 y leía el mapa del abuelo bajo los pies (lo cazó `v5 F3`
  cuando su gemelo del UBO pasó a 240 B y `uStrideRamp` dejó de leerse a cero). A 1 000 m de cota
  todo el campo cercano se dibujaba con el corte de 1 km más lejos. Ahora la distancia va a la cota
  del mapa del abuelo (función de la posición: las dos caras de una arista leen lo mismo); el agua,
  al campo analítico al mismo corte.

- Y un tercero, con la vista 11 desde alto: una **costura recta naranja** en la costa. Los nodos que
  la partición bajo agua somera baja dos niveles piden el mapa 5–6 niveles arriba para leer el mismo
  corte absoluto; con 4 ancestros se recortaban y dibujaban un mapa más fino que el vecino (0,093 m
  de media / 0,96 el peor en el mismo vértice, medido en CPU). Ahora `slot.w` lleva los ancestros 5
  y 6 (16 bits cada uno): 0,0000. De paso, la cota de la ley se lee en el vértice colapsado (u0,v0),
  no en (u,v): regla 1 del 25-08.

**El test que pedía Andoni** («que el valor dado en la imagen y el horneado se verifique»):
`testFrameDrawnVsBaked` en el banco: un frame entero del renderer real con bake (equirect + cubo),
vista 14 = |dibujado − pisado| en 16 bits por píxel (misma referencia que la vista 11, con el bake),
por bandas de distancia. Medido: < 150 m 1,9 mm de media / 5,6 cm peor · 150–300 m 3 cm / 29 cm ·
300–1 000 m 10 cm / 65 cm · 1–2 km 37 cm / 1,29 m (VK = GL). Contraprueba: un bake 3 m distinto para
el vértice sale como 2,9–3,0 m. ⚠️ Salió de paso: la vista 11 en el juego compara contra un planeta
SIN bake (referencia `detail(dir, R)`), o sea que con continentes pinta magenta por el bake, no por
un fallo; la 14 es la buena. Y el compute sólo compone el bake si hay campo del cubo atado
(`uMisc.z`): con equirect solo, el nodo es detalle puro sobre R.

**Sin verificar**: nada visto en el juego con estos dos arreglos. El coste en vértice (+4 muestras
del mapa en las rampas, +1 del abuelo para la cota). En el banco a 256 px la esquina lejana está 3×
más lejos y `f` pediría 4,6: ahí queda un residuo; a 1080p no. Con el pool escaso el selector emite
hojas más bastas de lo que la ley pide (nivel 13 a 300 m): ese escalón es del hambre, no de esto.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3689)._
