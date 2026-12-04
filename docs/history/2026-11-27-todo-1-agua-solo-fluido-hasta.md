# (TODO §1) Agua: un solo fluido — hasta el 2026-11-27

- [ ] **20-11 AGUA FINA EN TODAS PARTES (sin columnas)** — decidido con Andoni: el APIC adaptativo sustituye a `WaterColumns`;
  celdas de 12 cm (rompiente, cuerpos, orilla) a 2 m (mar tranquilo), 5 niveles ×2; presupuesto 5 ms de GPU en High (la
  calidad escala desde ahí). Medido: `ApicFluidCost` 37×15 m = 30,6 ms (con masa adaptativa) ≈ 37-42 ns/celda; uniforme a 12 cm
  no cabe ni de lejos. PASO 1 (en curso): VERTICAL + BLOQUES. (a) test `ApicFluidTallCell`: tanque hondo con ola conocida, misma
  ola (altura, fase, energía a 60 s) con celdas altas que uniforme, a una fracción del coste; (b) REJILLA DE CELDAS ALTAS
  restringida (Chentanez y Müller 2011): por columna una banda de N celdas finas alrededor de la superficie (con partículas) y
  UNA celda alta del lecho a la banda (sin partículas, velocidad lineal en vertical); presión y multigrid con su esténcil; la
  banda sigue a la superficie. En mar de 20 m: ~170 → ~17 celdas por columna. (c) BLOQUES dispersos (no guardar aire ni lecho).
  PASO 2: niveles horizontales (12 cm → 2 m) por física (rotura, pendiente, cuerpos, λ local), paso de tiempo por nivel.
  HECHO 20-11 (fase 1a): `Config::tallCellBand` (`APIC_TALL`): suelo de la banda por columna, celdas SOLO REJILLA debajo (sin
  partículas, agua, guardan la velocidad proyectada; `nodeRho`/`deepFill`: la densidad del agua llena, nadie ve el suelo); el
  suelo SE MUEVE (Andoni: "todo tiene que ser móvil"): superficie lenta, sube en `P_ETA`, baja en `P_EMIT` sembrando la fila
  entera (reserva atómica: sembrar a medias vaciaba la banda). `ApicFluidTallCell` (16 m, ola de 8 m, banda 48): ola 3 % en 20 s,
  dibujo dentro del ruido entre dos uniformes, energía 2× mejor (la uniforme amortigua), partículas 8 %; COSTE 59 % — la presión
  y el multigrid recorren todo el array. Descartado: fondo falso bajo la banda (`APIC_TALL_SOLID`, rms 7,4 %). Masa adaptativa
  pesada: sustituida (grumos de densidad → burbujas dibujadas en calma). SIGUIENTE: compactar el dominio de la presión (celda alta
  colapsada, 2 incógnitas por columna; o bloques que no se lanzan). 20-11 PROBADA la celda alta colapsada con UNA presión por
  columna (lecho < 0 = la columna sigue debajo de la rejilla; `P_TALL`, Dirichlet a dx/2 + H/2 para la fila 0; test
  `ApicFluidTallCell` con `APIC_TALL_LAYER=85`): la ola de los primeros segundos igual (rms 5,6 %) pero SE APAGA (energía 0,08 de
  la uniforme a 60 s), coste 68 %. Causa: una sola muestra en el centro (a 5 m) da mal la vertical de la cara de arriba (la
  presión de la ola decae en λ/2π, no lineal en H/2) y la capa 2D no converge con 8 rojo-negro. SIGUIENTE: dos muestras por celda
  alta (Chentanez: arriba, a una celda de la banda, y abajo, lineal) + multigrid 2D para la capa; y con la banda de la fase 1a.
  20-11 HECHAS las DOS MUESTRAS (Galerkin de la columna virtual sobre presión lineal, sumatorios en forma cerrada, 2×2 por columna;
  `APIC_TALL_SWEEPS`). Arreglado el ARRANQUE (presión de la rejilla hidrostática si hay celdas altas: en calma −2 mm, la uniforme
  −8,6) y el relleno con crédito de la fila de abajo. Con ola: los primeros 15-20 s iguales (rms 5,7-6,6 %), pero la ENERGÍA cae
  después (0,03-0,19 de la uniforme a 60 s), peor con más pasadas → pérdida sistemática, no convergencia. SIGUIENTE: la energía en
  el tiempo y las velocidades de la capa; luego multigrid 2D y juntarla con la banda (partículas ~8 %); coste ahora 69 %.
  20-11 RESUELTO lo de la energía: era la MEDIDA (ola estacionaria: su varianza va de máxima a ~0 dos veces por periodo; en un
  instante no dice nada). El test mide ahora la envolvente, el ruido entre dos uniformes, la ola sin el nivel medio, el nivel medio
  y el PERIODO contra Airy. Con la capa convergida (60 pasadas): periodo +0,6 % (uniforme +0,8 %), se hunde menos, energía 0,98,
  dibujo dentro del ruido → igual o mejor; con 4 pasadas no (energía 0,84). Falta solo CONVERGER barato: multigrid 2D de la capa
  (bloque 2×2 por columna con acoplamientos cruzados: no cabe en el esténcil de 7 puntos de `GpuGridMultigrid`).
  20-11 la corrección BAROTRÓPICA (multigrid 2D nx×1×nz de la presión media de cada columna, `P_TALL` 4/5, `APIC_TALL_MG`)
  VACÍA el agua — las cuentas cuadran, falta depurar la integración; APAGADA. De serie 8 pasadas rojo-negro: ola 2,8 %, periodo
  como la uniforme, se hunde menos (−7,8 cm contra −12), energía 1,09, dibujo 27 nodos (el límite depende del ruido entre dos
  uniformes, 6-14: medir con más corridas); coste 71 %. SIGUIENTE: juntar la capa con la banda de la fase 1a (partículas ~8 %).
  20-11 PASO 1 VERTICAL HECHO: capa colapsada + banda móvil juntas, `ApicFluidTallCell` 9/9 (banda 24): ola 1,7 %, periodo como
  la uniforme, se hunde menos, energía 1,02, dibujo dentro del ruido, partículas ~12 %, COSTE 21 % en un tanque ancho (67×64
  columnas: 41,5 → 8,75 ms; en el estrecho manda el coste fijo de los dispatches). La rejilla tiene que llegar a ~λ/2 bajo la
  superficie (con 2,9 m la ola se aparta un 14 %). PENDIENTE: el fondo de la rejilla (techo de la capa) aún es fijo — que se mueva
  y se dimensione por λ ("todo móvil"); depurar el multigrid barotrópico (dominios de km); bloques dispersos; llevarlo a
  `LiquidPatch` (apagado hasta pasar la regresión); paso 2, niveles horizontales.
  20-11 tarde, BLOQUES DISPERSOS del multigrid (máscara por grupo de 128 celdas y nivel, `HARUKA_MG_SPARSE=1`): ARREGLADO — el
  bloque del gradiente conjugado (`op >= OP_PCG_INIT1`) se tragaba OP_MASK_CLEAR/OP_MASK0 (13/14) → máscara del nivel 0 vacía, no
  se suavizaba nada. Ahora `GridMultigrid` 19/19 en VK y GL con residuos IDÉNTICOS ON/OFF (V-ciclo y MGPCG). Pero el ahorro medido
  es nulo (`ApicFluidCost` con `APIC_MG=2`: 35,64 → 35,60 ms, ruido): las celdas d = 0 ya salían al momento y el MG aquí lo pagan
  los dispatches. Sigue APAGADO de serie. Lo que de verdad hace falta para km es NO GUARDAR ni despachar los bloques vacíos
  (memoria + lista de bloques activos), no saltarlos dentro de un dispatch denso.
  20-11 noche, `ApicFluidNested` REHECHO (Andoni: sí al modo que conserva y al test nuevo) → 6/7. Playa de verdad (línea de agua
  ~30 m, solo se fuerza el extremo de mar), z ancho (48), 2 referencias (ruido), 5 estaciones sin media, nivel aparte, los tres en
  modo que conserva + `LevelLoop` del juego. Pasan: feed exacto (contra la CPU), fino MEJOR que el grueso (33 % frente a 61 %; en la
  orilla el grueso queda seco), nivel a +0,3 cm, sin burbujas, COSTE 65 %. Falla "≤ 2× ruido" (ruido 4-6 %, el fino 33 %).
  Medido por qué: (1) EL BORDE estropea la ola, más cuanto más ancha la banda — con la fuente PERFECTA (otra referencia,
  `APIC_NEST_FEEDREF=1`) banda 4 m → 22 %, 1,5 m → 20-22 %, 0,5 m → 9,9 % (de serie ahora 0,5), 0,25 m → 11,5 %. Afecta a TODO
  borde abierto (la franja del juego también: su banda de mar es de metros). (2) El feed daba la u de SUPERFICIE a columnas que la
  ponen igual en toda la columna → ahora la MEDIA (28 → 22 % con fuente perfecta, nivel +1 → +0,4 cm; A/B `APIC_NEST_UMEAN=0`).
  (3) La fuente 3D (`setInflow`) ya admite una fuente CON PAREDES (el grueso): `APIC_NEST_SRC=1`, mismo resultado que columnas; y no
  apaga ya `inRate` (remuestreo/celdas altas). (4) Empezar el fino antes NO ayuda (6,2 m → 39 %, 9,4 → 36 %, 12,5 → 33 %): la ola
  ya sale distinta de la banda de mar del GRUESO (5,5 m a 24 cm). SIGUIENTE: por qué la banda deforma con fuente perfecta
  (hipótesis: se mezcla solo v de la partícula, no su C de APIC; o el objetivo va un paso por delante con el subpaso); luego la
  banda de mar del grueso y la de la franja del juego. Diagnóstico: `APIC_NEST_CSV`, `_BAND`, `_LEVEL=0`, `_T`, `_NZ`, `_X0`,
  `_FEEDREF`, `_SRC`, `_UMEAN`, `_X1`.
  20-11 noche, LA BANDA (por qué deforma con fuente perfecta): (1) con borde de presión (modo 8) la banda lleva la VERTICAL a 0 —
  eso daba la dependencia del ancho: imponiendo la de la fuente (`APIC_BAND_VY=1`) 0,5/1,5/4 m → 11/12/14 % (antes 10/20/22 %).
  Pero en el caso REAL con banda 0,5 m empeora (33,6 % ×2 → 38 % ×2) → de serie sigue a 0; banda estrecha (0,5 m) es el arreglo.
  (2) Sin la presión fantasma (`APIC_NO_GHOST=1`): peor (11,5 → 15,9 %) → se queda. (3) El fino ahora llega a tierra seca (x1 = 37 m,
  `APIC_NEST_X1`; coste 70 %); no era la pared del lavado (27 m sigue en ~29 % con fuente perfecta). Lo que queda con fuente perfecta:
  armónicos +5-10 % de amplitud, fase ±3°, en las hondas 8-9 % (ruido 3 %). Lo que queda en el caso real (34 %) es del GRUESO: a
  0,24 m la ola de 10 cm es sub-celda (a/dx 0,4) y H2/H3 llegan desfasados 25-40° al fino; el fino no lo puede deshacer.
  SIGUIENTE (decidir): criterio físico de dónde puede acabar el grueso (que resuelva la ola: a/dx_grueso, no lineal) y un test donde
  el grueso resuelva la ola en el borde del fino; estrechar la banda de mar de la franja del juego (medir con CalmFoam/GameLevel).

  20-11 NOCHE, LOS 18 PUNTOS DE SEGUIDO (Andoni: "solo compila y después mira": NADA EJECUTADO; todo compila, Survival incluido).
  Opción b (sin columnas, niveles hasta el horizonte) con WaterColumns INTACTO y la ruta nueva APAGADA (`HARUKA_WATER_LEVELS=1`);
  autoridad en red = estado del mar (`PlanetarySystem::setWaterAuthoritySeaState`, la pone la app con DGS conectado).
  Hecho: `LiquidLevels` (criterio por física, planificador, presupuesto, subciclado, alimentación 3D, retorno y siembra con
  `ApicFluid::relaxTo`/`fluid_relax_to.comp`, lazos de nivel, fondo móvil) · `SubcellSea` + `lib/subcell_sea.glsl` (normal del agua)
  · agujeros de dueño y curvatura r²/2R en el dibujo · marea (`setBodyAccel`, `tideAccelAt`) · RHI `dispatchIndirect` + bloques
  dispersos de verdad en el multigrid · determinismo (hashes por posición, `posKey`) · remuestreo que conserva DE SERIE, fuera la
  masa adaptativa y `APIC_TALL_SOLID` · banda de la franja 4 celdas · `LiquidSea` (mundo) · `OpenSea::swellSpectrumAt`.
  Arreglado en la revisión: `shiftGrid` cerraba el frame del juego (graba en el de quien llama; filas en `uPass.z`).
  Tests ESCRITOS sin correr: GPU `ApicFluidCoarseSwell`, `ApicFluidTideTilt`, `ApicFluidDeterministic`, `LiquidLevels3`,
  `LiquidLevelsMove`, `GridMultigridSparse`; CPU `liquid_levels_{criterion,plan,time,budget,curvature}`, `tide_accel`,
  `subcell_sea_complement`. PENDIENTE: correrlos (y la regresión: el remuestreo de serie cambió); cupos atómicos del remuestreo
  (determinismo completo); ríos solo por el borde de la raíz; probar `HARUKA_WATER_LEVELS=1` en el juego.
  20-11 madrugada, CORRIDOS los tests nuevos. CPU 7/7 (4 fallos eran del test: P₃ de la marea, tope de 64 subpasos, peticiones
  pegadas al borde). GPU: `GridMultigridSparse` 4/4 (bit a bit), `ApicFluidTideTilt` 2/2 (−1 %). `ApicFluidDeterministic` FALLA
  (2464/2464 columnas, peor 2,8 cm: los cupos atómicos del remuestreo). `ApicFluidCoarseSwell` 4/8: 2 m periodo +2,1 %, amplitud
  105 %, pero nivel −0,40 m (masa −1,4 %: fuga en el suelo de la banda con el modo que conserva); 8 m periodo +10,8 %, amplitud 64 %,
  nivel −1,9 m → la opción b NO está demostrada a 8 m. `LiquidLevelsMove` 1/3: nace −3,8 cm (asentamiento de lo recién sembrado; el
  criterio de forma hijo = padre está mal planteado: el padre de 0,48 m no resuelve la ola). `LiquidLevels3` 3/6: raíz sola 211 %,
  tres niveles 137 %, raíz −15 cm: la raíz de 0,48 m NO resuelve una ola de 10 cm (por el propio criterio pide ≤ 0,22 m): rehacer el
  test con la raíz resolviendo la ola (Froude ×4: 6 m de fondo, ola de 0,4 m).
  ARREGLADO al correrlos: (1) `P_DIV` comprimía las celdas cuya densidad VE un borde en diagonal/2.ª fila (agua poco honda para la
  celda, suelo de la banda) y el lazo del modo que conserva vaciaba el nivel (−6,8 m → −0,4 m); las solo-rejilla ya no se corrigen;
  la medida de compresión, solo en celdas que no ven bordes. (2) El modo que conserva DE SERIE se VOLVIÓ ATRÁS (`TallCell` 10 → 8;
  con él atrás 10/10, `Still` 5/5, `MassConserved` 3/3); `LiquidLevels` lo pide por nivel. Diagnóstico: `SWELL_GRID`, `SWELL_LOOP`,
  `SWELL_ONLY2`, `MOVE_TRACE`.
  20-11 madrugada, EL ERROR DE PERIODO DE LOS NIVELES GRUESOS, BAJADO (Andoni: "bajar el error", no endurecer a 80 celdas/λ).
  Causa: la superficie que ve la PRESIÓN, φ = (0,5 − ρ)·dx interpolado entre centros, responde NO lineal al movimiento real dentro de la
  celda (a/dx 0,5) → fuerza recuperadora floja. Arreglo: φ = −inversa exacta de la densidad de celda de una superficie plana
  (`densityStepInv`, acumulada de la B-spline media de sus dos filas de nodos), solo en 0,1 < ρ < 0,9 (en las colas su pendiente
  amplificaba ruido). `ApicFluidCoarseSwell` (40 celdas/λ, celdas altas): 2 m +4,3 % → +1,3 %, amplitud 81 %; 8 m +10,8 % → +1,4 %,
  amplitud 80 %. Descartado midiendo: el paso de tiempo, la convergencia de la presión (APIC_MG=10, 60 it), la superficie por distancia
  (+72 %). Con celdas altas, la ganancia de compresión fija del modo que conserva realimentaba la ola (periodos −46 % … +3 %): en
  `LiquidLevels` con celdas altas `compressionGain` = 0 (el nivel lo lleva la válvula del borde). Regresión: Still 5/5, Surface 5/5,
  MassConserved 3/3, TallCell 10/10, MatchesSea 7/7. A/B nuevo `APIC_RK2=1` (avance de segundo orden: periodo +0,5 % mejor,
  hundimiento −30 %; apagado). SIGUE ABIERTO: el nivel en el tanque cerrado (−0,38 a a 2 m, −0,27 a a 8 m): deriva de compresión
  por paso (×8 menor con dt/4); en un nivel abierto la sostendría la válvula — falta un test con borde abierto.
  21-11, `LiquidLevels3` REHECHO (playa ×3 por Froude: la raíz de 0,48 m cumple el criterio en lo hondo; 2.ª referencia = ruido):
  sigue mal (raíz sola 89 %, tres niveles 81 % en lo hondo; 150 ms). Causa medida: la RAÍZ y la referencia GENERAN olas distintas con la
  misma banda. Banco nuevo `ApicFluidWaveMaker` (fondo plano, ola progresiva analítica, forzada en los dos extremos): con banda de 4
  celdas, estacionaria R ≈ 0,3 a TODAS las celdas — la banda de salida RADIA lo que no casa (no es reflexión: llega antes de lo que
  tardaría). ARREGLADO: (1) banda de la raíz de ~2λ (`LiquidLevels::Config::rootBandM`, `LiquidSea` 2·λp); (2) con columnas la banda
  impone la VERTICAL de la fuente (a 0 frenaba la ola: 80 %); (3) a las columnas va la u MEDIA de la columna (con la de superficie,
  +16 % de caudal con kh 0,69) y la vertical de superficie (∂η/∂t; `LiquidSea` del ritmo de la cota). `ApicFluidWaveMaker`: 0,48 m
  89-99 %, 0,24 m 91-100 %, 0,12 m 96-102 %, fases ≤ 7° (antes 67-162 %). Las bandas de HIJOS siguen estrechas (fuente completa).
  Regresión: Still, MassConserved, MatchesSea, TallCell enteros; GameLevel 3 fallos = los de siempre (14-11). PENDIENTE: `LiquidPatch`
  pasa la u de SUPERFICIE a las columnas (Q·k/tanh kh) — revisar; `LiquidLevels3` con banda de raíz ancha (su raíz de 11,5 m de
  través no cabe: rehacer su geometría); el coste (150 ms).
  Multijugador: decide el ESTADO DEL MAR (función pura del
  reloj, CPU, servidor y clientes); el agua fina es del cliente, alimentada por él (borde de presión); servidores con GPU.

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
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4222)._
