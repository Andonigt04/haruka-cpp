// lib/sea_waves.glsl — LAS OLAS DEL ESTADO DEL MAR QUE UN LÍQUIDO PONE COMO FÍSICA (21-11): una lista de olas lineales (aguas hondas:
// (kx, kz, ω, a), (fase, λ)), de la que quien incluye esto usa las de λ en [uSwB.x, uSwB.y), con el calado de cada punto (dispersión de
// Fenton, asomeramiento). La usan `apic_fluid.comp` (lo que entra por el borde abierto) y `fluid_relax_to.comp` (sembrar un nivel nuevo
// con ellas; y en el retorno al padre, quitarlas: el padre no las resuelve y se contaban dos veces). La declara aquí (binding 6).
#ifndef HARUKA_SEA_WAVES_GLSL
#define HARUKA_SEA_WAVES_GLSL

// LAS OLAS QUE ENTRAN POR EL BORDE (21-11, Andoni: "olas y rollos iguales o mejores en funcionamiento"): las del estado del mar que ESTE
// nivel resuelve y su fuente no (`ApicFluid::setSeaWaves`, λ en [uSwB.x, uSwB.y)), sumadas a lo que da la fuente en la banda del borde.
// Dentro las lleva la física (asomeramiento, refracción, rotura, rollo en 3D). Teoría lineal con el calado de aquí.
layout(std140, binding = 6) uniform SeaWaves {
    vec4 uSwA;        // x = olas en la lista · y = hora del mar con tiempo simulado 0 (s, ver `SEA_WAVES_TIME`) · zw = de aquí al marco del mar (xz)
    vec4 uSwB;        // x, y = las λ que pone este nivel [x, y) · z = g
    vec4 uSw[192];    // 2 por ola: (kx, kz, ω, a) en aguas hondas, (fase, λ, -, -)
};

/// k con el calado h para la ω de una ola (ω² = g·k·tanh(k·h)): la aproximación explícita de Fenton (error < 0,1 %), sin iterar.
float seaWaveK(float omega, float h, float g) {
    const float k0 = omega * omega / g;
    if (h <= 0.0) return k0;
    const float k0h = k0 * h;
    return k0 / pow(tanh(pow(k0h, 0.75)), 2.0 / 3.0);
}
/// Lo que el asomeramiento hace a la amplitud de aguas hondas: √(cg∞/cg(h)) (con tope: más allá rompe, eso lo hace la física).
float seaWaveShoal(float omega, float k, float h, float g) {
    if (h <= 0.0) return 1.0;
    const float kh = min(k * h, 20.0);
    const float cg = 0.5 * (omega / k) * (1.0 + 2.0 * kh / sinh(2.0 * kh));
    return min(sqrt((0.5 * g / omega) / max(cg, 1e-4)), 2.0);
}
// LA HORA DE LAS OLAS (22-11): la del ESTADO de quien las usa, no la del frame. `uSwA.y` es la hora del mar cuando su tiempo simulado
// era 0; quien incluye esto define `SEA_WAVES_TIME` sumándole su tiempo simulado (`apic_fluid.comp`: `uState.x`, paso a paso en la GPU).
// Antes era la hora del FRAME para todos los pasos de ese frame: los pasos van a ráfagas y un nivel va hasta un paso de raíz por detrás
// (0,13 s → ~10° de fase con una ola de 4,5 s, la que medía `LiquidLevelsSeaWaves`), y sin límite si va lento por presupuesto.
#ifndef SEA_WAVES_TIME
#define SEA_WAVES_TIME uSwA.y
#endif
bool seaWavesOn() { return uSwA.x > 0.5 && uSwB.y > uSwB.x; }
/// La cota de las olas que entran en (x, z) de aquí, sobre una superficie media `etaB` con lecho `bed`.
float seaWaveEta(vec2 xz, float etaB, float bed) {
    const float h = max(etaB - bed, 0.0), g = uSwB.z;
    const vec2 X = xz + uSwA.zw;
    float e = 0.0;
    for (int i = 0; i < int(uSwA.x); ++i) {
        const vec4 a = uSw[2 * i], b = uSw[2 * i + 1];
        if (b.y < uSwB.x || b.y >= uSwB.y) continue;
        const float k = seaWaveK(a.z, h, g);
        e += a.w * seaWaveShoal(a.z, k, h, g) * cos(a.x * X.x + a.y * X.y - a.z * (SEA_WAVES_TIME) + b.x);
    }
    return e;
}
/// Su velocidad en un punto de aquí (perfil lineal con el calado de aquí; por encima de la superficie media, la de la superficie).
vec3 seaWaveVel(vec3 x, float etaB, float bed) {
    const float h = max(etaB - bed, 1e-2), g = uSwB.z, z = clamp(x.y, bed, etaB) - bed;
    const vec2 X = x.xz + uSwA.zw;
    vec3 v = vec3(0.0);
    for (int i = 0; i < int(uSwA.x); ++i) {
        const vec4 a = uSw[2 * i], b = uSw[2 * i + 1];
        if (b.y < uSwB.x || b.y >= uSwB.y) continue;
        const float k = seaWaveK(a.z, h, g), A = a.w * seaWaveShoal(a.z, k, h, g);
        const float ph = a.x * X.x + a.y * X.y - a.z * (SEA_WAVES_TIME) + b.x;
        // cosh(kz)/sinh(kh) y sinh(kz)/sinh(kh) sin desbordar: con exponenciales negativas.
        const float den = 1.0 - exp(-2.0 * k * h);
        const float ep = exp(k * (z - h)), em = exp(-k * (z + h));
        const float ch = (ep + em) / max(den, 1e-6), sh = (ep - em) / max(den, 1e-6);
        const vec2 dir = vec2(a.x, a.y) / max(length(vec2(a.x, a.y)), 1e-9);
        v.xz += dir * (A * a.z * ch * cos(ph));
        v.y += A * a.z * sh * sin(ph);
    }
    return v;
}

/// El caudal (∫ u dz) de las mismas olas en (x, z): Σ A·(ω/k)·cos φ en su dirección (lineal).
vec2 seaWaveFlux(vec2 xz, float etaB, float bed) {
    const float h = max(etaB - bed, 0.0), g = uSwB.z;
    const vec2 X = xz + uSwA.zw;
    vec2 q = vec2(0.0);
    for (int i = 0; i < int(uSwA.x); ++i) {
        const vec4 a = uSw[2 * i], b = uSw[2 * i + 1];
        if (b.y < uSwB.x || b.y >= uSwB.y) continue;
        const float k = seaWaveK(a.z, h, g), A = a.w * seaWaveShoal(a.z, k, h, g);
        const vec2 dir = vec2(a.x, a.y) / max(length(vec2(a.x, a.y)), 1e-9);
        q += dir * (A * (a.z / k) * cos(a.x * X.x + a.y * X.y - a.z * (SEA_WAVES_TIME) + b.x));
    }
    return q;
}

#endif
