/**
 * @file lib/open_sea.glsl
 * @brief EL MAR ABIERTO (HOS) donde se dibuja el agua: la cota del mar vivo de `World/Water/OpenSea` en un punto,
 *        con las MISMAS cuentas que `OpenSea::elevationAt` (la colisión): el mismo trozo, y solo lo que las
 *        columnas no pueden contener (lo que sí, ya lo llevan ellas: H5). Más la pendiente (para la normal).
 *        (Hasta 04-11 eran 4 bandas de viento mezcladas por el viento de cada punto, sin memoria.)
 *
 * Lo ata el pase de agua: UBO 27 (parámetros), SSBO 22 (la cota del mar, np² vec2: x = η) y SSBO 23 (las cotas de
 * los niveles de la escalera). Sin mar abierto, `uSeaAnchor.w` = 0 y no se lee nada más.
 */
#ifndef HARUKA_OPEN_SEA_GLSL
#define HARUKA_OPEN_SEA_GLSL

const int HARUKA_SEA_BANDS = 1;   // `OpenSea::kBands`: un mar vivo
const int HARUKA_SEA_LEVELS = 3;   // `OpenSea::kLevels`: niveles de la escalera dibujados por banda
layout(std140, binding = 27) uniform OpenSeaParams {
    vec4 uSeaAnchor;   // xyz = ancla relativa al ojo · w = 1 encendido
    vec4 uSeaT1, uSeaT2;   // el marco tangente del ancla
    vec4 uSeaRot;      // x = cos, y = sin del giro trozo ← ancla · z = lado del HUECO de cada banda en el buffer
    vec4 uSeaRange;    // x = 1: un solo dueño por sitio, sin sumar (`HARUKA_WATER_ONE_STATE`, ver `OpenSea::oneState`)
    vec4 uSeaBand[HARUKA_SEA_BANDS];    // x = lado del trozo · yz = desplazamiento · w = viento de la banda
    vec4 uSeaBandK[HARUKA_SEA_BANDS];   // x = largo de onda del pico · y = lado de su malla en puntos (np de la banda) · z = niveles
    // LA ESCALERA (F4): por nivel, [0] = cos, sin del giro nivel ← trozo · desplazamiento (m, en el nivel);
    // [1] = lados Lx, Ly (m) · M (puntos de su malla) · dónde empieza en `uSeaLvlEta` (floats).
    vec4 uSeaLvl[HARUKA_SEA_BANDS * HARUKA_SEA_LEVELS * 2];
};
layout(std430, binding = 22) readonly buffer OpenSeaSurface { vec2 uSeaEta[]; };   // por banda: np² (η, —) y np² (Qx, Qy)
layout(std430, binding = 23) readonly buffer OpenSeaLevels { float uSeaLvlEta[]; };   // lo de la CPU: las cotas de los niveles

bool harukaOpenSeaOn() { return uSeaAnchor.w > 0.5; }

/// La cota de la banda b en el punto q del trozo (m), bilineal y periódica.
float harukaOpenSeaEta(int b, vec2 q) {
    const int slot = int(uSeaRot.z), np = int(uSeaBandK[b].y);
    const vec2 f = q / uSeaBand[b].x * float(np) - 0.5;
    const vec2 i = floor(f), t = f - i;
    const int base = b * 2 * slot * slot;   // por banda (su hueco): η y detrás el caudal
    const int x0 = ((int(i.x) % np) + np) % np, y0 = ((int(i.y) % np) + np) % np;
    const int x1 = (x0 + 1) % np, y1 = (y0 + 1) % np;
    return (uSeaEta[base + y0 * np + x0].x * (1.0 - t.x) + uSeaEta[base + y0 * np + x1].x * t.x) * (1.0 - t.y)
         + (uSeaEta[base + y1 * np + x0].x * (1.0 - t.x) + uSeaEta[base + y1 * np + x1].x * t.x) * t.y;
}

/// LOS NIVELES DE LA ESCALERA de la banda b en el punto q del trozo (como `OpenSea::levelsEta`): cada uno, periódico
/// en sus ejes, donde el píxel (`footM`, m) lo resuelve (su celda ≥ el píxel). Devuelve η y suma su pendiente (en el
/// marco del trozo, pesada por `wk`) en `gq`.
float harukaOpenSeaLevelAt(int base, int M, vec2 f) {
    const vec2 i = floor(f), t = f - i;
    const int x0 = ((int(i.x) % M) + M) % M, y0 = ((int(i.y) % M) + M) % M;
    const int x1 = (x0 + 1) % M, y1 = (y0 + 1) % M;
    return (uSeaLvlEta[base + y0 * M + x0] * (1.0 - t.x) + uSeaLvlEta[base + y0 * M + x1] * t.x) * (1.0 - t.y)
         + (uSeaLvlEta[base + y1 * M + x0] * (1.0 - t.x) + uSeaLvlEta[base + y1 * M + x1] * t.x) * t.y;
}
float harukaOpenSeaLevels(int b, vec2 q, float footM, float wk, inout vec2 gq) {
    float eta = 0.0;
    const int nl = int(uSeaBandK[b].z);
    for (int l = 0; l < nl; ++l) {
        const vec4 a = uSeaLvl[(b * HARUKA_SEA_LEVELS + l) * 2], d = uSeaLvl[(b * HARUKA_SEA_LEVELS + l) * 2 + 1];
        const int M = int(d.z), base = int(d.w);
        const float w = smoothstep(0.5, 1.0, (d.x / float(M / 4)) / max(footM, 1e-6));   // la celda del nivel: M = 4·N
        if (w <= 0.0) continue;
        const vec2 ql = vec2(a.x * q.x + a.y * q.y, -a.y * q.x + a.x * q.y) - a.zw;
        const vec2 f = ql / d.xy * float(M);
        eta += w * harukaOpenSeaLevelAt(base, M, f);
        const vec2 h = d.xy / float(M);
        const vec2 gl = vec2(harukaOpenSeaLevelAt(base, M, f + vec2(1.0, 0.0)) - harukaOpenSeaLevelAt(base, M, f - vec2(1.0, 0.0)),
                             harukaOpenSeaLevelAt(base, M, f + vec2(0.0, 1.0)) - harukaOpenSeaLevelAt(base, M, f - vec2(0.0, 1.0))) / (2.0 * h);
        gq += wk * w * vec2(a.x * gl.x - a.y * gl.y, a.y * gl.x + a.x * gl.y);   // ∂/∂q = R·∂/∂q_nivel
    }
    return eta;
}

/// De quién es la escala `lambda` aquí (= `OpenSea::colOwn`): de las columnas donde su celda la RESUELVE (≤ λ/8), en
/// hondo y en somero (en somero el mar abierto no vale: ni se asomera ni rompe). Solo del punto. Sin columnas, 0.
float harukaOpenSeaColOwn(float cellM, float depthM, float lambda) {
    if (!(cellM > 0.0) || !(depthM > 0.0)) return 0.0;
    const float lam = max(lambda, 1e-3);
    return 1.0 - smoothstep(0.125, 0.25, cellM / lam);
}
/// Cuánto de esa escala se dibuja encima de las columnas (= `OpenSea::drawWeight`).
float harukaOpenSeaDrawWeight(float cellM, float depthM, float lambda) {
    return 1.0 - harukaOpenSeaColOwn(cellM, depthM, lambda);
}

/// EL MAR ABIERTO en un punto, lo que se dibuja ENCIMA de las columnas: `wp` = el punto relativo al ancla
/// (`posRelEye − uSeaAnchor.xyz`), `dir` su dirección desde el centro, `cellM` y `depthM` la celda de las columnas
/// ahí y su fondo (lo que ellas ya llevan no se suma), `footM` lo que mide el píxel (m: los niveles de la escalera solo donde
/// lo resuelve; la colisión los toma enteros). Devuelve η (m) y en `grad` su pendiente en el plano tangente (marco
/// del mundo): la normal es normalize(arriba − grad).
float harukaOpenSeaAt(vec3 wp, vec3 dir, float cellM, float depthM, float footM, out vec3 grad) {
    grad = vec3(0.0);
    if (!harukaOpenSeaOn()) return 0.0;
    // El punto en el trozo.
    const vec2 a = vec2(dot(wp, uSeaT1.xyz), dot(wp, uSeaT2.xyz));
    const vec2 ra = vec2(uSeaRot.x * a.x - uSeaRot.y * a.y, uSeaRot.y * a.x + uSeaRot.x * a.y);
    vec2 gq = vec2(0.0);   // pendiente en el marco del trozo
    const vec2 q = ra + uSeaBand[0].yz;
    const bool oneState = uSeaRange.x > 0.5;
    float eta = oneState ? 0.0 : harukaOpenSeaLevels(0, q, footM, 1.0, gq);   // lo corto: nunca cabe en columnas
    float tp = harukaOpenSeaDrawWeight(cellM, depthM, uSeaBandK[0].x);
    if (oneState) tp = step(0.5, tp);
    if (tp > 0.0) {
        eta += tp * harukaOpenSeaEta(0, q);
        const float dx = uSeaBand[0].x / uSeaBandK[0].y;
        gq += tp * vec2(harukaOpenSeaEta(0, q + vec2(dx, 0.0)) - harukaOpenSeaEta(0, q - vec2(dx, 0.0)),
                        harukaOpenSeaEta(0, q + vec2(0.0, dx)) - harukaOpenSeaEta(0, q - vec2(0.0, dx))) / (2.0 * dx);
    }
    // Del trozo al ancla (el giro al revés) y al mundo.
    const vec2 ga = vec2(uSeaRot.x * gq.x + uSeaRot.y * gq.y, -uSeaRot.y * gq.x + uSeaRot.x * gq.y);
    grad = ga.x * uSeaT1.xyz + ga.y * uSeaT2.xyz;
    return eta;
}

#endif
