// lib/level_surface.glsl — LA SUPERFICIE DE UN NIVEL DE LÍQUIDO (27-11, compartida por `iso_mesh.vert` y `heightfield_mesh.vert`): el bloque
// de dibujo, la cota por columna con su máscara (solo columnas con agua), su gradiente, el borde que se funde con lo de fuera y el cierre del
// vértice (olas sub-celda, curvatura, al ojo). Genérico: una rejilla de alturas con máscara, el marco local lo da quien dibuja.
layout(std140, binding = 0) uniform IsoMeshDraw {
    mat4 uViewProj;     // vista·proyección CAMARA-RELATIVA (sin traslación)
    vec4 uOriginEye;    // xyz = origen del marco local relativo al ojo (m)
    vec4 uAxisX;        // xyz = eje x local en el mundo
    vec4 uAxisY;        // xyz = eje y local (arriba)
    vec4 uAxisZ;        // xyz = eje z local
    vec4 uMisc;         // libre para el material (water_surface: x = profundidad para el color)
    vec4 uEdge;         // BORDE SUAVE (genérico): x = ancho (m, 0 = sin), y = la cota local a la que se funde
    vec4 uEdgeRect;     // el rectángulo local en x/z del que se mide el borde: (x0, x1, z0, z1)
    vec4 uEdgeField;    // w > 0: el borde se funde con la REJILLA `uEdgeH` (origen local x0, z0 = xy · paso z), no con uEdge.y
    vec4 uEdgeDims;     // nodos de esa rejilla (nx, nz) · z = desde qué índice del buffer empieza (0 = el principio) · w = cota sumada (m)
    vec4 uSubcell;      // la parte sub-celda del mar (la usa el material): olas, reloj, desplazamiento al marco del mar
    vec4 uHole[4];      // rectángulos locales donde manda un nivel más fino (el material los descarta)
    // LA COTA POR COLUMNA (21-11, los niveles integrados del líquido; genérico: una rejilla de alturas con máscara): x, y = columnas (nx, nz) ·
    // z = lado de columna (m) · w > 0: activa. `uLevelH` = [… | cota del dibujo en la parte `uLevelHeightPart` | máscara en `uLevelMaskPart`]: donde la máscara es
    // 1 la superficie ES esa cota (exacta; la malla del campo la aproxima entre nodos) y su normal la de esa cota.
    vec4 uLevel;
};
layout(std430, binding = 7) readonly buffer IsoLevelHeights { float uLevelH[]; };
// LA PARTE SUB-CELDA DEL MAR (`uSubcell`): las olas que el líquido no resuelve, del estado del mar (la misma cuenta que el material).
layout(std430, binding = 6) readonly buffer SubcellWaves { vec4 uSubW[]; };
#include "lib/subcell_sea.glsl"
const int uLevelHeightPart = 24; // la parte de la cota para el dibujo (`ApicFluid::kPartDrawEta`)
const int uLevelMaskPart = 25;   // la de la máscara (`ApicFluid::kPartDrawMask`: 1 = mojada)
const int uLevelFormPart = 12;   // 1 = columna integrada (`ApicFluid::kPartForm`)
const int uLevelDepthPart = 26;  // la profundidad bajo la cota del dibujo (`ApicFluid::kPartDepth`): el color del agua

/// El gradiente de la cota en el centro de la columna `c` (diferencias centradas; de un lado en el borde de la rejilla).
/// Solo vecinas MOJADAS (27-11): la cota del dibujo de una seca sin agua al lado es `lecho − 2·celda` ("no pone nada", `P_FORM`), y con
/// ella la pendiente en la costa salía de cientos de metros (líneas oscuras). Una seca cuenta como la propia columna (pendiente de un lado).
vec2 colGrad(ivec2 c, ivec2 n, int Hh, int M) {
    const int xl = max(c.x - 1, 0), xr = min(c.x + 1, n.x - 1), zl = max(c.y - 1, 0), zr = min(c.y + 1, n.y - 1);
    const int ic = c.y * n.x + c.x;
    const float hc = uLevelH[Hh + ic];
    float hxr = uLevelH[Hh + c.y * n.x + xr], hxl = uLevelH[Hh + c.y * n.x + xl], hzr = uLevelH[Hh + zr * n.x + c.x], hzl = uLevelH[Hh + zl * n.x + c.x];
    float dxr = float(xr - c.x), dxl = float(c.x - xl), dzr = float(zr - c.y), dzl = float(c.y - zl);
    if (uLevelH[M + c.y * n.x + xr] < 0.05) { hxr = hc; dxr = 0.0; }
    if (uLevelH[M + c.y * n.x + xl] < 0.05) { hxl = hc; dxl = 0.0; }
    if (uLevelH[M + zr * n.x + c.x] < 0.05) { hzr = hc; dzr = 0.0; }
    if (uLevelH[M + zl * n.x + c.x] < 0.05) { hzl = hc; dzl = 0.0; }
    return vec2((hxr - hxl) / (max(dxr + dxl, 1.0) * uLevel.z), (hzr - hzl) / (max(dzr + dzl, 1.0) * uLevel.z));
}

/// BILINEAL SOLO ENTRE COLUMNAS MOJADAS (27-11): pesos × máscara, normalizados. Con la bilineal de siempre, junto a una columna seca (la
/// costa de un nivel grueso, el borde de un hijo junto a tierra) la cota tiraba hacia `lecho − 2·celda` — la superficie se hundía bajo el
/// terreno (en una llanura de marea con celdas de 245 m no se veía agua) y el borde de cada nivel quedaba con un escalón. `w` = suma de pesos
/// mojados (0 = las cuatro secas: el valor no vale).
float wetBilinear(float h00, float h10, float h01, float h11, float m00, float m10, float m01, float m11, vec2 f, out float w) {
    // (máscara > 0,05: mojada o seca con agua dibujada que viene de una mojada, `P_FORM`)
    const float w00 = (1.0 - f.x) * (1.0 - f.y) * step(0.05, m00), w10 = f.x * (1.0 - f.y) * step(0.05, m10);
    const float w01 = (1.0 - f.x) * f.y * step(0.05, m01), w11 = f.x * f.y * step(0.05, m11);
    w = w00 + w10 + w01 + w11;
    return w > 1e-6 ? (w00 * h00 + w10 * h10 + w01 * h01 + w11 * h11) / w : 0.0;
}

/// La cota por columna y su máscara en (x, z) local, bilineal entre centros de columna; y su gradiente.
float levelAt(vec2 xz, out float mask, out vec2 grad) {
    const ivec2 n = ivec2(uLevel.xy);
    const int N = n.x * n.y;
    const vec2 g = clamp(xz / uLevel.z - 0.5, vec2(0.0), vec2(n - 1));
    const ivec2 a = min(ivec2(floor(g)), max(n - 2, ivec2(0))), b = min(a + 1, n - 1);
    const vec2 f = g - vec2(a);
    const int Hh = uLevelHeightPart * N;
    const float h00 = uLevelH[Hh + a.y * n.x + a.x], h10 = uLevelH[Hh + a.y * n.x + b.x], h01 = uLevelH[Hh + b.y * n.x + a.x], h11 = uLevelH[Hh + b.y * n.x + b.x];
    const int M = uLevelMaskPart * N;
    const float m00 = uLevelH[M + a.y * n.x + a.x], m10 = uLevelH[M + a.y * n.x + b.x], m01 = uLevelH[M + b.y * n.x + a.x], m11 = uLevelH[M + b.y * n.x + b.x];
    mask = mix(mix(step(0.05, m00), step(0.05, m10), f.x), mix(step(0.05, m01), step(0.05, m11), f.x), f.y);
    // LA NORMAL CONTINUA (27-11): el gradiente de la bilineal es constante a lo largo de cada eje dentro de una columna y SALTA en cada
    // borde de columna — la luz se rompía en baldosas del tamaño de la columna (los "picos facetados" de la rompiente con niveles
    // integrados de 1-4 m). Gradiente por diferencias centradas en los centros de columna, bilineal entre ellos (C0, como la cota).
    const vec2 g00 = colGrad(a, n, Hh, M), g10 = colGrad(ivec2(b.x, a.y), n, Hh, M), g01 = colGrad(ivec2(a.x, b.y), n, Hh, M), g11 = colGrad(b, n, Hh, M);
    grad = mix(mix(g00, g10, f.x), mix(g01, g11, f.x), f.y);
    float w;
    const float h = wetBilinear(h00, h10, h01, h11, m00, m10, m01, m11, f, w);
    if (w <= 1e-6) mask = 0.0;   // las cuatro secas: no hay cota a la que ir
    // EN UN NIVEL INTEGRADO (las cuatro integradas, `kPartForm`), la forma ES la cota y la malla del campo solo la lleva: con alguna columna
    // con agua alrededor, el vértice va ENTERO a ella (27-11: con el peso parcial, en la orilla la pared del bloque del campo quedaba
    // inclinada — una tira hundida y sin agua dibujada junto a la costa). En 3D (rollos) la malla es la forma: la mezcla de siempre.
    else {
        const int F = uLevelFormPart * N;
        const float fm = min(min(uLevelH[F + a.y * n.x + a.x], uLevelH[F + a.y * n.x + b.x]), min(uLevelH[F + b.y * n.x + a.x], uLevelH[F + b.y * n.x + b.x]));
        if (fm > 0.5) mask = 1.0;
    }
    return h;
}
layout(std430, binding = 5) readonly buffer IsoEdgeHeights { float uEdgeH[]; };

/// La altura de fuera en (x, z) local: bilineal en la rejilla del borde (o la cota fija `uEdge.y` sin ella).
float edgeTarget(vec2 xz) {
    if (uEdgeField.w <= 0.0) return uEdge.y;
    const ivec2 n = ivec2(uEdgeDims.xy);
    const vec2 g = clamp((xz - uEdgeField.xy) / uEdgeField.z, vec2(0.0), vec2(n - 1));
    const ivec2 a = min(ivec2(floor(g)), n - 2), b = a + 1;
    const vec2 f = g - vec2(a);
    const int o = int(uEdgeDims.z + 0.5), om = o + n.x * n.y;   // la cota del dibujo del padre y, detrás, su máscara (`kPartDrawMask`)
    if (uEdgeField.w < 1.5) {   // una rejilla de alturas a secas (sin máscara detrás): bilineal
        const float h0 = mix(uEdgeH[o + a.y * n.x + a.x], uEdgeH[o + a.y * n.x + b.x], f.x);
        const float h1 = mix(uEdgeH[o + b.y * n.x + a.x], uEdgeH[o + b.y * n.x + b.x], f.x);
        return mix(h0, h1, f.y) + uEdgeDims.w;
    }
    float w;
    const float h = wetBilinear(uEdgeH[o + a.y * n.x + a.x], uEdgeH[o + a.y * n.x + b.x], uEdgeH[o + b.y * n.x + a.x], uEdgeH[o + b.y * n.x + b.x],
                                uEdgeH[om + a.y * n.x + a.x], uEdgeH[om + a.y * n.x + b.x], uEdgeH[om + b.y * n.x + a.x], uEdgeH[om + b.y * n.x + b.x], f, w);
    return w > 1e-6 ? h + uEdgeDims.w : uEdge.y;   // el padre seco ahí: la cota de reposo
}

/// La profundidad del agua (`uLevelDepthPart`) en (x, z) local, bilineal entre centros de columna como la cota.
float levelDepthAt(vec2 xz) {
    const ivec2 nn = ivec2(uLevel.xy);
    const vec2 g = clamp(xz / uLevel.z - 0.5, vec2(0.0), vec2(nn - 1));
    const ivec2 a = min(ivec2(floor(g)), max(nn - 2, ivec2(0))), b = min(a + 1, nn - 1);
    const vec2 f = g - vec2(a);
    const int D = uLevelDepthPart * nn.x * nn.y;
    return mix(mix(uLevelH[D + a.y * nn.x + a.x], uLevelH[D + a.y * nn.x + b.x], f.x),
               mix(uLevelH[D + b.y * nn.x + a.x], uLevelH[D + b.y * nn.x + b.x], f.x), f.y);
}
/// EL CIERRE DE UN VÉRTICE DE SUPERFICIE (de quien lo genere: la malla del extractor o la de alturas): el borde suave, las olas sub-celda,
/// la curvatura del planeta y al ojo. Escribe `vFragPos`/`vNormal` y la posición.
void levelSurfaceFinish(vec3 p, vec3 n, out vec3 fragPos, out vec3 normalW, out vec4 clipPos) {
    // EL BORDE SUAVE: en los últimos `uEdge.x` metros del rectángulo, la superficie se funde a la cota `uEdge.y` y su normal
    // a la vertical (quien dibuja algo que acaba junto a otra cosa no deja un escalón recto: la franja de líquido 3D). Con la
    // rejilla del borde (`uEdgeField`), a la altura de lo de FUERA en cada punto: con una cota fija quedaba un escalón del tamaño
    // de la ola de fuera, y una tira por la que se veía el fondo (19-11).
    float b = 1.0;   // 1 = lo de este nivel; 0 = lo de fuera (su padre)
    if (uEdge.x > 0.0) {
        const float d = min(min(p.x - uEdgeRect.x, uEdgeRect.y - p.x), min(p.z - uEdgeRect.z, uEdgeRect.w - p.z));
        // Un hijo (`uEdge.w` > 0): igual a su padre hasta UNA celda suya del borde — donde empieza el agujero del padre
        // (`LiquidLevels::view`) —; si no, en esa costura el hijo aún llevaba parte de lo suyo y quedaba un escalón (27-11).
        b = smoothstep(uEdge.w > 0.0 ? min(uLevel.z, 0.5 * uEdge.x) : 0.0, uEdge.x, d);
        p.y = mix(edgeTarget(p.xz), p.y, b);
        n = normalize(mix(vec3(0.0, 1.0, 0.0), n, b));
    }
    // + LAS OLAS SUB-CELDA COMO DESPLAZAMIENTO (21-11), en TODOS los niveles (3D también) y después del borde suave: las que la malla de
    // este nivel puede dibujar (λ ≥ 2-4 celdas: el "footprint" del apagado = su celda); las más cortas siguen solo en la normal (el
    // material, una sola vez). La cota que se nada (`LiquidSea::publishOwner`) suma lo MISMO con la misma celda: antes los niveles 3D de
    // junto al ojo no las dibujaban y el nadador, meciéndose con ellas, quedaba bajo la malla plana (la vemos desde abajo).
    // Un HIJO (`uEdge.w` = celda del padre) tiene la lista de su padre: en su banda, las del padre con la celda del padre (lo que el padre
    // dibuja ahí: sin escalón en la costura) → dentro, solo las suyas (λ < `uEdge.z`) con su celda. (27-11)
    if (uSubcell.x > 0.5) {
        const vec2 sxz = p.xz + uSubcell.zw;
        const int cnt = int(uSubcell.x);
        const float own = harukaSubcellHeightBelow(sxz, uSubcell.y, cnt, max(uLevel.z, 1e-3), uEdge.w > 0.0 ? uEdge.z : 1e30);
        p.y += (uEdge.w > 0.0 && b < 1.0) ? mix(harukaSubcellHeight(sxz, uSubcell.y, cnt, uEdge.w), own, b) : own;
    }
    // LA CURVATURA DEL PLANETA (20-11, `World::Water::LiquidSea`): el marco es el plano tangente y las cotas son radiales; cada
    // punto baja r²/2R desde el punto de tangencia (r medido con `uSubcell.zw`, el desplazamiento al marco del mar). `uMisc.z` =
    // 1/(2R); 0 = plano (la franja de siempre).
    if (uMisc.z > 0.0) { const vec2 s = p.xz + uSubcell.zw; p.y -= dot(s, s) * uMisc.z; }
    const vec3 rel = uOriginEye.xyz + uAxisX.xyz * p.x + uAxisY.xyz * p.y + uAxisZ.xyz * p.z;
    fragPos = rel;
    normalW = uAxisX.xyz * n.x + uAxisY.xyz * n.y + uAxisZ.xyz * n.z;
    clipPos = uViewProj * vec4(rel, 1.0);
}
