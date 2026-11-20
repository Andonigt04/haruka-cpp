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
- [x] **14-11 MÁS MAR EN LA COSTA (el clima)**: `WeatherSystem` con 80 REMOLINOS SINÓPTICOS (altas y bajas de
  750-1 900 km, 2-5 días, viajan con el zonal; solo viento, sin nube) y fronteras de célula que ONDULAN ±8° (ondas
  planetarias, 12 días). Test `weather_wind_climate`: media 5,83 → 6,62 m/s (Tierra ~7), franja 20-40° 6,7 m/s, calma
  de 30° el 14,5 % del tiempo (nueva comprobación). `planet_swell`: costa de 31° N viento 0,8 → 4,7 m/s y mar de fondo
  Hs 0,37 → 0,99 m (T 7,5 s); Hs media del océano 2,67 m (Tierra ~2,5). COSTE: 95 → ~148 ns por muestra de viento
  (cubo de celdas de remolinos, sin trigonometría en la ondulación, cuerda en vez de acos; era 300 sin eso).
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
    14-11 causa del cuelgue del caso 3: la rama de "extremo suave" (no TVD) de `vanLeerHalf`; sin ella acaba, pero el
    caso 2 remonta +17,5 % (límite 15) y la cresta junto a la orilla queda en 1,12 H (pide < 1; sin MUSCL 0,86). Con
    primer orden en las celdas que rompen: 0,91 H pero remonte +23 %. Falta elegir esquema (CPU y GPU a la vez).
    14-11 coste CPU: el MUSCL casi doblaba el paso con el mar movido (35,7 → 61,5 ns/tubería); ahora pendientes una vez
    por tesela (`tileSlopes`, vectorizado), MISMOS bits: 35,5. `columns_cost_awake` 26,1 (límite 25): medir en máquina libre.
  La franja ya es dueña de su sitio (sin dos renders); falta el fondo falso, su borde lateral y comprobar cómo se ve.
- [ ] **19-11 LA FRANJA SE HUNDE ~5 cm A LOS ~2 MIN y el lazo del nivel se SATURA** (`LevelLoop`, `gainMax` 0,02). Reproducido
  4/4 en el juego (`AUTOTEST_OLAS=0 tools/autotest_burbujas.py con`) y en el test nuevo **`ApicFluidGameLevel`** (GPU, la franja
  ensanchada del juego 308×21×17 de 0,12 m, 240 s; casos agua quieta / Airy con velocidad / cota sin velocidad como el juego;
  `APIC_LEVEL_CASE`, `APIC_LEVEL_T`, `APIC_GAIN_MAX`). CAUSA medida: el REMUESTREO quita agua comprimida (el PI de `P_THIN` mira
  las celdas hondas, algo apiñadas por el residuo de la presión) → masa perdida (agua quieta: −2,8 % de partículas, −2,5 cm a
  los 170 s; sin remuestreo ±4 mm). Y la banda de entrada fija la velocidad a la del mar: hace de pared para el caudal neto, lo
  perdido no vuelve. HECHO: presupuesto del remuestreo (`P_THIN` solo quita lo que `P_EMIT` añadió, `uStats.w`), encendido por
  `LevelLoop` cuando el nivel baja > 5 mm (`Config::thinBudget`, `LevelLoop::drive`; `APIC_THIN_BUDGET=0|1` A/B). Siempre
  encendido rompía `SeaTile` (rebrote 8-24×), `CalmFoam` (5 fallos) y `MatchesSea` +8,6 % partículas: quitar sin tope es lo que
  borra el relieve congelado. Gobernado por el lazo: los 9 de regresión en verde (MatchesSea +1,95 %, SeaTile, CalmFoam 48,
  FollowsSea, Body, GameSolitary, Rollo, SortIntegrity, P2GExact); `GameLevel` agua quieta OK (peor 9 mm).
  ABIERTO: CON OLAS aún baja −2/−3 cm con la ganancia saturada (antes −3,5/−4,7). El estado estable con olas pide MÁS partículas
  que al principio (presupuesto siempre encendido: nivel bien con +8 %): agua comprimida que `densityGain` ≤ 0,02 no deshace.
  Probado y peor: error filtrado τ 5 s para el presupuesto (−5,9 cm, ±10 000 partículas); `gainMax` 0,04 (oscila −2 → +4,4 cm,
  +25 000 partículas en 30 s y vuelta: el borde, el remuestreo y la ganancia se pelean). Siguiente: medir cada fuente de masa por
  paso (emisión del borde, remuestreo añade/quita, salidas) en `GameLevel` antes de tocar nada más.
  MEDIDO 19-11 (`ApicFluid::readMassCounters`, contadores `uMass` en el buffer State; `GameLevel` los imprime cada 10 s): con
  olas NO es compresión, FALTA masa (−1,8 % de partículas = −2 cm). Cada 10 s: el borde mete +6 400 y saca −5 000 (bombeo neto
  +1 000/+1 500); el remuestreo trasiega 10 000-30 000 en cada sentido y, cuando el presupuesto se suelta (error > 0 un instante,
  las olas lo hacen saltar ±1 cm), se come 4 000-6 000 de golpe. Probado un RELLENO PROPORCIONAL (`Config::massRate`, permisos por
  paso en `uForce.y`/`uStats.z`, rellena celdas de dentro bajo 7/8): con el presupuesto siempre puesto `GameLevel` 6/6 (peor
  1,9 cm, sin saturar) pero `CalmFoam` 37×1 m con mar de fondo de 20 cm: 17 columnas de espuma y una gota a 2,5 m/s (4 fallos);
  todo-o-nada con umbrales oscila ±6 % de partículas; con el error filtrado, peor en los dos. CONFLICTO: quitar donde se apiña es
  lo que evita los tirones de presión (espuma, gotas, relieve congelado) y es también lo que pierde masa. De serie queda el
  presupuesto gobernado por el nivel (sin regresiones; con olas −2/−3 cm); el relleno, A/B con `APIC_MASS_GAIN=1`.
  Siguiente idea (sin probar): el apiñamiento viene de la compresión que deja la presión (MGPCG 3 + GS 4); más precisión ahí
  (más V-ciclos) apiñaría menos, se quitaría menos y se perdería menos masa — medir con `GameLevel` + `CalmFoam` y su coste.
  PROBADO 19-11 (`APIC_MG` 3/6/10): NO. Peor error quieta/Airy/juego 0,9/4,9/2,3 cm · 1,1/3,2/4,4 · 1,1/3,1/2,3 (dentro del ruido
  entre ejecuciones), la ganancia se satura igual; `CalmFoam` 48 → 47 OK; franja 37×1 m 3,36 → 4,12 → 5,14 ms/paso. Se queda en 3.
  Revisado 19-11 lo demás de la franja: (a) HISTÉRESIS: ya no re-siembra (1-2 colocaciones por corrida: la de inicio y un
  ensanche a los 10 s); (b) los +0,15-0,21 m de "lazo del nivel" de los autotest eran las SOLITARIAS forzadas (llevan volumen y
  remontan; vuelve a ±0,02 m ~25 s después) — no es un fallo; (c) ORIENTACIÓN: el flujo solo se medía con la franja activa,
  así que valía 0 al colocarla → ahora se mide desde el arranque y como covarianza ⟨η'u'⟩ de las COLUMNAS (la cota dibujada
  lleva la escalera, sin velocidad: sin correlación). En calma a 1 m de calado las columnas dan ~5e-7 m²/s (umbral 1e-4):
  manda la pendiente, como debe. Sin comprobar con oleaje de verdad.
- [ ] **19-11 TIRA EN EL BORDE entre la fina y la gruesa** (Andoni, en el juego, las dos: franja y parche del cuerpo). CAUSA (código):
  el dibujo fundía los últimos 2 m con el REPOSO fijo de la siembra (`uEdge.y` = `m_depthM`), y el agua gruesa se corta en seco en el
  rectángulo (`terrain_node_water.frag`, discard) a SU altura → escalón del tamaño de la ola de fuera (+ la marea desde la siembra),
  por el que se veía el fondo. La física ya fundía con lo de fuera (`publishOwner`): se nadaba una y se veía otra. HECHO: el borde
  suave de `iso_mesh.vert` (genérico) se funde con una REJILLA de alturas (`IsoSurface::DrawUBO::edgeField/edgeDims`, SSBO binding 5);
  `LiquidPatch::updateEdgeGrid` la llena cada frame con `sampleWaterLevelOutsideOwner` cada 1 m en la banda del perímetro de toda la
  zona (copias incluidas). `water_surface.frag` con el bloque entero (GL no enlazaba con uno más corto). Tests: `ApicFluidEdgeDraw`
  (VK y GL: filas de agua 108 con la rejilla frente a 111 esperadas; sin ella 122/125) y `ApicFluidEdgeCover` (el campo llega a sus
  bordes: 0 nodos hundidos). SIN MEDIR: el coste de CPU (~450 consultas/frame la franja con copias, ~50 el parche; sale en la línea
  de diagnóstico "borde con lo de fuera X ms CPU" con `HARUKA_DIAG=1`) y cómo se ve. Con 1 m de rejilla la ola corta de fuera (la
  escalera, λ 1-3 m) se suaviza: puede quedar algo de escalón con ella.
- [x] **19-11 EL PARCHE DEL CUERPO** (Andoni: "una sola agua fina, sin más ms"): un cuerpo que no cabe en la franja (diámetro >
  ancho/3) la REFORMA en un parche cuadrado NO periódico centrado en él, con las mismas celdas, sin copias y con el mar por los cuatro
  bordes (`LiquidPatch::kBodyLeaveS` 3 s para volver a la franja, recoloca a ¼ del lado; `HARUKA_LIQUID_BODY=0` A/B). Test
  `ApicFluidBodyInStrip` 7 OK: proa 9,8 cm / estela 0,019 frente a 7,1 / 0,025 en agua ancha; contraprueba la franja de 1,08 m
  estela 0,067. En el juego (autotest, jugador de pie en 1 m): entra solo ("PARCHE DEL CUERPO 6,4 x 6,4 m", 1 esfera), nivel ±6 mm
  sin hundirse, líquido 5,7-6,0 ms GPU y frame 22,2 ms frente a 22,3 con la franja (mismo binario, seguidas). La sonda de burbujas ya
  vale para el parche abierto (`nz + 1`) y descuenta el interior de los cuerpos (111 → 2). Sin mirar aún cómo se ve.
- [ ] **16-11 El personaje y los objetos NO deforman el agua fina** (Andoni): ni ola de proa, ni estela, ni hundimiento.
  - Columnas y HOS no reciben cuerpos (solo `LiquidPatch` lee `getBodies`).
  - La franja 3D solo coge cuerpos de diámetro ≤ un tercio de su ancho (`LiquidPatch.cpp:341`). A 5 ms mide ~1-1,6 m, así
    que el jugador (~1 m) queda fuera: se quitó el 15-11 porque taponaba la franja periódica y salía una lámina vertical.
  - Falta: los cuerpos como presión/volumen desplazado en las columnas (la misma agua que se dibuja y se nada), y en la
    franja un ancho propio alrededor del cuerpo. Primero un test que lo acote (estela y ola de proa medidas).
  - 19-11 TEST `ApicFluidBodyInStrip` (GPU; `APIC_BODY_NZ`): esfera r 0,4 m medio hundida a 1,4 m/s, celda 0,12 m, 1 m de agua, frente
    a un tanque ancho de referencia (proa 7,0 cm, estela rms 0,025 m). Franja periódica de 0,96 m: proa 9,7 · estela 0,086 · sube
    14 cm (FALLA estela y lámina) · 1,08 m: 8,2 · 0,069 (FALLA estela) · 2,04 m (la ensanchada del juego): 10,4 · 0,043 (pasa) ·
    4,08 m: 9,0 · 0,022 (pasa). En física basta ancho ≥ ~2,5 diámetros (hoy se excluye por encima de ancho/3). PERO la franja se
    DIBUJA repetida (16 copias por lado): la estela saldría en cada copia (jugadores fantasma cada 1-2 m) → decisión de diseño.
- [ ] **16-11 Nudos / cordones en la franja 3D** (burbujas falsas): huecos de muestreo dentro del agua que `P_MARK` tomaba
  por aire y se dibujaban (`ApicFluidMatchesSea`: hasta 86 nodos). ARREGLADO EN EL BANCO con el REMUESTREO en lazo cerrado
  (`ApicFluid::Config::resample`, de serie): añade donde faltan, quita donde sobran (nunca junto al aire ni a un sólido) y un
  PI mueve el umbral de quitar para que el interior tenga sus 8 por celda. `MatchesSea` 7 OK: 0 burbujas, ola 12 %, +3,6 %
  de partículas. 17-11 VISTO EN EL JUEGO (`Survival/tools/autotest_burbujas.py`, `HARUKA_LIQUID_BUBBLES=1`): con remuestreo
  0 burbujas en 33 ventanas; sin él crecen con el tiempo (máx 25). `FollowsSea` saca 1 celda suelta en la física
  (0 en el dibujo). Siguiente idea (Andoni): número de partículas DINÁMICO (cada una con su volumen; partir y juntar).
- [ ] **17-11 Manchas claras en línea en la franja = ESPUMA FALSA** (no burbujas): la ROCIADA de la aireación contaba la piel de
  cualquier superficie que se mueve. Arreglado: rociada solo si ninguna vecina es agua (`apic_fluid.comp`); test nuevo
  `ApicFluidCalmFoam` (ola que no rompe: 0 columnas de espuma, antes 76; rompiente: 0 antes del vuelco, 36 después). En el
  juego: de 10-20 columnas fijas a 0-4. Margen justo: la aireación en calma llega a 0,25-0,30 (se pinta desde 0,30). El pico de ~60-190 columnas a los ~35-50 s era la franja sembrada ANTES del arranque del agua (×40 durante 360 s de
  agua): recibía el oleaje llegando como un escalón (+0,28 m). Arreglado: `TerrestrialPlanet::waterAtPace()` y la franja no se
  siembra hasta entonces. En el juego, 25 ventanas con ola de fuera 0,04-0,18 m: espuma máx 4 columnas (media 0,1), burbujas
  máx 14 en una ventana (media 0,1). Además 5-6 columnas secas fijas sin explicar.
- [ ] **17-11 SALTO ENTRE AGUA FINA Y GRUESA (Andoni: "mucha diferencia, 0,3-0,5 m")**: la franja 3D (APIC) y el agua de
  fuera (columnas/mar abierto) no casan en cota. Lo que ya mide el juego (`[Liquido] casa con el mar de fuera`, 64 puntos de su
  zona): con ola de fuera rms 0,1-0,2 m, diferencia rms 0,08-0,14 m y MÁX 0,25-0,36 m; en calma 0,02-0,05. Falta: medirlo en el
  BORDE (donde se ven las dos a la vez, no solo dentro), un test que lo acote (la franja junto al agua que la alimenta: salto
  en el borde ≤ x % de la ola) y la causa (desfase de la ola dentro, fondo falso, lazo del nivel, la orientación).
  MEDIDO 17-11 (franja 37 × 1 m, 16 copias por lado, ola de fuera rms 0,07-0,15 m): la ola PROPIA es la MITAD (rms 0,02-0,08 m)
  y casi SIN CORRELACIÓN con la de fuera (−0,27…0,68, típico 0,1-0,3); diferencia rms ≈ la ola de fuera, media +2…+7 cm.
  No crece hacia los lados de través. Lectura: una franja de 1 m periódica y repetida solo puede tener crestas rectas
  idénticas en toda su zona (31,7 m), y el mar de fuera es de crestas cortas (mar de fondo con dispersión + mar de viento):
  la zona entera no puede casar. DECIDIDO (Andoni 17-11): "deja el salto entre fino y grueso, el objetivo es solo fino" — no se
  arregla fundiendo ni recortando la franja; se va hacia que el agua fina sea la única (más ancha/barata hasta cubrir lo visible).
- [ ] **17-11 Rociada con margen**: la gota suelta solo airea si va deprisa (`ApicFluid::Config::aerationSprayV`, agua 1 m/s;
  ruido de una ola que no rompe ≤ 0,4 m/s, rompiente 5-7 m/s). `ApicFluidCalmFoam` 27 OK: aireación 0,00 sin romper (antes
  0,25-0,35), rompiente 0 espuma antes del vuelco / ~30 después, 0 burbujas y 0 secas también con las dos franjas del juego
  (lecho en rampa). En el juego (`autotest_burbujas.py`, `HARUKA_LIQUID_BUBBLES=2` dice DÓNDE): sin cuerpos en la franja;
  burbujas en los EXTREMOS (i 0-1, la banda de entrada, con las solitarias de `liquido ola`; y el último nodo, el de tierra) y,
  con la solitaria de 0,8 m (H/h ~0,5), 38 burbujas / 53 espuma / 51 secas en el interior durante ~5 s (¿rotura de verdad?).
  Test de los extremos hecho: solitaria H/h 0,4 por la banda, y la entrada COMO EL JUEGO (cada 1 m, sin w, las dos puntas):
  0 burbujas antes del vuelco y 0 con mar natural → las del borde en el juego solo salen forzando solitarias de 0,3-0,8 m en
  ~1,3 m de agua. ABIERTO: un nodo-burbuja suelto (campo 0,43-0,50, 2 celdas bajo la cima) en ~1 de 3 ejecuciones de
  `ApicFluidCalmFoam` (el test exige 0 y falla a veces): `P_EMIT` rellena por debajo de 4/8 = el umbral del dibujo. Subirlo a
  "< 5/8 hasta 6/8" EMPEORA (`MatchesSea` +15,8 % partículas, cresta 1,41 a; `SeaTile` rebrota): revertido. Idea: que el
  umbral de añadir lo mueva también el lazo PI (como el de quitar), no un número fijo. 17-11 probado "una más por paso si
  un nodo de la celda < 0,6": PEOR (burbujas en el caso de 20 cm 3 de 3, rompiente 6-8): revertido. Lo que se añade lo quita
  el lazo en otro sitio; el siguiente intento tendría que ser el número dinámico de partículas (cada una con su volumen). Falta decidir si lo de 0,8 m es físico.
- [x] **17-11 VULKAN: `ApicFluid::readField` devolvía el campo de la lectura ANTERIOR** (la primera, vacía): copiaba con
  `Device::copyBuffer` (`submitOneShot`, sale en el acto, antes que el `buildField` del mismo frame). Ahora `Context::copyBuffer`
  grabado en el frame. `ApicFluidCalmFoam` prohíbe lecturas vacías (0 de 120); `MatchesSea` 7 OK (rms 13 %). Los tests que
  usaban `readField` medían con una lectura de retraso. Con el campo a su hora, la rompiente dio UNA vez burbujas antes del
  vuelco (otra ejecución 0): el mismo nodo suelto del remuestreo, o el campo adelanta al detector de vuelco (partículas).
- [x] **17-11 La solitaria de 0,8 m del juego ROMPE de verdad** (`ApicFluidGameSolitary`, geometría y solitaria del juego):
  0,3 y 0,5 m no vuelcan, 0,8 m vuelca en x 24,3 m con 0,86 m de agua, como Grilli (H/h ~1,05 con S0 0,034).
- [x] **17-11 MAR DE FONDO CONTADO DOS VECES al doblar el trozo** (la "mitad de ola" con el doblado de una era lo correcto):
  `initSwellModes` comparaba modo a modo y, tras doblar (la energía de antes en 1 de cada 4 modos), llenaba los vacíos: +75 % del
  objetivo por doblez; el estado acababa con ×1,6 de Hs y la costa recibía ×2,3 de energía. Ahora por CASILLA del espectro
  (f, θ): pone lo que falta. `swell_forcing` (nuevo: 2 dobleces +9/+8 %, antes +32/+55 %); `OpenSeaStartup` de una 1,06 (antes
  1,58); en el juego Hs del estado 0,77-0,81 m (llega 0,78). De uno en uno aún 1,46 (cerrado 19-11, ver "Arranque del mar abierto").
- [ ] **17-11 COSTE DE LA FRANJA, por fases** (`ApicFluidCost`, 37×1 m = 52 k celdas, 200 k partículas): 3,48 ms/paso =
  presión 1,29 (40 it; 20 it = 0,67) · partículas→rejilla+marcar+remuestreo 1,11 · proyectar+rejilla→partículas 0,78 · campo
  dibujado 0,31 (vuelve a repartir las partículas en los nodos, como ya hizo el paso). LINEAL con el ancho (~60 ns/celda: 15 m
  de ancho = 49 ms): no es coste de lanzar pases. Palancas por elegir (Andoni): presión (multigrid / menos iteraciones con
  precisión medida), los splats de partículas (atómicos: 81+27 por partícula y paso; agrupar en memoria compartida), reusar
  la densidad del paso para el campo, fp16, número dinámico de partículas.
- [x] **19-11 GPU bajo ASan + UBSan** (`build-asan/haruka_tests_rhi vk`, 105 tests, 27 min; sin `stdbuf`: su LD_PRELOAD tumba
  ASan): 0 errores de ASan/UBSan en el motor; solo 512 bytes de fuga dentro del driver (`vkEnumeratePhysicalDevices`, Mesa). Los 21
  checks en rojo fallan IGUAL en la build normal: nubes (`CloudHighLayers` 5, `CloudMarchConvergence` 2, `CloudPassOrbit` 2,
  `CloudMotionFrames` 1, `CloudShape3D` 1 — SIN APUNTAR antes: revisar), líquido conocidos (`Verify` 2, `Channel` 1, `FroudeDebug`
  1, `GameLevel` olas, `CalmFoam` 2 solo bajo ASan). Log `build/crashlogs/asan_gpu_vk_1911.log`.
- [ ] **17-11 SANITIZADORES (ASan + UBSan), suite de CPU PARADA a medias** (grupo 17/22, test 47/63 `columns_cost_awake`; ~1
  min/test con sanitizadores). Cómo: `cmake -B build-asan -DHARUKA_SANITIZE="address,null,nonnull-attribute,returns-nonnull-attribute,
  bounds,alignment,bool,enum,float-cast-overflow,integer-divide-by-zero,object-size,return,shift,signed-integer-overflow,
  unreachable,vla-bound"` (sin `vptr`: Jolt va sin RTTI y no enlaza) y ejecutar con `LD_PRELOAD=/usr/lib64/libasan.so.8
  ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1` (el runtime tiene que cargar el primero). Log:
  `build/crashlogs/asan_cpu_1117.log`. Hasta ahí: ASan 0 errores (ni nulos ni fuera de rango ni uso tras liberar). UBSan 62:
  - desbordamiento de `int` con signo en hashes (comportamiento indefinido; hoy da la vuelta): `Tools/ProcGraph/ProcNoise.h:176`
    (×~45) y `:29`, `World/Terrain/BakeUtil.h:62`, `Tools/ProcGraph/TreeMesh.h:259`, `ProcOrganic.h:63/130` → hacerlos en `uint32_t`.
  - `World/WeatherSystem.cpp:419`: `(uint32_t)(m_time * 0.35)` con hora NEGATIVA (−30240): conversión indefinida → resultado
    según máquina (racha distinta en otra CPU/compilador). Hacerlo con `int64_t` y luego a `uint32_t`.
  **18-11 ARREGLADO**: hashes en `uint32_t` (mismos bits: ProcNoise, BakeUtil, PlanetGeology/PlanetFields — éstos no
  salían aún —, semillas `m_seed + entrada` con vuelta) y la racha con `int64_t(floor(...))`. Re-pasada (log
  `build/crashlogs/asan_cpu_1118.log`): ProcGraph y World con 0 errores. Corriendo: Terrain, Physics/Fluid … Network.
  Re-pasada completa (ProcGraph, World, Terrain, Fluid, Machine, Construction, Prefab, Ports, Network): 0 errores de
  ASan/UBSan; solo fallos de TIEMPO en Fluid (columns_cost_awake ×3, columns_lod_loop) por ir lento. ⚠️ Network ABORTABA:
  ODR de Jolt (`Factory::sInstance`) entre `libharuka_rules.so` y el ejecutable — el módulo exportaba 5074 símbolos (4777
  de Jolt, que lleva dentro estático como el motor). ARREGLADO: solo exporta su ABI (`HARUKA_RULES_API`), visibilidad
  hidden + `--exclude-libs,ALL` (11 símbolos); Network 106 OK normal y con sanitizadores.
  Falta: los tests de GPU (`build-asan/haruka_tests_rhi vk <Test>`).
- [ ] **19-11 PUNTO 8: PARTÍCULAS CON MASA (partir y juntar)** (idea de Andoni). Test `ApicFluidMassConserved` (tanque CERRADO con
  olas, 60 s): el remuestreo de serie PIERDE 5,4 % del agua (añade 8 900, quita 12 300). HECHO: (1) la masa en `x.w` (1 nominal, 0
  muerta), todo pesa por ella (P2G, splat, SDF), `uCellU` = número (16 bits altos) | masa en 1/16 (bajos): con masa 1, IDÉNTICO bit a
  bit al shader anterior (`APIC_P2G_DUMP`, mismo fichero). (2) `Config::resampleConserve` (`APIC_RESAMPLE=c`, modo 8): `P_SPLIT`
  PARTE en dos mitades donde hay pocas partículas y MUDA una a la vecina de dentro con poca masa; `P_THIN` (4 colores) JUNTA la víctima
  (masa ≤ 1) con otra de su celda. Masa 0,25-2 (con tope 4: nodos de burbuja en el dibujo). Resultado: agua 61 835 → 61 835 exacto,
  0 burbujas (rejilla y dibujo), partículas −15 % (52 000: el apiñado se junta). APAGADO de serie hasta pasar `GameLevel` y la
  regresión con él. Siguiente: más partículas ligeras donde hace falta detalle (superficie, rotura) y pesadas en el fondo.
  CON ÉL (`APIC_RESAMPLE=c`): `GameLevel` 6/6 (peor 0,4/1,7/1,6 cm, la ganancia nunca se satura, partículas −4 %) — arregla el
  hundimiento con olas. Regresión: 10/13 en verde (SeaTile, FollowsSea, Body, GameSolitary, Rollo, SortIntegrity, BodyInStrip,
  EdgeCover, Breaker, Still); FALLAN `CalmFoam` 4 (37×1 m con mar de fondo de 20 cm: espuma y nodos de burbuja dibujados),
  `MatchesSea` 1 (nodos de burbuja dibujados; partículas +1,86 %) y `ColumnInflow` 1 (rompe en otro tramo que con la pala).
  Siguiente: dónde salen esos nodos (¿partículas ligeras de 0,25 en la superficie? partir/mudar solo mira "sin aire al lado").
  **20-11** (todo en modo 8, el de serie igual): (a) la COMPRESIÓN media iba sin corregir (banda muerta `densityBand` 3 % por celda:
  +2,8 → +3,9 % en las hondas) y el lazo del nivel la tapaba METIENDO agua (+2 %) → `uDeep` (densidad media de las celdas hondas,
  en la GPU) se corrige entera, la banda solo sobre lo que se aparta de ella; `densityGain` fija `compressionGain` 0,01
  (`APIC_COMP_GAIN`). (b) Juntar CONSERVA EL MOMENTO (v, C, aireación por masa; índice de la víctima en `uSdfAcc`, su masa en
  `cu.w`). (c) Los permisos de devolver lo creado al tapar huecos van en MASA (1/MQ): contando partículas se devolvía menos
  (víctimas de 0,25-1) → `MassConserved` +0,00 %. (d) Borde en DOS SENTIDOS, sub-celda (G2P quita lo que queda por encima del
  mar en la columna del borde; `P_EMIT` llena la fracción bajo el mar): sin efecto medible, se queda por simetría. (e) LA
  VÁLVULA DEL BORDE: el nivel lo lleva el agua que entra/sale por el borde (`valveSpeed` = ritmo de `LevelLoop` · área del
  parche / área mojada del borde `uDeep.w`), no partículas creadas dentro: el borde solo de meter reponía lo que el lazo quitaba
  (el transporte de Stokes de la ola, ⟨ηu⟩/h ≈ 0,036 m/s con a 0,2 m) — una bomba con corriente media que crecía la ola. PI
  `valveTauS` 5 / `valveTiS` 20 s (`APIC_VALVE_TAU/TI`; 20/80 llegaba tarde). Solo en la CARA del borde, lo que entra y la
  celda de fuera de la banda de Jacobsen (en toda la banda = corriente de 5,5 m en cada extremo: espuma 5 de 5).
  `CalmFoam` ahora ESTADÍSTICO en los dos casos marginales (37×1 m, mar de fondo 20 cm: H 0,4 m a 0,6 m de fondo, al borde de
  romper; 5 ejecuciones, `APIC_FOAM_REPEATS`): de serie 1/5 con espuma, mediana 0,06; conserve con válvula 0/5, mediana 0,02.
  Con `c` (log `build/crashlogs/c12_*`): `MassConserved` 3/3, `ColumnInflow` 4/4, `CalmFoam` 47/48. ABIERTO: rompiente con 12
  nodos de burbuja ANTES del vuelco; `MatchesSea` cresta 1,32 a (> 1,25) y 6 nodos dibujados; `GameLevel` "como el juego" −2,1
  cm a los 160 s con la válvula solo en la cara (probando: también en la celda de fuera de la banda). Diagnósticos nuevos:
  `APIC_FOAM_CASE/WHEN/LEVEL/RETURN`, `APIC_MATCH_DIAG`, `APIC_MASS_ONLY`. EN CURSO: masa ADAPTATIVA (`kDeepCount` 2,
  `kMaxMassDeep` 4 en lo hondo tranquilo por física — a > 3 celdas de la superficie, sin cizalla ni aireación; ligeras arriba).
- [x] **19-11 `splat` y `sdfSplat` en memoria compartida** (como el P2G del 18-11; `APIC_SPLAT_GLOBAL=1` A/B): bit a bit lo mismo
  (`ApicFluidP2GExact` cambia los tres a la vez: 0 distintas). Máquina libre, `ApicFluidCost` pase a pase: splat 0,169 → 0,064 ms,
  sdfSplat 0,145 → 0,137 (casi nada: muchas de sus 27 celdas se descartan por distancia; el cuello no eran los atomics); paso 37×1 m
  2,54 → 2,42 ms, 37×15 m 33,9 → 32,1.
- [ ] **18-11 PUNTO 3: COSTE DEL LÍQUIDO FINO, pase a pase** (`APIC_PASS_SCOPES=1` + `ApicFluidCost` imprime "por pase"). En
  37×1 m lo caro son los pases POR PARTÍCULA (~200 k): g2p 0,84 · p2g 0,58 · splat 0,56 · sdfSplat 0,14 ms; los de celda, nada.
  - HECHO: el splat del campo suave, UNA vez por paso (al final; el emisor y el remuestreo suman/restan lo suyo con
    `splatParticle`, enteros: el mismo campo) en vez de dos (paso + `buildField`): 3,59 → 3,26 ms (−9 %), 37×3,8 m 13,6 →
    12,2. `APIC_SPLAT_OLD=1` = A/B. ⚠️ Estos tests NO son deterministas de una pasada a otra (el emisor reparte huecos con
    atómicos): GameSolitary vuelca en 24,3 o 24,8 m también con el código viejo.
  - HECHO: ORDEN POR CELDA cada `Config::sortEvery` (30) pasos, `Renderer::GpuCellSort` + `cell_sort.comp` (genérico) y
    `P_FREE_REBUILD`. BARAJADAS (lo que deja el tiempo en el juego; `APIC_SHUFFLE=1`) el paso costaba +50 % (37×1 m 3,25 →
    4,87) y el doble en 37×3,8 m (12,2 → 25,8); ordenando, 3,29 / 12,30. Test `ApicFluidSortIntegrity` (no duplica ni
    pierde, y la pila de libres = exactamente los muertos).
  - HECHO: QUÉ QUITA EL REMUESTREO. Quitaba "la primera que llegaba" a su contador (= la de índice más bajo de la celda):
    dependía del ORDEN EN MEMORIA, y ordenando `MatchesSea` acababa con +10 % de partículas (sin orden +3,4 %). Ahora dos
    pases (elige / quita) por una clave: de serie la que MÁS se aparta del flujo de su celda (el ruido FLIP más destacado).
    Medido: deriva +1,87 % con y sin orden; `SeaTile` energía a 500 pasos 3,1-3,4 % (como antes; al azar 1,9 %, la más
    cercana al flujo 1,0 %). A/B `APIC_THIN_FLOW` = 0 azar · 1 cercana · 2 lejana (de serie).
  - HECHO: G2P en un recorrido (`g2pComponentFlip`): 0,84 → 0,44 ms.
  - HECHO: P2G EN MEMORIA COMPARTIDA por grupo (caja ≤ 1024 nodos; si no, global): 0,58 → 0,19 ms (37×1 m), 10,3 → 3,0
    (37×15 m). EXACTO bit a bit (`ApicFluidP2GExact`, tras 120 pasos con orden), gracias a `p2gNode` con `precise`: sin eso
    el compilador contraía en FMA distinto en cada camino y el `round` cambiaba. A/B `APIC_P2G_GLOBAL=1`.
  - TOTAL `ApicFluidCost` (GS 40): 37×1 m 3,64 → 2,51 ms (−31 %); 37×3,8 m 13,8 → 9,0; 37×15 m 52,9 → 33,9. Con el MGPCG
    del juego la presión baja aún ~0,3 ms (y mucho más en las anchas).
  - ARREGLADO (de antes): el remuestreo que AÑADE ponía la partícula en `(celda + hash31)·dx` con `hash31` en [−1, 1): la
    mitad caían FUERA de su celda. Ahora `·0,5 + 0,5`. (No era la causa del +10 %.)
  - Siguiente posible: el mismo truco de memoria compartida para `splat` (0,17) y `sdfSplat` (0,14); la presión es ya lo
    más caro (MGPCG ~1 ms en 37×1 m).
- [x] **18-11 GL: la lista de "defectos de driver"** — 19-11: la LISTA estaba bien (las 4 entradas de AMD+GL se siguen usando en
  `GpuFp64` y `FrameDrawnVsBaked`: el driver aún degrada la raíz en doble). Los FAIL eran de la COMPROBACIÓN: con un filtro (un test
  suelto) daba por "no usadas" las entradas de tests que no corrieron. Ahora solo revisa las de los tests que empezaron (`g_begun`).
- [ ] **17-11 Iteraciones de presión** (`APIC_PRESS_IT`, A/B): 40 → 20 = −0,62 ms/paso (−18 %) con la misma ola (MatchesSea
  13 %), la misma rompiente (GameSolitary, Rollo ±1 %), pero `SeaTile` arranca con +13 % de energía (menos incompresible); 10
  it +77 %.
  **18-11 MEDIDO EL RESIDUO** (`ApicFluid::Config::measureResidual` + `readPressureResidual`, pase `P_RESID` con reducción en
  memoria compartida; test GPU `ApicFluidPressureResidual`, en fracción de VOLUMEN por paso = divergencia que queda · dt):
  con 40 it la franja con la solitaria de 0,8 m deja de media 1e-5 mientras la ola ENTRA (t 1,6-4 s, el modo largo) y 1e-6
  en calma/rompiendo; el azulejo de partida 3,7e-6 (con 20 it, 3e-5: el +13 % de energía). Cada iteración ~0,034 ms; el
  residuo cae solo ×e cada ~18 it (= teoría de SOR con ω 1,7 para el modo vertical de un fondo de 5-11 celdas con la
  superficie libre encima).
  - LAZO CERRADO hecho (`Config::pressureTolPerS` + min/max, lectura asíncrona con anillo de fences, APAGADO por defecto):
    a igual precisión NO ahorra, reparte (1e-4/s: 35 it en calma, 66 cuando entra la ola; el azulejo llega tarde a los
    transitorios, residuo 4× el de 40 fijas). Útil como criterio de parada cuando haya un solver que converja deprisa.
  - ω (`APIC_SOR` en el test): 1,8 a 40 it baja el residuo 2-3,7×, pero a 20 it empeora el azulejo; ≥ 1,85 se rompe. A igual
    precisión que 1,7/40 → 1,75/36 = −0,14 ms (3 %): no se cambia (habría que revalidar todas las olas por eso).
  - **MULTIGRID HECHO (18-11)**: `Renderer/GpuGridMultigrid` + `grid_multigrid.comp`, GENÉRICO (esténcil de 7 puntos
    simétrico; el APIC solo exporta/importa el nivel 0: `P_MG_EXPORT`/`P_MG_IMPORT`, SSBO 19 = el 16.º, tope de GL).
    Niveles por GALERKIN con agregados 2×2×2 (la superficie con θ y los sólidos bajan solos), cola del V-ciclo en un grupo,
    y MGPCG (CG precondicionado con el V-ciclo, todo en la GPU). Test GPU `GridMultigrid` (Poisson con superficie a θ,
    gotas, periódica: ×5-8 por ciclo hasta el suelo de float, GL y VK). Lo medido por el camino:
    · V-ciclo solo con P constante a trozos: necesita sobrecorrección α, y la buena depende del agua (1,8: el azulejo bien,
      la franja REVIENTA bajo la superficie al romper; 1,4 al revés) → MGPCG (la α deja de mandar).
    · El coste no era la latencia de los niveles pequeños sino 64 vueltas en el más grueso (= barreras) y que cada hilo
      sumara las ~400 parciales: con 4 vueltas y un pase de reducción, una vuelta de MGPCG ~0,26 ms (era 0,65).
    · MGPCG 3 + GS 4 frente a GS 40 (`ApicFluidPressureResidual`): franja con ola entrando residuo medio 10×, peor 20×
      mejor; rompiendo ≈/2,5× mejor; azulejo medio mejor, "medio de los peores" 1,9× peor; −0,4 ms/paso (−9..12 %, medido
      con la CPU ocupada por los sanitizadores: repetir con la máquina libre). `APIC_MG=<vueltas>` (+ `APIC_PRESS_IT`)
      lo fuerza en todo el líquido; `Config::pressureMgCycles` (0 por defecto: aún sin activar).
    · VALIDADO y ACTIVADO en `LiquidPatch` (MGPCG 3 + GS 4): Still, GameSolitary (mismo vuelco, x 24,8 m t 7,1 s),
      MatchesSea, Rollo (20 m: vuelco +4,7 % frente a +6,4 %; 8,2 s de GPU frente a 10,9), SeaTile (misma energía) iguales.
      CalmFoam falla por UNA burbuja suelta en 2 de 3 pasadas CON LOS DOS solvers (el fallo intermitente de siempre).
      Máquina libre (`ApicFluidCost`, dos pasadas idénticas): presión 1,33 → 1,02 ms en 37×1 m (paso 3,64 → 3,35);
      37×3,8 m 3,89 → 2,58; 37×15 m 14,3 → 5,0 (paso 53 → 44 ms): ESCALA con el ancho. En el juego (autotest_burbujas,
      A/B con `APIC_MG=0 APIC_PRESS_IT=40`): dentro del ruido, sin NaN. Siguiente posible: `pressureTolPerS` para parar
      las vueltas cuando sobren.
- [x] **17-11 Arranque del mar abierto** (test nuevo `OpenSeaStartup`, GPU, bakes del juego, arranque en calma como en el
  spawn): el trozo se dobla DE UNA las veces que pide el mar de fondo (`HARUKA_SEA_DOUBLE_AT_ONCE=0` = de uno en uno): le cabe
  al llegar (+0 s frente a +12 s de mar; en el juego el agua al día a +41 s frente a +63). Un cuelgue de GPU en el juego (19:08,
  `ring gfx timeout`) no se reprodujo: 4 pasadas del test (520 s de mar) y el juego con validación, 0 VUID, 0 cuelgues.
  ABIERTO: (1) el estado tiene ×1,6 del mar de fondo que cabe (cada rehecho lo vuelve a poner encima; en el juego Hs 1,67
  frente a 0,78) — el test lo deja en rojo; (2) de una, la regla de crecer (16 olas de pico en malla 256) sigue doblando hasta
  6,7 km, por encima de `kSwellMaxL`.
  CERRADO 19-11: (2) la regla de crecer decide "manda el mar de fondo" por VARIANZA (su (Hs/4)² ≥ ½ de la del estado), no por
  pico: el modo más alto de la malla cae a ola más larga que λp (E(kx,ky) = E(k,θ)/k, y ruido: 155-232 m para λp 107) → de una el
  trozo se queda en 835 m (antes 6681), Hs junto a la cámara 1,01 m (llega 1,04; antes 0,90). (1) `initSwellModes` llenaba por
  casilla aunque en TOTAL ya sobrara (un modo de malla gruesa ocupa más espectro que una casilla; log por rehecho: tenía 1,11,
  cabe 1,02, tras llenar 1,41) → ahora lo puesto en total no pasa de lo que falta en total. De uno en uno estado/cabe 1,46 → 0,97;
  `OpenSeaStartup` 6/6 en los dos modos, `swell_forcing` 10/10. Cada rehecho loguea cabe/tenía/tiene.
- [x] **16-11 `ApicFluidSeaTile` reescrito**: con remuestreo pasa; sin él FALLA (la energía rebrota ~100× sin forzado: relieve de
  partículas apiñadas, no ola). Antes pasaba midiendo ese artefacto.
- [ ] **16-11 Calidad del agua "Reference"** (`HARUKA_WATER_QUALITY=4`): columnas finas en todo lo visible, ×30 de
  presupuesto, tope 3000 teselas. Falta la partida que mida cuánto gasta y cómo se ve.
  MEDIDO 19-11 (autotest de la costa de 1 m, `HARUKA_MAX_FPS=0`, seguidas con el mismo binario, jugador en el agua → parche del
  cuerpo): High (2) frame 19,3 ms · columnas 537 teselas, 5,65 ms/frame de 6 · GPU columnas 3,5 ms · líquido 3,7 ms. Reference (4)
  frame 24,7 ms (+5,4) · 672 teselas (tope 3000 lejos), 13,1 ms/frame de 120 (no llega a su presupuesto: detalle 11,7, lo que hay a
  la vista ya está en su celda más fina) · GPU columnas 8,8 ms (no hidrostático 5,7) · líquido 8,4 ms con el doble de celdas (118 k).
  Falta cómo se ve (capturas).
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
- [x] **14-11 artefactos del agua** (zigzag, grietas, plano cerca, poca definición): `OpenSea::colOwn` por PUNTO
  (fondo + celda de cada muestra de la vista), cosido de T + faldones, el shader ya no multiplica el téxel por la
  zancada (dibujaba s× más grueso), mar abierto a 2 ms (N256). Frame 18,7 → ~21 ms. Abierto: cerca faltan ondas
  cortas con 3 m/s (la escalera).
- [x] **14-11 nodos lejanos con el agua VIEJA**: las vistas nuevas de `PlanetWater::view` se morían de hambre detrás de
  los refrescos (todo el presupuesto); ahora las que faltan van primero (reserva de lazo cerrado). En el juego a 200 m: 0.
- [x] **Quitar lo escrito (punto 7), 14-11**: borrados `OceanWave.h`, `ocean_wave.glsl`, la trepada, el rizo por píxel,
  la espuma escrita, la franja de rompiente del renderer y sus tests (CPU y GPU). Queda `World/Water/SeaState.h`
  (marea, reloj, `OceanState` = la cota). Sin vista de columnas el nodo no se dibuja; sin columnas, agua quieta.
- [x] **El FETCH sin consumidor (14-11)**: fuera del bake (`WaterFill`), de las texturas de lagos (R32F), de `Planet` y del
  parche interior.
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
