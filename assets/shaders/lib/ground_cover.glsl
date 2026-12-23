#ifndef HARUKA_GROUND_COVER_GLSL
#define HARUKA_GROUND_COVER_GLSL
// ================================================================================================
// LO QUE HAY ENCIMA DEL SUELO (nieve, ceniza, hojas…): el CAMPO DE SUELO leído en la GPU.
//
// ⚠️ GEMELO de `GroundField::coverFromPacked` (World/Materials/GroundField.cpp), que es a su vez lo mismo que
// `GroundField::coverAt` — lo que se ve es lo que se pisa. El formato del buffer lo escribe `GroundField::packGpu`.
// CUALQUIER CAMBIO VA EN LOS TRES SITIOS. Necesita `lib/cube_face.glsl` incluido antes.
//
// Una celda que aún no existe (lejos: nadie la ha materializado) da la ESTIMACIÓN DE PARTIDA con el clima del punto,
// la misma que tendría al crearse: las montañas lejanas tienen su manto sin simular nada.
// ================================================================================================
layout(std430, binding = 9) readonly buffer GroundCoverBuf { uint uCover[]; };

const int HARUKA_COVER_HEADER = 16;
const int HARUKA_COVER_MAX_PROBE = 32;

uint harukaCoverHash(uint hi, uint lo, uint cap) {
    uint h = (lo * 0x9E3779B1u) ^ (hi * 0x85EBCA77u);
    h ^= h >> 15u; h *= 0x2C1B3C6Du; h ^= h >> 12u;
    return h & (cap - 1u);
}

// La celda (cara, i, j) en el mismo empaquetado que la CPU: cara << 56 | i << 28 | j, partido en hi/lo.
void harukaCoverId(int face, uint i, uint j, out uint hi, out uint lo) {
    hi = (uint(face) << 24u) | (i >> 4u);
    lo = ((i & 15u) << 28u) | j;
}

bool harukaCoverLook(uint hi, uint lo, out uint mat, out float th, out float wet) {
    mat = 0u; th = 0.0; wet = 0.0;
    const uint cap = uCover[0];
    if (cap == 0u) return false;
    uint slot = harukaCoverHash(hi, lo, cap);
    for (int p = 0; p < HARUKA_COVER_MAX_PROBE; ++p) {
        const int e = HARUKA_COVER_HEADER + int(slot) * 4;
        if (uCover[e] == 0xFFFFFFFFu) return false;
        if (uCover[e] == hi && uCover[e + 1] == lo) {
            mat = uCover[e + 2] & 0xFFFFu; wet = float(uCover[e + 2] >> 16u) / 65535.0; th = float(uCover[e + 3]) * 1e-6;
            return true;
        }
        slot = (slot + 1u) & (cap - 1u);
    }
    return false;
}

struct HarukaCover {
    uint  material;   // 0 = nada encima
    float thicknessM; // espesor del de arriba, interpolado entre celdas
    float amount;     // 0..1: cuánto cubre
    float wet;        // 0..1
    vec3  tint;       // aspecto del material (de la tabla)
    float reposeDeg;  // por encima de esta pendiente no se queda
};

HarukaCover harukaGroundCover(vec3 dir, float climTempC, float climHumid) {
    HarukaCover o; o.material = 0u; o.thicknessM = 0.0; o.amount = 0.0; o.wet = 0.0; o.tint = vec3(1.0); o.reposeDeg = 90.0;
    const float coldC = uintBitsToFloat(uCover[4]), perDeg = uintBitsToFloat(uCover[5]);
    const float maxM = uintBitsToFloat(uCover[6]), fullM = uintBitsToFloat(uCover[7]);
    const uint startMat = uCover[8];
    if (fullM <= 0.0) return o;   // buffer vacío (sin campo): nada encima
    const float startM = (startMat != 0u && climTempC < coldC) ? min(maxM, (coldC - climTempC) * perDeg * (0.3 + 0.7 * climHumid)) : 0.0;

    int face; vec2 l;
    harukaDirToCubeFace(normalize(dir), face, l);
    const float n = float(1u << uCover[1]);
    const float fx = (l.x * 0.5 + 0.5) * n, fy = (l.y * 0.5 + 0.5) * n;
    const uint ci = uint(clamp(floor(fx), 0.0, n - 1.0)), cj = uint(clamp(floor(fy), 0.0, n - 1.0));
    uint hi, lo, mat; float th, wet;
    harukaCoverId(face, ci, cj, hi, lo);
    if (!harukaCoverLook(hi, lo, mat, th, wet)) { mat = startM > 0.0 ? startMat : 0u; th = startM; }
    o.material = mat; o.wet = wet;
    if (mat == 0u) return o;

    const float gx = fx - 0.5, gy = fy - 0.5, x0 = floor(gx), y0 = floor(gy), tx = gx - x0, ty = gy - y0;
    float acc = 0.0, ws = 0.0;
    for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) {
        const float xi = x0 + float(dx), yi = y0 + float(dy);
        if (xi < 0.0 || yi < 0.0 || xi >= n || yi >= n) continue;
        const float w = (dx != 0 ? tx : 1.0 - tx) * (dy != 0 ? ty : 1.0 - ty);
        uint vh, vl, vm; float vt, vw;
        harukaCoverId(face, uint(xi), uint(yi), vh, vl);
        if (!harukaCoverLook(vh, vl, vm, vt, vw)) { vm = startM > 0.0 ? startMat : 0u; vt = startM; }
        acc += w * (vm == mat ? vt : 0.0); ws += w;
    }
    o.thicknessM = ws > 0.0 ? acc / ws : th;
    o.amount = clamp(o.thicknessM / fullM, 0.0, 1.0);
    const int m = int(uCover[3]) + int(mat) * 4;
    o.tint = vec3(uintBitsToFloat(uCover[m]), uintBitsToFloat(uCover[m + 1]), uintBitsToFloat(uCover[m + 2]));
    o.reposeDeg = uintBitsToFloat(uCover[m + 3]);
    return o;
}

// CUÁNTO DEJA CRECER el material `m` de la tabla (su `fertility`, 0..1): la tabla viaja en el mismo buffer
// (`GroundField::packGpu`, palabra [9]). 0 = el propio terreno, sin tabla o un id que no está: 1 (no quita nada).
float harukaMaterialFertility(uint m) {
    const uint off = uCover[9];
    if (m == 0u || off == 0u || m >= uCover[2]) return 1.0;
    return uintBitsToFloat(uCover[off + m]);
}

#endif // HARUKA_GROUND_COVER_GLSL
