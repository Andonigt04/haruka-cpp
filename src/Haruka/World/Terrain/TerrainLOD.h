#pragma once
/**
 * @file TerrainLOD.h
 * @brief Las CIFRAS de LOD del terreno, en un solo sitio. GL-free y puro.
 *
 * Por qué existe este fichero
 * ---------------------------
 * `TerrainDetail.h` resolvió bien el problema de "una función, dos lenguajes": la altura vive en
 * dos ficheros gemelos que se cambian a la vez (§3 de TERRENO.md). Pero el LOD —el `triM` con el
 * que se evalúa esa altura, y la rejilla con la que la física la tesela— se quedó fuera: la misma
 * fórmula estaba ESCRITA A MANO en cuatro sitios (`clipmap.tese`, `terrain.tese`,
 * `WorldSystemProvider.h` y, otra vez, dentro del test que decía comprobarla).
 *
 * ⚠️ Ese es exactamente el fallo que hizo inútil a `detail_triM_parity`: el test se escribía su
 * propia copia de `max(rad·0.002, floor)` y la comparaba con otra copia suya. Comparaba `f(x)` con
 * `f(x)`, daba 0.0000 m y NO PODÍA FALLAR — habría seguido en verde aunque el motor usara una
 * fórmula distinta. Un test que copia la fórmula que audita no audita nada.
 *
 * Regla: si un número de LOD aparece en un shader Y en C++, su definición vive AQUÍ y el shader es
 * su gemelo declarado (igual que `terrain_detail.glsl` lo es de `TerrainDetail.h`). Los tests
 * llaman a estas funciones; nunca las reescriben.
 */

#include <cmath>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

namespace Haruka::World::Terrain {

// =================================================================================================
// Geometría del clipmap — gemelo de clipmap.tesc + Planet.cpp (llenado de ClipParams)
// =================================================================================================

/// Lado del parche de la rejilla del clipmap, en metros. Gemelo de `Planet.cpp` (PATCH) y del
/// `uClipOrigin.w` que se sube en ClipParams.
inline constexpr double TERRAIN_CLIP_PATCH_M = 128.0;

/// Tope de teselación del clipmap. Gemelo de `clipmap.tesc` (`clamp(..., 1.0, 32.0)`).
/// ⚠️ Bajó de 64 a 32 para que la teselación costara 4× menos. El efecto colateral —que el quad
/// pasara de 2 m a 4 m— es el que NO se propagó al `triM`, y es lo que arregla `TERRAIN_TRIM_FLOOR`.
inline constexpr double TERRAIN_CLIP_TESS_CAP = 32.0;

/// Lo que MIDE de verdad un triángulo del clipmap delante de la cámara. Derivado, no escrito a mano:
/// si alguien toca el parche o el tope, esto y el piso de `triM` se mueven con él.
inline constexpr double TERRAIN_CLIP_QUAD_M = TERRAIN_CLIP_PATCH_M / TERRAIN_CLIP_TESS_CAP;

/// Tope de teselación de la MALLA BASE. Gemelo del techo de `ringCap` en `terrain.tesc`.
/// ⚠️ Estuvo en 128 —por encima del máximo del hardware— y el driver lo recortaba en silencio, así
/// que el shader hacía algo distinto de lo que su comentario afirmaba. `terrain_lod_invariants` lo
/// vigila ahora: cualquier tope por encima de `TERRAIN_MAX_TESS_GEN_LEVEL` es un no-op disfrazado.
inline constexpr double TERRAIN_MESH_TESS_CAP = 64.0;

/// El tope de teselación que el HARDWARE concede, no el que se pida. Es de silicio: el mismo en
/// OpenGL, Vulkan y D3D, y el mínimo que el spec garantiza. Un `gl_TessLevel*` por encima de esto
/// NO da error — se recorta en silencio, así que el shader hace algo distinto de lo que dice.
/// Comprobado en la máquina de desarrollo: `GL_MAX_TESS_GEN_LEVEL = 64`.
inline constexpr double TERRAIN_MAX_TESS_GEN_LEVEL = 64.0;

// =================================================================================================
// `triM` — el tamaño de triángulo con el que se evalúa la altura
// =================================================================================================

/// Pendiente de `triM` con la distancia tangente. Gemelo de `clipmap.tese` (`rad·0.002`) y de la
/// malla de colisión. Es un ángulo: el triángulo crece con lo que abarca en pantalla.
inline constexpr double TERRAIN_TRIM_SLOPE = 0.002;

/// Celda del anillo de colisión MÁS FINO, y con ella el piso de `triM`.
///
/// ⚠️ ES EL TÉXEL DEL RENDER, redondeado a la baja a potencia de dos. El pase de nodos dibuja a
/// `R·(π/2)/2^17/128` = **0,596 m** por téxel; la colisión tenía celdas de 4 m heredadas del quad del
/// clipmap, así que lo que se veía y lo que se pisaba eran dos superficies separadas 0,15-0,25 m.
/// Potencia de dos para que la retícula siga siendo múltiplo exacto al doblar hacia fuera.
inline constexpr double TERRAIN_RING_FINE_CELL = 0.5;

/// Piso de `triM` en el campo cercano — y, con él, la definición de LA SUPERFICIE que se pisa.
///
/// ⚠️ Not an antialiasing constant: the height DEPENDS on `triM` (§3.1's Nyquist brake turns off octaves
/// finer than the triangle), so this number defines which surface exists. It is DERIVED from the
/// consuming grid — the finest COLLISION ring's cell (0.5 m) — or it goes sub-Nyquist. See docs/history/2026-09-21-terrain-node-lod-decisions.md
inline constexpr double TERRAIN_COLLISION_TRIM_FLOOR = 0.5960464477539063;   // 6371 km · π/2 / 2^17 / 128
/// ⚠️ THE FLOOR IS THE CONSUMER'S CELL, NOT NEGOTIABLE: `triM` cannot cut finer than the grid that
/// represents the result (sub-Nyquist boils when moving). The consumer is the COLLISION ring (0.5 m).
/// It is NOT clipmap residue and must not be tied to the node texel; `terrain_lod_invariants` guards it.
inline constexpr double TERRAIN_TRIM_FLOOR = TERRAIN_RING_FINE_CELL;

/**
 * @brief Piso de `triM` para el SOMBREADO per-píxel. **A propósito distinto del de la geometría.**
 *
 * ⚠️ WITHOUT IT THE TERRAIN'S FINEST OCTAVE IS DEAD: the ladder in `TerrainDetail.h` ends at λ = 4.5 m
 * (±0.7 m), guarded by `minFeatureM < 2.25`, and the GEOMETRY floor never satisfies that. See docs/history/2026-09-21-terrain-node-lod-decisions.md
 *
 * POR QUÉ PUEDEN SER DISTINTOS, que es la pregunta obvia: geometría y sombreado se muestrean a
 * frecuencias distintas. La geometría vive en los VÉRTICES (4 m de separación) y detalle más fino que
 * eso es sub-Nyquist — el hervido de §3.1, y por eso su piso NO se toca. El sombreado vive en los
 * PÍXELES, y un píxel a 10 m del jugador abarca centímetros: ahí caben cuatro octavas más sin
 * acercarse a su límite. Atarlos era confundir dos tasas de muestreo distintas.
 *
 * DE DÓNDE SALE EL VALOR, que NO es "el más grueso que la enciende": el peso de una octava es
 * `octaveWeight(λ, triM) = clamp(λ/(2·triM) − 1, 0, 1)`, o sea una RAMPA, no un interruptor. Con la
 * guarda justo rozada (`triM` = 2.0) la octava entra al **12,5 %** — ±8,75 cm en vez de sus ±0,7 m.
 * Encenderla así es casi no encenderla. El peso llega a 1 en `λ/4`:
 *
 *     octaveWeight(4.5, 1.125) = 4.5/2.25 − 1 = 1.0
 *
 * De ahí el 1.125: es **λ_fina / 4**, el valor derivado en el que la octava aporta su amplitud
 * completa. Bajar de ahí no compra nada (el peso ya está topado en 1) y solo pagaría evaluaciones.
 *
 * Y es seguro para el sombreado: λ = 4,5 m a 1 km son ~4,5 píxeles, y más cerca aún más. El
 * sub-Nyquist que este piso NO puede provocar es el de la MALLA, y la malla no lo usa.
 *
 * ⚠️ NO ENTRA EN LA PARIDAD. El contrato es sobre la ALTURA (lo que se pisa contra lo que se dibuja);
 * esto solo cambia la NORMAL con la que se ilumina. La colisión no lo lee.
 *
 * Gemelo de `harukaPixelTriM` en `planet/biome.frag`. Lo vigila `test_terrain_finest_octave`.
 */
inline constexpr double TERRAIN_TRIM_FLOOR_PIXEL = 1.125;   // = lambda_fina/4 (ver arriba)

/**
 * @brief `triM` a una distancia tangente `radM` de la cámara/jugador, en metros.
 *
 * LA fuente de este numero para el motor entero: colision, props, malla base y tests.
 *
 * Its floor follows the finest collision ring's cell (the consumer), not any render grid.
 */
inline float terrainTriM(double radM) {
    const double t = radM * TERRAIN_TRIM_SLOPE;
    return (float)(t > TERRAIN_TRIM_FLOOR ? t : TERRAIN_TRIM_FLOOR);
}

// (Aqui vivia `terrainTriMForCollision`, escrita para arreglar justo esta disparidad y que NO LA
// LLAMABA NADIE: quedo desconectada. Su piso —el texel del nodo— es ahora el de `terrainTriM`, asi
// que la funcion sobraba. Ver la nota de TERRAIN_TRIM_FLOOR.)

/**
 * @brief ¿Toca RE-ANCLAR el anillo cercano? Con banda muerta, que es lo que le faltaba.
 *
 * Why
 * ---
 * The anchor is quantised with a hard `round` (see `terrainClipFrame`); comparing anchors by exact
 * equality makes a player standing on a cell edge flip between two anchors EVERY FRAME (two slightly
 * different surfaces, the ground pushing the character back across the edge: a limit cycle — "I can't
 * stand still"). See docs/history/2026-08-12-ground-collision-changes.md
 *
 * Por qué la banda muerta va AQUÍ y no en `terrainClipFrame`
 * ---------------------------------------------------------
 * Porque aquella es una función PURA de la posición, compartida por render, colisión y tests: es lo
 * que garantiza que los tres describan el mismo suelo. Una banda muerta es, por definición, memoria
 * del camino recorrido. Metida ahí envenenaría a los tres; aquí solo decide CUÁNDO se reconstruye,
 * no QUÉ se construye.
 *
 * El umbral
 * ---------
 * Un punto puede estar a `quad·0,707` de su propia ancla (la diagonal de la celda), así que el
 * umbral tiene que superar eso o se saltaría estando aún dentro de la celda de siempre. `0,75·quad`
 * (3 m con quads de 4 m) lo cubre con margen. Retrasa el re-anclaje como mucho 3 m sobre un anillo
 * de ±192 m: irrelevante para lo que cubre, decisivo para que deje de temblar.
 *
 * @param curAnchor  ancla vigente (dirección unitaria desde el centro del planeta)
 * @param posDir     dirección actual del jugador (no hace falta normalizar)
 * @param radiusM    radio del planeta, para pasar el ángulo a metros
 */
inline bool terrainAnchorShouldJump(const glm::dvec3& curAnchor, const glm::dvec3& posDir,
                                    double radiusM) {
    const double lc = glm::length(curAnchor), lp = glm::length(posDir);
    if (lc < 1e-12 || lp < 1e-12) return true;
    const double c = glm::clamp(glm::dot(curAnchor / lc, posDir / lp), -1.0, 1.0);
    const double distM = std::acos(c) * radiusM;      // separación TANGENCIAL en metros
    return distM > TERRAIN_CLIP_QUAD_M * 0.75;
}

// =================================================================================================
// ANILLOS ANIDADOS del clipmap — gemelo de `clipmap.tesc` (edgeFactor) y del bucle de `Planet.cpp`
// =================================================================================================

/// Nivel de teselación de una arista de longitud `arcM` a distancia `dM`. GEMELO EXACTO de
/// `edgeFactor` en `clipmap.tesc`, redondeo a potencia de dos incluido.
///
/// ⚠️ The rounding is NOT cosmetic: it keeps vertices on multiples of the quad (collision parity) and,
/// with nested rings, prevents CRACKS: the outer ring's edges are 2× longer and ask for a 2× level, and
/// only power-of-two rounding gives the SAME quad on both sides (otherwise T-junctions).
inline double terrainClipEdgeLevel(double arcM, double dM) {
    const double d = dM > 1.0 ? dM : 1.0;
    double lvl = arcM / (d * TERRAIN_TRIM_SLOPE * 2.0);   // 0.004 = TERRAIN_TRIM_SLOPE·2
    if (lvl < 1.0) lvl = 1.0;
    if (lvl > TERRAIN_CLIP_TESS_CAP) lvl = TERRAIN_CLIP_TESS_CAP;
    double p = std::exp2(std::floor(std::log2(lvl)));
    if (p < 1.0) p = 1.0;
    if (p > TERRAIN_CLIP_TESS_CAP) p = TERRAIN_CLIP_TESS_CAP;
    return p;
}

/// Índice del anillo que dibuja la distancia tangente `dM`, siendo `cover0` el semi-lado del
/// nivel 0. Cada nivel dobla escala y alcance, así que es el logaritmo en base dos.
inline int terrainClipRingIndex(double dM, double cover0) {
    if (dM <= cover0) return 0;
    const int r = (int)std::ceil(std::log2(dM / cover0));
    return r > 0 ? r : 0;
}

/// Lado real del quad dibujado a distancia `dM` con anillos anidados.
inline double terrainClipRingQuadM(double dM, double cover0) {
    const int    r   = terrainClipRingIndex(dM, cover0);
    const double arc = TERRAIN_CLIP_PATCH_M * std::exp2((double)r);
    return arc / terrainClipEdgeLevel(arc, dM);
}

// =================================================================================================
// Rejilla por anillos de la malla de COLISIÓN (§9 Fase 3)
// =================================================================================================

/// Paso de la rejilla de colisión al pie del jugador, en metros.
///
/// ⚠️ ES EL QUAD DEL RENDER, y eso no es una coincidencia: es la única forma de que la disparidad
/// entre lo que se dibuja y lo que se pisa sea CERO en vez de pequeña. Ver
/// `TERRAIN_COLLIDE_UNIFORM_M`. Valía 3.0 m —un número redondo sin relación con el render— y con él
/// las dos superficies eran poligonales sobre retículas incompatibles, así que se separaban por la
/// sagita de la celda por mucho que se afinara: 6,2 cm en el peor caso a pie.
inline constexpr double TERRAIN_RING_INNER_STEP = TERRAIN_CLIP_QUAD_M;

/// Radio del bloque UNIFORME de la colisión, en metros. Dentro de él el paso es exactamente
/// `TERRAIN_CLIP_QUAD_M` y los nodos caen en múltiplos de esa medida.
///
/// El porqué
/// ---------
/// Render and collision tessellate the SAME function; within a cell both are planes. If the lattices
/// do not coincide the surfaces separate by the coarser cell's sagitta; when they COINCIDE the result is
/// *exactly 0** (same vertices, same bilinear, same anchored frame `terrainClipFrame(..., snapRadius)`).
/// The radius need not cover the whole box, only **how far the player can go between rebuilds** (the
/// mesh is rebuilt after 48 m of drift); ±256 m gives a 5.3× margin. The full grid is ~2.5× the
/// vertices of a block-less one — affordable because the `MeshShape` is built OFF the physics thread,
/// but ±512 m would make it ~5×. Outside the block the geometric rings continue. See docs/history/2026-08-12-ground-collision-changes.md
inline constexpr double TERRAIN_COLLIDE_UNIFORM_M = 256.0;

/// Cuánto crece el paso por anillo de distancia. ⚠️ Este número decide la disparidad entre lo que
/// se DIBUJA y lo que se PISA lejos del jugador: la malla es lineal dentro de cada celda, así que
/// la sagita crece con el paso. Lo mide `terrain_chord_error`; no es un ajuste libre.
inline constexpr double TERRAIN_RING_GROWTH = 1.12;

/// Semi-lado del clipmap en la calidad más baja (31 parches). Dentro de esa caja el render dibuja
/// geometría fina, así que la colisión NO puede ir por celdas de cientos de metros.
inline constexpr double TERRAIN_CLIP_COVER_MIN_M = 31.0 * TERRAIN_CLIP_PATCH_M * 0.5;

/// Tope del paso de la colisión DENTRO de la caja del clipmap.
///
/// El crecimiento ×1,12 arranca en el pie del jugador, así que a 1,6 km la celda ya medía 199 m
/// mientras el render dibujaba quads de ~8 m: **10,18 m de separación entre el suelo que se ve y el
/// que se pisa, dentro de la propia caja del clipmap**. El arreglo no es bajar el crecimiento (para
/// llegar a ~3 m haría falta 1,06 → 3,2× vértices) sino TOPAR el paso donde el render es fino.
/// Medido: con tope de 25 m la disparidad baja a **1,20 m** por un 38 % más de vértices; con 50 m
/// queda en 2,34 m y **no cuesta ni un vértice más**. Fuera de la caja el paso crece libre, que es
/// donde el render también es grueso y la colisión solo tiene que llegar.
inline constexpr double TERRAIN_RING_MAX_STEP_IN_BOX = 25.0;

/// Crecimiento de la celda de COLISIÓN con la distancia, antes de redondear a potencia de dos.
///
/// Elegido para que la celda valga el quad exacto (4 m) justo hasta el borde del bloque uniforme y
/// duplique a partir de ahí: 4 m hasta 256 m, 8 hasta 512, 16 hasta 1024, 32 hasta el borde de la caja.
///
/// ⚠️ A COST KNOB, superlinear: this mesh is rebuilt whole every 48 m of drift, so its triangle count is
/// the time to build Jolt's AABB tree. See docs/history/2026-08-12-ground-collision-changes.md
inline constexpr double TERRAIN_COLLIDE_SLOPE = 0.016;

/// Tope de la celda de colisión dentro de la caja del clipmap, en metros.
///
/// ⚠️ TIENE que ser `TERRAIN_CLIP_QUAD_M · 2^k`. Valía 25 m (`TERRAIN_RING_MAX_STEP_IN_BOX`), que no es
/// múltiplo de 4: al aplicarlo con un `min` rompía justo la propiedad que hace que las retículas
/// compartan vértices, y la rejilla volvía a cruzarse con el render en vez de tocarlo.
///
/// Por qué 16 y no 32. Con el tope en 32 m la sagita peor DENTRO de la caja subía a **1,63 m** —peor
/// que los 1,05 m de la rejilla ×1,12 que esto sustituye—, porque la sagita va con la celda AL
/// CUADRADO. Medido con `terrain_chord_error`:
///
///     tope 32 m  ->  373 k tris  ·  sagita peor en la caja 1,63 m
///     tope 16 m  ->  508 k tris  ·  sagita peor en la caja 0,68 m     <- elegido
///
/// O sea: 1,4× más triángulos compran 3,6× menos separación. El near-field es 0 exacto en los dos.
inline constexpr double TERRAIN_COLLIDE_CELL_CAP = TERRAIN_CLIP_QUAD_M * 4.0;   // 16 m

/**
 * @brief Lado del quad que el CLIPMAP dibuja a una distancia tangente `radM`, en metros.
 *
 * GEMELO de `edgeFactor` en `clipmap.tesc`: el nivel es `clamp(arc/(d·0.004), 1, 32)` redondeado hacia
 * abajo a POTENCIA DE DOS, y el lado del quad es `arc/nivel`. Existe aquí, y no como un número escrito
 * a mano, porque es la regla que la malla de colisión tiene que seguir para compartir vértices con el
 * render: potencias de dos hacen que la retícula gruesa sea un SUBCONJUNTO de la fina, así que las dos
 * superficies coinciden en los puntos que comparten en vez de aproximarse.
 */
inline double terrainClipQuadAt(double radM) {
    const double arc = TERRAIN_CLIP_PATCH_M;
    const double d   = std::max(radM, 1.0);
    double lvl = arc / (d * 0.004);
    lvl = std::min(std::max(lvl, 1.0), TERRAIN_CLIP_TESS_CAP);
    lvl = std::exp2(std::floor(std::log2(lvl)));
    lvl = std::min(std::max(lvl, 1.0), TERRAIN_CLIP_TESS_CAP);
    return arc / lvl;
}

/**
 * @brief Celda de la malla de COLISIÓN a distancia `radM`, en metros. Siempre `quad · 2^k`.
 *
 * No es `terrainClipQuadAt` a secas, y la diferencia es una decisión de coste explícita:
 *
 *   · Copiar el render literalmente (4 m hasta 1 km, 8 m hasta el borde) da 749 nodos por eje —
 *     561 001 vértices y **1,12 M de triángulos** por reconstrucción de la `MeshShape` de Jolt, 6,4×
 *     lo que costaba. Se reconstruye cada vez que el jugador deriva 48 m: no cabe.
 *   · Lo que hace falta NO es copiar el render en todas partes, es que los vértices CAIGAN EN SU
 *     RETÍCULA. Como la celda es siempre `quad · 2^k`, la rejilla gruesa es un SUBCONJUNTO de la del
 *     render: las dos superficies se TOCAN en cada vértice compartido en vez de cruzarse. Entre
 *     vértices queda la cuerda, que es el mismo error que el render ya tiene contra la función.
 *
 * Dentro de `TERRAIN_COLLIDE_UNIFORM_M` la celda es el quad exacto y la disparidad es 0 — que es todo
 * el radio donde el jugador y los props tocan el suelo, o sea donde la paridad se puede observar.
 */
inline double terrainCollideCellAt(double radM) {
    const double want = std::max(radM * TERRAIN_COLLIDE_SLOPE, TERRAIN_RING_INNER_STEP);
    const double k    = std::exp2(std::ceil(std::log2(want / TERRAIN_RING_INNER_STEP)));
    const double cell = TERRAIN_RING_INNER_STEP * k;
    return std::min(cell, TERRAIN_COLLIDE_CELL_CAP);
}

// =================================================================================================
// El BLOQUE como HEIGHTFIELD (§9) — el trozo que Jolt puede representar sin malla
// =================================================================================================

/// Número de muestras por lado del heightfield de colisión.
///
/// ⚠️ POTENCIA DE DOS por exigencia de Jolt: `HeightFieldShapeSettings` divide la rejilla en bloques
/// de `mBlockSize` y documenta que `mSampleCount / mBlockSize` debe ser ≥ 2 y, para no desperdiciar
/// memoria ni rendimiento, potencia de dos.
///
/// ⚠️ CORRECCIÓN (medida): aquí ponía que «129 muestras es impar y Jolt no lo admite». **Es falso, y
/// la verdad es peor.** Jolt ACEPTA `mSampleCount = 129` sin error y lo REDONDEA EN SILENCIO al
/// múltiplo siguiente de `mBlockSize`: `GetSampleCount()` devuelve 130 y el AABB local llega a
/// +260 m en vez de a +256. O sea que aparece una fila y una columna de geometría que el motor no
/// escribe, justo en el BORDE — el sitio donde una superficie de más es una repisa fantasma. Un
/// tamaño impar no falla ruidosamente: miente. Ver `TERRAIN_RING_SAMPLES` para el tamaño con el que
/// sí se puede tener cobertura simétrica.
inline constexpr uint32_t TERRAIN_HF_SAMPLES = 128;

/// Coordenada tangente del PRIMER nodo del heightfield, en metros.
///
/// ⚠️ ASIMÉTRICO POR UNA CELDA, y es inevitable: un número PAR de muestras no puede repartirse
/// simétricamente alrededor del 0 sobre una retícula que tiene un nodo EN el 0. Se elige empezar en
/// `-TERRAIN_COLLIDE_UNIFORM_M` y terminar una celda antes por el lado positivo, en vez de centrarlo,
/// porque así **todos los nodos siguen siendo múltiplos exactos del quad** — sin lo cual el
/// heightfield dejaría de compartir vértices con el render.
/// ⚠️ NOTHING tests this property now: if this layout changes, check it by hand.
inline constexpr double TERRAIN_HF_LO = -TERRAIN_COLLIDE_UNIFORM_M;                     // -256 m

/// Coordenada tangente del ÚLTIMO nodo. Derivada, no escrita: sigue a las muestras y al quad.
inline constexpr double TERRAIN_HF_HI =
    TERRAIN_HF_LO + (double)(TERRAIN_HF_SAMPLES - 1) * TERRAIN_CLIP_QUAD_M;             // +252 m

/// ¿Cae la celda `[a,b]` ENTERAMENTE dentro del heightfield? La malla por anillos tiene que dejar ese
/// hueco: si las dos geometrías se solapan, Jolt genera contactos DOBLES en la misma superficie y el
/// personaje rebota o se queda enganchado en la frontera.
inline bool terrainHeightFieldCovers(double a, double b) {
    return a >= TERRAIN_HF_LO - 1e-9 && b <= TERRAIN_HF_HI + 1e-9;
}

// =================================================================================================
// ANILLOS CONCÉNTRICOS DE HEIGHTFIELD — la malla lejana sin árbol de triángulos
// =================================================================================================
//
// WHY: building the far `MeshShape`'s AABB tree dominates a rebuild; a `HeightFieldShape` builds none
// (~38× cheaper, with fewer samples and more reach). Re-meshing only the perimeter cannot work: the
// frame re-anchors with the player and nodes are tangent offsets, so after drift none coincide.
// THE PRICE: rings DO have seams — at the k/k−1 border the fine side has a node at the coarse edge's
// midpoint, a STEP of the coarse cell's sagitta (`terrain_ring_seam`), not a hole. See docs/history/2026-08-12-ground-collision-changes.md

/// Semi-lado del HUECO que el clipmap deja para que lo rellene el anillo cercano, en metros.
///
/// ⚠️ NO son los 256 m del anillo, y el motivo es geométrico, no una elección. El clipmap es una
/// rejilla de `NC × NC` parches de 128 m con las esquinas en `(i − NC/2)·128`, y `NC` vale 31, 47, 63
/// o 95 — **siempre impar**. Con NC impar los bordes de parche caen en múltiplos IMPARES de 64:
/// …−192, −64, +64, +192, +320… **256 no es borde de parche.**
///
/// Y el borde del hueco tiene que serlo, porque un parche se descarta entero o no se descarta:
///
///   · recortando "parches enteros dentro de 256" el trozo 192-256 lo dibujarían LOS DOS → dos
///     superficies sobre el mismo suelo, que es el z-fighting que este paso viene a quitar;
///   · recortando los que TOCAN el hueco, entre 256 y 320 no dibujaría nadie → un agujero real por
///     el que se ve el espacio.
///
/// Así que el hueco es el mayor cuadrado alineado a parche que cabe en el anillo: `1,5 · 128` = 192 m.
/// La banda 192-256 m la sigue dibujando el clipmap (el anillo la tiene, pero no la dibuja), o sea que
/// ahí la paridad sigue siendo la de antes. Es a 192 m del jugador: no es donde se camina.
inline constexpr double TERRAIN_CLIP_HOLE_M = TERRAIN_CLIP_PATCH_M * 1.5;   // 192 m

/// Semi-anchura en NODOS de un anillo NORMAL (fuera de la caja del clipmap). Los anillos de dentro
/// de la caja la suben para poder topar su celda sin dejar de cubrir el doble que el de dentro.
inline constexpr int TERRAIN_RING_BASE_HALF = 64;

/// Muestras por lado de un anillo. Ver el ⚠️ de `TERRAIN_HF_SAMPLES`: un tamaño impar NO da error,
/// Jolt lo redondea en silencio y aparece geometría fantasma en el borde.
///
/// Por qué 130 y no 128. La cobertura tiene que ser SIMÉTRICA para que la costura entre niveles caiga
/// exactamente donde acaba el nivel de dentro: el nivel k−1 llega a `±64·celda(k−1)` = `±32·celda(k)`,
/// y el hueco del nivel k tiene que valer eso mismo. Con 128 muestras la cobertura es asimétrica por
/// media celda gruesa (ver `TERRAIN_HF_LO`) y la costura queda o solapada —contactos DOBLES, que es
/// el fallo que `terrainHeightFieldCovers` existe para evitar— o con un hueco por el que se cae.
/// Con 130 el índice 0 sobra: se marca SIN COLISIÓN y quedan 129 nodos útiles, `-64·celda … +64·celda`.
inline constexpr uint32_t TERRAIN_RING_SAMPLES = 2 * TERRAIN_RING_BASE_HALF + 2;   // 130

/// Geometría de UN anillo. El tamaño NO es igual en todos: ver `terrainRingLayout`.
struct TerrainRingSpec {
    double   cell    = 0.0;   ///< Lado de la celda, m. Siempre múltiplo del quad del render.
    int      half    = 0;     ///< Semi-anchura en nodos → cubre `±half·cell`.
    double   extent  = 0.0;   ///< `half·cell`, en metros.
    double   hole    = 0.0;   ///< Semi-anchura del hueco central = `extent` del anillo de dentro.
    uint32_t samples = 0;     ///< Muestras por lado = `2·half + 2` (la fila 0 sobra, ver arriba).
};

/// Coordenada tangente del nodo `i` de un anillo. El índice 0 es el sobrante (queda una celda por
/// fuera de la cobertura útil) y por eso va marcado sin colisión.
inline double terrainRingNode(uint32_t i, const TerrainRingSpec& r) {
    return ((double)i - (double)(r.half + 1)) * r.cell;
}

/// ¿Cae el nodo `(x,z)` DENTRO del hueco del anillo? El hueco es justo lo que cubre el anillo de
/// dentro, y la condición es ESTRICTA a propósito: un nodo en `|x| == hole` es el borde COMPARTIDO y
/// tiene que seguir teniendo superficie en los dos niveles, o la costura se abre y se cae por ella.
inline bool terrainRingHole(const TerrainRingSpec& r, double x, double z) {
    return r.hole > 0.0 && std::abs(x) < r.hole - 1e-9 && std::abs(z) < r.hole - 1e-9;
}

/**
 * @brief La pila de anillos que cubre `±halfExtent` metros.
 *
 * Cada anillo cubre el DOBLE que el de dentro, así que llegar a 200 km cuesta 11 niveles. La celda
 * sale de dividir el alcance entre `TERRAIN_RING_BASE_HALF`… salvo DENTRO DE LA CAJA DEL CLIPMAP.
 *
 * ⚠️ THE CAP INSIDE THE BOX IS NOT OPTIONAL: without it the cell doubles freely (32 m at 2 km vs the
 * mesh's 16 m `TERRAIN_COLLIDE_CELL_CAP`) and seams inside the box get worse than the mesh's own
 * sagitta. With the cap the ring needs twice the nodes per side (258 instead of 130). See docs/history/2026-08-12-ground-collision-changes.md
 *
 * La integridad de la costura exige que `extent` del anillo de dentro sea múltiplo EXACTO de la celda
 * del de fuera (si no, el borde del hueco no cae en un nodo y queda media celda de nada). Se cumple
 * por construcción: `half` es par y el alcance dobla.
 */
inline std::vector<TerrainRingSpec> terrainRingLayout(
        double halfExtent,
        double boxRadius = TERRAIN_CLIP_COVER_MIN_M,
        double cellCap   = TERRAIN_COLLIDE_CELL_CAP) {
    std::vector<TerrainRingSpec> out;
    double inner = 0.0;                                   // alcance del anillo de dentro
    for (int k = 0; k < 32; ++k) {
        // ⚠️ THE STACK STARTS AT ±32 m WITH 0.5 m CELLS: a finer grid is the ONLY way to close see-vs-walk
        // disparity (a finer octave cut on 4 m cells is sub-Nyquist), and it is only needed where you walk —
        // the stack doubles outward and reaches 4 m within three rings.
        const double extent = (k == 0)
            ? (double)TERRAIN_RING_BASE_HALF * TERRAIN_RING_FINE_CELL   // ±32 m, celda 0,5 m
            : 2.0 * inner;
        double cell = extent / (double)TERRAIN_RING_BASE_HALF;
        // El tope se aplica si el anillo EMPIEZA dentro de la caja: es donde el render dibuja fino.
        if (inner < boxRadius) cell = std::min(cell, cellCap);
        cell = std::max(cell, TERRAIN_RING_FINE_CELL);
        TerrainRingSpec r;
        r.cell    = cell;
        r.half    = (int)std::llround(extent / cell);
        r.extent  = extent;
        r.hole    = inner;
        r.samples = (uint32_t)(2 * r.half + 2);
        out.push_back(r);
        inner = extent;
        if (inner >= halfExtent) break;
    }
    return out;
}

/// Marca de "aquí no hay superficie" en las muestras de un anillo. Es NaN a propósito: cualquier
/// aritmética que la toque por error se propaga y salta a la vista, en vez de colarse como una altura
/// plausible. El motor de física la traduce al valor que Jolt entiende.
inline bool terrainRingNoSample(float h) { return !(h == h); }

/**
 * @brief Coordenadas de la rejilla NO-uniforme de colisión, ordenadas: [-rm … -r1, 0, r1 … rm].
 *
 * Paso `innerStep` en el centro (lo que se pisa) creciendo `×growth` por anillo hasta cubrir
 * `halfExtent`. Estrictamente creciente y simétrica.
 *
 * `boxRadius` es el semi-lado del clipmap: mientras el anillo cae dentro de él, el paso se TOPA a
 * `maxStepInBox`. Ahí el render dibuja geometría fina y una celda de colisión de cientos de metros
 * separaba el suelo que se pisa del que se ve por hasta 10 m (ver `TERRAIN_RING_MAX_STEP_IN_BOX`).
 *
 * ⚠️ La monotonía NO es cosmética: los índices de triángulo asumen filas y columnas en orden de
 * coordenada, así que una rejilla que no creciera invertiría la orientación de las celdas y la
 * colisión quedaría del revés en media malla. `terrain_ring_grid` lo comprueba.
 */
inline std::vector<double> terrainRingGrid(double halfExtent,
                                           double boxRadius   = TERRAIN_CLIP_COVER_MIN_M,
                                           double maxStepInBox = TERRAIN_RING_MAX_STEP_IN_BOX,
                                           double innerStep   = TERRAIN_RING_INNER_STEP,
                                           double growth      = TERRAIN_RING_GROWTH,
                                           double uniformR    = TERRAIN_COLLIDE_UNIFORM_M) {
    std::vector<double> xs;
    std::vector<double> pos;
    pos.reserve(256);
    double s = innerStep, r = 0.0;
    while (true) {
        // TRES regímenes, en orden:
        //
        //  1. BLOQUE UNIFORME (r < uniformR): paso EXACTAMENTE `innerStep`, que es el quad del render.
        //     Los nodos caen en múltiplos exactos de esa medida, o sea EN la retícula del clipmap, así
        //     que las dos superficies no se aproximan: son la misma. Es lo que lleva la disparidad a 0
        //     en todo el radio que el jugador puede alcanzar entre reconstrucciones de la malla.
        //     `s` NO crece aquí: si creciera, al salir el paso daría un salto y el bloque no sería
        //     uniforme de verdad.
        //  2. Dentro de la caja del clipmap: crece ×growth pero topado a `maxStepInBox`, porque ahí el
        //     render sigue dibujando fino.
        //  3. Fuera de la caja: crece libre. El render también es grueso y la colisión solo tiene que
        //     llegar (objetos lanzados, vehículos).
        double step;
        if (r + 1e-9 < uniformR) {
            step = innerStep;                       // el paso NO crece dentro del bloque
        } else if (r <= boxRadius) {
            // ⚠️ INSIDE THE BOX THE CELL IS THE RENDER'S, `quad·2^k` (see `terrainCollideCellAt`): a subset of the
            // render lattice, so they share vertices.
            // ⚠️ `s` is REASSIGNED, not accumulated (accumulating over ~250 inner rings explodes the first outer
            // step). See docs/history/2026-08-12-ground-collision-changes.md
            step = terrainCollideCellAt(r);
            // ⚠️ ALINEACIÓN DE FASE, no solo de tamaño. Que la celda sea `quad·2^k` NO basta: el nodo
            // tiene que caer además en un MÚLTIPLO de esa celda, o la retícula gruesa queda desfasada
            // media celda respecto a la fina y no comparte ni un vértice.
            //
            // Example: the uniform block ends at 256 and 8 m steps reach 504, not a multiple of 16 — doubling there
            // would put every following node at ≡8 (mod 16), off the render lattice.
            //
            // Se resuelve retrasando el salto: mientras `r` no sea múltiplo del paso nuevo, se sigue
            // con el anterior (la mitad). Termina siempre, porque `r` es múltiplo del quad por
            // construcción y el bucle divide por dos hasta llegar a él.
            while (std::fmod(r, step) > 1e-9) step *= 0.5;
            s = step;
        } else {
            step = s;
            s *= growth;
        }
        r += step;
        if (r >= halfExtent) break;
        pos.push_back(r);
    }
    xs.reserve(pos.size() * 2 + 1);
    for (size_t i = pos.size(); i-- > 0;) xs.push_back(-pos[i]);
    xs.push_back(0.0);
    for (double a : pos) xs.push_back(a);
    return xs;
}

// =================================================================================================
// Marco tangente del clipmap / de la malla de colisión
// =================================================================================================

/**
 * @brief Triedro tangente en el sub-punto de la cámara: `up` radial, `tu`/`tv` sobre la superficie.
 *
 * Gemelo del bloque de `Planet.cpp` que llena ClipParams y de la reconstrucción que hacen
 * `terrain.tese` (recorte) y `biome.frag` (test `inClip`). Lo usa también la malla de colisión: que
 * las dos rejillas nazcan del MISMO marco es lo que evita que el suelo que se pisa y el que se
 * dibuja estén rotados uno respecto del otro.
 *
 * `(tu, tv, up)` es dextrógiro por construcción (`cross(tu,tv) == up`), lo que fija la orientación
 * de las celdas y, con ella, el winding de la malla de colisión.
 */
inline void terrainClipFrame(const glm::dvec3& cameraPos, const glm::dvec3& planetCenter,
                             glm::dvec3& up, glm::dvec3& tu, glm::dvec3& tv,
                             double snapRadius = 0.0) {
    up = glm::normalize(cameraPos - planetCenter);

    // ── ANCLAJE A RETÍCULA DEL MUNDO ────────────────────────────────────────────────────────────
    //
    // Sin esto, `up` se recalcula cada frame desde la posición EXACTA de la cámara, y como los
    // vértices del clipmap son offsets fijos respecto a él, **toda la retícula de muestreo se
    // desliza contigo**. La superficie dibujada es la interpolación lineal entre esos puntos, así
    // que al andar el terreno se re-muestrea en sitios distintos cada frame y "nada" bajo los pies
    // hasta la cuerda del quad. Y la colisión, que muestrea la función exacta, no se mueve: la
    // paridad no puede bajar de ahí, porque persigue una superficie que cambia cada frame.
    //
    // Con el anclaje, `up` salta en escalones discretos del tamaño del quad: entre salto y salto los
    // vértices están QUIETOS en coordenadas del mundo, la superficie dibujada es estable, y la
    // colisión puede construirse sobre la MISMA retícula (que es lo que lleva la disparidad a 0).
    //
    // Se cuantiza en (lat, lon) porque es donde la retícula del clipmap es regular. El paso
    // longitudinal se encoge con el coseno de la latitud, así que el anclaje NO es uniforme en
    // metros — da igual: lo que hace falta es que no se MUEVA entre saltos, no que sea equiespaciado.
    if (snapRadius > 0.0) {
        // ⚠️ THE STEP MUST BE UNIFORM IN METRES: ring nodes are FIXED offsets from the anchor, so when it jumps
        // it must move an exact multiple of the ring cell — only then does every new sample land where one
        // already was and the surface Jolt collides with stay IDENTICAL. A step in radians makes the
        // longitudinal jump `QUAD_M · cos(lat)` (a sub-cell offset: the ground changes shape while walking).
        // See docs/history/2026-08-12-ground-collision-changes.md
        //
        // El paso de LATITUD ya era uniforme (`QUAD_M/R` radianes = QUAD_M metros). El de LONGITUD
        // necesita dividirse ademas por `cos(lat)`. Se usa la latitud YA CUANTIZADA para que la
        // reticula de longitud no dependa de la posicion exacta dentro de la banda.
        const double stepLat = TERRAIN_CLIP_QUAD_M / snapRadius;   // radianes = QUAD_M metros
        if (stepLat > 0.0) {
            const double lat = std::asin(glm::clamp(up.y, -1.0, 1.0));
            const double lon = std::atan2(up.z, up.x);
            const double latS = std::round(lat / stepLat) * stepLat;
            const double cl   = std::cos(latS);
            // Cerca del polo el paralelo se encoge a cero y el paso tenderia a infinito: ahi se deja
            // el de latitud, que es lo unico con sentido (y el terreno polar no es caso de uso hoy).
            const double stepLon = (cl > 1e-3) ? (stepLat / cl) : stepLat;
            const double lonS = std::round(lon / stepLon) * stepLon;
            up = glm::dvec3(cl * std::cos(lonS), std::sin(latS), cl * std::sin(lonS));
        }
    }
    tu = glm::cross(glm::dvec3(0, 1, 0), up);
    // Caso polar: con la cámara sobre el eje, el producto vectorial es CERO y normalizarlo daría
    // NaN (no un vector corto). Hay que elegir el eje auxiliar ANTES de normalizar.
    if (glm::length(tu) < 1e-6) tu = glm::cross(glm::dvec3(1, 0, 0), up);
    tu = glm::normalize(tu);
    tv = glm::cross(up, tu);
}

} // namespace Haruka::World::Terrain
