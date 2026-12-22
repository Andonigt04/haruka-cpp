#pragma once
/**
 * @file PlantBend.h
 * @brief LO QUE PISA EL SUELO DOBLA LO QUE CRECE EN ÉL, con UNA física para todo: hierba, arbusto, árbol o cactus.
 *        Gemelo GLSL: `assets/shaders/lib/plant_bend.glsl` (lo fija el test `PlantBendParity`).
 *
 * ── QUIÉN EMPUJA (`groundPushFromBody`) ─────────────────────────────────────────────────────────────────────────
 * Cualquier cuerpo de la física que toque el suelo: un personaje, una criatura, una rueda, una piedra. Empuja con su
 * PESO (masa × la gravedad de verdad en ese punto, no 9,81 escrito a mano) sobre su huella, hacia donde va. Nadie se
 * registra como "pisador": basta con ser un cuerpo y estar en el suelo.
 *
 * ── CUÁNTO SE DOBLA (`plantBendFraction`) ───────────────────────────────────────────────────────────────────────
 * Cada planta es una VIGA EN VOLADIZO (Euler-Bernoulli) con carga en la punta: δ = F·H³ / (3·E·I), I = π·r⁴/4.
 * Relativa a su altura:  b = δ/H = 4·F·H² / (3π·E·r⁴).  La altura H y el radio r del tallo o tronco son los del
 * MODELO (`PropTreeParams`, ya escalados por la instancia) y E el módulo de su material. Nada distingue hierba de
 * árbol: con 800 N (una persona) un tallo de 0,3 m y 5 mm de radio sale tumbado; un arbusto de 1,6 m y tronco de
 * 0,12 m se mueve 4·10⁻⁴; un árbol de 9 m nada. Un camión de 10 t ya dobla el arbusto. Lo que no es una planta (roca,
 * casa) tiene E = 0: rígido.
 *
 * ── LA FORMA (`plantBendSlope`) ─────────────────────────────────────────────────────────────────────────────────
 * La pendiente de la viga a la altura s = y/H: θ(s) = θtip·(2s − s²), con θtip = 1,5·b en pequeño (pendiente de la
 * punta = F·H²/(2EI)). Se satura suave en ~83° (una brizna tumbada no atraviesa el suelo). Cada vértice GIRA alrededor
 * de la raíz con la pendiente de su altura: conserva la longitud (no estira la planta).
 *
 * ── LA MEMORIA ──────────────────────────────────────────────────────────────────────────────────────────────────
 * El campo (`Renderer::GroundField`, canal rg) guarda la FUERZA en kN y la olvida exponencialmente. Sale solo, sin
 * regla aparte, que la hierba tumbada tarde en levantarse (necesita que la fuerza baje de ~16 N) y que lo rígido
 * vuelva enseguida.
 */
#include <algorithm>
#include <cmath>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Haruka::World::Props {

/// Saturación del giro en la punta (rad, ~83°).
inline constexpr float kPlantBendMaxRad = 1.45f;
/// Hasta dónde un cuerpo "toca" el suelo (m entre su punto más bajo y el terreno). Más alto no pisa nada.
inline constexpr double kGroundTouchM = 0.30;

/** @brief b = δ/H de una viga en voladizo de altura `hM`, radio `rM` y módulo `ePa` con `forceN` en la punta.
 *  0 si es rígida (E ≤ 0) o no hay fuerza. */
inline float plantBendFraction(float forceN, float hM, float rM, float ePa) {
    if (!(ePa > 0.0f) || !(forceN > 0.0f) || !(hM > 0.0f) || !(rM > 0.0f)) return 0.0f;
    const double r2 = (double)rM * rM;
    return (float)(4.0 * forceN * (double)hM * hM / (3.0 * 3.14159265358979323846 * ePa * r2 * r2));
}

/// Giro de la PUNTA (rad): 1,5·b en pequeño, saturado suave en `kPlantBendMaxRad`.
inline float plantTipAngle(float b) {
    return kPlantBendMaxRad * std::tanh(1.5f * b / kPlantBendMaxRad);
}

/// Pendiente a la fracción de altura `s` (0 = raíz, 1 = punta): θtip·(2s − s²).
inline float plantBendSlope(float tipRad, float s) {
    s = std::clamp(s, 0.0f, 1.0f);
    return tipRad * (2.0f * s - s * s);
}

/** @brief Dónde acaba un punto de la planta (`p`, relativo a lo que sea, igual que `root`) empujada hacia `pushDir`
 *  (unitario, en el suelo) con `forceN`. `up` = el eje de la planta. Igual que `harukaPlantBend` en GLSL. */
inline glm::vec3 plantBend(const glm::vec3& p, const glm::vec3& root, const glm::vec3& up, const glm::vec3& pushDir,
                           float forceN, float hM, float rM, float ePa) {
    const float b = plantBendFraction(forceN, hM, rM, ePa);
    if (b <= 1e-6f) return p;
    const glm::vec3 axis = glm::cross(up, pushDir);
    const float al = glm::length(axis);
    if (al < 1e-5f) return p;
    const glm::vec3 local = p - root;
    const float phi = plantBendSlope(plantTipAngle(b), glm::dot(local, up) / hM);
    // Rodrigues: giro de `phi` alrededor de `axis` (de `up` hacia `pushDir`).
    const glm::vec3 k = axis / al;
    const float c = std::cos(phi), s = std::sin(phi);
    return root + local * c + glm::cross(k, local) * s + k * (glm::dot(k, local) * (1.0f - c));
}

/// Lo que un cuerpo deja en el campo este frame.
struct GroundPush {
    glm::dvec3 pos{0.0};      ///< su punto más bajo (mundo)
    float      radiusM = 0;   ///< su huella
    glm::vec3  velocity{0};   ///< hacia dónde va (mundo; el campo se queda con lo tangente)
    float      forceN = 0;    ///< su peso sobre el suelo
};

/** @brief ¿Pisa? Un cuerpo cualquiera: forma (`shape` 0 esfera, 1 caja, 2 compuesto con su envolvente), `radius`
 *  envolvente (o altura del centro sobre el pie si es personaje), `halfExtents`, giro, masa, velocidad. `up` = la
 *  vertical, `groundAltM` = altura del terreno bajo él y `altOf(p)` la altitud de un punto (misma referencia),
 *  `gravity` = |g| en ese punto. Devuelve false si está en el aire o no pesa. */
template <class AltOf>
inline bool groundPushFromBody(int shape, bool isCharacter, double radius, double characterRadius,
                               const glm::dvec3& halfExtents, const glm::dquat& orientation,
                               const glm::dvec3& position, const glm::dvec3& velocity, double mass,
                               const glm::dvec3& up, double gravity, double groundAltM, AltOf altOf,
                               GroundPush& out) {
    if (!(mass > 0.0) || !(gravity > 0.0) || !(radius > 0.0)) return false;
    double extUp = radius, footR = 0.5 * radius;
    if (isCharacter) {
        footR = characterRadius > 0.0 ? characterRadius : 0.35;
    } else if (shape != 0) {
        const glm::dmat3 R = glm::mat3_cast(orientation);
        // Medio-alto a lo largo de la vertical y huella (círculo de la misma área que el rectángulo en planta).
        extUp = 0.0;
        for (int i = 0; i < 3; ++i) extUp += std::abs(glm::dot(R[i], up)) * halfExtents[i];
        const glm::dvec3 e = glm::normalize(glm::cross(up, std::abs(up.y) < 0.99 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
        const glm::dvec3 n = glm::cross(up, e);
        double ee = 0.0, nn = 0.0;
        for (int i = 0; i < 3; ++i) { ee += std::abs(glm::dot(R[i], e)) * halfExtents[i]; nn += std::abs(glm::dot(R[i], n)) * halfExtents[i]; }
        footR = std::sqrt(4.0 * ee * nn / 3.14159265358979323846);
    }
    const glm::dvec3 bottom = position - up * extUp;
    const double gap = altOf(bottom) - groundAltM;
    if (gap > kGroundTouchM) return false;
    const double touch = std::clamp(1.0 - gap / kGroundTouchM, 0.0, 1.0);
    out.pos = bottom;
    out.radiusM = (float)std::max(footR, 0.05);
    out.velocity = glm::vec3(velocity - up * glm::dot(velocity, up));
    out.forceN = (float)(mass * gravity * touch);
    return out.forceN > 0.0f;
}

} // namespace Haruka::World::Props
