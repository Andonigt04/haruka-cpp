# APIC liquid tests: what motivated each

- **Date:** 2026-11-28
- **Component:** tests (TestApicFluidGPU)
- **Found by:** test notes

Original comment blocks moved out of the code verbatim (Spanish), by file and line.

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:1

```
// ================================================================================================
// UN LIQUIDO 3D QUE NO SABE QUE ES UNA OLA (Physics/Fluid/ApicFluid + assets/shaders/apic_fluid.comp)
//
// Andoni, 2026-10-19: "los rollos deberian de ser generados por fisicas normal no porque sean olas".
// Se monta un TANQUE DE OLAS de laboratorio: agua quieta, una pala que empuja una vez y una playa en
// pendiente. En el solver no hay rompiente, ni rollo, ni espuma: si el tubo sale, sale de la física.
//
//   1. Quieto: sin pala, el agua se queda quieta (sin corrientes inventadas por la presión) y no
//      pierde ni gana volumen.
//   2. Rompiente: una ola solitaria grande (H/h ≈ 0,4) en una playa 1:15 rompe en VOLUTA (es lo que
//      se mide en tanques: parámetro de pendiente S0 = 1,521·s/√(H/h) ≈ 0,16, voluta entre 0,025 y
//      0,3). Se busca un BOLSILLO DE AIRE bajo un labio de agua: columnas con agua encima de aire.
//   3. Contraprueba: la misma playa con una ola pequeña (H/h ≈ 0,1, S0 ≈ 0,32) sube sin volcar:
//      cero bolsillos. Si el medidor viera tubos en ruido numérico, aquí lo diría.
// ================================================================================================
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:533

```
// ── EL ROLLO A LA CARTA: una ola ANALÍTICA que entra por el borde, y a ver si rompe ──────────────────
// Andoni (14-11): "un test artificial que hardcodea rollo de ola para ver la rompiente con analítico y con RHI". Lo
// artificial se queda AQUÍ: lo que se escribe a mano es la ola que LLEGA (una solitaria de Boussinesq, cota y velocidad,
// por la franja del borde con el mismo camino que usa el juego: `setInflowColumns` / `updateInflowColumns`). Lo que haga
// en la playa —si vuelca, dónde, cuánto tubo— es del líquido 3D, que no sabe qué es una ola.
//   · ANALÍTICO (CPU): la solitaria en PENDIENTE rompe con el índice medido de Grilli, Svendsen y Subramanya (1997),
//     Hb/hb = 0,841·e^(6,421·S0), S0 = 1,521·s/√(H/h) (voluta entre 0,025 y 0,3), con Green (H ∝ h^−¼) hasta ahí. ⚠️ No
//     McCowan (H/h 0,78): ese es el de FONDO PLANO, y con él este banco acusaba al líquido de romper "4,5 m tarde"
//     cuando la película mostraba una voluta de libro (14-11). El PRIMER vuelco del líquido tiene que salir en ese punto;
//     el tubo cae después, antes de la orilla.
//   · RHI: el líquido en la GPU, el medidor de tubo de siempre y LAS IMÁGENES de la rompiente (perfil de lado: agua,
//     aire y fondo; y la superficie dibujada con el material del agua) en `HARUKA_SHOT_DIR` (o build/crashlogs).
//   · Contraprueba: la misma entrada con una ola pequeña (H/h = 0,1) no hace tubo.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:628

```
// EL VUELCO VISTO EN EL CAMPO DIBUJADO (27-11): aire con agua ENCIMA y por encima del REPOSO solo puede ser el labio de una cresta
// que vuelca (el tubo) — es el vuelco, el mismo "agua sobre aire" que `findPocket`, que con sus 8 partículas por celda lo ve una
// lectura más tarde (22-11: el tubo en x 41,0 m t 10,20 s contaba como "burbujas antes del vuelco", que el detector daba a 10,3).
// El aire atrapado POR DEBAJO del reposo sí es la burbuja espuria que se prohíbe antes de romper.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:929

```
// (27-11) Era 20 cm: desde las celdas cortadas (22-11) el agua ve la playa 1:56 sin escalones y esa ola ROMPE en x 31-35 m (H 0,65 a
// 0,72 m de fondo, H/h 0,9 = Weggel 0,91 con T 6,8 s) en 5 de 5 — física, no espuma de más. "Una ola que NO rompe" en esta franja:
// 12 cm (H 0,24; con el asomeramiento + reflexión medidos, ×1,6, ~0,39 m en el fondo de 0,61 m, ~70 % de Weggel, Hb 0,55 m).
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:978

```
// CON MARGEN (17-11): no rozando el umbral en que se pinta (0,3) — con 0,25-0,35 salía o no según la ejecución.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:1003

```
// Andoni (14-11): "pon 3, uno de 0,5 m, otro de 5 y otro de 20 m". La misma playa 1:15 con la ola a 0,4 del fondo,
// escalada por Froude: fondo 1,25 / 12,5 / 50 m. La teoría escala igual; el líquido tiene que hacerlo también.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:1554

```
// ── EL AGUA DIBUJADA CUBRE DONDE HAY AGUA, A SU COTA (27-11) ─────────────────────────────────────────────────────────────────────
// En el juego, sobre una llanura de marea (fondo a −1,6 m) con niveles integrados de celdas gruesas, NO se veía agua: `iso_mesh.vert`
// interpolaba la cota del dibujo entre las 4 columnas del nivel sin mirar cuáles tienen agua, y una seca vale `lecho − 2·celda` ("no pone
// nada", `P_FORM`) — junto a la orilla la superficie se hundía bajo el terreno. Los tests miraban el DATO (la cota leída), no lo DIBUJADO.
// Aquí lo dibujado: un nivel integrado de celdas de 64 m sobre mar hondo, llanura de marea (−1,6 m) y tierra que sube (la orilla dentro
// de celdas gruesas), visto desde arriba con el material en modo COTA (`water_surface.frag`, `uMisc.y` = 2: rojo = la altura de cada
// fragmento). Lo que debe salir, en calma: (1) agua dibujada en TODO píxel cuyo fondo queda bajo el reposo; (2) cada píxel de agua a la
// cota del reposo (±0,3 m): ninguno hundido.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:1882

```
// Banda de 24 (20-11): con 16 la energía variaba 0,87-1,06 entre corridas; con 24, 1,03-1,05 (más partículas bajo los senos).
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:2414

```
// ⚠️ 16-11: antes se pedía "la ola dura (conserva más del 20 % de su altura)", y pasaba por un ARTEFACTO: medido con la
// energía, la ola moría hacia el paso 500 (0,3 J/m², de 47,6) y luego, sin nada que la empujara, la ALTURA volvía a crecer
// hasta 20 J/m² casi sin movimiento (movimiento/altura 0,06): un relieve de partículas apiñadas, energía de la nada. Con el
// remuestreo (`ApicFluid::Config::resample`) ese relieve no se forma y la Hs final era el 3 %. Lo que hay que exigir es esto:
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:2797

```
// ── EL NIVEL DE LA FRANJA DEL JUEGO EN EL TIEMPO (19-11) ────────────────────────────────────────────────────────────────────
// En el juego (`AUTOTEST_OLAS=0 tools/autotest_burbujas.py con`, 4/4 corridas) la franja casa con el mar ±0,005 m ~2 min y
// luego se HUNDE a −0,05/−0,06 m en ~20 s, con el lazo del nivel (`ApicFluid::LevelLoop`) clavado en `gainMax`; el agua de
// fuera, quieta. Aquí la MISMA franja (la ensanchada del juego: 308×21×17 celdas de 0,12 m, lecho 0,23→0,89 m, reposo 1,52,
// presión MGPCG 3 + GS 4, aireación del agua, zona atada, remuestreo), alimentada en TODA su zona cada paso como hace
// `LiquidPatch::prepare`, con su lazo del nivel medido igual (interior mojado frente a la banda de entrada del mar).
// Casos: agua QUIETA · mar de AIRY (4 olas de 4-14 m, ±30°, rms 2,5 cm, con su velocidad) · COMO EL JUEGO (la misma cota SIN
// velocidad horizontal: la escalera del mar abierto suma relieve sin velocidad; la vertical, de cómo cambia la cota).
// Lo esperado: el nivel medio dentro de ±2 cm del de fuera todo el rato y el lazo sin saturarse. `APIC_LEVEL_T` (s, 240).
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:3099

```
// ── EL ORDEN POR CELDA NO CREA NI PIERDE PARTÍCULAS (18-11) ──────────────────────────────────────────────────────────────────
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:3157

```
// ── EL P2G EN MEMORIA COMPARTIDA ES EXACTO (18-11) ───────────────────────────────────────────────────────────────────────────
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:3163

```
// (19-11) Y los dos repartos de cada paso (`P_SPLAT`, `P_SDF_SPLAT`, `APIC_SPLAT_GLOBAL`): se cambian a la vez.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:3784

```
// LA BANDA DE 2λ (20-11): una de 4 celdas RADIA lo que no casa con la analítica (estacionaria R ≈ 0,3 a todas las celdas); 2λ lo
// absorbe. Tanque: las dos bandas y 60 m entre ellas. `WM_L` (m) y `WM_BAND` (m) para medir otros.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:3924

```
// ── EL PRESUPUESTO DECIDE LA DISPOSICIÓN (21-11, Andoni: "hay que reducir el 150 ms a 5 ms max") ─────────────────────────────────
// La playa ×3 con lo que pide la física (12 cm en la rompiente: x 70-95 m; 24 cm en la subida: x 40-95 m) y el lazo del presupuesto:
// cada segundo, `LiquidLevels::plan` con `cellBudget` (los ms del agua entre lo que cuesta una celda·paso, corregido con lo medido).
// 16 s; se miden los últimos 6 (frame del juego, 1/60 s). Lo que fija: la media ≤ 5 ms, el peor frame ≤ 7,5 ms, y que haya nivel fino.
// LOS HANDLES DE CADA NIVEL TRAS CAMBIAR LA DISPOSICIÓN (21-11): `applyLayout` movía el nivel reutilizado y destruía después los `rb` del
// viejo (copiados por el move = los suyos) → otro buffer reciclaba el id → la copia de la superficie escribía fuera → page fault del CP y
// la sesión entera al suelo (`LiquidLevelsBudget`). Aquí: uno sigue, otro se va, otro nace MÁS PEQUEÑO (recicla ids), varias vueltas.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4141

```
// LA FORMA INTEGRADA ES ESTABLE con el fondo hondo para la celda (21-11): azulejo periódico de 12 × 12 m, 2 m de fondo en celdas de 0,25 m
// (h = 8 celdas: la no hidrostática muy acoplada), nivel integrado, con ruido de ±3 cm por columna y una corriente: la desviación máxima
// no crece en 20 s y el agua se conserva. (Antes del 21-11 crecía: la advección del caudal sin limitar con Euler explícito.)
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4174

```
// LA ONDA DE LA FORMA INTEGRADA, SOLA (22-11): en `LiquidLevelsSlope` todo integrado la ola libre se apagaba ~30 %/λ con la no hidrostática (y no
// sin ella). Aquí sin bandas ni niveles: un tanque periódico de UNA longitud de onda (λ 16 m, celdas de 0,5 m = 32 por λ), fondo plano, onda
// ESTACIONARIA lineal (a = 1 % de h; cota h + a·cos(kx), caudal 0) a kh 0,5, 1 y 2. Lo que debe salir: el periodo de Airy (ω² = g·k·tanh kh;
// la no hidrostática de una capa — Stelling y Zijlema 2003 — lo da a ±3 % hasta kh ~1 y a ±8 % en kh 2) y la amplitud tras 8 periodos ≥ 90 %
// (un esquema conservativo apenas pierde; FLIP/APIC 3D pierden 1-3 % por periodo). A/B `APIC_INT_NH=0`: hidrostática.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4361

```
// LA VENTANA DE MEDIDA, CUANDO EL FRENTE YA CRUZÓ EL HIJO (22-11): la ola nace en el borde con su rampa (2T) y el frente va a la
// velocidad de grupo; con 40 s y la segunda mitad, la punta de x+70 solo tenía ola la mitad de la ventana y salía "amortiguada"
// (perfil 115 → 71 % que se tomó por pérdida del 3D; con 80 s, 112 → 92-100 %). Se mide 20 s (≥ 4 T) desde que el frente pasa
// la punta lejana + 2T. `LVSW_T` (diagnóstico): fin de la corrida (s), midiendo su segunda mitad.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4415

```
// LA HORA DE LO LEÍDO (22-11): la del estado del hijo (su tiempo simulado: todos nacen en t = 0), no la del reloj del test — el
// hijo va hasta un paso de raíz por detrás (0,13 s ≈ 10° con esta ola) y la fase medida lo llevaba dentro.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4521

```
// `LVSL_INT=1` (22-11): la MISMA playa con todos los niveles INTEGRADOS — la rompiente del juego cuando no hay 3D: ¿asomera y rompe (disipa)
// donde Weggel, o se afila en picos? (la rotura de la forma integrada, `intBreakNu` en el shader)
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4744

```
// LA COSTA NO SE CORTA (22-11, Andoni con una captura: "¿el agua en la costa con el agua nueva está cortada?"): en el juego, con
// `HARUKA_WATER_LEVELS=1`, la arena bajo el nivel del mar junto a la orilla se veía SECA, con un borde recto. Raíz integrada de 16 m (como
// en el juego, gruesa) y niveles de 8, 4 y 2 m sobre la orilla; lecho 1:10 con la orilla 2 m antes del centro de una celda de la raíz (esa
// celda, seca por su centro, tiene parte bajo el mar). Lo que fija a los 20 s: toda columna del nivel más fino con el lecho > 15 cm bajo el
// reposo tiene al menos la MITAD de su calado de agua (nada de columnas secas bajo el mar).
// ── LA LLUVIA EN TIERRA CONSERVA EL AGUA (27-11) ──────────────────────────────────────────────────────────────────────────────────
// El líquido sustituye a las aguas someras: la lluvia (`LiquidLevels::setSources`) cae en las columnas sobre el reposo. En el juego, tierra
// adentro, el agua crecía MUCHO más deprisa de lo que llovía (×7-13): hijos que nacían con la COTA del padre (su lecho grueso), bordes que
// tomaban la cota de una columna seca, el retorno con la cota de un punto. Aquí: una CUENCA CERRADA en tierra (un cuenco, todo sobre el
// reposo: el agua no se escapa), 60 s de lluvia de 1 mm/s; el agua total frente a lluvia · área · tiempo. Dos montajes: la raíz sola, y la
// raíz con un hijo integrado en el centro (el nacimiento, la banda y el retorno en tierra).
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4758

```
// 0 raíz sola · 1 raíz + hijo · 2 raíz sola sobre RELIEVE (27-11: en el juego, terreno de verdad con desniveles de decenas de metros
// entre columnas, cada nivel creaba agua — 25× la lluvia — y el cuenco liso no lo veía).
// 3 raíz + hijo con relieve · 4 lo mismo con el hijo REHECHO cada 5 s (en el juego el plan cambia y los niveles nacen heredando).
// 5 lo mismo con el paso de raíz REPARTIDO en muchos frames (presupuesto mínimo): la disposición nueva espera y se aplica DENTRO de
// `step`, como en el juego — el nivel nuevo sembraba antes de saber su reposo y copiaba la cota del padre (27-11).
// 6/7 una LADERA con hoyas (pendiente 1:20 hacia x = 0 + relieve corto): raíz sola y raíz + hijo. El hijo junta agua en sus hoyas
// y la ladera la lleva FUERA de él (en el cuenco iba hacia dentro): con el retorno en tierra el padre la recibía como montículos que
// corrían ladera abajo sin quitársela al hijo — agua creada en cada retorno (27-11, en el juego 2-3× la lluvia). Raíz + hijo ≤ raíz sola.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4862

```
// (27-11) EL CLIMA POR SITIO: llueve BAJO LA NUBE (un mapa por celdas, no un valor en la cámara) y el SUELO TRAGA. Tierra llana (lecho a
// 5 m sobre el reposo), solo la raíz integrada de 8 m, 60 s. (1) La mitad oeste bajo la nube y la este sin ella: lámina = lluvia·T en el oeste
// y nada en el este. (2) Lluvia en todo y un suelo que traga la mitad: la lámina = lo que da la ecuación del suelo (capacidad `kSoilMax` 0,15 m,
// drenaje 0,1 de la conductividad lleno) integrada aquí, y menos que sin suelo; helado (conductividad 0), toda la lluvia.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:4958

```
// (27-11) EL TORNADO, EN EL AIRE Y EN EL AGUA. (A) El aire: `WeatherSystem::vortexWindAt` es un Rankine — tangencial máximo = el del vórtice en
// el radio del núcleo, la mitad a dos núcleos, nada en el eje; entra hacia el eje, sube en el núcleo y no existe sobre su techo. (B) El agua: el
// líquido (raíz integrada de 8 m sobre un mar de 10 m, 512 m de lado) con un vórtice de 50 m/s y núcleo de 40 m en el centro, 90 s: el agua SUBE
// en el núcleo lo que da el barómetro inverso (ρ_aire·v²/(ρ_agua·g) = 0,31 m, ±35 %: también gira y eso la baja algo), GIRA en el sentido del
// vórtice, y lejos se queda en su nivel.
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:5043

```
// (28-11) MAR PROFUNDO: la raíz como la pone `LiquidSea` en alta mar (54 × 54 columnas integradas de 245,76 m sobre 5 059 m de fondo,
// celdas altas, el mar en reposo por el borde): 60 s y su nivel medio se queda en el reposo. En el juego, a 45,10, se iba a −370 m y el
// acorazado se hundía (con el líquido apagado flotaba).
```

## `tests/Physics/Fluid/TestApicFluidGPU.cpp`:5088

```
// (28-11) Y UN HIJO 3D sobre ese fondo (el plan los pone 3D en alta mar: el fondo da de sobra): tiene que tener AGUA. En el juego
// nacían secos (su cota = su lecho recortado, −2 000 m) y su retorno vaciaba la raíz.
```
