/**
 * @file prop_volume.glsl
 * @brief El buffer de VOLÚMENES PREFILTRADOS de los props y el rayo que los cruza. Gemelo de `packPropVolumes` y
 *        `PropVolume::sigma` (World/Props/PropVolume.h). No sabe qué prop es: árbol, roca o un bosque entero.
 */
#ifndef HARUKA_PROP_VOLUME_GLSL
#define HARUKA_PROP_VOLUME_GLSL

layout(std430, binding = 12) readonly buffer PropVolumes { uint pvData[]; };

const uint  PV_HEADER = 44u;
const float PV_ALBEDO_MAX = 2.0;

float pvF(uint i) { return uintBitsToFloat(pvData[i]); }

struct PropVolLevel { ivec3 dim; float h; uint first; vec3 lo; };

PropVolLevel pvLevel(uint proto, int l) {
    const uint H = proto * PV_HEADER, e = H + 12u + 4u * uint(l);
    const uint d = pvData[e];
    PropVolLevel L;
    L.dim = ivec3(d & 255u, (d >> 8) & 255u, (d >> 16) & 255u);
    L.h = pvF(e + 1u); L.first = pvData[e + 2u];
    L.lo = vec3(pvF(H + 1u), pvF(H + 2u), pvF(H + 3u)) - 0.5 * vec3(L.dim) * L.h;
    return L;
}

/// El nivel cuyo vóxel mide como mucho MEDIO píxel (4 rayos por píxel = un rayo por vóxel de ancho). `pxPerM` = píxeles
/// por metro local a la distancia de la instancia.
int pvPickLevel(uint proto, float pxPerM) {
    const float h0 = pvF(proto * PV_HEADER + 13u) * pxPerM;
    return clamp(int(floor(log2(0.5 / max(h0, 1e-6)))), 0, int(pvData[proto * PV_HEADER]) - 1);
}

/// Las direcciones medidas vecinas a la del rayo, con su peso ya dividido por la cuerda (constantes en todo el rayo).
struct PropVolDir { int n; ivec4 k; vec4 w; vec4 q; };   // w = peso / cuerda (opacidad) · q = peso (normal)

PropVolDir pvDirection(vec3 w, float h) {
    PropVolDir D; D.n = 0; D.k = ivec4(0); D.w = vec4(0.0); D.q = vec4(0.0);
    float sum = 0.0; int k = 0;
    for (int z = -1; z <= 1; ++z) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        if (x == 0 && y == 0 && z == 0) continue;
        const vec3 d = normalize(vec3(x, y, z));
        const float c = dot(w, d) - 0.80;
        if (c > 0.0) {
            const float q = c * c;
            sum += q;
            const float v = q * (abs(d.x) + abs(d.y) + abs(d.z)) / h;
            // Caben las 4 de más peso: la quinta pesa ya casi cero.
            int s = D.n;
            if (s < 4) { ++D.n; }
            else { s = 0; for (int i = 1; i < 4; ++i) if (D.w[i] < D.w[s]) s = i; if (D.w[s] >= v) s = -1; }
            if (s >= 0) { D.k[s] = k; D.w[s] = v; D.q[s] = q; }
        }
        ++k;
    }
    D.w /= max(sum, 1e-9); D.q /= max(sum, 1e-9);
    return D;
}

float pvSnorm(uint v, uint b) { return float(int(pvData[v + (b >> 2)] << (24u - 8u * (b & 3u))) >> 24) / 127.0; }
/// La normal de la dirección `a` (0..25) del vóxel que empieza en la palabra `v`.
vec3 pvNormal(uint v, uint a) { const uint b = 29u + 3u * a; return vec3(pvSnorm(v, b), pvSnorm(v, b + 1u), pvSnorm(v, b + 2u)); }

/**
 * @brief Un rayo por el volumen, VÓXEL A VÓXEL (exacto: dentro de cada uno la opacidad es constante). `o` = ojo y `d` =
 * dirección SIN normalizar, en espacio local. Suma color, normal y `t` de lo que se ve; devuelve lo que tapa (0..1).
 */
float pvTrace(PropVolLevel L, PropVolDir D, vec3 o, vec3 d, inout vec3 col, inout vec3 nrm, inout float hit) {
    const vec3 hi = L.lo + vec3(L.dim) * L.h;
    const vec3 inv = 1.0 / mix(d, vec3(1e-9), lessThan(abs(d), vec3(1e-9)));
    const vec3 ta = (L.lo - o) * inv, tb = (hi - o) * inv, tn = min(ta, tb), tf = max(ta, tb);
    float t = max(max(tn.x, tn.y), max(tn.z, 0.0));
    const float t1 = min(tf.x, min(tf.y, tf.z));
    if (t >= t1) return 0.0;
    const float len = length(d);
    ivec3 c = clamp(ivec3(floor((o + d * t - L.lo) / L.h + sign(d) * 1e-4)), ivec3(0), L.dim - 1);
    const ivec3 st = ivec3(sign(inv));
    const vec3 dt = abs(inv) * L.h;
    vec3 tm = (L.lo + (vec3(c) + step(vec3(0.0), inv)) * L.h - o) * inv;
    float T = 1.0;
    for (int i = 0; i < 128 && T > 0.004; ++i) {
        const float te = min(min(tm.x, tm.y), min(tm.z, t1));
        const uint v = L.first + 27u * uint((c.z * L.dim.y + c.y) * L.dim.x + c.x);
        if ((pvData[v + 26u] >> 24) != 0u) {   // tiene superficie
            const uint w7 = pvData[v + 7u], w6 = pvData[v + 6u];
            float s = 0.0;
            for (int j = 0; j < D.n; ++j) {
                const uint a = (pvData[v + uint(D.k[j] >> 2)] >> uint(8 * (D.k[j] & 3))) & 255u;
                s -= D.w[j] * log(1.0 - min(float(a) / 255.0, 0.999));
            }
            const float a = T * (1.0 - exp(-s * max(te - t, 0.0) * len));
            col += a * PV_ALBEDO_MAX * vec3(float((w6 >> 16) & 255u), float(w6 >> 24), float(w7 & 255u)) / 255.0;
            for (int j = 0; j < D.n; ++j) nrm += (a * D.q[j]) * pvNormal(v, uint(D.k[j]));
            hit += a * 0.5 * (t + te);
            T -= a;
        }
        if (te >= t1) break;
        t = te;
        if (tm.x <= te)      { c.x += st.x; tm.x += dt.x; if (c.x < 0 || c.x >= L.dim.x) break; }
        else if (tm.y <= te) { c.y += st.y; tm.y += dt.y; if (c.y < 0 || c.y >= L.dim.y) break; }
        else                 { c.z += st.z; tm.z += dt.z; if (c.z < 0 || c.z >= L.dim.z) break; }
    }
    return 1.0 - T;
}

#endif // HARUKA_PROP_VOLUME_GLSL
