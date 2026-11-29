#include "Haruka/Physics/Machine/RoadDrive.h"
#include "Haruka/Physics/Machine/VehicleDef.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Machine {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int    kSub = 8;          ///< subpasos del MOTOR por paso (el cigüeñal y el embrague son rígidos)
}

RoadDrive::RoadDrive(const EngineSpec& engine, const DrivelineSpec& line, std::vector<WheelMount> wheels, const TurboSpec& turbo,
                     double maxSteerRad)
    : m_engine(engine), m_line(line), m_wheels(std::move(wheels)), m_turbo(turbo), m_maxSteer(maxSteerRad) {
    m_out.assign(m_wheels.size(), WheelDrive{});
}

RoadDrive::RoadDrive(std::vector<WheelMount> wheels, double maxSteerRad)
    : m_wheels(std::move(wheels)), m_maxSteer(maxSteerRad) {
    m_turbo.present = false;
    m_out.assign(m_wheels.size(), WheelDrive{});
}

const std::vector<WheelDrive>& RoadDrive::step(double dt, const RoadCommand& cmd, const std::vector<WheelInput>& in) {
    m_out.assign(m_wheels.size(), WheelDrive{});
    if (dt <= 0.0 || m_wheels.empty()) return m_out;
    auto omegaOf = [&](size_t i) { return i < in.size() ? in[i].omega : 0.0; };
    auto loadOf  = [&](size_t i) { return i < in.size() ? std::max(in[i].load, 0.0) : 0.0; };

    // ── DIRECCIÓN con Ackermann: cada rueda que dirige apunta al mismo centro de giro (sobre el eje de atrás) ──
    double xRear = 0.0; int nRear = 0;
    for (const auto& w : m_wheels) if (w.steer == 0.0) { xRear += w.hubLocal.x; ++nRear; }
    xRear = nRear ? xRear / nRear : 0.0;
    const double dCenter = std::clamp(cmd.steer, -1.0, 1.0) * m_maxSteer;
    double xFront = 0.0; int nF = 0;
    for (const auto& w : m_wheels) if (w.steer != 0.0) { xFront += w.hubLocal.x; ++nF; }
    const double L = nF ? xFront / nF - xRear : 1.0;
    for (size_t i = 0; i < m_wheels.size(); ++i) {
        const WheelMount& w = m_wheels[i];
        double d = 0.0;
        if (w.steer != 0.0 && std::abs(dCenter) > 1e-4) {
            const double Rt = L / std::tan(dCenter);   // radio de giro al centro del eje de atrás
            d = std::atan((w.hubLocal.x - xRear) / (Rt - w.hubLocal.z)) * w.steer;
        }
        m_out[i].steerRad = d;
        // LA RODADURA: el rozamiento del eje, de la carga que lleva la rueda (lo que dice su muelle).
        m_out[i].frictionTorque = w.tire.rolling * loadOf(i) * w.tire.radius;
    }

    // ── TURBO: el eje entre el escape y el compresor (una vez por paso, con lo que el motor dio en el anterior) ──
    if (m_turbo.present && m_engine) {
        const EngineReadout& eo = m_engine->readout();
        const double pi = m_boostPa / 1.0e5;
        // LA TURBINA saca potencia del SALTO DE PRESIÓN en su tobera, que crece con el caudal al cuadrado: al ralentí casi nada (poco
        // escape), a plena carga lo que da su máximo. Escape: el aire + el combustible, a la temperatura que le da el calor que lleva.
        const EngineSpec& esp = m_engine->spec();
        const double rated = esp.governorRatedRpm > 0.0 ? esp.governorRatedRpm : 2200.0;
        const double mdotR = esp.displacement() * rated / (esp.cycle == Cycle::FourStroke ? 120.0 : 60.0) * 1.2 * m_turbo.maxBoostRatio;
        const double mdot = std::max(eo.airKgPerS + eo.fuelKgPerS, 1e-5);
        const double Tex = 293.0 + m_turbo.exhaustFraction * std::max(eo.heatInW, 0.0) / (mdot * 1150.0);
        const double piT = std::min(1.0 + (1.1 * m_turbo.maxBoostRatio - 1.0) * (mdot / std::max(mdotR, 1e-4)) * (mdot / std::max(mdotR, 1e-4)), 4.0);
        const double Pt = m_turbo.turbineEff * mdot * 1150.0 * Tex * (1.0 - std::pow(piT, -0.25)) * (pi >= m_turbo.maxBoostRatio ? 0.6 : 1.0);
        const double Pc = std::max(eo.airKgPerS, 0.0) * 1005.0 * 293.0 * (std::pow(pi, 0.286) - 1.0) / m_turbo.compressorEff;
        const double wn = std::max(m_turboOmega, 200.0);
        const double Pf = m_turbo.frictionW * (wn / m_turbo.ratedOmega) * (wn / m_turbo.ratedOmega);
        m_turboOmega = std::max(m_turboOmega + dt * (Pt - Pc - Pf) / (m_turbo.inertia * wn), 0.0);
        const double r = std::min(m_turboOmega / m_turbo.ratedOmega, 1.2);
        m_boostPa = 1.0e5 * std::min(1.0 + (m_turbo.maxBoostRatio - 1.0) * r * r, m_turbo.maxBoostRatio);
    }

    // ── CADENA DE FUERZA (solo con motor): el motor en subpasos contra el EMBRAGUE; lo que pasa el embrague va a las ruedas como un
    // MOTOR DE VELOCIDAD en su eje (velocidad = la del motor / la relación, tope = el par que pasa): el par que la rueda tome, lo pierde
    // el motor en el paso siguiente — implícito en Jolt, estable aunque la rueda esté en el aire ──
    PistonEngine* eng = m_engine ? &*m_engine : nullptr;
    int nDriven = 0;
    double wIn = 0.0;
    if (eng) for (size_t i = 0; i < m_wheels.size(); ++i) if (m_wheels[i].driven) { wIn += omegaOf(i); ++nDriven; }
    if (eng) {
        const int nG = (int)m_line.gears.size();
        const int g = std::clamp(cmd.gear, -1, nG);
        const double iGear = g > 0 ? m_line.gears[(size_t)(g - 1)] : g < 0 ? -m_line.reverse : 0.0;
        const double iTot = iGear * m_line.finalDrive;
        wIn = nDriven ? wIn / nDriven * iTot : 0.0;   // lo que el lado de las ruedas hace girar el disco del embrague
        // EL EMBRAGUE: el del mando, o AUTOMÁTICO — se acopla progresivamente entre 1,1 y 1,8 veces el ralentí (lo que hace quien conduce
        // al salir: soltarlo según suben las vueltas; acoplado de golpe al ralentí, el motor se cala).
        double clutchCmd = cmd.clutch;
        if (clutchCmd < 0.0) {
            const double idle = eng->spec().governorIdleRpm > 0.0 ? eng->spec().governorIdleRpm : 800.0;
            const double u = std::clamp((eng->rpm() - 1.1 * idle) / (0.7 * idle), 0.0, 1.0);
            clutchCmd = u * u * (3.0 - 2.0 * u);
        }
        const double engage = std::clamp(clutchCmd, 0.0, 1.0) * (g != 0 && nDriven ? 1.0 : 0.0);
        EngineControl ctl;
        ctl.throttle = std::clamp(cmd.throttle, 0.0, 1.0);
        ctl.ignitionOn = cmd.ignition;
        ctl.boostP = m_boostPa;
        const EngineSpec& es = eng->spec();
        const double starterCut = es.governorIdleRpm > 0.0 ? 1.2 * es.governorIdleRpm : 400.0;
        // El motor de arranque (eléctrico, por la corona del volante); salta cuando el motor gira solo.
        ctl.starterTorque = (cmd.starter && eng->rpm() < starterCut) ? m_line.starterTorque : 0.0;
        const double h = dt / kSub;
        // EL ACOPLE MOTOR ↔ RUEDAS, consistente a los dos lados (29-11):
        //  · el motor siente de carga el par que el motor de cada eje HIZO de verdad en Jolt el paso anterior (lo que las ruedas tomaron:
        //    el vehículo, el suelo), reflejado por la relación;
        //  · la rueda recibe, como tope de ese motor de eje, lo que el embrague puede pasar AHORA: el par del motor más lo que su volante
        //    da (o toma) para igualar vueltas en un paso — nunca más que el embrague. Con el tope del embrague a secas (2500 N·m × 47
        //    en 1ª) la rueda saltaba al régimen del motor en un paso y patinaba; con esto pasa el par del motor, como de verdad.
        double Tload = 0.0;
        if (engage > 0.0 && std::abs(iTot) > 1e-9) {
            double tw = 0.0;
            for (size_t i = 0; i < m_wheels.size(); ++i) if (m_wheels[i].driven && i < in.size()) tw += in[i].spinTorque;
            Tload = std::clamp(tw / iTot / (tw * iTot >= 0.0 ? m_line.efficiency : 1.0), -m_line.clutchTorque, m_line.clutchTorque);
        }
        double TbSum = 0.0, fuelSum = 0.0;
        for (int sub = 0; sub < kSub; ++sub) {
            eng->step(h, ctl, [&](double) { return Tload; });
            TbSum += eng->readout().brakeTorque;
            fuelSum += eng->readout().fuelKgPerS;
        }
        m_fuelKgS = fuelSum / kSub;   // (28-11) lo que quemó en el PASO entero (la lectura del motor es la de su último subpaso)
        m_clutchTorque = Tload;
        // EL PAR DEL MOTOR, MEDIO DE UN CICLO: en un paso el cigüeñal gira menos que de explosión a explosión (80° a 1300 rpm, contra 120°
        // en un 6 cilindros), y el del paso salía a golpes (compresión o explosión según tocara). Media con τ = un ciclo (2 vueltas).
        {
            const double tau = 4.0 * kPi / std::max(std::abs(eng->omega()), 10.0);
            m_teAvg += (TbSum / kSub - m_teAvg) * std::min(1.0, dt / tau);
        }
        if (engage > 0.0 && std::abs(iTot) > 1e-9) {
            const double Te = std::abs(m_teAvg);
            const double Tin = es.rotatingInertia * std::abs(eng->omega() - wIn) / dt;   // lo que el volante da/toma en un paso
            const double Tcl = std::min(engage * m_line.clutchTorque, Te + Tin);
            // Diferencial: el mismo tope a cada rueda motriz (con el tope lleno, el mismo par: abierto; sin llenarlo, van a la misma
            // velocidad: bloqueado — la diferencia solo se nota con poca carga).
            const double perWheel = Tcl * std::abs(iTot) * m_line.efficiency / nDriven;
            const double target = eng->omega() / iTot;
            for (size_t i = 0; i < m_wheels.size(); ++i)
                if (m_wheels[i].driven) { m_out[i].spinOmega = target; m_out[i].spinTorque = perWheel; }
        }
    }
    // ── EL FRENO: el mismo motor del eje a velocidad 0 con el par del freno de tope (manda sobre la tracción: con el freno pisado y el
    // embrague acoplado, el motor se cala, como de verdad) ──
    const double b = std::clamp(cmd.brake, 0.0, 1.0);
    if (b > 0.0)
        for (size_t i = 0; i < m_wheels.size(); ++i) { m_out[i].spinOmega = 0.0; m_out[i].spinTorque = b * m_wheels[i].brakeTorque; }
    return m_out;
}

std::vector<RoadDrive> buildRoadDrives(const VehicleDef& v, std::vector<std::string>* issues) {
    std::vector<RoadDrive> out;
    auto note = [&](const std::string& s) { if (issues) issues->push_back(s); };
    std::vector<WheelMount> wheels;
    std::vector<std::string> wheelIds;
    std::vector<const VehiclePart*> springs;
    DrivelineSpec line; TurboSpec turbo;
    bool gearbox = false, diff = false;
    double maxSteer = 0.6;
    double steerTorque = 3.0e4, steerStiffness = 4.0e5;
    bool steeringGear = false;
    for (const auto& p : v.parts) {
        const EnginePart& e = p.part;
        if (e.kind == "wheel") {
            wheelIds.push_back(e.id);
            WheelMount w;
            w.hubLocal = p.pos;
            w.tire.radius = e.dim("radius", 0.5 * p.size.y);
            w.tire.width = e.dim("width", p.size.z);
            w.tire.mass = e.massKg;
            w.tire.friction = e.dim("friction", e.dim("muPeak", w.tire.friction));
            w.tire.rolling = e.dim("rolling", w.tire.rolling);
            w.steer = e.dim("steer", 0.0);
            w.driven = e.dim("driven", 0.0) > 0.5;
            w.brakeTorque = e.dim("brake", w.brakeTorque);
            maxSteer = e.dim("maxSteerDeg", maxSteer * 180.0 / kPi) * kPi / 180.0;
            wheels.push_back(w);
        } else if (e.kind == "suspension") springs.push_back(&p);
        else if (e.kind == "gearbox") {
            gearbox = true;
            line.gears.clear();
            for (int k = 1; k <= 16; ++k) { const double r = e.dim("g" + std::to_string(k), 0.0); if (r > 0.0) line.gears.push_back(r); }
            line.reverse = e.dim("reverse", line.reverse);
            line.efficiency = e.dim("efficiency", line.efficiency);
        } else if (e.kind == "differential") { diff = true; line.finalDrive = e.dim("ratio", line.finalDrive); }
        else if (e.kind == "clutch") line.clutchTorque = e.dim("torque", line.clutchTorque);
        else if (e.kind == "steering_gear") {
            steeringGear = true;
            steerTorque = e.dim("torque", steerTorque); steerStiffness = e.dim("stiffness", steerStiffness);
        }
        else if (e.kind == "starter_motor") line.starterTorque = e.dim("torque", line.starterTorque);
        else if (e.kind == "turbocharger") {
            turbo.present = true;
            turbo.maxBoostRatio = 1.0 + e.dim("maxBoost", 1.6);
            turbo.ratedOmega = e.dim("ratedRpm", 110000.0) * 2.0 * kPi / 60.0;
            turbo.inertia = e.dim("inertia", turbo.inertia);
        }
    }
    if (wheels.empty()) return out;
    const bool steers = std::any_of(wheels.begin(), wheels.end(), [](const WheelMount& w) { return w.steer != 0.0; });
    if (steers && !steeringGear) note("ruedas que dirigen sin caja de direccion: el servo de serie");
    auto finish = [&](RoadDrive& rd) { rd.setSteering(steerTorque, steerStiffness); };
    // (29-11) LA RED DECLARADA MANDA: cada rueda tira, dirige y frena según sus enlaces, no según sus `dims`.
    if (v.hasNet()) {
        for (size_t i = 0; i < wheels.size(); ++i) {
            const NetNodeDecl* wn = v.netNodeOfPart(wheelIds[i]);
            if (!wn) { note("rueda " + wheelIds[i] + " sin nodo en la red: ni tira, ni dirige, ni frena"); wheels[i].driven = false; wheels[i].steer = 0.0; wheels[i].brakeTorque = 0.0; continue; }
            bool driven = false, steer = false, brake = false;
            for (const auto& l : v.netLinks) {
                const NetNodeDecl* a = v.netNode(l.from);
                if (!a) continue;
                if (l.to == wn->id && a->kind == "differential" && (l.type == "shaft" || l.type.empty())) driven = true;
                if (l.to == wn->id && a->kind == "brake") brake = true;
                // la dirección va al PUNTAL de la rueda: el nodo de clase strut que comparte rueda (puntal_<i> ↔ rueda_<i>)
                if (l.label == "direccion" && a->kind == "station") {
                    const NetNodeDecl* sn = v.netNode(l.to);
                    if (sn && sn->kind == "strut" && v.netLink(sn->id, wn->id)) steer = true;
                }
            }
            wheels[i].driven = driven;
            wheels[i].steer = steer ? (wheels[i].steer != 0.0 ? wheels[i].steer : 1.0) : 0.0;
            if (!brake) wheels[i].brakeTorque = 0.0;
        }
    }
    // Cada rueda, su muelle: el más cercano.
    for (auto& w : wheels) {
        const VehiclePart* best = nullptr; double bd = 1e30;
        for (const VehiclePart* s : springs) { const double d = glm::length(s->pos - w.hubLocal); if (d < bd) { bd = d; best = s; } }
        if (best) {
            const EnginePart& e = best->part;
            w.susp.k = e.dim("k", w.susp.k); w.susp.c = e.dim("c", w.susp.c);
            w.susp.travel = e.dim("travel", w.susp.travel); w.susp.rest = e.dim("rest", w.susp.rest);
        } else note("rueda sin suspension: la de serie");
    }
    // LA CADENA DE FUERZA solo si hay MOTOR (piezas de sistema "engine"): sin él, ruedas libres con frenos, sin nada de serie.
    std::vector<EnginePart> engineParts;
    if (const NetNodeDecl* en = v.hasNet() ? [&]() -> const NetNodeDecl* { for (const auto& n : v.netNodes) if (n.kind == "engine") return &n; return nullptr; }() : nullptr) {
        for (const auto& pid : en->parts) for (const auto& p : v.parts) if (p.part.id == pid) engineParts.push_back(p.part);   // el motor: las piezas de su nodo
    } else engineParts = vehicleEngineParts(v, 0);
    if (engineParts.empty()) {
        if (gearbox || diff || turbo.present) note("caja/diferencial/turbo sin motor: no mueven nada");
        out.emplace_back(std::move(wheels), maxSteer);
        finish(out.back());
        return out;
    }
    if (!gearbox) { line.gears = { 1.0 }; line.reverse = 1.0; note("sin caja de cambios: directo 1:1"); }
    if (!diff) { line.finalDrive = 1.0; note("sin diferencial: relacion final 1"); }
    std::vector<std::string> ei;
    const EngineSpec spec = assembleEngine(engineParts, v.engineBase, &ei);
    for (auto& m : ei) note("motor: " + m);
    out.emplace_back(spec, line, std::move(wheels), turbo, maxSteer);
    finish(out.back());
    return out;
}

} // namespace Haruka::Physics::Machine
