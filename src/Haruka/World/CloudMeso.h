#pragma once
#include "Haruka/Core/Jobs/JobSystem.h"
#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <thread>
#include <vector>

namespace Haruka::World {

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  LA ORGANIZACIÓN MESOESCALAR DE LA CONVECCIÓN — gemelo C++ de `assets/shaders/lib/cloud_meso.glsl`
//
//  ⚠️ "Desde órbita las nubes forman puntos aleatorios" (Andoni, 12-12). El clima decide la cobertura
//  con frentes de 700-2500 km y un fondo por humedad, horneados a ~150 km por texel; el pase reparte esa
//  cobertura en cúmulos de ~1,4 km. ENTRE LAS DOS ESCALAS NO HABÍA NADA: con la cobertura casi uniforme
//  (0,18-0,21 en el banco) el planeta entero eran palomitas iguales, que desde 250 km leen como ruido.
//  En la atmósfera real la convección se ORGANIZA a esa escala: células de Bénard de 10-80 km. Esto es esa
//  organización, como función de la columna que el clima ya tiene (no un ruido del pase):
//
//    · TAMAÑO: el diámetro de una célula es su RELACIÓN DE ASPECTO por la profundidad de la capa
//      convectiva (Agee 1984; Atkinson & Zhang 1996: 10-40). Capa de 1 km → células de 20-30 km;
//      la torre de un temporal las agranda.
//    · CERRADAS (nube en el interior, calles claras): estratocúmulo de cielo muy cubierto sin lluvia.
//    · ABIERTAS (nube en las paredes, centro despejado): con poca cobertura, y sobre todo con LLUVIA —
//      la llovizna es lo que abre las células cerradas (Stevens et al. 2005).
//    · La organización REDISTRIBUYE la cobertura del clima, no la crea: la media sobre un área es la del
//      clima (`test_cloud_meso` lo mide). Muy dispersa (cúmulos sueltos) o cerrada del todo: sin patrón.
//
//  La geometría es 3D (Worley en metros del marco del planeta, cortado por la esfera): sin costuras de
//  longitud ni polos. El tamaño va por NIVELES de potencia de 2 con un fundido estrecho: escalar las
//  coordenadas por un tamaño que varía en el espacio deformaría el patrón (p·s(x) con |p| = 6400 km).
//  Las cuentas van en float y en el mismo orden que el GLSL; el banco (`CloudMesoParity`) compara.
// ═══════════════════════════════════════════════════════════════════════════════════════════════

constexpr float kMesoAspectClosed = 18.0f;    ///< diámetro / profundidad de la capa, células cerradas
constexpr float kMesoAspectOpen   = 28.0f;    ///< ídem, abiertas (más anchas)
constexpr float kMesoBaseCellM    = 8000.0f;  ///< tamaño del nivel 0; los demás, ×2, ×4…
constexpr float kMesoMeanClosed   = 0.5678f;    ///< media del patrón cerrado del volumen horneado (`cloud_formation` comprueba)
constexpr float kMesoMeanOpen     = 0.3398f;    ///< media del patrón abierto

/// pcg3d (Jarzynski & Olano 2020): enteros, idéntico en CPU y GPU.
inline glm::uvec3 mesoPcg3(glm::uvec3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}

inline float mesoSmooth(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// ── EL VOLUMEN PRECALCULADO ─────────────────────────────────────────────────────────────────────
// ⚠️ "Las células hacen que se vean rayas" (Andoni, 12-12). Las paredes del Worley son PLANOS (la mediatriz entre
// dos centros): calles y paredes salían como segmentos rectos de 15-80 km, que en perspectiva desde el suelo son
// líneas que convergen al horizonte. Las células reales tienen bordes curvos. Además el Worley en cada paso de la
// marcha eran 27 hashes (+1,3 ms a 1080p). Ahora el patrón se HORNEA una vez: Worley PERIÓDICO (`kMesoPeriod`
// células por lado) sobre coordenadas DEFORMADAS por un ruido suave periódico (paredes curvas y desflecadas), en
// una textura 3D RG8 de `kMesoTexels`³ con mips. La marcha hace UNA lectura; los mips promedian el patrón — y como
// la redistribución es lineal en el patrón, promediarlo es promediar la cobertura: el LOD sale solo y sin el fundido
// a mano (que dejaba una banda horizontal a la distancia del fundido).
constexpr int   kMesoPeriod = 8;      ///< células por lado del volumen periódico
constexpr int   kMesoTexels = 128;    ///< texels por lado (16 por célula)
constexpr float kMesoWarp1  = 0.30f;  ///< deformación de las paredes, en células, ruido de 1 célula (las curva)
constexpr float kMesoWarp2  = 0.08f;  ///< ídem, ruido de 1/3 de célula (las desfleca)

/// Ruido de valor periódico (periodo `per` en celdas de su red), suave (quíntico), en [0,1).
inline float mesoValueNoise(const glm::vec3& x, int per, uint32_t seed) {
    const glm::vec3 c = glm::floor(x), f = x - c;
    const glm::vec3 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    const glm::ivec3 ci = glm::ivec3(c);
    float v[8];
    for (int n = 0; n < 8; ++n) {
        const glm::ivec3 q = ci + glm::ivec3(n & 1, (n >> 1) & 1, (n >> 2) & 1);
        const glm::uvec3 h = mesoPcg3(glm::uvec3(((q % per) + per) % per) + glm::uvec3(seed, 0u, 0u));
        v[n] = (float)(h.x >> 8) * (1.0f / 16777216.0f);
    }
    const float x00 = v[0] + (v[1] - v[0]) * u.x, x10 = v[2] + (v[3] - v[2]) * u.x;
    const float x01 = v[4] + (v[5] - v[4]) * u.x, x11 = v[6] + (v[7] - v[6]) * u.x;
    const float y0 = x00 + (x10 - x00) * u.y, y1 = x01 + (x11 - x01) * u.y;
    return y0 + (y1 - y0) * u.z;
}

/// F2 − F1 del Worley 3D PERIÓDICO en `x` (unidades de célula, periodo `kMesoPeriod`): 0 en las paredes.
inline float mesoWorleyEdgePeriodic(const glm::vec3& x) {
    const glm::vec3 c = glm::floor(x), f = x - c;
    const glm::ivec3 ci = glm::ivec3(c);
    float f1 = 1.0e9f, f2 = 1.0e9f;
    for (int k = -1; k <= 1; ++k)
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i) {
                const glm::ivec3 q = ((ci + glm::ivec3(i, j, k)) % kMesoPeriod + kMesoPeriod) % kMesoPeriod;
                const glm::uvec3 h = mesoPcg3(glm::uvec3(q));
                const glm::vec3 r = glm::vec3((float)i, (float)j, (float)k)
                                  + glm::vec3(h) * (1.0f / 4294967296.0f) - f;
                const float d = glm::dot(r, r);
                if (d < f1) { f2 = f1; f1 = d; } else if (d < f2) f2 = d;
            }
    return std::sqrt(f2) - std::sqrt(f1);
}

/// Los dos patrones [0,1] en `x` (células): x = cerradas (interior lleno, calles en las paredes) · y = abiertas
/// (paredes llenas, centro vacío), con las paredes curvadas por la deformación.
inline glm::vec2 mesoPatternsWarped(const glm::vec3& x) {
    const int p1 = kMesoPeriod, p3 = kMesoPeriod * 3;
    const glm::vec3 w1(mesoValueNoise(x, p1, 11u), mesoValueNoise(x, p1, 23u), mesoValueNoise(x, p1, 37u));
    const glm::vec3 w2(mesoValueNoise(x * 3.0f, p3, 41u), mesoValueNoise(x * 3.0f, p3, 53u), mesoValueNoise(x * 3.0f, p3, 67u));
    const glm::vec3 xw = x + (w1 - 0.5f) * (2.0f * kMesoWarp1) + (w2 - 0.5f) * (2.0f * kMesoWarp2);
    const float e = mesoWorleyEdgePeriodic(xw);
    return glm::vec2(mesoSmooth(0.02f, 0.25f, e), 1.0f - mesoSmooth(0.02f, 0.18f, e));
}

/// El volumen horneado, con su cadena de mips (caja 2×2×2), RG8. `levels[0]` es lo que sube a la GPU (que hace sus
/// propios mips, también de caja); los demás son para muestrear en CPU con la misma huella.
struct MesoVolume {
    std::vector<std::vector<uint8_t>> levels;   ///< nivel L: (kMesoTexels >> L)³ × 2 bytes
    float meanClosed = 0.0f, meanOpen = 0.0f;   ///< medias medidas del patrón (comprobadas contra las constantes)
};

/// Hornea el volumen (paralelo por cortes z; ~2 M texels). Determinista: mismo resultado en cada arranque.
inline MesoVolume bakeMesoVolume() {
    MesoVolume v;
    const int N = kMesoTexels;
    v.levels.emplace_back((size_t)N * N * N * 2);
    std::vector<uint8_t>& L0 = v.levels[0];
    // By z slices on the engine's pool (`Core/Jobs`; each slice on its own: the same bytes on any thread).
    Core::Jobs::jobs().parallelFor(0, (size_t)N, [&](size_t zi) {
        const int z = (int)zi;
        for (int y = 0; y < N; ++y)
            for (int x = 0; x < N; ++x) {
                const glm::vec3 c = (glm::vec3((float)x, (float)y, (float)z) + 0.5f) * ((float)kMesoPeriod / (float)N);
                const glm::vec2 pat = mesoPatternsWarped(c);
                const size_t o = (((size_t)z * N + y) * N + x) * 2;
                L0[o + 0] = (uint8_t)std::lround(std::clamp(pat.x, 0.0f, 1.0f) * 255.0f);
                L0[o + 1] = (uint8_t)std::lround(std::clamp(pat.y, 0.0f, 1.0f) * 255.0f);
            }
    }, Core::Jobs::Priority::Background);
    double sc = 0.0, so = 0.0;
    for (size_t o = 0; o < L0.size(); o += 2) { sc += L0[o]; so += L0[o + 1]; }
    v.meanClosed = (float)(sc / (255.0 * (double)(L0.size() / 2)));
    v.meanOpen   = (float)(so / (255.0 * (double)(L0.size() / 2)));
    for (int n = N; n > 1; n /= 2) {
        const std::vector<uint8_t>& a = v.levels.back();
        const int m = n / 2;
        std::vector<uint8_t> b((size_t)m * m * m * 2);
        for (int z = 0; z < m; ++z) for (int y = 0; y < m; ++y) for (int x = 0; x < m; ++x)
            for (int ch = 0; ch < 2; ++ch) {
                int acc = 0;
                for (int d = 0; d < 8; ++d)
                    acc += a[((((size_t)(2 * z + (d >> 2))) * n + (2 * y + ((d >> 1) & 1))) * n + (2 * x + (d & 1))) * 2 + ch];
                b[(((size_t)z * m + y) * m + x) * 2 + ch] = (uint8_t)((acc + 4) / 8);
            }
        v.levels.push_back(std::move(b));
    }
    return v;
}

/// El volumen del proceso (horneado la primera vez que se pide).
inline const MesoVolume& mesoVolume() {
    static const MesoVolume s_v = bakeMesoVolume();
    return s_v;
}

/// Muestra trilineal con repetición de un nivel, en coordenadas de textura [0,1)³ (convención GL: centros en +0,5).
inline glm::vec2 mesoSampleLevel(const MesoVolume& v, int level, const glm::vec3& uvw) {
    const int n = kMesoTexels >> level;
    const std::vector<uint8_t>& d = v.levels[(size_t)level];
    const glm::vec3 t = uvw * (float)n - 0.5f;
    const glm::vec3 b = glm::floor(t), f = t - b;
    const glm::ivec3 i0 = glm::ivec3(b);
    glm::vec2 acc(0.0f);
    for (int c = 0; c < 8; ++c) {
        const glm::ivec3 q = ((i0 + glm::ivec3(c & 1, (c >> 1) & 1, (c >> 2) & 1)) % n + n) % n;
        const float w = ((c & 1) ? f.x : 1.0f - f.x) * (((c >> 1) & 1) ? f.y : 1.0f - f.y) * (((c >> 2) & 1) ? f.z : 1.0f - f.z);
        const size_t o = (((size_t)q.z * n + q.y) * n + q.x) * 2;
        acc += w * glm::vec2((float)d[o], (float)d[o + 1]) * (1.0f / 255.0f);
    }
    return acc;
}

/// Gemelo de `textureLod(u_mesoTex, uvw, lod)`: trilineal entre los dos niveles vecinos.
inline glm::vec2 mesoSample(const glm::vec3& uvw, float lod) {
    const MesoVolume& v = mesoVolume();
    const int top = (int)v.levels.size() - 1;
    lod = std::clamp(lod, 0.0f, (float)top);
    const int l0 = (int)std::floor(lod), l1 = std::min(l0 + 1, top);
    const float f = lod - (float)l0;
    const glm::vec2 a = mesoSampleLevel(v, l0, uvw);
    return (f > 0.0f) ? a + (mesoSampleLevel(v, l1, uvw) - a) * f : a;
}

/// Coordenada de textura y nivel de mip del nivel de tamaño `k` (células de `Lk` m): los niveles impares van girados
/// (otra orientación de la red periódica, para que la repetición de un nivel no coincida con la del otro).
inline glm::vec3 mesoUVW(const glm::vec3& pM, float k, float Lk) {
    glm::vec3 q = pM;
    if (((int)k & 1) != 0) q = glm::vec3(pM.z, 0.8f * pM.x - 0.6f * pM.y, 0.6f * pM.x + 0.8f * pM.y);
    return q / (Lk * (float)kMesoPeriod) + glm::vec3(0.173f, 0.419f, 0.077f) * k;
}
inline float mesoLod(float footM, float Lk) {
    return std::log2(std::max(footM * (float)(kMesoTexels / kMesoPeriod) / Lk, 1.0e-6f));
}

/// LA REDISTRIBUCIÓN, que CONSERVA LA MEDIA por construcción: abiertas, multiplicativa sobre la nube
/// (`C·patrón/media`: el centro queda a 0); cerradas, la misma sobre el CLARO (`1 − (1 − C)·(1 − patrón)/(1 − media)`:
/// el interior queda a 1). ⚠️ La primera versión sumaba `amp·(patrón − media)` y recortaba a [0,1]: el recorte
/// movía la media (0,20 → 0,32, 0,90 → 0,65; medido).
inline float mesoRedistribute(float cover, const glm::vec2& pat, float open) {
    const float cc = 1.0f - (1.0f - cover) * (1.0f - pat.x) / (1.0f - kMesoMeanClosed);
    const float co = cover * pat.y / kMesoMeanOpen;
    return std::clamp(cc + (co - cc) * open, 0.0f, 1.0f);
}

/// Lo abierto que está el régimen: poca cobertura, o lluvia CON COBERTURA MODERADA. Un temporal cubierto no son
/// células abiertas (nimbostrato), y unas paredes no llevan más del ~35 % de media: con lluvia y el 90 % la
/// redistribución abierta perdía la mitad de la nube (medido: 0,90 → 0,45).
inline float mesoOpenness(float cover, float precip) {
    return std::max(1.0f - mesoSmooth(0.35f, 0.60f, cover),
                    mesoSmooth(0.05f, 0.30f, precip) * (1.0f - mesoSmooth(0.30f, 0.45f, cover)));
}

/// Cuánto se organiza: nada con cúmulos muy sueltos ni con el cielo cerrado del todo.
inline float mesoStrength(float cover) {
    return mesoSmooth(0.06f, 0.25f, cover) * (1.0f - mesoSmooth(0.92f, 0.99f, cover));
}

/**
 * @brief La cobertura LOCAL que ve un punto: la del clima redistribuida por las células.
 * @param cover    cobertura del clima en el punto (texel horneado)
 * @param precip   precipitación del clima en el punto [0,1]
 * @param depthM   espesor convectivo del clima (techo − base, m)
 * @param pM       el punto en METROS del marco del planeta, YA desplazado por la deriva (el campo viaja entero)
 * @param footM    huella de la muestra (m): elige el mip (el patrón promediado sobre la huella)
 */
inline float cloudMesoCover(float cover, float precip, float depthM, const glm::vec3& pM, float footM) {
    const float s = mesoStrength(cover);
    if (s <= 0.0f) return cover;
    const float open = mesoOpenness(cover, precip);
    const float zi = std::clamp(depthM + 600.0f, 800.0f, 3000.0f);        // la capa entera: base (≥ 600 m sobre el suelo) + nube
    const float L  = (kMesoAspectClosed + (kMesoAspectOpen - kMesoAspectClosed) * open) * zi;
    const float lv = std::log2(std::max(L / kMesoBaseCellM, 1.0f));
    const float k0 = std::floor(lv);
    const float wHi = mesoSmooth(0.46f, 0.54f, lv - k0);                   // fundido ESTRECHO entre niveles
    float org = 0.0f;
    for (int n = 0; n < 2; ++n) {
        const float w = (n == 0) ? 1.0f - wHi : wHi;
        if (w <= 0.0f) continue;
        const float k  = k0 + (float)n;
        const float Lk = kMesoBaseCellM * std::exp2(k);
        // El LOD lo dan los mips (el patrón promediado = la cobertura promediada); en el último nivel, la media.
        org += w * mesoRedistribute(cover, mesoSample(mesoUVW(pM, k, Lk), mesoLod(footM, Lk)), open);
    }
    return cover + (org - cover) * s;
}

/// EL TAMAÑO DEL CÚMULO SIGUE AL CLIMA: su anchura va con su espesor convectivo (relación de aspecto ~1-2), en
/// múltiplos de la de siempre (`kFieldScale`, ~1430 m para ~1 km de espesor). Devuelve log2 del factor, en
/// [0, 2] (×1 … ×4): el shader lo usa por niveles (ver `harukaCloudScaleLevel`).
inline float cumulusScaleLog2(float depthM) {
    return std::clamp(std::log2(std::max(depthM, 1.0f) / 1000.0f), 0.0f, 2.0f);
}

} // namespace Haruka::World
