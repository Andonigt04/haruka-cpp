#pragma once
/**
 * @file WindSway.h
 * @brief EL VIENTO SOBRE LA VEGETACIÓN: cuánto se dobla cada planta y hacia dónde, con RACHAS que recorren el campo a la
 *        velocidad del viento. Gemelo de `assets/shaders/lib/wind_sway.glsl` (lo aplica `prop_inst.vert` a todo lo que
 *        se dibuja como prop: árboles, arbustos, la cubierta del suelo).
 *
 * ── POR QUÉ ASÍ ──────────────────────────────────────────────────────────────────────────────────────────────
 * El balanceo de antes se calculaba en el espacio LOCAL del prototipo (antes de girar la instancia) con el viento del
 * MUNDO: cada planta, con su giro aleatorio, se doblaba hacia un sitio distinto. Y su fase salía de la posición relativa
 * al origen de las instancias, que en la cubierta es la cámara: al andar, la hierba temblaba. Aquí todo va en el MUNDO:
 *   · se dobla hacia donde sopla (el viento proyectado en el plano del suelo de la planta);
 *   · la fuerza sigue un campo de RACHAS anclado al mundo que viaja con el viento: ondas que cruzan la pradera;
 *   · un aleteo lateral pequeño, con fase del mundo.
 *
 * ── ANCLADO AL MUNDO SIN PERDER PRECISIÓN ────────────────────────────────────────────────────────────────────
 * A radio terrestre un `float` no distingue centímetros. La CPU calcula en doble, una vez por frame, dónde cae la cámara
 * en el campo de rachas (a lo largo del viento, menos lo que ha avanzado: `−v·t`; y de lado), MÓDULO `kGustPeriodM`; la
 * GPU solo suma lo relativo a la cámara. Todas las longitudes de onda dividen a `kGustPeriodM`, así que el salto del
 * módulo no se ve: dos cámaras distintas ven la misma planta igual (`wind_sway_camera_free`).
 */
#include <cmath>
#include <glm/glm.hpp>

namespace Haruka::World::Props {

constexpr double kGustPeriodM = 512.0;   ///< periodo del campo de rachas (m): todas sus ondas lo dividen

/// Lo que la GPU recibe por frame (PropParams: `wind`, `gustDir`, `gustSide`).
struct WindFrame {
    glm::vec3 wind{0.0f};        ///< viento del clima (mundo, m/s)
    glm::vec3 dir{1.0f, 0.0f, 0.0f};   ///< hacia dónde sopla (unitario; en calma, uno fijo del plano del suelo)
    glm::vec3 side{0.0f, 0.0f, 1.0f};  ///< perpendicular, en el plano del suelo de la cámara
    float     offAlong = 0.0f;   ///< posición de la cámara en el campo, a lo largo del viento − v·t, módulo el periodo
    float     offSide  = 0.0f;   ///< ídem, de lado
};

/// El marco del viento de un frame. `up` = vertical en la cámara; `timeS` = el reloj del balanceo.
inline WindFrame windFrame(const glm::vec3& wind, const glm::dvec3& camWorld, const glm::dvec3& up, double timeS) {
    WindFrame w;
    w.wind = wind;
    const glm::dvec3 u = glm::normalize(up);
    glm::dvec3 d = glm::dvec3(wind) - u * glm::dot(glm::dvec3(wind), u);
    const double sp = glm::length(glm::dvec3(wind));
    if (glm::length(d) < 1e-3) {   // calma (o viento vertical): una dirección fija del plano del suelo
        d = glm::cross(u, std::abs(u.z) < 0.9 ? glm::dvec3(0, 0, 1) : glm::dvec3(1, 0, 0));
    }
    d = glm::normalize(d);
    const glm::dvec3 s = glm::normalize(glm::cross(u, d));
    auto wrap = [](double x) { const double m = std::fmod(x, kGustPeriodM); return m < 0.0 ? m + kGustPeriodM : m; };
    w.dir = glm::vec3(d); w.side = glm::vec3(s);
    w.offAlong = (float)wrap(glm::dot(camWorld, d) - sp * timeS);
    w.offSide  = (float)wrap(glm::dot(camWorld, s));
    return w;
}

/// La fuerza de la racha [0,1; ~0,1..1] en la raíz de una planta (`rootRel` = relativa a la cámara).
inline float windGust(const WindFrame& w, const glm::vec3& rootRel) {
    const float K = 6.28318530718f / (float)kGustPeriodM;
    const float a = glm::dot(rootRel, w.dir) + w.offAlong;
    const float s = glm::dot(rootRel, w.side) + w.offSide;
    return 0.55f + 0.25f * std::sin(K * 16.0f * a + 0.6f * std::sin(K * 7.0f * s))
                 + 0.20f * std::sin(K * 40.0f * a + K * 8.0f * s);
}

/** @brief Cuánto se desplaza un punto de una planta (m, mundo). `up` = vertical de la planta, `hM` = altura del punto
 *  sobre su pie en metros (el pie no se mueve), `timeS` = el reloj del balanceo. */
inline glm::vec3 windSway(const WindFrame& w, const glm::vec3& rootRel, const glm::vec3& up, float hM, float timeS) {
    const float K = 6.28318530718f / (float)kGustPeriodM;
    const float wspd = glm::clamp(glm::length(w.wind) / 12.0f, 0.15f, 1.6f);   // 12 m/s ≈ ondeo pleno
    const float g = windGust(w, rootRel);
    const float a = glm::dot(rootRel, w.dir) + w.offAlong;
    const float s = glm::dot(rootRel, w.side) + w.offSide;
    const float flutter = std::sin(6.0f * timeS + K * 97.0f * a + K * 61.0f * s);
    glm::vec3 dh = w.dir - up * glm::dot(w.dir, up);
    dh = glm::dot(dh, dh) > 1e-6f ? glm::normalize(dh) : w.side;
    const glm::vec3 sh = glm::cross(up, dh);
    return hM * wspd * (dh * (0.04f + 0.08f * g) + sh * (0.025f * flutter));
}

} // namespace Haruka::World::Props
