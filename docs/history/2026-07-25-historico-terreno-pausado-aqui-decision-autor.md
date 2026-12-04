# ⏸️ (histórico) TERRENO — PAUSADO AQUÍ (2026-07-25, decisión del autor). Estado y qué queda

Detalle completo en memoria [[terreno-v3]]. Resumen para retomar sin re-derivar nada:

**El suelo es UNO solo y ya no se mueve.** La superficie de referencia (`reference_surface.{h,cpp}`)
sustituyó a los TRES suelos que había. `giro` con meso ON **en frío** pasó de 118.889 m a **0.000 m**
(props 150.524 → 0.000). El meso ya NO mueve el terreno.

**⚠️ Dos premisas de este archivo eran FALSAS y están corregidas:**
- **La "pirámide de mips" NO hace falta.** Se derivaba de "la colisión lee la malla dibujada", y eso ya
  no es cierto. Además, contra el analítico PUNTUAL el 1 cm es inalcanzable con pirámide o sin ella
  (medido: 7.81 m de pico — una malla lineal a 23 m/vértice no reproduce detalle de 40 m/téxel). Lo que
  hacía falta era que ambos lados leyeran **la misma retícula**.
- **Los 42.783 m del geomorph eran CACHÉ CALIENTE.** En frío daba 118.889 m. **Medir el terreno con
  `HARUKA_DISKCACHE=0`**, que es el caso del jugador que estrena mundo.

**Lo único que falta para el 1 cm**: `render_collision_parity` da **0.0060 m de media y 0.0177 m el
peor** dentro del radio de juego (venía de 0.5989 / 5.09). El test queda EN ROJO a propósito: es el
requisito del autor, no un umbral cómodo.
- Ya no depende de LOD, cámara, streaming ni meso. Es **ruido de float32 repartido** entre términos
  (peor, en m: montañas 0.131 · midRelief 0.052 · campo 0.048 · lecho marino 0.047), cada uno de unos
  pocos ulps sobre su amplitud = el suelo de evaluar la misma fórmula en dos procesadores.
- Bajar de ahí = llevar más de la cadena de términos a **double en los dos lados**, y eso hay que
  MEDIRLO en `terrain.draw` antes de comprometerse (fp64 en GPU va a ~1/32 de rate). La alternativa
  razonable es aceptar ~2 cm de pico con 6 mm de media.
- **Más visible que eso: los outliers de `parity` (max 37.5 m, 3/4096).** Están en las RAMAS de después
  de la suma (recorte de costa `landMask>0.5` y lagos), no en los términos. Ir a por esto primero.

**Herramienta que dejó la sesión, y su lección**: tres hipótesis razonadas a ojo salieron NEUTRAS
seguidas. Lo que resolvió fue instrumentar: `u_dbgTerm` (shader) + `terrainDebugTerms()` (CPU) →
`./haruka_tests parity` compara **término a término**. Así se cazó que el SSBO del campo se
RE-MUESTREABA en vez de copiarse (0.58 m de pico él solo).

**Si se retoma el MESO**: ya no está bloqueado por estabilidad del suelo. El criterio de aceptación
sigue escrito en `mesoEnabled()`: `HARUKA_MESO=1 HARUKA_DISKCACHE=0 ./haruka_tests giro` ≤ 0.01 m
(hoy: 0.000 m). Lo que falta es decidir si su detalle aporta lo suficiente frente a su coste.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 857)._
