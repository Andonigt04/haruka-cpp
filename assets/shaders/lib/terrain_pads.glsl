/**
 * @file terrain_pads.glsl
 * @brief Gemelo GPU de `World/Terrain/TerrainPads.h`: el suelo allanado bajo lo construido.
 *
 * ⚠️ MISMAS OPERACIONES Y MISMO ORDEN que `TerrainPads::apply` / `padApply`, en double y sobre el
 * MISMO buffer de floats (`TerrainPads::packed()`). Si el render allana y la física no —o distinto—
 * los edificios flotan o se entierran donde se pisa. `precise` impide que el compilador contraiga
 * `a*b+c` en FMA (la CPU no lo hace).
 *
 * Quien lo incluye declara antes el buffer (con al menos las 4 palabras de cabecera: sin plataformas,
 * `TerrainPads::packed()` de un conjunto vacío, 0 grupos):
 *     layout(std430, binding = N) readonly buffer TerrainPadsBuf { float uPads[]; };
 */
#ifndef HARUKA_TERRAIN_PADS_GLSL
#define HARUKA_TERRAIN_PADS_GLSL

uint harukaPadU(uint w) { return floatBitsToUint(uPads[w]); }
dvec3 harukaPadD(uint w) {
    return dvec3(double(uPads[w]) + double(uPads[w + 3u]), double(uPads[w + 1u]) + double(uPads[w + 4u]),
                 double(uPads[w + 2u]) + double(uPads[w + 5u]));
}

double harukaPadApply(uint P, dvec3 dir, double radiusM, double h) {
    precise dvec3 q = dir - harukaPadD(P);
    precise double lx = radiusM * (q.x * double(uPads[P + 6u]) + q.y * double(uPads[P + 7u]) + q.z * double(uPads[P + 8u]));
    precise double ly = radiusM * (q.x * double(uPads[P + 9u]) + q.y * double(uPads[P + 10u]) + q.z * double(uPads[P + 11u]));
    const double m2 = double(uPads[P + 13u]);
    const uint n = harukaPadU(P + 14u);
    bool inside = true;
    precise double d2 = 1e30LF;
    for (uint i = 0u; i < n; ++i) {
        const uint E = P + 18u + 5u * i;
        precise double px = lx - double(uPads[E]);
        precise double py = ly - double(uPads[E + 1u]);
        const double dx = double(uPads[E + 2u]), dy = double(uPads[E + 3u]);
        precise double cr = dx * py - dy * px;
        if (cr < 0.0LF) inside = false;
        precise double t = (px * dx + py * dy) * double(uPads[E + 4u]);
        t = t < 0.0LF ? 0.0LF : (t > 1.0LF ? 1.0LF : t);
        precise double ex = px - t * dx;
        precise double ey = py - t * dy;
        precise double e2 = ex * ex + ey * ey;
        d2 = min(d2, e2);
    }
    if (inside) d2 = 0.0LF;
    if (d2 >= m2) return h;
    precise double s = 1.0LF - d2 / m2;
    precise double top = double(uPads[P + 12u]) + lx * double(uPads[P + 16u]) + ly * double(uPads[P + 17u]);   // llano o rampa
    precise double r = h + (top - h) * (s * s);
    return r;
}

/// La altura `h` (m) en `dir` tras las plataformas. `radiusM` = radio base del planeta.
// La celda de `dir` en la rejilla con cabecera en `G` (un grupo o una ZONA: misma forma). false = fuera.
// ⚠️ Gemelo de `TerrainPads::cellOf`.
bool harukaPadCell(uint G, dvec3 dir, double radiusM, out uint list, out uint cnt) {
    list = 0u; cnt = 0u;
    precise dvec3 q = dir - harukaPadD(G);
    precise double lx = radiusM * (q.x * double(uPads[G + 6u]) + q.y * double(uPads[G + 7u]) + q.z * double(uPads[G + 8u]));
    precise double ly = radiusM * (q.x * double(uPads[G + 9u]) + q.y * double(uPads[G + 10u]) + q.z * double(uPads[G + 11u]));
    const double cell = double(uPads[G + 14u]);
    precise double fx = (lx - double(uPads[G + 12u])) / cell;
    precise double fy = (ly - double(uPads[G + 13u])) / cell;
    const uint nx = harukaPadU(G + 15u), ny = harukaPadU(G + 16u);
    if (fx < 0.0LF || fy < 0.0LF || fx >= double(nx) || fy >= double(ny)) return false;
    const uint ci = uint(fy) * nx + uint(fx);
    const uint C = harukaPadU(G + 17u) + 2u * ci;
    list = harukaPadU(C); cnt = harukaPadU(C + 1u);
    return true;
}

// Las plataformas del grupo `g` sobre `hd`. ⚠️ Gemelo de `TerrainPads::groupApply`.
double harukaPadGroup(uint g, dvec3 dir, double radiusM, double hd) {
    uint list, cnt;
    if (!harukaPadCell(4u + 20u * g, dir, radiusM, list, cnt)) return hd;
    for (uint k = 0u; k < cnt; ++k) hd = harukaPadApply(harukaPadU(list + k), dir, radiusM, hd);
    return hd;
}

// ⚠️ POR ZONAS, NO POR GRUPOS (18-12): recorrer los 143 grupos de la capital y sus vías (proyección + división
// fp64 cada uno) por texel costaba 25-83 ms de GPU por frame en `v5.gen`. La celda de la zona lista los grupos
// que alcanzan el punto, en el mismo orden: la misma altura, bit a bit. Gemelo de `TerrainPads::apply`.
float harukaTerrainPads(dvec3 dir, double radiusM, float h) {
    const uint nz = harukaPadU(1u), zoneWord = harukaPadU(2u);
    double hd = double(h);
    for (uint z = 0u; z < nz; ++z) {
        uint list, cnt;
        if (!harukaPadCell(zoneWord + 20u * z, dir, radiusM, list, cnt)) continue;
        for (uint k = 0u; k < cnt; ++k) hd = harukaPadGroup(harukaPadU(list + k), dir, radiusM, hd);
    }
    return float(hd);
}
// EL MATERIAL DE ENCIMA en `dir` (id de la tabla de materiales; 0 = el terreno): el de la última plataforma, en el orden
// de `harukaTerrainPads`, que lo tiene y cuyo polígono contiene el punto (sin margen). ⚠️ Gemelo de `TerrainPads::surfaceAt`.
uint harukaPadSurface(uint P, dvec3 dir, double radiusM, uint cur) {
    const uint s = harukaPadU(P + 15u);
    if (s == 0u) return cur;
    precise dvec3 q = dir - harukaPadD(P);
    precise double lx = radiusM * (q.x * double(uPads[P + 6u]) + q.y * double(uPads[P + 7u]) + q.z * double(uPads[P + 8u]));
    precise double ly = radiusM * (q.x * double(uPads[P + 9u]) + q.y * double(uPads[P + 10u]) + q.z * double(uPads[P + 11u]));
    const uint n = harukaPadU(P + 14u);
    for (uint i = 0u; i < n; ++i) {
        const uint E = P + 18u + 5u * i;
        precise double px = lx - double(uPads[E]);
        precise double py = ly - double(uPads[E + 1u]);
        precise double cr = double(uPads[E + 2u]) * py - double(uPads[E + 3u]) * px;
        if (cr < 0.0LF) return cur;
    }
    return n >= 3u ? s : cur;
}
uint harukaTerrainSurface(dvec3 dir, double radiusM) {
    if (uPads.length() < 4) return 0u;
    const uint nz = harukaPadU(1u), zoneWord = harukaPadU(2u);
    uint s = 0u;
    for (uint z = 0u; z < nz; ++z) {
        uint list, cnt;
        if (!harukaPadCell(zoneWord + 20u * z, dir, radiusM, list, cnt)) continue;
        for (uint k = 0u; k < cnt; ++k) {
            uint gl, gc;
            if (!harukaPadCell(4u + 20u * harukaPadU(list + k), dir, radiusM, gl, gc)) continue;
            for (uint j = 0u; j < gc; ++j) s = harukaPadSurface(harukaPadU(gl + j), dir, radiusM, s);
        }
    }
    return s;
}
#endif // HARUKA_TERRAIN_PADS_GLSL
