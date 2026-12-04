# Terrain tests: what motivated each

- **Date:** 2026-09-19
- **Component:** tests (TestTerrainNodeSeams, TestTerrain)
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:302

```
* Es el requisito para poder dibujar el pase v5 con `CullMode::Back`. Hasta el 2026-08-25 iba con
* `CullMode::None`, así que **cada nodo rasterizaba sus dos caras**: en el limbo y a distancia
* rasante la cara de delante y la de detrás del mismo relieve compiten por el depth, que es
* parpadeo, y además se paga el doble de fragmentos.
*
* El comentario del bobinado en `TerrainNodeRenderer.h` razona sobre la cara FRONT. Eso no basta:
* las seis caras tienen su propia orientación y reflejo, y con una sola mal el culling BORRARÍA el
* terreno de esa cara. Por eso se comprueban las seis, a varios niveles y strides, con la normal
* geométrica del triángulo contra la radial.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:601

```
* ── QUÉ SE MIDE Y POR QUÉ ───────────────────────────────────────────────────────────────────────
*
* El render dibuja un vértice cada `téxel · stride`, no cada téxel. Con el stride GLOBAL de 4 el
* nodo bajo los pies daba vértices cada 2,386 m contra celdas de colisión de 0,5 m, y el triángulo
* se separaba 0,0727 m del campo. Ese era el término dominante de la disparidad — diez veces el
* twist— y estuvo sin medir porque se dio por hecho que el render dibujaba al téxel.
*
* Tres preguntas, y la tercera es la que puede tumbar el arreglo:
*   1. ¿el nodo bajo la cámara baja de verdad a stride 1, y el lejano se queda en 4? (si no, o no
*      arregla nada o cuesta el triple)
*   2. ¿cuánto cae el error de cuerda donde se pisa?
*   3. ⚠️ ¿el cosido aguanta entre dos nodos del MISMO nivel con strides distintos? Esa T-junction
*      no existía antes —el stride global la hacía imposible— y es el riesgo que introduce esto.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:924

```
// ⚠️ AQUI SE MODELABA EL MORPH POR ARISTA. El shader ya no lo tiene: se borro el
// 2026-08-25 tras medir que no cerraba nada (2,747 m entre niveles con y sin el, y
// 8/11 px de grieta en GPU antes y despues). Modelarlo aqui seria auditar un shader
// inexistente — el fallo que este mismo comentario denuncia dos parrafos mas arriba.
//
// El unico morph que queda es el de DISTANCIA, y en una COSTURA no entra: es funcion del
// vertice, asi que los dos lados de la arista compartida dan el MISMO valor y se cancela
// en la resta. Por eso aqui vale 0 y no porque se ignore.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:988

```
// ⚠️ CONTRAPRUEBA NUEVA (2026-08-25): SIN COSER.
//
// La anterior era "decidir el morph con la zancada en vez de con el nivel", que era el bug
// real de su dia. Pero el morph por arista se BORRO del shader tras medir que no cerraba
// nada, asi que esa contraprueba paso a dar 0,0000 m: no puede fallar, o sea que dejo de
// ser una contraprueba. La sustituye la del COSIDO, que es lo que este test audita ahora.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1090

```
// ⚠️ 4096 y no 1536: desde que el horizonte lleva la cota del nodo (18-09) la demanda a 1 km de
// altura supera 1536 y el presupuesto SATURA; saturado, el selector deja nodos bastos cerca y el
// morph (por distancia) no los ve, y el escalon medido pasaba de 0,785 a 7,9 m. Eso es un hecho
// del presupuesto, no de las costuras, que es lo que audita este test.
// ⚠️ 2048 y no 1536: desde que el horizonte lleva la cota del nodo (18-09) entran ~400 nodos
// que asoman mas alla del horizonte liso, y con 1536 el presupuesto SATURA — el campo cercano
// sale mas basto y el escalon medido pasaba de 0,785 a 7,9 m por el presupuesto, no por las
// costuras. Con 2048 la poblacion cercana es la de siempre (y los lejanos se filtran abajo).
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1169

```
// ⚠️ AQUI HABIA UN GEMELO DEL MORPH POR ARISTA, Y EL SHADER YA NO LO TIENE.
//
// El morph por arista se borro de `terrain_node.vert` el 2026-08-25 tras medir que no
// cerraba nada (2,747 m entre niveles con y sin el, y 8/11 px de grieta en GPU antes y
// despues). Este test lo seguia modelando, o sea que auditaba un shader inexistente —
// el MISMO fallo que ya costo una sesion con `terrain_node_edge_audit_all`.
//
// Ahora el unico morph es el de DISTANCIA, y es funcion del vertice: los dos lados de una
// arista compartida dan el mismo valor, asi que no puede abrir grieta y no hace falta
// modelarlo para medir el cosido, que es lo que este test audita. Lo que si entra es el
// morph POR VERTICE, porque varia dentro del nodo y este test mide un laplaciano.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1358

```
// Punto de la arista de `n` (u fijo) en el parametro `tGlobal` de 0..1 a lo largo de la arista.
// `mode`: 0 = rampas ESTRECHADAS (lo que corre) · 1 = rampas SIN estrechar · 2 = SIN morph por
// arista (solo el de distancia, que desde el 2026-08-25 es por vértice) · 3 = SIN MORPH NINGUNO,
// que es lo que hace `HARUKA_TERRAIN_V5_NOMORPH=1` en el juego. El 3 es la referencia: dice
// cuánto cierra el morph DE VERDAD, en vez de darlo por hecho.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1377

```
// ⚠️ LAS CUATRO ARISTAS, NO SOLO LAS VERTICALES. Hasta el 2026-08-25 esto solo sabía
// recorrer aristas de u constante (izq/der), y las tres auditorías solo pedían el vecino
// de la DERECHA. O sea que el eje v —cuyo cosido va por otra rama del `else if` del
// shader, y cuyas rampas usan los otros dos bits de la máscara— no lo miraba NADIE.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1392

```
// ⚠️ Las rampas por arista se BORRARON del shader el 2026-08-25 tras medir que no
// cerraban nada; modelarlas aqui seria auditar un shader que ya no existe.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1404

```
// ⚠️ El destino es lo que el padre DIBUJA, no su altura cruda: `mix(padre, abuelo,
// m(L-1))`. Gemelo del bloque largo de `terrain_node.vert` — el arreglo de los
// pinchos del 2026-08-25.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1580

```
// ⚠️ ERA 2,75 m HASTA EL 2026-08-25. Bajo a 0,785 m al hacer que el destino del morph sea lo que
// el padre DIBUJA —`mix(padre, abuelo, m(L-1))`— en vez de su altura cruda. Lo que queda es el
// mismo termino un nivel mas arriba: el abuelo tambien se morfea hacia el bisabuelo. La serie
// converge (cada nivel aporta ~3,5x menos), asi que un mapa mas lo bajaria a ~0,2 m — a otros
// 65 KB por nodo. Guardarrail, no tolerancia: si sube, algo lo ha roto.
// ⚠️ 18-09: con el horizonte por cota la seleccion cambia (entran nodos lejanos y el presupuesto
// sube a 2048 para no saturar): la peor pareja pasa a ser una 12/11 a 15 km con 0,936 m, y esa
// no es del morph (quitarle el morph al grueso no la cambia). Guardarrail a 1,0; la media
// entre niveles queda impresa y es la que vigila la contraprueba del abuelo.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1609

```
* ── LA PREGUNTA QUE LO DESTAPÓ ─────────────────────────────────────────────────────────────────
*
* "¿Por qué el geomorph no se hace como en el otro sitio?" El geomorph clásico (el del clipmap) es
* **por vértice**: cada vértice se funde hacia el nivel grueso según SU distancia, así que dos
* parches vecinos coinciden en la frontera por construcción — el vértice compartido tiene una sola
* distancia y por tanto un solo morph.
*
* El pase v5 lo hacía **por NODO**: `nodeParentMorph` devolvía un escalar por instancia
* (`g.misc[0]`), calculado con el error en pantalla del nodo entero. Dos nodos vecinos a distancias
* ligeramente distintas recibían morphs distintos, y el MISMO punto 3D de la arista compartida se
* evaluaba como `mix(propia, padre, morphA)` por un lado y `mix(propia, padre, morphB)` por el otro.
* La grieta era `|morphA − morphB| · (padre − propia)`: **10,07 m** medidos sobre un frame real, con
* 1175 de 1327 parejas adyacentes discrepando. No dependía del stride ni del cosido: era estructural.
*
* ── LO QUE MIDE AHORA ──────────────────────────────────────────────────────────────────────────
*
* Desde el 2026-08-25 el morph sale de `nodeVertexMorph`, con la dirección del VÉRTICE. Este test
* comprueba que las dos caras de cada arista compartida devuelven EL MISMO valor —exacto, no
* parecido— y conserva la regla vieja como **contraprueba**: si aquélla no discrepara, el cambio no
* estaría arreglando nada.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1645

```
// La regla VIEJA — un escalar por nodo. Se queda SOLO como contraprueba: es lo que hacía el
// motor hasta el 2026-08-25 y es lo que abría la grieta.
```

## `tests/World/Terrain/TestTerrainNodeSeams.cpp`:1810

```
// ancestros kUp + S. Con `oldRule` = lo de antes: el ancestro crudo (f = 0).
```

## `tests/World/Terrain/TestTerrain.cpp`:92

```
// (2) EL INVARIANTE, ACTUALIZADO AL BORRARSE EL CLIPMAP (2026-08-24).
//
// Sigue siendo el mismo: **el piso de `triM` tiene que ser el lado real de la celda que lo
// consume**, o se evalúa relieve que esa celda no puede representar — sub-Nyquist, el hervido.
// Lo que cambió es QUIÉN lo consume: antes el quad del clipmap (4 m), ahora la celda del anillo
// de colisión más fino (0,5 m), porque el clipmap ya no existe y el render dibuja a 0,596 m.
```

## `tests/World/Terrain/TestTerrain.cpp`:270

```
// ⚠️ La cota SUBIÓ de 120 k a 300 k, y es un presupuesto GASTADO A PROPÓSITO, no un test
// relajado para que pasara. Antes la celda crecía ×1,12 hasta 25 m —valores como 10, 16, 25 m
// que no son múltiplos del quad de 4 m del render—, así que a partir de ~256 m las dos
// retículas no compartían NINGÚN vértice y las superficies se cruzaban. Ahora la celda es
// siempre `quad·2^k` (`terrainCollideCellAt`), o sea un subconjunto de la del render, y eso
// obliga a saltar de 16 a 32 en vez de deslizarse. Medido, rejilla completa de 200 km:
//
//     antes:  187×187 =  35 k vért · 69 k tris · sagita peor en la caja 1,05 m
//     ahora:  505×505 = 255 k vért · 508 k tris · sagita peor en la caja 0,68 m
//
// El número que justifica el gasto es el último: la separación entre lo que se pisa y lo que
// se dibuja bajó a la mitad, y dentro del bloque uniforme es 0 EXACTO en vez de pequeña.
```

## `tests/World/Terrain/TestTerrain.cpp`:396

```
// ── (2) POR ANILLO: cómo crece la sagita al alejarse. Es el precio de `TERRAIN_RING_GROWTH`, y
// hasta ahora no estaba medido en ninguna parte: dentro de la caja del clipmap el render dibuja
// geometría fina mientras la colisión ya va por celdas de cientos de metros.
```

## `tests/World/Terrain/TestTerrain.cpp`:563

```
// ⚠️ EL CORTE SE MOVIO DE 1428,5 A 6000 m (F5, 2026-08-24). Este test usaba 5000 m esperando
// cero: con las dos octavas continentales (λ 6 km y 12 km) ahi YA hay relieve, asi que 5000 ya no
// es "sin octavas activas". El numero sigue atado a la escalera, no elegido: es la guarda de la
// octava mas gruesa (λ/2 = 6000) mas un margen.
```

## `tests/World/Terrain/TestTerrain.cpp`:869

```
// ⚠️ LA PILA EMPIEZA MAS FINA (2026-08-24): ±32 m con celda 0,5 m en vez de ±256 m con 4 m. El
// numero de anillos crece con ello — tres mas para llegar al mismo alcance, porque cada uno dobla.
// El contrato que importa NO es "cuantos hay" sino que TAPICEN sin hueco ni solape, que es lo que
// comprueba el resto de este test. Aqui solo se fija el arranque y el alcance.
```

## `tests/World/Terrain/TestTerrain.cpp`:880

```
// CONTRAPRUEBA: el bloque de ±256 m de siempre sigue existiendo, ahora como un anillo interior
// mas. Si desapareciera, el salto de resolucion seria brusco donde antes era continuo.
```

## `tests/World/Terrain/TestTerrain.cpp`:890

```
// ── EL TOPE DENTRO DE LA CAJA DEL CLIPMAP ──────────────────────────────────────────────────
// Sin el, la celda dobla libre y a 2 km vale 32 m contra los 16 m a los que la malla la topa: el
// escalon en la costura de 2 km, MEDIDO en el juego, era 2,9 m contra la sagita de 0,68 m de la
// malla. O sea que los anillos empeoraban justo donde importa.
```
