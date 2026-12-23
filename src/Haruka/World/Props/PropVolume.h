#pragma once
/**
 * @file PropVolume.h
 * @brief EL PROP DE LEJOS COMO VOLUMEN PREFILTRADO: la malla de CUALQUIER prop (árbol, roca, cúmulo…) horneada
 *        en una rejilla de vóxeles pequeña que guarda, por vóxel, CUÁNTO TAPA en cada eje, de qué COLOR es lo que tapa y
 *        hacia dónde MIRA (normal media y su dispersión). Con niveles (mips) que se calculan componiendo los hijos, no
 *        promediando a ciegas: un píxel lejano ve exactamente cuánto deja pasar lo que contiene.
 *
 * ── POR QUÉ ─────────────────────────────────────────────────────────────────────────────────────────────────────
 * Una malla de lejos se queda sin píxeles: sus triángulos caen entre muestras y la silueta parpadea, o se simplifica
 * y cambia de forma. Una foto (impostor; descartado del plan 22-12) congela la luz y el ángulo. El volumen guarda lo que un píxel necesita para
 * dar el color correcto: qué fracción de él tapa el objeto y con qué color y orientación, desde cualquier dirección,
 * con la luz calculada en el momento (línea de Loubet y Neyret 2017, LOD híbrido malla-volumen; Heitz et al. 2015).
 *
 * ── LO QUE SE GUARDA (por vóxel, nivel 0) ───────────────────────────────────────────────────────────────────────
 *   a[k]   = OPACIDAD CONDICIONADA en la dirección k de las 26 del cubo (6 ejes, 12 aristas, 8 esquinas): de los
 *            rayos en esa dirección que LLEGAN al vóxel sin haber chocado antes, la fracción cuyo primer choque cae
 *            dentro. MEDIDA trazando la malla (rasterizado con S×S rayos por vóxel), no supuesta: una copa cerrada no
 *            se cuenta dos veces (al entrar y al salir) y una cara de roca tapa el 100 %. El producto de los (1−a) a lo
 *            largo de un rayo en una de esas direcciones reproduce la malla; entre direcciones se interpola.
 *   albedo / nrm = color y normal (hacia el que mira, una por dirección) de los PRIMEROS choques: lo que se ve, no lo de dentro.
 * Para dibujar: σ_k = −ln(1−a_k)/ℓ_k con ℓ_k = cuerda media del vóxel en esa dirección (h / Σ|d_k|).
 *
 * ── LOS NIVELES ─────────────────────────────────────────────────────────────────────────────────────────────────
 * Cada nivel (vóxel ×2) se HORNEA DIRECTAMENTE de la malla con la misma medida, no componiendo los hijos: así cada
 * nivel es exacto a su escala en las 26 direcciones (componer solo es exacto a lo largo de los ejes).
 *
 * GL-free: lo prueba `test_prop_volume_*` contra la propia malla (cobertura por píxel desde varias direcciones).
 */
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Haruka/Tools/ProcGraph/TreeMesh.h"

namespace Haruka::World::Props {

/// Las 26 direcciones de muestreo: (dx, dy, dz) en {−1, 0, 1}³ sin el cero, normalizadas.
inline const std::array<glm::vec3, 26>& propVolumeDirs() {
    static const std::array<glm::vec3, 26> d = [] {
        std::array<glm::vec3, 26> o{}; int n = 0;
        for (int z = -1; z <= 1; ++z) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x)
            if (x || y || z) o[n++] = glm::normalize(glm::vec3((float)x, (float)y, (float)z));
        return o;
    }();
    return d;
}

struct PropVoxel {
    std::array<float, 26> a{};                ///< opacidad condicionada por dirección (`propVolumeDirs`)
    glm::vec3 albedo{0.0f};                   ///< color de lo que se ve (primeros choques)
    /// Normal media de lo que se ve desde cada dirección (|n| = cuánto coinciden). ⚠️ Una por dirección, como la opacidad: con una
    /// sola, o con 6 lados, entran caras que desde ahí no se ven y una conífera a contraluz salía hasta ×1,8 de clara.
    std::array<glm::vec3, 26> nrm{};
    float     w = 0.0f;                       ///< cuántos primeros choques la formaron
};

struct PropVolumeLevel {
    glm::ivec3 dim{0};
    float      h = 0.0f;                      ///< lado del vóxel (m, espacio local del prototipo)
    std::vector<PropVoxel> v;
    const PropVoxel* at(int x, int y, int z) const {
        if (x < 0 || y < 0 || z < 0 || x >= dim.x || y >= dim.y || z >= dim.z) return nullptr;
        return &v[((size_t)z * dim.y + y) * dim.x + x];
    }
};

/// EL ASPECTO MEDIO de una malla, medido de sus triángulos: lo que queda de un prop cuando ya no llega a un píxel (la
/// cubierta de lejos que pinta el terreno). `area` = todas las caras (m², escala 1) · `ny` = |componente vertical| media.
struct PropLook { glm::vec3 color{0.5f}; float area = 0.0f, ny = 0.0f; };

inline PropLook measurePropLook(const Tools::ProcGraph::TreeMeshData& m) {
    double area = 0.0, ny = 0.0; glm::dvec3 rgb(0.0);
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const uint32_t a = m.indices[t], b = m.indices[t + 1], c = m.indices[t + 2];
        const glm::vec3 cr = glm::cross(m.positions[b] - m.positions[a], m.positions[c] - m.positions[a]);
        const double A = 0.5 * glm::length(cr);
        const glm::vec3 col = m.colors.size() == m.positions.size() ? (m.colors[a] + m.colors[b] + m.colors[c]) / 3.0f : glm::vec3(0.5f);
        area += A; ny += 0.5 * std::abs((double)cr.y); rgb += glm::dvec3(col) * A;
    }
    PropLook o;
    if (area > 0.0) { o.color = glm::vec3(rgb / area); o.area = (float)area; o.ny = (float)(ny / area); }
    return o;
}

/** @brief Qué parte de la superficie son LÁMINAS (0..1): caras que llevan pegada su cara contraria (una brizna, una hoja).
 *  El rim —la luz del cielo en la silueta— es de lo que tiene VOLUMEN y se curva hacia su borde. Una lámina es plana:
 *  mirada de canto no enseña un borde, se teñía de cielo ENTERA y la hierba cercana salía azul. */
inline float meshSheetFraction(const Tools::ProcGraph::TreeMeshData& m) {
    struct Key { float v[9]; bool operator==(const Key& o) const { return std::memcmp(v, o.v, sizeof v) == 0; } };
    struct Hash { size_t operator()(const Key& k) const {
        uint64_t h = 1469598103934665603ull;
        for (float f : k.v) { uint32_t u; std::memcpy(&u, &f, 4); h = (h ^ u) * 1099511628211ull; }
        return (size_t)(h ^ (h >> 29)); } };
    // Los mismos tres puntos en los dos sentidos: `side` = paridad del orden en que vienen.
    std::unordered_map<Key, uint8_t, Hash> seen;
    seen.reserve(m.indices.size() / 3);
    double area = 0.0, sheet = 0.0;
    for (int pass = 0; pass < 2; ++pass)
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            glm::vec3 p[3]; for (int i = 0; i < 3; ++i) p[i] = m.positions[m.indices[t + i]] + 0.0f;   // −0 → 0
            const double A = 0.5 * glm::length(glm::cross(p[1] - p[0], p[2] - p[0]));
            int side = 0;
            auto less = [](const glm::vec3& a, const glm::vec3& b) { return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.z < b.z; };
            for (auto [i, j] : { std::pair{ 0, 1 }, std::pair{ 1, 2 }, std::pair{ 0, 1 } }) if (less(p[j], p[i])) { std::swap(p[i], p[j]); side ^= 1; }
            Key k; std::memcpy(k.v, p, sizeof k.v);
            if (pass == 0) seen[k] |= (uint8_t)(1 << side);
            else { area += A; if (seen[k] == 3) sheet += A; }
        }
    return area > 0.0 ? (float)(sheet / area) : 0.0f;
}

/** @brief Lo que tapa un prop ENTERO (m² a escala 1) visto desde arriba y de lado (media de dos lados): su silueta, no la suma
 *  de sus caras, que en una copa se tapan unas a otras. Rejilla de 96² por vista. */
struct PropSilhouette { float top = 0.0f, side = 0.0f; };
inline PropSilhouette measurePropSilhouette(const Tools::ProcGraph::TreeMeshData& m) {
    constexpr int N = 96;
    PropSilhouette o;
    if (m.positions.empty()) return o;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const glm::vec3& p : m.positions) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
    auto view = [&](int ax, int ay) -> float {
        const glm::vec2 l(lo[ax], lo[ay]), e = glm::max(glm::vec2(hi[ax], hi[ay]) - l, glm::vec2(1e-6f));
        std::vector<uint8_t> hit((size_t)N * N, 0);
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            glm::vec2 v[3];
            for (int i = 0; i < 3; ++i) { const glm::vec3& p = m.positions[m.indices[t + i]]; v[i] = (glm::vec2(p[ax], p[ay]) - l) / e * (float)N; }
            const float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
            if (std::abs(area) < 1e-9f) continue;
            const glm::vec2 a = glm::min(v[0], glm::min(v[1], v[2])), b = glm::max(v[0], glm::max(v[1], v[2]));
            for (int y = std::max(0, (int)std::ceil(a.y - 0.5f)); y <= std::min(N - 1, (int)std::floor(b.y - 0.5f)); ++y)
                for (int x = std::max(0, (int)std::ceil(a.x - 0.5f)); x <= std::min(N - 1, (int)std::floor(b.x - 0.5f)); ++x) {
                    const glm::vec2 c((float)x + 0.5f, (float)y + 0.5f);
                    bool in = true;
                    for (int i = 0; i < 3 && in; ++i) {
                        const glm::vec2 p = v[i], q = v[(i + 1) % 3];
                        in = ((q.x - p.x) * (c.y - p.y) - (q.y - p.y) * (c.x - p.x)) * area >= 0.0f;
                    }
                    if (in) hit[(size_t)y * N + x] = 1;
                }
        }
        size_t n = 0; for (uint8_t h : hit) n += h;
        return (float)n / (float)(N * N) * e.x * e.y;
    };
    o.top = view(0, 2); o.side = 0.5f * (view(0, 1) + view(2, 1));
    return o;
}

/// El material medio con que se dibuja la malla (sus texturas promediadas): el volumen y la cubierta de lejos no tienen UV.
struct PropMeanMaterial { glm::vec3 albedo{1.0f}; float metallic = 0.0f, roughness = 0.5f, ao = 1.0f; };

struct PropVolume {
    glm::vec3 lo{0.0f};                       ///< esquina mínima de la rejilla (espacio local), común a todos los niveles
    std::vector<PropVolumeLevel> levels;      ///< 0 = el más fino
    bool empty() const { return levels.empty(); }

    /// Bytes en la GPU: por vóxel 26 opacidades + albedo + 26 normales en 8 bits = 108 bytes, todos los niveles.
    size_t gpuBytes() const { size_t b = 0; for (const auto& l : levels) b += l.v.size() * 108; return b; }

    /// Opacidad por unidad de longitud en la dirección ω (unitaria): las direcciones medidas más cercanas, pesadas por
    /// lo que se parecen. `aMax` evita σ infinita.
    static float sigma(const PropVoxel& vx, const glm::vec3& w, float h, float aMax = 0.999f) {
        const auto& D = propVolumeDirs();
        float s = 0.0f, ws = 0.0f;
        for (int k = 0; k < 26; ++k) {
            const float c = glm::dot(w, D[k]);
            if (c <= 0.80f) continue;                       // vecinas: el ángulo entre direcciones vecinas es ≤ 35°
            const float wk = (c - 0.80f) * (c - 0.80f);
            const float chord = h / (std::abs(D[k].x) + std::abs(D[k].y) + std::abs(D[k].z));
            s += wk * -std::log(1.0f - std::min(vx.a[k], aMax)) / chord; ws += wk;
        }
        return ws > 0.0f ? s / ws : 0.0f;
    }
};

namespace detail {
/// Un nivel: para cada una de las 26 direcciones, rayos cada h/S en el plano perpendicular; el primer choque de cada
/// rayo (rasterizado de la malla en ese plano) y, recorriendo los vóxeles que cruza, cuántos LLEGAN y cuántos CHOCAN.
inline PropVolumeLevel bakePropVolumeLevel(const Tools::ProcGraph::TreeMeshData& m, const glm::vec3& lo,
                                           const glm::ivec3& dim, float h, int S) {
    PropVolumeLevel L; L.dim = dim; L.h = h;
    L.v.assign((size_t)dim.x * dim.y * dim.z, PropVoxel{});
    std::vector<int> reach(L.v.size()), hits(L.v.size());
    struct Acc { glm::dvec3 c{0.0}, n[26] = {}; double w = 0.0, nw[26] = {}; };
    std::vector<Acc> acc(L.v.size());
    const glm::vec3 boxHi = lo + glm::vec3(dim) * h;
    const auto& D = propVolumeDirs();
    const float sp = h / (float)S;
    for (int k = 0; k < 26; ++k) {
        const glm::vec3 d = D[k];
        const glm::vec3 e1 = glm::normalize(glm::cross(d, std::abs(d.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
        const glm::vec3 e2 = glm::cross(d, e1);
        float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
        for (int c = 0; c < 8; ++c) {
            const glm::vec3 p((c & 1) ? boxHi.x : lo.x, (c & 2) ? boxHi.y : lo.y, (c & 4) ? boxHi.z : lo.z);
            u0 = std::min(u0, glm::dot(p, e1)); u1 = std::max(u1, glm::dot(p, e1));
            v0 = std::min(v0, glm::dot(p, e2)); v1 = std::max(v1, glm::dot(p, e2));
        }
        const int Ru = (int)std::ceil((u1 - u0) / sp), Rv = (int)std::ceil((v1 - v0) / sp);
        std::vector<float> tHit((size_t)Ru * Rv, 1e30f);
        std::vector<uint32_t> tri((size_t)Ru * Rv, 0u);
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            const glm::vec3 P[3] = { m.positions[m.indices[t]], m.positions[m.indices[t + 1]], m.positions[m.indices[t + 2]] };
            glm::vec2 q[3]; float z[3];
            for (int i = 0; i < 3; ++i) { q[i] = glm::vec2((glm::dot(P[i], e1) - u0) / sp, (glm::dot(P[i], e2) - v0) / sp); z[i] = glm::dot(P[i], d); }
            const float area2 = (q[1].x - q[0].x) * (q[2].y - q[0].y) - (q[2].x - q[0].x) * (q[1].y - q[0].y);
            if (std::abs(area2) < 1e-12f) continue;
            const int x0 = std::max(0, (int)std::floor(std::min({ q[0].x, q[1].x, q[2].x }) - 0.5f));
            const int x1 = std::min(Ru - 1, (int)std::ceil(std::max({ q[0].x, q[1].x, q[2].x }) - 0.5f));
            const int y0 = std::max(0, (int)std::floor(std::min({ q[0].y, q[1].y, q[2].y }) - 0.5f));
            const int y1 = std::min(Rv - 1, (int)std::ceil(std::max({ q[0].y, q[1].y, q[2].y }) - 0.5f));
            for (int j = y0; j <= y1; ++j)
                for (int i = x0; i <= x1; ++i) {
                    const glm::vec2 s((float)i + 0.5f, (float)j + 0.5f);
                    const float b1 = ((s.x - q[0].x) * (q[2].y - q[0].y) - (q[2].x - q[0].x) * (s.y - q[0].y)) / area2;
                    const float b2 = ((q[1].x - q[0].x) * (s.y - q[0].y) - (s.x - q[0].x) * (q[1].y - q[0].y)) / area2;
                    const float b0 = 1.0f - b1 - b2;
                    if (b0 < 0.0f || b1 < 0.0f || b2 < 0.0f) continue;
                    const float zz = b0 * z[0] + b1 * z[1] + b2 * z[2];
                    const size_t r = (size_t)j * Ru + i;
                    if (zz < tHit[r]) { tHit[r] = zz; tri[r] = (uint32_t)t; }
                }
        }
        // Cada rayo: recorre los vóxeles que cruza (DDA) y cuenta.
        for (int j = 0; j < Rv; ++j)
            for (int i = 0; i < Ru; ++i) {
                const size_t r = (size_t)j * Ru + i;
                const float uu = u0 + ((float)i + 0.5f) * sp, vv = v0 + ((float)j + 0.5f) * sp;
                // Origen: el punto del rayo con profundidad mínima de la caja.
                float zmin = 1e30f;
                for (int c = 0; c < 8; ++c) {
                    const glm::vec3 p((c & 1) ? boxHi.x : lo.x, (c & 2) ? boxHi.y : lo.y, (c & 4) ? boxHi.z : lo.z);
                    zmin = std::min(zmin, glm::dot(p, d));
                }
                const glm::vec3 o = e1 * uu + e2 * vv + d * (zmin - h);
                // Intersección con la caja (slabs).
                float t0 = 0.0f, t1 = 1e30f;
                bool miss = false;
                for (int a = 0; a < 3 && !miss; ++a) {
                    if (std::abs(d[a]) < 1e-8f) { if (o[a] < lo[a] || o[a] > boxHi[a]) miss = true; continue; }
                    float ta = (lo[a] - o[a]) / d[a], tb = (boxHi[a] - o[a]) / d[a];
                    if (ta > tb) std::swap(ta, tb);
                    t0 = std::max(t0, ta); t1 = std::min(t1, tb);
                }
                if (miss || t0 >= t1) continue;
                const float tFirst = tHit[r] < 1e29f ? tHit[r] - (zmin - h) : 1e30f;   // en el parámetro del rayo
                glm::vec3 p = (o + d * (t0 + 1e-4f) - lo) / h;
                glm::ivec3 c = glm::clamp(glm::ivec3(glm::floor(p)), glm::ivec3(0), dim - 1);
                const glm::ivec3 stp(d.x > 0 ? 1 : (d.x < 0 ? -1 : 0), d.y > 0 ? 1 : (d.y < 0 ? -1 : 0), d.z > 0 ? 1 : (d.z < 0 ? -1 : 0));
                glm::vec3 tMax, tDel;
                for (int a = 0; a < 3; ++a) {
                    if (stp[a] == 0) { tMax[a] = 1e30f; tDel[a] = 1e30f; continue; }
                    const float edge = lo[a] + (float)(c[a] + (stp[a] > 0 ? 1 : 0)) * h;
                    tMax[a] = (edge - o[a]) / d[a]; tDel[a] = h / std::abs(d[a]);
                }
                float tIn = t0;
                while (true) {
                    const float tOut = std::min({ tMax.x, tMax.y, tMax.z, t1 });
                    if (tFirst < tIn) break;                                  // ya chocó antes: no llega
                    const size_t id = ((size_t)c.z * dim.y + c.y) * dim.x + c.x;
                    ++reach[id];
                    if (tFirst < tOut) {                                      // primer choque aquí
                        ++hits[id];
                        const uint32_t t = tri[r];
                        const glm::vec3 A = m.positions[m.indices[t]], B = m.positions[m.indices[t + 1]], C = m.positions[m.indices[t + 2]];
                        glm::vec3 n = glm::normalize(glm::cross(B - A, C - A));
                        if (glm::dot(n, d) > 0.0f) n = -n;                    // la cara que ve quien mira
                        const glm::vec3 col = m.colors.size() == m.positions.size()
                            ? (m.colors[m.indices[t]] + m.colors[m.indices[t + 1]] + m.colors[m.indices[t + 2]]) / 3.0f : glm::vec3(0.5f);
                        acc[id].c += glm::dvec3(col); acc[id].w += 1.0;
                        acc[id].n[k] += glm::dvec3(n); acc[id].nw[k] += 1.0;
                        break;
                    }
                    if (tOut >= t1) break;
                    int a = (tMax.x <= tMax.y && tMax.x <= tMax.z) ? 0 : (tMax.y <= tMax.z ? 1 : 2);
                    c[a] += stp[a]; tIn = tMax[a]; tMax[a] += tDel[a];
                    if (c[a] < 0 || c[a] >= dim[a]) break;
                }
            }
        for (size_t id = 0; id < L.v.size(); ++id) {
            L.v[id].a[k] = reach[id] ? (float)hits[id] / (float)reach[id] : -1.0f;   // -1 = desde ahí no llega nadie
            reach[id] = 0; hits[id] = 0;
        }
    }
    for (size_t id = 0; id < L.v.size(); ++id)
        if (acc[id].w > 0.0) {
            L.v[id].albedo = glm::vec3(acc[id].c / acc[id].w);
            for (int k = 0; k < 26; ++k) {   // donde no se vio nada, la de la dirección vista más parecida
                int b = -1;
                for (int j = 0; j < 26; ++j) if (acc[id].nw[j] > 0.0 && (b < 0 || glm::dot(D[k], D[j]) > glm::dot(D[k], D[b]))) b = j;
                L.v[id].nrm[k] = glm::vec3(acc[id].n[b] / acc[id].nw[b]);
            }
            L.v[id].w = (float)acc[id].w;
        }
    // LO QUE NUNCA SE VIO DESDE UNA DIRECCIÓN tapa lo que ese vóxel tapa DE MEDIA desde las que sí (vacío si no tiene
    // superficie). Con 0, el rayo colado por la esquina de un vóxel macizo cruzaba el resto del objeto (−15 %); con 1, sobraba (+21 %).
    for (PropVoxel& v : L.v) {
        float m = 0.0f; int n = 0;
        for (float a : v.a) if (a >= 0.0f) { m += a; ++n; }
        m = v.w > 0.0f && n > 0 ? m / (float)n : 0.0f;
        for (float& a : v.a) if (a < 0.0f) a = m;
    }
    return L;
}
} // namespace detail

/**
 * @brief Hornea el volumen de una malla, todos sus niveles.
 * @param n        vóxeles en el lado MÁS LARGO del nivel 0 (vóxeles cúbicos).
 * @param samples  rayos por lado de vóxel en cada dirección (S×S por vóxel).
 * @param minDim   el último nivel tiene como mucho esto en su lado más largo.
 */
inline PropVolume bakePropVolume(const Tools::ProcGraph::TreeMeshData& m, int n = 32, int samples = 4, int minDim = 2) {
    PropVolume out;
    if (m.indices.size() < 3 || m.positions.empty()) return out;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const glm::vec3& p : m.positions) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
    const glm::vec3 ext = glm::max(hi - lo, glm::vec3(1e-4f));
    const float h0 = std::max({ ext.x, ext.y, ext.z }) / (float)std::max(n, 1);
    const glm::vec3 c = 0.5f * (lo + hi);
    for (float h = h0;; h *= 2.0f) {
        const glm::ivec3 dim = glm::max(glm::ivec3(glm::ceil(ext / h - 1e-4f)), glm::ivec3(1));
        out.lo = c - 0.5f * glm::vec3(dim) * h;   // centrada (el último nivel manda: todos comparten el centro)
        PropVolumeLevel L = detail::bakePropVolumeLevel(m, c - 0.5f * glm::vec3(dim) * h, dim, h, samples);
        out.levels.push_back(std::move(L));
        if (std::max({ dim.x, dim.y, dim.z }) <= minDim) break;
    }
    return out;
}

/// Esquina mínima del nivel `li` (los niveles comparten el centro, no la esquina).
inline glm::vec3 propVolumeLevelLo(const PropVolume& V, int li) {
    const PropVolumeLevel& L0 = V.levels.back();
    const glm::vec3 c = V.lo + 0.5f * glm::vec3(L0.dim) * L0.h;
    const PropVolumeLevel& L = V.levels[(size_t)li];
    return c - 0.5f * glm::vec3(L.dim) * L.h;
}

/**
 * @brief Transmitancia de un rayo por el volumen (nivel `li`): marcha a pasos de h/4 con el vóxel más cercano. El
 *        gemelo de lo que hará el shader; lo usan los tests para comparar contra la malla.
 * @param o origen en espacio LOCAL del prototipo · w dirección unitaria · tMax longitud.
 * @param albedoOut si no es nulo, color compuesto de lo que tapa (por delante primero).
 */
inline float propVolumeTransmit(const PropVolume& V, int li, const glm::vec3& o, const glm::vec3& w, float tMax,
                                glm::vec3* albedoOut = nullptr) {
    li = std::clamp(li, 0, (int)V.levels.size() - 1);
    const PropVolumeLevel& L = V.levels[(size_t)li];
    const glm::vec3 lo = propVolumeLevelLo(V, li);
    const float step = L.h * 0.25f;
    float T = 1.0f; glm::vec3 col(0.0f);
    for (float t = 0.5f * step; t < tMax && T > 1e-4f; t += step) {
        const glm::vec3 p = (o + w * t - lo) / L.h;
        const PropVoxel* vx = L.at((int)std::floor(p.x), (int)std::floor(p.y), (int)std::floor(p.z));
        if (!vx) continue;
        const float s = PropVolume::sigma(*vx, w, L.h);
        if (s <= 0.0f) continue;
        const float a = 1.0f - std::exp(-s * step);
        col += T * a * vx->albedo;
        T *= 1.0f - a;
    }
    if (albedoOut) *albedoOut = col;
    return T;
}

// ── EN LA GPU (gemelo: `assets/shaders/lib/prop_volume.glsl`) ─────────────────────────────────────────────────────
// Un solo buffer de palabras de 32 bits con TODOS los volúmenes: primero una cabecera fija por prop, luego los vóxeles.
//   cabecera: [0] niveles · [1..3] centro · [4..6] albedo medio de su textura · [7] ao · [8] metallic · [9] roughness ·
//             [10..11] libres · y por nivel 4 palabras: dim (x | y<<8 | z<<16) · h · primera palabra de sus vóxeles · libre
//   vóxel (27 palabras): 26 opacidades unorm8 · albedo unorm8 (de 0 a kPropVolumeAlbedoMax) · 26 normales snorm8 · hay superficie
constexpr int   kPropVolumeMaxLevels   = 8;
constexpr int   kPropVolumeHeaderWords = 12 + 4 * kPropVolumeMaxLevels;
constexpr float kPropVolumeAlbedoMax   = 2.0f;

struct PropVolumeEntry { const PropVolume* volume = nullptr; PropMeanMaterial mat; };

inline std::vector<uint32_t> packPropVolumes(const std::vector<PropVolumeEntry>& in) {
    auto fb = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
    std::vector<uint32_t> o(std::max<size_t>(in.size(), 1) * kPropVolumeHeaderWords, 0u);
    for (size_t i = 0; i < in.size(); ++i) {
        const size_t H = i * kPropVolumeHeaderWords;
        if (!in[i].volume || in[i].volume->empty()) continue;
        const PropVolume& V = *in[i].volume;
        const int n = std::min((int)V.levels.size(), kPropVolumeMaxLevels);
        const glm::vec3 c = V.lo + 0.5f * glm::vec3(V.levels.back().dim) * V.levels.back().h;
        const PropMeanMaterial& m = in[i].mat;
        const float head[9] = { c.x, c.y, c.z, m.albedo.r, m.albedo.g, m.albedo.b, m.ao, m.metallic, m.roughness };
        o[H] = (uint32_t)n;
        for (int k = 0; k < 9; ++k) o[H + 1 + k] = fb(head[k]);
        for (int l = 0; l < n; ++l) {
            const PropVolumeLevel& L = V.levels[l];
            o[H + 12 + 4 * l]     = (uint32_t)L.dim.x | ((uint32_t)L.dim.y << 8) | ((uint32_t)L.dim.z << 16);
            o[H + 12 + 4 * l + 1] = fb(L.h);
            o[H + 12 + 4 * l + 2] = (uint32_t)o.size();
            for (const PropVoxel& v : L.v) {
                uint8_t b[108] = {};
                for (int k = 0; k < 26; ++k) b[k] = (uint8_t)std::lround(std::clamp(v.a[k], 0.0f, 1.0f) * 255.0f);
                for (int k = 0; k < 3; ++k) b[26 + k] = (uint8_t)std::lround(std::clamp(v.albedo[k] / kPropVolumeAlbedoMax, 0.0f, 1.0f) * 255.0f);
                for (int k = 0; k < 78; ++k) b[29 + k] = (uint8_t)(int8_t)std::lround(std::clamp(v.nrm[(size_t)k / 3][k % 3], -1.0f, 1.0f) * 127.0f);
                b[107] = v.w > 0.0f ? 1 : 0;   // hay superficie
                uint32_t w[27]; std::memcpy(w, b, 108);
                o.insert(o.end(), w, w + 27);
            }
        }
    }
    return o;
}

} // namespace Haruka::World::Props
