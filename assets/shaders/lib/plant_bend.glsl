/**
 * @file plant_bend.glsl
 * @brief Gemelo de `World/Props/PlantBend.h`: una planta es una viga en voladizo; lo que pisa el suelo la dobla con
 *        su peso. UNA física para hierba, arbusto y árbol (cambian sus datos: altura, radio del tallo, módulo).
 *        Lo fija el test `PlantBendParity` (CPU = GPU).
 *
 *   b = 4·F·H² / (3π·E·r⁴) · θtip = θmax·tanh(1,5·b/θmax) · θ(s) = θtip·(2s − s²) · giro alrededor de la raíz.
 */
#ifndef HARUKA_PLANT_BEND_GLSL
#define HARUKA_PLANT_BEND_GLSL

const float kHarukaPlantBendMaxRad = 1.45;

float harukaPlantBendFraction(float forceN, float hM, float rM, float ePa) {
    if (!(ePa > 0.0) || !(forceN > 0.0) || !(hM > 0.0) || !(rM > 0.0)) return 0.0;
    const float r2 = rM * rM;
    // En dos pasos: r⁴·E en float cae a ~1e-10·1e9, sin desbordar ni subdesbordar.
    return (4.0 * forceN * hM * hM) / (3.14159265 * 3.0 * (ePa * r2) * r2);
}

float harukaPlantTipAngle(float b) {
    return kHarukaPlantBendMaxRad * tanh(1.5 * b / kHarukaPlantBendMaxRad);
}

/// `p` y `root` en el mismo marco (relativo a la cámara); `up` = eje de la planta; `pushDir` unitario en el suelo.
vec3 harukaPlantBend(vec3 p, vec3 root, vec3 up, vec3 pushDir, float forceN, float hM, float rM, float ePa) {
    const float b = harukaPlantBendFraction(forceN, hM, rM, ePa);
    if (b <= 1e-6) return p;
    const vec3 axis = cross(up, pushDir);
    const float al = length(axis);
    if (al < 1e-5) return p;
    const vec3 local = p - root;
    const float s = clamp(dot(local, up) / hM, 0.0, 1.0);
    const float phi = harukaPlantTipAngle(b) * (2.0 * s - s * s);
    const vec3 k = axis / al;
    const float c = cos(phi), sn = sin(phi);
    return root + local * c + cross(k, local) * sn + k * (dot(k, local) * (1.0 - c));
}

/// De un punto (relativo a la cámara) a la UV del campo de empuje (`Renderer::GroundField`): `fieldO` = su centro
/// relativo a la cámara · w = m/téxel; `fieldE/N` = su marco · fieldE.w = lado en téxeles. Fuera de [0,1] = fuera del campo.
vec2 harukaPushFieldUv(vec3 pRel, vec4 fieldO, vec4 fieldE, vec4 fieldN) {
    const vec3 d = pRel - fieldO.xyz;
    return vec2(dot(d, fieldE.xyz), dot(d, fieldN.xyz)) / (fieldE.w * fieldO.w) + 0.5;
}
/// La dirección (mundo) y la fuerza (N) que guarda el campo en una UV: rg = (Este, Norte) · kN.
vec4 harukaPushFieldAt(sampler2D field, vec2 uv, vec4 fieldE, vec4 fieldN) {
    if (!(all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0))))) return vec4(0.0);
    const vec2 push = textureLod(field, uv, 0.0).rg;
    const float kN = length(push);
    if (kN <= 1e-5) return vec4(0.0);
    return vec4(normalize(fieldE.xyz * push.x + fieldN.xyz * push.y), kN * 1000.0);
}

#endif
