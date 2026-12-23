#pragma once
/**
 * @file TerrainRelief.h
 * @brief EL RELIEVE DIBUJADO: crestas, valles y cortados puestos a mano sobre el terreno, y la forma de roca que toman.
 *
 *     altura del suelo = plataformas( RELIEVE( bake(dir) + detalle(dir) ) )
 *
 * El mapa de alturas tiene un punto cada ~5 km y el detalle es el mismo ruido suave en todo el planeta: de ahí no sale una
 * montaña. Quien diseña el mundo traza LÍNEAS (dónde va la cresta y a qué cota, por dónde baja el valle, dónde se corta el
 * terreno y cuánto cae) y aquí se convierten en suelo:
 *   · CRESTA (`Ridge`): el suelo sube hacia la cota de la línea, con el pie a `widthM`. Lo que sube decide cuánta roca hay:
 *     espolones y barrancos (ruido con cresta, cada octava solo donde la anterior ya es alta: los valles quedan lisos) y
 *     paredes en escalones. Varias crestas: manda la que más levanta, y entre dos queda el valle.
 *   · VALLE (`Valley`): baja hasta la cota de la línea, con fondo llano (nunca sube).
 *   · CORTADO (`Cliff`): a la DERECHA de la línea (según se traza) el suelo cae `heightA/B` metros casi a plomo y recupera su
 *     cota a `widthM`. A la izquierda no cambia nada.
 * Donde no llega ninguna línea el terreno es, bit a bit, el de antes.
 *
 * ⚠️ GEMELO de `lib/terrain_relief.glsl`: mismas operaciones, mismo orden y sobre los MISMOS floats (los empaqueta
 * `TerrainPads`, así que llega solo a quien ya leía las plataformas: nodos, agua, física, siembra, servidor). GL-free.
 */
#include "Haruka/World/Terrain/TerrainDetail.h"   // detailNoise, octaveWeight
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Haruka::World::Terrain {

enum class ReliefKind : uint32_t { Ridge = 0, Valley = 1, Cliff = 2 };

/// Un TRAMO recto de una línea de relieve (una línea de n puntos son n−1 tramos seguidos).
struct ReliefStroke {
    ReliefKind kind = ReliefKind::Ridge;
    glm::dvec3 center{ 0.0, 1.0, 0.0 };   ///< dirección unitaria del medio del tramo
    glm::dvec3 east{ 1.0, 0.0, 0.0 }, north{ 0.0, 0.0, 1.0 };   ///< su plano tangente (`tangentFrame`)
    glm::dvec2 a{ 0.0 }, b{ 0.0 };        ///< los extremos en ese plano (m)
    double heightA = 0.0, heightB = 0.0;  ///< cresta y valle: cota (m sobre el mar) · cortado: metros que cae
    double widthM = 1000.0;               ///< hasta dónde llega a cada lado (m)
    double rough = 1.0;                   ///< cresta: cuánta roca (0 = loma lisa · 1 = alta montaña)
    /// Hasta dónde puede cambiar el suelo (m desde la línea), con su deformación: lo usa el índice.
    /// ⚠️ La deformación es un vector de tres ejes: mide hasta √3 veces la de uno (con una sola faltaban tramos en 56 de 4 000 puntos).
    double reachM() const { return widthM + 1.7321 * std::min(widthM * kWarp, kWarpMaxM) + (kind == ReliefKind::Cliff ? 0.35 * std::max(heightA, heightB) : 0.0); }
    static constexpr double kWarp = 0.15; ///< la línea serpentea hasta esta parte de su ancho (a lo sumo `kWarpMaxM`)
    static constexpr double kWarpMaxM = 5000.0;
};

namespace relief {
constexpr int kWords = 24;   ///< chi.xyz · clo.xyz · east.xyz · north.xyz · a.xy · d.xy · 1/|d|² · alturas a, b · ancho · tipo (u) · rugosidad · 0 · 0

inline uint32_t bitsU(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

/// La cuenta en curso de un punto: lo que piden las líneas que lo alcanzan. ⚠️ Gemelo de `HarukaRelief`.
struct State {
    double lift = 0.0, rough = 0.0;          // cresta: metros que levanta la que más, y su rugosidad
    double valleyW = 0.0, valleyH = 0.0;     // valle: el que más manda
    double cliffU2 = 1.0, cliffSide = 0.0, cliffDrop = 0.0;   // cortado: el más cercano A LA MEDIDA DE SU ALCANCE (distancia/ancho, al cuadrado; 1 = no llega ninguno)
};

/// La deformación del dibujo (−1..1 por eje): las líneas no salen rectas. ⚠️ Gemelo de `harukaReliefWarp`.
inline glm::dvec3 warp(const glm::dvec3& p) {
    const glm::dvec3 q = p * (1.0 / 45000.0);
    return glm::dvec3((double)detailNoise(q + glm::dvec3(11.0, 3.0, 7.0)), (double)detailNoise(q + glm::dvec3(5.0, 23.0, 2.0)),
                      (double)detailNoise(q + glm::dvec3(17.0, 9.0, 31.0))) * 2.0 - glm::dvec3(1.0);
}

/// Un tramo sobre la cuenta. `h` = el suelo antes del relieve. ⚠️ Gemelo de `harukaReliefStroke`.
inline void stroke(const float* S, const glm::dvec3& dir, const glm::dvec3& wv, double radiusM, double h, State& st) {
    const double W = (double)S[19];
    double amp = W * ReliefStroke::kWarp;
    if (amp > ReliefStroke::kWarpMaxM) amp = ReliefStroke::kWarpMaxM;
    const glm::dvec3 c((double)S[0] + (double)S[3], (double)S[1] + (double)S[4], (double)S[2] + (double)S[5]);
    const glm::dvec3 q = (dir - c) * radiusM + wv * amp;
    const double lx = q.x * (double)S[6] + q.y * (double)S[7] + q.z * (double)S[8];
    const double ly = q.x * (double)S[9] + q.y * (double)S[10] + q.z * (double)S[11];
    const double px = lx - (double)S[12], py = ly - (double)S[13], dx = (double)S[14], dy = (double)S[15];
    double t = (px * dx + py * dy) * (double)S[16];
    t = t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
    const double ex = px - t * dx, ey = py - t * dy;
    const double d2 = ex * ex + ey * ey;
    const uint32_t kind = bitsU(S[20]);
    const double H = (double)S[17] + ((double)S[18] - (double)S[17]) * t;
    if (kind == 2u) {
        // En un vértice de la línea los dos tramos están a la misma distancia: decide el que lo mira más de frente.
        const double side = (dx * py - dy * px) * std::sqrt((double)S[16]);   // + = a la izquierda
        // ⚠️ En partes de su ancho, no en metros: uno estrecho que no llega aquí no puede quitarle el sitio a uno ancho que sí.
        const double u2 = d2 / (W * W);
        if (u2 >= 1.0) return;
        const bool closer = u2 < st.cliffU2 * (1.0 - 1e-6), same = !closer && u2 <= st.cliffU2 * (1.0 + 1e-6);
        if (closer || (same && std::abs(side) > std::abs(st.cliffSide))) { st.cliffSide = side; st.cliffDrop = H; }
        if (u2 < st.cliffU2) st.cliffU2 = u2;
        return;
    }
    if (d2 >= W * W) return;
    const double u = std::sqrt(d2) / W;
    if (kind == 1u) {
        const double k = 1.0 - u * u, w = k * k * (1.0 + 2.0 * u * u);   // fondo llano, bordes suaves
        if (w > st.valleyW) { st.valleyW = w; st.valleyH = H; }
        return;
    }
    // Ladera ancha y, en el último trozo, el PICO: sin él una sierra de 36 km a cada lado tiene la cumbre a 7 grados, una loma.
    const double a = 1.0 - u, a2 = a * a, a4 = a2 * a2;
    const double lift = (H - h) * a * (0.60 * (1.0 - 0.45 * u) + 0.40 * a4 * a2);
    if (lift > st.lift) { st.lift = lift; st.rough = (double)S[21]; }
}

/// Los espolones: ruido con cresta en `kOct` octavas; cada una pesa lo que la anterior ya sube. 0..1. ⚠️ Gemelo de `harukaReliefSpurs`.
inline float spurs(const glm::dvec3& p, float minFeatureM) {
    double freq = 1.0 / 6500.0, bend = 0.0;   // `bend`: cada octava se tuerce con la anterior (sin esto salen anillos)
    float lambda = 6500.0f, amp = 1.0f, prev = 1.0f, sum = 0.0f, tot = 0.0f;
    for (int k = 0; k < 8; ++k) {
        const float w = octaveWeight(lambda, minFeatureM);
        float n = 0.33f;
        if (w > 0.0f) {
            float r = detailNoise(p * freq + glm::dvec3(3.7 * (double)k + bend, 1.9 * (double)k - bend, 5.3 * (double)k + bend * 0.5)) * 2.0f - 1.0f;
            bend = bend * 0.5 + (double)(r * 0.5f);
            r = 1.0f - (r < 0.0f ? -r : r);
            n = 0.33f + (r * r - 0.33f) * w;
        }
        sum = sum + n * amp * prev;
        tot = tot + amp;
        prev = n * 1.8f; if (prev > 1.0f) prev = 1.0f;
        amp = amp * 0.55f; lambda = lambda * 0.47f; freq = freq * (1.0 / 0.47);
    }
    const float s = sum / tot * 1.35f;
    return s > 1.0f ? 1.0f : s;
}

inline double smooth01(double x) { x = x < 0.0 ? 0.0 : (x > 1.0 ? 1.0 : x); return x * x * (3.0 - 2.0 * x); }

/// El suelo `h` con lo que pidieron las líneas. ⚠️ Gemelo de `harukaReliefFinish`.
inline double finish(const State& st, const glm::dvec3& p, double h, float minFeatureM) {
    double r = h;
    if (st.lift > 0.0) {
        const double sp = (double)spurs(p, minFeatureM);
        r = h + st.lift * ((1.0 - 0.72 * st.rough) + st.rough * 0.95 * sp);
        // PAREDES: donde hay montaña de sobra, a trozos, la ladera se rompe en escalones: pie tendido y pared.
        const double tall = smooth01((st.lift - 250.0) * (1.0 / 500.0)) * st.rough;
        if (tall > 0.0 && minFeatureM < 200.0f) {
            const double where = smooth01(((double)detailNoise(p * (1.0 / 3300.0) + glm::dvec3(41.0, 13.0, 29.0)) - 0.57) * 5.0);
            const double k = 0.5 * tall * where * (double)octaveWeight(400.0f, minFeatureM);
            if (k > 0.0) {
                const double step = 170.0;
                const double wob = ((double)detailNoise(p * (1.0 / 1100.0) + glm::dvec3(7.0, 37.0, 19.0)) - 0.5) * 1.6;   // los estratos no van a nivel
                const double x = r * (1.0 / step) + wob, f = std::floor(x), u = x - f;
                const double g = 0.30 * u + 0.70 * smooth01((u - 0.60) * (1.0 / 0.26));
                r = r + ((f + g - wob) * step - r) * k;
            }
        }
    }
    if (st.valleyW > 0.0 && st.valleyH < r) r = r + (st.valleyH - r) * st.valleyW;
    if (st.cliffU2 < 1.0 && st.cliffDrop > 0.0) {
        const double D = st.cliffDrop;
        const double n1 = (double)detailNoise(p * (1.0 / 700.0) + glm::dvec3(2.0, 47.0, 11.0)) - 0.5;
        const double n2 = (double)detailNoise(p * (1.0 / 95.0) + glm::dvec3(53.0, 4.0, 8.0)) - 0.5;
        const double out = -st.cliffSide + D * (0.5 * n1 + 0.12 * n2);   // metros por delante del borde
        if (out > 0.0) {
            const double wall = 0.78 * smooth01(out / (0.20 * D)) + 0.22 * smooth01(out / (1.3 * D)), back = 1.0 - std::sqrt(st.cliffU2);   // la pared y, al pie, el canchal
            r = r - D * wall * back * back;
        }
    }
    return r;
}
} // namespace relief

} // namespace Haruka::World::Terrain
