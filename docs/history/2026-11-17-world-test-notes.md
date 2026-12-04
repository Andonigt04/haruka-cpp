# World tests (terrain seams, clouds, water): what motivated each

- **Date:** 2026-11-17
- **Component:** tests (World)
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `tests/World/Terrain/TestTerrainSeamsGPU.cpp`:3

```
// ⚠️ AQUI ESTABAN `testTerrainLighting` y `testTerrainShadow` (el terreno responde al Sol / recibe la
// sombra del marchador). Medían `planet/biome.frag`, el terreno de RESPALDO, que se borró el
// 2026-10-18. Falta portarlos al pase de nodos (`terrain_node.frag`): ver TODO.md.
```

## `tests/World/Terrain/TestTerrainSeamsGPU.cpp`:10

```
// ⚠️ ES EL UNICO TEST QUE EJECUTA EL PASE COMPLETO SOBRE FRONTERAS ENTRE NIVELES. Todo lo demas que
// audita aristas (`terrain_node_edge_audit_all`, `terrain_node_stride_seams`) es un GEMELO en CPU del
// shader — y a ese gemelo le falto durante una sesion entera el termino de morph por distancia, o sea
// que medía un shader que ya no existia. Un gemelo solo vale mientras nadie lo comprueba.
```

## `tests/World/Terrain/TestTerrainSeamsGPU.cpp`:223

```
// ⚠️ DEFECTO ABIERTO, REPRODUCIDO CON EL SHADER (2026-08-25). A 256x256 salen 8 px en OpenGL y
// 11 en Vulkan sobre ~31 800 px de terreno. Que aparezca en LOS DOS backends es lo que lo separa
// del temblor, que era solo de GL: esto son los PINCHOS, y sobreviven a Vulkan igual que en
// pantalla. El numero es pequeño aqui porque la ventana lo es; escala con la resolucion.
//
// Guardarrail, NO tolerancia aceptada: pone un techo para que se vea si algo lo empeora, y el dia
// que se arregle hay que bajarlo a 0. Cerrarlo es trabajo aparte — ver el escalon entre niveles de
// `terrain_node_edge_audit_all` (2,75 m) y su causa medida.
// ⚠️ ERA UN GUARDARRAIL DE 8-11 px Y AHORA ES CERO (2026-08-25). Lo cerro hacer que el destino del
// morph sea lo que el padre DIBUJA —`mix(padre, abuelo, m(L-1))`— en vez de su altura cruda; ver
// la nota larga de `terrain_node.vert`. Vuelve a ser una afirmacion, no una tolerancia.
// ⚠️ ERAN 8-11 px Y AHORA SON 0-1 (2026-08-25). Lo bajo hacer que el destino del morph sea lo que
// el padre DIBUJA —`mix(padre, abuelo, m(L-1))`— en vez de su altura cruda; ver la nota larga de
// `terrain_node.vert`. No se fija en 0 exacto porque varia entre ejecuciones: el frame que se lee
// depende de cuantos nodos haya llenado el pool, y eso no es determinista entre backends.
// ⚠️ EL BARRIDO CORRIGIO EL DIAGNOSTICO (2026-08-25). Con UN solo caso (1030 m al horizonte)
// este test daba 0-1 px y parecia cerrado, mientras Andoni seguia viendo pinchos en el juego.
// Con siete casos: A PIE hay 11-21 agujeros y a 1030 m hay 0. El caso que se medía era el mas
// limpio de todos. Guardarrail sobre el PEOR caso, no sobre uno elegido.
```

## `tests/World/Terrain/TestTerrainSeamsGPU.cpp`:265

```
// ⚠️ ES EL ULTIMO DATO QUE NADIE HABIA LEIDO DEL MOTOR. La cadena de eliminaciones del 2026-08-25
// dejo las grietas del nivel 17 sin candidatos numericos ni geometricos: el dato del generador es
// bit a bit identico entre vecinos, el cosido del shader es gemelo exacto del de CPU, y en float la
// arista se separa 4 micras. Lo unico que los modelos DABAN POR SUPUESTO era esto — que los dos
// lados reciban zancadas compatibles.
```

## `tests/World/Terrain/TestTerrainSeamsGPU.cpp`:376

```
// ⚠️ ES EL PRIMER TEST QUE NO COMPARA DOS MODELOS DE CPU. Durante la sesion del 2026-08-25, CINCO
// gemelos distintos dijeron "limpio" mientras el shader dejaba grietas: al morph por arista le
// faltaba el termino de distancia, a la auditoria le faltaban tres de cuatro aristas, al banco le
// faltaba la histeresis, el barrido media una sola altitud... El patron es siempre el mismo — el
// instrumento modela el motor, y el modelo se separa sin avisar.
```

## `tests/World/TestCloudFormation.cpp`:110

```
// ── 6. EL BUEN TIEMPO ES CÚMULO Y POCO; EL VAPOR EN ALTURA ES DE LOS FRENTES (2026-10-18) ───
// El fondo de buen tiempo (por humedad, sin frente) es `kFairWeatherCover·H` y es cumulo entero;
// sin frente NO hay vapor de nivel medio (antes la mitad del fondo iba a velo medio y, dibujado,
// el cielo salia cerrado siempre). Lo que anade un frente es convectivo entero.
```

## `tests/World/TestCloudFormationGPU.cpp`:113

```
// ⚠️ NO ES UN OBJETIVO CUMPLIDO, ES UNA GUARDIA. Con el shader original (antes de
// cualquier cambio del 2026-09-12) este numero era 62 %: junto al horizonte el rayo
// cruza decenas de km de capa con pasos de 300 m y cada pixel salia "toca / no toca".
// Con LOD de octavas, umbral con antialiasing simetrico, transmitancia por cobertura
// y paso adaptativo queda en ~40 %: la banda del horizonte ya se funde en cobertura y
// el grano vive en su borde. Lo que falta es reproyeccion temporal o mas pasos; hasta
// entonces, que no vuelva a subir.
```

## `tests/World/TestCloudFormationGPU.cpp`:149

```
// ⚠️ GUARDIA, NO OBJETIVO: el cumulo de buen tiempo al cenit tiene un 17-22 % de grano
// (jitter por pixel sobre losas translucidas de 260-600 m con pasos de 50 m). El "2,2 %"
// de antes era el cirro diluyendo la media. Lo que lo quita es reproyeccion temporal.
```

## `tests/World/TestCloudFormationGPU.cpp`:192

```
// ⚠️ FUERA DEL POLO. El banco pone el ojo en el polo norte del planeta (vertical +Y), y en
// la equirectangular eso es la fila 0 entera: todo el cuadro lee UN texel del horneado y
// las "manchas" de buen tiempo (ruido de 33-83 km) caen en UNA celda. Medido: altocumulo
// 0,0 % en las cuatro vistas por eso, no por la marcha. Latitud 45 y CUATRO rumbos, y se
// da la media: lo que se mide es el cielo, no una celda.
// DONDE EL TIEMPO PONE VAPOR EN ALTURA (20-11, Andoni: "el tiempo decide dónde hay nubes"): el máximo de medio + alto del
// horneado (con la misma proyección que `bakeSky`). Antes un punto FIJO, (1,1,0): desde el clima de frentes con vida y
// generaciones (14-11) ahí no pasaba ningún frente a t 30 s y medio y cirro salían 0 % aunque el horneado los tuviera.
```

## `tests/World/TestCloudFormationGPU.cpp`:312

```
// ⚠️ HOY SON 1112 (16-09): 762 del cirro en la banda media (sus fibras son rectas por
// diseño y el detector las cuenta: hay que separar fibra de corte), 30-80 del altocumulo
// (que ademas tiene 66 % de grano) y 22 del cumulo. El objetivo es 0 en cumulo y medio; el
// tope de aqui solo impide que CREZCA mientras se arregla.
// El detector es una METRICA, no un criterio: cuenta la base plana del cumulo de canto y
// las fibras del hielo como "cortes", y sus topes se movian con cada cambio de camara o de
// ruido sin que la nube estuviera mejor ni peor. Se imprime y se mira; lo que se exige es
// lo de abajo (presencia, convergencia, presupuesto, motas).
```

## `tests/World/TestCloudFormationGPU.cpp`:409

```
// Guardias (los numeros de antes de arreglarlo estan en el log del banco del 2026-09-12):
```

## `tests/World/TestCloudFormationGPU.cpp`:763

```
// ⚠️ Y RASANTE, que es donde de verdad se agotaba: desde DENTRO de la banda a 10 grados
// sobre el horizonte el rayo recorre decenas de km por la losa. Con la camara del banco
// ya derecha se vio (16-09): una FRANJA roja pegada al horizonte, 5 200-5 900 px de
// 65 536 (8 %) en las tres capas — eso eran los "cortes rectos". Contraprueba: con el
// presupuesto a un cuarto (pasos 16) tiene que agotarse... salvo que el reparto del
// presupuesto sobre la distancia que queda lo impida, que es justo lo que se pide: con
// reparto, 0 agotados a CUALQUIER presupuesto; lo que cambia es el paso, no el alcance.
// Las bandas altas son fijas en el shader (3,4-5,8 km y 6,8-10 km, 24 pasos): el ojo
// se pone dentro de cada una; `pasos` solo mueve la losa convectiva.
// Medio y cirro con un TIEMPO CON FRENTE (20-11): vapor medio y alto 0,6 en todas partes (2×2: el 1×1 es "sin campo").
// Lo que se mide aquí es la marcha (el presupuesto de pasos), no el clima; sin vapor en altura no hay nada que medir
// (el tiempo decide: ver arriba).
```

## `tests/World/TestCloudOrbitGPU.cpp`:141

```
// ⚠️ Con el 50 % la banda SE CIERRA y es fisica (una capa vista de canto: 10 sorteos a
// 0,5 = 0,1 % de hueco), no un defecto: lo que no debe pasar es tapar lo que esta
// DELANTE de la nube o por DEBAJO de su base, y eso lo mide (6-M).
```

## `tests/World/TestCloudOrbitGPU.cpp`:201

```
// ── (6-L) ⚠️ LA LUZ ES TRANSPORTE (2026-09-18). Andoni: "el visual tambien 100 %". La luz
//        de la nube pasa de un promedio con colores a mano a la integral de dispersion
//        (Beer-Lambert marchado hacia el Sol, fase HG de doble lobulo, octavas de dispersion
//        multiple, ambiente del cielo). Dos consecuencias medibles y sus contrapruebas:
//        (a) DIRECCION: desde encima, con el Sol de un lado, la luz de la nube se carga
//            hacia ese lado (centroide de luminancia); con el Sol en el cenit, no.
//        (b) FASE: mirando HACIA el Sol a traves de nube fina, mas radiancia (dispersion
//            hacia delante) que mirando en contra.
// ⚠️ A 64 Y A 24 PASOS (20-09). El juego baja a 24 por coste y Andoni: "no quiero que el
//    sol se muestre diferente". Los pasos son el muestreo de la DENSIDAD a lo largo del
//    rayo; la luz (marcha hacia el Sol, fase, octavas) se evalua por muestra y no depende
//    de cuantas hay. Se mide igualmente: las dos cifras de la luz a cada presupuesto, y se
//    exige que coincidan (Δr ≤ 0,05, Δfase ≤ 0,05). Si un dia el paso entra en la luz
//    (p. ej. una sombra por pasos), esto lo dice.
```

## `tests/World/TestCloudOrbitGPU.cpp`:336

```
// ⚠️ EL HORIZONTE MISMO NO CUENTA: debajo está el PLANETA y la nube se acaba ahí, que es
// un borde de verdad (a 2 m el horizonte cae 0,05°). Este caso medía hasta 2026-10-17 un
// perfil suave a través del horizonte porque bajo él la marcha atravesaba el planeta y
// recogía las nubes de las antípodas (el bug de "las nubes encima del mar"). Lo que se
// vigila es un corte RECTO por encima del horizonte (el tope de la marcha), así que se
// salta el par de filas que lo cruza. (El sentido de las filas cambia entre GL y Vulkan:
// por eso se mira el signo de los dos lados, no "arriba" o "abajo".)
```

## `tests/World/TestCloudOrbitGPU.cpp`:364

```
// ── ⚠️ A QUE DISTANCIA PIERDE LA NUBE SU FORMA (19-09) ──────────────────────
// Andoni: "si bajas de cierta altura se crea un fantasma de una nube, un manchurron
// como si estuviera lejos". Es el LOD: cuando la huella del pixel tapa la
// FUNDAMENTAL del campo (1,4 km) la nube pierde el relieve y queda su cobertura. Al
// bajar, la capa se ve mas rasante y su entrada se aleja, asi que cruza ese umbral.
// Se mide el contraste (desviacion de luminancia) de la nube por banda de distancia
// con la sonda de distancia media (dbg 512): si la forma sobrevive, el contraste no
// se desploma.
```

## `tests/World/TestCloudPassGPU.cpp`:228

```
// EL MAR NO ESCRIBE PROFUNDIDAD (es translucido) y en mar abierto el fondo queda a kilometros o
// sin dibujar: bajo el horizonte la copia de depth dice "vacio" y `sceneT` no recorta nada. Con
// el ojo bajo la base de la capa, la entrada a la cascara era la SALIDA de la esfera interior, que
// para un rayo que baja esta AL OTRO LADO DEL PLANETA: la marcha recogia las nubes de las antipodas
// y las pintaba encima del agua (Andoni, 2026-10-17: "las nubes se sobreponen al agua").
// Montaje: ojo a 2 m sobre el nivel del mar, mirando 35 grados hacia abajo (todo el cuadro bajo el
// horizonte con 60 grados de campo), profundidad vacia, cobertura entera.
```

## `tests/World/TestCloudPassGPU.cpp`:422

```
// ── ⚠️ EL RECORTE CONTRA LA ESCENA, SUBIDO DE 1/4 A COMPLETA (19-09) ───────────────
//
// El pase recorta la marcha contra la profundidad (`min(tExit, sceneT)`) y a 1/4 de lado
// cada texel decide por 4x4 pixeles con UNA muestra: en la silueta del terreno el recorte
// salia en escalera de bloques. Aqui se pone una escalera DE VERDAD como escena (una
// silueta escalonada a 60 km, como el horizonte) y se compara el compuesto contra la
// referencia a resolucion completa. CONTRAPRUEBA: con la profundidad DESATADA (el 1x1)
// el filtro guiado se apaga y el error tiene que subir.
```

## `tests/World/TestCloudPassGPU.cpp`:548

```
// ⚠️ El margen era 12 y la diferencia base (antes del LOD por huella) era 9. Con el LOD
// y el paso adaptativo por huella, el target de 64x64 —cuatro veces mas grueso que el
// de 256— resuelve MENOS y sale 16 mas oscuro. No es el compositado (probado con la
// bilineal vieja: mismo numero) y en el juego el reducido es 480x270, no 64x64. Se deja
// 20 como guardia contra una regresion mayor, y el numero queda impreso.
// Con la luz fisica (18-09) la diferencia sube a 20: el reducido tiene la huella 4x mas
// gruesa y el LOD (fraccion local, τ hacia el Sol) lo deja algo mas oscuro. El juego va a
// 480x270, no a 64x64, asi que alli es menor; la guardia sube a 25 y el numero queda impreso.
```

## `tests/World/TestCloudsGPU.cpp`:6

```
// ⚠️ TODOS los demás tests del v5 miran DATOS: el direccionamiento, el contenido del nodo, la
// política del pool, el cosido. Ninguno mira la IMAGEN. Y eso dejó pasar tres fallos que no rompen
// ningún dato y sí vacían la pantalla:
//
//   · las raíces sin fijar -> los nodos lejanos no tenían ancestro y no se dibujaban
//   · el SSBO instanciado  -> las 1 010 instancias leían la misma y se pintaba UN nodo mil veces
//   · la matriz equivocada -> posiciones relativas al ojo con una vista que YA resta la cámara
//
// Los tres pasaron las 100 comprobaciones del banco. El síntoma solo existía en pantalla, así que
// aquí se DIBUJA y se cuentan los píxeles cubiertos, a varias altitudes — porque el fallo reportado
// era "al alejarte no se ve el terreno", o sea que una sola altura no lo habría cazado.
```

## `tests/World/TestCloudsGPU.cpp`:21

```
// ⚠️ EL AGUA SE MIGRO ENTERA DE LA REJILLA DEL CLIPMAP AL QUADTREE Y NADIE LA HABIA VISTO PINTAR. El
// motor tenia sondas del CAMPO (donde hay agua), de la OLA (que altura) y de la PARIDAD GPU/CPU —
// todas de DATOS. Ninguna miraba la IMAGEN, que es exactamente lo que dejo pasar los tres bugs del
// pase de terreno (raices sin fijar, SSBO instanciado, matriz equivocada): los tres pasaban el banco
// entero y vaciaban la pantalla.
```

## `tests/World/TestCloudsGPU.cpp`:35

```
// ⚠️ ESTE TEST NO EXISTIA, Y ES EXACTAMENTE EL QUE FALTO LA VEZ ANTERIOR. `cloud_shape` mide el CAMPO
// (relacion ancho/alto de la losa, opacidad, pasos) y paso en VERDE mientras el muestreo estaba roto:
// con 24 pasos repartidos por igual, mirando al horizonte el paso superaba el tamaño de la nube
// —0,38 muestras por nube a 88 grados— y las nubes sencillamente no se dibujaban ahi. La leccion
// quedo escrita: *"el test va contra lo que se DIBUJA, no contra la geometria ideal"*. Y aun asi
// `cloud_vol.frag` solo aparecia en la lista de pipelines que COMPILAN. Nadie lo habia dibujado.
//
```

## `tests/World/TestCloudsGPU.cpp`:48

```
// ⚠️ EL BUG QUE ENCONTRO ESTE TEST, Y POR QUE NADIE LO VIO. `sky.frag` tenia un bloque titulado
// *"ESPESOR REAL: LOSA EN VEZ DE LAMINA"* con esta nota: *"ESTE ERA EL MOTIVO DE QUE SE VIERAN
// PLANAS... Se veia plano porque era plano"*. Estaba bajo `if (layer == 2)` — solo el CUMULO. Y desde
// que el cumulo lo dibuja el pase volumetrico, `nLayers` vale 2 y **la capa 2 no se recorre nunca**:
// el arreglo entero estaba aplicado a la unica capa que ya no se pinta. Las dos que si se ven —cirro
// (8 km) y altocumulo (4 km)— seguian siendo campos 2D sobre un cascaron. Igual que `cloud_vol.frag`,
// `sky.frag` solo aparecia en la lista de pipelines que COMPILAN: nadie lo habia dibujado nunca.
```

## `tests/World/TestCloudsGPU.cpp`:128

```
// Andoni (16-09): "son redondas y cortan de repente". Se mide sobre la densidad volumetrica real
```

## `tests/World/TestCloudsGPU.cpp`:488

```
// "Hay nubes grandes que salen planas": la nube mas ancha no puede ser una torta. Un cumulo
// mediocris real anda en 2-4:1; a 6:1 se lee como una lamina. Con el techo al 60 % de la losa
// para TODAS las nubes, la mas ancha del banco salia a 6-8:1 (medido antes de la torre).
```

## `tests/World/TestWeatherSevere.cpp`:690

```
// (27-11) LOS RAYOS salen de la tormenta y son puros (`WeatherSystem::lightningStrikes`).
```

## `tests/World/TestWeatherSevere.cpp`:761

```
// (27-11) EL CANAL Y EL TRUENO de un rayo (`World::Lightning`): el canal baja de la nube y TOCA el suelo, es el mismo para el mismo rayo y
```

## `tests/World/Vox/TestVoxWorld.cpp`:85

```
// Y NO OCUPA: un chunk de roca maciza no reserva vóxel (antes: 131 KB de "+24" repetido). El
```

## `tests/World/Water/TestOcean.cpp`:2

```
// EL AGUA EN CPU que queda tras borrar las olas escritas (14-11): la octava fina del terreno, la marea, los
// cuerpos que flotan y son arrastrados por la corriente (con un agua de juguete), y el relleno de lagos.
// Las olas son de la física (columnas + mar abierto): sus tests están en Physics/Fluid y World/Water/OpenSea.
```

## `tests/World/Water/TestOcean.cpp`:41

```
// (c) ⚠️ ESTA CONTRAPRUEBA SE DIO LA VUELTA AL BORRARSE EL CLIPMAP (2026-08-24), y el cambio ES
// el arreglo, no un efecto colateral.
//
// Exigia que con el piso de la GEOMETRIA la octava siguiera MUERTA: con quads de 4 m lo estaba, y
// por eso hacian falta dos pisos. Ahora la geometria de colision son celdas de 0,5 m, asi que esa
// octava SI cabe (Nyquist pide < 2,25 m) — y que entre es justo lo que hace que el suelo que se
// pisa tenga el relieve que se ve. Era la disparidad ver<->pisar de 0,15-0,25 m.
```

## `tests/World/Water/TestOpenSeaStartupGPU.cpp`:3

```
* @brief EL ARRANQUE DEL MAR ABIERTO (17-11, Andoni: test antes de volver al juego). El mar abierto (`OpenSea`, HOS en la
*        GPU) arranca en un trozo de 7 m y lo dobla hasta que le cabe el MAR DE FONDO (`PlanetSwell`); hasta entonces el
*        arranque del agua no empieza y la franja 3D no se siembra (medido en el juego: ~21 s de dobleces de uno en uno).
*        Con doblarlo de una (17-11) hubo un cuelgue de GPU (`ring gfx timeout`) 2,5 min después: revertido hasta tener esto.
```

## `tests/World/Water/TestPlanetSwell.cpp`:7

```
// Andoni (14-11): en la costa de 31,08 N / 126,06 (donde aparece) el mar sale LISO: viento ~1 m/s, porque a
// 30° el zonal cruza cero. Lo que se mide aquí, con el mismo camino que irá al juego:
```

## `tests/World/Water/TestWaterGPU.cpp`:405

```
// ── ⚠️ ANILLOS DE ZANCADA EN EL MAR (19-09) ────────────────────────────────────────────────
//
// Andoni: "un bug del terreno que hace circulos; la vista de depuracion en azul claro y oscuro lo
// muestra". Esa vista colorea por ZANCADA, y las zancadas son bandas CONCENTRICAS alrededor de la
// camara. La pregunta que importa no es si la vista las ensena —las ensena por definicion— sino
// si se notan SIN ella. Y hay un mecanismo para que se noten: la ola apaga cada tren cuando su
// longitud baja de dos quads (`harukaShortWaveFade(k, quadM)`) y `quadM = texel x ZANCADA`, que
// salta al DOBLE en cada banda. Al cruzar una, media docena de trenes se apagan de golpe: el mar
// cambia de rugosidad en un circulo.
//
// Se mide la RUGOSIDAD (desviacion de luminancia en 3x3) por banda de distancia, desde 200 m
// mirando 35 grados abajo, y se busca el mayor SALTO entre bandas contiguas.
```

## `tests/World/Water/TestWaterGPU.cpp`:542

```
// ⚠️ THE NODE COUNT IS NO LONGER COMPARED WITH THE OPEN SEA (11-10). It was "the coast costs
// more nodes than the open sea", and that only held because the open sea was selected by its
// SEABED (-2 000 m, far away, coarse nodes) — the bug that left the water sheet with 50 m
// quads and no waves. Now a node under water is judged by the water level, so the open sea
// is refined like land at sea level (139 nodes vs 99, measured) and is no cheap reference.
// What the shallow-water rule does is ask splits the screen did not: some on the coast, none
// in the open sea.
```

## `tests/World/Water/TestWaterGPU.cpp`:622

```
// Sin olas escritas (14-11) el agua de este banco es quieta: su "rugosidad" es ruido de cuantización (< 1 nivel
// de luz) y el salto no dice nada. Solo se juzga si hay rugosidad de verdad que medir.
```

## `tests/World/Water/TestWaterGPU.cpp`:782

```
// UN CRÁTER QUE BAJA DE LA COTA DEL MAR SE LLENA DE MAR — TAMBIÉN EN PANTALLA (2026-10-17).
//
// El terreno hunde el cuenco (`lib/surface_bowls.glsl`) y la física también (`TerrainSampler::
// heightAt` suma `surfaceDeltaM`), pero `terrain_node_water.vert` medía la profundidad contra el
// suelo SIN el hoyo: el cuerpo nadaba en un agua que no se dibujaba, y un cráter en el fondo del mar
// conservaba la profundidad de antes. Escena: suelo seco a +3500 m (± 915 m de relieve, así que
// nunca baja de +2585), mar a +2000 m, y un cráter de 4500 m de hondo y 2500 m de radio bajo la
// cámara. Su fondo queda a −1000 ± 915 m: mar. CONTRAPRUEBA: la misma escena sin el cráter no tiene
// ni una gota — lo único que cambia entre las dos es el hoyo.
```

## `tests/World/Water/TestWaterRealBakeProbe.cpp`:4

```
// Andoni (12-10): "desniveles notorios y el agua no se nivela". The drawn lake level is
```
