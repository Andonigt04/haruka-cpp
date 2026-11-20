/**
 * @file Environment.h
 * @brief EL ENTORNO FÍSICO, UNO: gravedad, suelo y viento, para TODOS los solvers.
 *
 * Andoni, 2026-10-23: "api de fisicas (unica) ... no tienen mas de una verdad ... la unicas
 * diferencias de fisicas para ahorrar seria rigidbody y softbody y fluidos ... lo demas deberia de
 * ser igual". Los rígidos (Jolt), las telas (XPBD) y los líquidos se distinguen por CÓMO resuelven,
 * no por qué mundo ven.
 *
 * ⚠️ Antes cada tela traía su gravedad (un lambda de 9,81 hacia el centro, no la suma N-cuerpos que
 * mueve a los rígidos), su suelo (`getTerrainHeightAt` por partícula y subpaso, o una esfera a la
 * cota de debajo) y su viento (un `WindField` propio). Tres mundos para la misma tela.
 *
 * Lo implementa `PhysicsEngine`. Sin GL: lo usa también el servidor.
 */
#pragma once

#include <glm/glm.hpp>

namespace Haruka::Physics {

class IEnvironment {
public:
    virtual ~IEnvironment() = default;

    /** @brief Aceleración de la gravedad en `worldPos` (m/s², mundo). La MISMA ley que integra Jolt. */
    virtual glm::dvec3 gravityAt(const glm::dvec3& worldPos) const = 0;

    /** @brief EL SUELO bajo `worldPos` como una ESFERA local: el centro del cuerpo que domina ahí y el
     *  radio de su superficie bajo el punto (radio de referencia + cota del terreno, la misma función
     *  con la que se construye el suelo de Jolt). Vale para todo lo que ocupe una región pequeña frente
     *  al relieve: dentro de ella el suelo cuenta como esa esfera. false = aquí no hay suelo. */
    virtual bool groundSphereAt(const glm::dvec3& worldPos, glm::dvec3& outCenter, double& outRadius) const = 0;

    /** @brief ¿Algún viento LOCAL (zonas) toca la esfera (`center`, `radius`)? Para saltarse la
     *  consulta por partícula donde no sopla nada, que es casi siempre. */
    virtual bool windNear(const glm::dvec3& center, double radius) const = 0;
    /** @brief Aceleración del viento local en `worldPos` (m/s²); cero fuera de toda zona. */
    virtual glm::vec3 windAt(const glm::dvec3& worldPos) const = 0;

    /** @brief LA ROTACIÓN DEL MARCO (rad/s, mundo): la física vive en el marco del planeta, que gira (`SkyEphemeris`).
     *  Todo lo que se mueve en él siente Coriolis, `coriolis(v)` = −2·Ω×v (15-11, Andoni "pon coriolis"). La centrífuga
     *  (Ω×(Ω×r), ≤ 0,034 m/s² en el ecuador) no se añade aparte: va dentro de lo que se toma por gravedad. Cero = marco
     *  quieto (pruebas). */
    virtual glm::dvec3 frameRotation() const { return glm::dvec3(0.0); }
    /** @brief Aceleración de Coriolis de algo que se mueve a `v` (m/s, en el marco): −2·Ω×v. */
    glm::dvec3 coriolis(const glm::dvec3& v) const { return -2.0 * glm::cross(frameRotation(), v); }
};

} // namespace Haruka::Physics
