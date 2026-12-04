# ⏳ En curso — UN solo líquido: física y render de TODO el agua (2026-10-19)

Decisión de Andoni: *"la api del fluido sería el render principal de TODO líquido, no habría otra
cosa como mar o lago o río"*. Un sistema (`Physics/Fluid/ApicFluid`, `apic_fluid.comp`) simula y
dibuja mar, lagos, ríos, charcos y salpicaduras. Sin recortes ni dos renders a la vez: el líquido
está APAGADO en el juego (`Liquid=0`) hasta que sustituya al agua de siempre.

~~Plan del 2026-10-19~~ (nivel de energía espectral + azulejo): **SUSTITUIDO el 2026-10-23** — el nivel
de energía describe la ola en vez de dejarla salir de la física (ver "LAS OLAS NO SE ESCRIBEN" abajo).

### 🗺️ TODO LO QUE QUEDA (2026-10-23, Andoni: "apunta todo lo que hay que hacer")
Orden acordado; cada punto con su test (la física contra su solución conocida, y su contraprueba).

**A. Las olas salen de la física** (opción 2: solo física, "como lo hace la Tierra")
1. ✅ Columnas no hidrostáticas (dispersión) · ✅ advección (resaltos) · ✅ acelerar el tiempo.
2. ✅ **El aire sobre el agua, como PRESIÓN** (`WaterColumns::setWind`, mismas constantes que
   `ApicFluid::setWind`): ráfagas = ruido congelado que viaja a 0,8·U y se renueva cada 20·U/g
   (Phillips, A·ρa·u*²) + abrigo p = s·ρa·|U|·(U·∇η) (Jeffreys, s 0,3); entra en la tubería como cota
   (Δp/ρg). Escalas en U²/g y U/g (Froude exacta). Test `columns_wind`: desde la calma σ 0 sin viento /
   5,2e-4 m con 20 m/s en 600 s y creciendo; paquete λ 150 m con 30 m/s: a favor +10,9 %, en contra
   −9,8 %, tasa 6,9e-4 1/s frente a 7,5e-4 de la teoría (−8 %). Sin viento: 0 coste (A/B 15,2 ns/tubería).
   Lo que sale de aquí para lo demás:
   - ✅ (2026-10-24, Andoni "si") **Solve no hidrostático a tol 1e-4** (antes 1e-9): dispersión idéntica,
     mitad de coste. Sigue siendo lo más caro con olas (en serie): punto 14.
   - ✅ **El suelo de Manning (`kTurbU0`) solo en CORRIENTES**: velocidad media por celda (ventana 120 s,
     muestreada cada 1 s; una tesela nueva toma la de ahora); el suelo entero desde 0,05 m/s de media.
     Una ola va y viene: sin suelo. Consecuencia: un vaivén ya no lo frena el rozamiento falso →
     `columns_parallel_same` 53 despiertas en vez de 25 (más teselas despiertas en el juego: medir).
   - ✅ **El océano ya no es un depósito fijo**: sus celdas se simulan (olas, no hidrostática); la marea
     fija su COTA MEDIA (`holdSeaMean`: todo el océano sube/baja a la vez; corrección en el paso si se va
     > 1 cm). `columns_tide` igual (2,51 m), `sea_enters_canal` mejor (hondonada a la cota del mar).
   - ⚠️ Coste: el núcleo pasó de ~15,2 a ~16,0 ns/tubería (+5 %, A/B por mínimos). Es leer el suelo por
     celda en vez de una constante; probado sin ganar: array aparte, par float, registro de 16 B,
     forzar inline. Queda así salvo idea mejor.
   - Las ráfagas cuestan ~100 ns por celda y refresco (cada 0,125·U/g s).
3. ✅ **El esfuerzo del viento** (τ = ρa·Cd·|U|·U, Cd de Wu 1982; en `setWind`, `drag` lo escala):
   test `columns_wind_setup`: canal cerrado de 4,4 km, 10 m, 20 m/s → pendiente 10,497e-6 frente a la
   exacta τ/(ρw·g·h) 10,489e-6 (+0,1 %), 4,6 cm de sobreelevación; sin viento plana; al revés, al revés.
   - 🐞 Lo destapó: **fallo de antes en el reparto del paso** — "subpasos de CFL + un resto corto"
     cambiaba el paso de golpe y el esquema (salto de rana) criaba el modo de 2 celdas (una ola de 1 cm
     → 1,64 m de ruido en 3000 s, con o sin viento). Ahora k subpasos IGUALES. Test
     `columns_uneven_steps` (3e-11 m). Afectaba al juego (0,1 s sobre subpasos de ~0,01 s).
     `columns_time_scale` ahora sale idéntico a 0,05 s y a 5 s (antes 255,6 / 264,2 m).
   - Calado de la cara = media de las dos mojadas (antes el de la más alta): rotura de presa contra
     Stoker −0,3 % / −1,2 % (antes −2,5 / +2,3).
4. ✅ **Asomeramiento y rotura en la playa** (2026-10-24, test `columns_runup`): ola solitaria sobre
   talud 1:19,85 (Synolakis 1987), d = 30 m, celdas de 2,2 m (d/dx ≈ 14), sin rozamiento. Arranca de un
   estado dado con `WaterColumns::setFlow` (velocidad por celda; servirá para cargar el mar arrancado, A5).
   - Sin romper (H/d 0,0185): R/d 0,0777 frente a 0,0861 (−9,8 %), 0 columnas rompiendo. Es el FRENTE
     mojado/seco, de primer orden: en aguas someras −12,4 / −9,1 / −5,2 % con celdas de 4,3 / 2,2 / 1,1 m
     (converge). Mejorable (reconstrucción del frente) si se ve corto en el juego.
   - 🔴→✅ Rompiendo (H/d 0,3): la presión no hidrostática IMPEDÍA romper (la dispersión no deja formarse
     el resalto): la ola llegaba entera a la orilla (1,34 H) y remontaba +15,5 %. Andoni eligió el
     **frente hidrostático** (SWASH, Smit et al. 2013 / NEOWAVE): la columna cuya superficie sube a más
     de 0,6·√(g·h) va hidrostática (sigue mientras suba a más de 0,3·√(g·h) y ella o una vecina de la
     tesela rompía) → resalto. Ahora: 0,86 H en la orilla, R/d 0,610 frente a 0,550 del ajuste a las
     medidas (+10,8 %; las medidas tienen rozamiento y dispersión de ±10 %). `setBreaking(false)` = la
     contraprueba. Coste: sin diferencia medible (A/B 47,4/48,3 s frente a 47,3/49,2 s).
   - ⚠️ La persistencia mira solo vecinas DENTRO de la tesela (no cruza el borde). ⚠️ El test tarda
     ~2,5 min (el solve no hidrostático: 30 iteraciones por subpaso con d/dx 14) → punto 14.
5. ⏳ **Arranque del mundo** ("el mundo es viejo"), EN CURSO (2026-10-24):
   - ✅ `WaterColumns::wrap` (fronteras periódicas, test `columns_wrap`: pulso vuelve con correlación
     1,0000; con pared 0,0000).
   - 🔴 DESCUBIERTO (`columns_spinup`): el no hidrostático de UNA capa solo vale hasta kh ≈ 3; con
     kh ≫ 1 da ω² → 4g/h (todas las olas cortas casi paradas). En el mar abierto del juego TODAS las
     olas de viento tienen kh de cientos: las columnas no pueden llevarlas, y con viento revientan en la
     escala de la celda. Andoni eligió **HOS para agua honda** (`Physics/Fluid/HosOcean`, nuevo).
   - ✅ `HosOcean`: trozo periódico, η y φs en Fourier, desarrollo HOS de orden M (3) con truncamiento
     CONSISTENTE (West 1987) en malla rellenada (M+1)/2·N (sin aliasing), RK4 con factor integrante
     (lo lineal exacto), FFT radix 2 propia en double. Tests: `hos_linear` (Airy −0,0001 % en agua
     honda y con fondo, energía 1e-8 en 20 periodos), `hos_stokes` (ka 0,2: +2,18 % sobre la lineal,
     Stokes; la baja +0,02 %; energía −8e-6).
   - ✅ Andoni: **Jeffreys tal cual, p = s·ρa·(U−c)|U−c|·∂η/∂ξ**, modo a modo (cada modo = ola hacia +k
     y hacia −k). Test `hos_wind`: tasas idénticas a la teoría a favor (+8,27e-3), en contra
     (−2,64e-2) y con viento más lento que la ola (−1,08e-4). ⚠️ PENDIENTE en `WaterColumns` (allí sigue
     |U|·U): una celda no tiene "su c" — hay que decidir cómo.
   - ✅ Andoni: **rotura en agua honda** = criterio de Barthelemy (2018, B = u/c > 0,85, cresta y c de
     la señal analítica) + viscosidad de Tian, Perlin y Choi (2012: ν = 0,02·H·L/T con sus leyes de
     S_b). Test `hos_breaking` (Benjamin-Feir, ka 0,25): rompe 168 veces, pierde 14 %; sin rotura
     GANA +15 % (imposible: el modelo ya no vale); la baja no rompe.
   - ✅ Andoni: el aire solo empuja lo RESUELTO (≥ 8 puntos por onda, `kWindPointsPerWave`) + sumidero
     de la cola (Hou y Li 2007, como tasa); ráfagas de Phillips con octavas hasta la malla (también en
     columnas, normadas con la serie entera). Sin eso la ola de 2 puntos reventaba.
   - ✅ Andoni: **s de las MEDIDAS** (Plant 1982: γ/ω = 0,04·(u*/c)² → s ≈ 0,047), una sola constante
     para los tres solvers en `Physics/Fluid/AirOnWater.h` (antes 0,3 de la teoría: ~6× lo medido en
     olas cortas). `columns_wind` y `hos_wind` siguen pasando contra su teoría con el s nuevo.
     ⚠️ Los tests GPU de `ApicFluid` con viento (`ApicFluidSeaTile`) NO se han vuelto a pasar.
   - ✅ **ARRANQUE POR ETAPAS** (`HosOcean::doubleDomain`): trozo de 0,25·U²/g que se dobla cuando el
     pico pasa de L/4 + respaldo de rotura de Tian (pendiente 0,95, Andoni). DESDE LA CALMA, solo
     física: g·t/U 865 / 1297 / 1500 → Hs 0,116 / 0,166 / 0,203 m frente a 0,109 / 0,148 / 0,165
     observados (JONSWAP, 10 m/s), λ pico 1,70 / 3,40 / 3,40 m frente a 1,66 / 2,50 / 2,89. Antes de
     g·t/U ≈ 400 va con retraso (la semilla: en la Tierra, olas de cm con tensión superficial).
     857 s de CPU para 1 530 s simulados (un hilo). Test `hos_spinup` (corto en la suite;
     `SPINUP_T=1500` compara con lo observado).
   - ✅ **Repartido por el pool del motor** (`HosOcean::setParallel` → `Core::Jobs::parallelFor`, como
     las columnas): líneas de las FFT, filas de las ráfagas y bucles por punto. Test `hos_parallel_same`
     (128², 5 s con viento y 1 036 roturas): IDÉNTICO bit a bit; serie 25,0 → 18,6 s (caja de cada
     rotura en vez de la malla entera + tabla de ∂ⁿ/∂zⁿ en vez de `pow`), repartido 5,4 s con 12 hilos
     (×4,6 sobre el principio). Lo que queda en serie: la pasada de columnas de la FFT (salto de
     memoria) y los productos del lado derecho.
   - ✅ Andoni "avanzando el tiempo": subpaso ω·h ≤ 2 (antes 1): mitad de tiempo, Stokes igual, energía
     de una ola sola −8e-5 en 100 s. Estado guardado/cargado (`HosOcean::save/load`, puntos de control
     del arranque con `SPINUP_SAVE`, en `build/bakes/hos_sea*.bin` + `.log`).
   - 🔴 **ARRANQUE A DESARROLLADO, PENDIENTE DE DECIDIR (Andoni: "pensarlo")**. Medido hasta g·t/U 6 568:
     · N 64: trozo atascado en 41 m (doblaba con el pico en L/4: pocos modos largos) → a g·t/U 20 000
       Hs 0,55 / λp 22,6 m frente a 1,15 / 38,5 observados (`build/bakes/hos_sea_n64.*`).
     · N 128 (dobla con el pico en N/16 y solo si hay mar, Hs·k > 0,01; empieza en 1·U²/g — más fino
       revienta en la ola más corta forzada): λp ya acompaña (9,1 frente a 8,4 m a g·t/U 4 379) pero Hs
       se queda (0,31 frente a 0,50 a 6 568). PARADO ahí (Andoni): `build/bakes/hos_sea_n128.*` (sigue con `SPINUP_SAVE` apuntando a él).
     · DIAGNÓSTICO (`hos_breaking_diag` desde el punto de control): NO es la rotura (en 200 s se lleva
       0,3 % de un +2,6 %); entra POCA energía: ~1,3e-4/s frente a ~2,2e-4/s de la ley observada. Causa:
       con N fijo, al doblar deja de caber la cola corta (el viento solo empuja ≥ 8 puntos por onda: a
       82 m, λ ≥ 5,1 m con el pico en 9 m), y es ahí (λp/2–λp/9) donde el viento mete casi toda su
       energía, que baja al pico por interacción no lineal.
     · Opciones: N 256 (trozo ~6 λp + cola hasta ~λp/5; ~6× el coste de N 128, varias horas, una vez);
       dejar el estado de N 128 (Hs ~40 % bajo) y seguir con lo demás; otra idea.
     · ✅ Andoni (2026-10-24): **AFINAR, no rehacer**. `HosOcean::refine()` (2N, mismo L; comparte
       `remesh` con `doubleDomain`): exacto, test `hos_refine_exact` (misma energía y cota; 10 s después
       igual que el mismo mar puesto en la malla fina, 1,6e-15 m; la gruesa se separa 1,5 cm). EN MARCHA:
       desde el punto de control de N 128 (g·t/U 6 568) afinado a 256 hasta g·t/U 20 000, doblando con el
       pico en 3 modos (trozo ~6 λp): `SPINUP_SAVE=build/bakes/hos_sea_n256.bin SPINUP_REFINE=256
       SPINUP_DOUBLE_K=3 SPINUP_T=20000 ./build/haruka_tests hos_spinup` (log en `hos_sea_n256.log`; si se
       corta, se relanza igual y sigue).
     · 🔴→✅ (2026-10-24 noche) N 256 REVENTÓ en g·t/U ≈ 9 057 y, relanzado con informes cada 250
       (`SPINUP_EVERY`), no reventó pero el mar se APAGABA (Hs 0,368 → 0,327 m de 8 250 a 10 000). El
       balance (`hos_breaking_diag` con `HOS_DIAG_BUDGET=1`) decía que debía crecer: recargado del punto
       de control crecía, seguido no. Causa: ROTURAS ZOMBI. Donde las olas se cruzan, la señal analítica
       da ω ≈ 0 → rotura con T = (18,4·S + 1,4)/ω de 7 800 s, la mitad del trozo con viscosidad en 30 s,
       sin roturas nuevas (`inside`), y c = ω/k ≈ 0 hacía saltar el criterio cinemático en falso.
       Arreglo: ω de la rotura acotada a [½, 2]·√(g·k) y sin criterio cinemático donde la señal se sale de
       ahí. Desde g·t/U 9 000, 600 s: Hs 0,348 → 0,379 m (+18 % de energía; JONSWAP +10 % a esa edad: un
       mar que se quedó corto crece más deprisa), 48 roturas (antes ~600 cada 30 s), ninguna de más de
       2 s. `hos_breaking` (un solo tren) casi igual: 331 roturas / 44,5 % frente a 363 / 44,1 %.
       ⚠️ El DIAGNÓSTICO de N 128 ("entra poca energía, falta la cola") se hizo CON este fallo: el retraso
       de Hs pudo ser las roturas zombi, no la cola. Hay que rehacer el arranque desde la calma.
     · ⏳ Andoni (2026-10-24): opción 1 = rehacer desde la calma con N 128 y el arreglo (si Hs sigue a
       JONSWAP, N 256 no hacía falta). PREPARADO, SIN LANZAR (~2 h de CPU):
       `SPINUP_SAVE=build/bakes/hos_sea_n128fix.bin SPINUP_N=128 SPINUP_L=1 SPINUP_T=20000 SPINUP_EVERY=500
       stdbuf -oL nice -n 10 ./build/haruka_tests hos_spinup > build/bakes/hos_sea_n128fix.log 2>&1`
       (archivo nuevo: no toca `hos_sea_n128.bin`; si se corta, el mismo comando sigue).
     · ⏳ (2026-10-25, Andoni: "N256 con caos predefinido ... semilla pero temporal para tests") EN MARCHA:
       N 256 desde RUIDO BLANCO con semilla (`SPINUP_SEED=7 SPINUP_SEED_HS=1e-3`: un valor al azar por
       punto, sin forma de espectro, solo en el test), trozo inicial 2·U²/g, con el arreglo de las roturas.
       Binario copiado aparte (`build/bakes/spinup_bin/`) para poder compilar mientras corre:
       `SPINUP_SEED=7 SPINUP_SEED_HS=1e-3 SPINUP_N=256 SPINUP_L=2 SPINUP_T=20000 SPINUP_EVERY=250
       SPINUP_SAVE=build/bakes/hos_sea_n256seed.bin stdbuf -oL nice -n 10 ./build/bakes/spinup_bin/haruka_tests
       hos_spinup > build/bakes/hos_sea_n256seed.log` (si se corta, el mismo comando sigue). Primer informe:
       g·t/U 250 Hs 0,0417 m frente a 0,0429 observado (desde la calma iba con retraso a esa edad).
       ⚠️ Mientras corre, las medidas de tiempo NO valen (`columns_cost_awake` falla por carga).
       ⚠️ PRIMER INTENTO MAL LANZADO (yo): sin `SPINUP_DOUBLE_K` dobla con el pico en N/16 = 16 modos y, tras
       doblar, el pico queda en 8 puntos = el corte del viento. Medido (`hos_sea_n256seed_k16.log`): hasta
       g·t/U 1 750 sigue o pasa lo observado (Hs +50 % a 500-750, λp ×2: el exceso de la semilla); al doblar a
       163 m (1 500) la cola salta a 0,47-0,67 y Hs se estanca (0,17 frente a 0,22 a 2 250).
       Con `SPINUP_DOUBLE_K=3` (`hos_sea_n256seed_k3.log`) REVIENTA en g·t/U 622: no dobla a 500 y la malla
       de 8 cm con el exceso de la semilla llega a pendiente 0,77, 3 418 roturas, NaN.
       LA REGLA: tras doblar el pico queda en N/(2K) puntos; tiene que pasar de 8 (el corte del viento) con
       margen → K ≤ N/24 ≈ 10 para N 256. Con K=10 (`_k10.log`) revienta IGUAL (a 500 el pico estaba en
       10,05 modos: no dobló).
     · ✅ (2026-10-25, Andoni: "arreglar el reventar") LA CAUSA: no era la rotura ni su viscosidad. Desde el
       estado de g·t/U 575 (`hos_blowup.bin`, `hos_breaking_diag` ampliado con pendiente, ν máx y
       2ν·k²·h): la difusión va a 0,2-0,5 (estable); SIN rotura revienta ANTES (16 s frente a 24 s); el
       salto es brusco con la pendiente en 0,7-0,8. Es el límite de la serie HOS en la escala de la malla
       (k_máx·η ≈ 39·0,15 ≈ 6). El SUMIDERO DE LA COLA lo decide: ×0 revienta en 3 s, ×1 en 24 s, ×10 y ×100
       aguantan 60 s con la misma física (Hs 0,1277 / 0,1279). `HosOcean::kTailSinkRate` = 10 por defecto
       (solo toca lo de < ~3 celdas, κ > 0,6). Tests HOS + columnas 147 OK, lineal y Stokes iguales.
       ⚠️ NO BASTABA: el largo con ×10 reventó en g·t/U 678 (`_sink10.log`); el sumidero solo retrasa.
     · ✅ (2026-10-25) LA REGLA DE VALIDEZ en el arranque (`hos_spinup`, `SPINUP_KH`, 2 por defecto): dobla
       también cuando k_máx·Hs = π·N/L·Hs > 2 — la malla engrosa a la vez que crece el mar (con olas de
       viento de pendiente ~0,05 es compatible con dejar el pico en ≥ 12 puntos). Desde el estado de 500:
       dobla a 500 (5,1) y 625 (2,81), llega a 1 250 sin reventar, pendiente 0,22-0,26; Hs +52 % → +21 % →
       +10 % (0,158 frente a 0,144): olvida el exceso de la semilla. λp 4,0 frente a 2,41 (+66 %): el ruido
       blanco siembra también olas largas. SIGUE el largo desde ese estado (1 250 → 20 000, log/estado
       `hos_sea_n256seed.*`; el mismo comando sin `SPINUP_SEED` continúa).
     · ✅ DECIDIDO (2026-10-25, Andoni: "aceptarlo y seguir"): el largo sigue a lo observado hasta g·t/U 2 000
       y luego se queda (Hs −39 %, λp −37 % a 8 750). Límite ESTRUCTURAL: HOS pide celdas ≥ ~1,6·Hs (k_máx·Hs
       ≤ 2) y el viento solo empuja olas de ≥ 8 celdas ≈ 0,6·λp, pero mete su energía en λp/9..λp/2: esa no
       entra. Se usa el mar de HOS tal cual (física pura, más calmado que el real); revisitar con un HOS más
       robusto (filtrado/orden, como HOS-Ocean) si hace falta.
     · ✅ TERMINADO (2026-10-25 21:38): g·t/U 20 000 → Hs 0,416 m (observado 1,148: −64 %), λp 16,2 m (38,5:
       −58 %); el retraso crece con la edad del mar (−39 % a 8 750). Estado en `build/bakes/hos_sea_n256seed.bin`
       (N 256), listo para servirlo por Froude. La máquina queda LIBRE: las medidas de tiempo vuelven a valer.
     · HERRAMIENTAS de diagnóstico (2026-10-24/25): `hos_spinup` con `SPINUP_EVERY=Δ` (informe y punto de
       control cada Δ de g·t/U; imprime también "cola" = varianza en olas < 8 puntos y subpasos),
       `SPINUP_REFINE=N` (afina el estado cargado) y `SPINUP_DOUBLE_K=k` (dobla con el pico en k modos);
       `hos_breaking_diag` con `HOS_DIAG_LOAD=archivo`, `HOS_DIAG_BUDGET=1` (todo / sin viento / sin
       sumidero / sin rotura), `HOS_DIAG_ONLY=i`, `HOS_DIAG_T=s` y `HOS_DIAG_EVERY=s` (Hs y roturas en curso
       con `HosOcean::breakerStats`: vida, largo, área con viscosidad).
     · ESTADOS GUARDADOS en `build/bakes/`: `hos_sea_n128.bin` (N 128, g·t/U 6 568, CON el fallo de las
       roturas), `hos_sea_n256.bin` (= el de N 128, sin avanzar: el primer N 256 reventó sin guardar),
       `hos_sea_n256diag.bin` (N 256, g·t/U 10 000, mar apagado por las roturas zombi),
       `hos_sea_n256_t9000.bin` (N 256, g·t/U 9 000: el de las pruebas del arreglo). Todos con el fallo:
       sirven para depurar, no como mar arrancado.
     · ⚠️ No pausar un arranque con SIGSTOP: el entorno lo da por fallido y lo mata (se perdieron 6 min,
       se siguió del punto de control). Y las medidas de tiempo con un arranque corriendo NO valen (carga
       14 en 12 núcleos: `columns_cost_awake` falló por eso y pasó con la máquina libre).
   - ✅ (01-11, Andoni: "el uno" = llevarlo a desarrollado) LA CAUSA DEL −64 % NO ERA LO CORTO: con la escalera de lupas
     conectada (fuentes y cascada al grueso, `ladder_spinup` 300 s desde el estado servido) el grueso gana lo MISMO
     (+2,62 / 2,64 / 2,64 %). El balance (`hos_breaking_diag`, HOS_DIAG_BUDGET): rotura 0, sumidero 0,1 %; FALTA ENTRADA:
     el viento +0,9 %/100 s (~9e-5/s) frente a ~2,9e-4/s de un mar real de ese tamaño. Jeffreys (U − c)|U − c| con el s
     calibrado para U ≫ c empuja 3-5× menos que lo MEDIDO en el pico (c/U ~0,5). Andoni: "la ley medida" →
     `HosOcean::shelter` y `hos_ocean.comp` con PLANT (1982), γ/ω = β·(u*/c)²·cos θ (`AirOnWater::kPlant` 0,04,
     u*² = Cd de Wu·U², `AirOnWater::dragCd`), como presión en fase con la pendiente (X = β·u*²·cos θ·g·k/ω²), cortada
     cuando la ola alcanza al viento (c ≥ U·cos θ, como WAM), freno contra él. `sheltering` = escala sobre la ley
     (kShelter = ×1). Test `hos_wind` contra Plant (exacto: +2,53e-3 / −2,53e-3 / 0); `HosGpuStep` igual CPU/GPU;
     `hos_froude_scale`: la Cd(U) no es semejante por Froude (física), el test la compensa y lo demás sigue exacto
     (1e-14). Balance desde el estado servido: +0,4 % → +3,9 % en 100 s.
     ⏳ ARRANQUE NUEVO desde la semilla (la receta del 25-10) con la ley medida, hasta g·t/U 20 000, a comparar con lo
     observado a cada edad: `cd build && SPINUP_SEED=7 SPINUP_SEED_HS=1e-3 SPINUP_N=256 SPINUP_L=2 SPINUP_T=20000
     SPINUP_EVERY=250 SPINUP_SAVE=bakes/hos_sea_n256plant.bin stdbuf -oL nice -n 10 ./bakes/spinup_plant_bin/haruka_tests
     hos_spinup > bakes/hos_sea_n256plant.log` (binario congelado; si se corta, el mismo comando sin SPINUP_SEED sigue).
     Mientras corre, las medidas de tiempo NO valen. Al acabar: si sigue a lo observado, a `bakes/hos_sea.bin`.
     ⏸ PARADO (01-11, Andoni: "para") antes del primer punto de control: no hay `hos_sea_n256plant.bin`. Relanzar = el
     mismo comando (desde cero). El juego sigue sirviendo el estado viejo (`bakes/hos_sea.bin` = copia de
     `build/bakes/hos_sea_n256seed.bin`, de la época de Jeffreys); el código ya usa la ley medida.
     ▶ RELANZADO (04-11 18:24, mismo comando). Va SIGUIENDO lo observado (con Jeffreys a estas edades ya iba −30 %):
       g·t/U 250 Hs 0,075 (obs 0,043) · 500 0,122 (0,072) · 750 0,098 (0,098) · 1 000 0,134 (0,121) · 1 500 0,217
       (0,165) · 2 000 0,197 (0,204) · 2 250 0,217 (0,223). Empieza por ENCIMA (la semilla de caos) y se asienta. ~1 s
       de CPU por unidad de g·t/U → ~5-6 h hasta 20 000.
   - SIGUIENTE (tras decidir): llevarlo a desarrollado (g·t/U ~ 2·10⁴),
     guardar el estado, servirlo por Froude (rotación + escala U²/g), acoplarlo a las columnas en la
     costa (kh < 3). Pendiente: Jeffreys (U − c) en `WaterColumns` (una celda no tiene "su c"), pérdida
     de la rotura contra canal (Tulin y Waseda 1999), `columns_spinup` es ya solo el experimento que
     enseña el límite de una capa.
6. **Enchufarlo al juego**: el viento del clima (`WeatherSystem`) a las columnas; el estado arrancado
   en las teselas de mar abierto; nada de saltos al entrar y salir de resolución.
   - ✅ (2026-10-25, Andoni: orden 2,3,6,5,1) EL VIENTO DEL CLIMA a las columnas: `WeatherSystem::windAt` (el
     viento de `sampleAt` sin la columna de aire), `PlanetWater::Frame::weather` ← `PlanetarySystem::m_weather`
     (vía `TerrestrialPlanet::setWeatherSource`; ⚠️ el planeta tiene OTRO `m_weather`, duplicado),
     `WaterColumns::refreshWind` (1 tesela por frame en rueda: el clima se mueve). Test `columns_wind_refresh`.
   - ✅ (2026-10-25, Andoni: "no hay mar lejano o cercano si no por coste de ms") EL REPARTO POR FÍSICA: las
     columnas reciben la presión del viento (lo que hace olas) solo donde hay alguna ola que quepa en la celda
     (≥ 2 celdas), que el viento alimente (más lenta que él: λ < 2π·U²/g, por el (U − c) de Jeffreys) y que
     sea somera para su modelo (kh < 3) ⇔ 2·celda < 2π·U²/g y h < 3·U²/g (`windFeedsCell`). Lo demás es
     de HOS. El arrastre (corrientes, subida contra la costa: onda larga) en todas.
     Medido en el juego (31.08,126.06, con el N256 cargando): sin el reparto 315 despiertas y 81 ms/frame;
     con él las gruesas ya no despiertan (nivel 2: 90 → 6-12), pero las ~130 FINAS de la costa somera (13 m
     de fondo < 44 m) siguen: 55-63 ms/frame, pasos de 200 ms (440 000 tuberías, 2 subpasos). Es física
     legítima: lo resuelve el LOD TEMPORAL por px/ms y/o el núcleo en GPU (ver B15).
   - ⏳ (2026-10-25, Andoni: "coste") EL COSTE CON VIENTO, medido (costa 31.08,126.06, N256 cargando la CPU):
     el solve NO HIDROSTÁTICO es ~85 % (`HARUKA_WATER_NH=0`: 55 → 7 ms/frame; el log da ahora montar/resolver).
     ILU(0) por tesela como precondicionador: la mitad de vueltas pero cada una el doble de cara → nada (quitado;
     el solve va por ancho de banda, cada vuelta recorre ~400 000 incógnitas). El LOD temporal tampoco: lo caro
     son las ~130 teselas finas QUE SE VEN (máximo ritmo). Lo que sí: el suelo del detalle del controlador de ms
     estaba en 0,25 (clavado): con 0,02 (`kDetailMin`) 55 → 3,5-4,3 ms/frame, peor paso ~22 ms, NH 7-19 vueltas.
     Aún 4× el presupuesto → SIGUIENTE: el núcleo de las columnas en la GPU.
     · ✅ FASE 1 (2026-10-25, Andoni: "si"): el SOLVE no hidrostático en la GPU. `WaterColumns::setNhSolver`
       (el sistema CSR de cada subpaso a quien lo resuelva; sin él, o si falla, la CPU) + `Renderer/
       GpuSparseSolver` + `assets/shaders/sparse_bicgstab.comp` (GENÉRICO: BiCGSTAB con Jacobi en double,
       escalares en la GPU, reducciones por grupo en orden, tandas de vueltas según el solve anterior).
       Test GPU `ColumnsGpuSolve` (grupo agua): mismas vueltas que la CPU, superficie a 1,7e-5 m (65 536
       celdas) y 1,7e-6 m (262 144, `COLUMNS_NH_BIG=1`), mismo volumen. Tiempo GL: 65 536 celdas empate
       (64 → 63 ms/paso); 262 144: 746 → 417 ms/paso (×1,8; 14,7 ms por solve de pared). ⚠️ Vulkan: cada
       espera a la GPU es un beginFrame/endFrame entero → 40 ms por solve. NO enchufado al juego.
       Techos: lo que sigue en la CPU (montar la matriz, el flujo: ~314 de los 417 ms) y la ida y vuelta por
       subpaso. → FASE 2: el estado de las columnas EN LA GPU, el paso entero allí, el render lo lee directo.
     · ⏳ FASE 2 (2026-10-25, Andoni: "fase 2"). Hitos: M1 paso hidrostático · M2 advección + viento · M3 no
       hidrostático SIN MATRIZ (el producto sale de las tuberías) · M4 en el juego (subir solo lo que cambia,
       leer asíncrono, sin sincronizar el frame).
       ✅ M1: `WaterColumns::setExternalStep` (vista cruda del paso: celdas por hueco, scratch, despiertas,
       tuberías interiores y de borde activas; solo si es hidrostático) + `Renderer/GpuWaterColumns` +
       `assets/shaders/water_columns.comp` (fricción → caudal → factor → escalar → agua; cada tubería escribe
       su caudal y cada celda RECOGE las suyas: sin atómicos, determinista). Margen de CFL `kExtCflMargin`
       1,5 (la GPU no reajusta a mitad de paso; un desplome de 222 m se descontrolaba sin él).
       Test GPU `ColumnsGpuStep`: con los mismos subpasos que la CPU, superficie a 6,3e-8 m (GL) / 7,4e-10 m
       (Vulkan), volumen 1e-15; lago en reposo quieto; el desplome estable y conservando.
       ⚠️ Lecciones del RHI (también arreglan la fase 1): (1) lo que ESCRIBE la GPU, `BufferMemory::Static`
       (en Vulkan un Dynamic se versiona por frame en vuelo); (2) `copyBuffer` FUERA del frame (en Vulkan va
       por `submitOneShot`, al momento: dentro del frame adelantaba a los dispatches). Aún síncrono y subiéndolo
       todo: GL 1,8 ms/paso de pared, Vulkan 7,6 (el coste real es M4).
       ✅ M2: advección (velocidad de celda de Perot → flujo de momento) y aire (∇η por Green–Gauss → abrigo
       de Jeffreys + ráfagas; arrastre en la cara) en `water_columns.comp`; buffers agrupados (15: GL deja 16).
       Con advección + viento de 15 m/s: 1,2e-7 m sobre 0,19 m (GL y Vulkan). La GPU rehace las ráfagas una
       vez por paso (la CPU también a mitad): el test va sin ráfagas para carear la aritmética.
       ✅ M3: presión no hidrostática SIN MATRIZ en `water_columns_nh.comp` (cada tubería guarda ca, cb, ka,
       kb y cada fila los recoge; rotura con α/β igual que la CPU) + `lib/bicgstab.glsl` GENÉRICO (el
       producto lo pone quien lo incluye; `sparse_bicgstab.comp` también lo usa). El solve no vuelve a la CPU:
       PRESUPUESTO de vueltas por subpaso (2·las que hicieron falta + 2; el doble si alguno se quedó corto;
       tope 200 como la CPU). Paso entero (hidro + advección + viento + NH): 4e-8 m GL / 8e-10 m Vulkan,
       mismas vueltas que la CPU (1215). ⚠️ Solves encadenados: bajar `done` antes del primer SPMV (si no,
       A·x0 era el del subpaso anterior: 6 cm desde el 2º subpaso).
       Coste aún síncrono y subiéndolo todo (test pequeño: CPU 1,2 ms/paso, GPU GL 2,1 / Vulkan 5,7) → M4.
       Pendiente: las incógnitas son TODAS las celdas de scratch (filas identidad fuera): compactarlas si
       pesa en el juego.
       Test `ColumnsGpuStep` (grupo agua, GL y Vulkan): M1 bulto + desplome, M2 viento, M3 paso entero.
       Mandos: `COLUMNS_GPU_DEBUG=1` (paso a paso: diferencia, vueltas, rotura, incógnitas y |b|² de las
       dos), `COLUMNS_GPU_NH_ONLY=1` (sin advección ni viento), `COLUMNS_GPU_DT=<s>` (segundos por paso;
       < CFL = un subpaso por paso: así se cazó lo de `done`). En el grupo agua siguen en rojo solo los 3
       de APIC ya apuntados abajo (BANCO periodo/amortiguación, `ApicFluidChannel`).
     · ⏳ M4 — EN EL JUEGO. HECHO (2026-10-26): ASÍNCRONO dentro del frame del juego, detrás de
       `HARUKA_WATER_GPU=1` (y `HARUKA_WATER_COLUMNS=1`):
       - RHI: `Context::copyBuffer` (copia GRABADA en el frame, con barreras; `Device::copyBuffer` en Vulkan
         se envía al momento, antes que lo grabado). Vulkan: `signalFence` a mitad de frame ya NO salta antes
         que el frame (se envía tras él, `VKDevice::flushFrameFences`); `waitFence` de una fence del frame que
         se graba devuelve false al momento (antes: 10 s colgado); `deleteFence` segura en vuelo.
       - `GpuWaterColumns::launch` (en el frame de `c`, sin cerrarlo) + `collect(wait)`; `step` (síncrono,
         tests) es launch + collect. `WaterColumns::setAsyncStep` + `finishStep` + `abandonStep`: con un
         paso en vuelo, toda mutación pública (partir, unir, cavar, marea, viento…) lo recoge antes
         ESPERANDO; si no se pudo (−1), ese paso lo hace la CPU. `PlanetWater`: recoge sin esperar →
         topología solo si está libre (cavar se encola) → un paso de n·kStepS. El lazo de ms suma CPU +
         GPU (`agua.columnas`, timestamps; GL no los tiene). Registro: lanzados/recogidos/frames esperando.
       - Test `ColumnsGpuStep` (bloque M4, frames como en el juego): 300 pasos, 300 recogidos sin esperar,
         0 a la CPU; 4e-8 m GL / 8e-10 m Vulkan; volumen 1e-15. Lanzar (CPU): GL 0,25 ms, Vulkan 2,95 ms
         (la subida a buffers Static va por staging que ESPERA — siguiente). Paso síncrono Vulkan
         7,6 → 2,6 ms (las copias de vuelta ya van en el frame).
       ✅ SUBIDA en el frame y SOLO LO QUE CAMBIÓ (2026-10-26): `BufferMemory::Upload` (+ `Device::mappedWrite`:
         la CPU escribe el mapeo, sin copias por frame ni esperas) + `Context::copyBufferRegions` (varios tramos,
         un par de barreras). Cada buffer guarda un ESPEJO de lo que la GPU ya tiene (lo subido + lo devuelto
         al recoger) y sube solo los tramos de 4 KB distintos. Test M4: lanzar Vulkan 2,95 → 0,41 ms, GL
         0,24 ms; subida 1545 KB el primero, luego 271 KB/paso (estado NH de teselas sin NH que la CPU
         re-sube 168 KB, `uFloor` 64 KB, ráfagas 40 KB). Paso síncrono Vulkan 5,5 → 2,6 ms.
       PENDIENTE: medir en el juego con la máquina libre (punto 5); suite RHI completa tras el cambio de
       fences de Vulkan (solo corrido el grupo agua); A/B de `columns_cost_awake` (dio 19,8 ns con la
       máquina ocupada: no vale).
       Plan original:
       1. Estado RESIDENTE en la GPU: subir solo lo que cambia (teselas que entran/salen, split/merge,
          viento refrescado, addVolume), no todo cada paso. Geometría (lecho, área, tuberías) una vez por
          tesela.
       2. ASÍNCRONO: despachar el paso N en el frame y leer el N−1 (copia a Readback con fence, sin
          `waitFence` en el frame). Sin beginFrame/endFrame propios: ir dentro del frame del juego, fuera
          de un render pass (ver `VKContext::dispatch`).
       3. Qué necesita la CPU de vuelta y cuándo: `h` (colisión, `surfaceAt`, sueño), caudales de borde
          (despertar dormidas), W/q (sueño, `velocityAt`). Lo que solo usa el render, que lo lea el render
          directo del buffer (sin volver).
       4. Lo que hoy hace la CPU entre subpasos y la GPU no: despertar dormidas a mitad de paso (la GPU
          lo hace en `updateSleep`, al final), ráfagas a mitad de paso (la GPU, una vez por paso).
          Comprobar en juego que no se nota (retraso de una ola al cruzar teselas: era 5 % con pasos de 60 s).
       5. MEDIR en juego con la máquina libre: ms/frame de columnas CPU vs GPU (hoy 3,5–4,3 ms CPU con
          `kDetailMin` 0,02, ~4× el presupuesto). Si compensa, subir el detalle (bajar el suelo de
          `kDetailMin`) dentro del presupuesto de ms.
       6. El servidor sigue con la CPU (la referencia); la GPU solo en el cliente.
     · Orden de Andoni para después (2026-10-25: "2,3,6,5,1"): ✅2 límite de HOS aceptado · ✅3 viento a las
       columnas · ⏳6 quitar Gerstner (solo columnas: punto 7 de abajo) · ⏳5 espuma de la física · ⏳1 coste
       en juego (= M4.5). Y servir HOS por Froude (render + colisión).
     · ⏳ UN MAR VIVO CON MEMORIA (2026-11-04, Andoni: "clima a ritmo físico" + "reproducir su pasado"). Fuera las 4
       bandas de viento fijo mezcladas por el viento de cada punto (sin memoria: amainaba y el mar desaparecía; dos
       mares sumados). Ahora `OpenSea` lleva UN mar (`kBands` = 1, también en `lib/open_sea.glsl`; sin mapa de viento):
       · su física va con el viento REAL junto a la cámara (velocidad y dirección, `driveWind`: cada 2° o 2 %);
       · el trozo se DOBLA cuando el mar crece, con la regla del arranque, ahora en `HosOcean::needsDoubling[Of]` (Hs
         del espectro, por Parseval: el espejo y el estado de la GPU no tienen η al día); amainando no dobla;
       · LA VALIDEZ al cambiar de malla (`resizeBand`): ninguna con k_máx·Hs > 2;
       · EL PASADO AL LLEGAR: arranca `kReplayHours` (6 h) antes, por Froude al viento de entonces, y corre ese pasado
         con el viento que hubo (copia del clima, `m_wx`; determinista) a N 64 y `kReplaySubsteps` (32) subpasos por
         frame; sin dibujar ni nadar hasta estar al día; luego a la malla del juego. Lo mismo tras una pausa larga.
         `HARUKA_SEA_REPLAY_H` / `_N` / `_SUBSTEPS`.
       Test `hos_storm_memory` (del mar arrancado a N 64: 300 s de temporal y amaina a 0,5 m/s 10 min): Hs 0,311 →
       0,287 m (92 %), λ pico 16,2 m igual, trozo igual; contraprueba (el mar del viento de ahora) 0,006 m.
       VISTO EN EL JUEGO (04-11, 31.08,126.06, estado viejo de Jeffreys): arranca 6 h antes a 5,3 m/s (trozo 90 m), se
       pone al día en 65 s de juego (subpasos por frame por un presupuesto de carga de 30 ms de GPU, `kReplayBudgetMs`;
       con 32 fijos eran 17 ms y 83 s), afina a N 256 → el lazo lo deja en 128 (0,36 ms), escalera 2-3 niveles, rms 1
       cm a 4-5 m/s (el viento flojo del clima), sin reventar. Arreglado: el lazo de ms saltaba 128 ↔ 256 cada 3 s
       (ahora sube solo si ×`kUpCost` cabe) y cada cambio de malla rehacía la escalera (ahora solo al cambiar el trozo).
       POR VER: la carga (65 s) es larga — horizonte (6 h) a decidir con Andoni; la racha global del clima (±25 % cada
       ~3 s) llega ahora a la física del mar (3,6 → 5,2 m/s en 5 s); el estado nuevo (Plant) en `bakes/hos_sea.bin`
       cuando acabe el arranque.
     · ⏳ HOS EN EL JUEGO (2026-10-27, Andoni: HOS antes que quitar Gerstner, para que el mar no quede liso;
       "HOS sería mejor completo ... por ms ... opciones/parámetros para acotarlo"). En la CPU no cabe: el
       arranque gastó 18 344 s de CPU para 20 387 s de mar (≈0,9 s/s ≈ 15 ms/frame repartidos) frente a 1 ms.
       → HOS COMPLETO EN LA GPU, con los mandos que mueva el lazo de px/ms: N (64/128/256), orden M (1-3),
       paso exterior, bandas de viento. Froude exacto pide un estado por banda (uno solo escalado en espacio
       da la velocidad de las olas mal por U'/U). Estimado: ~80 FFT de 512² por subpaso a N256/M3, 3-5 ms
       de GPU cada ~0,4 s de mar → ~0,1-0,3 ms/frame repartido por etapas. En float (la RX 6600 va a 1/16
       en double); el cliente no tiene que salir idéntico (nota de red), el servidor valida por la envolvente.
       Hitos: H1 núcleo (FFT 2D genérica + lado derecho + RK4 con factor integrante + sumidero) igual que
       `HosOcean` en un test · H2 aire (Jeffreys + ráfagas) · H3 roturas en la GPU · H4 en el juego: bandas
       desde el clima cargadas del estado `hos_sea_n256seed.bin` escalado por Froude, lazo de ms, render y
       colisión del MISMO campo (vuelta asíncrona como M4) · H5 acople con las columnas en la costa (kh < 3).
       ✅ H1 (2026-10-27): `Renderer/GpuHosOcean` + `assets/shaders/hos_ocean.comp` (pases punto a punto: rellenar,
       ×k, productos, Zakharov, factor integrante, sumidero) + `assets/shaders/fft2d.comp` (GENÉRICA: varias
       líneas por grupo, hasta 8 rejillas por dispatch, twiddles en double desde la CPU). El paso se arma UNA
       vez como lista de pases con UBO estático (335 por subpaso a M 3, 94 UBOs distintos) y se repite. Test
       GPU `HosGpuStep` (grupo agua, GL y Vulkan): desde el mismo estado, lineal 7,6e-6 y no lineal M 3 8,7e-6
       de diferencia relativa en 20 s, misma Hs al 1e-4; N 256 M 3 8,6e-7.
       COSTE (Vulkan, timestamps, N 256 M 3, 2 subpasos = 0,4 s de mar): 25,7 → 16,0 ms de GPU (CPU: 1 164 ms
       en un hilo). Medido: las FFT eran ~80 % y van por TRABAJO, no por dispatch (rejilla suelta 0,137 ms,
       en tanda de 5 0,095); la división entera por butterfly era un tercio (→ desplazamientos); varias
       líneas por grupo: 2048/n la mejor (barrido en el shader). NO era: el acceso por columnas (sin cambio)
       ni la barrera de Vulkan ALL_COMMANDS (con una solo de SSBO, igual: quitada).
       ✅ (2026-10-27) PAREJAS: los campos en puntos (todos reales) van de dos en dos en una FFT compleja, sin
       las dos derivadas de φs repetidas, y cada etapa del lado derecho es UN pase punto a punto (18 → 9 FFT
       y ~60 → 7 pases por lado derecho; 335 → 99 por subpaso; rejillas 21 → 10): 16,0 → 8,35 ms. RADIX 4 en
       `fft2d.comp` (dos etapas en registros, media barrera): → 6,9-7,2 ms. Misma diferencia con la CPU
       (8,6e-6 a M 3). = ~0,29 ms/frame a 60 fps con la malla más alta.
       ✅ H2 AIRE (2026-10-27): `GpuHosOcean::setWind` (lo toma de la CPU en `load`). Jeffreys modo a modo en el
       pase final; ráfagas de Phillips con el MISMO ruido que la CPU (hash de 64 bits hecho con 32 bits:
       `umulExtended`, sin int64; campo a 6,6e-11 del de la CPU) y el MISMO calendario de renovación (la CPU lo
       repite al lanzar, en double, por evaluación: `uEvalK/Shift/Wt`), en la parte B de la FFT de φ² (sin FFT
       de más). Tabla de nodos del ruido (`O_GUST_LAT`, Σ P² ≈ 22 000 por renovación) + interpolación por punto:
       el hash en cada punto eran +3 ms, ahora +1,4. Test: Jeffreys solo y con ráfagas, 1,2e-5 de diferencia
       (GL y Vulkan). ⚠️ Cazado: el filtro de la CPU deja el modo k = 0 de las ráfagas (presión media: sube φs
       entero, un gauge que no mueve el agua); la GPU lo quitaba y φ salía un 1 % distinta con η igual.
       Coste N 256 M 3 con viento: 8,1-8,4 ms por 0,4 s de mar (~0,35 ms/frame).
       ✅ H3 ROTURA (2026-10-27): como `HosOcean::detectBreaking` al principio de cada subpaso. `O_BRK_SPEC` (señal
       analítica + pendientes, 7 FFT en tanda) → `O_BRK_SCAN` en UN grupo, en el MISMO orden que la CPU (Tian en
       orden de malla, luego Barthelemy; "dentro de otra" cuenta las nuevas): 256 hilos evalúan 256 puntos y el
       hilo 0 acepta en orden → `O_NU` (ν por punto) → 2ν·∇² en el lado derecho ((∇²η, ∇²φs) en la primera tanda
       de FFT). Roturas residentes en la GPU (binding 5, 2 048 como mucho); cuántas, en `collect`. Test: mar
       empinado (k·Hs/2 0,25) 20 s: 200 roturas en CPU y GPU (196 Barthelemy, 4 Tian, IGUALES), η a 2,2e-5, Hs
       0,5879 sin rotura → 0,5694 con ella (contraprueba). Coste N 256 M 3 con viento y rotura: 9,9 ms por 0,4 s
       (~0,41 ms/frame). Palanca pendiente: la detección solo necesita los N² puntos del estado y hace sus 7 FFT
       en la rellenada (4×). Siguiente: H4 en el juego.
       ⏳ H4 EN EL JUEGO (2026-10-27, Andoni: "bandas de viento"). HECHO, SIN PROBAR EN EL JUEGO:
       - `HosOcean::froudeScale` (exacto: test `hos_froude_scale`, s = 2 bit a bit, mismas 61 roturas;
         contraprueba φ ×s² en vez de ×s³ 0,22 m) y `HosOcean::coarsen` (N/2).
       - `GpuHosOcean` A GOTEO: `beginSubstep` + `recordPasses` (un subpaso repartido en frames: ningún frame
         paga los ~5 ms) y `display` cada frame: los DOS últimos estados enteros llevados a la hora del frame con
         la parte lineal y mezclados por la hora. Test: goteo = de golpe bit a bit; la vista en los extremos ES
         la física y no salta al llegar el siguiente (0,0 m); contraprueba: UN estado llevado h segundos se
         separa 3,2 cm de una ola de 22 cm (lo no lineal de 0,2 s: saltaría 4 veces por segundo).
       - `World/Water/OpenSea` (detrás de `HARUKA_WATER_HOS=1`, con `HARUKA_WATER_COLUMNS=1`): 4 bandas
         (2,5/5/10/20 m/s) cargadas del estado arrancado (`HARUKA_HOS_STATE`, o `bakes/hos_sea.bin`, o
         `assets/water/hos_sea.bin`) a N 128 (`HARUKA_HOS_N`) y escaladas por Froude; mapa de viento del clima
         (equirect 128×64, en rueda) en CPU y GPU; activas solo las bandas del viento a la vista (cámara + anillos
         a 20 y 60 km); dirección = la del viento junto a la cámara como viento de la FÍSICA de cada banda (si
         gira, el mar responde, no se gira el dibujo); trozo anclado bajo la cámara, recentrado cada 1 km con
         desplazamiento por banda (continuo); apagado donde fondo < ~λp/2. Render: `lib/open_sea.glsl` en
         `terrain_node_water.vert` (rama del estado: cota + pendiente en la normal), UBO 27 + SSBO 22/23 con
         rellenos. Colisión: `OpenSea::elevationAt` en `sampleWaterLevel` (la cota de la GPU devuelta un frame
         después, mismas cuentas).
       - ⚠️ El estado arrancado se copió a `Survival/build/bin/bakes/hos_sea.bin` para probar; cómo se distribuye
         (assets del motor, 2 MB) lo decide Andoni.
       ✅ VISTO EN EL JUEGO (2026-10-27). Funciona (vista 8 de `HARUKA_TERRAIN_V5_DEBUG`: todo el mar por la rama
       del estado; vista 7: la normal se mueve), pero Andoni: "el oleaje es minúsculo y no veo olas como tal".
       Medido, cuatro causas que se suman: (1) en 31.08,126.06 se nada en la COSTA (pocos m de fondo): HOS es
       agua honda y se apaga ahí (H5 pendiente); (2) el viento del juego es 3-5 m/s → Hs ~9 cm en el nuestro;
       (3) el mar arrancado va −64 % de Hs frente a lo observado (límite del HOS aceptado el 25-10): a 14 m/s Hs
       ~1,2 m frente a ~4 m real; (4) con N 128 no quedaba ninguna ola de < 5-20 m: solo ondulaciones largas
       (pendiente 5-6 %). Arreglado de paso: el mapa de viento se subía una vez y en Vulkan un Dynamic lleva una
       copia por frame (ahora cada frame). Captura: `HARUKA_HOS_WIND=<m/s>` fija el viento que lee el mar.
       ✅ N 256 por defecto (la nativa): algo más de relieve lejos, sigue suave cerca. 0,9-1,4 ms de GPU/frame con
       dos bandas a 14 m/s (45,10).
       ⏳ REGLA (Andoni, 27-10): "no tiene que estar especificado/hardcodeado que son olas, son fluidos". Fuera la
       "capa de olas cortas" (otro mar encima sin interactuar = dos fluidos pegados, pensar en olas). Revisado lo
       de H4 con esa regla, también va contra ella: el APAGADO por λp (`OpenSea::taper`, smoothstep de fondo/λp) y
       la MEZCLA de bandas por viento (suma con pesos de dos estados): sirven de andamio, no son el fluido. Lo que
       queda, todo del MISMO fluido:
       (a) RESOLUCIÓN del mismo fluido por px/ms (N 256 → 512/1024 donde los píxeles lo pidan y el ms lo deje):
           lo corto aparece porque la malla lo contiene, no porque se añada.
       (b) H5: UN fluido de lo hondo a la orilla — HOS y columnas intercambian el MISMO estado en su frontera
           (por validez física, kh), sin desvanecer nada a mano (quita `taper`).
       (c) EL DÉFICIT DEL ARRANQUE es del solver: el aire no llega a meter energía en las escalas cortas (límite de
           validez del HOS en la escala de la malla). Arreglarlo en la física del aire/agua, no reescalando.
       (d) Las bandas: mientras existan, que el reparto salga de la física (el viento que hay), y buscar cómo pasar
           a un estado de fluido por sitio sin sumar mares (pendiente de diseñar con Andoni).
       ⏳ H5 EN MARCHA (2026-10-27, Andoni: "si"):
       ✅ El CAUDAL de la columna del HOS en la vista de la GPU (Q̂ = i·k̂·φ̂s·tanh(kh), del mismo potencial, con φ
          mezclado igual que η): test `HosGpuStep` 4e-8 frente a la serie de Fourier (contraprueba de signo 0,55).
          `OpenSea::stateAt` (η, Q en el mundo, λ) con la vuelta a la CPU de las dos rejillas por banda.
       ✅ `WaterColumns::setRelaxation`: las celdas (y sus caras) se acercan al estado de fuera un α·w por paso
          (α = 1 − e^(−dt/τ)), al principio del paso (las forzadas se despiertan ese paso; la GPU asíncrona lo
          recoge con su subida por diferencias). Test `columns_relax_coast` (canal 20 m + talud 1:20): donde manda
          el de fuera las columnas lo siguen a 5 mm rms de 0,25 m; cruza lo hondo libre (0,253) y llega a 5 m de
          fondo (0,257); volumen 1e-4; sin relajación no llega nada. 173 tests de columnas OK.
       ✅ En el juego: el mar abierto se dibuja (y se nada) donde las columnas NO pueden contener ese fluido
          (resolución: `OpenSea::drawWeight`, celda/λ de 1/8 a 1/4; la celda de columnas del nodo va en `misc.z`
          desde `PlanetWater::view`), y las columnas se relajan hacia él donde SÍ pueden y el fondo es hondo para
          ellas (kh 2 → 3, el límite de una capa no hidrostática): la misma frontera vista desde los dos. FUERA el
          apagado por λp. Con la celda mínima de 4 m las columnas aún no contienen el mar de 10 m/s (λp 16 m):
          hoy la costa lleva el HOS (física de agua honda) hasta que afinen (px/ms, punto (a)).
       VISTO (31.08,126.06, 12 m/s): la vista 7 (normal) ya enseña el mar en la costa (antes lisa); la imagen
       sombreada casi no: mirando abajo desde el nadador domina el color del agua y la normal apenas cambia la luz.
       PENDIENTE: (1) el sombreado (cuánto lee la luz la forma de la superficie); (2) franja oscura en el horizonte
       a 12 m/s; (3) coste 2-4 ms con bandas de poco viento (trozos de 20 m: ω alta, subpaso 0,1 s) → lazo de ms;
       (4) columnas más finas que 4 m cerca de la cámara para que la orilla sea de ellas.
       ✅ (27-10) La franja oscura del horizonte: `harukaOceanShade` decidía "bajo el agua" POR FRAGMENTO (una cresta
          lejana que asoma tras el horizonte se ve desde debajo de su plano tangente); ahora lo decide quien llama
          (`eyeInWater`; el pase de agua lo sabe por la CPU: ojo frente a la cota que se nada, `WaterDraw.y`; −1 =
          la regla de antes). Visto: el nadador SUBE Y BAJA con las olas (ojo de −0,96 a −0,13 m, 5-24 cm sobre su
          agua): la colisión es el mismo campo que se dibuja.
       ✅ (27-10) La normal por píxel a media distancia volvía a NINGUNA pendiente de mar (`− gSea·keep`) en vez de a
          la del vértice: el mar salía liso (1 nivel de luz de variación → 5-7).
       ⏳ POR QUÉ AÚN NO HAY "OLAS COMO TAL" (Andoni: "lo que haga que haya posibilidad de olas como tal"), medido:
          la pendiente rms de nuestro mar a 12 m/s es ≈ 0,04 (λ 30-60 m, σ 0,25 m) y la de uno real ≈ 0,25 (Cox-Munk,
          σ² ≈ 0,003 + 0,00512·U): la ponen las escalas cortas (cm-m), que la malla no tiene; y la energía va −64 %
          (a 3-5 m/s, Hs ~10 cm frente a ~0,5 m real). LA MISMA RAÍZ: el viento mete su energía en λp/9..λp/2 y el
          trozo no lo tiene, así que el mar crece poco. Más N en el mismo trozo NO: la serie HOS diverge en la escala
          de la malla con mar empinado (k_máx·Hs ≤ 2: con Hs 1 m, celda ≥ ~1,6 m).
          PROPUESTA: un DOMINIO FINO del MISMO fluido que viaja sobre la superficie del grueso (su cota medida desde
          ella, no desde z = 0: esquiva el límite), con el movimiento, la aceleración y la pendiente del grueso como
          fondo, lo corto resuelto con su física y su viento; DE IDA Y VUELTA (lo que el viento mete en lo corto pasa
          a lo largo: es como crece el mar de verdad). Validación como test (crecimiento por fetch, pendientes de
          Cox-Munk), nunca como entrada. Arranques largos de CPU para probarlo.
          Andoni (27-10): "antes, lo barato" (el lazo de ms y columnas más finas en la orilla); el dominio fino después.
          ⏳ (30-10) EL DOMINIO FINO, EN MARCHA. Andoni eligió el diseño A ("dos lupas") y dejó lanzar los arranques largos.
          Antes, el punto (a) (más malla en el mismo trozo) se descartó MEDIDO: el estado servido (N 256, L 326 m, Hs 0,42
          m a 10 m/s) está en k_máx·Hs = 1,02; N 512 → 2,05 (donde el arranque reventó), N 1024 → 4,1; y con el mar a su
          tamaño real ni N 256 valdría. Hitos:
          ✅ F1 EL MARCO (`HosOcean::setRide`): un trozo MATERIAL pegado a la superficie de otro mar: g_eff normal a ella
             (en la superficie libre la fuerza tangente es 0: la inclinación se va sola), su lado se estira con el flujo
             largo (los k se mueven), su agua se aplasta (−(exx+eyy)·η). Ninguna fórmula de olas. La cuenta de energía da
             dE/dt = −(3/2)·D·E (= −E·div u − S_xx·∂u/∂x) y con la acción a, k ∝ 1 + ε·cos θ. Test `hos_riding_modulation`
             (ola corta de 0,25 m sobre una de 40 m): modulación 0,0500 / 0,1000 con ε 0,05 / 0,1 (Longuet-Higgins y
             Stewart: lo mismo), en fase, k igual; sin marco 0. Sin estirar, los k bit a bit como antes.
          ⏳ F2 GRUESO → FINO (CPU):
             ✅ `HosOcean::frameAt(x, y, kMax)`: el marco lineal de un mar en un punto (u = ∇φs, e_ij = −k_i·k_j·φ̂,
                a_z = −g·Kt·η̂), solo modos |k| ≤ kMax. Test `hos_surface_frame` (ola en x y en diagonal + una corta
                excluida): 1,7e-15.
             ✅ `Physics/Fluid/FineSea`: el trozo fino material (sigue un punto de la superficie gruesa, marco de
                principio a fin del paso interpolado en el RK4, ejes del trozo = viento, sin cizalla). RE-ANCLAJE: en un
                mar aleatorio el estiramiento acumulado camina al azar (mezcla); se devuelve ln(L/L0) a 0 con τ 60 s.
                Contraprueba `fine_calm_coarse`: grueso en calma → el HOS de siempre bit a bit (0 de 1024 modos).
             ⏳ ARRANQUE (`fine_spinup`, Andoni dejó lanzarlo): grueso = hos_sea_n256seed (10 m/s) a N 128, fino L/32 =
                10,2 m, N 128 (celda 8 cm), desde la CALMA. 1,45 s de CPU por s de mar. En 20 s: aún calma (la semilla de
                Phillips tarda, como el grueso: g·t/U ~400-800), estiramiento 1,2 %. LANZADO 30-10 a 3600 s:
                `cd build && FINE_SPINUP_T=3600 FINE_SAVE=bakes/fine_u10 ./bakes/fine_bin/haruka_tests fine_spinup >
                bakes/fine_u10.log` (relanzar = sigue). Mide: pendiente² total frente a Cox-Munk (0,054; solo grueso 0,0025).
                PARADO por Andoni en t 300 s (g·t/U 294): el fino AÚN EN CALMA (Hs < 5e-5 m), grueso 0,0021. Punto de
                control en bakes/fine_u10_{fino,grueso}.bin (relanzar el comando sigue desde ahí). Por mirar antes de
                relanzar: si la semilla (ráfagas de Phillips) levanta algo en un trozo de 10 m (el grueso desde la calma
                iba retrasado hasta g·t/U ~400 con la misma celda; si a ~800 sigue en 0, es la semilla, no el tiempo).
                MIRADO (30-10 noche, Hs ahora en %e): NO es 0, crece EXPONENCIAL (Jeffreys sobre la semilla forzada):
                Hs 4,26e-5 m (330 s) → 7,78e-5 (390 s), ×1,83 en 60 s (energía e-fold ~50 s); pendiente² 2,65e-9 →
                1,24e-8 (×4,7: lo corto crece más deprisa, como Plant). La semilla arranca a ~p/(ρw·g) ≈ 5e-5 m: es
                tiempo, no un fallo. Estimado: se nota hacia t ~900-1000 s. RELANZADO desde 390 s a 3600 s (mismo
                comando, binario nuevo en bakes/fine_bin, log añadido a bakes/fine_u10.log).
                RESULTADO (desde la calma): lo exponencial acaba a ~800 s; la PENDIENTE² SE QUEDA en 0,017-0,020 (la
                frena la rotura; Cox-Munk 0,054 cuenta también lo < 0,64 m que aquí no tiene viento), pero Hs SIGUE
                SUBIENDO (0,068 m a 810 s → 0,139 a 1 230): la energía se amontona en los modos más largos del trozo,
                sin salida (es lo que F3 tiene que llevar al grueso). Desde 810 s k_máx·Hs > 2 (5,5 a 1 230): fuera de
                la validez de HOS, lo de ahí no vale. Sin F3, solo la pendiente² tiene atractor.
                CAOS (Andoni: "se puede crear caos y así reducir la cantidad de días"): `FINE_SEED=s` (+ `FINE_SEED_KH`,
                k_máx·Hs inicial, 1): amplitud plana y fase al azar en los modos con viento (|k| ≤ windKMax), φs = 0.
                Sembrar por pendiente (0,1) dio k_máx·Hs 7 y NaN al primer paso: la semilla la pone la regla de
                validez. 20 s aguanta (kH 0,7, 3 roturas). Carrera a 300 s: bakes/fine_u10_caos.log: pendiente² 0,021
                a 180 s, 0,019 a 300 s = el MISMO tope que desde la calma (que llegó a 810 s): ×4,5 antes. Hs se
                amontona igual (0,095 m a 300 s).
                L/16 N 128 (Andoni: "prueba con 128"; 20,4 m, celda 16 cm, viento desde λ 1,27 m), con caos, 600 s
                (bakes/fine_u10_l16.log, 0,9 s CPU por s de mar): pendiente² 0,0010 → 0,0134 y aplanándose (lo más
                corto, lo que crece más deprisa, aquí no tiene viento); Hs SE AMONTONA OTRA VEZ (0,037 → 0,123 m) y
                k_máx·Hs pasa de 2 a 480 s. Estiramiento 0,001 (el marco solo con λ ≥ 41 m). CONCLUSIÓN: sin salida a
                escalas más largas el trozo fino no tiene estado válido de equilibrio a ningún tamaño: F3 es necesario.
             · Pendiente: viento relativo a la superficie (U − u), cizalla, dónde va el trozo en el juego (bajo la cámara,
                re-sembrado al alejarse).
          ⏳ F3 FINO ↔ GRUESO (Andoni 30-10: "tu recomendación" = fuentes, no relajar el estado como H5; fino L/16 N 128).
             "Un trozo sigue UN punto, el grueso necesita todos": el grueso ya es ESTADÍSTICO (trozo periódico servido
             por todas partes), así que lo que necesita del fino es la estadística por escala, y el trozo material
             recorre todas las fases del grueso (ergódico).
             ✅ `FineSea::exchange` (+ `band`, `Params::exchangeS`/`bandCells`): la banda que tienen los dos (desde donde
                acaba el marco, λ < 2·L_f, hasta 3 celdas gruesas) se intercambia ENERGÍA por intervalo (2 de |k| × 8
                direcciones, en los ejes del grueso): lo que uno tiene de más pasa al otro con τ, cada lado conserva sus
                fases. Conservativo por área. Dirección de cada ola por su par: A = ½(η̂ + i·ω/g·φ̂) hacia +k, B hacia −k
                (el campo sigue real). Intervalo vacío en un lado: espera. Es la SALIDA que le faltaba al fino.
                Test `fine_exchange` (sin pasos, trozo girado 30°): energía +1,75e-15, cada intervalo e^(−t/τ) a 3e-15,
                fuera de banda y lo que no se intercambia bit a bit, hermiticidad 1e-17. `fine_calm_coarse` sigue bit a bit.
             ⏳ Carrera con F3 (`FINE_EXCHANGE=20`, L/16 N 128, caos, 600 s): bakes/fine_u10_l16x.log frente a
                fine_u10_l16.log (sin F3). Se mira: ¿deja de amontonarse Hs del fino (k_máx·Hs < 2)?, ¿sube la banda
                del grueso?, pendiente².
                ❌ MAL (medido 30-10, parada a 360 s): en 60 s pasó 4,65e-2 del grueso al fino (grueso Hs 0,36 → 0,30,
                fino 0,28 m con k_máx·Hs 5,5). `fine_band_budget` (FINE_BUDGET=bakes/fine_u10_l16): la banda del grueso
                tiene ~5 000× la del fino (8,5e-2 frente a 1,7e-5): la banda llega a λ 2·L = 41 m = el PICO del grueso;
                y la energía del fino NO está en sus modos largos (lo supuse sin medir) sino en λ 1-7 m. Rotura en la
                banda ~0 en los dos (0 roturas del grueso en 10 s): no es ella. ERROR DE FONDO: las dos copias son LAS
                MISMAS olas; conservar la suma = doble inercia y fuentes promediadas (cuenta doble todo, viento incluido).
             ✅ (Andoni: "correcto") UN DUEÑO POR ESCALA, hecho: `HosOcean::setForeignBand` (en la banda no pone su
                aire ni su rotura; la viscosidad va aparte solo si hay banda: sin ella, bit a bit), `setBandRates` (tasa
                por OLA, A hacia +k / B hacia −k, dA/dt += ½γA), `sourceTendency` (aire + rotura término a término).
                `FineSea::exchange`: copia (λ ≥ 3 celdas gruesas) del trozo relajada al grueso con τ (el grueso no se
                toca); fuentes del trozo (3-8 celdas gruesas) medidas sobre la copia, promediadas 10 s, al grueso.
                Tests: `hos_band_rates` (×1,648721 = e^(γt); la otra ola ×0,9999999), `fine_exchange` (grueso intacto,
                copia e^-1 a 1e-14, fuera bit a bit, hermiticidad 3e-18, tasas solo en banda, signo del aire 382 olas
                sin fallo). OJO al medir sin pasos: Phillips congelado y el cruce Re(A*·B) del abrigo (gira a 2ω) no
                promedian — la prueba usa solo abrigo y una ola por modo.
                Carrera: grueso N 256, fino L/16 N 128, caos, τ 20 s, 600 s → bakes/fine_u10_f3.log.
                ❌ PARADA (y τ 10/40) a 60 s: fino Hs 0,41 m, k_máx·Hs 8: la copia (hasta λ 41 m) se trae TODO el grueso
                (0,107 = g·Hs²/16). Espectro del servido (N 256): PICO λ 16 m (mar joven, el −64 %); Hs(λ<3,8) 0,007,
                (<7,7) 0,077, (<10) 0,127, todo 0,416 m. Un nivel de celda dx solo aguanta Hs ≤ 2·dx/π en su η (16 cm →
                0,10 m: del grueso solo caben λ ≲ 8 m). LÍMITE DE FONDO: cada lupa lleva en su η solo lo que cabe en su
                celda; lo más largo, en el marco (λ ≥ 2·L) → la lupa PEQUEÑA, ~20-30 celdas (16 cm → L ≈ 5 m, N 32), y
                varios niveles hasta los cm (×8-16 cada uno; `FineSea` se puede pegar a otro `FineSea::sea()`).
             ✅ LA CASCADA DESDE LO CORTO, medida: `HosOcean::nonlinearTendency`; en `exchange`, lo no lineal de la copia
                del estado entero menos el del estado sin lo corto; con `Params::cascade` (FINE_CASCADE=1) pasa al grueso
                como tasa en toda la copia. Test `fine_cascade` (sin olas cortas ~0: 3,9e-20 frente a −4,2e-7). Sin medir
                aún en un estado válido.
             · PROPUESTA (pendiente de Andoni): el tamaño de cada lupa por la regla de validez (L máximo con k_máx·Hs ≤
                2); primer nivel 16 cm, L ≈ 5 m, N 32; carrera F3 y luego con cascada.
             · (lo de antes, ya hecho) PROPUESTA: UN DUEÑO por escala. Grueso N 256 (el servido, celda 1,27 m); banda de 3
                celdas gruesas (3,8 m) a L_f/2 (10 m), lejos del pico; en el fino la banda es COPIA que sigue al grueso
                (no conservativa); el grueso recibe por intervalo las FUENTES que mide el fino (viento + rotura, término
                a término) y apaga las suyas en la banda. Falta: la cascada desde lo corto (medirla aparte).
          ⏳ (31-10) LA ESCALERA DE LUPAS (`Physics/Fluid/SeaLadder`; Andoni 31-10: tamaño de cada nivel DEL ESPECTRO DEL
             PADRE, nivel capilar DESPUÉS, validar con Cox-Munk CON MANCHA ahora (0,008 + 0,00156·U) y LIMPIA cuando haya
             capilar). Hecho: `SeaLadder` (niveles `FineSea` encadenados, `sizeFor` = la L más grande con
             k_máx·Hs_padre(λ < 2L) ≤ `khTarget`, entre 3 celdas del padre y 4× más fino; si no hay, la más pequeña,
             marcada), marco ENCADENADO (`SurfaceFrame::g`: un nivel siente g_eff y estiramiento de todos los de encima;
             sin marco bit a bit), `ownedBand`/`meanSquareSlope` (cada escala UNA vez, en su dueño), `FineSea::seedChaos`
             (directo en Fourier; `fine_spinup` lo usa). Tests: `ladder_calm_nested` (bit a bit), `ladder_sizing`,
             `ladder_spinup` (`LADDER_T`, `_N`, `_SEED`, `_TAU`, `_KH`, `_GROW_S`, `_DT`). Los F de siempre siguen OK.
             ❗ MEDIDO: con N FIJO (32) LA REGLA NO SE PUEDE CUMPLIR en un mar saturado. Con espectro de Phillips
                (|η̂|² ∝ k⁻⁴) k_máx·Hs(λ < 2L) NO depende de L (test: 0,447 / 0,424 en toda la rejilla): vale
                ≈ √B·λ_c/dx, es decir, un nivel solo aguanta en su η olas de λ ≲ 2/√B celdas (B 0,007, el que alcanzó el
                trozo fino: ~24 celdas) → con el marco desde 2L, L ≲ 12 celdas: N 8-16, no 32. El grueso servido está en
                B ≈ 0,001 (joven): sobre él el nivel 0 sale en el mínimo (3,8 m, k_máx·Hs del padre 1,97).
                `ladder_spinup` 10 s (N 32, paso 0,02): estable, nivel 0 k_máx·Hs 0,99 → 0,66 (la semilla se va), total
                0,0035 frente a mancha 0,0236; 9,8 s CPU por s de mar (el grueso N 256 a paso 0,02: ahora 0,1 por defecto).
             ✅ (Andoni: "si") N TAMBIÉN DEL ESPECTRO: `SeaLadder::sizeFor` = la N más grande (32 → 16 → 8) con lado
                válido; si ninguna, 8 en su lado mínimo, marcado. `minRatio` 2,5 (con N 8 el lado mínimo, 3 celdas del
                padre, es 8/3) y TOPE L ≤ L_padre/2 (el marco, λ ≥ 2L, tiene que caber en el padre: sin él un nivel
                sobre otro en calma salía MÁS GRANDE que su padre). Test `ladder_sizing`: saturado ×3 → N 16 válido; ×12
                → N 8 marcado. Sobre el mar servido el nivel 0 sale N 16, L 3,82 m (padre 0,98: válido).
             ❌ 1ª CARRERA (bakes/ladder_u10_n32_revento.log): nivel 0 N 16 válido todo el rato (0,5-0,8); nivel 1 nació
                N 32 (su padre traía 0,25) y sus escalas propias SATURARON: k_máx·Hs 2,3 (30 s) → 6,2 (60 s) → NaN a
                127 s (≈ √B·2N con B ≈ 0,009). El padre no ve lo que el viento levanta en el hijo.
             ✅ LAZO DE VALIDEZ (`SeaLadder::step`, `khLimit` 2): un nivel que lo pasa baja a N/2 (`coarsen`, mismo lado), los
                de debajo se quitan (`dropBelow`, con su banda y tasas) y vuelven a crecer. `HosOcean::remesh` ahora
                conserva el marco y el estiramiento (antes `init` los borraba: un trozo engrosado se soltaba de su padre).
                Test `ladder_validity_loop`.
             ❌ 2ª CARRERA (bakes/ladder_u10_lazo_revento.log): el lazo bajó el nivel 1 de 32 → 16 → 8 y ahí VALE (0,8-1,2,
                suyo 0,010-0,022). Con 3 niveles, a 240 s, TOTAL 0,0241 frente a mancha 0,0236. Pero el nivel 2 nació
                N 8 SIN tamaño válido (su padre traía 2,45 en su banda) y reventó a 280 s (ya en N mínima: sin salida).
                → Arreglo: en N mínima y sin valer, el nivel se QUITA y la escalera no baja de ahí (`maxDepth`;
                `ladder_validity_loop` lo prueba).
             ❗ NINGÚN NIVEL ROMPE (rot 0 en todos, toda la carrera). k_máx·Hs no es pendiente: la rms del nivel 1 es
                ~0,13, lejos de los criterios de rotura (pendiente 0,95, u/c 0,85, crestas de pocas celdas con N 8). Sin la
                microrrotura que frena lo corto, las escalas propias saturan de más (B ≈ 0,017 en el nivel 1 frente a
                ~0,008 real) y eso es lo que saca de la validez a los niveles de debajo. PREGUNTA PARA ANDONI: cómo
                disipar en los niveles pequeños (rotura que no necesite resolver la cresta).
             ✅ 3ª CARRERA (sin saturación, con el quitado; bakes/ladder_u10_sin_sat.log): estable 600 s, pero la escalera
                SE DESMONTA: nivel 2 quitado a 253 s; 2 niveles (N 16 + N 8, celda 10,5 cm) con TOTAL 0,018-0,021 (mancha
                0,0236) hasta 570 s; a 582 s el nivel 0 también pasa de 2, baja a N 8 y se lleva el 1. Sin disipación lo
                corto sigue subiendo.
             ✅ (Andoni: "lo más versátil sin dejarse los dientes en rendimiento") DISIPACIÓN POR SATURACIÓN
                (`HosOcean::setSaturationSink`, Ardhuin et al. 2010 / ST4): Γ = 2,2e-4·ω·((B − B_r)/B_r)², B_r 9e-4,
                B = ∫k³F·cos² en ±80°, por intervalos (razón 1,25 × 10°) en cada subpaso, O(N²). Apagada por defecto (el
                grueso y la GPU igual), encendida en los niveles (`SeaLadder::Params::saturation`), fuera de la banda
                ajena, contada en `sourceTendency`. Test `hos_saturation_sink` (bajo el umbral 0; encima, la tasa de
                sourceTendency a 1 %).
             ✅ 4ª CARRERA (con saturación, bakes/ladder_u10.log): 600 s sin reventar, 2 NIVELES ESTABLES hasta el final
                (nivel 0 N 16 k_máx·Hs 0,7-1,0 y 15 roturas resueltas; nivel 1 N 8 0,5-0,6, su pendiente² 0,002-0,009 frente
                a 0,009-0,015 sin saturación). El nivel 2 nace sin tamaño válido (padre 1,7) y se quita a 256 s igual que
                sin saturación. TOTAL 0,009-0,012 frente a mancha 0,0236: faltan las escalas de < 10 cm.
             ✅ (Andoni: "banda del padre al marco") el corte del marco ya no es fijo: `SeaLadder::frameFor` = el corte más
                bajo (≥ π/L, ≤ 3 celdas del padre) con el que lo del padre por encima cabe en la cota; `sizeFor` lo usa
                si ninguna N vale con el marco de siempre (la opción que MENOS estira el marco, L·k_marco/π); el lazo lo
                prueba antes de quitar un nivel en N mínima. `FineSea::setFrameKMax` + vaciado de esos modos en cada paso
                (con el corte de siempre no hay ninguno: bit a bit). Test `ladder_sizing` (×12 → N 8, marco ×1,25; energía
                en lo corto → marcado). Lo que la dinámica empuja a los modos del marco se pierde (sin medir).
             ✅ 5ª CARRERA (marco con banda, bakes/ladder_u10_marco.log): el nivel 2 NACE VÁLIDO (marco ×1,53, padre 0,22)
                pero pasa de 2 en ~20 s y se quita (231,8 s): lo que sobra son SUS escalas (4-34 cm), el marco no ayuda.
                2 niveles hasta 540 s (TOTAL 0,009-0,0125); a 563 s el nivel 0 salta de 1,0 a > 2 en ~20 s (como en la 3ª
                a 582 s) y baja a N 8. ESTIMA del equilibrio con saturación a λ ~10 cm (Plant γ = 0,04(u*/c)²ω frente a
                ST4): B ≈ 13·B_r ≈ 0,011 → con N 8, k_máx·Hs ≈ 16·√B ≈ 1,7: al borde del límite 2 por la física, no por
                la semilla. Prueba de la semilla (k_máx·Hs 0,1, `LADDER_SEED_KH`) → bakes/ladder_u10_semilla01.log.
                Reventones medidos: 2,3 aguanta, 3,6 revienta en 10 s → el límite real está entre 2 y ~3,5.
             ✅ PRUEBA DE LA SEMILLA (k_máx·Hs 0,1; bakes/ladder_u10_semilla01.log): CONFIRMADO que es la física. Los
                niveles profundos nacen casi en calma (0,03-0,2) y aun así sus escalas propias crecen y pasan de 2
                (172, 208, 217, 324 s); acaba en 2 niveles. (Al engrosar N 16 → 8 se pierde casi todo lo suyo: 0,06.)
             ✅ (01-11, Andoni: "parar en 10 cm y F4") la escalera se queda en lo que aguanta (2 niveles, ~10 cm); lo de
                menos de 10 cm, con el nivel capilar (después).
             (comando de la 4ª:) 600 s, un nivel cada 60 s, caos, τ 20 s → build/bakes/ladder_u10.log (binario
                congelado en bakes/ladder_bin). Se mira: k_máx·Hs de cada nivel ≤ 2, pendiente² total frente a mancha
                0,0236. Relanzar: `cd build && LADDER_T=600 LADDER_GROW_S=60 ./bakes/ladder_bin/haruka_tests
                ladder_spinup > bakes/ladder_u10.log`.
          ⏳ (01-11) F4, LA ESCALERA EN EL JUEGO (`World/Water/OpenSea`, SIN PROBAR EN EL JUEGO):
             · DÓNDE CORRE: en la CPU, en un TRABAJO DE FONDO (`Core::Jobs`, Background) a paso de 0,1 s (`kLadderDt`; cada
               nivel lo parte en ω·h ≤ 2), una escalera bajo cada banda viva; lo que se ve, la foto del último paso
               llevada a la hora del frame con la parte lineal (como `GpuHosOcean::display`). El grueso que ve es un ESPEJO del de la GPU: `GpuHosOcean::requestState`
               cada `kMirrorS` (2 s, la misma petición que el cambio de malla) y entre vueltas `HosOcean::carryLinear`
               (solo los modos del marco; lo demás solo se mira en energía, que lo lineal no cambia). Un paso por frame
               (`SeaLadder::step(dt, avanzaGrueso)`). Crece con caos, un nivel cada `kGrowS` (20 s), hasta `kLevels` (3).
             · DIBUJO: lo SUYO de cada nivel (`ownedBand`) a kUp·N puntos (DFT separable, exacta en Fourier), detrás del
               mapa de viento en el SSBO 23; en mosaico periódico desde su punto material y en sus ejes (encadenados
               nivel a nivel; el recentrado del trozo se descuenta: `Band::wrap`). Solo donde el píxel lo resuelve (celda
               del nivel ≥ píxel, `footM`): en el fragmento (la normal), no en el vértice (la malla no lo lleva).
             · COLISIÓN: `elevationAt` suma los niveles enteros (`levelsEta`, mismas cuentas que `lib/open_sea.glsl`).
             ✅ (01-11) F4b, LA VUELTA AL GRUESO DE LA GPU: `hos_ocean.comp` con banda ajena (`uForeign`: sin ráfagas ni
               abrigo en |k| ∈ [kLo, kHi]) y las tasas ola a ola (SSBO 6, `GpuHosOcean::setForeignBand/setBandRates`;
               `load` las toma de la referencia). En el juego el nivel 0 las mide en sí mismo y las deja en el espejo;
               al acabar cada trabajo de la escalera, si son nuevas (`HosOcean::bandRatesVersion`), van a la GPU
               (`OpenSea::pushRates`; con otra malla en la GPU que en el espejo, sin banda). Test `HosGpuStep` (VK y GL):
               mismo mar que la CPU con banda y tasas (1,5e-5), contraprueba 0,46. OJO, aprendido: las tasas tienen que
               ser de la OLA por dirección (rateA(−k) = rateB(k)); otras dejan el campo no real y la GPU (dos campos
               reales por rejilla) revienta. Diferencia que queda: la viscosidad de rotura en la banda sí va en la GPU
               (la CPU la quita; medido ~0 en la banda, F3).
             · El viento al girar: los niveles no se giran, su viento sí (`SeaLadder::setWind`).
             · MEDIDO (01-11): `ladder_mirror` (config. del juego) 132 ms de CPU por s de mar y banda, en el trabajo de fondo
               (~13 % de un núcleo); casi todo el paso del nivel N 32 (5,3 ms/subpaso; N 16: 1,2). Primera versión con
               un paso por frame y en el hilo del frame: 11 ms/frame → fuera. `exchange` sin tasas al grueso ni medida
               de la cascada (`FineSea::Params::sendRates/measureCascade`, `SeaLadder::Params::coarseRates/
               exchangeEveryS`; por defecto como siempre): 4,3 → ~1 ms. En el juego (31.08,126.06, 10 m/s): 2-3 niveles,
               sin reventar; el frame paga 0,11-0,33 ms (la FFT de las mallas de dibujo; con DFT directa eran 1-8,7 ms).
             ✅ (01-11) EL PASO HOS EN LA CPU, MÁS BARATO (sin cambiar la física; HosGpuStep da las mismas cifras CPU/GPU):
               dos campos reales por FFT (`toPhys2`/`toSpecP2`, como la GPU), las ∂z de cada φ^(m) una sola vez (`m_D`:
               las usaban φ^(m+1) y W por separado), FFT solo donde hay algo (`inverseBand`/`forwardBand`), columnas
               fila contra fila (vectorizadas) y sin `pow` en la tabla de ∂z. Medido (`hos_cost_small`, máquina libre):
               nivel N 32 5,5 → 2,5 ms/subpaso, N 16 1,24 → 0,60; escalera (`ladder_mirror`) 136 → 62 ms de CPU por s
               de mar; grueso N 256 en CPU 1318 → 435 ms/paso; suite Physics/Fluid 907 → 488 s. Lo que queda: FFT ~40 %,
               cuerpo del lado derecho ~18 %.
             ✅ (01-11) LAS RÁFAGAS, BIT A BIT IGUALES Y CASI GRATIS (`refreshGusts`): octavas con P = 1 (más largas que el
               trozo: ruido constante) sin recorrer puntos, x e y del ruido por columna y por fila, hashes de los P×P
               nodos en tabla, filtro con FFT por banda, y nada con Phillips 0. Huellas del estado idénticas en los 8
               casos de `hos_cost_small` (`HOS_COST_SUM=1`). Ráfagas ~0,5 → ~0,03 ms/subpaso; N 32 2,45 → 2,0 ms/
               subpaso; escalera 62 → 51 ms de CPU por s de mar. Suite Physics/Fluid 209 OK.
             ✅ (01-11) LA FFT Y EL CUERPO DEL LADO DERECHO, BIT A BIT IGUALES (huellas de `hos_cost_small` idénticas):
               FFT: etapas radix 2 de dos en dos (4 filas por pasada, mismas cuentas), twiddles seguidos por etapa, w = 1
               sin multiplicar, pase de filas como columnas tras `transposeRev` (trasponer + bits invertidos en una
               pasada); repartir la FFT solo con n ≥ 512 (`Fft2::kMinParN`: a 256 los ayudantes tardaban más en despertar
               que el pase y repartida iba más lenta). Cuerpo: multiplicadores reales/imaginarios con aritmética real
               (`Mul`, sin el producto complejo ni su NaN), −k², −k y pad/unpad en tablas, bucles vectorizados, las
               pasadas de W/W²/tendencias por tramos repartidos. N 32 2,0 → 1,38 ms/subpaso (desde 5,5 hoy), N 16
               0,39 → 0,35. `hos_cost_small` mide también la FFT sola en serie y repartida.
             ✅ (01-11) EL RESTO DEL PASO, BIT A BIT IGUAL: los coeficientes de la parte lineal (cos/sin por modo) una vez
               por τ mientras no cambien las ω (el RK4 usaba h/2 y h 6 veces por subpaso), `maxOmega` guardado,
               `dzMult(k, 1)` sin `pow`, vectores del RK4 de la casa. N 32 1,38 → 1,29 ms/subpaso (orden 1: 0,44 →
               0,26). `hos_parallel_same` pasa a N 256 (la malla en que se reparte: x1,5; con N 128 la FFT ya no se
               reparte y el reparto daba x1,0-1,2, en el filo del test).
             ✅ (01-11) LA SATURACIÓN, BIT A BIT IGUAL: intervalos guardados mientras no cambien los k (`saturationBins`; con
               marco se rehacen cada subpaso), convolución sin los pesos cero, una exp por intervalo al aplicarla, sin
               reservar memoria. Ya era poco: 0,050 → ~0,042 ms/subpaso en N 32 (~3 % del paso). Lo que queda son los
               log/atan2 de los intervalos, que con el trozo estirándose hay que rehacer (más barato cambiaría algún modo
               de intervalo en las fronteras).
             ✅ (01-11) Y LOS INTERVALOS SIN log NI atan2, BIT A BIT IGUALES: el anillo una vez por (|i|, |j|) (|k| es el
               mismo double con los cuatro signos) y por comparación con los bordes kMin·1,25ʳ; la dirección por el
               cuadrante (signos) y productos cruzados con los bordes de 10°; los ejes, cuatro constantes. Se fía solo a
               más de 1e-9 de un borde (la cuenta de siempre yerra ~1e-14); si no, log/atan2 de siempre: 0 modos en
               `hos_cost_small` (`saturationFallbacks`). `HOS_SAT_VERIFY=1` compara cada modo con la cuenta de siempre:
               0 discrepancias en hos_saturation_sink, ladder_*, fine_*, hos_cost_small. (Comprobado aparte que en esta
               libm atan2(−y, x) = −atan2(y, x) bit a bit, ~3·10⁶ pares.)
             ✅ (01-11) La detección de roturas sin atan2 ni cos por punto (cos(arg Z) ≥ 0,92 como (Re Z)²/|Z|² frente a
               0,92², con margen y la cuenta de siempre dentro): mismas roturas (233, 42,0 %; 4 a N 256), mismas huellas.
             · PENDIENTE: VERLO de cerca sobre agua honda (con la captura automática la cámara queda bajo el agua en
               31.08,126.06, y en la orilla 31.08,126.10 el HOS está apagado por el fondo). 
          · Validación: pendientes de Cox-Munk, crecimiento por fetch (JONSWAP), energía sin viento.
       ✅ (27-10, SIN PROBAR EN EL JUEGO) EL LAZO DE MS del mar abierto: ms de GPU de `agua.marAbierto` por ventanas de
          1 s frente a `HARUKA_HOS_BUDGET_MS` (1 por defecto); por encima, la banda más cara (la de menos viento: trozo
          pequeño, subpasos cortos) baja su malla a la mitad; con holgura (< 60 %), la de más viento sube (hasta la del
          estado, 256); uno a la vez, 3 s entre cambios. El cambio: `GpuHosOcean::requestState`/`pollState` (la vuelta
          del estado sin parar el frame), `coarsen`/`refine` exactos en los modos que quedan, `load`. Cada banda con su
          malla: el hueco del buffer es el de la más fina, la malla de cada una va en `uSeaBandK[b].y`. GL no tiene
          timestamps: ahí la malla no se mueve.
       ✅ (27-10, SIN PROBAR EN EL JUEGO) `PlanetWater::kMinCellM` 4 → 1 m: el reparto por px y su lazo de ms deciden
          cuánto se afina junto a la cámara.
       ⚠️ `columns_cost_awake` 18,5-19,6 ns (umbral 18) también con la máquina libre; A/B intercalado con un binario SIN
          la relajación: igual (18,5-19,6 frente a 18,5-18,8) → no es la relajación; ya estaba (¿otro cambio sin
          commit, o la máquina?). Pendiente de mirar aparte.
       MEDIDO EN EL JUEGO (27-10, máquina libre, 31.08,126.06):
       - Lazo de ms del mar abierto: bajaba todas las mallas a 32 con el coste clavado en 1,3-1,6 ms y el mar
         desaparecía (rms 0,5 cm a 12 m/s): había un COSTE FIJO — la vuelta a la CPU copiaba el hueco entero de cada
         banda (2 × 512², ~8 MB/frame). Arreglado (solo lo que usa la banda) → 1,1 ms con mallas 128/256 a 12 m/s, rms
         0,13 m. Suelo del lazo: malla 128 (`kMinN`).
       - Columnas con celda de 1 m: 100-150 ms/frame en CPU con 12 m/s (la relajación despierta teselas de nivel 18
         con su solve no hidrostático); con las columnas en GPU (`HARUKA_WATER_GPU=1`) Vulkan avisó "anillo de
         descriptor sets agotado: > 2048 draws" y un frame tardó 2 s (sin reinicio de la GPU en el kernel): cada
         dispatch consume un set (UBO por pase), y el solve NH (~11 pases × hasta 200 vueltas) + el goteo del HOS
         pasan de 2048. VUELTO a 4 m: 0,7-1,3 ms/frame (picos 17-20 ms), igual con y sin mar abierto.
       SIGUIENTE para que la orilla sea de las columnas: (1) el RHI de Vulkan sin un set por dispatch (o un tope de
       dispatches por frame del que se entere quien graba), (2) el solve NH de las columnas finas en la GPU, (3) bajar
       `kMinCellM` con el lazo de ms decidiendo.
       ⏳ (27-10, Andoni: "arregla primero este problema de rendimiento") (1) DISEÑO, SIN EMPEZAR: caché de descriptor
          sets POR CONTENIDO en `VKContext`. Hoy cada bind tras un draw estrena un set del anillo (`nextDescSet`,
          `kDescRing` 2048 por frame en vuelo; cada set reserva 96 descriptores) y `flushShadowInto` + escritura por
          bind. Cambio: los `bind*` solo actualizan `m_shadowUbo/Ssbo/Tex` y marcan sucio (la transición de layout de
          `bindTexture` se queda); `ensurePipeline` busca un set con EXACTAMENTE ese estado (hash de los tres mapas +
          comparación completa contra colisiones) en un pool PROPIO; si no, escribe uno nuevo y lo guarda (nunca se
          reescribe: sin update-after-bind). `forgetBuffer`/`forgetImageView` lo sacan de la caché (índice inverso
          VkBuffer/VkImageView → claves) y lo liberan tras `kMaxFrames` (cementerio con su frame); `remapBuffer` igual.
          Pool lleno: echar los no usados en `kMaxFrames`; si no, el anillo de siempre. Reset de `m_curSet` al empezar
          el frame (VKDevice.cpp:2100) sigue. Los programas del HOS y el solve NH repiten ~100 estados: de miles de sets
          por frame a decenas. Test: los GPU de agua (`HosGpuStep`, `ColumnsGpuStep`) + suite RHI con validación.
          ✅ HECHO (27-10): `VKContext::cachedSet` (+ `dropFromCache` desde `forgetBuffer`/`forgetImageView`,
          `reclaimCache`), pool propio de 4 096 sets. Suite RHI de Vulkan con validación: 910 OK · 11 fallos (los de
          siempre: 3 APIC + 8 nubes), las mismas 4 VUID, ninguna nueva. En el juego (columnas en GPU + mar abierto a
          12 m/s, lo que antes desbordaba): sin aviso de anillo, sin frames de segundos, sin nada en el kernel (el del
          22:34 sí dejó `ring gfx timeout` en el kernel: era peligroso). Mar abierto 1,1 → 0,6-1,2 ms de GPU.
          QUEDA (columnas en GPU con la relajación): lanzar ~6 ms de CPU y subir 2,8 MB por lanzamiento (la relajación
          toca la cota de las celdas forzadas en cada paso: la subida por diferencias no ahorra), GPU 2,5-3 ms/frame →
          la relajación EN la GPU (pase propio que lea el estado del mar abierto del buffer que ya está allí) en vez
          de en la CPU antes de subir.
          ⚠️ CORREGIDO (27-10): NO era la relajación — sin mar abierto, igual (6,2 ms, 2,4-2,7 MB). Era el paso de las
          columnas en GPU (M4) tal cual en el juego (la medida pendiente). `HARUKA_WATER_GPU_DIAG=1` (bytes por buffer,
          compactar/subir). Arreglado:
          · El 6.º valor del estado NH por celda (`N_NEW`, ¿incógnita?) lo rehace la GPU en cada solve; la CPU lo
            subía a 0 → no coincidía con el espejo en ninguna celda mojada → 2,4 MB de 8 subidos en cada lanzamiento.
            Ahora se deja el del espejo. Subida 2,7 MB → ~0,4 MB (test M4: 270 → 107 KB/paso).
          · `WaterColumns::m_geoEpoch` (sube en `relink`, `editBed`, `setManning`) + `m_cpuSteps` en la vista: con la
            misma época, el mismo reparto de huecos y las mismas despiertas, lo estático (lecho/área sin aire, geometría
            de tuberías, bordes, el estado NH, que con el paso fuera lleva la GPU) ni se rehace ni se compara.
          · El espejo del estado NH se queda en el buffer de vuelta y solo se copia si el lanzamiento lo rehace.
          Juego (12 m/s, columnas en GPU + mar abierto): lanzar 6,1 → 3,5 ms, recoger 1,3 → 0,65 ms; test `ColumnsGpuStep`
          igual (4e-8 GL / 8e-10 Vulkan). Solo ~19 % de lanzamientos rehacen (casi todos al empezar).
          ✅ (28-10) Lo dinámico por TRAMOS: `WaterColumns::m_extDirty` (bits `kExtWind` en `sampleWind`, `kExtGust` en
          `refreshGusts`/`clearAir`, `kExtFloor` en `sampleCurrents`) en la vista; con la misma topología `launch` solo
          reescribe eso de los huecos marcados y lo sube con `uploadRanges` (sin comparar), y pone las marcas a 0. La
          cota y los caudales se siguen comparando (~2 MB; la CPU los toca desde muchos sitios). Cambiar el aire fuerza
          rehacer. Juego: compactar 0,16 ms, subir 0,14 ms en régimen; lanzar 6,1 → 1,1-1,35 ms de media, recoger
          0,6 ms. `ColumnsGpuStep` igual (4e-8 / 8e-10); columnas CPU 172/173 (el de tiempos de siempre).
          QUEDA: picos de 5-14 ms en `planet.agua.columnas` (cambios de teselas: enlaces ~3,4 ms + rehacer), la GPU
          de las columnas 2,5-4 ms/frame, y el lazo de ms de las columnas clavado en el suelo.
          ✅ (30-10) LOS PICOS, medidos (juego, 31.08,126.06, 12 m/s, columnas en GPU + mar abierto; nuevo en el
          registro: `relajar X (N celdas en M teselas)` aparte de `enlaces`):
          · "enlaces ~3,4 ms" NO era `relink` (0,0 ms sin cambios de teselas): era la RELAJACIÓN (H5) metida en el
            mismo cronómetro, 13 400 celdas × ~260 ns en cada paso. Ahora `RelaxFn` va POR TESELA (`RelaxBatch`),
            `OpenSea::relaxTargets` guarda el viento de cada celda por tesela hasta que cambia el mapa (`m_windEpoch`),
            máscara en vez de `%` y las teselas en paralelo (pool; despertar en serie, mismo orden): 3,5 → 0,4-0,6 ms.
            Bit a bit igual (comprobado en el juego 18 M celdas; test `columns_relax_coast` repartido == serie).
          · Lanzamiento GPU 4,5-9,8 ms 1 de cada 8: cada cambio de despiertas o hueco nuevo rehacía TODO (geometría
            interior por despierta ~5 MB + estado NH ~6,7 MB). Ahora la geometría interior va POR HUECO de scratch
            (shaders `water_columns*.comp`), y `launch` solo rehace los huecos que CAMBIAN DE DUEÑO (también si crecen
            los huecos, dentro de la holgura del buffer); `kExtNh` avisa cuando la CPU toca W/qnh (dormir, `setFlow`);
            `uploadRanges` compara con el espejo. Tras el arranque: ~40 → 4 lanzamientos lentos por 80 s (los 4 =
            uniones reales). `ColumnsGpuStep` igual (4e-8 GL / 8e-10 VK; 106 KB/paso; pasa por el camino incremental).
          · "activas" 10-22 ms: `sampleWind` de las teselas que toman hueco (`WeatherSystem::windAt` por celda: 14
            frentes con rotación + acos = 0,45 ms/tesela) y `refreshWind` pagaba 0,77 ms/frame FUERA del lazo de ms.
            `WeatherSystem::windAtMany` (centros y racha una vez; sin acos donde el frente no llega, margen 1e-9) +
            `WaterColumns::setWindField` por lotes + un muestreo para `noteWind`/`sampleWind`: 0,45 → 0,077 ms/tesela,
            refreshWind 0,77 → 0,088 ms/frame. Bit a bit igual (4 M puntos en el juego).
          Juego: peor paso por ventana 6-12 ms → 3,4-4,3 ms (picos sueltos ~10 ms = uniones reales y el arranque).
          QUEDA: GPU de las columnas ~2 ms/frame (lo que manda ahora en la media de ~2,85 ms/frame), lanzar ~1 ms en
          régimen, y el arranque (el lazo baja el detalle 1 → 0,02 y une ~126 grupos de golpe).
          ✅ (30-10) LA GPU DE LAS COLUMNAS 2,1 → 1,17 ms/frame (juego, mismo sitio; marcas de GPU por fase: el NH era
          1,65 de los 2,1). Tres cambios, el solve sigue dando lo mismo (mismas vueltas que la CPU, mismas diferencias):
          · `lib/bicgstab.glsl`: los pases escalares sumaban los ~570 grupos con UN hilo en serie → un grupo de 256
            con árbol fijo; y tras converger las reducciones salen al principio. NH 1,65 → 1,05.
          · El solve solo en las celdas de las teselas NH (65 de 143 huecos): índice compacto (`sFlags.z` = hueco de
            la NH j, `.w` = índice NH + 1; advección/viento pasan a bits de `.y`; `uNhCount` en el hueco std140 del
            UBO). NH 1,05 → 0,88 (menos de lo esperado: lo marcaba el número de despachos).
          · PASES FUSIONADOS: 11 por vuelta → 5 (A: ¿convergió? + β + p · B: A·p̂ + r0·v · C: α + s · D: A·ŝ + y·y, y·s ·
            E: ω + x, r + sumas) + FINAL; cada grupo suma los parciales de todos; cada escalar se escribe en un pase
            donde nadie lo lee; 3 huecos de parciales. NH 0,88 → 0,75. También `GpuSparseSolver` (2,77 → 2,68 ms/solve GL).
          Vuelta vacía (tras converger) ≈ 0,005 ms/frame: el presupuesto 2·n+2 (28 para ~13) ya casi no cuesta (~0,08).
          QUEDA en el NH ~0,67 ms de vueltas reales: menos vueltas = otro precondicionador (decisión de algoritmo; la
          CPU usa el mismo Jacobi, la paridad CPU↔GPU es por vuelta).
          ✅ (30-10, Andoni: precondicionador "solo en la GPU") 1,17 → ~0,77 ms/frame:
          · Los acoplamientos de la tesela de cada fila los deja `P_ROW` (vectores V_OFF 9..12) y el producto solo
            los lee (antes los rehacía desde las tuberías en cada vuelta): ~1,19 → ~1,03, mismo resultado exacto.
          · M⁻¹ = GAUSS-SEIDEL ROJO-NEGRO POR TESELA (2 barridos, en memoria compartida, `BICG_TILE_T` en
            `lib/bicgstab.glsl`): los pases A y C van un grupo por tesela, sin despachos de más. Prototipo en la CPU
            (`columns_nh_parallel`): 445 → 338 (1 barrido) → 240 (2) → 240 (3) vueltas; en la CPU cada vuelta cuesta
            más (48 → 67 ms/paso), por eso la CPU sigue con Jacobi. Juego: presupuesto 28 → 12-14 vueltas, ~1,03 → ~0,77.
          · CPU y GPU ya NO hacen las mismas vueltas: coinciden hasta la tolerancia del solve. `setNhTolerance` (CPU +
            GPU, `uNh2.x`); `ColumnsGpuStep` compara con 1e-4 (6,9e-4 m sobre 0,19 m = 0,36 %, pide < 1 %, y menos
            vueltas: 1215 → 794) y con 1e-10 (1,3e-9 m VK / 4,4e-8 GL: el mismo sistema).
          ⚠️ Si el servidor (CPU) y el cliente (GPU) tienen que dar la misma columna, ahora difieren ~0,4 % del relieve
          en 300 pasos (antes 1e-8): dentro de la "envolvente" del diseño de red, pero apuntado.
          ⏳ (01-11) LA CELDA MÍNIMA (`kMinCellM` 4 m; `HARUKA_WATER_MIN_CELL` para medir). Con la caché de descriptor sets ya
             no revienta (nada de frames de 2 s). Medido (juego, 31.08,126.06, 12 m/s, columnas en GPU + mar abierto):
             4 m: media 1,9 ms/frame, GPU 1,0-1,3 (NH 0,41-0,55), lazo de ms en 0,7-0,9 · 2 m: 2,95 ms, lazo clavado en
             0,02 · 1 m: 4,9-5,2 ms, GPU 3,6-4,2 (NH 2,9-3,3 = 80 %), lazo en 0,02. Nueva marca `agua.columnas.nh`.
             EL SOLVE NH, sobre 12 sistemas DE VERDAD a 1 m (`HARUKA_NH_DUMP` + test `columns_nh_precond`, 58 k incógnitas,
             63 teselas): Jacobi 28-55 vueltas · GS por tesela ×2 (la GPU) 12-20 · + CORRECCIÓN GRUESA (una incógnita por
             tesela, A_c exacta; Andoni la eligió) IGUAL, 11-20: ❌ no es el acoplamiento entre teselas (mi diagnóstico
             era falso) · GS ×4 10-16 · ×8 7-11 · ×30 (≈ tesela exacta) 6-10, y con corrección gruesa igual. En la GPU más
             barridos bajan vueltas pero NO ms (NH ×2 2,9-3,3 · ×4 2,7-3,6 · ×8 3,1-4,8): cada vuelta es más cara. Lo que
             cuesta es el número de incógnitas por vuelta, no el precondicionador. Andoni: "NH solo donde importa".
             MEDIDO cuánto mueve la corrección los caudales por tesela (`HARUKA_NH_DIAG=1`, Σ|ΔQ|/Σ|Q|, juego 1 m 12 m/s,
             ~4800 solves): en régimen 33 % de las incógnitas en teselas < 0,1 %, 7 % en 0,1-1 %, 13 % en 1-5 %, 46 % ≥ 5 %
             (al empezar, 80 % ≥ 5 %). El criterio de fondo/celda (kh) no ahorra a 1 m (h > 0,1·dx casi en todo el mar).
             Saltar las < 1 % (re-mirándolas): ~40 % menos incógnitas → NH ~2,9 → ~1,8 ms, agua ~5 → ~3,8-4 ms/frame a 1 m:
             aún ~4× el presupuesto. Andoni: "hacerlo y bajar a 2 m".
             ✅ HECHO el salto (`WaterColumns::kNhSkipRatio`, CPU y GPU con las MISMAS sumas: la GPU las deja detrás de los
                escalares del solve —GL admite 16 buffers por compute— con el pase `P_RATIO`): fuera si su corrección movió
                < 0,1 % de sus caudales y NINGUNA VECINA la mueve más (sin eso, una ola llegaba a una tesela en calma sin
                dispersión: `columns_relax_coast` 0,229 < 0,25); dentro a medirse cada 8 pasos. 0,1 % y no 1 %: con 1 % la
                ola solitaria de `columns_runup` (sin frente) llegaba con 0,74 H en vez de 1,34 H (la corrección pequeña de
                una ola larga se acumula); con 0,1 %, 1,34 H. `HARUKA_NH_SKIP` para medir (0 = como antes). Suite Fluid
                OK salvo `columns_cost_awake` con la máquina cargada; `ColumnsGpuStep` VK/GL OK (con 1e-10, VK 5,5e-10 m).
             MEDIDO (juego, 12 m/s, máquina con algo de fondo): 2 m 2,95 → 3,10 ms/frame (≈ ruido; ~15 de ~95 teselas
                fuera) · 1 m 4,9-5,15 → 4,66-4,76 (NH 2,9-3,3 → 2,5-2,8). Mucho menos de lo estimado (la estimación era con
                1 %, que rompía el remonte). Andoni: VUELTA A 4 m (el salto se queda). `columns_cost_awake`
                A/B intercalado con el binario congelado del 31-10 (`bakes/ladder_bin`), misma máquina: viejo 19,1-19,3 /
                23,3-25,0 ns, nuevo 17,8-19,1 / 24,5-25,2: igual (los fallos de umbral eran la máquina, no el cambio).
   - ⚠️ RELOJ (2026-10-25): el reloj del sistema retrocedió ~35 min y `make` dejó de reenlazar (binarios
     con fecha futura): `find build -newermt "<fecha>"` + `touch -d "-3 hours"` lo arregla. Si un cambio
     "no hace nada", mirar `Clock skew` en la salida de make.
7. **Quitar lo escrito**: Gerstner del render (`terrain_node_water.vert`/`harukaGerstner`,
   `ocean_wave.glsl`, rizo de viento por píxel si es fórmula) y su gemelo de la colisión
   (`OceanWave.h` en `sampleWaterLevel`). Colisión = `surfaceAt` de columnas + exponer `velocityAt`
   para flotación y arrastre.
   - ✅ (2026-10-24) `WaterColumns::velocityAt` / `PlanetWater::velocityAt`: la corriente de la celda
     desde sus caras (mínimos cuadrados: exacto con corriente uniforme también junto a un cambio de
     nivel, donde Perot daba 31 % de corriente lateral falsa), + W en la radial. Test `columns_velocity`
     (0,15 % en interior, borde y frontera grueso-fino; reposo, seco y al revés como contrapruebas).
     `sampleWaterVelocity` ya la suma con `HARUKA_WATER_COLUMNS=1` (la ola sigue siendo Gerstner).
   - ✅ Arreglado de paso: el brazo de Perot de las tuberías de borde en `advect`/`sampleCurrents` era
     d/2 a cada lado; entre fina y gruesa es s/2 y s (`perotArm`). ⚠️ `advect` sigue con Perot (sin la
     corrección de dirección de mínimos cuadrados) en las fronteras de nivel.
8. **Render de la superficie desde el estado**: normales de la propia superficie; espuma donde la
   física la pone (resalto, convergencia), no por índice de rotura.
   - ✅ (2026-10-25, Andoni) DOS FALLOS DEL AGUA, en los dos modos: (1) "se ven las nubes a través del agua a
     lo lejos": el agua no escribía profundidad y lo que se compone después (nubes volumétricas) se pintaba
     encima; ahora `depth.write = true` (y la opacidad por camino óptico llega a 1, no 0,95). (2) "bajo el
     agua no se ve el terreno de encima": la superficie vista desde DENTRO se sombreaba como desde arriba
     (Fresnel 1 = cielo, opaca); ahora `harukaOceanShade` hace agua→aire: ventana de Snell (transmite con
     Fresnel), reflexión total fuera, absorción del ojo a la superficie. Capturas: horizonte limpio; bajo el
     agua el techo opaco fuera de la ventana y sin nubes encima. (Survival: `pulsar Left_Ctrl` — `_` = espacio.)
     ⏳ Opcional: manchas oscuras tenues en el techo visto desde dentro (fuera de la ventana de Snell).
   - ✅ (2026-10-25, Andoni: "me parece lo más lógico") CON COLUMNAS (`HARUKA_WATER_COLUMNS=1`) el agua se
     dibuja y se nada SOLO desde su estado: `terrain_node_water.vert` sin trepada ni Gerstner, normal de
     la propia superficie (diferencias a una celda de columna en la vista del nodo); `.frag` sin
     `harukaWaveSlopePixel` ni `harukaWindRipple` (flag `vFromState`); `sampleWaterLevel` /
     `sampleWaterVelocity` / `sampleWaterFoam` = columnas a secas. Sin columnas, nada cambia (320 tests de
     océano OK). Capturas en el juego (31.08,126.06, de día, `HARUKA_DAY_ANGLE=3.14`): antes mar de fondo
     de Gerstner + franjas del rizo por píxel; ahora un mar LISO — lo que la física hace hoy ahí (sin viento
     ni HOS conectados). FALTA: espuma de la física (resaltos/roturas de columnas y HOS, hoy 0), y que el
     mar de viento lo pongan HOS (punto 2) y el viento del clima (6).
   - ⏳ (2026-10-25, Andoni: "columnas") EL COSTE EN EL JUEGO. Diagnóstico nuevo (`HARUKA_WATER_DIAG=1`:
     despiertas por nivel y causa + correcciones del mar). Encontrado y arreglado:
     · Unir hijas DESPIERTAS creaba desniveles (lago de montaña extendido sobre una celda de 78 km: 2,4 km
       de agua sobre tierra): `merge` niega si el grueso tendría más desnivel que 2× el que ya hay en fino;
       `PlanetWater` recuerda el rechazo 5 s (`kMergeRetryS`).
     · Teselas nuevas sin sumas del océano, media del océano con celdas SECAS (su lecho entraba en la
       media), y el remuestreo moviendo la media: `oceanSums` al crear, solo lo mojado, `matchOceanMean`.
     · Cada corrección de marea (aunque fuera de 1 cm) despertaba TODAS las costas: ahora la costa DORMIDA
       sigue a la marea cuasiestática (`kTideQuasiM` 5 cm; se despierta solo si queda desnivel, p. ej. un
       canal a una hondonada — `columns_tide`/`sea_enters_canal` pasan).
     Medido (31.08,126.06, con el N256 cargando la CPU): despiertas por marea 135 → 11-34, total 165 → 83-106,
     media 6,3-11 → 4-7 ms/frame. QUEDA: (1) 16 teselas base (niveles 2-3) con km de agua sobre tierra
     desde el ARRANQUE (lagos de montaña en celdas gruesas: `settle` no los deja en su desagüe ahí), y (2)
     50-70 "corriente/olas" en niveles 12-15 junto a la cámara, creciendo con el tiempo.
9. **Lo fino cerca**: la celda mínima es 4,8 m (olas de ≥ ~20 m). Rizos y tubos: `ApicFluid` 3D
   acoplado a las columnas en su borde (sus abiertos de abajo, C). Más fino en columnas si los píxeles
   lo piden y el ms lo permite.

**B. Columnas (infraestructura)**
10. ✅ (2026-10-25, Andoni: "unir solo si no se pierde nada") Unir/partir MEZCLABA masas de agua y
    VACIABA lagos: medido (`columns_merge_bodies`), un lago a +8 tras una cresta de 40 m (el lecho grueso,
    suavizado, la deja en 6,6) bajaba a 6,97 unido y a 6,80 al volver a partir, todo despierto. Ahora
    `merge` con las cuatro hijas DORMIDAS solo une si el estado grueso seguiría en reposo
    (`mergeAtRest`: una cota por celda gruesa, tuberías interiores y bordes con la vecina real, margen
    `kMergeDH` 1e-4); si no, devuelve false y `PlanetWater` lo recuerda por `groupVersion` (no lo repite
    mientras las hijas no cambien). El agua que se mueve se une como siempre. Test: 4/4 negadas, lago
    8,0000 intacto, 0 despiertas, volumen exacto; contraprueba (una sola masa) 4/4 unidas y dormidas.
    QUEDA: las teselas que NACEN gruesas al empezar el mundo (antes de partir) siguen con el lecho
    suavizado (`settle` las deja al borde grueso); y si la cresta solo cabe en fino, ese sitio no se une
    nunca (más teselas finas dormidas, baratas). Probar en el juego si quedan teselas que no duermen.
11. ⏳ Memoria por tesela. ✅ MEDIDA (2026-10-25, `WaterColumns::memoryBytes`, la imprime
    `columns_nh_parallel`): con todas las teselas en no hidrostático 829 KB/tesela, de ellos 522 del solve
    (lo había inflado B14: tuberías por duplicado, CSR de 32 B, vectores de más). ✅ Compactado sin cambiar
    un bit: tuberías escritas en su tramo (contar + rellenar), diagonal y lado derecho al rellenar (CSR de
    12 B: columna + coeficiente), r0 en el sitio del lado derecho y s en el de r, reserva única → solve
    231 KB, total 539 KB (y montar más rápido: 14,7 → 13 ms serie, 17,4 → 9 repartido). 117 tests OK.
    ✅ (2026-10-25) scratch + viento solo para las teselas que SE CALCULAN (despiertas + dormidas que tocan
    su borde): huecos de scratch propios (`m_scr`, `sc(c)`, `scOff(t)`, `assignScratch` en `collectActive`),
    viento muestreado al tomar hueco, `m_windRef` sigue saliendo de TODAS (`noteWind`); compacta cuando
    sobra más de la mitad (crece +25 %, no ×2). Huella bit a bit igual (`columns_scratch_sleeping`
    febcf3a58ef462fe), cara en calma 476 → 372 KB/tesela. A/B intercalado (binarios viejo/nuevo, 5
    rondas, `columns_cost_awake`): núcleo 17,3 / 17,5 ns, con advección 22,7 / 22,9 — igual dentro del
    ruido; con dormidas (`columns_sleep`, perf stat ×5) 6,08 → 6,15 s (+1,2 % ± 0,7: el bucle de
    `cellPrep` ya no se mete en `substep` + `assignScratch` 0,1 %). 150 tests de columnas OK.
    ✅ (2026-10-25) el solve NH suelta la capacidad del PICO (`trimSolve` tras cada `nhProject` y al
    dormirse todo: recorta si capacidad > 2·uso + 4096, vacía sin incógnitas, suelta las celdas por tesela
    de las que no van en NH). Misma huella; cara en calma 372 → 204 KB/tesela, 13/64 despiertas 415 → 292.
    A/B: `columns_sleep` 6,15/6,15 → 6,21/6,04 s, `columns_nh_parallel` serie 45-46 → 45-47 ms: ruido.
    ✅ (2026-10-25) recuperado el +1,2 %: las tuberías de borde guardan sus huecos de scratch (`Link::sa/sb`,
    los pone `assignScratch`: sin `sc()` en el paso) y `NhLink` no se pone a cero en cada `resize` (era el
    3 % del paso: `_M_default_append`). A/B ×3 `columns_sleep`: viejo 6338/6255/6270 ms, nuevo
    6258/6226/6239 (−0,4..−1,3 %); `columns_cost_awake` igual; NH montar 9 → 7,6 ms.
    ⚠️ `columns_nh_parallel` REPARTIDO salía 41-44 → 45-46 ms: es ALINEACIÓN de malloc, no el código.
    Con `GLIBC_TUNABLES=glibc.malloc.mmap_threshold=…` fijo los dos igual (128 KB: 46/45; 32 MB: 43/43);
    el viejo tenía la suerte de quedar en el heap. Arrays grandes en mmap empiezan todos en página+16 →
    se pisan en la caché (~3 ms). ✅ (2026-10-25) `Core/StaggeredAllocator.h` (genérico): cada reserva
    empieza en otra línea de caché de su página (rota 63 posiciones, +1 página por reserva); `WaterColumns`
    lo usa en sus arrays grandes (`HotVec`: celdas, tuberías, scratch, solve). Misma huella. A/B ×3 (con la
    máquina más tranquila el hueco de 3 ms ya no salía ni en el viejo): repartido escalonado 37-40 ms en
    los TRES ajustes de malloc (viejo 37-41, 40-41 todo en mmap) → ya no depende de dónde caiga; dormidas
    y despierto igual dentro del ruido.
    QUEDA (dormida 204 KB): geometría 123 —63 de tuberías precalculadas para no dividir—, estado 72.
12. ✅ (2026-10-24) LOD también por ms: `PlanetWater` divide `kSplitPx`/`kMergePx` por el detalle de un
    `LoadController` contra `kBudgetMs` (1 ms de CPU por frame, de media) en [0,25, 2]; tope duro al
    llegar a `kMaxTiles`. Mide la media POR FRAME de ventanas de 0,5 s: frame a frame, la media
    exponencial de un coste a picos (un paso cada kStepS) leía siempre en la misma fase y se asentaba un
    27 % corta. Test `columns_lod_loop` (modelo de coste C·detalle² con 3 s de retraso): con olas
    detalle 0,75 a 1,12 ms/frame sin vaivén; en calma afina al tope. El registro de 5 s dice el detalle.
    ⚠️ Sin probar en el juego; ⚠️ el presupuesto (1 ms) es una propuesta.
13. Probar CAVAR en el juego (`groundEditsSince` → `editBed`).
14. ✅ (2026-10-24) Solve no hidrostático: matriz montada en CSR (12 B por entrada, antes se leían las
    tuberías de 48 B dos veces por iteración) → el solve en serie ~2× más rápido; montarlo (incógnitas,
    tuberías, filas) por tesela y repartido; productos escalares por trozos FIJOS (`kNhChunk`) →
    repartido == serie bit a bit (test `columns_nh_parallel`, también con `COLUMNS_NH_BIG=1`).
    Medido con la máquina cargada (HOS corriendo): 65 536 celdas 94 → 74 ms por paso (48 con la máquina
    libre); 262 144 celdas 835 ms en serie → 571 ms repartido (×1,5). El solve solo se reparte desde
    `kNhParallelMinDefault` (262 144 incógnitas): por debajo los vectores caben en la caché de un núcleo
    y repartir sale más caro (axpy de 64 k: 28 µs serie, 35-45 µs repartido). Física igual (dispersión,
    Stoker, remonte, los mismos dígitos). ⚠️ Medir el reparto con la máquina libre y en el juego.
15. Medir el paso con olas en el juego; si hace falta, fuera del hilo principal.
16. Con 7 hecho: `HARUKA_WATER_COLUMNS` fuera (la única agua) y borrar la vieja: `ShallowWater`,
    `PBFSolver`, `HybridWater`, `FluidRenderer` + `fluid_*`, `inland_water.glsl`, ventana de lagos.
    `WaterFill` se queda solo como estado inicial.

**C. `ApicFluid` (lo de cerca)**: sus abiertos de abajo (amortiguación 3,3 %/periodo, periodo +5,4 %,
`ApicFluidChannel`) siguen valiendo para el punto 9.

**D. DGS**: el "MARCADO" de abajo habla del nivel de energía, que ya no existe. Con la opción 2 las
columnas son deterministas en CPU (en serie y en paralelo, bit a bit): repensar qué valida el servidor
(¿corre él el nivel grueso?).

**E. Un solo recorte**: ✅ migrado (2026-10-25, ver la sección de abajo); falta MEDIR y la oclusión Hi-Z.

### ⏳ Nivel de COLUMNAS (`WaterColumns` + `PlanetWater`, 2026-10-23) — detrás de `HARUKA_WATER_COLUMNS=1`
El agua del planeta entero en columnas (aguas someras sobre la esfera de cubo) ya es la fuente de
"¿aquí hay agua y a qué cota?" para el pase de agua (vista por nodo, atlas binding 21) y para la
física (`sampleSurface`/`sampleWaterLevel`). Capturas en 31.08,126.10 con y sin: iguales.
- ✅ **Coste** (medido en el juego, peor paso en 5 s): tuberías del planeta 71-78 → 1,6 ms
  (incrementales: solo alrededor de lo que se parte/une); partición 11-32 → 0,3 ms (huecos fijos, sin
  compactar; `reserveTiles`); kernel 35-90 → ~12 ns por tubería en un hilo (fricción por celda,
  `invCbrt`, sin divisiones) y repartido por el pool (`setParallel`, bit a bit igual que en serie);
  peor paso 110-145 → 14-18 ms en un hilo (el arranque, con 528 teselas despiertas). Falta medir en el
  juego el paso en paralelo (sin pantalla al acabar la sesión).
- ✅ **Recorte**: la resolución solo parte lo que SE VE, con el recorte del frame (`World/ViewCull.h`,
  el mismo que el terreno). Sin sitio, une primero lo oculto más fino.
- ✅ **Cavar**: cada trazo del vox (jugador, red, cráter, deshacer) queda en
  `VoxWorld::groundEditsSince` y el agua rehace su lecho ahí. Sin probar aún en el juego.
- ✅ **Reposo inicial** (`settle` + `sleepQuietTiles`, test `columns_settle`): el mar libre nacía a 0
  con la marea a −0,54 y los lagos del mapa fino quedaban torcidos o por encima de su borde sobre el
  lecho grueso → 75 teselas de 78 km despiertas para siempre. Ahora: relleno por prioridad desde el
  mar + cada masa de agua plana a su cota más baja, y todo nace dormido. Partir/unir en reposo da
  hijas/madre dormidas. Medido en el juego: 75 → 17 despiertas, paso en calma 3,4 → 1,05 ms.
- 🔴 Las 17 que quedan: REMUESTREAR mezcla masas de agua. Al unir, la madre toma la cota media de sus
  hijas mojadas (un lago a 1 468 m y un valle a 1 147 m en la misma celda gruesa dan una cota
  intermedia que corre); al volver a partir, esa cota inunda el valle o borra el lago. Es una decisión
  de diseño (¿guardar el estado fino de lo oculto?, ¿una cota por masa de agua?), no un parche.
  `HARUKA_WATER_DIAG=1` dice qué tubería mantiene despierta cada tesela.
- 🔴 Memoria: ~150 KB por tesela (600 → ~90 MB).
- Pendiente después: driver de LOD también por ms (hoy solo píxeles + tope de teselas), las olas
  encima, y entonces borrar el agua vieja.
- 🎯 **LAS OLAS NO SE ESCRIBEN** (Andoni, 2026-10-23): *"la física, colisión y render tienen que poder
  hacer que olas, no oleaje, se puedan formar sin problemas sin que esté hardcodeado qué es una ola"*.
  Hoy siguen escritas en tres sitios: Gerstner en `terrain_node_water.vert` sobre la cota de columnas,
  su gemelo CPU (`OceanWave.h`) en `sampleWaterLevel`, y el plan del "nivel de energía espectral" (es
  una descripción estadística de la ola, no física). Y las columnas son aguas someras: propagan bien
  lo largo (marea, tsunami, seiches, estelas) pero NO tienen dispersión (en agua honda la ola de viento
  va a √(gλ/2π), no a √(gh)).
  - ✅ **Columnas NO HIDROSTÁTICAS** (Andoni: "sí"): presión en el fondo + velocidad vertical por
    columna, cada subpaso exige la columna incompresible (Yamazaki, Kowalik y Cheung 2009, una capa;
    BiCGSTAB+Jacobi en serie, determinista). Solo en teselas con agua honda frente a su celda
    (`kNhDepthPerCell`). Test `columns_dispersion` (ondas estacionarias contra Airy): kh 0,5 / 1,5 / 3
    → −0,9 / −2,9 / +3,8 % (lo que predice el modelo de una capa: el error que queda es del MODELO, no
    de la discretización), amplitud 100 % tras 4 periodos; aguas someras daban −3,8 / −22 / −42 %. En
    el juego: 2-3 iteraciones, paso ≤ 2 ms (mar en calma).
  - ✅ **Advección** (2026-10-23, Andoni: "sí"): flujo de momento conservativo por tuberías (velocidad
    de celda por Perot, upwind; forma de CAUDAL). Test `columns_dam_break` contra Stoker: tramo central
    −2,5 %, resalto +2,3 % (sin advección +37 % / −15 %). Solo en teselas con Froude > 1e-3
    (`kAdvFroude`). Coste con todo encendido y todas las teselas rápidas: ~20-22 ns por tubería (núcleo
    ~15 con la máquina cargada). En el juego: peor paso ≤ 2,3 ms.
  - ✅ **Acelerar el tiempo** (Andoni: "aumentar el ritmo del dt"): `columns_time_scale` — pedir pasos de
    5 s en vez de 0,05 s da el mismo resalto (1 celda, 0,3 % de altura) y rinde ~1 400 s simulados por
    s de CPU en 4 teselas (frente a ~150): el CFL parte el paso solo.
  - Lo que sigue: ver "TODO LO QUE QUEDA" arriba (A2 en adelante). Decidido (Andoni): opción 2, solo
    física; el problema del tiempo (el mar real tarda horas/días en desarrollarse y crece por olas de
    centímetros que la malla no tiene) se resuelve como en la Tierra: el mundo es viejo (A5).

### 🎯 UN SOLO RECORTE (`World/ViewCull.h`, 2026-10-23)
Andoni: *"el cull no debería de ser un sitio y que los demás utilicen ese culling?"*. La vista del
frame se hace UNA vez (`ApplicationRender`, `Application::frameView()`) y la usan el terreno y el agua.
✅ (2026-10-25, Andoni: "escribir ya, medir luego") **MIGRADO TODO** a `ViewCull` (ampliado: base de la
cámara, pirámide de 4 planos normalizados `sidePlanes`/`Pyramid`/`sphereOutsideFrustum`, `focalPx`,
`sphereBelowHorizon` para cualquier esfera) + gemelo GLSL `lib/view_cull.glsl` (`vcOutsidePlanes`):
props y brotes (`makeCull` → `Pyramid`), `GroundScatter`/`ShellScatter` (sus `Frame` llevan `view` en vez
de 6 campos sueltos; `GrassSystem`/`CloudPass` ya no recalculan tanHalfV/aspect desde la cámara), vox
(`Pyramid` guardada en `TerrestrialPlanet::prepare`, sin recorte si la vista no es de esta cámara),
`ScenePass` (pirámide + horizonte del planeta −11 km + subpíxel con la esfera de la CAJA del modelo; antes
anillos de 500 m + 300·escala). `FrameLights` no recortaba nada (solo diagnóstico).
Test `view_cull_pyramid`: 200 000 esferas, la nueva no quita NINGUNA visible; la cuenta vieja de los
props (|x| > f·tanH + r, sin √(1+tan²)) quitaba 1 146 que asomaban (parpadeo en los bordes).
`view_cull_horizon`: tapa 11 001/20 000, ninguna visible. GPU (`ShellScatter`, `GroundScatter`, `Vox`) OK.
⚠️ SIN MEDIR (la máquina la ocupa el arranque N256): rendimiento antes/después de cada uno.
⚠️ CAMBIOS QUE MUEVEN EL COSTE: los props tomaban la altura de la VENTANA y ahora la del FRAMEBUFFER (la
de todos; en esta máquina no coinciden) → sus distancias de LOD cambian en esa proporción; la escena
dibuja ahora hasta 1 px (antes cortaba a 500 m + 300·escala) pero quita lo de fuera de la vista y tras
el planeta. **OCLUSIÓN de verdad (detrás de una montaña) NO existe**: siguiente pieza, Hi-Z del frame
anterior consultado desde `ViewCull`.

### 🔴 Abierto en el solver (2026-10-20, banco `ApicFluidVerify`)
- **Amortiguación**: una ola lineal pierde un 3,3 % de altura por periodo (objetivo < 1 %). APIC difumina;
  FLIP 0,9 lo reduce (7,8 → 3,3 %) y más FLIP mete ruido en rejillas finas.
- **Periodo** de la ola lineal un 5,4 % largo frente a Airy (ola de 2,6 cm en celdas de 20 cm).
- **`ApicFluidChannel`** en rojo: bancos y canal ya no rompen en sitios distintos (7,46 / 7,39 m).
- ✅ Froude: EXACTO (mismas posiciones en celdas a los 100 pasos, `ApicFluidFroudeDebug`); el mar que
  rompe es caótico después. ✅ Presión: converge (divergencia ~0). ✅ Volumen en calma: −0,01 % en 40 s.
  ✅ La superficie sale del campo suave de densidad (la de Zhu y Bridson tenía bultos: 0,19 m en calma).
- ✅ Retractado: el oleaje "del viento" en el azulejo era un artefacto de la superficie de primer orden.
  El viento a escala resuelta no levanta mar a tiempo (es lo físico): lo hará el nivel de energía.

### 📌 MARCADO — el agua y el sistema distribuido (DGS)

El servidor valida repitiendo cuentas puras del reloj, sin GPU (`haruka_simbase`). Con el líquido único:
- **Marea** (Sol y Luna) y **nivel de energía**: deterministas, función pura del reloj y del clima,
  en CPU → iguales en todos los clientes y el servidor los valida, como hoy.
- **Detalle fino** (forma de cada ola del azulejo, rompientes, salpicaduras, estelas): lo simula
  CADA CLIENTE en su GPU y NO sale idéntico entre clientes (coma flotante + mar caótico). El servidor
  acepta lo que dice el cliente DENTRO DEL MARGEN que da el nivel de energía (una ola de 2 m en un mar
  de 30 cm se rechaza).
- **Pendiente, solo cuando haga falta jugar sobre la MISMA ola** (surfear juntos): el cliente más
  cercano a la zona simula y manda la superficie reducida (unos KB a 10 Hz); los demás la usan como
  borde de su parche.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 947)._
