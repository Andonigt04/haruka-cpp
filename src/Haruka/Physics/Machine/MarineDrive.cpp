#include "Haruka/Physics/Machine/MarineDrive.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/quaternion.hpp>

#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Physics/WorldProvider.h"

namespace Haruka::Physics::Machine {

namespace {
constexpr double kPi = 3.14159265358979323846;

double heightOf(const IWorldProvider& w, const glm::dvec3& p) {
    return glm::length(p - w.activePlanetCenter()) - w.activePlanetRadius();
}
bool wetAt(const IWorldProvider& w, const glm::dvec3& p) {
    const double h = w.waterSurfaceAt(p);
    return h > IWorldProvider::kNoWater * 0.5 && heightOf(w, p) < h;
}
}

MarineDrive::MarineDrive(const EngineSpec& engine, const ShaftLine& shaft, std::vector<RudderMount> rudders)
    : MarineDrive(std::vector<EngineSpec>{ engine }, shaft, std::move(rudders)) {}

MarineDrive::MarineDrive(const std::vector<EngineSpec>& engines, const ShaftLine& shaft, std::vector<RudderMount> rudders)
    : m_shaft(shaft), m_rudders(std::move(rudders)) {
    for (const auto& e : engines) m_engines.emplace_back(e);
    if (m_engines.empty()) m_engines.emplace_back(EngineSpec{});
    // La hélice y el eje, vistos desde los cigüeñales (/i²), repartidos entre los motores.
    const double i = std::max(m_shaft.gearRatio, 1e-3);
    const double add = (m_shaft.prop.inertia + m_shaft.shaftInertia) / (i * i) / m_engines.size();
    for (auto& e : m_engines) e.specMut().rotatingInertia += add;
}

double MarineDrive::brakePowerW() const {
    double P = 0.0;
    for (const auto& e : m_engines) P += e.readout().brakeTorque * e.omega();
    return P;
}

DriveOutput MarineDrive::step(double dt, const DriveCommand& cmd, const RigidBody& hull, const glm::dvec3& com,
                              const IWorldProvider& world, double rho) {
    DriveOutput out;
    if (!world.hasActivePlanet()) { m_last = out; return out; }
    const glm::dmat3 R = glm::mat3_cast(glm::normalize(hull.orientation));
    auto vAt = [&](const glm::dvec3& p) { return hull.velocity + glm::cross(hull.angularVel, p - com); };
    const glm::dvec3 axis = glm::normalize(R * m_shaft.axisLocal);

    // ── HÉLICE ──
    const glm::dvec3 pp = hull.position + R * m_shaft.propLocal;
    const double Va = glm::dot(vAt(pp) - world.waterVelocityAt(pp), axis);
    // (28-11) LO CORTADO EN SU RED: el inversor sin mando se queda donde estaba; sin cadena hasta la hélice (o sin motor que le llegue),
    // la hélice no recibe par; cada motor, su combustible, su gas y su eje.
    auto cut = [](const std::vector<char>& v, size_t k) { return k < v.size() && v[k]; };
    if (!m_cuts.gear) m_gearHeld = cmd.gear > 0 ? 1 : (cmd.gear < 0 ? -1 : 0);
    int nLinked = 0; size_t first = 0;
    for (size_t k = 0; k < m_engines.size(); ++k) if (!cut(m_cuts.engineLoose, k)) { if (!nLinked) first = k; ++nLinked; }
    const int gear = (m_cuts.shaft || noEngine || nLinked == 0) ? 0 : m_gearHeld;
    const double i = std::max(m_shaft.gearRatio, 1e-3);
    out.propRps = gear * m_engines[first].omega() / (2.0 * kPi) / i;
    out.propWet = wetAt(world, pp);
    if (out.propWet && gear != 0) out.prop = propellerForces(m_shaft.prop, Va, out.propRps, rho);
    else out.prop.slipstream = Va;

    // ── MOTOR por la reductora: ley de hélice local dentro del paso ──
    EngineControl ctl;
    ctl.throttle = std::clamp(cmd.throttle, 0.0, 1.0);
    ctl.ignitionOn = cmd.ignition;
    // El arranque se DESACOPLA cuando el motor ya gira solo: el piñón del motor eléctrico salta
    // (Bendix) y el aire deja de entrar por las válvulas de arranque. Sin esto el acorazado salía
    // disparado a 1100 rpm (el doble de su nominal) con el aire empujando a un motor ya en marcha.
    const EngineSpec& es = engine().spec();
    const double starterCut = es.governorIdleRpm > 0.0 ? 1.2 * es.governorIdleRpm : 400.0;
    ctl.starterTorque = (cmd.starter && engine().rpm() < starterCut) ? m_shaft.starterTorque : 0.0;
    if (m_cuts.starter) ctl.starterTorque = 0.0;
    const double w0 = m_engines[first].omega();
    const double Qeng0 = gear != 0 ? gear * out.prop.torque / (i * m_shaft.gearEff) / std::max(nLinked, 1) : 0.0;
    for (size_t k = 0; k < m_engines.size(); ++k) {
        EngineControl c = ctl;
        if (cut(m_cuts.engineFuel, k)) c.ignitionOn = false;
        if (cut(m_cuts.engineThrottle, k)) c.throttle = 0.0;
        const bool loose = cut(m_cuts.engineLoose, k);
        m_engines[k].step(dt, c, [&](double om) {
            if (loose || w0 < 1.0) return 0.0;   // suelto: no carga la hélice
            const double r = om / w0;
            return Qeng0 * r * std::abs(r);
        });
    }
    if (nLinked > 1) {
        // ENGRANADOS: una sola velocidad (la media pesada por inercia: el momento angular no cambia) — los que siguen unidos al eje.
        double L = 0.0, J = 0.0;
        for (size_t k = 0; k < m_engines.size(); ++k) if (!cut(m_cuts.engineLoose, k)) { L += m_engines[k].spec().rotatingInertia * m_engines[k].omega(); J += m_engines[k].spec().rotatingInertia; }
        for (size_t k = 0; k < m_engines.size(); ++k) if (!cut(m_cuts.engineLoose, k)) m_engines[k].setOmega(L / J);
    }

    // ── FUERZAS sobre el casco ──
    const glm::dvec3 Fp = axis * out.prop.thrust;
    out.force += Fp;
    // −Q alrededor del eje (el sentido de giro avante es +eje): el agua frena la hélice y el casco lo nota.
    out.torque += glm::cross(pp - com, Fp) - axis * out.prop.torque;

    // ── TIMONES en la estela ──
    const double uInd = (out.propWet && gear != 0) ? out.prop.slipstream - Va : 0.0;
    const double Rp = 0.5 * m_shaft.prop.diameterM;
    for (const RudderMount& r : m_rudders) {
        const glm::dvec3 pr = hull.position + R * r.local;
        FoilForce f;
        if (wetAt(world, pr)) {
            const double d = std::max(glm::dot(R * (m_shaft.propLocal - r.local), axis), 0.0);   // por detrás del disco
            const double lat = glm::length((m_shaft.propLocal - r.local) - m_shaft.axisLocal * glm::dot(m_shaft.propLocal - r.local, m_shaft.axisLocal));
            const double inWake = lat < Rp ? 1.0 : 0.0;   // fuera del tubo de la estela no la ve
            const double ud = uInd * (1.0 + d / std::sqrt(d * d + Rp * Rp)) * inWake;
            const glm::dvec3 flow = world.waterVelocityAt(pr) - vAt(pr) - axis * ud;
            const double dl = (r.steered ? std::clamp(m_cuts.rudder ? m_rudderHeld : cmd.rudderDeg, -r.maxDeg, r.maxDeg) : 0.0) * kPi / 180.0;
            const glm::dvec3 span = glm::normalize(R * r.spanLocal);
            const glm::dvec3 chord0 = R * r.chordLocal;
            // Girar la cuerda alrededor de la mecha (Rodrigues).
            const glm::dvec3 chord = chord0 * std::cos(dl) + glm::cross(span, chord0) * std::sin(dl)
                                   + span * glm::dot(span, chord0) * (1.0 - std::cos(dl));
            f = foilForce(r.foil, flow, chord, span, rho);
            out.force += f.force;
            out.torque += glm::cross(pr - com, f.force);
        }
        out.rudders.push_back(f);
    }
    if (!m_cuts.rudder) m_rudderHeld = cmd.rudderDeg;
    m_last = out;
    return out;
}

} // namespace Haruka::Physics::Machine
