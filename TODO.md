# TODO — bugs, verificaciones e ideas

**Qué hay aquí**: solo lo **abierto**, es decir lo que está roto, lo que nadie ha visto en pantalla y lo
que falta decidir, una o dos líneas por punto. Las medidas, las hipótesis descartadas y los comandos
están en [docs/history/](docs/history/README.md) (un archivo por tema, con fecha). Busca allí el nombre
de sección que va entre corchetes, por ejemplo [→ HOS EN EL JUEGO] (`grep -rl "HOS EN EL JUEGO" docs/history`).
Lo que se cierre se mueve a docs/history/ y desaparece de aquí.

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

**Cómo es desde el 27-11** (lo anterior, columnas y franja incluidas, en docs/history/2026-11-27-todo-1-agua-solo-fluido-hasta.md):
- **Bajo la cámara, el líquido** `World/Water/LiquidSea` (de serie; `HARUKA_WATER_LEVELS=0` o el ajuste `Liquid=0` lo apagan):
  `Physics/Fluid/LiquidLevels`, niveles anidados de 122 m a 0,12 m hasta el horizonte (~10 km); cada columna 3D (APIC) o integrada
  en la vertical según la física; los niveles finos los pide la física (rotura, cuerpos, la ola local) dentro del presupuesto
  (5 ms × la calidad; High = 7,5) medido en lazo cerrado. Las olas más cortas que su celda, del espectro (`SubcellSea`).
- **Fuera, el mar abierto** `World/Water/OpenSea` (HOS + escalera + mar de fondo `PlanetSwell`): lo dibuja el pase de agua del
  terreno, lo nada la colisión y el líquido lo lee por su borde. Lagos: su cota horneada (`WaterFill`), quieta.
- **Quitados el 27-11**: la franja `LiquidPatch` y las columnas del planeta (`WaterColumns`, `PlanetWater`, `GpuWaterColumns`,
  `GpuSparseSolver`, sus shaders y tests). Juego en la rompiente (31.0899,126.070, Hs 2): 18,6 ms, p95 20 ms (con columnas 23,2 /
  38); Hs 2 a 10-60 m.

**Abierto del líquido**
- [ ] **Tests que fallan (de antes del 27-11)**: `LiquidLevels3` (3), `LiquidLevelsMove` (2; 05-12 "sin burbujas" pasó en una regresión), `LiquidLevelsCost` (19 ms con
  tres niveles 3D finos en 5), `LiquidLevelsSeaWaves` hijo 3D a x+70 74 % (< 80: amortiguación de olas largas en niveles 3D,
  aceptado por Andoni 22-11), `ApicFluidEdgeDraw` contraprueba 121 filas (límite 122; deriva desde el 22-11, sin atribuir).
- [ ] **`LiquidDrawnCoverage` en OpenGL** (visto 23-12, ya fallaba con el solver y el shader de antes): 150-200 de 47 104 píxeles de
  agua salen 2 m hundidos. En Vulkan pasa.
- [ ] **"El agua se corta" (23-12)**: el terreno ya solo cede el agua donde el líquido dibuja (`World/Water/DrawnWater.h`, test
  `drawn_water`). Falta que Andoni lo confirme en el juego.
- [ ] **Transitorio al nacer un nivel 3D**: una vez, `ola` bajo el jugador dio +24 m justo al crear un nivel 3D (sin aislar).
  05-12 ARREGLADA la cúpula sobre fondo hondo (el "tumulto" de la lancha): el emisor del borde (`P_EMIT`) llenaba las celdas solo
  rejilla en cada paso (35 000 partículas/s) y contaban doble en la compresión; + `openEdgeFill` desde el suelo de la banda y
  `kernelClear` sin el suelo. `LiquidDeepRoot` 7,68/37 m: hijo +0,19 → +0,024 m. Acorazado OK en el juego (23 ms/frame, sin
  cambio de coste). Falta: ver en el juego que no queda tumulto (lancha) y el +24 m de `ola` (Andoni: en esos momentos se ven
  "muchos vértices", picos en la malla). (El acorazado sin estela del autotest: mar en calma, sin olas — no es un fallo.)
  05-12 ARREGLADO (sin ver en el juego): al desplazarse la rejilla (`followSurface`) la cota del dibujo quedaba en la y local de antes — en la
  CPU (`drawSurf`, lo que se nada y `ola`) y en la GPU (`S_DRAWETA`, a la que van los vértices). + `followSurface` no seguía al agua que
  SUBE (histéresis 4 > 3 filas de aire) y una columna llena hasta el techo se leía SECA. Test `LiquidDeepRootGame` (marea de −20 m).
- [x] ~~**El 3D pierde masa al romper**~~ (05-12, MAL DIAGNOSTICADO): `LVL_NOLOOP` apaga también la compresión (la pone `LevelLoop::drive`);
  con compresión y sin válvula (`APIC_VALVE_FORCE=0`) `LiquidLevelsSlope` deja el nivel en +1,8 mm — no se pierde agua. Abierto: CON la
  válvula, −25 mm (pasa ±3 cm): la válvula del lazo lo empeora con olas (mide el error con la ola dentro).
- [ ] **05-12, quitado el parche de agua honda** (los niveles hondos nacían integrados): causas arregladas (aire en celdas
  `headroom3D`, cota de partida en 3D); criterio 3D = 5 celdas sobre min(fondo, λ/2). Autotest `acorazado` OK (05-12). Sin pasar:
  coste en el juego con mar de fondo, regresión GL. `ApicFluidTallStrip` sigue fallando (deriva −0,09 m, 8 burbujas;
  su check "el fondo se mueve" es imposible con su montaje) y `ApicFluidNested` (3, ya fallaba antes).
- [ ] **Costuras** finas oscuras y rectas a lo lejos (entre niveles, o entre el líquido y el pase del terreno): sin mirar.
- [ ] **3D en las crestas que rompen**: el plan ya gasta su presupuesto de verdad (27-11: coste con los pasos reales y el frame
  real), pero en la rompiente el 3D sale casi siempre solo alrededor del cuerpo; rollos en toda la playa = calidad Ultra (10-15 ms).
- [ ] **Bajo el jugador, Hs ~2,9 con Hs 2**: es la esfera de su cuerpo (también en vuelo, `LiquidSea::forces`). ¿Debe empujar
  el agua un cuerpo que vuela sobre ella?
- [ ] **Sin espuma ni corriente fuera del líquido** (lejos solo el mar abierto, sin aireación).
- [ ] **GL**: sin tiempos de GPU, el lazo del presupuesto del líquido no mide (`LiquidLevelsCost` "se midio").
- [ ] **Limpiar lo que quedó del reparto con columnas**: `OpenSea::colOwn`/`drawWeight` (la celda es siempre 0),
  `HARUKA_WATER_ONE_STATE`, la calidad "Reference" (lo que pedía a las columnas), comentarios que las citan.
- [ ] **Regresión completa** tras quitar columnas y franja: CPU entera, `survival_tests`, RHI `all` en VK y GL (corridos solo
  los grupos del agua: CPU Physics/Fluid 140/140, World/Water 96/96; GPU agua 176/8, los 8 de arriba).

**Abierto del mar abierto y el clima**
- [ ] **Arranque del mar con la ley de Plant** (04-11): decidir si se instala el bake de Plant o se relanza con el arreglo del
  doblado del trozo [→ Doblado del trozo: qué pierde el mar].
- [ ] **Horizonte del pasado que se repite** al llegar (6 h = 65 s de carga): `HARUKA_SEA_REPLAY_H`, `_N`, `_SUBSTEPS`.
- [ ] **La racha del clima es global** (±25 % cada ~3 s en todo el planeta a la vez): no es física.
- [ ] **El viento del clima es flojo** (media 3,5 m/s; Tierra ~7) y en la costa de 31° N el mar de fondo sale pequeño.
- [ ] **El mar lejano**: ahora lo dibuja solo el mar abierto; verlo desde lo alto (¿sale liso a distancia?).
- [ ] **Mar de fondo que viaja**: no se modela el oleaje de temporales lejanos (solo memoria local).

**Abierto del resto del agua**
- [ ] **Una sola agua**: siguen `ShallowWater`, `PBFSolver`, `HybridWater`, `FluidRenderer` (`fluid_*`), `inland_water.glsl` y
  la ventana de lagos (`FluidBridge`: ríos, charcos, salpicaduras). DECIDIDO 05-12 (Andoni): el líquido los SUSTITUYE (ríos, lagos,
  charcos); `WaterFill`, solo estado inicial.
- [ ] **Red (DGS)**: las columnas eran el agua determinista de la CPU; ya no están. El HOS de la GPU no sale igual en cada
  cliente: repensar qué valida el servidor (la autoridad es el estado del mar, `setWaterAuthoritySeaState`).
- [ ] Opcional: manchas oscuras tenues en el techo del agua vista desde dentro, fuera de la ventana de Snell.

- **Casco ↔ líquido (05-12/06-12, docs/history/2026-12-05-hull-in-liquid.md)**: verde en la suite; **en el juego aún NO actúa** (el plan
  no da la celda: lancha se queda en 1,92 m, acorazado sin 3D). Medido 06-12 (`LiquidLevelsHullCost`): 0,96 + 0,48 m = +4,1 ms/frame
  (a tirones), quedaban ~3 libres. Siguiente, en orden: (1) el casco pide 0,48 y no 0,465 (si no, el plan baja a 0,24 m, ×5);
  (2) el plan cuenta pasos por CFL, no ×2 por nivel; (3) niveles solo-casco con pocas filas (64 hoy, por λ/2) — medir con el mismo test;
  (4) si no, algo cede. Luego: estela en capturas, oscilación por la latencia de la presión.
- Raro (05-12, acorazado en 45,10): el nivel integrado de 30,72 m con cota media +9..+12 m (los demás ±0,2). Sin casco dentro: no es de esto.
- `red_barco` (Survival) falla "cortado el mando, el timón se queda": la fuerza a 20° es ~0 en los dos casos (0,00 vs −0,21 kN antes de
  quitar las caras tapadas de la piel); el test mide en pleno giro — frágil. Decidir si se cambia la medida.

## 2. Clima, nubes y luz

- [ ] **20-11 LOS 11 FALLOS DE NUBES** (los mismos que el 14-11; no son nuevos). Regla (Andoni): "el tiempo decide dónde hay
  nubes o no; no hay altas o bajas". Hecho: `CloudHighLayers` pedía capas altas SIN campo del tiempo (`hiDummy`) — los "parches
  de buen tiempo" del pase se quitaron el 18-10 → ahora pide cielo despejado sin vapor en altura; las vistas de 6c' y del
  fundido miraban un punto FIJO (1,1,0) donde con el clima de frentes con vida (14-11) no hay frente → miran el máximo de nube
  del horneado; la marcha rasante de medio/cirro, con un tiempo sintético con frente (vapor 0,6). Sin pasar aún por la GPU.
  ABIERTOS: pase volumétrico al 30 % de cobertura T 0,838 (> 0,80) y su contraprueba (fallan igual desde el 27-10: el modelo
  de transmitancia); "no es una torta" 6,1:1 (límite 6; 4,9 el 27-10: depende de qué nube saca el clima). Probado y revertido:
  `liveFront` con el frente ENTERO adelantado (fuerza y generación) — los mismos 11 fallos.

- [ ] **Viento del clima (14-11, sin commit)**: la circulación de fondo tenía dos errores (impar en la latitud →
  alisios del oeste en el sur; `sin(2,6·lat)` sin poniente hasta 69°): media 3,4 m/s. Ahora tres células como la
  Tierra + giro ciclónico de las borrascas (`kCycloneWindMS` 15): media 5,8 m/s, alisios −5,3, poniente +6,4,
  temporal 3 % (test `weather_wind_climate`). El mar del juego va por detrás del clima (1,5 m/s con el clima a 8):
  ver si esa relajación es física. (Los rollos: el líquido `LiquidSea`, §1.)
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
  - Que las nubes no "naden" al girar. Arreglado en código el 12-12 y sin ver en el juego. La causa era el festón de
    la composición, calculado en un plano que miraba hacia donde mira la cámara: ahora es ruido 3D fijo al campo
    (`CloudPass::billowAnchor`). La rejilla gruesa y su jitter también quedan anclados al mundo (`snapGridOffset`).
    Banco `CloudHorizonStreaks`: 6,4 → 1,7/255 entre frames a 1,5°/frame (referencia 1,0); mismo coste.
- [ ] **Desde órbita, un manchurrón difuminado** (12-12, Andoni). Arreglado en código desde 250 km, sin ver en el juego.
  Causa: la marcha a 1/8 × 1/4 (la subida no emborrona: la marcha completa pasada por ella lo conserva todo). Subir la
  resolución no se podía pagar (desde órbita, a 1/4 × 1/2, 57 ms frente a 12). Ahora la subida vuelve a evaluar el campo
  del cúmulo en el punto de la nube, a la huella del píxel y a la del téxel grueso, y reparte el alfa grueso conservando
  la media (`lib/detail_redistribute.glsl`, genérica; textura del clima en el binding 3 de la subida). Solo actúa donde el
  téxel ya perdió la forma. Bloque "DESDE ORBITA" de `CloudHorizonStreaks` (GL = VK): desde 250 km, detalle/contraste
  0,58/0,90 → 0,99/0,97 al nadir y 0,41/0,93 → 0,90/1,01 a 60°, luz media a −3/−8 % de la marcha completa. Coste a 1080p:
  +1,6 ms desde 250 km (12,0 → 13,6) y +0,1 desde el suelo (ruido). Queda:
  - **Desde 1000 km** el detalle sube de 0,2 a 0,7, pero la luz media se queda en la mitad. El endurecimiento del borde
    de la subida (`smoothstep(0,18, 0,55)`) borra el alfa bajo, así que el velo de cúmulos que se ve a esa distancia (la
    verdad tampoco tiene píxeles sólidos) desaparece. Sin el reparto era peor: 16 de luz frente a 36.
  - **El vapor en altura** (cirro, altocúmulo) se reparte con el campo del cúmulo; lo correcto sería el de su capa.
  - **El tirón entre horneados:** la subida lee el horneado actual del clima, sin la mezcla con el anterior que hace la
    marcha.
- [ ] **El contraste desde órbita** (12-12). Con `HARUKA_CLOUD_CORR_CELLS_FRAC` = 2 (12-12: desde arriba, a 60°, la capa al
  50 % tapaba 0,63 por píxel frente a 0,38 resuelta; ahora 0,46) `CloudCoverByAltitude` pasa, pero a 250 km la marcha sigue dando menos contraste por píxel que la verdad (0,076 frente a 0,124) y el nadir
  tapa algo de más (T 0,66 frente a 0,72). Correr a 16–32 celdas el corte de la fundamental no cambia nada (medido). A
  1000 km la verdad tampoco tiene píxeles sólidos (cada píxel de 16 km abarca ~120 cúmulos): ahí el velo es real.
- [ ] **Cúmulos como discos desde arriba** (captura 12-12): con el festón nuevo, desde arriba son cortes de bultos
  3D de 380/150 m. Ver si sigue leyéndose como "burbujas"; las palomitas regulares son el shader con slab ×2 y meso
  fijos (ver "Alturas de nube por física").
- [ ] **Manchas azules de bordes rectos desde órbita** (captura 12-12, Andoni las llama "células"). Arreglado en
  código, sin ver en el juego. Causa: el horneado del cielo (texels de 156 km) tomaba mar o tierra de UN punto por
  texel, y la convección trata tierra y mar muy distinto; la costa salía en escalones de texel. Ahora la costa es una
  fracción (`World/SkySurfaceBake.h`) y `sampleAt` mezcla por área (test `cloud_formation` §8: 138 → 83 km). Medido y
  DESCARTADO el 12-12: (1) muestrear 4×4 los bordes de frente en `bakeSky`: con clima real solo 42 de 32 768 texels
  se apartan más de 0,05 de su media de área y el horneado pasa de 144 a 1232 ms; (2) leer el clima con B-spline en
  vez de bilineal: con un disco promediado por área el contorno mejora de 1,05 a 0,74 px (22 px por texel), poco
  para un campo que ya es suave a esa escala. Si las manchas siguen en el juego, la causa es otra (el manchurrón de
  arriba, o el paso entre células abiertas y cerradas de `cloud_meso.glsl`): mirar una captura con
  HARUKA_CLOUD_MODES=16391 (sin células) antes de tocar nada.
  - Volar dentro, donde no hay niebla propia.
  - Verlas desde muy alto o desde la órbita: la cobertura ya cuadra (banco `CloudCoverByAltitude`, 11-12) y el
    ambiente ya llega desde órbita; falta verlo de día en el juego.
  - Amanecer y atardecer.
  - Oclusión: una montaña delante tapa la nube.
- [ ] **Rosa/lavanda hacia el limbo desde órbita** (11-12): hasta 55° del nadir ya no hay (banco
  `CloudColorFromOrbit`); más allá es en buena parte FÍSICO (el cálculo espectral también da R > G: nube blanca tras
  > 1000 km de aire). Coeficientes de Rayleigh ya efectivos por canal (más cerca del espectral). Ver en el juego si
  aún molesta.
- [x] **Noche gris desde órbita** (11-12, captura de Andoni): la luz del cielo era UN valor del ojo para todo el cuadro.
  Ahora es por punto (`SkyLightUBO::lut`, 64 × 2 alturas, en log, 9 ms una vez por planeta): nubes, terreno, agua,
  props. Tests `sky_light_lut` y el TERMINADOR de `CloudColorFromOrbit` (la contraprueba con la del ojo falla).
- [x] **"Se estira la nube"** (11-12): la deriva del viento se sumaba en el este/norte DE CADA PUNTO (cizalla que crecía
  con el tiempo de mundo: 2× con 6000 u). Ahora UN vector 3D (`CloudDrift3`, `u_drift`). Banco `CloudDriftKeepsShape`.
- [ ] **"Siguen estiradas o no se mantienen"** (12-12, solo código, compilado, SIN correr): cada octava llevaba la deriva
  con su factor (warp ±0,5/+0,3, cuerpo +1, detalle −2) → el warp se cizallaba y el cuerpo iba CONTRA el viento; y la
  base, sus bultos, la coliflor, la densidad y la celda de temperatura no derivaban. Ahora todo se lee en
  `coordenada − deriva` (rígido, a favor del viento, a la velocidad del viento de nube); ancla del upsample igual.
  Falta: verlo en el juego; rehacer `CloudMotionFrames`/`CloudDriftKeepsShape`/nubes GPU (la velocidad cambió).
- [ ] **"Se va estirando hacia el horizonte"** (12-12, captura). Test `CloudHorizonStreaks` (GL = VK, media de 8 campos,
  18 px/° como 1080p). Sin franja, a 0,5-1,25°: ×1,43 de anisotropía y 19 % del detalle. HECHO: FRANJA DEL HORIZONTE
  (`CloudPass::horizonBand`, 2×2 el target grueso, asimétrica, mezcla en el upsample) TEMPORAL: se marcha 1/4 en la
  mitad derecha de un ATLAS [grueso | franja] (UNA pasada: el pase va por latencia del rayo más largo, en dos pasadas
  se sumaban) + resolución genérica `temporal_upscale.frag` (reproyección por dirección + clamp de vecindad) → ×1,07 /
  41 % quieta, ×1,12 / 40 % girando 30°/s. Coste a 1920×1080 en banco: +1,3 ms (+18 %; entera era +3,9 ms).
  ENCENDIDA POR DEFECTO (12-12; `HARUKA_CLOUD_BAND=0` la apaga, `HARUKA_CLOUD_BAND_TAA=0` = entera). Falta verla en juego.
- [ ] **Organización mesoescalar + escala del cúmulo** (12-12; "desde órbita puntos aleatorios", "las células hacen
  rayas"). HECHO: `World/CloudMeso.h` + `lib/cloud_meso.glsl`: células de Bénard HORNEADAS en una textura 3D periódica
  RG8 128³ con mips (RHI: `TextureDesc::depth`, formato `RG8`, GL+VK), Worley con paredes CURVADAS (test: giro del
  borde ×2,3 el de las rectas), una lectura por muestra, LOD = mips, horneado en un hilo. Escala del cúmulo por
  espesor en PARCHES ×1/×2/×4, corte duro, un campo por muestra. La TORRE se mide contra el umbral de la cobertura del
  CLIMA (`loT`), no la local de las células (las paredes salían en meseta, 61 % → 2 %). Bits: 16384 = sin células,
  32768 = sin escala (⚠️ 4096/8192 ya eran "sin Sol"/sonda). COSTE 1080p (banco horizonte): 8,3 → 9,4 ms.
  Pendiente: calles orientadas por el viento, consumidores CPU de `cloudMesoCover`, verlo en juego.
- [ ] **Alturas de nube por física: lo que queda** (12-12, Andoni: "la completa, con calentamiento solar y
  tierra/mar"). HECHO en CPU (`convectionAt`, CloudColumn.h; `sampleAt` y `bakeSky`; `cloud_formation` §7, 63/63):
  - el Sol del reloj del cielo (`WeatherSystem::setSkyClock`), la radiación neta y Priestley-Taylor;
  - la capa límite: en tierra crece de día (Tennekes) y de noche queda la de Pollard-Rhines-Thompson; en el mar,
    el equilibrio con la subsidencia;
  - banquisa por debajo de −1,8 °C y albedo de nieve por temperatura (NO `snowAccum`: es del render, con reloj de
    pared, y rompería el clima compartido);
  - techo = flotación neutra de un espectro de 5 plumas MTT sobre un entorno de capa de cúmulos + inversión de
    subsidencia + adiabática húmeda;
  - la lluvia sale del espesor (enfriamiento base→cima) y los frentes funden su nube baja con la media
    (nimbostrato).
  ABIERTO:
  (1) `kPlumeEntrain = 0,15` está CALIBRADO; el mar sin perturbación aún hace congestos de 5,8 km (los alisios
  reales, 2-3 km).
  (2) Siguen en el shader los números de antes: la losa ×2, el fundido de las medias 3500-6000 m y la capa de las
  células (espesor + 600 m) → pasar zi/techo al shader.
  (3) `stepMoisture` usa todavía `sol = 1 − 0,8·cobertura`.
  (4) En el servidor falta `setSkyClock` (sin él sale la media del día).
  (5) `airTempC` (6,5 °C/km) lo usa la lluvia y no coincide con el entorno de la parcela.
  (6) Sin ver en el juego. La cobertura de tierra húmeda en `sky_bake` pasa a 0,56 (lluvia 25 %) y la del mar a
  0,20: mirar en el juego que el cielo no quede raro.
- [ ] **"Desde lejos residuales, las buenas desaparecen" / "dos círculos"** (11-12): la fundamental se apagaba en el
  Nyquist del ruido lineal; ahora conserva lo que deja el promedio del píxel (`harukaCloudLod0Weight`). Verdad por
  píxel (32×32 subpíxeles) en `CloudCoverByAltitude`: correlación LOD/verdad 60 km 0 → 0,88, 250 km 0,03 → 0,91.
  ABIERTO: (1) de lado desde alto tapa de más (opacidad 0,6-0,67 contra 0,4 a 60° desde 60-1000 km; el ajuste de
  `harukaCloudFieldToReach`/`CORR_CELLS 0,5` se hizo contra el campo CIZALLADO) → 4 fallos del banco; (2) desde
  1000 km sigue velo uniforme; (3) grano a 25° 50 → 67 % (64 por la deriva sin cizalla —el campo estirado era más
  liso—, +3 por el LOD): el límite de 60 % se calibró con el campo deformado. Coste +0,1 ms (7,75 → 7,9).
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

- [ ] **`haruka_tests_rhi vk` en rojo (14)**: generación de hierba (6), arena de instancing (3), zancada y relieve
  del terreno (3), sombreado del océano (2); la contraprueba de mezcla de nubes falla a ratos. Vienen de antes de C++26.
- [ ] **Medir `ViewCull`**: rendimiento antes y después de la migración del 25-10, en máquina libre y contra el
  binario viejo. Cambió el coste en dos sitios:
  - La altura de los props ahora sale del FRAMEBUFFER, no de la ventana.
  - La escena dibuja hasta 1 px.
- [ ] **Culling por clusters (paso 1 del plan, 13-12)**: hecho en GPU (`Renderer/ClusterCull`, `ScenePass::prepare` antes
  del pase; tests `capital_lod0_clusters` y `ClusterCullScene` en verde). Falta:
  - Medir en el juego los ms de la Unión con y sin (`HARUKA_CLUSTER_CULL=0`), en máquina libre.
  - Banco `ClusterCullUnionBench`: la Unión pasa de 3,5-4,4 ms a 1,4-2,0 ms (1080p). Los 50 ms del juego vienen de otra cosa: perfilar.
  - La sombra del sol no dibuja los objetos de escena (los edificios no proyectan sombra; solo props y recursos).
  - Las mallas propias (`MeshComponent`: barcos, vehículos) aún se dibujan enteras.
  - Siguen: simplificación estocástica. Los impostores (imágenes de lejos) se QUITARON del plan (22-12, decisión del usuario):
    lo lejano será el volumen prefiltrado de `World/Props/PropVolume.h`, para cualquier prop.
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

- [ ] **Muro y suelo del piso en el MISMO plano (18-12, Andoni: "nunca debería coincidir en el mismo punto un objeto")**:
  editor `haruka/src/plans/plan_mesh.cpp`. `solidWall` sube el muro a `cota + altura de planta` y cierra arriba; el suelo
  de la planta de arriba (`floorMesh`, `kFloorSlab` 0,2 m) tiene su cara superior a esa misma cota → tapa del muro y suelo
  coplanares y solapados = dientes en la profundidad (captura: losas/madera contra muralla de runas). Medido en los LOD1
  de la capital: 20 solapes en 10 modelos (apartment_block, caravanserai, exchange, merchant_house, school, workshop_house,
  house_of_union, hall_of_peace, great_library, lighthouse) a cotas de piso 0/4/4,5/5 m. Decidido: el muro acaba en la
  cara de ABAJO del suelo, pero SOLO donde el suelo lo cubre (la mitad de los tramos bajo suelo están cubiertos a medias:
  el suelo llega al eje, no a la fachada → bajar el muro entero abriría una ranura de 20 cm). Plan: celdas convexas
  exactas del muro cortado por las rectas del contorno del suelo; `solidWall` por celda; aparejados (`laidWythe`,
  `stripPieces`) acaban la última hilada ahí y parten las piezas en la frontera; sin canto del suelo ni cara interna
  contra el muro; test "ninguna cara horizontal solapada con otra de igual orientación a la misma cota" (hoy 20 → 0) y
  sin ranuras en fachada; re-exportar la capital. Pendiente de hacer.
- [ ] **Runas en todas las caras de la piedra rúnica**: `Survival/templates/materials/runic_ashlar.graph` reparte las runas
  por todo el azulejo (nodo `glyphs`), sin banda; "at hand height" solo está en el nombre del material. Salen también en
  tapas y caras horizontales. Sin decidir: banda en la textura + V del muro a la altura de la mano en el export, o
  material liso para lo horizontal.

- [ ] **Lo exportado = objetos normales del mundo (12-12 noche, Andoni: "que los settlement sean objetos normales")**:
  `World/Settlement` y la clave `"settlements"` BORRADOS. La escena trae un fichero de objetos con una entrada
  `{"include": ".../objects.json"}` (`SceneObject::include`, lo traído no se guarda); objetos `TerrainPad` (formas del
  terreno, `PlanetarySystem::buildFromScene`); modelos con LOD (`lod.assets/thresholds/radius`, pase de escena, carga
  en worker); `components.collider` / `components.hinge` (`World/SceneBodies`). El editor (`plan_game` exportForGame)
  hace TODO lo del plano: geo, giros, cota por zonas, suelo de cada edificio; el planeta lo lee de la escena del
  proyecto. Capital: 30 167 objetos (24 505 puertas) + 3 242 formas, `objects.json` 19,6 MB. Spawn = objeto
  `SpawnPoint`. **13-12:** el include se lee y construye en el POOL de trabajos (`SceneLoader::buildInclude`; el hilo
  principal abre la escena en 0,4 ms y añade los 33 574 objetos en 12,6 ms un frame, `SceneManager::pumpIncludes`,
  `PlanetarySystem::addSceneShapes`); antes 1137 → 300 ms síncronos (el `SettlementSystem` viejo: ~250 ms síncronos).
  `objects.json` 7,9 MB (plantilla por modelo). Terreno = plano: golfo a −12 m, costas norte/sur a 4 m (el bake ahí es
  un llano a 0 m y mar hasta −31 m). Casa de la Unión en el aire: `base` 15 m de la referencia + 140 pilares corintios
  de 8 m (el sótano de 7 m cuelga debajo: ¿quitarlo?). Suelo del servidor: `HARUKA_RULES_SCENE` +
  `haruka_rules_load_scene_shapes` (formas de la escena, `Terrain/TerrainPadObject.h`, compartido con el motor; test
  de paridad escrito, sin ejecutar: falta el bake). Calles: líneas con `data.road` → objetos `Road` → el sistema de
  carreteras del juego (`RoadSystem::syncScene`: un grupo de formas por vía + firme). Falta: verlo en el juego y A/B
  (frame, colisión) contra el binario viejo (scratchpad frozen_old); las formas de las vías no llegan al servidor; el
  editor no ve el terreno real (cota fuera de zonas = 0); el IDE no lista lo incluido en la jerarquía.
  **Coste LOD0** (`capital_lod0_cost`): horneado de piezas 6,6 s en total (una vez por modelo, fuera del frame); Unión
  2,95 M triángulos, biblioteca 1,14 M, caravasar 0,9 M, casas 26–59 k. Peor: las COLUMNAS lejanas — corintia LOD2
  10,7 k triángulos (casi = LOD1), toscana 948: ~5 M solo en columnas a lo lejos. Arreglar el LOD de las columnas.
- [ ] **La capital vista en el juego (12-12, Andoni)**:
  - **Muros que se solapan y que no se cortan: arreglados en código y datos el 12-12, sin ver en el juego.** Test
    `testRealPlans` en `../haruka/tests/plans/plan_tests.cpp` (`HARUKA_PLANS_DIR`, `HARUKA_PLANS_VERBOSE`). Mide en 2D
    las bandas y en 3D las bandas con su altura y planta. Pares solapados: 275 → 1 en 2D, 358 → 5 en 3D; cruces sin
    cortar: 233 → 0. Funciones genéricas en `plan_geometry` con sus tests: `trimWallJunctions` (T y L, y el editor la
    llama al poner un muro), `splitWallCrossings` (X), `removeBuriedWalls` y `clipStackedWalls` (muro exterior de
    8 m más el de la planta alta). Herramienta `haruka_plan_fix`; su modo `--export-game` es la exportación del
    editor sin ventana, y la capital está reexportada. Quedan, por DISEÑO (hablarlo):
    - la galería de lectura de la biblioteca es un anillo macizo de 4 m que pisa la rotonda;
    - en la Casa de la Unión, las filas de asientos, los pasillos y los balcones son muros de altura completa
      (10,7 m); deberían ser gradas, escaleras y suelos. Los balcones pisan los muros de 20 m.
  - **Faltan paredes:** tramos de habitación sin muro, 5333 m en total. Mirar caso a caso; muchos pueden ser
    columnatas o salas abiertas a propósito: Casa de la Unión 2619 m, biblioteca 1147 m, lonja 447 m.
  - **Faltan muebles:** 133 salas de más de 6 m² sin nada dentro. Ningún plano tiene mesas, sillas, bancos ni el
    escenario de la Casa de la Unión: solo exportan puertas (~26 000) y columnas.
  - **Edificios encima de otros en la capital:** 10 pares (el peor, 517 m²; mismo test).
  - **Plano = terreno (12-12 noche, hecho en código y datos; falta verlo en el juego):** zonas de terreno en el plano
    (outline con `data.ground`) → plataformas en el juego. Capital en 3 niveles: puerto 2 m, ciudad 20 m, terraza
    45 m, Unión 60 m. Falta: que el editor muestre el terreno real preguntándole al motor en vivo (sin ficheros).
    - **La costa no coincide:** la del juego es recta (x ≈ 800 del plano). La ensenada del puerto (x 560–800) es
      tierra y las orillas norte y sur del plano (x 800–1250) son mar: la Unión queda en un islote y el puerto sin
      agua en los muelles. Decidir: cavar el golfo y añadir las orillas como zonas, redibujar la costa o mover el plano.
    - La Casa de la Unión sobre pilares con su pasillo-puente: pendiente. La nota de la Galería dice "40 m más alta"
      (ahora 15 m).
    - Calles con rampa entre niveles: con las carreteras (abajo). Taludes de 1:1,5 entre zonas.
  - **Sin calles:** el SITIO no se dibuja (ver arriba).
  - **Techos (12-12, hechos; falta verlo en el juego):** las salas a doble altura salían sin techo. La rotonda,
    la Galería de los Pueblos, la sala y el escenario tienen ahora techo PLANO (vacíos con `roof: closed`). La cúpula de
    34 m con óculo de la biblioteca y la bóveda de 20 m de la Galería están por modelar. El test de techos desde
    dentro da 0 salas al cielo y 0 caras al revés.
  - **Terreno que asomaba por el suelo (12-12, hecho; falta verlo en el juego):** el suelo y el terreno quedaban
    a la misma cota y parpadeaban. Ahora la plataforma queda 10 cm por debajo (`plan_game.h kFloorAboveGroundM`) y el
    bajo es una losa con cantos de 30 cm. Test `capital_world_objects` (TestSceneWorldObjects.cpp).
- [ ] **Plataformas (suelo allanado, 07-12)**: `World/Terrain/TerrainPads.h` + `lib/terrain_pads.glsl`, en nodo (SSBO 3),
  `sampleHeight`, servidor (`HeightField::pads`), lecho del agua y vistas 11/14; `levelTerrain` ya allana por aquí.
  Paridad GPU↔CPU 0,12 mm (GL y VK). Falta: A/B de coste en máquina libre (sin y con la capital); la ventana de lagos
  (`Planet.cpp`, lambda `terreno`) no las ve; `editTerrain` (cavar) sigue inerte; `TerrainDeform.h` +
  `lib/terrain_deform.glsl` huérfanos (sustituidos: borrar).
- [ ] **Costa (05-12), visto bueno de Andoni en el juego**: falta pasar la suite (cambian el hash golden y las alturas de
  referencia: bake de altura v3 y mapas regenerados con `Survival/tools/gen_maps.py`) y medir el coste del agua por vértice
  (~40 operaciones fp64). `earth_elev_4096.png` sin regenerar (no lo usa `main.scene`). Playa más estrecha (cota < 30 m).
  [→ docs/history/2026-12-05-terrain-equirect-float-steps.md, 2026-12-05-coast-zone-clamp.md]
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

- **Lagos sin cortes rectos** (23-12): el relleno mira el suelo de los bordes de cada casilla (`FillPasses`, `WaterFill.h`). Mirar en juego la
  orilla de cerca, los lagos de lejos (ahora salen del suelo real: están en otros sitios) y los ms. Los pequeños viven en tres
  ventanas anidadas (16, 64 y 256 km: `kLakeWinHalfM`), cada una contorno de la siguiente, y la orilla la corta el píxel con su casilla, no los
  triángulos (`terrain_node_water.*`). ¿Demasiados lagos en alta montaña? (29 % del suelo alrededor del Macizo Blanco, calculado.)
- **Huellas (23-12)**: la lista de `GroundLayer` se repinta cada frame en una ventana de 30 m (`Application::updateGroundMarks`) y el terreno la lee
  (`lib/ground_marks.glsl`): inclina la normal y oscurece, sin mover el suelo. Falta: criaturas y ruedas (solo las deja el jugador).
- **Texturas sin repetición ni aspecto plano (23-12)**: `lib/untile.glsl` + relieve sacado de la propia textura. Falta medir sus ms.
  `lib/triplanar.glsl` ya no lo usa nadie: decidir si se borra.
- **El bosque no se vacía** (23-12): `PropThinLoop` solo quita props si lo de AHORA no cabe y quitar sirve; la GPU la lleva antes el detalle
  de malla. Y el terreno pinta hasta 32 tipos de lejos (con 12 se quedaba sin pintar la hierba).
- [ ] **Nada crece dentro de los lagos (23-12)**: la siembra solo miraba el mar. Cada capa dice cuánta agua aguanta (`waterMaxM`, m; 0 = se
  ahoga; la escena de antes, `submerged: true`, = cualquiera) y la miran igual los árboles, la hierba de GPU y el verde pintado de lejos.
  Al llegar o moverse la ventana fina de lagos se vuelve a sembrar. Tests `prop_scatter_water` y `GroundCover`.
- [ ] **Montañas del plano (23-12)**: `island.plan` tiene una capa `Relief` con el Macizo Blanco (crestas, ramales y la Muralla Oeste) y el
  terreno la sigue (`TerrainRelief`, guía TERRENO). Mirar en el juego la forma, la nieve y la roca, los lagos entre sierras y los ms de
  `v5.gen`. Falta: poner cuevas en los cortados (el relieve ya está cuando se miden), la Muralla Oeste sale lisa, y el resto del planeta.
- [ ] **Árboles a medio borrar (23-12)**: cada prop se va a su distancia y deprisa, no todos a la vez durante una duplicación de la distancia.
- [ ] **Hierba azul y plantas que atraviesan muros** (23-12): lo que es lámina ya no lleva rim de cielo (`meshSheetFraction`) y no se siembra
  donde se apoya algo sólido, tampoco lo que construye el jugador (`World/SolidFootprints.h`, `lib/solid_footprints.glsl`). Mirar en la capital y con una pared puesta.
- [ ] **Cavar por capacidad** (18-12, Survival `scripts/Terrain/`, datos `assets/data/terrain/digging.json`): el clic ya no
  destruye terreno. Pala/pico en la mano + izquierdo mantenido = golpes; derecho con tierra/arena/piedra = ponerla; un
  impacto (`impactGround`: cuerpos que caen, consola `impacto [J] [radio]`) hace hoyo según energía y tamaño.
  Lo arrancado por un impacto cae en un montón (E lo recoge); `G` y el terreno del modo construcción gastan/dan material;
  las herramientas se gastan (`durability`, tooltip) y talar/picar (E) suman el `power` de la del oficio.
  En red (motor `Network/DigSync`, dgs `log_entity.h`): cada cambio del suelo va al registro de su celda de 125 m, que el
  servidor guarda; un rechazo lo deshace y cobra el material. El validador conoce los hoyos (bajar a uno no es noclip).
  Falta: probar con dos clientes reales; el servidor no comprueba herramienta ni alcance (no lleva inventarios); lo cavado
  sin conexión no se sube al conectar; armas de fuego que llamen a `impactGround`; dejar una herramienta gastada en una mesa
  la devuelve nueva (`Station` no guarda `used`); el allanado de `G` no se guarda en la partida (en red sí, en el servidor).
- [ ] **Modo construcción** (18-12, Survival `scripts/Construction/BuildSystem`, cuentas en `BuildPose.h`): se apunta a las
  piezas (no solo al suelo), `R` gira, `N` quita el enganche, `C` recorre lo que puedes pagar. Cada pieza cuesta una hecha o
  su material en bruto por masa; quitarla (`X`) la devuelve y lo que cae queda en el suelo. Las de forma ya no salen medio
  enterradas, chocan, tienen fantasma y se guardan con su grafo. Suelo 3×3 y camino avisan al servidor, y un rechazo se deshace.
  Las piezas de otros entran en tu grafo (chocan y te apoyas en ellas; no puedes quitarlas) y las tuyas de otra sesión se
  reconocen en vez de salir dos veces. Quitar una libera su sitio en el validador.
  Falta: texturas por material (no hay ninguna de construcción); el servidor no guarda de quién es cada pieza; si
  otro quita una tuya, en tu partida sigue.
- [ ] **Terreno v5** (08-24): terreno lejano, costuras entre caras, continentes, nodo igual que el clipmap y
  "chunks cortados".
  - Sigue sin aclarar el *"veo con los 3 igual"* de las vistas de depuración.
- [ ] **Círculos en el terreno y anillos en el agua de costa** (19-09): los dos arreglos, más el coste de vértice.
- [ ] **Props anidados por píxeles** (05-12): sin arcos ni props que aparecen de golpe en la costa
  (31.08, 126.10); masas lejanas apoyadas en la ladera. A/B con `HARUKA_PROP_NESTED=0` y
  `HARUKA_MAX_FPS=0`. Luego: que el presupuesto en ms mueva `clumpPx`/`indPx`.
  Ver docs/history/2026-12-05-props-nested-pixel-lod.md
- [ ] **Sombreado toon unificado** (`lib/surface_shade.glsl`), a distintas horas.
- [ ] **Vulkan**:
  - El uso-después-de-liberar de `forgetBuffer`.
  - Las previews de iconos del inventario, ya portadas al RHI.
- [ ] **Hierba hasta donde se distingue** (23-12, `PxLod.h`, `GroundCover`): ya no se corta a 60-80 m; quedan cada vez menos matas hasta
  donde miden 1,5 px y el terreno pinta lo que falta. El lazo de ms recuerda el pico (`LoadController::costPerDetail`): girar la
  cabeza no cambia la hierba. Mirar en un prado: los ms, el alcance del registro (`cubierta:`) y que de lejos no se lean como losas.
- [ ] **Plantas de cada bioma como modelos** (23-12): palmera, cactus, arbusto, árbol muerto y de selva (`Survival/assets/models/props`).
  Una forma por especie: sacar más. Mirar playa, desierto, matorral y selva.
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
- [ ] **Law, amigos y gremios** (18-12): servidor HECHO y en verde (dgs `social_graph.h`, `law.h`,
  nodo social + Mongo; `law_test`, `social_law_e2e`, `social_persist_e2e`). En Survival, consola
  `amigo`/`gremio`/`ley` + plantillas de serie (`assets/data/law/templates.json`). Falta:
  - Verlo con un cluster de verdad: `DGS::Client::sendSocialRequest`/`pollSocial` no tienen e2e propio.
  - La INTERFAZ de la Law en el juego (hoy solo consola) y nombres en vez de uuids.
  - Que el juego APLIQUE las penalizaciones/fianzas que la Law registra (necesita inventarios en el servidor).
  - Peticiones de amistad e invitaciones pendientes no sobreviven a reiniciar el nodo social (como los grupos).
- [ ] **Mesas de crafteo con tablero en el mundo** (18-12): `UI/WorldPanels` (motor, GL+VK en verde) +
  `Survival/scripts/Crafting/` (estado, test `station` en verde). Visto en juego con la consola
  (`estacion dejar/fabricar/recoger`); falta pulsar el tablero con el RATÓN de verdad (clic izquierdo con
  la mira) y leerlo de noche (hoy es emisivo, `brightness` fijo).
  - **Red**: lo colocado sigue siendo LOCAL (InitPlacement.cpp) y la mesa también; sus acciones ya van
    por una cola (`Crafting::Action`) con la forma que validará el servidor cuando lleve inventarios.
  - El requisito de **manual** de las recetas (`manual`, `vaelith` en recipes.json) no lo comprueba nadie.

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
