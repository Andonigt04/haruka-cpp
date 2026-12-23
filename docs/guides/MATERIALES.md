# Materiales: una tabla, un campo de suelo, y todo lo demás los lee

> Diseño propuesto el 22-12-2026. **No implementado todavía.** Sustituye a las listas sueltas de "qué es el suelo" que
> hay hoy repartidas por el motor y el juego.

## El problema

Hoy hay al menos siete sitios que dicen de qué está hecho el suelo, y ninguno habla con los demás:

| Dónde | Qué dice | Problema |
|---|---|---|
| `World/Terrain/TerrainMaterial.h` | aspecto (textura, matiz, grano) y DÓNDE va cada material por clima, altura y pendiente | bien hecho (es dato), pero solo habla del aspecto |
| `World/Terrain/TerrainStrata.h` | espesor del manto suelto sobre el lecho (reposo 34°) | constantes de arena escritas a mano |
| `World/GroundLayer.h` | nieve, arena, barro, ceniza: hundimiento, velocidad, vida de la huella | `enum` en C++; nadie lo usa |
| `World/Water/WaterMaterial.h` | espuma del agua | `constexpr`; otro líquido no puede tener la suya |
| `World/Planet/Biomes.h` | "nieve" como bioma fijo por clima | la nieve no puede caer ni fundirse |
| `Survival/assets/data/terrain/digging.json` | densidad y energía para cavar tierra/arena/piedra | otra lista distinta |
| `Survival/scripts/Data/Quality.cpp` | densidades de los objetos | otra más, en C++ |

Y el estado que cambia (nieve que cuaja, suelo mojado) es **un único número para todo el mundo** (`SkyPass::snowAccum`,
`groundWetness`), integrado cerca de la cámara: no puede haber nieve aquí y no allí.

Consecuencia: cada cosa nueva (lava, grava, una mancha de hierba) acaba siendo un caso especial más.

## La idea en tres piezas

1. **Una tabla de materiales** con propiedades físicas y **transiciones** entre ellos. Es DATO del juego; el motor solo
   conoce el esquema, nunca los nombres (igual que `TerrainMaterial`).
2. **Un campo de lo que hay SOBRE el suelo**: en cada sitio, qué material suelto hay encima y con qué grosor. Lo
   escriben procesos (nevada, viento, volcán, lluvia) y lo leen todos.
3. **Todo lo demás son lectores**: el render del terreno, la vegetación, las huellas, la física, cavar, el sonido y los
   objetos preguntan a la tabla y al campo. Nadie guarda su propia lista.

Lo que hace que sea dinámico no es la química, son las **propiedades + transiciones**: la nieve es "granular, se
funde a 0 °C y pasa a agua"; la lava es "líquido a más de ~1000 °C, al enfriarse pasa a basalto". El motor no sabe qué es
la nieve: aplica reglas a filas de una tabla.

### ¿Y la tabla periódica?

No hace falta para esto. Del "H₂O" el motor no puede deducir cómo se ve ni cómo se pisa la nieve sin simular química.
Lo que sirve es el nivel de **material** (nieve, arena, basalto…). Si más adelante el juego quiere composición
(alquimia, la cámara de reacción elemental de los vehículos), puede ser un campo opcional `composición` de cada
material, que el motor ignora.

## 1. La tabla

Un archivo del juego, `assets/data/materials.json`. Un material:

```jsonc
"snow": {
  "phase": "granular",            // solid | granular | liquid | gas
  "densityKgM3": 300,             // nieve recién caída 100-300; compacta 400-500
  "grainM": 0.001,                // tamaño de grano: rozamiento, sonido, huella
  "cohesion": 0.3,                // 0 suelto (arena seca) .. 1 roca
  "reposeDeg": 40,                // ángulo de reposo: en más pendiente resbala (lo usa el manto y la avalancha)
  "friction": 0.15,
  "sinkM": 0.14,                  // hundimiento a espesor pleno (sustituye a GroundLayer::sinkDepthFor)
  "markLifeS": 180,               // cuánto dura una huella (GroundLayer::lifetimeFor)
  "dig": { "impactJm3": 3e5, "tools": { "shovel": 2000 } },   // sustituye a digging.json
  "item": "snowball",             // qué se lleva al cavarlo (opcional)
  "fertility": 0.0,               // cuánto deja crecer plantas encima
  "absorbs": 0.1,                 // agua que absorbe (lluvia → barro)
  "look": { "albedo": "snow_albedo.png", "normal": "snow_normal.png", "tint": [0.95, 0.96, 1.0], "roughness": 0.6 },
  "sound": "snow",
  "transitions": [
    { "when": "tempC > 0",   "becomes": "water", "perHour": 0.02 },     // m de espesor que funde por hora y °C
    { "when": "wet > 0.6",   "becomes": "slush" }
  ]
}
```

- **Los líquidos son filas como las demás** (`phase: "liquid"`): agua, lava, aceite. Lo que hoy es `WaterMaterial`
  (espuma, rociada) pasa a sus propiedades, como pide la regla de que la espuma sea de cualquier líquido.
- **`TerrainMaterial` no desaparece**: sigue diciendo DÓNDE va cada cosa por clima, altura y pendiente, pero cada
  entrada apunta a un material de la tabla (`"material": "sand"`) en vez de llevar su aspecto suelto.
- **Validación** al cargar (como `SceneValidator`): transiciones que apuntan a materiales que existen, sin ciclos
  instantáneos, unidades en rango.

## 2. El campo de suelo

En cada punto del planeta hay tres cosas, de abajo arriba:

1. **El lecho** (roca, estratos): ya existe (`TerrainStrata`, `TerrainMaterial.depth*`). Fijo.
2. **El manto horneado** (tierra, arena): ya existe; su espesor lo da `coverThickness`. Fijo.
3. **La capa viva**, NUEVA: lo que ha caído o se ha formado encima. **Esto es el campo.**

Por celda de la capa viva: una **pila dinámica** de capas (material + espesor), de abajo arriba, sin número fijo:
nieve sobre ceniza sobre barro, o nada. Más humedad, temperatura y lo que está ardiendo. Las capas finas del mismo
material se funden en una; una capa por debajo de un espesor mínimo desaparece; si la pila crece demasiado, las dos de
más abajo se compactan en una (ese límite es de memoria, no de diseño). Las celdas sin pila no ocupan nada.

- **Solo se guardan diferencias.** Una celda vacía es "nada encima": el mundo recién generado no ocupa nada. Ocupa lo
  que ha nevado, lo que ha soltado un volcán, lo que se ha mojado. Por eso cabe en memoria aunque el planeta sea enorme.
- **La resolución la decide el presupuesto de ms y los píxeles**, como el resto del motor: celdas finas donde se mira y
  donde pasa algo, gruesas o ninguna donde no. Sin anillos por distancia.
- **CPU y GPU leen lo mismo**: el patrón de gemelos del motor (`TerrainStrata.h` ↔ `terrain_strata.glsl`), con las
  mismas cifras, para que lo que se ve sea lo que se pisa y lo que se cava.
- **Red:** ver "Reproducible en el dgs" más abajo.

### Quién escribe

| Proceso | Escribe |
|---|---|
| Tiempo (`WeatherSystem`) | nieve donde nieva y hace frío; humedad donde llueve; la nieve se funde con la temperatura (transición) |
| Viento | arena, nieve, hojas y ceniza sueltas que se mueven a sotavento según su grano y densidad (ver Reacciones) |
| Volcán / líquidos | lava que se enfría → basalto (transición del líquido al tocar suelo frío) |
| Cavar / construir | quita o pone material (ya conserva la masa: `digging-by-capacity`) |
| Fuego | se propaga por lo que arde; deja ceniza y quita fertilidad (ver Reacciones) |
| Lo construido (`TerrainPad.surface`) | el material que hay ENCIMA del polígono de una plataforma: la losa de una vía (`Roads.cpp`, por su material), el cimiento de un edificio (`stone`, lo exporta el editor), una plaza (`surface` en la zona del plano). Viaja en el mismo buffer de plataformas que allana el suelo (palabra 15); lo leen `TerrainPads::surfaceAt` y su gemelo `harukaTerrainSurface`. El talud no cuenta: allanar no es pavimentar |

### Quién lee

| Lector | Qué lee |
|---|---|
| Render del terreno | la capa viva sobre el manto, mezclada por espesor (la nieve tapa la hierba poco a poco, no de golpe) |
| Vegetación | `fertility`, humedad, temperatura y espesor de la capa → **densidad continua**, no sí/no. La cubierta en GPU (`ground_seed.comp`) multiplica su regla por la `fertility` del material de la plataforma que haya encima (`harukaMaterialFertility`, tabla en la palabra [9] del buffer del campo): en la losa nada, en la grava poca. Test: `GroundCover` (RHI, apartado 6) y `terrain_pads_surface` |
| Huellas (`GroundField`) | `sinkM`, `markLifeS` del material de arriba |
| Personaje / vehículos | hundimiento, rozamiento, velocidad |
| Cavar | capa viva → manto → lecho → vóxeles, cada una con su `dig` |
| Sonido | `sound` del material de arriba |
| Objetos | `densityKgM3` e `item` (sustituye a las listas de `Quality.cpp`) |

### Cómo lo pinta el terreno (hecho 22-12)

- `GroundField::packGpu` empaqueta las celdas materializadas en una **tabla hash** (sondeo lineal, carga ≤ 1/2, como
  mucho 32 sondeos) más el aspecto de cada material de la tabla (`look.tint`, `reposeDeg`). Va al **SSBO 9** del pase
  de terreno; el formato está en `GroundField.h`.
- `assets/shaders/lib/ground_cover.glsl` (`harukaGroundCover`) es el gemelo de `coverAt`, y `GroundField::coverFromPacked`
  es ese mismo shader en C++: el test `ground_field_gpu_twin` fija que dan lo mismo que el campo.
- **Una celda que nadie ha materializado** da la estimación de partida con el clima del punto (el que ya trae el vértice
  del terreno): lo que tendrá al crearse. Las montañas lejanas tienen su manto sin simular nada.
- `terrain_node.frag` mezcla el color del material de arriba por espesor (`fullCoverM`), no lo deja en pendientes más
  empinadas que su ángulo de reposo y oscurece lo mojado. **Nada en el shader es de la nieve**: ceniza, hojas o arena se
  pintan igual en cuanto algo las ponga encima.
- La app materializa las celdas que ocupan ≥ 24 px en pantalla (`m_groundCellPx`), de cerca hacia fuera, dentro del
  presupuesto de 0,5 ms del campo; solo reempaqueta cuando `GroundField::version()` cambia, y el renderizador sube el
  buffer cada frame (Vulkan).

## Reacciones

Las transiciones de un material solo (fundirse, enfriarse) no bastan: el fuego tiene que **propagarse** y el viento tiene
que **mover** cosas. Por eso la tabla lleva también reacciones, que se evalúan por celda y entre vecinas:

- **Combustión**: un material con `burns` (hierba seca, hojas, madera, aceite) tiene temperatura de ignición, energía y
  velocidad de quemado, y en qué se convierte (`ash`). Una celda ardiendo calienta a sus vecinas; si pasan su ignición,
  arden. El viento inclina el calor hacia sotavento, la humedad lo frena, el agua y la nieve lo apagan (lo enfrían y
  se convierten en vapor/agua). Nada de "fuego" como sistema aparte: es temperatura + materiales que arden.
- **Transporte por viento**: lo suelto (`phase: granular`, o `blows` para hojas) sale de una celda hacia sotavento si
  el viento supera un umbral que depende del grano, la densidad y la humedad (arena mojada no vuela); cae donde el viento
  baja o detrás de un obstáculo. La masa se conserva, como al cavar. Lo que cruza es un CAUDAL (`blowKgPerMPerSPerMs`: kg por metro
  de frente y segundo): el espesor que pierde la celda sale de repartirlo en su ancho (305 m). Escrito como espesor por hora, el
  viento vaciaba la nieve de las cumbres en minutos.
- **Deslizamiento**: una pila más empinada que su `reposeDeg` cede material a la vecina más baja: avalancha de nieve,
  duna que avanza, escombro que rueda. Misma regla para todos.
- **Contacto**: dos materiales que se tocan pueden reaccionar (`lava` + `water` → `basalt` + vapor; `water` + `ash` →
  barro). Son filas de datos `{a, b, condición} → {productos}`.

El motor solo conoce estas cuatro formas de regla; qué arde, qué vuela y qué reacciona con qué es del juego.

### Cómo está hecho (22-12)

- **Paso conjunto en dos fases.** Todo el campo da cada paso a la vez: primero cada celda calcula lo que da a sus
  vecinas leyendo SOLO el estado del principio del paso (`exchange`), luego se aplica (`apply`). Las sumas son enteras.
  El presupuesto corta entre celdas y sigue desde un cursor: el resultado no depende de cuánto se haga por frame.
- **Vecinas**: las 4 de la misma cara del cubo. Entre caras no hay intercambio todavía (6 costuras de una celda).
- **Fuego**: a las vecinas solo llega la LLAMA (`flameC100`, el calor de lo que ardió el último paso), nunca el calor
  acumulado: con el acumulado, dos celdas quemadas se lo pasaban sin perderlo y seguían a 700-1500 °C sin combustible.
  El enfriado es implícito (`calor / (1 + coolPerHour·horas)`), así que vale con cualquier paso o `timeScale`.
- **Temperatura del suelo = aire + calor**: con ella corren las transiciones, así que el fuego funde la nieve.
- **Contacto**: solo vertical (la capa de arriba con la de debajo). Entre celdas vecinas, pendiente.
- **Eventos** (`addHeat`, `deposit`): se aplican al empezar el paso, ordenados por (celda, tipo, material, cantidad).
  Dos depósitos en la misma celda y el mismo paso se apilan por id de material, no por orden de llegada.
- **Coma flotante**: las operaciones básicas son bit a bit iguales en MSVC y gcc con `-ffp-contract=off` / `/fp:precise`
  (ya globales); lo trascendente (la tangente del ángulo de reposo) se redondea a 1e-4 antes de entrar en una regla.
- Tests: `tests/World/TestGroundReactions.cpp`.

## Reproducible en el dgs

La simulación del campo **la ejecuta el módulo de reglas del juego** (`haruka_rules.so`) en el nodo que posee la zona, con
el MISMO código que corre offline en el cliente (`haruka_simbase`, sin GL; aritmética entera, paso fijo; mismo bit en
gcc y MSVC: `ground_reactions_replicated`).

### Cómo quedó hecho (22-12): la zona manda, el cliente aplica

El diseño de arriba (cada cliente simula en lockstep y se comparan hashes) se cambió por uno más simple y más barato:

- **La zona simula; el cliente conectado NO.** `Network/ZoneGround` (en el módulo) crea las celdas alrededor de cada
  jugador que la zona avanza (`interestM`, 1500 m), las avanza con el reloj del mundo (el mismo cielo: `WeatherSystem`
  con la semilla y la escala de tiempo del mundo; el mismo suelo: el bake de la zona) y manda a cada jugador las celdas
  que **cambiaron a la vista** (capas, humedad, calor, llama) en datagramas de ≤ 1000 B (`PKT_FIELD_STATE`).
- **Repaso cada 10 pasos** (`refreshSteps`): todo lo de su alrededor otra vez, con el estado exacto. Un datagrama
  perdido se arregla solo, sin pedir nada. Un paso son 60 s de reloj del mundo: el ancho de banda es casi nada (2
  datagramas, ~1 KB, cada 10 min de juego en el test).
- **UDP desordena:** `GroundField::merge` nunca vuelve atrás (la celda que ya va por un paso posterior se queda).
  Por eso, al conectarse, el cliente vacía su campo (`clearCells`): lo simulado offline no taparía lo de la zona.
- **El cliente conectado** no crea celdas ni da pasos: pinta lo recibido y, donde no hay nada, la estimación de partida
  (lo mismo que tendría la celda al crearse). Offline, todo sigue como antes (el cliente manda).
- **Eventos de jugador** (`Network/FieldEvent.h`): `ACTION_INTERACT` + payload (calor °C o material + metros). El
  VALIDADOR lo juzga sin estado (`ZoneGround::sane`: nada de gas, tope 1500 °C y 2 m); aceptado, la zona se lo pasa a su
  módulo (`ZoneField::fieldAction`), que comprueba lo que solo ella sabe (que quien lo pide es un jugador suyo y está
  a ≤ 100 m) y lo encola al paso siguiente. Desde el juego: `Application::groundEvent`; consola `suelo fuego [°C]`,
  `suelo echar <material> [m]`.
- **ABI:** símbolo OPCIONAL `dgs_game_field_v1` (`include/dgs/zone_field.h`: `stepField`, `fieldFor`, `fieldAction`),
  como `dgs_game_perception_v1`; el `GameModule` no se mueve y un host viejo funciona sin campo.
- **Traspaso de región:** el blob de `serializeRegion` es v2 = piezas + celdas del campo (se sigue aceptando v1); el
  nodo que recibe las incorpora tal cual y las que van por detrás se ponen al día allí; otra tabla de materiales se
  rechaza entera.
- **Despliegue:** `HARUKA_RULES_MATERIALS=<materials.json>` (el MISMO fichero que el cliente: la huella de la tabla va en
  cada datagrama y el cliente rechaza lo que no coincide). Sin él la zona no simula campo.

- **Reconexión:** el nodo avisa al módulo cuando un jugador aparece desde otro punto (`ZoneField::playerJoined`) y le
  vuelve a mandar todo; sin eso, a ×1, esperaría al repaso (10 min) con el campo vacío.

Tests: `zone_ground_shares` (cliente = zona, solo cambios, repaso, desorden, quien llega tarde), `zone_ground_events`,
`zone_ground_handoff`, `zone_ground_module` (el `.so` de verdad cargado con dlopen).

## 3. La vegetación, sobre el campo

La vegetación **no es un material**, pero vive de ellos. Cada tipo de planta (hierba, flor, matorral, grava suelta,
líquen…) declara qué necesita: fertilidad, humedad, temperatura, pendiente, cuánta capa aguanta encima (la hierba
desaparece bajo 20 cm de nieve).

- De eso sale una **densidad continua** (0..1) en cada punto. Una mancha de hierba "aquí sí, allí no" es esa densidad
  subiendo y bajando suave por el ruido del campo y la humedad, no una celda que dice sí y la de al lado no.
- **Sin objetos cortados:** cada instancia tiene su umbral propio dentro de la densidad. Donde la densidad baja, las
  instancias se hacen más pequeñas y escasas hasta desaparecer, en vez de cortarse en el borde de una celda.
- **Más tipos y modelos = más filas de datos**, no sistemas nuevos. La grava, la hierba y el líquen pasan por el mismo
  camino.
- Se dibuja con los props (mismas mallas, `prop_inst`), con detalle por píxeles y presupuesto de ms, y apoyada en el
  suelo que se dibuja, en doble precisión (en `float` la dirección cubo↔esfera tiene ~1 m de error a radio terrestre:
  lo aprendió `MassGround`).

### Hecho hasta ahora (22-12)

- **La densidad y el peso** (`World/Props/InstanceDensity.h`, gemelo `lib/instance_density.glsl`, genérico: lo usa
  cualquier cosa que siembre instancias):
  `densidad = clamp(regla de la capa × mancha × density) × enterrado(buryM, espesor de arriba)` y
  `peso = clamp((densidad − umbral) / 0,15)`, con el umbral de cada instancia un hash entero (igual en CPU y GPU).
  El peso multiplica la escala: con densidad d se ve d / 0,85 de las instancias y nada se corta.
- **`buryM` en la capa** (`PropLayer`, en el JSON de `propLayers`): el espesor del material de arriba con el que deja de
  verse. 0 = no le afecta (un árbol). Empieza a perderse a una cuarta parte de ese espesor. Sirve para nieve, arena,
  ceniza o lava por igual: lee el campo, no la nieve.
- Tests `instance_density_*`: la parte que se ve es la que toca (desvío 0,002); al bajar la densidad cada instancia
  se encoge con saltos de paso / 0,15 como mucho; recorriendo 2 km de mundo la densidad no tiene cortes (con el paso a
  la cuarta parte, el salto baja a la cuarta parte); 4 h de nevada del campo de verdad quitan la hierba (buryM 0,2) y
  dejan el árbol; el JSON lee y escribe `buryM`.

- **La cubierta, sembrada en la GPU** (`World/Props/GroundCover.{h,cpp}` + `ground_seed.comp`, de `PropSystem`): las
  capas que `isMassLayer` aparta del scatter de CPU (sin collider ni sitio reclamado: hierba, flores, grava…) se siembran
  cada frame sobre el SUELO DIBUJADO, un dispatch por tipo (capa × prototipo), un plan por frame (píxeles + un
  controlador de ms para toda la cubierta, `foliageBudgetScale`), y se dibujan con `prop_inst` y la malla del prototipo
  (nivel 1). Nada por elemento en CPU; la memoria es la del buffer de salida.
  - **La regla** (gemelo de CPU `coverLayerRule`): bandas de la capa × **bioma suave** × mancha
    (`lib/world_noise.glsl`, gemelo de `clumpFactor`). Lo de encima sale del campo de suelo (`lib/ground_cover.glsl`; el
    `GroundView` lleva el empaquetado y la cubierta lo sube cada frame, como el terreno).
  - **Bioma suave** (`Planet::softBiomeWeight`, gemelo `lib/biome_soft.glsl`): el árbol de `classifyBiome` con cada
    corte convertido en una transición estrecha (1 °C, 0,02 de humedad, 0,03 rad…). El `when` de la capa se vuelve
    máscara de biomas (`PropLayer::biomeMask`). Sin esto, la hierba de Survival (`when: biome == pradera || …`) se
    cortaría en una línea en cada frontera de bioma. `zones`, `densityMap` y un `when` que mire `layer`/`zone` no se
    leen en la GPU (lo avisa el log).
  - Survival: la capa `grass` de `scenes/main.scene` lleva `buryM: 0.2`.
  - Apagado: `HARUKA_COVER=0`. Mandos: `HARUKA_COVER_DENSITY` (candidatos/m², 30), `HARUKA_COVER_BUDGET_MS`,
    `HARUKA_COVER_DETAIL` (0..1000, fija el detalle). GPU: scopes `ground.cover` + `scene.ground.cover`.
- Tests: `ground_cover_*`, `biome_soft_*` (CPU) y `haruka_tests_rhi gl|vk GroundCover`: en la cota dibujada al
  centímetro, fija al mundo, con densidad 0,5 se ve 0,581 (toca 0,588) y las del borde encogidas, 0,5 m de nieve del
  campo quitan la capa con `buryM` 0,2 y no tocan la de 0, y con bioma + mancha la GPU no pone nada donde la regla de
  CPU da 0 (14/14 en GL y en Vulkan).

- **El viento** (`World/Props/WindSway.h`, gemelo `lib/wind_sway.glsl`): las plantas se doblan EN EL MUNDO hacia donde
  sopla, con rachas que viajan con el viento; antes cada una se mecía en su espacio local (hacia lados al azar por su
  giro) y con la fase atada a la cámara. Vale para todos los props. Tests `wind_sway_*` y `WindSwayParity` (GL y VK).
- **Lo que pisa el suelo** (`World/Props/PlantBend.h`, gemelo `lib/plant_bend.glsl`): UNA física para hierba, arbusto,
  árbol o cactus. Todo cuerpo de la física que toca el suelo (personaje, criatura, rueda, piedra; sin lista de
  "pisadores") estampa su PESO (masa × la gravedad de ese punto) en `Renderer::GroundField` (`rg` = dirección · kN,
  olvido exponencial τ = 5 s; `Application::updatePushField`, antes de la cubierta). Todo prop lo lee en su raíz
  (`prop_inst.vert`, binding 21) y se dobla como una viga en voladizo con SU altura, SU radio de tallo/tronco y SU
  módulo (`PropTreeParams::youngPa`): b = 4FH²/(3πEr⁴). Una persona tumba la hierba (83°), apenas mueve un arbusto
  (0,04°) y no mueve un árbol; un camión de 10 t dobla el arbusto 7°. Roca: rígida. Que la hierba tarde ~20 s en
  levantarse y lo rígido vuelva enseguida sale solo del olvido exponencial. `HARUKA_PUSH=0` lo apaga. Tests
  `plant_bend_*` (CPU) y `PlantBendParity` (GL y VK: flexión GPU = CPU, el peso cae donde se pisó y no en el espejo, e^-1
  tras τ). Arreglado de paso: el "hacia fuera" de la pisada pesaba igual en el centro y restaba fuerza bajo el pie.
  Sin hacer: la sombra de los props no se dobla (tampoco con el viento), y las normales no giran con la flexión.

**Falta:** las zonas destruidas, y verlo en el juego.

## Orden de trabajo (actualizado con reacciones y dgs)

Cada paso deja el juego funcionando y lleva sus tests.

1. ✅ **La tabla**, en `haruka_simbase`: esquema, cargador y validador; `materials.json` en Survival con lo que hoy está en
   `digging.json`, `Quality.cpp`, `GroundLayer` y `WaterMaterial`. Tests: se carga, se valida, rechaza lo roto.
2. ✅ **Lectores de CPU**: cavar, densidades de objetos y pisadas leen la tabla; se borran las listas viejas. Tests: mismo
   resultado que antes con los mismos datos.
3. ✅ (22-12) **El campo de suelo** (CPU + GPU gemelos) con la nieve del tiempo como primer escritor; el render del terreno la
   pinta; `GroundLayer` se sustituye. Tests: nieva → hay nieve donde hace frío y no donde no; se funde al calentar;
   lo que se ve es lo que se pisa.
4. ✅ (22-12) **Reacciones**: transiciones, combustión que se propaga, viento que mueve lo suelto, deslizamiento y contacto. Tests
   con tiempos, espesores y masa conservada; y el mismo resultado bit a bit en dos ejecuciones y en Windows.
5. ✅ (22-12) **En el dgs**: la zona simula y reparte, el cliente aplica; eventos de jugador; traspaso de región. Ver
   "Cómo quedó hecho". Probado con nodos de verdad: en local (`zone_ground_live`, con `HARUKA_DGS_BUILD`) y en el
   clúster del mini PC (`zone_ground_cluster`: login, campo de 98 celdas, fuego aceptado y recibido; también al
   reconectar).
6. (22-12: densidad, `buryM`, bioma suave y la cubierta en GPU hechos; falta verla en el juego) **La vegetación nueva** sobre el campo, con las capas de hierba que hoy esperan (`isMassLayer`). Tests: densidad
   continua, nada flota ni se entierra, sin cortes en bordes de celda.

## Decisiones tomadas (22-12)

- La pila de capas es dinámica, sin número fijo.
- Entran reacciones: el fuego se propaga, el viento mueve arena, hojas, etc.
- Todo tiene que ser reproducible en el dgs, ejecutado por la librería del juego.
- Composición química: no hace falta para esto; si el juego la quiere, campo opcional que el motor ignora.
