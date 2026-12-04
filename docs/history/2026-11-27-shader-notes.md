# Shaders: what each rule fixed

- **Date:** 2026-11-27
- **Component:** shaders
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `assets/shaders/cloud_vol.frag`:5

```
* ── QUÉ CAMBIA RESPECTO AL CIELO ────────────────────────────────────────────────────────────────
* El cúmulo se pintaba en `sky.frag`, que es un pase de FONDO: sin profundidad, antes que la
* escena. Eso tenía dos consecuencias que no se arreglan retocando el fondo:
*   · cualquier objeto de la escena tapaba la nube, estuviera donde estuviera;
*   · **no existía un "dentro"** — un telón no tiene interior, así que atravesar una nube era
*     imposible por construcción.
* Aquí la nube se RECORRE. Si el rayo empieza dentro de la losa, la marcha empieza dentro y la
* pérdida de visibilidad sale de la propia integración: no hay ningún efecto de "blanqueo" que
* programar ni activar.
```

## `assets/shaders/cloud_vol.frag`:62

```
/// ⚠️ ERA UN ESCALAR PARA TODA LA PANTALLA (`u_slab.z`), muestreado en el punto que la camara tiene
/// DEBAJO. A ras de suelo se nota poco: lo que ves cabe en unas decenas de km y el tiempo no cambia
/// tanto. Desde orbita es otra cosa — a 557 km ves miles de kilometros de planeta, y todos recibian
/// el tiempo de UN punto. Por eso no podia parecer un planeta desde el espacio: no hay frentes, hay
/// un valor. Reportado mirando la pantalla ("desde orbita deberian de verse") y confirmado con la
/// linea del log: `cobertura=0.10 -> SE DIBUJA`, o sea que el pase corria y pintaba un 10 % de nube
/// uniforme sobre el hemisferio entero.
///
/// Ahora la cobertura viaja como una equirect pequeña (`u_coverTex`) horneada del MISMO
/// `WeatherSystem` que ya decide el tiempo — el shader sigue sin inventar cuanta nube hay. `u_slab.z`
/// pasa a ser el MAXIMO del planeta, y solo se usa para la salida rapida: si en ningun sitio hay
/// nube, no hay nada que marchar.
```

## `assets/shaders/cloud_vol.frag`:152

```
// ⚠️ POR QUE. El cirro (8 km) y el altocumulo (4 km) los pintaba `sky.frag`, que es un pase de FONDO:
// sin profundidad, sin poder componerse sobre la escena, y con la puerta `t > 0.02` que solo deja
// mirar HACIA ARRIBA. Consecuencia medida: al pasar de 4 km el altocumulo **se esfuma**, al pasar de
// 8 el cirro, y nunca se ven por debajo de ti. Reportado como "se desvanecen con la subida de altura
// como si estuvieran pegados al fondo" — porque lo estaban.
//
// Aqui las tres capas son cascaras de verdad: se cortan contra el rayo, se recortan contra la
// profundidad de la escena y se componen encima. Se pueden atravesar y se ven desde arriba, que es lo
// que `cloud_vol.frag` ya sabia hacer para el cumulo (tiene el caso `hitBase && b0 > 0` que invierte
// el orden de entrada al mirar desde encima de la capa).
//
// ⚠️ EL PRESUPUESTO DE PASOS NO SUBE: los 64 de antes se REPARTEN. El cumulo es el cuerpo y se lleva
// la mayoria; las dos altas son velos finos y con pocos pasos ya quedan resueltas.
```

## `assets/shaders/cloud_vol.frag`:210

```
/// ⚠️ b ERA 0,5 (Hillaire): la tercera octava se atenuaba con τ/4 y, con la fase hacia delante casi
/// alineada con el Sol, el NÚCLEO grueso de un cúmulo a contraluz devolvía casi tanta luz como el
/// borde: la nube entera brillaba en crema, plana (captura a contraluz, 18-10). Un cúmulo real a
/// contraluz es gris oscuro con el borde fino plateado; con 0,7 el núcleo se apaga y el borde sigue.
```

## `assets/shaders/cloud_vol.frag`:882

```
// ⚠️ AQUI SE CONSTRUIA EL MARCO TANGENTE DE LA CAMARA (`g_e1`/`g_e2`) Y ERA EL BUG: el campo se
// indexaba proyectando cada punto sobre él, así que el cielo viajaba con el jugador. Ya no hay
// marco que construir — el campo se indexa por la posición. Ver `lib/cloud_volume.glsl`.
```

## `assets/shaders/fluid_nest_feed.comp`:70

```
/// LA COTA DE FUERA, SOLO DE COLUMNAS CON AGUA (27-11): la "superficie" de una columna SECA del grueso es su lecho (la media de una celda
/// grande); bilineal con ella, en la banda del fino aparecía agua donde su terreno fino queda por debajo — una fuente sin fin en cada borde
/// tierra adentro (la lluvia "crecía" 6× más deprisa que lo que llovía). Sin ninguna con agua: −1e6 (seco: la banda lo deja en su lecho).
```

## `assets/shaders/fluid_relax_to.comp`:34

```
// EL LÍQUIDO EN DOS FORMAS (21-11): las columnas de AQUÍ (`ApicFluid` `uSurf`: cota [0,N), forma [12N], caudal −x [13N], −z [14N]) y su
// lecho. Una columna integrada no tiene partículas: el retorno (fino → grueso) va a su cota y su caudal.
```

## `assets/shaders/fluid_relax_to.comp`:54

```
// EL RETORNO, CON LA SUPERFICIE MEDIA (22-11): la cota de la fuente LLEVA esas olas; tomarla como media (calado y techo del perfil
// lineal) quitaba de más bajo la cresta y de menos bajo el seno — un error de segundo orden en fase con la ola (el orden del transporte
// de Stokes) que el padre recibía como corriente media y devolvía al hijo por su banda: el nivel del hijo 3D hacía una cúpula de +4 cm
// (`LiquidLevelsSeaWaves`, sin retorno no). La media = la cota menos la de las olas (como `inflowSurfaceBase` en `apic_fluid.comp`).
```

## `assets/shaders/fluid_relax_to.comp`:147

```
// EN TIERRA, LA PROFUNDIDAD MEDIA DE LA FUENTE EN TODA LA CELDA (27-11): tomada en UN punto (el centro), con la lluvia recogida
// en las hondonadas del fino, una celda gruesa de cientos de metros tomaba la cota de una hondonada — decenas de metros de agua
// sobre toda la celda (miles de millones de m³ en un minuto de lluvia). El agua se conserva: la media de la lámina.
// TIERRA si lo es AQUÍ o en la FUENTE (27-11): con solo el lecho de aquí, al sembrar un nivel fino cuyo terreno queda bajo el
// mar dentro de una celda gruesa de tierra, tomaba la COTA del padre — su lecho grueso más la lámina — sobre un lecho más bajo.
// La cota solo pasa de mar a mar; si no, la profundidad (que conserva).
```

## `assets/shaders/fluid_relax_to.comp`:170

```
// EN EL MAR, solo donde la fuente TIENE AGUA (28-11): una columna seca de la fuente no dice nada del nivel del mar. En alta mar
// los hijos 3D salían secos (su cota = su lecho, −2 000 m) y el retorno se los copiaba al padre: la raíz se vaciaba a −370 m y el
// acorazado se hundía (con `LVL_NORETURN` la raíz se quedaba en +0,06 m).
```

## `assets/shaders/fluid_relax_to.comp`:207

```
// EL RETORNO LLEVA TAMBIÉN EL NIVEL (22-11): con solo la velocidad, el padre recibía el flujo medio del hijo pero no su cota, se vaciaba
// donde el hijo estaba alto (−14 cm), su presión empujaba agua hacia ahí — hacia DENTRO en la banda del hijo, que lee al padre — y el
// hijo ganaba masa: una cúpula que se realimentaba (`LiquidLevelsSeaWaves` 3D +5 cm; sin retorno, plano). La vertical lleva la
// superficie de aquí hacia la cota MEDIA de la fuente (sin las olas que aquí no van) a `kLevelTie` por segundo, como la
// zona atada de `apic_fluid.comp` (lo que falte de cota, repartido en la altura). Conserva el agua de aquí: la mueve la presión.
```

## `assets/shaders/grid_multigrid.comp`:52

```
// LOS BLOQUES DISPERSOS (20-11): por nivel, una MÁSCARA de un float por grupo de 128 celdas (1 = alguna celda del sistema, d > 0).
```

## `assets/shaders/lib/aerial.glsl`:10

```
* ⚠️ AQUI HABIA un `mix(colorDelCielo, col, exp(-d/L))` con el color del cielo sacado de la paleta de
* cuatro colores y una visibilidad L elegida (60 km seco, 18 km humedo). Andoni (17-10): "la
* atmosfera los colores estan harcodeados no por atmosfera".
```

## `assets/shaders/lib/cloud_volume.glsl`:71

```
/// ⚠️ ERA `p = fract(p*0.1031); p += dot(p, p.yzx+33.33); fract((p.x+p.y)*p.z)` (el "hash 13" de
/// Hoskins), y en coma flotante es CAOTICO: con p ~ 3 000 (las coordenadas que ve el pase) un ulp
/// de diferencia en `p*0.1031` se multiplica por ~100 dos veces y el hash cambia del todo. Los
/// compiladores no redondean igual: con el MISMO shader y la MISMA GPU, OpenGL y Vulkan daban
/// hashes distintos en el 39 % de los nudos (sonda `cloud_noise_probe`), y de ahi un cirro al
/// cenit del 53,7 % en GL contra 67,3 % en Vulkan, con facetas rectas en Vulkan (dos esquinas de
/// una celda con hashes "de otro compilador" = una arista recta). O sea: no existia UN campo de
/// nubes, existia uno por compilador.
/// Ademas `fract(p·0,1031)` es casi lineal entre nudos vecinos: el ruido viejo estaba
/// correlacionado por los ejes de la malla (hecho exacto en enteros salia un cumulo alargado 2,2:1
/// desde el nadir), y lo unico que lo disimulaba era el caos de redondeo. Los nudos son ENTEROS y
/// se mezclan como enteros (pcg3d, Jarzynski & Olano 2020): exacto en cualquier compilador y GPU,
/// blanco e isotropo. El tamano de las celdas del cumulo se recalibro para este ruido
/// (HARUKA_CLOUD_HORIZ_SCALE).
```

## `assets/shaders/lib/cloud_volume.glsl`:141

```
// ⚠️ EL CAMPO ERA 2D Y POR ESO LAS NUBES IBAN PEGADAS AL JUGADOR (2026-09-07) ────────────────────
//
// Un fBm 2D necesita DOS COORDENADAS, y sobre una esfera eso obliga a elegir un marco tangente.
// `cloud_vol.frag` lo sacaba del OJO:
//
//     up0 = normalize(-u_planetC.xyz);            // la vertical DE LA CAMARA
//     e1  = normalize(cross(vec3(0,1,0), up0));
//     e2  = cross(up0, e1);
//     uv  = vec2(dot(p, e1), dot(p, e2)) * fscale;
//
// La prueba de que eso ata el cielo a quien mira cabe en una linea: e1 y e2 son PERPENDICULARES a
// up0, asi que el punto del cenit —el que esta justo encima de la camara, p = up0*(R+alt)— da
// `uv = (0,0)` SIEMPRE, estes donde estes en el planeta. O sea que el mismo rasgo del campo se
// queda clavado sobre tu cabeza mientras caminas: las nubes no se quedan atras nunca. Reportado
// como "las nubes se mueven con la posicion del personaje", y es literalmente eso.
//
// No se arregla con otro marco tangente: por el teorema de la bola peluda NO EXISTE un campo
// tangente continuo y no nulo sobre una esfera, asi que cualquier eleccion 2D tiene una
// singularidad (equirect la pone en los polos y ademas parte una costura en el antimeridiano; una
// ortografica fija estira las nubes en bandas por medio planeta). El dominio correcto de un campo
// sobre una esfera es el ESPACIO, no un plano: se indexa por la posicion 3D relativa al CENTRO del
// planeta y deja de haber marco que elegir.
//
// ⚠️ COSTE, dicho con numeros y no con adjetivos. El ruido 3D cuesta 8 hashes por octava contra 4
// del 2D, asi que la traduccion ingenua (mismas 5 octavas, mismas 4 llamadas) seria 160 hashes por
// muestra contra los 80 de antes: DOBLE en el bucle mas caliente del motor. No hace falta pagarlo:
//   · el WARP es un desplazamiento suave del dominio — dos octavas ya lo dan, las tres de arriba
//     solo le ponen grano a un offset;
//   · la octava 5 de la FORMA pesa 1/32 y esa banda ya la cubre `harukaCloudDetail`, que sigue ahi.
// Quedan 3*(2*8) + 2*(4*8) = 112 hashes contra 80: +40 %, no +100 %. Sin medir en maquina — el
// pase se dibuja a 1/4 de lado y se compone, asi que el numero a mirar es el del frame, con `perf`.
```

## `assets/shaders/lib/cloud_volume.glsl`:558

```
// ⚠️ `minTop` lo pone el LLAMADOR a partir del espesor de la losa en metros: una nube floja no
// puede quedar por debajo de lo que la marcha resuelve (ver `HARUKA_CLOUD_MIN_THICK_M`). Con el
// 22 % fijo y una losa de 280 m salían jirones de 62 m, muestreados a 50-360 m por paso con
// jitter por píxel: GRANO (22,8 % de píxeles a más de 10/255 de su media 3x3, medido en el
// banco con el horneado real; 0 % en las capas altas, que llenan su losa).
// ⚠️ EL TECHO SUBE CON LA FUERZA AL CUADRADO, no linealmente. Con la vertical del campo comprimida
// (columnas) y el techo lineal, cualquier nube que pasaba el umbral llegaba al techo de la losa:
// torres de 2,4 km y 1 km de ancho (medido 1,01:1). Solo los nucleos fuertes suben; el resto son
// cumulos bajos y anchos, que es lo que hay en un cielo de buen tiempo.
// ── DOMO: la seccion se ESTRECHA con la altura ─────────────────────────────────────────────
// Antes: `techo = f(fuerza)` y dentro `perfil(f/techo)·fuerza`. Con fuerza baja eso es una LAMINA
// fina (medido en el juego: parches planos con banding). Un cumulo es lo contrario: en la base
// TODA la huella es nube (base plana) y segun se sube solo sobreviven los picos del campo — asi
// salen los domos, la coliflor y los bordes que se afinan hacia arriba. Es el "gradiente de
// altura" clasico: el umbral de fuerza sube con la altura.
// El techo que puede alcanzar la columna: hasta ~el 60 % de la losa por los bultos (topMul 0,6..1,4),
// no la losa entera — con toda la losa salian torres de 2,4 km (1,7:1 medido).
// ⚠️ Se probo 0,75 (17-09) contra las "rayas" de cumulos lejanos vistos desde 1 km por encima: el
// banco ("encima del cumulo, -5") no cambio nada visible —esas lentes son la cima de cada nube en
// escorzo, a 10-20 km, y no dependen de la altura del domo— y subian los cortes del cumulo (72).
// ⚠️ SIN TOPE DURO. Era `min(MINTOP + 0,38·topMul, 1,0)`: con cobertura alta el exceso del campo
// es grande en todas partes, la torre (x1,9) llevaba `topMul` por encima de 2 y el `min` dejaba
// TODA la nube en el techo de la losa — un deck PLANO ("hay nubes grandes que salen planas").
// Ahora el techo satura suave: 1 − e^(−0,55·topMul), que con topMul 0,45..2,7 da 0,39..0,82 de la
// losa, y los bultos (±40 %) siguen moviendo la cima ±0,08 (200-280 m) tambien en el deck: es lo
// que hace celular un estratocumulo en vez de una bandeja.
```

## `assets/shaders/lib/cube_face.glsl`:96

```
* ⚠️ Faltaba: este fichero solo tenía la INVERSA, porque hasta ahora ningún shader necesitaba ir de
* cara a dirección — el clipmap parte de un marco tangente, no de coordenadas de cara. El quadtree
* del v5 sí: su téxel se identifica por (cara, nivel, i, j, u, v) y la dirección se DERIVA de ahí.
```

## `assets/shaders/lib/ground_view.glsl`:55

```
/// ⚠️ EN LOS TRIANGULOS DE LA MALLA, NO EN EL TEXEL FINO (17-10). Aquí se devolvía la bilineal del mapa
/// en cada téxel, pero el nodo se dibuja con ZANCADA: un vértice cada 2^z téxeles y triángulos planos
/// entre ellos. Donde el relieve se curva, la hierba quedaba sobre baches que no se dibujan —medido en
/// `v5 F3` por zancada: 0,075 m con 1, 0,126 con 2, 0,386 con 4— y SOBRESALÍA del terreno. Ahora se
/// leen las cuatro esquinas de la celda de zancada y se interpola en el MISMO triángulo que el index
/// buffer (`(a,b,c)` / `(c,b,d)`, diagonal de (u+s, v) a (u, v+s)). Lo que no se replica (la rampa
/// de mapas y el morph del vértice) son centímetros: ver la nota de `terrain_node.vert`.
```

## `assets/shaders/lib/inland_water.glsl`:22

```
/// ── LOS LAGOS DEL MUNDO, HORNEADOS CON EL PLANETA (2026-09-01) ─────────────────────────────────
///
/// Cota de la lámina por téxel equirect, misma retícula que `uHeightTex`. Sale de `bakeWaterMap`,
/// que rellena las cuencas del planeta ENTERO hasta su punto de derrame una sola vez.
///
/// ⚠️ ESTO ES LO QUE ARREGLA LAS TRES LIMITACIONES DEL PARCHE, y la cabecera de arriba las cuenta
/// como si fueran inevitables: *"el parche de la sim es local (420 m alrededor del jugador): fuera
/// de él no hay agua interior"*. Ya no. Fuera del parche manda este campo, que existe en todo el
/// planeta, no depende del observador —así que dos clientes ven los mismos lagos— y no tiene un
/// BORDE por el que el agua se fugue, que era lo que hacía aparecer un lago al caminar.
///
/// El parche NO desaparece: sigue siendo quien manda donde está, porque es el que lleva lo DINÁMICO
/// (lluvia, caudal, una presa que revienta). Este campo es el suelo sobre el que se apoya.
/// R = cota de la lámina (el fetch que iba en G se fue con las olas escritas, 14-11).
```

## `assets/shaders/lib/inland_water.glsl`:62

```
/// ── LA VENTANA FINA DE LAGOS (2026-09-01) ──────────────────────────────────────────────────────
```

## `assets/shaders/lib/inland_water.glsl`:69

```
/// ⚠️ ESTA AQUI Y NO SOLO EN LA FISICA POR UNA RAZON QUE ESTE MOTOR YA HA PAGADO TRES VECES: si la
/// fisica nadara en un lago que el render no dibuja, seria otra respuesta mas a "¿aqui hay agua?".
/// `TerrestrialPlanet::lakeWindowLevelAt` es el gemelo EXACTO de lo de abajo.
```

## `assets/shaders/lib/level_surface.glsl`:32

```
/// Solo vecinas MOJADAS (27-11): la cota del dibujo de una seca sin agua al lado es `lecho − 2·celda` ("no pone nada", `P_FORM`), y con
/// ella la pendiente en la costa salía de cientos de metros (líneas oscuras). Una seca cuenta como la propia columna (pendiente de un lado).
```

## `assets/shaders/lib/level_surface.glsl`:47

```
/// BILINEAL SOLO ENTRE COLUMNAS MOJADAS (27-11): pesos × máscara, normalizados. Con la bilineal de siempre, junto a una columna seca (la
/// costa de un nivel grueso, el borde de un hijo junto a tierra) la cota tiraba hacia `lecho − 2·celda` — la superficie se hundía bajo el
/// terreno (en una llanura de marea con celdas de 245 m no se veía agua) y el borde de cada nivel quedaba con un escalón. `w` = suma de pesos
/// mojados (0 = las cuatro secas: el valor no vale).
```

## `assets/shaders/lib/level_surface.glsl`:71

```
// LA NORMAL CONTINUA (27-11): el gradiente de la bilineal es constante a lo largo de cada eje dentro de una columna y SALTA en cada
// borde de columna — la luz se rompía en baldosas del tamaño de la columna (los "picos facetados" de la rompiente con niveles
// integrados de 1-4 m). Gradiente por diferencias centradas en los centros de columna, bilineal entre ellos (C0, como la cota).
```

## `assets/shaders/lib/level_surface.glsl`:123

```
// EL BORDE SUAVE: en los últimos `uEdge.x` metros del rectángulo, la superficie se funde a la cota `uEdge.y` y su normal
// a la vertical (quien dibuja algo que acaba junto a otra cosa no deja un escalón recto: la franja de líquido 3D). Con la
// rejilla del borde (`uEdgeField`), a la altura de lo de FUERA en cada punto: con una cota fija quedaba un escalón del tamaño
// de la ola de fuera, y una tira por la que se veía el fondo (19-11).
```

## `assets/shaders/lib/level_surface.glsl`:130

```
// Un hijo (`uEdge.w` > 0): igual a su padre hasta UNA celda suya del borde — donde empieza el agujero del padre
// (`LiquidLevels::view`) —; si no, en esa costura el hijo aún llevaba parte de lo suyo y quedaba un escalón (27-11).
```

## `assets/shaders/lib/level_surface.glsl`:136

```
// + LAS OLAS SUB-CELDA COMO DESPLAZAMIENTO (21-11), en TODOS los niveles (3D también) y después del borde suave: las que la malla de
// este nivel puede dibujar (λ ≥ 2-4 celdas: el "footprint" del apagado = su celda); las más cortas siguen solo en la normal (el
// material, una sola vez). La cota que se nada (`LiquidSea::publishOwner`) suma lo MISMO con la misma celda: antes los niveles 3D de
// junto al ojo no las dibujaban y el nadador, meciéndose con ellas, quedaba bajo la malla plana (la vemos desde abajo).
// Un HIJO (`uEdge.w` = celda del padre) tiene la lista de su padre: en su banda, las del padre con la celda del padre (lo que el padre
// dibuja ahí: sin escalón en la costura) → dentro, solo las suyas (λ < `uEdge.z`) con su celda. (27-11)
```

## `assets/shaders/lib/ocean_params.glsl`:6

```
* Los trenes de olas, su fase, su ancla y su mar de fondo se fueron con el Gerstner (14-11): las olas son de la
* física (el líquido `LiquidSea` y el mar abierto, `lib/open_sea.glsl`).
```

## `assets/shaders/lib/sea_waves.glsl`:1

```
// lib/sea_waves.glsl — LAS OLAS DEL ESTADO DEL MAR QUE UN LÍQUIDO PONE COMO FÍSICA (21-11): una lista de olas lineales (aguas hondas:
```

## `assets/shaders/lib/sea_waves.glsl`:31

```
// LA HORA DE LAS OLAS (22-11): la del ESTADO de quien las usa, no la del frame. `uSwA.y` es la hora del mar cuando su tiempo simulado
// era 0; quien incluye esto define `SEA_WAVES_TIME` sumándole su tiempo simulado (`apic_fluid.comp`: `uState.x`, paso a paso en la GPU).
// Antes era la hora del FRAME para todos los pasos de ese frame: los pasos van a ráfagas y un nivel va hasta un paso de raíz por detrás
// (0,13 s → ~10° de fase con una ola de 4,5 s, la que medía `LiquidLevelsSeaWaves`), y sin límite si va lento por presupuesto.
```

## `assets/shaders/lib/terrain_detail.glsl`:157

```
// `terrain_node_water.vert` evaluaba `harukaTerrainDetail` TRES veces por vertice (la cota para la
// ley de distancia a 4 texeles, y el fondo a dos cortes que se mezclan por la rampa): hasta 21 ruidos
// fp64, a 1/64 de velocidad en GeForce. El banco lo midio (20-09): el agua en la costa es 98 %
// VERTICE (5,28 de 5,39 ms a 256²), y en el juego `v5.agua` 10-16 ms, el mayor pase del frame.
//
// Los ruidos NO dependen del corte: solo los pesos. Asi que se evaluan una vez (con la guarda del
// corte MAS FINO que se vaya a pedir) y cada corte suma sus terminos. ⚠️ Cada linea de la suma va
// escrita EXACTAMENTE como en `harukaTerrainDetail` —`(ruido − 0,5) · amp · peso`, en ese orden,
// con el mismo `if`— para que el resultado sea bit a bit el mismo que la evaluacion directa y la
// paridad con la CPU (§5) siga en pie. Solo cambia que el ruido viene de una variable.
```

## `assets/shaders/lib/terrain_material.glsl`:103

```
* ⚠️ ANTES ESTO ERA UN CONCURSO ENTRE TODOS y su resultado una MEDIA. Con siete materiales sueltos
* el color salía (0.30, 0.38, 0.41) — un velo gris-verde sobre el planeta entero, con los azules del
* mar promediados hasta en el desierto — y la textura se la llevaba el primero declarado en caso de
* empate, así que reordenar la escena cambiaba el planeta.
*
* Ahora hay dos concursos cortos y separados por `role` (ver `TerrainStrata.h`): uno entre lechos y
* otro entre coberturas. Nada se promedia entre grupos; se MEZCLAN por el espesor del manto, que
* sale de la física del sitio (pendiente, humedad, cuenca) y no de una regla de arte.
```

## `assets/shaders/lib/terrain_material.glsl`:224

```
// ⚠️ ESTO ERA EL "PROMEDIO DE TODO" QUE SE VEÍA COMO UNA LÁMINA GRIS-VERDE SOBRE EL PLANETA.
//
// Las bandas por defecto son el RANGO COMPLETO (`humedad 0..1`, `temp ±1000`, `pendiente
// 0..1`, `altura ±1000 km`), así que un material que no declara ninguna pesa 1 en CADA PÍXEL
// del planeta. En la escena real había SIETE así — water, sand, land, forest, ice,
// deep_ocean, shelf —, pensados para pintarse a mano con el mapa de zonas pero compitiendo
// en todas partes. El color resultante era su media: (0.30, 0.38, 0.41), gris-verde-azulado,
// con los tres azules y el blanco del hielo metidos en cada píxel. Y la TEXTURA se la
// llevaba `sand` por ser la primera con textura en el desempate, así que salía arena hasta
// en el desierto y en la montaña.
//
// La zona ya sumaba un bonus DENTRO de lo pintado, pero no restaba fuera: media regla. Con
// ésta, declarar una zona significa lo que uno espera al pintar un mapa — "este material va
// AQUÍ" — y deja de significar además "y de fondo en todo el planeta".
//
// Un material sin zona sigue decidiéndose por sus bandas, que es el otro camino y no se toca.
```

## `assets/shaders/lib/terrain_shade.glsl`:76

```
// ⚠️ LUMINANCIA MEDIA AUTORIZADA A 0.5: `tools/gen_terrain_textures.py` normaliza cada PNG a esa
// media exacta con estos MISMOS pesos, así que `tex / kTexMean` tiene media 1.0 y multiplicar por
// él es neutro en promedio. Antes el número era 0.45, medido a ojo sobre unos ficheros concretos.
```

## `assets/shaders/planet/simple.vert`:18

```
// Este vertex se empareja con `biome.frag` en el pipeline de bioma SIN teselar (`s_biomePipeline`,
// ver Planet.cpp). `biome.frag` declara `vSurfKind` en la location 5 y aquí no existía: el programa
// NO ENLAZABA ("vSurfKind not declared as input from previous stage") y esa ruta se quedaba sin
// pipeline. Vale 1.0 porque dibuja la MALLA BASE — lo mismo que pone `terrain.tese`, que es esa misma
// superficie ya teselada. El clipmap y el anillo cercano ponen 0.0.
```

## `assets/shaders/post_present.frag`:24

```
// UBO (binding 3) — antes eran uniforms sueltos (glUniform1i/2f/1f). Los glUniform* NO existen en
// Vulkan → los parámetros van por UBO (ruta PSO/RHI). Los flags son FLOAT (no int/bool): el
// empaquetado de int/bool en std140 es una fuente clásica de bugs entre GL y Vulkan.
// std140 redondea el bloque a múltiplo de 16 → 5 floats = 32 B (ver PresentParams en C++).
```

## `assets/shaders/sky.frag`:6

```
* Andoni (17-10): "la atmosfera los colores estan harcodeados no por atmosfera". Aqui habia una paleta
* de cuatro colores, un naranja de atardecer fijo, un halo `pow(·, 8)` y un limbo aparte para verlo
* desde fuera. Ahora es UNA integral por pixel: el azul, el horizonte blanco, el halo del Sol (Mie),
* el atardecer, la sombra de la Tierra y la capa azul vista desde orbita salen de ella, desde el suelo
* o desde el espacio, sin mezcla por altitud. La luz llega ya expuesta (`lib/sky_light.glsl`).
```

## `assets/shaders/sky.vert`:15

```
// UBO compartido con sky.frag (binding 5) — antes eran uniforms sueltos (glUniformMatrix4fv/
// glUniform3fv/1f). Los glUniform* NO existen en Vulkan → van por UBO (ruta PSO/RHI). El bloque
// debe declararse IDÉNTICO en ambas etapas. Truco std140: un vec3 (align 16, size 12) deja 4 B
// libres → el float que le sigue entra en el mismo slot de 16 B (por eso van emparejados).
```

## `assets/shaders/terrain_node.frag`:47

```
// ⚠️ ESTE BLOQUE ES GEMELO EXACTO DE `terrain_node.vert` Y DE `DrawUBO`. Un campo de mas o de
// menos aqui no da error de compilacion: desplaza TODO lo que viene detras y el shader lee
// basura de otro campo. `uCenterLo` se anadio el 2026-08-25 y hay que llevarlo en los tres.
```

## `assets/shaders/terrain_node.vert`:121

```
// ── LEER UN SLOT QUE NO ES EL MIO: EL SUB-RECTANGULO ────────────────────────────────────────────
//
// ⚠️ ESTO ES EL ARREGLO DE ARQUITECTURA DEL 2026-08-26. Antes, si la hoja pedida no estaba residente,
// el pool devolvia un ANCESTRO y se dibujaba la huella del ancestro — que cubre 4^k hojas. Dos hojas
// que faltaban rompian el 101,66 % de lo visible frente al 0,12 % que ocupan ellas (medido en
// `terrain_node_fallback_footprint`): **820 veces su propia area**. Y no habia salida decidiendo
// "dibujar o no": quitar el ancestro deja agujero, dejarlo tapa media pantalla; las dos se probaron
// en el juego y las dos se vieron mal.
//
// Ahora la hoja se dibuja SIEMPRE en su propia huella, y si los datos vienen de `k` niveles mas
// arriba lee solo el trozo que le corresponde: en coordenadas normalizadas del ancestro ocupa el
// cuadrado `[sub/2^k, (sub+1)/2^k]`, con `sub = indice mod 2^k`. En texeles del ancestro, el texel
// `t` de la hoja cae en `(cells*sub + t) / 2^k` — que es fraccionario, de ahi la bilineal.
//
// Con `k = 0` (el caso normal) se lee el texel exacto, sin tocar nada: misma ruta de antes.
```

## `assets/shaders/terrain_node.vert`:394

```
// ⚠️ LA LEY DE ZANCADA MIDE AL TERRENO, NO A LA ESFERA LISA. La CPU decide la zancada con
// la cota del nodo (`nodeStrideWant`, `nodeElevM`); esto media `dir·R` y con el terreno a
// +286 m creia estar a 339 m del ojo estando a 59, y leia el mapa del abuelo bajo los
// pies (lo cazo `v5 F3`: los tres strides daban la misma cifra). A 1 000 m de cota, todo
// el campo cercano se dibujaba con el corte de 1 km mas lejos. La cota sale del mapa del
// ABUELO (o del mas fino residente): es funcion de la posicion —las dos caras de una
// arista leen el mismo texel bilineal—, asi que la ley sigue dando lo mismo a ambos lados.
// ⚠️ EN EL VERTICE COLAPSADO (u0, v0), NO EN (u, v): la posicion del vertice cosido es la
// del grueso, y la cota tiene que ser la de ESE punto o el mismo punto se evalua con dos
// cotas —dos `f`, dos alturas— a cada lado de una frontera de nivel. Regla 1 del 25-08
// ("funcion solo de (nivel, posicion)"); la rompi con (u, v) y volvieron los pinchos.
```

## `assets/shaders/terrain_node.vert`:432

```
// ⚠️ IT COMES IN OVER [2D, 4D], NOT AT 2D (11-10). At 2D the near law is at 2 and this
// one at log2(vertexPx/8) + 2: equal with `vertexPx` 8, but with 24 (23-09) the read
// map dropped 1.6 levels in one pixel at 300 m — a ring where the relief loses detail
// (measured in `v5: los circulos de zancada`: 1.66, and 0.16 with 8). Gemelo de
// `nodeStrideMapF`.
```

## `assets/shaders/terrain_node.vert`:483

```
// ⚠️ AQUI SE PROBO APAGAR EL MORPH JUNTO A UN VECINO MAS FINO, Y SE REVIRTIO CON MEDIDA.
//
// La idea era buena y el numero tambien: el vecino fino morfea hacia MI altura cruda mientras
// yo morfeo hacia la de mi padre, asi que apagarme aqui deberia cerrar el escalon. Y lo cierra:
// entre NIVELES pasa de 2,747 m a 0,692 m. Pero abre 2,517 m entre nodos del MISMO nivel,
// donde antes habia 0,000 m — o sea cambia un pincho por otro, igual que hizo el
// estrechamiento de rampas antes que el.
//
// LA REGLA QUE LO EXPLICA, y que conviene no volver a romper: para que dos vecinos coincidan,
// el morph tiene que ser funcion SOLO de (nivel, posicion del vertice). En cuanto depende de
// la configuracion de vecinos del nodo, dos nodos del mismo nivel con vecindarios distintos
// evaluan distinto el MISMO punto compartido. Por eso funciono el morph por vertice y por eso
// fallan todos los parches por arista.
//
// Medido con `terrain_node_edge_audit_all`. La unica salida que respeta la regla es que el
// fino apunte a lo que el grueso DIBUJA —`mix(padre, abuelo, m(L-1))`—, y para eso hace falta
// el mapa del abuelo en el hueco: +65 KB por nodo, +130 MB de pool.
```

## `assets/shaders/terrain_node.vert`:501

```
// ⚠️ AQUI VIVIA EL MORPH POR ARISTA, Y SE BORRO POR MEDIDA (2026-08-25).
//
// Era una rampa que entraba `kMorphCells` desde cada arista con vecino mas grueso, mas un
// "estrechamiento" contra las aristas que no morfeaban. Dos capas de parche. Medido sobre 2 910
// parejas adyacentes de un frame real, en LOS DOS ejes, con `terrain_node_edge_audit_all`:
//
//                            MISMO nivel   DISTINTO nivel
//     rampas estrechadas       0,000 m        2,747 m
//     rampas SIN estrechar     0,470 m        2,747 m
//     SIN morph por arista     0,000 m        2,747 m   <- lo que queda ahora
//
// **La columna que importa es identica en los tres.** No cerraba nada: el caso de mismo nivel lo
// cierra el morph POR VERTICE, y el de distinto nivel no lo tocaba. Lo unico que aportaba era la
// grieta de esquina que el estrechamiento venia a tapar — un problema que se causaba a si mismo.
//
// ⚠️ Lo que SI hace falta y sigue: el COSIDO (`uEdgeCoarser`, arriba), que coloca los vertices
// sobrantes sobre la recta del vecino grueso. Eso mide 0,5533 m sin el y 0,000 m con el, y tiene
// contraprueba. Cosido y morph son cosas distintas; venian confundidas porque los dos leian
// `edge`.
```

## `assets/shaders/terrain_node.vert`:523

```
// ⚠️ ESTE ERA EL FALLO QUE PRODUCIA LOS PINCHOS, y sobrevivio a cuatro intentos de arreglarlo por
// otro sitio. Aqui ponia `mix(propia, padre, morph)`: el nodo fino, al llegar a una frontera de
// nivel, apuntaba a la altura CRUDA de su padre. Pero el vecino que dibuja al otro lado ESTA en
// el nivel del padre y se esta morfeando a su vez hacia el ABUELO. Los dos lados apuntaban a
// superficies distintas sobre el MISMO punto.
//
// Medido: 2,747 m de escalon entre niveles, y el 100 % de las grietas de pantalla caian en
// fronteras de nivel (0 en cruces de cara, 0 dentro de un nivel).
//
// La correccion es recursiva y cierra por construccion: el destino es `mix(padre, abuelo,
// m(L-1))`, que es EXACTAMENTE lo que el vecino de nivel L-1 evalua en ese punto. Con `morph = 1`
// las dos caras dan el mismo valor; con `morph = 0` sale la altura propia, como antes.
//
// Y respeta la regla que las otras tres soluciones rompian: sigue siendo funcion SOLO de
// (nivel, posicion del vertice). No mira a los vecinos, asi que no puede desacordar con ellos.
// ⚠️ POR QUE NO SE FUERZA `morph = 1` EN LA ARISTA. Probado y medido (2026-08-25), 5º intento.
//
// UN NODO DIBUJADO EN SU NIVEL SIEMPRE TIENE morph < 1, y es estructural: para estar dibujado,
// su padre tiene que ser demasiado grueso (`e_padre > errPx`), y como `e_padre = 2·e`, eso obliga
// a `e > errPx/2`, que es exactamente la condicion de `morph < 1`. Medido: 0,7744 en la peor
// pareja. O sea que morfear hacia el padre tiene un SUELO de `(1-m)·(padre-propia)` y no puede
// cerrar la costura por si solo. No es un ajuste pendiente: es el techo del esquema.
//
// Forzarlo a 1 en la fila de la arista (sin rampa, para no repetir el fallo del morph por arista)
// se probo: entre NIVELES baja de 0,785 a 0,073 m, y abre 0,470 m entre nodos del MISMO nivel
// —en las esquinas, donde un vecino de mi nivel no comparte mi vecino grueso—. En GPU no cambia
// nada: 0-1 px de grieta con y sin el. Cambia un pincho por otro sin comprar nada medible.
//
// Es el QUINTO parche de esta familia que hace lo mismo. La regla que los explica todos: el morph
// tiene que ser funcion SOLO de (nivel, posicion del vertice); en cuanto mira a los vecinos, dos
// nodos del mismo nivel con vecindarios distintos evaluan distinto el punto que comparten.
```

## `assets/shaders/terrain_node.vert`:566

```
// ⚠️ AQUI SE INTERPOLABA SOBRE LA RECTA DEL VECINO GRUESO, Y ERA CORRECTO EN EL MUNDO Y ROTO EN
// PANTALLA. El vertice quedaba EXACTAMENTE sobre esa recta —los tests de CPU lo miden en
// 0,000000 m, y el careo GPU↔GPU da 0 bits— pero topologicamente seguia siendo un vertice que el
// otro lado NO tiene: una T-junction. El rasterizador cuantiza posiciones a una rejilla
// sub-pixel, asi que dos aristas que coinciden matematicamente pueden separarse una fraccion de
// pixel. Eso son pinholes, y es lo unico que ningun modelo de world-space puede ver.
//
// Se descartaron antes, con medida: el dato del generador (0 bits entre vecinos), la formula del
// cosido (gemela exacta), la precision float (4 micras), el morph (vale 0 en el nivel 17), la
// histeresis del stride y la zancada que se envia (0 desajustes en 224 parejas).
//
// La solucion no es mover el vertice: es no tener T-junction. Colapsandolo sobre el vertice del
// grueso (`t = 0`), los triangulos que lo usaban quedan DEGENERADOS —area cero, ni un fragmento—
// y la silueta de la arista pasa a ser exactamente la del vecino, con su mismo numero de
// vertices. Cuesta unos pocos triangulos degenerados por arista cosida y ni un buffer nuevo.
//
// (`u1`,`v1`,`st` siguen calculandose: los usa la NORMAL, y quitarlos cambiaria el sombreado.)
```

## `assets/shaders/terrain_node.vert`:725

```
// ⚠️ EL DENOMINADOR ES LA SEPARACION REAL, NO "2 texeles". Con el paso al stride ya no son dos, y
// en los BORDES tampoco lo eran antes: `um`/`up_` se recortan al rango, asi que junto al borde la
// separacion es 1 texel y se estaba dividiendo por 2 igualmente. Eso inclinaba la normal el doble
// de lo debido en la primera fila de cada nodo — otra fuente de pico, esta ya arreglada de paso.
```

## `assets/shaders/terrain_node_water.frag`:46

```
// Only a triangle that is ALL sheet skips the depth rule. One with a dry vertex (the band's end)
// keeps it: that vertex lies on its own ground, maybe metres below the lake, and with `vSheet <
// 0.5` half of such a triangle was drawn as a sloping wall from the lake down to it (12-10).
```

## `assets/shaders/terrain_node_water.frag`:50

```
// (27-11) Solo el MAR: los lagos (agua quieta horneada) son de este pase también dentro de la zona del líquido — el líquido lleva el
// mar y el agua que deja la lluvia, no los lagos.
```

## `assets/shaders/terrain_node_water.frag`:97

```
// ¿El ojo bajo el agua? `uWaterDraw.y`: 1 sí, 0 no (lo sabe la CPU), −1 no se sabe:
// la regla de antes, por fragmento.
```

## `assets/shaders/terrain_node_water.vert`:8

```
* ── QUE SUSTITUYE, Y POR QUE ────────────────────────────────────────────────────────────────────
*
* El mar cercano no tenia geometria propia: reusaba `m_ringGridVB`, la rejilla CUADRADA que dejo el
* clipmap del terreno al borrarse, con sus `ClipParams` por anillo y anclada bajo la camara. De ahi
* colgaban todos sus defectos de sitio:
*
*   · CUADRADA con desvanecido RADIAL: la ola vivia en un disco inscrito y las esquinas (x1,41 mas
*     lejos) se dibujaban planas. Geometria pagada y tirada.
*   · ANCLADA A LA CAMARA: no movia la ola —el campo es funcion de la posicion del mundo— pero si el
*     muestreo, y obligaba a mantener el marco, los anillos y sus UBOs solo para el agua.
*   · UNA LEY DE LOD PROPIA (`4 m por segmento`, desvanecida a ojo entre 1200 y 9000 m) que no se
*     hablaba con la del terreno y que, medida, dibujaba ola a plena amplitud sobre quads de 1 024 m.
*
* Aqui el agua usa EL MISMO nodo que el terreno: mismas instancias, mismo grid de vertices, mismo
* direccionamiento entero por (cara, nivel, i, j) y el mismo LOD por error en pantalla. El agua deja
* de tener sitio propio: esta donde esta el terreno, que es lo unico que tiene sentido.
```

## `assets/shaders/terrain_node_water.vert`:33

```
* ⚠️ T-JUNCTIONS: SÍ se cose (14-11). Se daba por hecho que la grieta era la sagita de la ola sobre un vano,
* milímetros; con el mar abierto de verdad (Hs ~1 m) se veía el fondo por ella. La cota sigue siendo función
* solo del punto, así que basta con pegar los vértices que el vecino grueso no tiene (ver `I.edge` en main).
```

## `assets/shaders/terrain_node_water.vert`:252

```
// ⚠️ AQUÍ FALTABAN. El terreno hunde el cuenco (`terrain_node.vert`) y la física también
// (`TerrainSampler::heightAt` suma `surfaceDeltaM`), pero el agua medía su profundidad contra el
// suelo SIN el hoyo: un cráter en el fondo del mar se dibujaba con el agua de antes, y uno en la
// playa que bajaba de la cota del mar se quedaba seco a la vista mientras el cuerpo nadaba en él.
// Mismo punto que el terreno (el suelo, en double y con `uCenter` partido): en float, a radio
// terrestre, el error es de medio metro, del tamaño del propio hoyo.
```

## `assets/shaders/terrain_node_water.vert`:287

```
// ⚠️ AQUI ESTABAN LOS CUBOS. `harukaWaterLevelAt` devuelve `max(nivelDelMar, agua interior)`, asi
// que un vertice SIN agua interior no devuelve "no hay agua": devuelve **la cota 0**. El
// fragmento lo descarta (`vDepth <= 0`) y por eso parecia inofensivo — pero el VERTICE ya se
// habia colocado ahi. Un charco a 1 025 m rodeado de vertices secos generaba triangulos que
// caian de 1 025 m a 0 m: una CORTINA vertical de agua colgando del charco hasta el nivel del
// mar. Lo que se ve de esa cortina es la parte con `vDepth > 0` mas lo que el terreno no tapa:
// una caja con la cara de arriba rizada por Gerstner y paredes verticales. Reportado como
// "aparecen cubos con relieve en la cara superior" y como "estela hacia abajo" — la estela es la
// cortina cayendo por la ladera.
//
// El arreglo no toca el criterio: `vDepth` sigue siendo `nivel - suelo` y sigue descartando. Lo
// que se corrige es la GEOMETRIA — en seco el vertice se apoya en el suelo en vez de desplomarse
// al nivel del mar, asi que el borde del agua es una cuña que muere en la orilla y no una pared.
//
// ⚠️ EL MAR NO CAMBIA: alli `level` es 0 y `groundH` es negativo, o sea `max` = 0, el mismo
// vertice de siempre. Por eso el oceano nunca enseño cubos y el agua interior si.
// ⚠️ AND ON THE SHORE OF A LAKE, THE SHEET STAYS AT THE LAKE'S LEVEL (11-10). The lake window
// carries the level a little past the shore (`lakeWindowGpuRG`); a dry vertex there is drawn AT
// that level — under the ground — and the fragment does not discard it, so the DEPTH TEST against
// the terrain cuts the shoreline per pixel. Before, the shore was where the interpolated depth
// crossed zero, against a neighbour with the sea's level (0 m): straight-edged lakes drawn by the
// 62 m texels and the water mesh (Andoni's capture). Only lakes from the window: the sea and the
// global bake keep their rule, and far from any lake this is the same `max(level, groundH)`.
```

## `assets/shaders/water_surface.frag`:24

```
// EL MAR ABIERTO por píxel (27-11): lo que la celda de este nivel no resuelve, del MISMO campo que pinta el mar de fuera (`lib/open_sea.glsl`,
// celda = la del nivel): así el agua se ve igual a los dos lados del borde del líquido. Sin él atado, `uSeaAnchor.w` = 0.
```

## `assets/shaders/water_surface.frag`:43

```
// Depuración (`HARUKA_LIQUID_DEBUG=1`), DESPUÉS de los agujeros (21-11: antes iba antes y pintaba lo que en el juego no se ve — la
// superficie del padre bajo cada hijo —, un "techo" que no existía): la superficie en magenta opaco, con su normal como luz,
// para ver DÓNDE está y qué forma tiene sin el agua de siempre por medio.
// (27-11) LA COTA (`uMisc.y` = 2, para los tests de lo dibujado): rojo = la altura LOCAL del fragmento respecto a `uMisc.w`, ±2 m en 0..1
// (0 = 2 m o más por debajo: hundido), verde = 1 (aquí hay agua dibujada). Lo que se mide es lo que sale de `iso_mesh.vert`, no el dato.
```

## `assets/shaders/water_surface.frag`:73

```
// LA CARA TRASERA ES AGUA VISTA DESDE DENTRO (21-11): la malla del líquido tiene la normal hacia FUERA del agua, así que ver su envés es
// mirar la superficie desde abajo — la rama de `harukaOceanShade` para eso (ventana de Snell, reflexión total, el agua de por medio), con
// la normal SIN invertir (la de la interfaz, hacia el aire). Antes se invertía y se sombreaba como desde arriba: con el ojo a ras de agua
// (el nadador, a 12 cm) la cresta que pasaba por encima se veía como una pared opaca.
// ¿DESDE DENTRO? Con el ojo FUERA del agua (`uMisc.w` = 1, lo sabe la CPU: la cota en la cámara), una cara trasera no es agua vista
// desde abajo: es la espalda de una ola en el BORDE de una malla (donde acaba un nivel y empieza el agujero de su padre no hay nada
// delante que la tape) — pintada "desde dentro" salía una franja azul oscura en cada costura (27-11). Con el ojo bajo el agua (2),
// todo desde dentro; sin saberlo (0, p. ej. los tests), por la cara.
```
