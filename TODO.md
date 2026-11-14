# TODO — bugs, verificaciones e ideas

**Qué hay aquí**: solo lo **abierto**, es decir lo que está roto, lo que nadie ha visto en pantalla y lo
que falta decidir, una o dos líneas por punto. Las medidas, las hipótesis descartadas y los comandos
están en [docs/HISTORIAL.md](docs/HISTORIAL.md), en la parte **"Archivo del TODO hasta el
2026-11-04"**. Busca allí el nombre de sección que va entre corchetes, por ejemplo [→ HOS EN EL JUEGO].
Lo que se cierre se mueve a HISTORIAL y desaparece de aquí.

**Antes de medir o citar un número**
- `haruka-cpp/build` es **Debug**: la suite allí no termina en 260 s. `Survival/build` es **RelWithDebInfo**
  y la suite CPU tarda ~95 s. Mira `CMAKE_BUILD_TYPE` antes de dar un tiempo.
- Usa `HARUKA_NO_VSYNC=1`. Con FIFO todo se clava en 16,67 ms y se mide la presentación.
- `build.sh` no construye los tests. Constrúyelos con `cmake --build build --target haruka_tests haruka_tests_rhi -j16`.
- Último recuento real, del 2026-08-26 y **sin rehacer desde entonces**:
  - `haruka_tests`: 26 083 OK
  - RHI: 308 OK en los dos backends
  - `survival_tests` del idioma: 53 OK
- Las tiradas largas (bakes, arranques del mar) se lanzan desde una **copia congelada** del binario más sus `.so`.
- Una tirada larga en marcha invalida cualquier medida de tiempo.

---

## 1. Agua: un solo fluido (en curso)

Las reglas de Andoni:
- Un solo líquido, con un render y una colisión.
- Las olas **salen de la física**: no hay olas escritas a mano ni capas.
- Se ve igual de cerca que desde la órbita.
- Se reparte por física, no por distancia.

Todo esto está sin commit.

**Cómo encenderla en el juego**: `HARUKA_WATER_COLUMNS=1 HARUKA_WATER_GPU=1 HARUKA_WATER_HOS=1`. Sin esas
variables corre el agua vieja de Gerstner.
- El estado arrancado del mar está en `bakes/hos_sea.bin`. Hay **dos copias**: `haruka-cpp/bakes` y
  `Survival/build/bin/bakes`. También se puede pasar con `HARUKA_HOS_STATE`.

| pieza | qué es | [→ archivo] |
|---|---|---|
| `WaterColumns` + `PlanetWater` | Columnas no hidrostáticas en todo el planeta: marea, costa, ríos y rotura en la playa. Paso en la GPU, ~0,8 ms/frame. | [→ Nivel de COLUMNAS], punto 5 y 6 |
| `HosOcean` + `GpuHosOcean` | Mar hondo HOS M=3 en la GPU. Viento de Plant 1982 y rotura en agua honda. | [→ HOS EN EL JUEGO] H1-H5 |
| `OpenSea` | **Un solo mar vivo con memoria**: viento real junto a la cámara, el trozo se dobla al crecer, validez k·Hs ≤ 2 y repetición del pasado al llegar. | [→ UN MAR VIVO CON MEMORIA] |
| `FineSea` + `SeaLadder` | "Lupas" del mismo fluido encima del grueso. Llegan hasta unos 10 cm. | punto 6, F1-F4 |
| `ApicFluid` | APIC 3D cerca, para barriles. En el juego está apagado (`Liquid=0`). | [→ Abierto en el solver] |

**Ahora (2026-11-04)**
- [ ] **Arranque del mar con la ley de Plant: TERMINADO** (04-11, 21:40). Resultado en `build/bakes/hos_sea_n256plant.{log,bin}`.
  - En g·t/U 20 000: Hs 0,832 m frente a 1,148 observado (**−28 %**) y λp 29 m frente a 38,5 (−24 %). Aun así
    supera al de Jeffreys que se sirve hoy (−64 %).
  - **Lo pierde al doblar el trozo, y solo entonces**:
    - Antes de doblar va con lo observado: +8 % en 3 750 y −0,8 % en 12 250.
    - Tras doblar a 326 m y a 652 m, Hs **baja** (0,355 → 0,308 y 0,803 → 0,69) y luego crece a la mitad de ritmo.
    - En cada doblado solo se va un 0,2-0,4 % de la energía, y la "cola" salta de 0,08 a 0,8.
  - **Causas medidas (05-11), dos y distintas** [→ Doblado del trozo: qué pierde el mar, en HISTORIAL]:
    - La **caída** es de `tailSink`: actúa por índice de malla y doblar duplica el índice de cada ola. Sin sumidero, Hs no cae.
    - El **crecimiento lento** es del corte del viento: tras doblar, el pico queda justo en `kWindPointsPerWave` = 8.
  - **Decidir**: ¿se instala ya (mejor que el actual) o se relanza con el arreglo? Candidato: corte de viento en
    4 puntos con el sumidero puesto, −5 % en g·t/U 4 750, pero solo probado 1 250 unidades y λp sale larga.
    Se puede seguir desde `build/bakes/hos_predouble_3500.bin` (~2,5 h de CPU).
**Decisiones de Andoni pendientes**
- [ ] **Horizonte del pasado que se repite** al llegar. Con 6 h, la carga dura 65 s de juego. Se ajusta con
  `HARUKA_SEA_REPLAY_H`, `_N` y `_SUBSTEPS`.
- [ ] **La racha del clima es global**: ±25 % que salta cada ~3 s en todo el planeta a la vez.
  - No es física: la turbulencia es local.
  - Ya llega a la física del mar (3,6 → 5,2 m/s en 5 s).
- [x] **14-11 MAR NUEVO INSTALADO por defecto** (Andoni: "instala el mar de manera definitiva"): columnas + paso en
  GPU + HOS encendidos sin variables (`=0` solo para comparar); bake de Plant (`hos_sea_n256plant`) servido en las
  dos copias (las de Jeffreys guardadas como `hos_sea_jeffreys_antes_plant.bin`). La repetición del pasado se acota a
  `OpenSea::kReplayWallS` = 60 s de carga (con calma no acababa nunca: 52 ms/frame); al día, frame 24 ms = agua vieja.
- [ ] **14-11 MAR DE FONDO ACOPLADO** (`World/Water/PlanetSwell` + `Physics/Fluid/SwellForcing`, tests `planet_swell`,
  `swell_forcing`): oleaje del planeta (5°, arranque de 4 días en 11 s de fondo), el trozo HOS se dobla hasta que
  caben 6 olas de pico, el mar que ya había llegado entra como estado y luego como tasas por ola (solo lo que falta en
  la banda; tasas de la GPU resubidas cada frame: el buffer Dynamic las perdía 2 de cada 3 frames). En la costa de
  31° N: Hs 0,4 m, T 6,8 s, ola de 73 m, rms junto a la cámara 0,16-0,23 m. FALTA: verlo de lejos (desde lo alto el
  mar lejano sale liso: medir el dibujo a distancia); el oleaje durante la repetición del pasado.
- [x] **14-11 BANCO DE ROMPIENTE** (`haruka_tests_rhi all ApicFluidRollo`, Andoni: ola artificial SOLO en el test): una
  solitaria analítica H/h 0,4 entra por el borde (el camino de columnas del juego) en una playa 1:15, a tres escalas de
  Froude (olas de 0,5 / 5 / 20 m). Teoría: índice de Grilli et al. 1997 para solitarias en pendiente (Hb/hb 2,35 con
  S0 0,16, VOLUTA); ⚠️ no McCowan 0,78 (fondo plano: con él el banco acusaba al líquido de romper tarde). Medido en GL y
  VK, igual a las tres escalas: primer vuelco a +4,7 % de la playa del punto teórico, tubo en la orilla; la ola pequeña
  no vuelca. Imágenes y películas en `build/crashlogs/{gl,vk}_rollo_*`. El líquido 3D sabe romper: lo que falta en el
  juego es que le llegue mar (el mar de fondo es de 0,4 m) y que `LiquidPatch` cueste ~5 ms.
- [ ] **Sale LISO en la costa de 31° N** (Andoni 14-11 "no hay ni olas ni oleaje"): viento 0,8-1,1 m/s ahí porque la
  franja de 30° es donde el zonal cruza cero y el clima no tiene remolinos (Tierra: ~4-5 m/s), y el MAR DE FONDO de
  `SpectralOcean` no está acoplado. Siguiente: acoplar el mar de fondo; variabilidad sinóptica en la franja de calmas.
- [ ] **El viento del clima es flojo**: media de 3,5 m/s, cuando sobre el mar de la Tierra es ~7 m/s.
  Se toca en `kFrontWindMS` y en el zonal de 5,5. Con el viento de hoy, el mar sale pequeño (rms ~1 cm).

**Física que falta**
- [ ] **Mar de fondo que viaja**: no se modela el oleaje que llega de temporales lejanos. Solo hay memoria local.
- [ ] **Espuma desde la física**: resaltos y roturas de columnas y de HOS. Hoy es 0.
- [ ] **H5: acople HOS ↔ columnas en la costa** (kh < 3).
- [ ] **Columnas: Jeffreys (U − c) con la c de cada celda**.
- [ ] **`advect` sigue con Perot** en las fronteras de nivel, sin la corrección de mínimos cuadrados.
- [ ] **Lo fino cerca (punto 9)**: la celda mínima es de 4 m. Los rizos y los tubos los pondrá `ApicFluid`
  acoplado en su borde. La capa capilar, por debajo de 10 cm, va para más adelante.
- [ ] **Rizo en el juego** [→ El parche 3D conectado al mar, en HISTORIAL]: el parche ya lee el mar por el borde y el tubo sale sin pala en el banco,
  y la franja (18 m × ~5 m, ~22 ms) corre estable en la costa, pero **0 rizos**: a 8 m de calado la cota apenas se mueve (±4 cm frente a rms 19 cm mar adentro).
  Las columnas ya gastan 4 ms y la ola llega a 1 m de fondo, pero con Hs ~0,2 m y celdas de 0,12 m la franja no puede resolver un tubo [→ La ola sí llega].
  **Decidir** qué hacer con la suma: sin lupas (`HARUKA_WATER_ONE_STATE=1`) el mar se ve como una plancha.
  Andoni eligió A (celdas finas). Medido el 12-11 en el test `ColumnsFineCoast` [→ Opción A medida en un test]:
  - 2 m cabe (1,2 ms/frame en 0,18 km²); 1 m no (4,6 ms solo eso).
  - A 1 m de fondo la ola llega con Hs ~0,3 m con cualquier celda y no rompe: falta mar que entre, no resolución.
  - `refreshGusts` es lo más caro de la CPU con celda fina.
  - **La ola la pierde la advección** (aguas arriba, de primer orden): sin ella llegan 0,65 m a 1 m de fondo; con ella, 0,28.
    En curso (13-11, sin commit): MUSCL + van Leer en CPU y GPU → 0,41 m (celda de 2 m), 0,53 m (1 m).
    **`columns_runup` caso 3 (rompe, sin frente hidrostático) se hace INESTABLE**: a t≈46 s el CFL baja a
    h≈6·10⁻⁶ s (velocidades ~10⁵ m/s) y no acaba. Los demás `columns_*` en verde (13-11, con un juego abierto:
    sin medir coste). Falta: arreglar eso, `columns_cost_awake`, paridad `ColumnsGpuStep`, HISTORIAL.
  La franja ya es dueña de su sitio (sin dos renders); falta el fondo falso, su borde lateral y comprobar cómo se ve.
- [ ] **`ApicFluid`**:
  - Amortiguación de 3,3 % por periodo; el objetivo es menos de 1 %.
  - Periodo un 5,4 % largo frente a Airy.
  - `ApicFluidChannel` en rojo.

**Columnas: lo que queda**
- [ ] **Remuestrear mezcla masas de agua**: un lago y un valle que caen en la misma celda gruesa. Es una
  decisión de diseño: guardar el estado fino de lo oculto, o una cota por masa de agua.
  - Unir con las hijas dormidas ya no pierde agua (punto 10).
  - Queda lo que nace grueso en el arranque.
- [ ] **Coste en el juego (punto 8)**:
  - 16 teselas base con km de agua sobre tierra desde el arranque: lagos de montaña en celdas gruesas.
  - 50-70 "corriente/olas" en los niveles 12-15 junto a la cámara, que crecen con el tiempo.
- [ ] **Memoria**: 204 KB por tesela dormida. De eso, 123 KB son geometría, 63 de ellos de tuberías precalculadas.
- [ ] **Probar en el juego**:
  - Cavar (`groundEditsSince` → `editBed`).
  - El lazo de LOD por ms. Su presupuesto de 1 ms es una propuesta.
  - El reparto del solve no hidrostático con la máquina libre.
  - El paso con olas.
  - Si quedan teselas que no se duermen.
- [ ] Opcional: manchas oscuras tenues en el techo del agua vista desde dentro, fuera de la ventana de Snell.

**Para cerrar el agua**
- [ ] **Quitar lo escrito (punto 7)**: Gerstner del render (`harukaGerstner`, `ocean_wave.glsl`, el rizo por
  píxel) y su gemelo en la colisión (`OceanWave.h` en `sampleWaterLevel`).
- [ ] **Una sola agua (punto 16)**:
  - Quitar el flag `HARUKA_WATER_COLUMNS`.
  - Borrar `ShallowWater`, `PBFSolver`, `HybridWater`, `FluidRenderer` con `fluid_*`, `inland_water.glsl` y
    la ventana de lagos.
  - `WaterFill` se queda solo como estado inicial.
- [ ] **Red (DGS)**:
  - Las columnas son deterministas en la CPU, bit a bit en serie y en paralelo.
  - El HOS de la GPU no sale igual en cada cliente.
  - Hay que repensar qué valida el servidor: si corre él el grueso, o si valida por la envolvente.
  - [→ MARCADO — el agua y el sistema distribuido]

---

## 2. Clima, nubes y luz

- [ ] **Viento del clima (14-11, sin commit)**: la circulación de fondo tenía dos errores (impar en la latitud →
  alisios del oeste en el sur; `sin(2,6·lat)` sin poniente hasta 69°): media 3,4 m/s. Ahora tres células como la
  Tierra + giro ciclónico de las borrascas (`kCycloneWindMS` 15): media 5,8 m/s, alisios −5,3, poniente +6,4,
  temporal 3 % (test `weather_wind_climate`). El mar del juego va por detrás del clima (1,5 m/s con el clima a 8):
  ver si esa relajación es física. Falta: los ROLLOS (MUSCL + LiquidPatch).
- [ ] **Mar de fondo (14-11, sin commit)**: `Physics/Fluid/SpectralWaves` (balance de un punto: Plant + DIA + saturación
  ST4, las mismas leyes del HOS) y `SpectralOcean` (malla lon-lat, c_g, círculos máximos, TVD van Leer, tierra absorbe).
  Tests `spectral_*`: mar formado = Pierson-Moskowitz (2,45 m a 10 m/s), crecimiento 0,8-1,4x CEM, DIA conserva,
  c_g exacta, círculo máximo exacto, dispersión de Snodgrass. FALTA: (1) el servicio en el juego (clima → viento por
  celda, máscara de océano, arranque de días pasados en segundo plano, coste: 3° ≈ 5 s por día de modelo con 15
  hilos), (2) ACOPLARLO al mar vivo (`OpenSea`/HOS en la GPU: meter la energía del mar de fondo en sus modos largos),
  (3) disipación del swell por el aire (ST4 la tiene; aquí no: decae solo por esparcirse).

**Clima**
- [ ] **Clima movido por el Sol (punto 12)**: hoy son 14 frentes con una regla fija.
  - La idea es que la insolación (hora, estación, latitud, mar y tierra) genere presión, viento y borrascas.
  - El ritmo físico ya está hecho (04-11): frentes a 12 m/s, borrascas de 3 a 7 días.
  - [→ Pendiente — nubes y luz]
- [ ] **En el juego**: comprobar que las nubes ya no cruzan el cielo en minutos. La consola acelera el clima
  con `clima <x>`.
- [ ] **Lluvia, suelo mojado y nieve**, sin ver:
  - Que llueva solo bajo nube y no bajo tejado.
  - Gota a tu resolución (`kMaxDrops`, `kBoxM`).
  - Charcos, salpicaduras y secado en unos 4 min.
  - Nieve que cuaja, huellas que se leen por su sombra, frenazo de 62 %.
  - Lo mismo con la arena.
  - [→ Juego — clima]
- [ ] **La lluvia debería ocupar el volumen entre la base de la nube y el suelo**, no caer desde una cota fija.

**Nubes** (volumétricas con sombreado suave anime; solo se han visto en capturas estáticas)
- [ ] **Jugando**:
  - Que el festón y las manchas no parpadeen.
  - Que las nubes no "naden" al girar.
  - Volar dentro, donde no hay niebla propia.
  - Verlas desde muy alto o desde la órbita.
  - Amanecer y atardecer.
  - Oclusión: una montaña delante tapa la nube.
- [ ] **Escalera del horizonte** (19-09, con capturas):
  - La silueta del terreno sale en rectángulos del ancho de un nodo.
  - La nube se recorta en rectas paralelas al horizonte.
  - Hay un "fantasma" de nube bajo cierta altura.
  - Ya hay mucho descartado con medida. [→ LA ESCALERA DEL HORIZONTE]
- [ ] **Coste**:
  - Las nubes pasan de ~2,9 a ~5,3 ms de GPU. Margen: reproyección temporal.
  - `sky.draw` cuesta ~6 ms y nadie lo ha tocado.
- [ ] **Las mallas de nube** (`ShellScatter`, `BlobSurface`, `prop_vol`, con `HARUKA_CLUMPS=1`): decidir si se
  borran. Si se guardan, su test GPU tiene 4 fallos.
- [ ] **El resto de bancos GPU de nubes**: solo se han pasado `CloudPassDraws`, `CloudPassCost` y el de ShellScatter.

**Luz**
- [ ] **La noche** no oscurece bien. El coste de la luz física está abierto.
- [ ] **Brillo blanco grande bajo el Sol en el horizonte**. Lo más probable es el reflejo del mar lejano.
- [ ] **La luz de los props es un escalón**, no una curva:
  - `prop_inst.frag` usa un suelo fijo de 0,80 (`litCol = base·(0.80 + 0.25·sun)`).
  - El terreno usa N·L continuo.
  - Es una decisión de estilo; hay que verlo. [→ la luz de los props es un ESCALON]
- [ ] **El hacha y los modelos claros** se ven color crema a pleno Sol. Hay que oscurecer su material.
- [ ] **"Toda la cara con la misma luz"**: no se reproduce, y hay 5 hipótesis refutadas. Para seguir hace falta
  el EID del draw en RenderDoc.

---

## 3. Render, rendimiento y RHI

- [ ] **Medir `ViewCull`**: rendimiento antes y después de la migración del 25-10, en máquina libre y contra el
  binario viejo. Cambió el coste en dos sitios:
  - La altura de los props ahora sale del FRAMEBUFFER, no de la ventana.
  - La escena dibuja hasta 1 px.
- [ ] **Oclusión Hi-Z** (lo que hay detrás de una montaña), consultada desde `ViewCull`. Hoy no existe.
- [ ] **Tiempos de GPU por pase en el panel**: el RHI ya tiene timestamps (`RHIGPUScope`), pero falta comprobar
  que el panel los enseña y que no esconde todo en `present.swap`.
- [ ] **Tope de zancada para los nodos lejanos**: quita triángulos donde no se notan. `VERTPX=8` los quita en todas partes.
- [ ] **Objetos de escena sin LOD.** El recorte ya lo da `ViewCull`.
- [ ] **SSAO es un hueco**: el ajuste llega al shader, pero no hay pase que lo genere. Implementarlo o quitar el ajuste.
- [ ] **Los render targets `bloom`/`ssao`/`hdr` tienen tamaño fijo** y no siguen el resize de la ventana.
- [ ] **RHI sin auditar**: fugas de handles y punteros que sobreviven al `Device`.
- [ ] **`copyBuffer` + `mappedData`** sin la fence da datos a medio llenar, y sin error. Debería exigirla la
  firma o hacerla por dentro.
- [ ] **Un render target offscreen deja el backend movido**: `testTerrainNodeShadeCost` tiene que ir el último del banco.
- [ ] **`readPixels`** solo lee del framebuffer por defecto.
- [ ] **Nadie fija la raíz de assets salvo el editor**: `Shader::setBaseDir`. El motor y Survival dependen del cwd.
- [ ] **Banco GL ↔ Vulkan** [→ el banco no comparaba los backends]:
  - Quedan 4 tests con `glm::perspective`, que es de GL.
  - Al horizonte, GL pinta terreno donde Vulkan pinta cielo. El sospechoso es la profundidad de GL.
  - No se ha hecho nunca una paridad píxel a píxel del juego.
- [ ] **Swapchain**: comprobar si sigue a 1280x720 con la ventana a 1920x1080.
- [ ] **`[defectos de driver]`** en `haruka_tests_rhi`.
- [ ] **Un test que vigile los `.spv`**: si un shader no compila a SPIR-V, el motor cae al GLSL del driver
  sin que se note.

- [ ] **Barcos operativos por piezas** (13-11, Andoni: lancha a motor + acorazado; primero analítico con
  la lista de piezas, luego 3D con cuerpos y juntas, luego acoplado al fluido 3D).
  - Hecho: `Physics/Machine/PistonEngine` (motor de pistones desde sus piezas; tests `machine_*` en verde).
  - Hecho: flotación por VOLUMEN con par (`RigidBody::hull`, `Physics/HullVolume` priority-flood; tests
    `hull_*`: calado −0,3 %, escora −0,5 %, balanceo −0,2 % vs teoría; un boquete la hunde). 0,4 ms/frame con
    7,5k segmentos (barcaza 10 m a 0,1 m): el tamaño de celda tendrá que ir por ms ([LOD por esfuerzo]).
  - Hecho: fricción ITTC-57 en el casco; hélice BEM (`Machine/Propeller`, K_T/K_Q/η en banda serie B);
    perfil genérico (`Physics/Foil`, timón/ala); barco entero en `boat_launch` (V8 → reductora → hélice →
    casco caja de 8 m: 14 nudos a 4730 rpm, vira con radio 1,5 esloras, frena sin gas).
  - Del casco falta: inundación con ESTADO (hoy instantánea y reversible), masa añadida, resistencia por olas,
    estela del casco (w=0), splash, par en el integrador a mano (DGS).
  - Hecho: `Machine/MarineDrive` (línea de eje como componente), `Machine/Vessel` (barco = JSON de piezas →
    cuerpo + motor + eje), masa y volumen desplazado POR PIEZA en `CompoundBox`, vía de agua en `HullStats`.
    La lancha: `Survival/tools/gen_lancha.py` → `assets/data/vessels/lancha.json` (393 piezas, 1,9 t, casco en
    V); test `survival_tests lancha`: 10 nudos a 4530 rpm, vira, se para, sin una chapa del fondo se hunde.
  - Hecho (13-11 noche): PIEL del casco (`RigidBody::hullPanels`: presión de impacto ½ρCp(v·n)² + ITTC en
    las caras reales de las piezas; los vóxeles solo flotan); sin amortiguamiento de fábrica de Jolt en
    cuerpos con casco (le quitaba 3,2 MN al acorazado); diésel 2T de DOBLE EFECTO + cremallera + soplante +
    limitador de vueltas (piezas); varios motores engranados por eje; varios ejes por barco.
    Lancha: 34 nudos a 4760 rpm (paso 1,35). ACORAZADO (`Survival/tools/gen_acorazado.py`, 2935 piezas,
    15 800 t, 8 diésel × 9 cil. DA en 2 ejes, 10 mamparos, 3 torres): `survival_tests acorazado` — flota a
    5,37 m (líneas: 5,30), 34 nudos con 77 MW, vira, un boquete inunda SOLO su compartimento.
  - Falta: RESISTENCIA POR OLAS (por eso el acorazado da 34 nudos, real ~28 con 40 MW) y planeo de verdad
    (hoy solo presión newtoniana); los 8 diésel cuestan 2,9 ms/frame (subpasos de 0,5°: abaratar); gas
    residual; potencia del soplante no se descuenta; meterlos en el juego; modelos 3D; juntas en Jolt.
  - 14-11: motor analítico 3× más barato (paso 1°, trig compartida, Woschni con logs; mismos resultados):
    acorazado 0,94 ms/frame sus 8 diésel, lancha 0,66 ms en total. EN EL JUEGO (sin probar todavía):
    `Survival/scripts/Vehicles/VesselRuntime` + consola `barco lancha|acorazado`, `arranque`, `marcha 1`,
    `gas 1`, `timon 20`, `barco` (estado), `barco off`, `barco seguir` (cámara de persecución).
    AUTOTEST EN EL JUEGO: `Survival/tools/autotest_barcos.py [lancha|acorazado|todo] [--agua-nueva]` (guion
    AUTORUN + comprobaciones + 4 capturas `shot <ruta>` + frame con HARUKA_FRAMELOG). 14-11 en verde: lancha
    35 nudos, acorazado 23 nudos a los 70 s (calado 5,38 m), frame igual con y sin barco (~18 ms).
    Arreglado por el autotest: el agua del juego cuesta ~18 µs/consulta (la lancha hacía 13 000/frame = 234 ms)
    → rejilla de ~128 muestras bajo el casco; regulador de velocidad (pieza `governor`) en los diésel (en punto
    muerto se embalaban). `--agua-nueva` también en verde (lancha 33 nudos, acorazado 23; mar pequeño con el
    viento de juego ~4 m/s). El arranque se desacopla al pasar del ralentí (el acorazado subía a 1100 rpm).
  - 14-11 ESTÉTICA Y COTAS: piezas redondas como cilindros (`shape` por pieza, `Survival/tools/part_shapes.py`;
    `Data::shapeVisual`, compartido con los prefabricados; eje por la sección redonda); forro y espejo como
    CHAPAS con sus 4 esquinas cosidas en una malla lisa por pintura (`Construction/PanelMesh`, pliegue 40°);
    pintura como dato (`color` por pieza: obra viva roja/gris/teca; lancha blanca/antiincrustante/gris).
    Acorazado con líneas más finas: Cb 0,72 → 0,53, calado 5,3 → 7,06 m, 28 nudos (real de su clase);
    superestructura escalonada; mamparos ya no asoman por la cubierta. Lancha: espejo de chapa → 1850 kg y
    40 nudos a 5165 rpm (antes 34: la popa de franjas de 3 cm pesaba y frenaba). Test `survival_tests shape_visual`.
  - Falta de estética: BAÑERA de la lancha (hoy cubierta plana de banda a banda con asientos encima; hundirla
    choca con el V8 a media eslora → llevar el motor a popa cambia asiento y eje: decidir); la caja de física de
    una chapa que se estrecha es la del ancho MEDIO (sobresale la chapa dibujada hasta 0,22 m en la lancha y
    0,56 m en el acorazado: el solape lo cierra, pero el voxelizado ve otra forma); torres/casetas siguen cajas.
  - 14-11 MANEJO EN PRIMERA PERSONA, GENÉRICO (Andoni: "los vehículos son grupo de objetos generalizados"):
    `Survival/scripts/Vehicles/ControlStation` (puesto = puerto `interact` "station" de cualquier pieza; E a
    2,5 m o consola `puesto [0]`; cámara en el marco del cuerpo; canales sin significado W/S, A/D, R/Q,
    Espacio; línea de estado del vehículo). Puertos en las piezas del barco con el parser de siempre
    (`Ports::parsePortJson`, sacado de `loadPortSetJson`). El barco entra en el registro de `VehicleRuntime`
    (`registerBodyVehicle`, ajeno: sus cuerpos son de `VesselRuntime`) y solo LEE los canales (palanca,
    rueda con marca al centro, marcha, arranque). Tests `survival_tests vessel_stations`; autotest
    `autotest_barcos.py lancha_puesto|acorazado_puesto` en verde (40 kn y 21 kn gobernando con teclas).
  - Falta del manejo: caminar por la cubierta en marcha (el registro ya lo ofrece por envolvente; sin probar
    con el barco: ¿choca el jugador con el casco compuesto?); el ocupante no se ve (sin cuerpo); el puesto de
    la lancha deja la rueda fuera de cuadro (38° por debajo del ojo); escora +8° en recta a 40 kn (¿par de la
    hélice? medir). Luego: estela y olas propias (casco ↔ fluido).
  - `survival_tests creature_world` "nace quieta" en rojo (11,7 m/s > 10): NO es de esto (igual con el radio
    de Jolt de fábrica; criaturas sin casco ni masa por pieza) — ¿de los cambios sin commit de Creatures/?
  - Cambio de comportamiento a vigilar: el radio de esquina de las cajas de Jolt se recorta al medio grosor
    (antes 5 cm fijos, mal definido en tablas finas como las del barco de madera).

---

## 4. Terreno, colisión y props

- [ ] **La colisión no coincide con el render en un vértice**: radio 78,4 m, −0,042 m, anillo 2. La causa
  está sin identificar; la media ya es 0,4 mm. [→ la colisión no coincide con el render]
  - Efecto colateral: la cápsula toca 7 triángulos estando quieta y se dispara el "subir escalera" de Jolt.
  - Se puede probar con `HARUKA_CHAR_STEPUP` / `_STEPDOWN`.
- [ ] **La caída por ancestro llega a 14 niveles** mientras entra terreno. Es el transitorio del streaming y
  dura un frame, pero se ve. [→ la caída por ancestro]
- [ ] **Escalón de 0,785 m entre niveles**: es el techo del morph.
- [ ] **Esquinas del terreno vistas desde la órbita** (bug 12 del juego). No es el recorte de nodos.
- [ ] **Props**:
  - No casan con el suelo dibujado: `sampleHeight` no aplica el geomorph del render.
  - No tienen geomorph.
- [ ] **¿Se desliza el personaje o los edificios?** Hay que separarlo del origin-shift.
- [ ] **Cintas de mar**: si el recorte del shader no basta, la raíz es la generación. Tocarla con el test delante.
- [ ] **Escalones en las costuras de la colisión lejana**: de 0,5 m a 0,5 km hasta 114 m a 131 km. Lo acordado
  y sin hacer es la **costura bloqueada**. [→ Sin decidir (2026-08-18)]
- [ ] **Colisión del parche frío de frontera**: ~43 ms, asíncrono. Solo si molesta.
- [ ] **Talado por partes**:
  - No hay rebrote.
  - El árbol desaparece en vez de caer.
  - La copa cuelga del tronco.
  - La roca y la casa usan una sola caja. [→ Props: colisión y talado por partes]
- [ ] **SimplePlanet** (el planeta viejo; mirar si sigue vivo antes de tocarlo):
  - Submarino clasificado como tierra, y humedad 1 sobre el océano.
  - Manchas claras en el océano.
  - Costas de Voronoi.
  - Moteado.
  - Roca inalcanzable.
  - `tiling` invertido.
  - Un vértice cada 39 km.
  - [→ Terreno del SimplePlanet]

---

## 5. Sin ver en pantalla (el autor mira; los tests ya están en verde)

- [ ] **Terreno v5** (08-24): terreno lejano, costuras entre caras, continentes, nodo igual que el clipmap y
  "chunks cortados".
  - Sigue sin aclarar el *"veo con los 3 igual"* de las vistas de depuración.
- [ ] **Círculos en el terreno y anillos en el agua de costa** (19-09): los dos arreglos, más el coste de vértice.
- [ ] **Sombreado toon unificado** (`lib/surface_shade.glsl`), a distintas horas.
- [ ] **Vulkan**:
  - El uso-después-de-liberar de `forgetBuffer`.
  - Las previews de iconos del inventario, ya portadas al RHI.
- [ ] **Hierba en todo el suelo** (`GroundScatter`, apagado por defecto con `Grass=`): densidad y el verde pálido.
- [ ] **Props**:
  - Chocar con el tronco y pasar bajo las ramas.
  - Talar.
  - Que la rama arrancada no colisione ni dé sombra.
  - Que lo talado siga talado al volver y al cargar.
- [ ] **Juego**:
  - Sufijos de hechizo, con efecto visible.
  - Escribir la incantación.
  - Los `.json` de `empires/` mandan sin recompilar.
  - Panel de mundo (F3).
  - Instancing de piezas de construcción.
  - Que el suelo no caiga ni flote.
  - [→ Juego — casting, construcción y mundo]
- [ ] **IDE** [→ IDE]:
  - Viewport dentro de `ImGui::Image`.
  - Materiales por objeto.
  - Panel Objects + Inspector.
  - Editor + `.so` en la máquina del autor, con el round-trip de Play Mode.
  - Texturas en el inspector (sin reproducir).
- [ ] **`Survival/scenes/main.scene`** perdió el bloque `surface` de sus planetas en un guardado viejo: hay que rehacerlo.

---

## 6. Sin decidir

| qué | el número | la pregunta |
|---|---|---|
| Marea ×15 (`OceanWave.h`) | 5,6 m de carrera; en mar abierto real es ~0,5 m | ¿Se queda por jugabilidad? Muere con Gerstner. |
| `buoyRatio = 1.1` fijo (`PhysicsEngine.cpp`) | Un tronco y una piedra flotan igual | ¿Va por material o por cuerpo? |
| Maestro de biomas horneado a 25× lo que se sube | 14,6 s de los 21 s del arranque en frío | ¿Se hornea a la resolución de subida? |
| 393 líneas de solver a mano (`HARUKA_JOLT=0`) | 19 % de `PhysicsEngine.cpp`; Jolt cuesta 0,02 ms | ¿Se borra? |
| ¿Se enciende el MESO? | Ya no mueve el suelo | ¿Compensa su coste? Criterio en `mesoEnabled()`. |
| ¿`minLOD` a 3? | 96 → 384 chunks | Solo si desde la órbita se ve basto. |
| Outliers de paridad del terreno | Máximo 37,5 m, en 3 de 4096, en las ramas de costa y lagos | — |
| Tres pares de shaders duplicados | `clipmap.vert` = `ocean.vert`, los `.vert` del IBL y `screenquad` = `brdf_lut` | Fusionarlos (cosmético). |
| `smoothstep` con bordes invertidos en la espuma | Es UB en GLSL; hoy funciona en todos los drivers | Si un backend nuevo da espuma rara, mirar aquí. |

**Shaders huérfanos, sin sustituto** (no se borran sin decidir):
- **IBL**: `_ibl` nunca se crea y nadie da el reflejo especular del entorno. ¿Se conecta al cielo físico o se borra?
- `lib/sky_sh.glsl`, solo lo usa un test.
- `lib/prop_layer_debug.glsl`: portarlo a `terrain_node.frag`.
- `lib/terrain_deform.glsl`, sin uso.
- Tests `TerrainLighting` / `TerrainShadow`: portarlos al pase de nodos.
- Restos de `ClipParams` (binding 13) en `Planet::render`.
- En `TestWaterGPU.cpp`, la función de `ocean_far.vert`: borrarla.

---

## 7. Ideas

- **Capas de depuración superpuestas** sobre el mundo: temperatura, humedad, zonas, biomas, recursos.
  - Media docena de bugs se encontraron pintando el dato como color plano.
  - Falta un modo de render y un selector de capa en el viewport.
- **Temperatura desde la irradiancia**: distancia al astro, eje y hora. Debe seguir siendo una función pura
  de (semilla, tiempo, dirección).
- **¿Hace falta un World UI editor**, o basta el editor de objetos con otro filtro?
- **Cuevas e islas flotantes**: aparcadas por decisión, ya no por bloqueo.
- **Namespaces** por carpeta (cosmético).
- **Cinematics** en el editor, para el portfolio.
- **`bolsillo`**: necesita un inventario espacial.
- **Forma escrita del idioma**: runas y grimorios.
- **Red: surfear la misma ola**. El cliente más cercano manda su superficie reducida a los demás.
