#include "Haruka/Physics/Machine/WheelRig.h"

#include "Haruka/Physics/Machine/VehicleDef.h"
#include "Haruka/Physics/PhysicsEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Haruka::Physics::Machine {

namespace {
// Pasadas del solver en la cadena chasis → mangueta → rueda: 40 de VELOCIDAD (el agarre converge: con las 10 de serie la tractora
// patinaba y no pasaba de 99 km/h); 2 de POSICIÓN, las de serie de Jolt — con 10 costaba un 35 % más (0,141 contra 0,104 ms por paso,
// la tractora, 28-11) sin cambiar nada, y eran las que amplificaban los golpes cuando había dos suelos.
constexpr int kWheelVelSteps = 40, kWheelPosSteps = 2;
const VehiclePart* nearestSpring(const VehicleDef& v, const glm::dvec3& hub) {
    const VehiclePart* best = nullptr; double bd = 1e30;
    for (const auto& p : v.parts)
        if (p.part.kind == "suspension") { const double d = glm::length(p.pos - hub); if (d < bd) { bd = d; best = &p; } }
    return best;
}
}

bool buildWheelRig(const VehicleDef& v, const RoadDrive& drive, PhysicsEngine& phys, const RigidBody& chassis, WheelRig& rig,
                   std::vector<std::string>* issues) {
    rig = WheelRig{};
    auto note = [&](const std::string& s) { if (issues) issues->push_back(s); };
    const auto& wheels = drive.wheels();
    if (wheels.empty()) return false;
    const glm::dquat q = chassis.orientation;
    const glm::dvec3 up = q * glm::dvec3(0, 1, 0);
    // Las piezas de cada rueda: la rueda n (en el orden de las piezas `wheel`) y las que dicen `wheelOf = n`; y su muelle, el más cercano
    // (si dos ruedas comparten muelle, cada una lleva la mitad de su masa).
    std::vector<double> wheelMass(wheels.size(), 0.0);
    std::vector<const VehiclePart*> spring(wheels.size(), nullptr);
    int wi = 0;
    for (const auto& p : v.parts) {
        if (p.part.kind == "wheel") { if (wi < (int)wheels.size()) wheelMass[(size_t)wi] += p.part.massKg; ++wi; }
        else if (p.wheelOf >= 0 && p.wheelOf < (int)wheels.size()) wheelMass[(size_t)p.wheelOf] += p.part.massKg;
    }
    std::vector<int> shareCount(v.parts.size(), 0);
    for (size_t i = 0; i < wheels.size(); ++i) {
        spring[i] = nearestSpring(v, wheels[i].hubLocal);
        if (spring[i]) ++shareCount[(size_t)(spring[i] - v.parts.data())];
    }
    for (size_t i = 0; i < wheels.size(); ++i) {
        const WheelMount& w = wheels[i];
        const glm::dvec3 hub = chassis.position + q * w.hubLocal;
        // LA MANGUETA: lo que sube y baja con la rueda sin girar.
        auto k = std::make_shared<RigidBody>();
        k->name = chassis.name + "_mangueta_" + std::to_string(i);
        k->shape = RigidBody::Shape::Compound;
        // Its REAL BOXES (in the knuckle's frame, born at the hub with the chassis rotation): the `hubOf` pieces
        // — half-shaft, differential, knuckle. A tiny core with hundreds of kg would have too little spin
        // inertia for the solver to hold between wheel and strut. See docs/history/2026-11-29-vehicle-physics-changes.md
        double km = 0.0;
        glm::dvec3 lo(1e30), hi(-1e30);
        auto addBox = [&](const VehiclePart& p, double kg) {
            RigidBody::CompoundBox kb;
            // EN EL BUJE, con su tamaño (su inercia): cada rueda lleva su suspensión INDEPENDIENTE, así que cada mitad del eje va con la
            // suya y pesa en su buje. Con su centro real (medio metro hacia dentro) la mangueta, pesada y descentrada, torcía el eje de
            // la rueda al rodar y la rueda arrastraba de lado: el semirremolque perdía 0,57 m/s² rodando libre (0,27 centrada).
            kb.center = glm::dvec3(0.0); kb.rotation = p.rot; kb.halfExtents = 0.5 * glm::max(p.size, glm::dvec3(1e-3));
            kb.mass = std::max(kg, 1e-3);
            k->compound.push_back(kb);
            km += kb.mass;
            lo = glm::min(lo, kb.center - kb.halfExtents); hi = glm::max(hi, kb.center + kb.halfExtents);
        };
        for (const auto& p : v.parts) if (p.hubOf == (int)i) addBox(p, p.part.massKg);
        {   // y un núcleo en el BUJE con la masa de su muelle (el muelle es el puntal: su caja dibujada no es de la mangueta)
            RigidBody::CompoundBox kb; kb.halfExtents = glm::dvec3(0.06);
            kb.mass = std::max(spring[i] ? spring[i]->part.massKg / std::max(1, shareCount[(size_t)(spring[i] - v.parts.data())]) : 0.0, 5.0);
            k->compound.push_back(kb);
            km += kb.mass;
            lo = glm::min(lo, -kb.halfExtents); hi = glm::max(hi, kb.halfExtents);
            if (!spring[i]) note("rueda " + std::to_string(i) + " sin muelle: el de serie");
        }
        k->halfExtents = 0.5 * (hi - lo); k->radius = std::max(glm::length(hi), glm::length(lo)); k->mass = km;
        k->position = hub; k->orientation = q; k->velocity = chassis.velocity;
        k->noDefaultDamping = true;
        k->groundByQuery = false;
        phys.addBody(k);
        // LA RUEDA: un cilindro a lo largo de su eje (z del vehículo), de su radio y su ancho, con la masa de todo lo que gira con ella.
        auto r = std::make_shared<RigidBody>();
        r->name = chassis.name + "_rueda_" + std::to_string(i);
        r->shape = RigidBody::Shape::Compound;
        RigidBody::CollisionPrim cyl;
        cyl.cylinder = true; cyl.r = w.tire.radius;
        cyl.a = glm::dvec3(0.0, 0.0, -0.5 * w.tire.width); cyl.b = glm::dvec3(0.0, 0.0, 0.5 * w.tire.width);
        r->collisionPrims = { cyl };
        RigidBody::CompoundBox rb; rb.halfExtents = glm::dvec3(w.tire.radius, w.tire.radius, 0.5 * w.tire.width); rb.mass = std::max(wheelMass[i], 1.0);
        r->compound = { rb };   // (la envolvente para lo que el juego calcula por su cuenta; choca el cilindro)
        r->halfExtents = rb.halfExtents; r->radius = w.tire.radius; r->mass = rb.mass;
        r->friction = w.tire.friction;
        r->maxAngularVelocity = 400.0;
        r->noDefaultDamping = true;   // (una rueda de 0,3 m a 120 km/h: 110 rad/s; el tope de serie de Jolt, 47)
        r->position = hub; r->orientation = q; r->velocity = chassis.velocity;
        r->groundByQuery = false;
        phys.addBody(r);
        // EL PUNTAL: chasis → mangueta, a lo largo de la vertical del chasis. Sube hasta su recorrido; baja hasta su largo libre y algo
        // más (lo que deja el tope de abajo).
        PhysicsEngine::RailSpec st;
        st.dof = PhysicsEngine::RailSpec::Dof::Strut;
        st.anchor = hub; st.axis = up;
        st.limits = glm::dvec2(-(w.susp.rest + 0.08), w.susp.travel);
        st.compliance = w.susp.k > 0.0 ? 1.0 / w.susp.k : 0.0;
        st.damping = w.susp.c;
        st.springRest = w.susp.rest;
        st.steerDeg = w.steer != 0.0 ? glm::degrees(drive.maxSteer()) : 0.0;
        st.steerTorque = drive.steerTorque();
        if (st.steerDeg > 0.0) {
            // EL SERVO DE LA DIRECCIÓN: la rigidez de su pieza, y amortiguado CRÍTICO con lo que gira de verdad sobre el puntal — la
            // mangueta y la RUEDA que cuelga de ella (un cilindro sobre su diámetro: m·(3r² + ancho²)/12).
            const double Iw = wheelMass[i] * (3.0 * w.tire.radius * w.tire.radius + w.tire.width * w.tire.width) / 12.0;
            double Ik = 0.0;
            for (const auto& kb : k->compound) Ik += kb.mass * (kb.halfExtents.x * kb.halfExtents.x + kb.halfExtents.z * kb.halfExtents.z) / 3.0;
            st.steerStiffness = drive.steerStiffness();
            st.steerDamping = 2.0 * std::sqrt(st.steerStiffness * (Iw + Ik));
        }
        st.drive = PhysicsEngine::RailSpec::Drive::Spring;
        const int sid = phys.addRail(chassis.name, k->name, st);
        // EL EJE: mangueta → rueda, sobre −z del vehículo (así, + es rodar hacia delante), libre de vueltas.
        PhysicsEngine::RailSpec ax;
        ax.dof = PhysicsEngine::RailSpec::Dof::Hinge;
        ax.anchor = hub; ax.axis = q * glm::dvec3(0, 0, -1);
        ax.limits = glm::dvec2(-180.0, 180.0);
        ax.drive = PhysicsEngine::RailSpec::Drive::Manual;
        const int aid = phys.addRail(k->name, r->name, ax);
        if (sid < 0 || aid < 0) { note("rueda " + std::to_string(i) + ": no se pudo unir"); }
        // ⚠️ MÁS PASADAS DEL SOLVER en esta cadena: chasis (toneladas) → mangueta (decenas de kg) → rueda. Con la relación de masas de
        // ~200:1, las 10 de serie no convergen y el agarre medido dependía de la fuerza (μ 0,34 a 30 kN, 0,64 a 80 kN, frenada).
        phys.railSetSolverSteps(sid, kWheelVelSteps, kWheelPosSteps);
        phys.railSetSolverSteps(aid, kWheelVelSteps, kWheelPosSteps);
        rig.knuckle.push_back(k); rig.wheel.push_back(r); rig.strut.push_back(sid); rig.axle.push_back(aid);
    }
    rig.in.assign(wheels.size(), WheelInput{});
    return rig.ok();
}

void stepWheelRig(RoadDrive& drive, const RoadCommand& cmd, WheelRig& rig, PhysicsEngine& phys, double dt) {
    if (!rig.ok()) return;
    for (size_t i = 0; i < rig.wheel.size(); ++i) {
        const RigidBody& k = *rig.knuckle[i];
        const RigidBody& r = *rig.wheel[i];
        const glm::dvec3 axle = k.orientation * glm::dvec3(0, 0, -1);
        rig.in[i].omega = glm::dot(r.angularVel - k.angularVel, axle);
        PhysicsEngine::RailInfo inf;
        rig.in[i].load = phys.railGet(rig.strut[i], inf) ? inf.force : 0.0;
        rig.in[i].spinTorque = phys.railSpinTorque(rig.axle[i]);
    }
    const std::vector<WheelDrive>& out = drive.step(dt, cmd, rig.in);
    auto cut = [](const std::vector<char>& v, size_t i) { return i < v.size() && v[i]; };
    const bool braking = cmd.brake > 0.0;
    for (size_t i = 0; i < rig.wheel.size() && i < out.size(); ++i) {
        // Lo cortado en la red: con el freno pisado manda el freno (y si su línea está cortada, esa rueda queda suelta); sin él, la
        // tracción (y si su semieje está cortado, suelta).
        const bool loose = braking ? cut(rig.cutBrake, i) : cut(rig.cutDrive, i);
        phys.railSetSpin(rig.axle[i], out[i].spinOmega, loose ? 0.0 : out[i].spinTorque, out[i].frictionTorque);
        if (drive.wheels()[i].steer != 0.0)
            phys.railSetTarget(rig.strut[i], cut(rig.cutSteer, i) ? 0.0 : -glm::degrees(out[i].steerRad));   // (+ a la izquierda = −giro sobre +y)
    }
}

void removeWheelRig(WheelRig& rig, PhysicsEngine& phys) {
    for (auto& b : rig.wheel) if (b) phys.removeBody(b->name);
    for (auto& b : rig.knuckle) if (b) phys.removeBody(b->name);
    rig = WheelRig{};
}

bool buildPivotRig(const VehicleDef& v, PhysicsEngine& phys, const RigidBody& chassis, PivotRig& rig, std::vector<std::string>* issues) {
    rig = PivotRig{};
    const glm::dquat q = chassis.orientation;
    for (size_t pi = 0; pi < v.pivots.size(); ++pi) {
        const VehiclePivot& pv = v.pivots[pi];
        if (!pv.physical) continue;
        // Su cuerpo: las cajas de sus piezas en el marco del vehículo (el cuerpo nace donde el chasis, con su giro).
        auto b = std::make_shared<RigidBody>();
        b->name = chassis.name + "_art_" + pv.id;
        b->shape = RigidBody::Shape::Compound;
        double m = 0.0;
        glm::dvec3 lo(1e30), hi(-1e30);
        for (const auto& p : v.parts) {
            if (p.pivot != (int)pi) continue;
            RigidBody::CompoundBox cb;
            cb.center = p.pos; cb.rotation = p.rot; cb.halfExtents = 0.5 * glm::max(p.size, glm::dvec3(1e-3));
            cb.mass = std::max(p.part.massKg, 1e-3);
            b->compound.push_back(cb);
            m += cb.mass;
            lo = glm::min(lo, p.pos - cb.halfExtents); hi = glm::max(hi, p.pos + cb.halfExtents);
        }
        if (b->compound.empty()) { if (issues) issues->push_back("articulacion '" + pv.id + "' fisica sin piezas"); continue; }
        b->mass = m;
        b->halfExtents = 0.5 * (hi - lo);
        b->radius = glm::length(hi - lo) * 0.5 + glm::length(0.5 * (hi + lo));
        b->position = chassis.position; b->orientation = q; b->velocity = chassis.velocity;
        b->groundByQuery = false; b->noDefaultDamping = true;
        phys.addBody(b);
        PhysicsEngine::RailSpec rs;
        rs.dof = pv.slide ? PhysicsEngine::RailSpec::Dof::Slider : PhysicsEngine::RailSpec::Dof::Hinge;
        rs.anchor = chassis.position + q * pv.origin;
        rs.axis = q * pv.axis;
        rs.limits = pv.slide ? glm::dvec2(pv.minM, pv.maxM) : glm::dvec2(pv.minDeg, pv.maxDeg);
        rs.drive = PhysicsEngine::RailSpec::Drive::Motor;
        rs.motorForce = pv.force;
        const int id = phys.addRail(chassis.name, b->name, rs);
        if (id < 0 && issues) issues->push_back("articulacion '" + pv.id + "': no se pudo unir");
        // EL MOTOR SE ENCIENDE AL MONTAR, pidiendo la postura de montaje: el de Jolt nace apagado y solo arranca con un objetivo; una
        // rampa que nace donde se le pide (0°) no lo recibía nunca y se caía colgando.
        if (id >= 0) phys.railSetTarget(id, 0.0);
        rig.pivot.push_back((int)pi); rig.body.push_back(b); rig.rail.push_back(id);
        rig.pos.push_back(0.0); rig.target.push_back(pv.restPos);
    }
    return !rig.body.empty();
}

int pivotRigSet(const VehicleDef& v, PivotRig& rig, const std::string& group, double value) {
    int n = 0;
    for (size_t i = 0; i < rig.pivot.size(); ++i) {
        const VehiclePivot& pv = v.pivots[(size_t)rig.pivot[i]];
        if (pv.group != group && pv.id != group) continue;
        rig.target[i] = pv.slide ? std::clamp(value, std::min(pv.minM, pv.maxM), std::max(pv.minM, pv.maxM))
                                 : std::clamp(value, std::min(pv.minDeg, pv.maxDeg), std::max(pv.minDeg, pv.maxDeg));
        ++n;
    }
    return n;
}

void stepPivotRig(const VehicleDef& v, PivotRig& rig, PhysicsEngine& phys, double dt) {
    for (size_t i = 0; i < rig.pivot.size(); ++i) {
        const VehiclePivot& pv = v.pivots[(size_t)rig.pivot[i]];
        const double rate = (pv.slide ? pv.rateMs : pv.rateDegS) * dt;
        const double d = std::clamp(rig.target[i] - rig.pos[i], -rate, rate);
        if (std::abs(d) < 1e-12) continue;
        rig.pos[i] += d;
        phys.railSetTarget(rig.rail[i], rig.pos[i]);
    }
}

void removePivotRig(PivotRig& rig, PhysicsEngine& phys) {
    for (auto& b : rig.body) if (b) phys.removeBody(b->name);
    rig = PivotRig{};
}

void applyRigNoCollide(PhysicsEngine& phys, const RigidBody& chassis, const WheelRig* wheels, const PivotRig* pivots) {
    // Todos los cuerpos del vehículo entre sí: van montados juntos y se solapan donde se unen (el diferencial en el semieje de un lado
    // entra en el del otro; el eje del chasis pasa por la rueda). Con el suelo, otros vehículos y el mundo, chocan.
    std::vector<std::string> names{ chassis.name };
    if (wheels) for (size_t i = 0; i < wheels->wheel.size(); ++i) { names.push_back(wheels->knuckle[i]->name); names.push_back(wheels->wheel[i]->name); }
    if (pivots) for (const auto& b : pivots->body) names.push_back(b->name);
    std::vector<std::pair<int, int>> pairs;
    for (int i = 0; i < (int)names.size(); ++i)
        for (int j = i + 1; j < (int)names.size(); ++j) pairs.push_back({ i, j });
    if (names.size() > 1) phys.setNoCollidePairs(names, pairs);
}

} // namespace Haruka::Physics::Machine
