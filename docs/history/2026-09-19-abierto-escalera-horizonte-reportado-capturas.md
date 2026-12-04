# ⚠️ ABIERTO: LA ESCALERA DEL HORIZONTE (19-09, reportado con capturas)

**Síntoma**, en palabras de Andoni y con dos capturas (una en zoom): la silueta del terreno contra el
cielo sale como una **escalera de rectángulos planos** del ancho de un nodo; la capa de nube se
**recorta con líneas rectas** paralelas al horizonte y por eso parece acabarse más cerca de lo que
está; y por debajo de cierta altura aparece «un fantasma de una nube, un manchurrón como si estuviera
lejos». Sigue ahí después de todo lo de abajo.

**Lo DESCARTADO, con medida** (no repetir):
- El recorte contra la profundidad de escena. Sonda `HARUKA_CLOUD_MODES=263` en la partida: **azul
  puro en todo el cielo**, o sea que ahí no hay escena contra la que recortar.
- El tope de la marcha a 4·L de perspectiva aérea: perfil de óptica por elevación **con la base de la
  partida** (2 470 m), sin escalón — el mayor salto entre filas vecinas es 0,67 y es ruido dentro de
  la pared (test `6-C` del banco).
- Los segmentos de cobertura correlada (ya sustituidos por la forma continua `harukaCorrT`).
- La malla base del planeta: con el pase v5 no se dibuja.
- Saturación del presupuesto de nodos: con el cono de visión la demanda es **447 → 966** nodos contra
  **3 072** de presupuesto (el «6 215» de una nota anterior era sin cono, y era mío: corregido).
- El grosor de la malla lejana: el quad dibujado mide **~5,2 px de ancho de 5 km a 400 km**, uniforme.
- La huella del PÍXEL en el LOD de la nube: con `HARUKA_CLOUD_RESDIV=1` (pase a resolución completa)
  el manchurrón **no desaparece**.
- `sSub`/`wFund` con el píxel solo (sin el paso): grano del nivel medio 6 → 12 %, presencia 32 → 15 %.
- Huella isótropa por media geométrica de paso y píxel: grano del cúmulo 56 → 63 %, sin ganar forma.
- En el PASE, tomar la profundidad más lejana de la huella: deja de recortar (la cordillera pasa de
  0 % a 99,3 % de nube por delante). La más cercana: agranda el escalón.

**Lo HECHO que lo mejora pero no lo cierra**:
- Horizonte de nodos por COTA (`R + maxM`), que es lo que devolvió las cordilleras al cuadro.
- No dibujar la MESETA del horizonte: un nodo caído ≥ 2 niveles a ancestro y más allá de 1,2× el
  horizonte liso se salta (`FrameStats::plateauSkipped`, sale en el log del terreno). Con el pool de
  la partida casi no dispara (test: pool 96 → 5 saltos; pool 4096 → 0).
- LOD de la FUNDAMENTAL del campo a Nyquist (`HARUKA_CLOUD_LOD0_*` = 1/4, 1/2): la forma de la nube
  llega al doble de distancia; las octavas finas se quedan en (1/6, 1/3) porque aflojarlas dispara el
  grano (medio 6 → 16 %).
- Composición de la nube **guiada por profundidad** (`cloud_upsample.frag` lee la copia de
  profundidad y pesa los 16 taps por afinidad): error en el borde de una silueta escalonada **14,6
  contra 17,8 de 255 (18 % menos)**.

**Lo que queda por mirar**, en este orden:
1. La SILUETA del terreno en sí: de dónde salen los escalones planos del ancho de un nodo si el quad
   mide 5 px. Candidato con más peso: la resolución del bake global de altura (**512 × 256 = 78 km
   por téxel**) que da la forma de baja frecuencia a lo lejos; el detalle procedural se corta por
   `quadM`. Instrumento listo: `HARUKA_TERRAIN_V5_DEBUG=4` (color por zancada, también el agua) y
   `=1` (por nivel), y el log `descartes: ... / MESETA del horizonte N`.
2. El manchurrón: queda la huella del PASO de la marcha (se satura en ~359 m a media distancia y mata
   las octavas de detalle). Filtrar anisótropo de verdad (a lo largo del rayo) es la vía correcta; la
   media geométrica ya se probó y sube el grano.
3. Coste: el pase de nubes va a **27,9 ms** en GL a 256²/64 pasos tras la luz física. Sin medir en el
   juego (falta una corrida con `HARUKA_NO_VSYNC=1`).

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3582)._
