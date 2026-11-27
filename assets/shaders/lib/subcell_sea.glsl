// lib/subcell_sea.glsl — LA PARTE SUB-CELDA DEL MAR en la GPU: la misma cuenta que `Physics::Fluid::SubcellSea` (CPU).
// Las olas que el nivel de líquido que se dibuja NO resuelve (λ < 20·dx), del estado del mar determinista, sumadas a su normal.
// Quien lo incluye declara el buffer y llama con su cuenta, su reloj y el desplazamiento de su marco al del mar:
//     layout(std430, binding = N) readonly buffer SubcellWaves { vec4 uSubW[]; };   // 2 vec4 por ola: (kx, kz, ω, a), (fase, λ, -, -)
// `footprint` = lo que mide un píxel ahí (m): una ola de menos de ~2 píxeles se apaga (sería ruido de muestreo, no mar). Eso es el
// DIBUJO (antialias); lo que la física simula no depende de los píxeles.
#ifndef HARUKA_SUBCELL_SEA_GLSL
#define HARUKA_SUBCELL_SEA_GLSL

/// La pendiente (∂η/∂x, ∂η/∂z) de las olas sub-celda en (x, z) del marco del mar, en el instante `t`.
vec2 harukaSubcellSlope(vec2 xz, float t, int count, float footprint) {
    vec2 s = vec2(0.0);
    for (int i = 0; i < count; ++i) {
        const vec4 a = uSubW[2 * i], b = uSubW[2 * i + 1];
        const float fade = smoothstep(2.0 * footprint, 4.0 * footprint, b.y);
        if (fade <= 0.0) continue;
        const float sn = -a.w * sin(a.x * xz.x + a.y * xz.y - a.z * t + b.x) * fade;
        s += vec2(a.x, a.y) * sn;
    }
    return s;
}
/// La cota de las mismas olas (para quien quiera desplazar vértices lo bastante finos).
/// Las de longitud de onda < `lambdaMax` solamente (la lista de un padre dibujada por su hijo: solo las que el hijo no lleva).
float harukaSubcellHeightBelow(vec2 xz, float t, int count, float footprint, float lambdaMax) {
    float h = 0.0;
    for (int i = 0; i < count; ++i) {
        const vec4 a = uSubW[2 * i], b = uSubW[2 * i + 1];
        if (b.y >= lambdaMax) continue;
        const float fade = smoothstep(2.0 * footprint, 4.0 * footprint, b.y);
        h += a.w * cos(a.x * xz.x + a.y * xz.y - a.z * t + b.x) * fade;
    }
    return h;
}

float harukaSubcellHeight(vec2 xz, float t, int count, float footprint) {
    float h = 0.0;
    for (int i = 0; i < count; ++i) {
        const vec4 a = uSubW[2 * i], b = uSubW[2 * i + 1];
        const float fade = smoothstep(2.0 * footprint, 4.0 * footprint, b.y);
        h += a.w * cos(a.x * xz.x + a.y * xz.y - a.z * t + b.x) * fade;
    }
    return h;
}

#endif
