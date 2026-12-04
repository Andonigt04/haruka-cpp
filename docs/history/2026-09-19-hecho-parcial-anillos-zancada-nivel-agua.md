# HECHO (parcial): ANILLOS DE ZANCADA Y DE NIVEL EN EL AGUA DE COSTA (19-09)

**Síntoma** (Andoni): círculos concéntricos de tono azul distinto, **sobre todo en costas**; la vista
`HARUKA_TERRAIN_V5_DEBUG=4` los enseña por construcción (colorea por zancada) y ningún test falla.

**Mecanismo, medido** (`terrainDetail` con el corte a `quadM` y a `2·quadM`, 2 000 direcciones):

```
quad    salto MEDIO de la cota dibujada al cruzar la banda    peor
 4,8 m            0,382 m                                    1,252 m
19,1 m            1,150 m                                    3,754 m
38,2 m            0,952 m                                    3,107 m
```

Al cruzar una banda de zancada, `quadM = téxel × zancada` se DOBLA y `harukaTerrainDetail` suelta una
octava: el fondo dibujado salta hasta **3,75 m**. En mar abierto eso no se ve (la absorción satura).
En 1-5 m de agua cambia la profundidad un 20-100 %, y con ella **todo lo que depende de la
profundidad**: la ley de Green (`d^-1/4`), el límite de rompiente (`0,55·d`), la espuma de orilla (por
índice de rompiente) y el color. De ahí los anillos, y de ahí que se vean *en la costa*.

**Por qué ningún test lo caza**: `terrain_node_edge_audit_all` mide el escalón entre NIVELES (y
publica `strides 0/0` porque en su escena no hay cambio de zancada en aristas auditadas); los tests de
agua usan fondo CONSTANTE (2 500 m o 20 m) o mar abierto, donde el salto es invisible. El test nuevo
`ANILLOS` (rugosidad por fila) tampoco lo ve por lo mismo: mide el mar sintético, no una costa real.

**Decisión** (Andoni: «no quiero añadir disparidad en ningún concepto»): se descartan las dos
opciones que tocan el corte del detalle (profundidad continua sólo para el sombreado = «dos suelos»;
corte continuo en el terreno = detalle que la malla gruesa no representa). Lo único que queda es
**afinar la malla donde el agua es somera**, que ACERCA lo dibujado al campo que se pisa.

**HECHO** (las dos son la misma regla: lo que el corte esconde ≤ `kWaterReliefFrac` = 0,25 × la
profundidad del punto más hondo del nodo; `nodeMissingReliefM` lo sabe en metros sin muestrear):
- **Zancada** (`TerrainNodeRenderer::draw`, `FrameStats::waterStrideCapped`): la zancada de un nodo
  bajo agua somera no puede perder más que eso respecto a su téxel. Banco: costa (3 m) 45 de 92
  nodos acotados, 0,67 M tris; mar abierto 0 acotados, 0,48 M. Igual en GL y VK.
- **Nivel** (`nodeShallowWantsSplit` en `nodeSelectVisible`, `FrameStats::waterSplit`): el nodo se
  parte aunque la pantalla no lo pida mientras su téxel esconda más que eso respecto al campo
  entero. ⚠️ Con **alcance** `TERRAIN_NODE_WATER_SPLIT_REACH` = 2 (sólo nodos con error en pantalla
  > errorPx/2, o sea a menos de 2× su distancia de partición): sin tope, una plataforma de < 15 m
  vista desde órbita pediría decenas de miles de nodos. Medido en `terrain_node_shallow_split`
  (plataforma plana de 3 m y 30 km, el peor caso): alcance 2 = +80 % de nodos (494 → 890),
  3 = +172 %, 4 = +251 %. La frontera 14→13 que saltaba 0,42 × profundidad a 6 km se va a 10,4 km
  y dentro del alcance el peor salto queda en 0,10. Banco: 14 particiones del agua en la costa, 0
  en mar abierto.
- De paso: `TERRAIN_NODE_MAX_LEVEL` era la constante 17 calculada para la Tierra; ahora
  `nodeMaxLevelFor(R)` (primer nivel cuyo téxel baja de λmin/4 = 1,125 m: Tierra 17, 4 R⊕ 19,
  R⊕/4 15) y la constante es el tope duro de la clave (26).
- Y el banco medía mal: `setHeightSampler` no re-acotaba los residentes del pool (cache), así que
  la tirada «costa» sólo veía el fondo en el nodo recién generado (1 acotado). Ahora
  `TerrainNodePool::rerange`.

**NO elimina**: los anillos de nivel más allá de 2× la distancia de partición (allí el nodo mide la
mitad en pantalla), ni el anillo en una playa de pendiente normal —que no existe: con 2 m por
100 m las fronteras de nivel caen ya en agua honda (17→16 a 692 m con 29 m de fondo, salto 0,04 m).
Los anillos que se ven son de PLATAFORMAS de pocos metros durante kilómetros, que es lo que deja
el bake al interpolar la costa sobre 80 km. **Sin verificar en el juego** (nada visto en pantalla).

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3632)._
