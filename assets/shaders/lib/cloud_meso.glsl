#ifndef HARUKA_CLOUD_MESO_GLSL
#define HARUKA_CLOUD_MESO_GLSL
// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  LA ORGANIZACIÓN MESOESCALAR DE LA CONVECCIÓN — gemelo GLSL de `src/Haruka/World/CloudMeso.h`.
//  LEE AQUEL PRIMERO: el porqué, las fuentes y las medidas están allí. Mismas cuentas, mismo orden;
//  el banco RHI (`CloudMesoParity`) compara las dos.
// ═══════════════════════════════════════════════════════════════════════════════════════════════

const float HARUKA_MESO_ASPECT_CLOSED = 18.0;     // kMesoAspectClosed
const float HARUKA_MESO_ASPECT_OPEN   = 28.0;     // kMesoAspectOpen
const float HARUKA_MESO_BASE_CELL_M   = 8000.0;   // kMesoBaseCellM
const float HARUKA_MESO_MEAN_CLOSED   = 0.5678;   // kMesoMeanClosed
const float HARUKA_MESO_MEAN_OPEN     = 0.3398;   // kMesoMeanOpen

// El patrón está HORNEADO en una textura 3D periódica RG8 con mips (`bakeMesoVolume`, que sube `CloudPass`):
// x = células cerradas, y = abiertas, con las paredes ya curvadas. Una lectura por muestra.
const float HARUKA_MESO_PERIOD = 8.0;     // kMesoPeriod
const float HARUKA_MESO_TEXELS = 128.0;   // kMesoTexels

vec3 harukaMesoUVW(vec3 pM, float k, float Lk) {
    vec3 q = pM;
    if ((int(k) & 1) != 0) q = vec3(pM.z, 0.8 * pM.x - 0.6 * pM.y, 0.6 * pM.x + 0.8 * pM.y);
    return q / (Lk * HARUKA_MESO_PERIOD) + vec3(0.173, 0.419, 0.077) * k;
}
float harukaMesoLod(float footM, float Lk) {
    return log2(max(footM * (HARUKA_MESO_TEXELS / HARUKA_MESO_PERIOD) / Lk, 1.0e-6));
}

float harukaMesoRedistribute(float cover, vec2 pat, float open) {
    const float cc = 1.0 - (1.0 - cover) * (1.0 - pat.x) / (1.0 - HARUKA_MESO_MEAN_CLOSED);
    const float co = cover * pat.y / HARUKA_MESO_MEAN_OPEN;
    return clamp(cc + (co - cc) * open, 0.0, 1.0);
}

float harukaMesoOpenness(float cover, float precip) {
    return max(1.0 - smoothstep(0.35, 0.60, cover),
               smoothstep(0.05, 0.30, precip) * (1.0 - smoothstep(0.30, 0.45, cover)));
}

float harukaMesoStrength(float cover) {
    return smoothstep(0.06, 0.25, cover) * (1.0 - smoothstep(0.92, 0.99, cover));
}

/// Gemelo de `cloudMesoCover`: la cobertura LOCAL de un punto. `pM` en METROS del marco del planeta, ya desplazado
/// por la deriva; `footM` = huella de la muestra (m), que elige el mip.
float harukaCloudMesoCover(sampler3D mesoTex, float cover, float precip, float depthM, vec3 pM, float footM) {
    const float s = harukaMesoStrength(cover);
    if (s <= 0.0) return cover;
    const float open = harukaMesoOpenness(cover, precip);
    const float zi = clamp(depthM + 600.0, 800.0, 3000.0);
    const float L  = (HARUKA_MESO_ASPECT_CLOSED + (HARUKA_MESO_ASPECT_OPEN - HARUKA_MESO_ASPECT_CLOSED) * open) * zi;
    const float lv = log2(max(L / HARUKA_MESO_BASE_CELL_M, 1.0));
    const float k0 = floor(lv);
    const float wHi = smoothstep(0.46, 0.54, lv - k0);
    float org = 0.0;
    for (int n = 0; n < 2; ++n) {
        const float w = (n == 0) ? 1.0 - wHi : wHi;
        if (w <= 0.0) continue;
        const float k  = k0 + float(n);
        const float Lk = HARUKA_MESO_BASE_CELL_M * exp2(k);
        const vec2 pat = textureLod(mesoTex, harukaMesoUVW(pM, k, Lk), harukaMesoLod(footM, Lk)).xy;
        org += w * harukaMesoRedistribute(cover, pat, open);
    }
    return cover + (org - cover) * s;
}

/// Gemelo de `cumulusScaleLog2`: log2 del factor de anchura del cúmulo por su espesor convectivo, en [0, 2].
float harukaCloudScaleLog2(float depthM) {
    return clamp(log2(max(depthM, 1.0) / 1000.0), 0.0, 2.0);
}

#endif // HARUKA_CLOUD_MESO_GLSL
