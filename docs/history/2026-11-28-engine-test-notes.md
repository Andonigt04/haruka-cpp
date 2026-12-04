# Engine tests: what motivated each

- **Date:** 2026-11-28
- **Component:** tests (Common, Network, Physics, RHI, Renderer)
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `tests/Common/HarukaTests.cpp`:17

```
// ⚠️ ¿ESTE BINARIO ESTA OPTIMIZADO? SE LE PREGUNTA AL COMPILADOR, NO A UNA VARIABLE.
//
// `CMakeLists.txt` ya avisa cuando `CMAKE_BUILD_TYPE=Debug`, y su propia nota cuenta que eso "paso
// cinco veces en la sesion del 2026-08-31: la suite paso de ~1 min a no acabar en 4". El aviso salta
// al CONFIGURAR — y despues se compila con `ninja` mil veces sin volver a verlo. Paso una sexta vez:
// el arbol quedo en Debug, la suite dejo de terminar en 900 s, y estuve buscando la regresion en el
// codigo. No habia regresion: habia -O0.
//
// `__OPTIMIZE__` lo define el compilador cuando de verdad optimiza, asi que esto no puede quedarse
// desincronizado de la realidad como si se leyera `CMAKE_BUILD_TYPE`. Y sale en la PRIMERA linea de
// cada corrida: cualquier tiempo raro se explica solo.
```

## `tests/Common/HarukaTests.cpp`:40

```
// Andoni (20-09): "marcar por terreno, nubes, agua... agrupados, contador secundario de la cantidad de
// estos grupos, ordenados de mas simples a mas complejos". Desde el 10-10 el GRUPO ES LA CARPETA: los
// tests viven en `tests/<Modulo>/` reflejando `src/Haruka/<Modulo>/` y se registran solos
// (HARUKA_REGISTER_TESTS, Common/TestCommon.h). Aqui solo queda el ORDEN de las carpetas —de la que no
// depende de nada a la que depende de todo— con su descripcion y las claves viejas del filtro.
```

## `tests/Network/TestDGS.cpp`:755

```
// ⚠️ HASTA HOY `GameModule::step` IBA A NULO: la zona no avanzaba nada y el mundo era lo que el
// cliente dijera; el servidor solo respondia si o no, y ademas juzgaba contra el sampler ANALITICO
// mientras el cliente camina sobre la MALLA. Su propia nota mide el precio de esa asimetria: la malla
// llega a quedar 5,12 m por debajo, el margen fijo era 5,0 m, y **se expulsaba a jugadores legitimos**.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:2466

```
// 20 s de transitorio: el parche empezó en calma y la fuente con su ola, y esa diferencia es
// una ola de ERROR dentro del parche que solo se apaga al cruzar las franjas (medido: a los
// 3 s la correlación era 0,34 con la amplitud ya bien).
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:236

```
// AFINAR LA MALLA (`refine`, 2N con el mismo L) no cambia el mar: misma energía, misma cota en los
```

## `tests/Physics/Fluid/TestLiquidLevels.cpp`:103

```
// EL COSTE DE PLANIFICAR (27-11): con las peticiones del juego (raíz de 10,2 km, 11 profundidades; ~200 del estado del mar de prioridad 1
// sobre la costa, ~40 de la propia agua y la del cuerpo), `plan` probaba los pasos de "pedir el doble" uno a uno: ~3 800 disposiciones,
// 130-150 ms de CPU cada segundo en el juego (el tirón p98 de ~170 ms, `liquidsea.plan.replan`). Lo que debe salir: lo MISMO que probarlos
// uno a uno (la referencia de abajo, con `plan` sin tope como constructor de la disposición) y en menos de 5 ms.
```

## `tests/Physics/Fluid/TestLiquidLevels.cpp`:172

```
// EL INTEGRADO (26-11): la onda larga de su calado más hondo con Courant 2D (adelante-atrás en rejilla C: c·dt/dx ≤ 1/√2), y nunca más
```

## `tests/Physics/Fluid/TestSwellForcing.cpp`:129

```
// AL DOBLAR EL TROZO, NO SE CUENTA DOS VECES (17-11): `OpenSea::resizeBand` dobla (`doubleDomain` + `seedQuietModes`) y vuelve
// a poner lo que llega. La energía de antes queda en 1 de cada 4 modos; comparando modo a modo los otros 3 se llenaban
// enteros (+75 % del objetivo por doblez): en el juego, de 7 a 1670 m el estado acababa con ×1,6 de Hs. Tras los dobleces la
// Hs del estado sigue en lo que cabe en el trozo (15 %). Dos dobleces: el tercero, a malla fija, ya pierde las olas cortas.
```

## `tests/Physics/Machine/TestBoat.cpp`:185

```
// (28-11) LAS ARTICULACIONES de un barco (`VehiclePivot`, `pivotPose`): una torre gira alrededor de su eje vertical y el cañón se eleva
```

## `tests/Physics/TestPhysics.cpp`:301

```
// EL PERSONAJE ANDA AUNQUE EL ORIGEN DE JOLT LO HAYA FIJADO ALGO LEJOS (17-10).
//
// "El jugador no se puede mover, pero volando si". Jolt simula en float relativo a un origen que fijaba
// el PRIMER cuerpo y no se movia nunca; en la partida el jugador quedo a 9 407 km de el, donde un float
// resuelve 1 m y un paso de andar (2,5 cm) se redondea a cero. Se reproduce igual: un cuerpo anclado a
// 9 407 km entra primero, y despues el personaje anda 5 s a 1,5 m/s. CONTRAPRUEBA: el mismo paseo sin
// el cuerpo lejano (origen en el personaje) — los dos tienen que recorrer lo mismo.
```

## `tests/Physics/TestPhysics.cpp`:666

```
// Requisito de Andoni (2026-08-31): lo visible tiene que ser colisionable a 10-100 km, y las
// colisiones tienen que ser LAS MISMAS entre clientes. `terrain_collision_client_agreement` mide que
// la malla de anillos no puede darlo —a 10 km presenta un suelo 8,12 m distinto del que se pisa, y
// las tres politicas de corte posibles dan lo mismo porque el error es la CELDA, no el corte.
```

## `tests/Physics/TestPhysics.cpp`:769

```
// El diseño que se quiere —el DGS corriendo LA MISMA física que el cliente para validar, persistir y
// corregir— se apoya entero en esta afirmación, y hasta ahora nadie la había medido. El módulo de
// reglas de hoy la esquiva: `step` está a nulo y `validateMove` valida contra el sampler ANALÍTICO,
// no contra Jolt, con una caché de suelo mínimo para no expulsar a jugadores legítimos.
//
// ⚠️ Y HAY UN MOTIVO CONCRETO PARA DUDAR, MEDIDO HOY: la malla de colisión se construye alrededor de
// un ANCLA (`terrainClipFrame`, cuantizada a 4 m) y cliente y servidor no tendrán la misma. Con las
// celdas lejanas de 256 m, mover el ancla media celda mueve la superficie **4,12 m a 10 km**
// (`terrain_collision_grid_anchor_dependence`). Dos Jolt sobre mallas distintas no son la misma
// física por mucho que compartan el binario.
```

## `tests/Physics/XPBD/TestXPBD.cpp`:157

```
// Andoni, 2026-10-23: una sola física; rígidos, telas y líquidos sólo difieren en cómo resuelven. La
// tela toma gravedad, suelo y viento de `PhysicsEngine` (`IEnvironment`), y lo evalúa UNA vez por paso.
// Mide además el coste: el camino viejo (lambdas por partícula y subpaso) costaba 1,72 ms/paso con esta
// misma tela (900 partículas, 16 subpasos, -O2), y no puede costar más.
```

## `tests/Physics/XPBD/TestXPBD.cpp`:231

```
// (4) COSTE: no más que el camino viejo (1,72 ms/paso medido antes del cambio).
```

## `tests/RHI/Common/RHITestCommon.cpp`:16

```
// ⚠️ (7) y (8) YA NO ESTAN, Y NO PORQUE EL DRIVER MEJORARA: `harukaCubeFaceToDir` dejo de usar
// `sqrt(double)` del driver y hace la raiz con `harukaSqrtD` (ver cube_face.glsl, 16-09).
//
// ⚠️ Y (10), (11), (12) Y LOS DOS DE LA BISECCION TAMPOCO (16-10): NUNCA FUERON DEL DRIVER. La
// sonda media el residuo con `a - double(float(a))`, y el compilador (NIR) pliega esa ida y
// vuelta: el residuo salia CERO con un producto que era EXACTO (los 16 bits bajos de
// `6371000*0.31f` dan 30720 en la GPU y en la CPU, en GL y en Vulkan). Con el redondeo a float
// hecho sobre los bits (`lib/fp64.glsl`) los cinco casan con la CPU en AMD+OpenGL, y la regla de
// "entrada muerta = fallo" lo dijo. En Vulkan el mismo artefacto daba seis FALLOS en rojo.
// Lo que SI degrada AMD+OpenGL es la raiz en doble: (3) pasa por `normalize` y (6) es la raiz.
// ...y su consecuencia en el SUELO DIBUJADO: la misma raiz en doble en el vertice. Vulkan, mismo
// hardware y mismo frame: 0,19 cm de media a menos de 150 m; OpenGL: 4,2 cm (16-10).
```

## `tests/RHI/Common/RHITestCommon.h`:96

```
// ── AMD + OpenGL: CERRADO, Y POR ESO BAJA A ESTA LISTA (2026-09-09) ─────────────────────────────
//
// ⚠️ AQUÍ PONÍA "nada de AMD a propósito: su fp64 malo es un bug REAL y se quiere ver en rojo". Era
// lo correcto MIENTRAS la investigación seguía abierta: un fallo en rojo es un recordatorio de que
// falta entender algo. Ya no falta. El caso está cerrado y lo que queda no es información nueva cada
// vez que corre el banco, es la misma frase repetida nueve veces.
//
// Lo que se sabe, medido (2026-08-31 / 09-01):
//   · NO es la GPU: el MISMO hardware con Vulkan da las mismas cifras que NVIDIA (bake peor 0,0001 m
//     contra 0,0253 m en GL). Lo rompe el front-end GLSL del driver, que Vulkan no usa.
//   · No hay arreglo por código: están degradados hasta el PRODUCTO y la DIVISIÓN en doble, no sólo
//     las trascendentes. `harukaSqrtD` (Newton en float, sin `sqrt` de double) bajó el bake de
//     0,0253 a 0,0070 m y se quedó porque es mejor código, pero no cierra: la proyección cara→esfera
//     no se puede hacer sin multiplicar.
//   · La consecuencia sigue viva y NO se silencia donde importa: `GLDevice.cpp` suelta un bloque de
//     WARN al arrancar con la cifra y la frase "tu mundo NO coincide con el de los demás jugadores",
//     y el backend por defecto es Vulkan. Un XFAIL en el banco no le quita el aviso a nadie.
//
// La regla de abajo es la que hace que esto siga siendo honesto: si el driver mejora, estas entradas
// dejan de usarse y la tanda FALLA por entrada muerta. O sea que el día que Mesa lo arregle nos
// enteramos, en vez de arrastrar una excepción que ya no describe nada.
```

## `tests/RHI/Common/RHITestCommon.h`:178

```
// ⚠️ ESE ERA EL HUECO. Cada test dibuja, lee pixeles y comprueba una propiedad; los dos backends
// corren en el MISMO proceso, uno detras de otro, y nadie compara las dos imagenes. Aqui se guarda la
// captura de cada uno bajo un nombre y al terminar los dos se carean. Es lo que convierte un "se ve
// raro" en un numero.
```

## `tests/RHI/RHITestMain.cpp`:465

```
// ⚠️ Solo si SU test corrió (19-11): con un filtro (un test suelto) todas las entradas de los demás salían como "no se usó"
// y cualquier tanda corta en GL+AMD daba 4 FAIL falsos.
```

## `tests/RHI/TestRHIBasicsGPU.cpp`:230

```
// Ocurrió de verdad: los draws de escena acababan leyendo el UBO del planeta (176 B) como si fuera
// `PerFrameData` (240 B) → `view`/`projection` basura → pantalla NEGRA. Y ninguno de los tests de
// este banco lo cazó, porque todos probaban piezas AISLADAS y el fallo era de encadenado.
```

## `tests/RHI/TestRHIBasicsGPU.cpp`:401

```
// renderpass, -PipelineBarrier-None-07889), y lo ilegal es lo que pierde el dispositivo. Lo destapo
// la capa de validacion en el juego (17-10), tras un cuelgue de GPU que tumbo el escritorio.
```

## `tests/Renderer/TestGridMultigridGPU.cpp`:130

```
// ── EL MULTIGRID EN 2D (ny = 1), PERIÓDICO EN X Y Z (20-11): el de la corrección barotrópica de la celda alta (`ApicFluid`,
```

## `tests/Renderer/TestPrimitives.cpp`:8

```
// Y no era hipotético: las dos tapas del CILINDRO estaban del revés. Nadie lo había notado porque
// hasta hoy ningún cilindro llegaba a dibujarse — las 14 columnas del juego (y las ruedas) se
// pintaban como cajas, porque nadie interpretaba la forma declarada de un item. Al conectar esa
// forma con su primitiva, el agujero salió a la primera.
```

## `tests/Renderer/TestRendererGPU.cpp`:134

```
// ⚠️ FALLO MEDIDO (17-10): `ScenePass` reescribia UN solo UBO por objeto antes de cada draw. En GL
// `glBufferSubData` queda ordenado entre draws; en Vulkan el buffer es memoria mapeada y la escritura
// es un `memcpy` inmediato, asi que todos los draws del frame leian los datos del ULTIMO objeto. En el
// juego el Sol y la Luna salian con la matriz de otro y no se veian (y en GL si).
```

## `tests/Renderer/TestRendererGPU.cpp`:273

```
// ⚠️ AQUI HABIA DOS ENTRADAS DE MAR (`ocean.*` teselado y `ocean_far.*`) Y SUS SHADERS YA NO
// EXISTEN. El agua se migro al pase de nodos el 2026-09-01: dejo de tener geometria propia,
// asi que dejo de tener pipelines propios. La entrada nueva es la que hay que vigilar.
```

## `tests/Renderer/TestRendererGPU.cpp`:321

```
// (Aqui vivia `testOceanShading`, que dibujaba un triangulo a pantalla completa con
// `ocean_far.vert` + `ocean.frag` para comprobar que el mar dibuja agua y DESCARTA la tierra. Los dos
// shaders se borraron al migrar el agua al pase de nodos el 2026-09-01, y la propiedad que probaba la
// cubre ahora `testNodeWaterDraws`: la misma pregunta, pero sobre el pase REAL, con contraprueba de
// tierra y con centinela del readback.)
```

## `tests/Renderer/TestRendererGPU.cpp`:672

```
// ⚠️ AQUÍ HABÍA UNA ASERCIÓN DE "NO SE QUEMA" Y ERA UNA ALARMA FALSA. Falló en OpenGL, donde los
// props se ven bien — porque `prop_inst.frag` escribe HDR: en el motor va a un target
// `R11G11B10F` y pasa DESPUÉS por tonemapping. Este banco escribe a RGBA8 sin tonemapear, así que
// saturar es el comportamiento CORRECTO y asertar sobre ello acusaría a un inocente.
//
// Para medir de verdad la saturación de los props haría falta un render target HDR y leer
// floats, no el backbuffer de 8 bits. Se deja anotado en vez de dejar un test que miente: un
// instrumento que da falsos positivos hace más daño que no tenerlo, porque el siguiente que lo
// vea rojo va a buscar el bug donde no está.
```

## `tests/Renderer/TestRendererGPU.cpp`:688

```
// Los 16,75 ms medidos hasta ahora eran GEOMETRIA SOLA: el fragment del pase de nodos era una
// direccional fija de cuatro lineas. Con el material por clima y el triplanar esa cifra sube, y sin
// medirla no se puede decidir si el v5 cabe en el presupuesto.
```

## `tests/Physics/Fluid/TestHosOcean.cpp`:237

```
// puntos de antes, y después evoluciona IGUAL que el mismo mar puesto directamente en la malla fina
// (contraprueba: el de la malla gruesa sigue, y ese sí se separa: le faltan los modos cortos que
// crea la no linealidad). Es lo que deja seguir el arranque con una malla más fina sin rehacerlo.
```

## `tests/Renderer/TestRendererGPU.cpp`:925

```
// Contraprueba: un frame que no cabe crea un arena mayor (el viejo se retira hasta el frame
// siguiente), y solo entonces. ⚠️ EXACT, NOT DOUBLED (11-10): the arena grows to what is asked
// for (doubling recreated huge host-visible buffers, 157 -> 278 -> 671 ms measured), so the old
// "37 040 -> 65 536" no longer applies; what holds is: it grows to hold the frame, not to twice
// it, and within a frame or two it stops growing.
```

## `tests/Settings/TestTerrainQuality.cpp`:31

```
// ⚠️ EL DEFECTO ES `Medium`, NO `Low`, Y ES DELIBERADO. Este test esperaba `Low` "conservador"
// desde antes de la deduplicación de capas del array de terreno: pasó de 9 capas a 4 (las 9
// contenían 4 imágenes distintas — `grass_albedo` cargada CUATRO veces), y eso bajó el coste de
// 4096 con mipmaps de ~1,6 GB a ~716 MB entre albedo y normal. Con esa cifra, 4k por defecto sí
// cabe — y es además la única calidad cuyos assets VIENEN con el juego: 8k y 16k son paquetes
// opcionales (ver `GameSettings.h`).
//
// El test llevaba fallando desde el 2026-08-18 y era el único rojo del banco headless. No era un
// bug del código: era una expectativa que el código había dejado atrás con motivo escrito.
```

## `tests/World/CloudPassBench.h`:8

```
// Antes era UNA funcion de ~2 200 lineas (`testCloudVolumeDraws`): la preparacion y diez casos que se
// pasaban el estado por variables capturadas — la camara (`ojoA`, `mira`, `upCur`), la losa, los
// modos, `pasos`/`marcos`/`leer`, la profundidad atada. Cada caso tenia que DEVOLVER lo que tocaba
// para no contaminar al siguiente, y no todos lo hacian (el de profundidad dejaba `depthTex` y los
// targets de blit; el de coste, `marcos`/`leer`/`pasos`/`hCur`; el de convergencia, `ojoA = 1030`).
// Y un `return` temprano en un caso se saltaba todos los de detras.
// Ahora cada caso es un test con su PROPIO banco recien montado: el orden no cambia el resultado y un
// caso que aborta no se lleva a los demas. Los casos son metodos para que su codigo no cambie: lo que
// antes era una variable capturada es un miembro.
```

## `tests/World/Planet/TestSkyAtmosphere.cpp`:2

```
// EL CIELO Y LA LUZ POR FISICA (`World/Planet/Atmosphere.h`, `SkyRadiometry.h`), 2026-10-17.
//
// Andoni: "la atmosfera los colores estan harcodeados no por atmosfera" y "que la luz la haga real con
// radiacion de luz etc no post añadido". Lo que se mide aqui, sin motor ni GPU:
```

## `tests/World/Planet/TestSkyEphemeris.cpp`:2

```
// EL SOL QUIETO Y EL PLANETA QUE SE MUEVE (`World/Planet/SkyEphemeris.h`), 2026-10-17.
//
// Andoni: "haz que el sol este quieto y que el planeta se mueva y la luna". Lo que se demuestra, con el
// reloj del juego (dia de 24 h) y sin motor:
```

## `tests/World/Planet/TestSkyEphemeris.cpp`:8

```
//  - la Luna sale y se pone cada dia (antes no: no la afectaba el giro), unos 50 min mas tarde cada
//    dia, y sus fases van al ritmo del mes SINODICO (29,5 dias), no del sidereo;
```

## `tests/World/Props/TestGrassSystem.cpp`:10

```
//     instancias. Si no, separar los sistemas habría cambiado el bosque o raleado el prado.
//  2. LA MEMORIA BAJA DE VERDAD: muchos menos registros que matas (es para lo que existe).
```

## `tests/World/Props/TestGroundScatterGPU.cpp`:186

```
// ── EN LOS TRIANGULOS DE LA MALLA, NO EN EL TEXEL FINO (17-10) ─────────────────────────────
// "La hierba sobresale del terreno": se apoyaba en la bilineal del mapa en cada téxel, y el nodo
// se dibuja con ZANCADA. Aquí la rampa lleva baches de 0,40 m en los téxeles IMPARES: con zancada
// 2 los vértices de la malla caen solo en téxeles pares, así que lo que se DIBUJA es la rampa lisa
// y la hierba tiene que estar en ella. CONTRAPRUEBA: el mismo nodo con zancada 1 dibuja los
// baches, y la hierba los sigue.
```

## `tests/World/Props/TestPropCollisionPhysics.cpp`:4

```
// Why this exists (12-10): Andoni, "los props no tienen colision". `PropSystem.cpp` tested
// `#ifdef HARUKA_MOD_PHYSICS` without including "Haruka/Core/Modules.h", the only place that macro is
// defined, so `refreshColliders` and `meshShapesFor` compiled to NOTHING: its object file held no call
// to the physics at all. `prop_collider` checks the geometry of the colliders and passed throughout,
// because nothing ran the path from the registry into the physics. This test runs it, end to end,
// with the prop's real mesh and the player's capsule. (The build now also refuses a file that tests
// HARUKA_MOD_* without that include: `cmake/check_modules_include.cmake`.)
```

## `tests/World/Terrain/TestTerrainDrawnGPU.cpp`:35

```
// ⚠️ YA NO ES 1, Y NO ES UN BUG (2026-08-25): `TerrainNodePool::request` encola tambien los
// eslabones que le faltan a la cadena raiz->nodo, porque el selector solo pide HOJAS y sin eso
// la caida por ancestro se saltaba niveles. Un nodo de nivel 14 arrastra su cadena, asi que con
// 4 huecos se generan 4. Lo que este test necesita no es cuantos, sino que el PEDIDO este entre
// ellos — y eso lo comprueba el `slot >= 0` de aqui debajo, que lo busca por identidad.
```

## `tests/World/Terrain/TestTerrainDrawnGPU.cpp`:90

```
// ⚠️ ESTE BLOQUE ESTABA DESCUADRADO Y EL TEST NO PODIA VERLO.
//
// Era `{ mat4 mvp; vec4 center; ivec4 node; ivec4 grid; ivec4 edge; vec4 misc; }`, y el bloque
// real de `terrain_node.vert` es `{ mvp, center, centerLo, lod, grid, edgeUnused, misc, shade,
// texAnchor, lightDir }`. Faltaban `centerLo` y `lod`, asi que TODO lo de despues caia 32 bytes
// antes: el `grid` del test aterrizaba en `uLod`, y su `misc[0] = R` en `uEdgeUnused`. **El
// shader leia el radio del planeta como 0.**
//
// Un bloque uniforme mal copiado no da error de compilacion —lee el campo de al lado— y aqui
// encima el test seguia pasando, porque lo que comprueba despues es el SSBO de alturas y no lo
// dibujado. Dibujaba basura y nadie miraba. El `static_assert` es lo que impide que vuelva.
```

## `tests/World/Terrain/TestTerrainDrawnGPU.cpp`:171

```
// ⚠️ `copyBuffer` VA FUERA DE TODO FRAME, Y METERLO DENTRO PIERDE EL DISPOSITIVO.
//
// En Vulkan `VKDevice::copyBuffer` hace `submitOneShot`: un envío inmediato a la cola. Estaba
// entre `beginFrame` y `endFrame`, así que enviaba con el command buffer del frame todavía
// abierto y su semáforo de `vkAcquireNextImageKHR` sin esperar. La validación lo cantaba en
// cadena ("Semaphore must not have any pending operations", "command buffer is in use") y
// acababa en `VK_ERROR_DEVICE_LOST`.
//
// Y el daño no se quedaba aquí: una vez perdido el dispositivo, TODOS los tests de Vulkan
// posteriores medían sobre una GPU muerta. El de cobertura leía 0 % y yo estuve un buen rato
// buscando en el pase un fallo que no existía. Un test que corrompe el estado global no falla
// solo él — falsifica a los que vienen detrás.
//
// `submitOneShot` espera a que su propio envío acabe, así que aquí no hace falta ninguna fence.
```

## `tests/World/Terrain/TestTerrainDrawnGPU.cpp`:916

```
// ⚠️ `screenWant` IS THE RENDERER'S `vertexPx / errorPx`, NOT A WRITTEN 4.0 (11-10). The 4.0
// was 8 px / 2 px; since `vertexPx` went to 24 (23-09) the shader gets 12, and the test
// compared the GPU with a law the game no longer uses (measured: 1.66 against 0.16).
```

## `tests/World/Terrain/TestTerrainDrawnGPU.cpp`:1175

```
// ── ⚠️ DESDE ORBITA EL PLANETA NO ES DEL COLOR DEL AIRE (2026-09-18) ────────────────────────
//
// Andoni: "en orbita esta todo en blanco". No eran las nubes: la perspectiva aerea del terreno
// extinguia por la DISTANCIA geometrica (e^{-dist/L}, L = 18-60 km), y desde 2 000 km eso es
// cero: todo el planeta del color del aire bajo el horizonte. Ahora la extincion integra el aire
// atravesado con una atmosfera exponencial (lib/aerial.glsl, `aerial.w` = escala de altura).
// Se mide el desvio del color del planeta al nadir desde 2 000 km respecto a SIN aire:
// con el aire de verdad tiene que quedar cerca; con el camino plano (w = 0, el bug) se va entero.
```

## `tests/World/Terrain/TestTerrainNode.cpp`:1004

```
// ⚠️ EL CONTRATO CAMBIO (2026-08-24): el presupuesto ya NO se aplica al encolar, sino
// DESPUES de ordenar por cercania. Antes se cortaba en `request`, asi que los que se
// generaban eran los que el recorrido visito primero — un orden espacial arbitrario. Al
// girar 90 grados entran 935 nodos nuevos y solo caben 170 por frame: cuales de esos 170 se
// eligen es la diferencia entre que se resuelva lo cercano o lo lejano.
for (uint32_t i = 0; i < 10; ++i) pool.request(NodeId{ PlanetFace::FRONT, 4, i, 0 });
// ⚠️ EL CONTRATO VOLVIO A CAMBIAR (2026-08-25): se encola tambien LA CADENA DE ANCESTROS.
// El selector solo pide HOJAS, asi que un nodo interior solo era residente por accidente —de
// cuando el mismo fue hoja— y la caida por ancestro podia saltarse hasta 4 niveles. El
// geomorph solo sabe cerrar UNO (apunta al padre), asi que lo demas quedaba como pincho.
// 10 hojas de nivel 4 (i=0..9) arrastran 5 padres + 3 abuelos + 2 bisabuelos + la raiz.
```

## `tests/World/Terrain/TestTerrainNode.cpp`:1151

```
* El geomorph cierra el escalón contra el vecino grueso apuntando a la altura del **padre**. Eso solo
* vale si el vecino está a UN nivel: con dos quedan 0,339 m y con cuatro **1,372 m**, que es lo que
* se ve como pinchos.
*
* El árbol que devuelve `nodeSelectVisible` ya es 2:1 (0 saltos de más de uno a cualquier
* presupuesto). El que se DIBUJA no lo era, y la causa está en el pool: **el selector solo pide
* HOJAS**, así que un nodo interior solo llegaba a ser residente por accidente —de cuando él mismo
* fue hoja— y un nodo sin hueco caía al ancestro residente más profundo, que podía estar a cuatro.
*
* Desde el 2026-08-25 `request` encola también los eslabones que le faltan a la cadena raíz→nodo y
* `prioritisePending` los emite de grueso a fino, así que lo residente es un SUBÁRBOL CONEXO desde
* la raíz y el ancestro más profundo de una hoja pedida es su padre.
*
* ⚠️ Se mide el A/B con `setChainAncestors`, no se afirma. Y con el presupuesto REAL del motor: con
* uno infinito todo es residente y no hay caída que medir — el test pasaría sin comprobar nada.
*
* ── ⚠️ LO QUE LA MEDIDA CORRIGIÓ (2026-08-25) ──────────────────────────────────────────────────
*
* `TODO.md` daba por hecho que *"el arreglo va en la política del POOL"*. La medida dice otra cosa:
* **en reposo la política vieja también converge a 0 caídas profundas.** No eran un estado estable,
* son transitorias — del presupuesto, mientras entran nodos nuevos. La cadena baja la caída peor
* girando de **11 a 5 niveles** (9 nodos → 4), que es una mejora real del transitorio, pero no es
* la causa de un pincho que se vea estando quieto. Para eso hay que mirar a otro sitio.
```

## `tests/World/Terrain/TestTerrainNodeDemand.cpp`:357

```
// ⚠️ HALLAZGO (18-09): con el horizonte POR COTA la demanda a 2 m es de 6 215 nodos (relieve de
// 915 m: horizonte a 107 km) contra los 3 072 del juego: SATURA. Con el horizonte liso (cota 0)
// eran ~2 900 y no saturaba. En el juego el pool da la cota REAL de cada nodo (el mar a 0 no
// amplia nada), asi que la demanda real esta entre las dos y hay que leerla del log (`sel N`).
```

## `tests/World/Terrain/TestTerrainNodeDemand.cpp`:790

```
// ⚠️ LA BASE NO PUEDE SALIR DE `up`. Mirando al nadir `fwd == -up`, asi que `cross(fwd, up)`
// es CERO y `normalize` devuelve NaN: los rayos salen NaN, las comparaciones con NaN son
// todas falsas y el test contaba 2401 agujeros de 2401 — "no se ve el planeta" cuando lo que
// no existia era el rayo. Se elige el eje mundial MENOS alineado con `fwd`.
```

## `tests/World/Terrain/TestTerrainNodeDemand.cpp`:841

```
// ── LOS CONTADORES DE DESCARTE, QUE MENTIAN ─────────────────────────────────────────────────
//
// El log del juego decia `horizonte 0` en TODOS los frames. No era un hallazgo: el renderer
// sacaba el desglose llamando dos veces mas al selector con los MISMOS argumentos y restando
// tamaños, asi que la resta del horizonte era 0 por construccion y el cono se llevaba la culpa
// de todo. Ahora los cuenta el selector por dentro. Aqui se comprueba que dan algo real.
```

## `tests/World/Terrain/TestTerrainNodeDemand.cpp`:922

```
* Publicar el rango de verdad (antes salía vacío) hace que el criterio mida la distancia al TERRENO
* y no al mar. Eso es correcto — y multiplica la demanda, porque el error de un nodo bajo los pies
* pasa de 0,53 px a 634 px. Si la demanda se dispara muy por encima del presupuesto, el selector
* queda permanentemente hambriento y eso produce los DOS sintomas reportados a la vez:
*
*   · **PINCHOS** — vecinos con más de un nivel de diferencia; el geomorph solo cierra uno.
*   · **PARPADEO** — quién se queda sin dividir cambia con el menor movimiento de cámara.
*
```

## `tests/World/Terrain/TestTerrainNodeDemand.cpp`:1031

```
// defecto de `capacity`, y hasta ahora ese valor (1024 -> presupuesto 768) era heredado de
// cuando el criterio media al nivel del mar y pedia mucho menos.
```

## `tests/World/Terrain/TestTerrainNodeGPU.cpp`:159

```
// ⚠️⚠️ LA EXPLICACION QUE HABIA AQUI ERA FALSA, Y DECIDIA ARQUITECTURA. Decia: "eso es `sqrt`
// sobre `double`; GLSL no exige redondeo correcto para dobles, así que el driver puede
// resolverlo con iteraciones y no coincidir con la CPU — y por eso el v5 exige **GPU también
// en el servidor**, porque la identidad alcanzable es GPU↔GPU y no CPU↔GPU".
//
// Medido el 2026-08-31 en las cuatro combinaciones de este equipo (`testGpuFp64` con las
// entradas por SSBO, y `testBakeStageBisect` sobre los 16 641 téxeles):
//
//     AMD RENOIR + OpenGL   bake peor 0,0253 m · 85 % de téxeles > 1 mm   <- el unico roto
//     AMD RENOIR + Vulkan   bake peor 0,0001 m · 0 téxeles > 1 mm
//     NVIDIA 3050 + OpenGL  bake peor 0,0002 m · 0 téxeles > 1 mm
//     NVIDIA 3050 + Vulkan  bake peor 0,0001 m · 0 téxeles > 1 mm
//
// El `sqrt` de doble NO es el problema: en tres de las cuatro celdas `harukaCubeFaceToDir`
// casa con `cubeFaceToDir` de C++ **hasta el ultimo bit** (residuo sub-float identico). Lo
// que rompia era el compilador de GLSL del driver de OpenGL de AMD, que degrada
// `inversesqrt(double)` a precision de float. Ver [[amd-opengl-degrada-fp64]].
//
// ⚠️ CONSECUENCIA PARA EL PLAN: **el servidor NO necesita GPU.** Lo que queda entre CPU y GPU
// son 0,0001-0,0002 m, y eso es el redondeo en float de la suma de octavas, no la geometria.
// La premisa de "GPU obligatoria en el servidor" se apoyaba en una medida de una sola maquina
// con el unico backend roto de los cuatro.
```

## `tests/World/Terrain/TestTerrainNodeGPU.cpp`:974

```
// ⚠️ LA FENCE VA **DESPUES** DE LA COPIA, NO ANTES. Esta es LA causa de todo el enredo del
// "bug 9": con la fence antes, `mappedData` leia el destino a medio llenar y salian 399 m de
// divergencia contra la CPU — solo en OpenGL. La generacion SIEMPRE fue correcta.
```

## `tests/World/Terrain/TestTerrainNodeParity.cpp`:155

```
// ⚠️ Y EL MORPH, QUE ES RENDER-ONLY. La fisica no lo aplica: muestrea el campo y ya. Asi que
// donde el morph vale >0, lo DIBUJADO se aparta de lo que se PISA a proposito — y esa es
// justo la clase de fallo invisible que tenia el v4 (se veia bien y la colision decia otra
// cosa). Hasta el 2026-08-25 este test no lo modelaba, o sea que no podia verlo.
```

## `tests/World/Terrain/TestTerrainNodeParity.cpp`:965

```
* ── EL PINCHO QUE NO ERA UNA GRIETA ─────────────────────────────────────────────────────────────
*
* `terrain_node.vert` calculaba la diferencia finita de la normal SIEMPRE a ±1 téxel, mientras la
* geometría se dibuja cada `stride` téxeles. Con stride 2 o 4, un triángulo abarca 2-4 téxeles y sus
* vértices recibían normales de rugosidad SUB-TRIÁNGULO: al interpolarlas a lo largo del triángulo,
* el sombreado salta. Se lee como pinchos **dentro de cada nodo**, y por eso ningún instrumento de
* costuras lo veía — no es una grieta, es iluminación describiendo una superficie que no existe.
*
* Aquí se mide el ángulo entre la normal SOMBREADA y la GEOMÉTRICA del quad que de verdad se
* rasteriza, con la regla vieja (±1) y con la nueva (±stride). La contraprueba es la propia regla
* vieja: si no empeorara con el stride, este cambio no estaría arreglando nada.
```

## `tests/World/Terrain/TestTerrainNodeParity.cpp`:1127

```
* Andoni fijó el requisito el 2026-08-31: **lo visible tiene que ser colisionable, 10-100 km.** Eso
* convierte esta medida en un criterio de aceptación y no en una curiosidad.
*
* `terrainTriM(radM) = max(radM·0.002, 0.5)` es el corte de octavas de la colisión, y su entrada es
* **la distancia al jugador**. O sea que la altura del MISMO punto del mundo depende de dónde esté
* mirando quien pregunta. Dos clientes a distinta distancia pisan suelos distintos, y a un mismo
* jugador el suelo le sube o baja mientras se acerca.
*
* ⚠️ LA MEDIDA ANTERIOR LLEGABA A 2500 m Y SE LEYÓ COMO SI FUERA EL TOPE. Daba 0,313 m y "satura",
* pero no satura: es que entre 1200 y 2500 m no se apaga ninguna octava nueva. Con el requisito a
* 10-100 km el barrido tiene que llegar ahí, porque cada octava que cruza su guarda de Nyquist añade
* su amplitud entera de golpe.
```

## `tests/World/Terrain/TestTerrainNodeParity.cpp`:1217

```
* Requisito de Andoni (2026-08-31): **lo visible tiene que ser colisionable, 10-100 km**, y las
* colisiones tienen que ser las mismas entre clientes. Eso es UN numero, no dos, y hay que medirlo
* como uno.
*
* ⚠️ MEDIRLO POR SEPARADO ENGANA, Y CASI ME COME. Hay dos mecanismos:
*
*   · **el CORTE** — `terrainTriM(radM)` apaga octavas segun la distancia AL JUGADOR;
*   · **la REJILLA** — `terrainRingNode` coloca los nodos en `k·cell` DESDE EL ANCLA, asi que al
*     caminar la rejilla se desplaza y la bilineal entre nodos cambia bajo un objeto quieto.
*
* Medidos aparte, "cortar por la celda del anillo" baja el termino de rejilla 7x (4,12 -> 0,58 m a
* 10 km) y parece el arreglo. Pero encarece el otro —la celda es MAS GRUESA que el corte de hoy, o
* sea menos octavas— y el total puede empeorar. Un arreglo que mejora un sumando y empeora el otro
* mas no es un arreglo; es un numero correcto contando media verdad.
```

## `tests/World/Terrain/TestTerrainNodeParity.cpp`:1322

```
* Andoni, 2026-08-31: *"¿tiene buen rendimiento y es replicable en clientes? entonces es un sí"*.
```
