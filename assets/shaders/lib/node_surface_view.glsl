#ifndef HARUKA_NODE_SURFACE_VIEW_GLSL
#define HARUKA_NODE_SURFACE_VIEW_GLSL
/**
 * @file node_surface_view.glsl
 * @brief UNA SUPERFICIE POR NODO, leída de un atlas: la cota de algo que cubre el suelo (el agua de
 *        las columnas, hoy) sobre la MISMA retícula de nodos del terreno.
 *
 * Cada vista son `HARUKA_VIEW_N`² cotas: los centros de las 32×32 celdas del nodo más un anillo de una
 * celda alrededor, para interpolar sin costura con el vecino. Lo seco viene como un centinela muy
 * negativo y NO se mezcla: la bilineal pesa solo las muestras con valor, así una orilla no arrastra la
 * superficie hacia −∞. Quien lee decide qué es "hay": aquí solo se interpola.
 *
 * Lado CPU: `World::Water::PlanetWater::view` (la rellena) y `TerrainNodeRenderer` (el atlas).
 */

layout(std430, binding = 21) readonly buffer NodeSurfaceViews { float uNodeView[]; };

const int   HARUKA_VIEW_CELLS = 32;
const int   HARUKA_VIEW_N     = HARUKA_VIEW_CELLS + 2;
const float HARUKA_VIEW_NONE  = -1.0e30;
// Detrás de las cotas de todos los huecos, por muestra un uint32 con dos medios floats: celda de columnas | aireación.
// ⚠️ = `TerrainNodeRenderer::kColSlots` y `PlanetWater::kViewCellWords`.
const int   HARUKA_VIEW_SLOTS = 4096;
const int   HARUKA_VIEW_CELL_WORDS = HARUKA_VIEW_N * HARUKA_VIEW_N;

/// Cota de la vista `slot` en `f` ∈ [0,1]² (fracción del nodo en x, y), o `HARUKA_VIEW_NONE`.
float harukaNodeViewAt(int slot, vec2 f) {
    // El centro de la celda i está en f = (i + 0,5)/32, que es el índice i + 1 (el anillo va delante).
    const vec2  p  = clamp(f, 0.0, 1.0) * float(HARUKA_VIEW_CELLS) + 0.5;
    const ivec2 i0 = clamp(ivec2(floor(p)), ivec2(0), ivec2(HARUKA_VIEW_N - 2));
    const vec2  w  = clamp(p - vec2(i0), 0.0, 1.0);
    const int   b  = slot * HARUKA_VIEW_N * HARUKA_VIEW_N + i0.y * HARUKA_VIEW_N + i0.x;
    const float s[4] = float[4](uNodeView[b], uNodeView[b + 1],
                                uNodeView[b + HARUKA_VIEW_N], uNodeView[b + HARUKA_VIEW_N + 1]);
    const float k[4] = float[4]((1.0 - w.x) * (1.0 - w.y), w.x * (1.0 - w.y),
                                (1.0 - w.x) * w.y,         w.x * w.y);
    float sum = 0.0, wsum = 0.0;
    for (int q = 0; q < 4; ++q) {
        if (s[q] > HARUKA_VIEW_NONE * 0.5) { sum += s[q] * k[q]; wsum += k[q]; }
    }
    return (wsum > 1e-6) ? sum / wsum : HARUKA_VIEW_NONE;
}

vec2 harukaNodeViewExtraSample(int slot, int idx) {   // (celda m, aireación)
    return unpackHalf2x16(floatBitsToUint(uNodeView[HARUKA_VIEW_SLOTS * HARUKA_VIEW_N * HARUKA_VIEW_N + slot * HARUKA_VIEW_CELL_WORDS + idx]));
}
float harukaNodeViewCellSample(int slot, int idx) { return harukaNodeViewExtraSample(slot, idx).x; }

/// La AIREACIÓN (espuma, 0..1) de la vista `slot` en `f`, bilineal: la que gana el agua de las columnas donde rompe.
float harukaNodeViewAerationAt(int slot, vec2 f) {
    const vec2  p  = clamp(f, 0.0, 1.0) * float(HARUKA_VIEW_CELLS) + 0.5;
    const ivec2 i0 = clamp(ivec2(floor(p)), ivec2(0), ivec2(HARUKA_VIEW_N - 2));
    const vec2  w  = clamp(p - vec2(i0), 0.0, 1.0);
    const int   b  = i0.y * HARUKA_VIEW_N + i0.x;
    return mix(mix(harukaNodeViewExtraSample(slot, b).y, harukaNodeViewExtraSample(slot, b + 1).y, w.x),
               mix(harukaNodeViewExtraSample(slot, b + HARUKA_VIEW_N).y, harukaNodeViewExtraSample(slot, b + HARUKA_VIEW_N + 1).y, w.x), w.y);
}

/// La celda de columnas (m) de la vista `slot` en `f` ∈ [0,1]², bilineal entre las muestras que la tienen; 0 sin
/// columnas. Función del punto (las vistas de dos nodos vecinos dan lo mismo en su borde): el reparto con el mar
/// abierto (`harukaOpenSeaColOwn`) no abre grietas entre nodos.
float harukaNodeViewCellAt(int slot, vec2 f) {
    const vec2  p  = clamp(f, 0.0, 1.0) * float(HARUKA_VIEW_CELLS) + 0.5;
    const ivec2 i0 = clamp(ivec2(floor(p)), ivec2(0), ivec2(HARUKA_VIEW_N - 2));
    const vec2  w  = clamp(p - vec2(i0), 0.0, 1.0);
    const int   b  = i0.y * HARUKA_VIEW_N + i0.x;
    const float s[4] = float[4](harukaNodeViewCellSample(slot, b), harukaNodeViewCellSample(slot, b + 1),
                                harukaNodeViewCellSample(slot, b + HARUKA_VIEW_N), harukaNodeViewCellSample(slot, b + HARUKA_VIEW_N + 1));
    const float k[4] = float[4]((1.0 - w.x) * (1.0 - w.y), w.x * (1.0 - w.y),
                                (1.0 - w.x) * w.y,         w.x * w.y);
    float sum = 0.0, wsum = 0.0;
    for (int q = 0; q < 4; ++q) {
        if (s[q] > 0.0) { sum += s[q] * k[q]; wsum += k[q]; }
    }
    return (wsum > 1e-6) ? sum / wsum : 0.0;
}

#endif // HARUKA_NODE_SURFACE_VIEW_GLSL
