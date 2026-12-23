#pragma once
/**
 * @file PxLod.h
 * @brief LA LEY DE DETALLE POR PÍXELES para cualquier cosa FINA y repetida (hierba, cables, pelo,
 *        ramitas, piedrecillas): cuántos elementos se quedan a una distancia, decidido por TAMAÑO EN
 *        PANTALLA, no por metros. GL-free; gemelo EXACTO de `assets/shaders/lib/px_lod.glsl`.
 *
 * ── POR QUÉ NO HAY RADIOS ────────────────────────────────────────────────────────────────────────
 *
 * "Ralear desde 8 m hasta el 10 % a los 60 m" son dos metros fijos que valen para un monitor, una GPU
 * y un FOV. El motor decide el detalle por TAMAÑO EN PANTALLA y deja que un controlador por ms mueva
 * el umbral (props: `m_propDetail`; terreno: `errorPx`; aquí: `LoadController`). La única entrada es
 * `thrPx`, la anchura mínima en píxeles que se admite para un elemento.
 *
 * ── LA LEY ───────────────────────────────────────────────────────────────────────────────────────
 *
 * Un elemento de anchura `w` a distancia `d` mide `w·focalPx/d` píxeles. Mientras mida ≥ `thrPx` se
 * dibujan TODOS (hasta `pxFullM`). Más lejos quedan menos y los que quedan se ENSANCHAN `d/full`, así que cada uno sigue
 * midiendo `thrPx`. Hasta `pxWholeM` el conjunto tapa lo mismo que entero; de ahí en adelante tapa `whole/d`: LO QUE FALTA
 * LO PINTA EL TERRENO del color de las matas (`FarCover.h`), y las que siguen le dan bulto y perfil. Por eso llegan lejos
 * casi gratis: los elementos crecen con el LOGARITMO de la distancia. (Hasta el 23-12 se mantenía la cobertura entera y se
 * cortaba a 3,5 × full: todo el gasto se iba en eso y las matas acababan a 60 m, midiendo aún 5 px de alto.)
 *
 * EL FINAL no es un mando ni depende de los ms: es donde un elemento de altura `tallM` mide `kPxMinTall` píxeles y ya no se
 * distingue del suelo pintado. El controlador solo mueve CUÁNTOS hay, nunca dónde acaban.
 *
 * Los que se quedan son un PREFIJO del orden del grupo (rango = k + un azar propio del grupo, para que con menos de uno por
 * grupo falten grupos sueltos y no todos a la vez): si el umbral baja, los que había siguen y entran otros. Sin parpadeo.
 */
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Haruka::World::Props {

struct PxLod {
    float focalPx  = 935.0f;   ///< píxeles por radián en el centro: (alto/2) / tan(fovY/2)
    float widthM   = 0.018f;   ///< anchura media del elemento (m); 0.018 = una brizna
    float thrPx    = 1.0f;     ///< anchura mínima admitida en pantalla (px): el mando del detalle
    float tallM    = 0.27f;    ///< altura del elemento (m): de ella sale hasta dónde llegan
};
constexpr float kPxWhole   = 1.75f;   ///< hasta cuántas veces `pxFullM` se tapa lo mismo que con todos
constexpr float kPxMinTall = 1.5f;    ///< alto en pantalla (px) en que un elemento deja de distinguirse

/// Distancia a la que un elemento sin ensanchar mide `thrPx` (m). Dentro, todos.
inline float pxFullM(const PxLod& L) {
    return L.widthM * L.focalPx / std::max(L.thrPx, 1e-3f);
}
/// Hasta aquí (m) el conjunto tapa lo mismo que entero; más lejos, el terreno pone lo que falta.
inline float pxWholeM(const PxLod& L) { return kPxWhole * pxFullM(L); }
/// Donde acaba el conjunto (m).
inline float pxReachM(const PxLod& L) { return std::max(L.tallM * L.focalPx / kPxMinTall, 1.5f * pxWholeM(L)); }

/// Ensanche del elemento a distancia `d` (1 = el de siempre).
inline float pxWiden(const PxLod& L, float d) { return std::max(d / pxFullM(L), 1.0f); }
/// OPACIDAD del final: 1 hasta el 70 % del alcance, 0 en el alcance. smoothstep a mano, como el GLSL.
inline float pxFade(const PxLod& L, float d) {
    const float reach = pxReachM(L), t = std::clamp((d - reach) / (-0.3f * reach), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
/// CUÁNTO TAPA el conjunto a distancia `d` frente a estar entero (0..1), fundido incluido. No crece con `d`.
inline float pxCover(const PxLod& L, float d) { return std::min(1.0f, pxWholeM(L) / std::max(d, 1e-3f)) * pxFade(L, d); }
/// Holgura donde empieza el raleo (1,18 cerca → 1 con el elemento ensanchado 1,3): cerca están TODOS enteros y el corte entra
/// ya con su fundido. Sin ella el fundido nacía con ancho cero y a `pxFullM` las matas entraban de golpe.
inline float pxSlack(const PxLod& L, float d) { return 1.0f + 0.18f * std::clamp((1.3f - pxWiden(L, d)) / 0.3f, 0.0f, 1.0f); }
/// Cuántos elementos de `perGroup` tocan a distancia `d` (puede ser menos de uno).
inline float pxCount(const PxLod& L, uint32_t perGroup, float d) {
    return (float)perGroup * std::min(1.0f, pxWholeM(L) / std::max(d, 1e-3f)) / pxWiden(L, d) * pxSlack(L, d);
}
/// OPACIDAD del elemento de rango `rank` (= k + azar del grupo, 0..perGroup) a distancia `d`. ⚠️ NINGUNO DESAPARECE DE GOLPE: los
/// que sobran se transparentan (±15 % alrededor del corte, media intacta) y el final también.
inline float pxAlpha(const PxLod& L, uint32_t perGroup, float rank, float d) {
    const float n = pxCount(L, perGroup, d);
    return std::clamp(0.5f + (n - rank) / (0.3f * n), 0.0f, 1.0f) * pxFade(L, d);
}
/// Cuántos elementos de un grupo de `perGroup` lanza la CPU si su punto más cercano está a `dNear`.
/// Cota superior de lo que el shader se queda en cualquier punto del grupo (la cuenta no crece con d).
inline uint32_t pxGroupThreads(const PxLod& L, uint32_t perGroup, float dNear) {
    const float d = std::max(dNear, 0.0f);
    if (d >= pxReachM(L)) return 0u;
    return (uint32_t)std::min((double)perGroup, std::ceil(1.15 * (double)pxCount(L, perGroup, d)));
}

/// El detalle del controlador (0..1) → umbral en píxeles: geométrico entre `thrMax` (detalle 0,
/// corto y basto) y `thrMin` (detalle 1, largo y fino). Geométrico porque la cuenta de elementos va
/// como 1/thr²: un paso del controlador cambia el coste en la misma proporción en todo el recorrido.
inline float pxThrPx(float detail, float thrMin, float thrMax) {
    const float t = std::clamp(detail, 0.0f, 1.0f);
    return thrMax * std::pow(thrMin / thrMax, t);
}

} // namespace Haruka::World::Props
