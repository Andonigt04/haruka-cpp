// lib/drawn_water.glsl — ¿dibuja ya agua aquí el fluido que manda en la zona? Gemelo de `World/Water/DrawnWater.h` (`at`).
layout(std430, binding = 24) readonly buffer DrawnWater { uint uDrawn[]; };   // [niveles | 8 por nivel, del más fino al más grueso | bits]

bool harukaWaterDrawnAt(vec2 xz) {
    const uint levels = uDrawn[0];
    for (uint l = 0u; l < levels; ++l) {
        const uint o = 4u + l * 8u;
        const vec2 g = (xz - vec2(uintBitsToFloat(uDrawn[o]), uintBitsToFloat(uDrawn[o + 1u]))) / uintBitsToFloat(uDrawn[o + 2u]);
        const float inset = uintBitsToFloat(uDrawn[o + 3u]);
        const uvec2 n = uvec2(uDrawn[o + 4u], uDrawn[o + 5u]);
        if (any(lessThan(g, vec2(inset))) || any(greaterThan(g, vec2(n - 1u) - inset))) continue;
        const uvec2 q = min(uvec2(g), n - 2u);
        const uint b = q.y * (n.x - 1u) + q.x;
        return ((uDrawn[uDrawn[o + 6u] + b / 32u] >> (b % 32u)) & 1u) != 0u;
    }
    return false;
}
