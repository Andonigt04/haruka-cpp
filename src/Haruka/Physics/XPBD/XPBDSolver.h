/**
 * @file XPBDSolver.h
 * @brief Substepping XPBD solver (Fase A): the shared base for softbody (Fase B)
 *        and position-based fluids (Fase C).
 *
 * Pipeline per frame:
 *   for each substep:
 *     predict()         — integrate gravity + inertia into a predicted position
 *     solveConstraints()— project distance constraints (compliance α)
 *     collide()         — push particles out of the planet surface
 *     updateVelocity()  — v = (x - xPrev) / dt
 *
 * Substepping (small dt, 1 constraint iteration each) gives stable stiff
 * behaviour without large iteration counts. Reference: Müller, "Detailed Rigid
 * Body Simulation with XPBD" (2020).
 *
 * Runs in the particle's local frame; the world (gravity, ground, wind) comes from
 * the shared `IEnvironment` (Physics/Environment.h), the same one the rigid bodies
 * use, and collision is done in double via ParticleSystem::worldPos, so it works
 * unchanged at planetary scale.
 */
#pragma once

#include "ParticleSystem.h"
#include "Constraints.h"
#include "Haruka/Physics/Environment.h"
#include <glm/glm.hpp>
#include <functional>
#include <vector>

namespace Haruka::Physics::XPBD {

class XPBDSolver {
public:
    /** @brief Gravedad (m/s², marco local) SOLO sin `environment` (tests, demos sin mundo). */
    glm::vec3 gravity{0.0f, -9.81f, 0.0f};
    int       substeps = 8;

    /**
     * @brief EL MUNDO de la tela: gravedad, suelo y viento, los MISMOS que ven los rígidos
     * (`PhysicsEngine` lo implementa). Nulo = `gravity` constante, sin suelo y sin viento.
     *
     * Se evalúa UNA VEZ POR PASO en el centro de la tela, no por partícula y subpaso: en los metros
     * que ocupa una tela la gravedad no cambia (0,02 mm/s² en 100 m) y el suelo cuenta como la esfera
     * de debajo. Medido (900 partículas, 16 subpasos): 1,72 ms/paso con las lambdas por partícula →
     * 1,42 ms con esto (`xpbd_environment`).
     */
    const IEnvironment* environment = nullptr;
    /** @brief Chocar con el suelo del entorno (apagarlo es una prueba, no un modo de juego). */
    bool collideGround = true;

    ParticleSystem particles;
    std::vector<DistanceConstraint> distanceConstraints;
    std::vector<VolumeConstraint>   volumeConstraints;
    std::vector<AttachmentConstraint> attachments;   ///< partículas que siguen a un hueso (ver Constraints.h)
    /// Amortiguamiento de la velocidad RELATIVA al hueso de las partículas enganchadas (1/s): tras cada
    /// subpaso, `v = vHueso + (v − vHueso)·e^(−tasa·h)`. Es lo que hace que una piel se ASIENTE sin
    /// frenar a la criatura entera (el `damping` de arriba frena respecto al mundo).
    float attachDampingRate = 0.0f;
    /// Fuerza externa por partícula (N, marco local), aplicada en cada subpaso. Vacío = ninguna. La
    /// rellena quien la calcule — el aire sobre una membrana — normalmente desde `preSubstep`.
    std::vector<glm::vec3> externalForce;
    /// Se llama al EMPEZAR cada subpaso con su `h`: para fuerzas que dependen del estado y cambian
    /// deprisa (el aire sobre una tela ligera; calculada una vez por frame oscilaría).
    std::function<void(XPBDSolver&, float h)> preSubstep;
    /// Se llama tras resolver las restricciones de cada subpaso, con su índice: para colisiones propias
    /// (la piel de una criatura contra los volúmenes de sus huesos). Quien la ponga decide cada cuántos
    /// subpasos trabaja: con cientos de volúmenes, cada subpaso sería caro.
    std::function<void(XPBDSolver&, int substep)> postSolve;

    /** @brief Velocity damping per second [0..1]; bleeds energy so cloth/jelly settle. */
    float damping = 0.01f;

    /** @brief Advances the simulation by dt seconds. */
    void step(float dt);
    /** @brief Mueve el origen del marco local sin mover nada en el mundo: partículas Y objetivos de
     *  los enganches (con sólo `particles.rebase` los enganches tirarían hacia el sitio viejo). */
    void rebase(const glm::dvec3& newOrigin) {
        const glm::vec3 delta = glm::vec3(particles.origin - newOrigin);
        for (auto& a : attachments) a.target += delta;
        particles.rebase(newOrigin);
    }

private:
    /// El entorno de ESTE paso (ver `environment`), evaluado una vez en `step`.
    struct StepEnv {
        glm::vec3  gravity{0.0f};
        bool       wind = false;     ///< alguna zona de viento toca la tela
        bool       ground = false;
        glm::dvec3 groundCenter{0.0};
        double     groundRadius = 0.0;
    };
    StepEnv m_env;
    void sampleEnvironment();
    void predict(float h);
    void solveConstraints(float h);
    void collide();
    void updateVelocity(float invH);
    void dampAttached(float h);
    std::vector<int> m_attachOf;   ///< partícula → índice de enganche (−1 = libre); se rehace si cambia
};

} // namespace Haruka::Physics::XPBD
