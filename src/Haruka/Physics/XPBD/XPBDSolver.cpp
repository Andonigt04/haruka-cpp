#include "XPBDSolver.h"
#include <algorithm>
#include <cmath>

namespace Haruka::Physics::XPBD {

void XPBDSolver::step(float dt) {
    if (dt <= 0.0f || particles.count() == 0) return;
    // Clamp dt so a frame hitch can't explode the sim.
    dt = std::min(dt, 1.0f / 30.0f);

    const int   n = std::max(1, substeps);
    const float h = dt / float(n);
    const float invH = 1.0f / h;
    const float h2 = h * h;

    sampleEnvironment();
    for (auto& c : attachments) c.force = glm::vec3(0.0f);
    for (int s = 0; s < n; ++s) {
        if (preSubstep) preSubstep(*this, h);
        // El hueso, donde está en ESTE subpaso: del final del frame hacia atrás con su velocidad.
        const float back = float(n - 1 - s) * h;
        for (auto& c : attachments) c.subTarget = c.target - c.targetVel * back;
        predict(h);
        // Reset Lagrange multipliers each substep (XPBD).
        for (auto& c : distanceConstraints) c.lambda = 0.0f;
        for (auto& c : volumeConstraints)   c.lambda = 0.0f;
        for (auto& c : attachments)         c.lambda = 0.0f;
        solveConstraints(h2);
        if (postSolve) postSolve(*this, s);
        collide();
        updateVelocity(invH);
        if (attachDampingRate > 0.0f) dampAttached(h);
    }
    // La reacción de cada enganche, MEDIA del paso: la del último subpaso sola es ruido.
    for (auto& c : attachments) c.force /= float(n);
}

void XPBDSolver::dampAttached(float h) {
    const int np = particles.count();
    if ((int)m_attachOf.size() != np) {
        m_attachOf.assign(np, -1);
        for (size_t i = 0; i < attachments.size(); ++i)
            if (attachments[i].p >= 0 && attachments[i].p < np) m_attachOf[attachments[i].p] = (int)i;
    }
    const float kSolver = std::exp(-attachDampingRate * h);
    for (int i = 0; i < np; ++i) {
        const int a = m_attachOf[i];
        if (a < 0 || particles.inverseMass[i] == 0.0f) continue;
        const float r = attachments[a].dampingRate;
        const float k = r < 0.0f ? kSolver : std::exp(-r * h);
        const glm::vec3 tv = attachments[a].targetVel;
        particles.velocity[i] = tv + (particles.velocity[i] - tv) * k;
    }
}

void XPBDSolver::sampleEnvironment() {
    m_env = StepEnv{};
    m_env.gravity = gravity;
    if (!environment) return;
    const int n = particles.count();
    // El centro y el radio envolvente de la tela, en local (floats pequeños).
    glm::vec3 c(0.0f);
    for (int i = 0; i < n; ++i) c += particles.position[i];
    c /= float(n);
    float r2 = 0.0f;
    for (int i = 0; i < n; ++i) { const glm::vec3 d = particles.position[i] - c; r2 = std::max(r2, glm::dot(d, d)); }
    const glm::dvec3 cw = particles.origin + glm::dvec3(c);
    if (!std::isfinite(cw.x + cw.y + cw.z)) return;   // una partícula rota no llega al mundo
    m_env.gravity = glm::vec3(environment->gravityAt(cw));
    m_env.wind    = environment->windNear(cw, std::sqrt((double)r2));
    m_env.ground  = collideGround && environment->groundSphereAt(cw, m_env.groundCenter, m_env.groundRadius);
}

void XPBDSolver::predict(float h) {
    const int n = particles.count();
    for (int i = 0; i < n; ++i) {
        if (particles.inverseMass[i] == 0.0f) {
            particles.prevPosition[i] = particles.position[i];
            continue;
        }
        glm::vec3 a = m_env.gravity;
        // Viento LOCAL: solo se consulta por partícula si alguna zona toca la tela.
        if (m_env.wind) a += environment->windAt(particles.worldPos(i));
        if (i < (int)externalForce.size()) a += externalForce[i] * particles.inverseMass[i];
        particles.velocity[i] += a * h;
        particles.prevPosition[i] = particles.position[i];
        particles.position[i]    += particles.velocity[i] * h;
    }
}

void XPBDSolver::solveConstraints(float h2) {
    // One Gauss-Seidel pass per substep (substepping replaces iteration count).
    for (auto& c : distanceConstraints) c.project(particles, h2);
    for (auto& c : volumeConstraints)   c.project(particles, h2);
    for (auto& c : attachments)         c.project(particles, h2);
}

void XPBDSolver::collide() {
    if (!m_env.ground) return;
    const int n = particles.count();
    for (int i = 0; i < n; ++i) {
        if (particles.inverseMass[i] == 0.0f) continue;
        // En DOBLE: el centro del planeta está a 6e6 m y en float eso es medio metro.
        const glm::dvec3 d = particles.worldPos(i) - m_env.groundCenter;
        const double l = glm::length(d);
        if (!(l > 1e-6)) continue;
        const glm::dvec3 nrm = d / l;
        // Signed distance above the surface along the outward normal.
        const double sd = l - m_env.groundRadius;
        if (sd < 0.0) {
            // Push back onto the surface (local frame).
            glm::vec3 corr = glm::vec3(nrm * (-sd));
            particles.position[i] += corr;
            // Kill into-surface velocity component (simple friction-free bounce-less).
            glm::vec3 ln = glm::vec3(nrm);
            float vn = glm::dot(particles.velocity[i], ln);
            if (vn < 0.0f) particles.velocity[i] -= vn * ln;
        }
    }
}

void XPBDSolver::updateVelocity(float invH) {
    const int n = particles.count();
    const float damp = 1.0f - glm::clamp(damping, 0.0f, 1.0f);
    for (int i = 0; i < n; ++i) {
        if (particles.inverseMass[i] == 0.0f) { particles.velocity[i] = glm::vec3(0.0f); continue; }
        particles.velocity[i] = (particles.position[i] - particles.prevPosition[i]) * invH * damp;
    }
}

} // namespace Haruka::Physics::XPBD
