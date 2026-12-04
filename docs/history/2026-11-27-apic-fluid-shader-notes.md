# apic_fluid.comp: what each rule fixed

- **Date:** 2026-11-27
- **Component:** shaders (apic_fluid.comp)
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `assets/shaders/apic_fluid.comp`:805

```
// SOLO EL AGUA DE MAR DE LA FUENTE (27-11): de una columna INTEGRADA de la fuente (su forma, parte 12) solo cuenta si tiene agua (su
// profundidad, parte 26 = `S_DEPTH`) y su lecho (cota − profundidad) queda bajo el reposo de aquí (`uSource.w`). Su "cota" en seco o
// con una lámina de lluvia es su lecho GRUESO: bilineal con ella, la banda de este (`max(cota de fuera, lecho fino)`) ponía agua en cada
// hondonada del borde, sin fin — tierra adentro el agua crecía muchas veces más que la lluvia (`LiquidRainConserved`: hijo 5,5×). Las
// columnas 3D (solo en el mar) cuentan siempre. Sin ninguna: −1e6 (seco). Sin reposo conocido (`uSource.w` ≥ 1e8), lo de siempre.
// EN TIERRA, LA PROFUNDIDAD (27-11, como al nacer): una columna de TIERRA de la fuente (lecho sobre el reposo) da su lámina sobre el
// lecho FINO de aquí (seca: el lecho, sin agua) — así entra por el borde el agua que baja de fuera (un río) y el borde no es un sumidero.
```

## `assets/shaders/apic_fluid.comp`:973

```
// (27-11) Una columna SIN agua que dibujar (máscara 0, `P_FORM`) no aporta: su cota de dibujo es `lecho − 2·celda` y con el agua
// "desde −∞" hacía una superficie bajo la tierra que se extraía y se dibujaba (la tapaba el terreno).
```

## `assets/shaders/apic_fluid.comp`:980

```
/// EL AGUA DE FUERA DEL BORDE ABIERTO en el nodo (22-11): la parte de su B-spline que cae FUERA de la rejilla (x, z sin periodo), entre el
/// lecho y la cota del mar de fuera (`inflowSurfaceAt`, la misma hasta la que rellena `P_EMIT`: un dueño). Sin esto el nodo de la cara del
/// borde recibía la mitad de su peso con el agua llena y la columna del borde leía densidad 0,74 al 100 %: `P_DIV` (ahí solo corrige lo
/// comprimido) no veía nada hasta un ~140 % y el agua se apiñaba allí — `LiquidLevelsSeaWaves` hijo 3D: columna del borde 156 %, la
/// siguiente 118 %, el interior 0,1 celda bajo (−97 mm en calma) con la válvula metiendo agua que se quedaba en el borde. (El dibujo lo
/// tapaba aparte copiando en el borde el nodo de dentro: quitado.)
```

## `assets/shaders/apic_fluid.comp`:1060

```
/// columna (`uSurf`, la del paso anterior); ignora salientes y burbujas. (21-11: antes, 125 lecturas de tipo por celda en `P_DIV` y en
/// la medida de `P_EMIT`: `ApicFluidCost` de 40 a 58 ns por celda.)
// (22-11: el lecho, las paredes y el borde abierto ya NO cuentan: `nodeRho` divide por la fracción de dominio y suma el agua de fuera,
// así que junto a ellos la densidad es la de verdad. Antes, "lecho 2 por debajo", j ≥ 2 y fuera de la rejilla → no limpia: un nivel con
// pocas celdas de calado no tenía ninguna y su compresión media no se medía — `LiquidLevelsIntegratedGameLike`.)
```

## `assets/shaders/apic_fluid.comp`:1230

```
// LA MEDIDA DE LA COMPRESIÓN, solo donde la densidad no ve ningún borde (20-11): la densidad de una celda se promedia en
// sus 8 nodos, y el kernel de éstos llega a ±2 celdas. Con "6 vecinas de agua" bastaba, pero en agua poco honda para la
// celda (3 celdas de 0,48 m en 1,5 m; las de 2 m sobre la celda alta) casi todas tocaban lecho, aire o el suelo de la
// banda: la densidad salía baja, el agua "parecía estirada" y el lazo la COMPRIMÍA (`ApicFluidCoarseSwell` −2,4 m con una
// ola de 1 m y +0,6 % de masa; `LiquidLevels3` la raíz −15 cm). Sin ninguna celda así, no se corrige la media.
```

## `assets/shaders/apic_fluid.comp`:1290

```
// La celda ENTERA o nada (20-11): con la pila de libres agotada a medias quedaba una fila de la banda sin agua y la
// superficie caía metros (la banda se vaciaba hacia abajo). Sin sitio, el suelo no baja este paso.
```

## `assets/shaders/apic_fluid.comp`:1329

```
// HASTA LA COTA DEL MAR, SIN BANDA MUERTA (22-11): G2P quita EXACTAMENTE lo que sobresale de ella (modo 8) y esto solo rellenaba con
// menos de 2/3: el borde quedaba de media ~1/6 de celda por debajo del mar (con celdas de 3,84 m, −0,5 m en las columnas del borde
// del hijo de `LiquidLevelsIntegratedGameLike`; la emisión de más del primer paso lo tapaba). Simétrico: falta → se rellena.
```

## `assets/shaders/apic_fluid.comp`:1369

```
// MUDAR (lo que partir no puede: una celda con poca MASA, el agua se estiró de verdad): de una celda llena de masa, una
// partícula pasa a una vecina de dentro con menos de 5/8, con su velocidad y su C (el modo `m` de antes, ahora como
// complemento). Sin esto, partiendo y juntando quedaban 2-6 nodos de burbuja en el dibujo (`ApicFluidMassConserved`).
```

## `assets/shaders/apic_fluid.comp`:1382

```
// Nunca a una celda SOLO REJILLA (bajo el suelo de la banda, celdas altas): es líquida y sin partículas, así que siempre
// "pedía" y `P_G2P` quitaba allí la mudada sin crédito — `ApicFluidCoarseSwell` perdía el 4,5 % de la masa (22-11).
```

## `assets/shaders/apic_fluid.comp`:1402

```
// LA SUPERFICIE, LIGERA (19-11): donde la celda toca el aire, una de masa > 1 se parte siempre (con su tope de celda). Las
// pesadas nacen al JUNTAR en lo hondo y las olas las suben; arriba dejaban el agua en grumos (el doble de densidad en un
// punto, huecos alrededor) y salían nodos de burbuja en el dibujo bajo la cresta (`CalmFoam` 37×1 m, campo 0,11-0,17).
```

## `assets/shaders/apic_fluid.comp`:1438

```
// EL BORDE, LA OTRA MITAD DE `P_EMIT` (22-11): en la columna del borde abierto, una celda ENTERA bajo el mar de fuera con más de lo
// suyo (`cellWant`) suelta lo que sobra; `P_EMIT` rellena lo que falta. Solo rellenar era un trinquete (las partículas van y vienen al
// azar entre celdas: el borde solo ganaba) y la VÁLVULA no podía vaciar — lo que sacaba por el borde se reponía:
// `LiquidLevelsIntegratedRoot` hijo +2..+5 cm con el integral saturado. La columna del borde es del mar de fuera en densidad y cota.
// (Probado antes de arreglar la densidad del borde, `openEdgeFill`: peor — leía 0,74 llena y la presión apiñaba lo que esto quitaba.)
// El contador, en [4c+3]; esa celda no entra en el resto de THIN (ahí [4c+3] es un índice).
```

## `assets/shaders/apic_fluid.comp`:1475

```
// DE UNA EN UNA por celda y paso: quitar de golpe todo lo que sobra abre un hueco que da un tirón de presión (medido en
// `ApicFluidBody`: el agua quieta junto a las paredes, donde se amontonan, llegaba a 1,19 m/s; sin quitar, 0,06).
// CUÁL, sin depender del orden en memoria (18-11): dos pases, el color 0 elige (máximo de una clave) y el 1 quita la
// elegida. ⚠️ Antes quitaba "la primera que llegaba" al contador, en la práctica la de índice más bajo de la celda;
// con las partículas ORDENADAS por celda (`Config::sortEvery`) los índices cambian y `ApicFluidMatchesSea` acababa
// con +10 % de partículas (sin orden +3,4 %). La clave (`uWall.w`, ver `uploadParams`): de serie la que MÁS se aparta
// del flujo de su celda; desempate (y modo 0) por un hash de la partícula y del paso.
```

## `assets/shaders/apic_fluid.comp`:1530

```
// EL MOMENTO TAMBIÉN (20-11): velocidad, C y aireación, la media por masa. Antes la receptora se quedaba con las
// suyas y el momento de la víctima se perdía (la víctima es la que MÁS se aparta del flujo de su celda).
```

## `assets/shaders/apic_fluid.comp`:1613

```
// (Probado: φ como distancia vertical a la cota de la columna da la MISMA superficie —la cota
// sale de interpolar ρ entre centros, que es lo que ya hace θ— y el banco salía idéntico.)
// LA DISTANCIA DE VERDAD cerca de la superficie (20-11): para agua plana, la densidad de una celda es una función CONOCIDA
// de la distancia de su centro a la superficie (la acumulada de la B-spline cuadrática, media de sus dos filas de nodos:
// `densityStepInv`). Invertida, φ = distancia vertical, exacta esté donde esté la superficie en la celda. Con el umbral
// lineal de antes, (0,5 − ρ)·dx interpolado entre centros, la superficie que veía la PRESIÓN se movía menos que la de
// verdad (no lineal dentro de la celda): fuerza recuperadora floja y el periodo largo — `ApicFluidCoarseSwell` +4,3 % con
// 40 celdas por λ y a/dx 0,5. Lejos de la superficie, el de siempre (solo cuenta el signo).
```

## `assets/shaders/apic_fluid.comp`:1783

```
// LA PENDIENTE DE LA OLA (27-11): la de la cota MENOS su media lenta — lo empinada que está la ola, no el terreno. Con la de la
// superficie, la lluvia que baja por una ladera (la lámina sigue al suelo) "rompía" en toda la ladera y pedía 3D por todas partes.
```

## `assets/shaders/apic_fluid.comp`:1807

```
// LA ORILLA DENTRO DE LA CELDA (22-11): de la vecina MOJADA, o de la seca que ya lleva agua dibujada (se propaga columna a columna),
// mientras el lecho MÁS BAJO de esta columna (`Config::bedMin`, `uBed[N + id]`) quede por debajo de esa cota. Antes solo un paso
// desde la mojada: en celdas gruesas la siguiente seca no ponía nada — una pared en el borde de la celda y la arena bajo el mar seca
// detrás (en el juego, con celdas de 120-250 m en la orilla). El terreno tapa lo que quede por debajo de él.
// ⚠️ 27-11: SOLO LO QUE VIENE DE AGUA. Antes una seca tomaba la cota de dibujo de cualquier vecina seca por encima de SU lecho
// mínimo — en tierra en pendiente la de arranque (= su lecho) siempre lo está: el "agua" se propagaba desde tierra seca (en una
// costa de celdas de 64 m, todo el interior dibujado a la cota del punto más alto). Ahora la máscara lleva la DISTANCIA al agua
// (BFS): mojada 1; seca con agua dibujada 0,9 − 0,02·saltos, de la vecina más cerca del agua; nada 0. Un ciclo sin agua de verdad
// sube de saltos en cada pase hasta pasar el tope (40) y se apaga.
```

## `assets/shaders/apic_fluid.comp`:2029

```
// De la OLA, no de la cota (27-11): la cota menos su media lenta (`S_ETAAVG`, la del criterio de rotura). El filtro quita el ruido
// de 2 celdas de las olas; con la cota entera, una lámina fina sobre RELIEVE (cota ≈ lecho) filtraba la forma del terreno —
// decímetros por paso entre columnas con decenas de metros de desnivel —, dejaba columnas en negativo y el `max(h, 0)` creaba el
// agua: tierra adentro, con lluvia, 25× la lluvia en el juego (`LiquidRainConserved`, con relieve: 147 % → ver allí).
```

## `assets/shaders/apic_fluid.comp`:2334

```
// (22-11, probado y quitado: la vieja solo en la primera capa — `SeaTile` igual, `CalmFoam` peor y `CoarseSwell` vuelve a fallar
// el nivel: lo que rompe la calma y la espuma está en la primera capa, la misma del arreglo.)
// Solo donde el P2G está VACÍO (22-11): ahí la vieja era 0 y el FLIP sumaba la extrapolada entera (el tirón); donde hubo partículas, su
// P2G es la velocidad de verdad y no se pisa (pisarla rompía `SeaTile` — calma que rebrota — y `CalmFoam` — espuma —).
```

## `assets/shaders/apic_fluid.comp`:2384

```
// Y SI SU DENSIDAD VE ALGÚN BORDE (20-11): la de una celda se promedia en sus 8 nodos, cuyo kernel llega a ±2 celdas. Con solo
// las 6 vecinas de cara, en agua poco honda para la celda (raíz de 0,48 m en 1,5 m; 2 m sobre la celda alta) casi todas veían
// lecho, aire o el suelo de la banda en diagonal: densidad baja por geometría, "agua estirada", y el lazo del nivel (modo que
// conserva, ganancia fija) la COMPRIMÍA: `ApicFluidCoarseSwell` −2,8 m de nivel con +0,6 % de masa, `LiquidLevels3` −15 cm.
// Ahí, como junto al aire: solo se expande lo comprimido.
```

## `assets/shaders/apic_fluid.comp`:2546

```
// ⚠️ Medido: con la celda de arriba y su llenado salía ±1,5 cm de ruido en calma, y contando
// partículas por columna ±3,5 cm (una partícula son dx/8 de altura y cruzan los bordes).
// AHORA SALE DE LA SUPERFICIE DE DISTANCIA: de arriba abajo, donde φ cruza cero (interpolado
// entre centros de celda). ⚠️ Con la MASA de la columna, el agua comprimida de forma desigual
// dibujaba un relieve que no existía: 6 cm de "Hs" en un mar en calma con la superficie plana.
```

## `assets/shaders/apic_fluid.comp`:2561

```
// LA COLUMNA DEL BORDE ABIERTO ES DE LA FUENTE (22-11): el borde ya está sujeto a la cota de fuera (`P_EMIT` rellena hasta ella, `P_G2P`
// quita lo que sobresale), pero la distancia φ ahí solo ve partículas por un lado y cruzaba cero muy abajo: en el hijo de
// `LiquidLevelsIntegratedGameLike` (celdas de 3,84 m) las columnas del borde salían a −1,4 m — la media del hijo −0,3 m, y la cota que
// se nada (`S_DRAWETA`) hundía al jugador en el borde de cada hijo. Un dueño por sitio: ahí manda la de fuera.
```

## `assets/shaders/apic_fluid.comp`:2568

```
// LA COTA DEL DIBUJO (21-11, `S_DRAWETA`): donde el campo que SE PINTA (los nodos, `nodeRho`) cruza 0,5 en el centro de la columna. La
// de arriba (la de la física, de la distancia) se aparta de ella un trozo de celda: el nadador flotaba con sus ojos (12 cm) bajo la
// superficie dibujada y la veía por detrás. Con esta flota y se funden los bordes de los niveles. La física no la lee.
// ⚠️ SOLO si quien usa el líquido la pide (`Config::drawEta`, bit 32768) y SOLO cerca de la cota física (±3 filas): recorriendo la
// columna entera en cada paso, la regresión del agua pasó de 33 min a más de 2 h (21-11).
```
