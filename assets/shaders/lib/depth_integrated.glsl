// lib/depth_integrated.glsl — LAS CUENTAS DEL AGUA PROMEDIADA EN LA VERTICAL (21-11, punto 3 de "el líquido en dos formas").
//
// Lo que comparten las COLUMNAS DEL PLANETA (`water_columns.comp`, tuberías sobre teselas) y la FORMA INTEGRADA del líquido
// (`apic_fluid.comp`, `P_INT`: las columnas de un `ApicFluid` que no necesitan 3D, sobre su rejilla regular). Una sola copia de los
// números: la reconstrucción de la cara (MUSCL con van Leer en los frentes), la profundidad de la cara aguas arriba, la fricción de
// Manning semi-implícita y la presión no hidrostática de una capa (Stelling y Zijlema 2003, caja de Keller: q lineal, 0 en la
// superficie y q_b en el lecho).
//
// ⚠️ `vanLeerHalf` y `advFace` son LAS MISMAS operaciones, en el mismo orden, que antes vivían en `water_columns.comp` (y que la CPU
// replica en WaterColumns.cpp para ser bit a bit igual): no tocarlas sin tocar las dos.

#ifndef HARUKA_DEPTH_INTEGRATED_GLSL
#define HARUKA_DEPTH_INTEGRATED_GLSL

/// Media pendiente limitada (van Leer TVD, por componente). Solo en los FRENTES (`advFace`).
vec3 vanLeerHalf(vec3 a, vec3 b) {
    vec3 s = vec3(0.0);
    for (int k = 0; k < 3; ++k) {
        const float p = a[k] * b[k];
        if (p > 0.0) s[k] = (2.0 * p) / (a[k] + b[k]);
    }
    return 0.5 * s;
}

/// La cara reconstruida desde la celda de aguas arriba `up` (con la de detrás `bk` y la de aguas abajo `dn`), por componente: onda
/// SUAVE → sin limitar, up + (a+b)/4 + (b−a)·ek; CORRIENTE o FRENTE (la velocidad `suUp` o un salto de `su*` con max(u², a², b²) >
/// `thr2` = kAdvShockFr²·g·h) → van Leer TVD.
vec3 advFace(vec3 up, vec3 bk, vec3 dn, vec3 suUp, vec3 suBk, vec3 suDn, float thr2, float ek) {
    const vec3 a = up - bk, b = dn - up;
    const vec3 au = suUp - suBk, bu = suDn - suUp;
    const vec3 vl = vanLeerHalf(a, b);
    precise vec3 C, E;   // `precise`: sin fundir (b−a)/12 + … en un FMA (la CPU va con -ffp-contract=off)
    for (int k = 0; k < 3; ++k) {
        const float a2 = au[k] * au[k], b2 = bu[k] * bu[k], c2 = suUp[k] * suUp[k];
        const float m2 = a2 > b2 ? a2 : b2;
        if ((m2 > c2 ? m2 : c2) > thr2) { C[k] = vl[k]; E[k] = 0.0; }
        else { C[k] = (a[k] + b[k]) * 0.25; E[k] = (b[k] - a[k]) * ek; }
    }
    precise vec3 r = (up + C) + E;
    return r;
}

/// LA PROFUNDIDAD DE LA CARA entre dos columnas de agua `ha`, `hb` (m) con la diferencia de cota `dH` = Ha − Hb: la media si las dos
/// están mojadas, la de aguas arriba (la que da) si no. Lo de `flux` en las columnas del planeta.
float diFaceDepth(float ha, float hb, float dH, float dry) {
    return (ha > dry && hb > dry) ? 0.5 * (ha + hb) : (dH > 0.0 ? ha : hb);
}

/// LA FRICCIÓN DEL LECHO (Manning), SEMI-IMPLÍCITA, sobre un caudal por metro `q` (m²/s) en agua de `h` m: q / (1 + dt·g·n²·|u|/h^(4/3)).
float diManning(float q, float h, float n, float g, float dt) {
    if (n <= 0.0 || h <= 1e-4) return q;
    const float u = abs(q) / h;
    return q / (1.0 + dt * g * n * n * u * pow(h, -4.0 / 3.0));
}

// ── LA PRESIÓN NO HIDROSTÁTICA DE UNA CAPA (Stelling y Zijlema 2003) ──────────────────────────────────────────────────────────────
// q (presión/ρ, m²/s²) lineal en la vertical: 0 en la superficie, q_b en el lecho. Integrada, la aceleración media de la horizontal es
//   −(1/h)·[∂(h·q_b/2)/∂x + q_b·∂z_b/∂x]
// y la vertical en la superficie (caja de Keller, w del lecho cinemático) ∂w_s/∂t = 2·q_b/h. La continuidad de la columna
//   ∂U/∂x + (w_s − w_b)/h = 0,   w_b = U·∇z_b
// cierra un sistema lineal en q_b de 5 puntos: A_c·q_c + Σ B_cn·q_n = −R*_c (R* con lo predicho). Diagonal dominante siempre
// (|ΣB| / A = (2/dx²) / (2/h² + 2/dx²) < 1): rojo-negro converge, rápido donde h ≲ dx (lo que suele ir en esta forma).

/// Coeficientes de UNA cara de la columna c (lado `side` = +1 si c es el lado de MENOS de la cara, −1 si el de más) con la vecina n:
/// contribución a A_c (diagonal) y B_cn (vecina) por (dt / (2·h_f·dx²)). `dz` = z_b(lado +) − z_b(lado −).
void diNhFace(float side, float hc, float hn, float hf, float dz, float dt, float dx, out float aC, out float bN) {
    const float k = dt / (2.0 * max(hf, 1e-3) * dx * dx);
    if (side > 0.0) { aC = k * (hc - dz); bN = -k * (hn + dz); }
    else            { aC = k * (hc + dz); bN = -k * (hn - dz); }
}

/// La CORRECCIÓN de la velocidad media de una cara por q (del lado − `qm` con profundidad `hm`, del lado + `qp`, `hp`).
float diNhFaceAccel(float qm, float hm, float qp, float hp, float hf, float dz, float dx) {
    return -((hp * qp - hm * qm) / (2.0 * dx) + 0.5 * (qp + qm) * dz / dx) / max(hf, 1e-3);
}

/// LA DENSIDAD que el agua de una columna de superficie `eta` y lecho `bed` pone en un nodo a la cota `yN` (celda `dx`): la acumulada de
/// la B-spline cuadrática del reparto (`bsplineCdf` del líquido) entre el lecho y la superficie. Así la superficie dibujada de una
/// columna integrada es la de un agua de partículas en reposo con esa cota (el umbral 0,5 cae justo en `eta`).
float diCdf(float s) {
    if (s <= -1.5) return 0.0;
    if (s <= -0.5) { const float u = s + 1.5; return u * u * u / 6.0; }
    if (s <= 0.5) return 1.0 / 6.0 + 0.75 * (s + 0.5) - (s * s * s + 0.125) / 3.0;
    if (s < 1.5) { const float u = 1.5 - s; return 1.0 - u * u * u / 6.0; }
    return 1.0;
}
float diNodeFill(float eta, float bed, float yN, float dx) {
    if (eta <= bed + 1e-4) return 0.0;
    return max(diCdf((eta - yN) / dx) - diCdf((bed - yN) / dx), 0.0);
}

#endif
