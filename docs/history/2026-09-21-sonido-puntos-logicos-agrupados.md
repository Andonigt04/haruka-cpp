# 21-09 — SONIDO POR PUNTOS LÓGICOS, agrupados (Andoni: «un pie sobre una rama crea un punto donde se rompe; el viento… ¿global?; los que hacen el mismo sonido se agrupan»)

**Qué había**: OpenAL con tonos procedurales y WAV, `playSound(pos)`/`addSource(pos)` con oclusión
por pathfind, y NI UN asset de audio (assets/ no tiene carpeta de sonido). Nada sonaba en el mundo.

**Qué hay** (`src/Haruka/Audio/`):
- `sound_synth.*`: 12 sonidos SINTETIZADOS al arrancar (bucles: viento en el oído, hojas, rompiente,
  chapoteo, sumergido; disparos: pisada hierba/arena/roca/nieve/agua, chapuzón, crujido). Ruido
  filtrado + envolvente con periodos enteros en el bucle + fundido cola→cabeza. ~3 MB PCM a 22 050 Hz.
- `sound_points.*`: PUNTOS. `add/set/remove` persistentes (objetos que suenan mientras algo les pasa)
  y `emit` (hechos). Los del MISMO sonido se agrupan por sector (12 azimut × 3 anillos 15/45/160 m,
  más el "centro" a < 1 m del oído): una voz en el centroide con la energía SUMADA (√N: cien
  árboles = 10× uno). Presupuesto 24 voces; un grupo conserva su ranura (no reinicia el bucle);
  el que se va se apaga en 100 ms. Atenúa esto (ref 6 m, 1/d), no OpenAL (rolloff 0).
- `AudioManager::points()` + `setVolumes(master, ambiente, efectos)` (MasterVolume NO se aplicaba
  en ningún sitio: ahora es AL_GAIN del listener) + `setSubmerged` (amortigua ×0,15). Ajuste nuevo
  `AmbientVolume` (panel, ini, `audio.ambient`).

**Juego**: `scripts/WorldSound.cpp` — viento en el oído (punto en la cámara, potencia por
`windAt`, tono 0,85–1,15), cada árbol a < 120 m con hojas (no hierba/muerto/cactus) un punto
en la copa (barrido cada 0,5 s), retícula polar 12×3 (18/40/90 m) de agua: rompiente por espuma
y chapoteo por presencia, sumergido si la lámina tapa la cámara. `Player::updateSounds`: pisada
por zancada (0,85 m) con material (charco/nieve/arena/hierba), chapuzón al cruzar la lámina.
`Init.cpp`: crujido DONDE se rompe la rama/tronco. Consola: `sonido`.

**Medido** (`haruka_tests sonido`, 53 comprobaciones): costura de cada bucle ≤ p99 de saltos
vecinos (y la contraprueba con un salto a mano la detecta); hojas 60 %+ de energía > 800 Hz,
viento < 20 %; rompiente 3 olas/vuelta; 100 árboles al este = 1 voz g=0,75 (√100 × 0,075), uno
solo 0,075; 50 este + 50 oeste = 2; hojas+rompiente mismo sector = 2; 72 grupos → 24 voces, las
más fuertes; cruzar de sector apaga la vieja y nace otra; 5 crujidos = 1 disparo √5 más fuerte.

**Sin verificar**: TODO lo del juego (no se ha lanzado): cómo suena cada síntesis, las potencias
relativas (0,9 viento, 0,35 hojas, 0,8 rompiente, 0,25 chapoteo, 0,4 pisada), que el barrido de
árboles encuentre árboles (depende de que el scatter global esté vivo), el coste del barrido de
agua (36 celdas × 3 muestreos de terreno cada 0,5 s). No hay oclusión de los grupos por terreno
(los `addSource` viejos sí la tienen). Pisada "roca" existe pero nada la dispara (no hay material
roca en `groundCoverAt`). Criaturas y vehículos no emiten puntos. Al cruzar una frontera de
sector la voz vieja y la nueva se solapan 100 ms con fases distintas del mismo bucle.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3907)._
