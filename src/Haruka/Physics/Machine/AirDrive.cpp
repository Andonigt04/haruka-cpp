#include "Haruka/Physics/Machine/AirDrive.h"

#include "Haruka/Physics/Machine/VehicleDef.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Physics/WorldProvider.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Machine {

namespace {
constexpr double kPi = 3.14159265358979323846;
double clamp1(double x) { return std::clamp(x, -1.0, 1.0); }
}

double fanStaticThrust(double powerW, double areaM2, double rho) {
    if (powerW <= 0.0 || areaM2 <= 0.0) return 0.0;
    return std::cbrt(2.0 * rho * areaM2) * std::pow(powerW, 2.0 / 3.0);
}

AirDrive buildAirDrive(const VehicleDef& v, std::vector<std::string>* issues) {
    AirDrive a;
    auto note = [&](const std::string& s) { if (issues) issues->push_back(s); };
    std::vector<const VehiclePart*> chambers;
    for (const auto& p : v.parts) {
        const EnginePart& e = p.part;
        if (e.kind == "levitation_crystal") {
            Crystal c; c.pos = p.pos; c.liftN = e.dim("liftN", 1.0e4); c.manaW = e.dim("manaW", 2.0e4); c.tau = e.dim("tauS", 0.5);
            a.crystals.push_back(c);
        } else if (e.kind == "ducted_fan") {
            Fan f; f.pos = p.pos; const double d = e.dim("diameter", 1.2); f.area = 0.25 * kPi * d * d; f.tau = e.dim("tauS", 1.5);
            f.pivot = p.pivot; f.side = p.pos.z;
            a.fans.push_back(f);
        } else if (e.kind == "reaction_chamber" && e.dim("fan", -1.0) >= 0.0) chambers.push_back(&p);
        else if (e.kind == "aero_surface") {
            Surface s; s.pos = p.pos;
            // La normal y la cuerda, del giro de la pieza: su +y es la normal, su +x la cuerda (de serie: un ala plana hacia delante).
            s.normal = glm::normalize(p.rot * glm::dvec3(0, 1, 0)); s.chord = glm::normalize(p.rot * glm::dvec3(1, 0, 0));
            s.area = e.dim("area", p.size.x * p.size.z); s.aspect = e.dim("aspect", std::max(p.size.z / std::max(p.size.x, 1e-3), 1.0));
            s.clAlpha = e.dim("clAlpha", 5.5); s.cd0 = e.dim("cd0", 0.02); s.stall = e.dim("stallDeg", 15.0) * kPi / 180.0; s.e = e.dim("e", 0.8);
            s.control = (int)e.dim("control", 0.0); s.maxDefl = e.dim("maxDeflDeg", 20.0) * kPi / 180.0; s.sign = e.dim("sign", 1.0);
            a.surfaces.push_back(s);
        } else if (e.kind == "mana_reservoir") { a.manaCapJ += e.dim("capacityMJ", 500.0) * 1e6; }
        else if (e.kind == "balance_orb") a.orbGain = e.dim("gain", 1.0);
    }
    // Cada cámara mueve su ventilador (dims fan = índice del ventilador): la potencia de la cámara es la del ventilador.
    for (const VehiclePart* c : chambers) {
        const int k = (int)c->part.dim("fan", 0.0);
        if (k >= 0 && k < (int)a.fans.size()) { a.fans[(size_t)k].powerW += c->part.dim("powerW", 3.0e5); a.fans[(size_t)k].manaPerW = c->part.dim("manaPerW", 1.0); }
    }
    for (size_t i = 0; i < a.fans.size(); ++i) if (a.fans[i].powerW <= 0.0) note("ventilador " + std::to_string(i) + " sin camara: no empuja");
    if (!a.crystals.empty() && a.manaCapJ <= 0.0) note("cristales sin deposito de mana: no levitan");
    a.manaJ = a.manaCapJ;
    return a;
}

AirOutput AirDrive::step(double dt, const AirCommand& cmd, const RigidBody& body, const glm::dvec3& com, const IWorldProvider& world,
                         const std::vector<double>& pivAng, const VehicleDef& def) {
    AirOutput out;
    if (dt <= 0.0 || !world.hasActivePlanet()) { m_last = out; return out; }
    const glm::dmat3 R = glm::mat3_cast(body.orientation);
    const glm::dmat3 Rt = glm::transpose(R);
    const glm::dvec3 pc = world.activePlanetCenter();
    const glm::dvec3 upW = glm::normalize(com - pc);
    out.altitude = glm::length(com - pc) - world.activePlanetRadius();
    const double rho = 1.225 * std::exp(-std::max(out.altitude, 0.0) / 8500.0);
    out.density = rho;
    const bool mana = manaJ > 0.0;
    auto vAt = [&](const glm::dvec3& pW) { return body.velocity + glm::cross(body.angularVel, pW - com); };
    glm::dvec3 F(0.0), T(0.0);
    auto apply = [&](const glm::dvec3& fW, const glm::dvec3& pW) { F += fW; T += glm::cross(pW - com, fW); };
    out.airspeed = glm::length(body.velocity);
    out.climb = glm::dot(body.velocity, upW);

    // ── CRISTALES: el colectivo, más lo que reparte el orbe (o el piloto, a mano) ──
    double xMax = 1e-6, zMax = 1e-6;
    for (const auto& c : crystals) { xMax = std::max(xMax, std::abs(c.pos.x)); zMax = std::max(zMax, std::abs(c.pos.z)); }
    const glm::dvec3 ub = Rt * upW;                       // la vertical del mundo, vista desde la nave
    const glm::dvec3 wb = Rt * body.angularVel;           // giro en el marco de la nave: x alabeo (+ ala izq. abajo), z cabeceo (+ morro arriba)
    const bool orb = orbGain > 0.0 && !orbCut;
    double manaW = 0.0;
    for (auto& c : crystals) {
        const double fx = c.pos.x / xMax, fz = c.pos.z / zMax;
        double tgt = cmd.lift;
        if (orb) {
            // El orbe sostiene la actitud pedida (±15° con el mando a fondo): reparte carga hacia donde hay que levantar, y frena el giro.
            const double thC = clamp1(cmd.pitch) * 0.26, phC = -clamp1(cmd.roll) * 0.26;
            const double ePitch = ub.x - std::sin(thC), eRoll = -ub.z - std::sin(phC);   // + = morro demasiado arriba / ala izq. demasiado abajo
            // (giro: + sobre +x es el ala izquierda bajando — se frena levantando la izquierda; + sobre +z, el morro subiendo)
            tgt += orbGain * (-0.9 * ePitch * fx - 0.5 * wb.z * fx + 0.9 * eRoll * fz + 0.5 * wb.x * fz);   // (ζ ≈ 0,8 con cristales de 0,15 s)
        } else {
            tgt += 0.15 * clamp1(cmd.pitch) * fx + 0.15 * clamp1(cmd.roll) * fz;
        }
        tgt = mana ? std::clamp(tgt, 0.0, 1.0) : 0.0;
        c.charge += (tgt - c.charge) * std::min(1.0, dt / std::max(c.tau, 1e-3));
        const glm::dvec3 pW = body.position + R * c.pos;
        const glm::dvec3 fW = R * glm::dvec3(0, 1, 0) * (c.charge * c.liftN);
        apply(fW, pW);
        out.liftCrystals += c.charge * c.liftN;
        manaW += c.charge * c.manaW;
    }

    // ── VENTILADORES: la cámara da potencia; la teoría del momento, empuje; la góndola, la dirección ──
    for (auto& f : fans) {
        const double Pcmd = (cmd.ignition && mana) ? std::clamp(cmd.throttle, 0.0, 1.0) * f.powerW : 0.0;
        f.spool += (Pcmd - f.spool) * std::min(1.0, dt / std::max(f.tau, 1e-3));
        glm::dquat pq(1.0, 0.0, 0.0, 0.0); glm::dvec3 pt(0.0);
        if (f.pivot >= 0) pivotPose(def, pivAng, f.pivot, pq, pt);
        const glm::dvec3 axisB = glm::normalize(pq * glm::dvec3(0, 1, 0));
        const glm::dvec3 pB = pq * f.pos + pt;
        const glm::dvec3 pW = body.position + R * pB, axW = R * axisB;
        // Con aire entrando por delante (velocidad a lo largo del eje), el empuje de la misma potencia baja (el chorro ya iba).
        const double Ts = fanStaticThrust(f.spool, f.area, rho);
        const double vh = std::sqrt(std::max(Ts, 0.0) / (2.0 * rho * f.area) + 1e-9);
        const double Vax = std::max(glm::dot(vAt(pW), axW), 0.0);
        double Tf = Ts / (1.0 + Vax / std::max(vh, 1e-3));
        Tf *= 1.0 + 0.3 * clamp1(cmd.yaw) * (f.side > 0.0 ? 1.0 : f.side < 0.0 ? -1.0 : 0.0);   // guiñada: más de un lado
        f.thrust = Tf;
        apply(axW * Tf, pW);
        out.thrust += Tf;
        manaW += f.spool * f.manaPerW;
    }

    // ── SUPERFICIES: el aire en el punto de cada una ──
    for (auto& s : surfaces) {
        const glm::dvec3 pW = body.position + R * s.pos;
        const glm::dvec3 va = Rt * vAt(pW);                    // velocidad de la superficie respecto al aire, marco de la nave
        if (s.clAlpha <= 0.0) {                                // un cuerpo (fuselaje): solo resistencia, contra el viento entero
            const double V2 = glm::dot(va, va);
            if (V2 < 1e-6) continue;
            const glm::dvec3 Db = -va / std::sqrt(V2) * (0.5 * rho * V2 * s.area * s.cd0);
            s.drag = glm::length(Db); out.drag += s.drag;
            apply(R * Db, pW);
            continue;
        }
        const double Vc = glm::dot(va, s.chord), Vn = glm::dot(va, s.normal);
        const double V2 = Vc * Vc + Vn * Vn;
        if (V2 < 1e-4) { s.alpha = 0.0; s.lift = s.drag = 0.0; continue; }
        double defl = 0.0;
        if (s.control == 1) defl = clamp1(cmd.pitch) * s.maxDefl * s.sign;
        else if (s.control == 2) defl = clamp1(cmd.roll) * s.maxDefl * s.sign;
        else if (s.control == 3) defl = clamp1(cmd.yaw) * s.maxDefl * s.sign;
        const double a = std::atan2(-Vn, std::max(Vc, 1e-3)) + defl;
        s.alpha = a;
        double CL, CD;
        s.stalled = std::abs(a) > s.stall;
        if (!s.stalled) {
            CL = s.clAlpha * a;
            CD = s.cd0 + CL * CL / (kPi * s.e * s.aspect);
        } else {   // PÉRDIDA: la de una placa — se cae la sustentación y se dispara la resistencia
            CL = 0.9 * std::sin(2.0 * a);
            CD = s.cd0 + 1.8 * std::sin(a) * std::sin(a);
        }
        const double q = 0.5 * rho * V2 * s.area;
        const glm::dvec3 wDir = -glm::normalize(Vc * s.chord + Vn * s.normal);   // hacia donde va el aire respecto a la superficie
        glm::dvec3 lDir = s.normal - glm::dot(s.normal, wDir) * wDir;
        lDir = glm::length(lDir) > 1e-9 ? glm::normalize(lDir) : s.normal;
        const glm::dvec3 Fb = lDir * (CL * q) + wDir * (CD * q);
        s.lift = CL * q; s.drag = CD * q;
        out.liftWings += s.lift; out.drag += s.drag;
        apply(R * Fb, pW);
    }

    manaJ = std::max(manaJ - manaW * dt, 0.0);
    out.manaW = manaW;
    out.force = F; out.torque = T;
    m_last = out;
    return out;
}

} // namespace Haruka::Physics::Machine
