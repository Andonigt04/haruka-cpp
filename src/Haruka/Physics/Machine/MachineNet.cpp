#include "Haruka/Physics/Machine/MachineNet.h"

#include "Haruka/Physics/Machine/RoadDrive.h"
#include "Haruka/Physics/Machine/MarineDrive.h"
#include "Haruka/Physics/Machine/VehicleDef.h"
#include "Haruka/Physics/Machine/WheelRig.h"
#include "Haruka/Physics/PhysicsEngine.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace Haruka::Physics::Machine {

namespace {
constexpr double kPi = 3.14159265358979323846;
double rpmOf(double w) { return w * 60.0 / (2.0 * kPi); }

void setVal(NetNode& n, const char* k, double v) {
    for (auto& kv : n.values) if (kv.first == k) { kv.second = v; return; }
    n.values.push_back({ k, v });
}
void lamp(NetNode& n, NetLamp l, const std::string& why = std::string()) { n.lamp = l; n.note = why; }
}

const char* netPortName(NetPort p) {
    switch (p) {
        case NetPort::Shaft:   return "eje";
        case NetPort::Fuel:    return "combustible";
        case NetPort::Air:     return "aire";
        case NetPort::Control: return "mando";
        case NetPort::Load:    return "carga";
    }
    return "?";
}

int MachineNet::find(const std::string& id) const {
    for (size_t i = 0; i < nodes.size(); ++i) if (nodes[i].id == id) return (int)i;
    return -1;
}
int MachineNet::link(const std::string& from, const std::string& to) const {
    const int a = find(from), b = find(to);
    for (size_t i = 0; i < links.size(); ++i) if (links[i].from == a && links[i].to == b) return (int)i;
    return -1;
}

namespace {
/// (29-11) LA RED DECLARADA en el JSON (`VehicleDef::netNodes/netLinks`): tal cual, con su sitio en el dibujo por su clase.
MachineNet netFromDecl(const VehicleDef& v) {
    MachineNet net;
    net.name = v.name;
    auto colOf = [](const std::string& k) {
        if (k == "station" || k == "fuel_tank" || k == "turbocharger" || k == "starter_motor" || k == "coupling" || k == "mana_reservoir" || k == "starting_air") return 0;
        if (k == "engine" || k == "reaction_chamber") return 1;
        if (k == "clutch" || k == "fluid_coupling") return 2;
        if (k == "gearbox") return 3;
        if (k == "differential" || k == "shaft") return 4;
        if (k == "brake" || k == "propeller") return 5;
        if (k == "wheel" || k == "rudder") return 6;
        if (k == "strut") return 7;
        if (k == "chassis" || k == "hull") return 8;
        return 1;   // articulaciones y lo demás, debajo
    };
    auto indexOf = [](const std::string& id) {   // rueda_3 → 3
        const size_t u = id.rfind('_');
        if (u == std::string::npos || u + 1 >= id.size()) return -1;
        for (size_t i = u + 1; i < id.size(); ++i) if (!std::isdigit((unsigned char)id[i])) return -1;
        return std::atoi(id.c_str() + u + 1);
    };
    int rowCount[16] = {};
    int nWheels = 0; for (const auto& d : v.netNodes) if (d.kind == "wheel") ++nWheels;
    int nArt = 0;
    for (const auto& d : v.netNodes) {
        NetNode n; n.id = d.id; n.kind = d.kind; n.label = d.label.empty() ? d.id : d.label;
        n.index = (d.kind == "wheel" || d.kind == "brake" || d.kind == "strut") ? indexOf(d.id) : -1;
        n.col = colOf(d.kind);
        if (d.kind == "hinge" || d.kind == "slider") { n.col = 1 + nArt % 3; n.row = std::max(nWheels, 4) + nArt / 3; ++nArt; }
        else if (n.index >= 0) n.row = n.index;
        else n.row = rowCount[n.col]++;
        net.nodes.push_back(n);
    }
    {   // (28-11) qué motor y qué eje es cada nodo, de sus piezas (`engine`, `shaft`); un acoplamiento, el del motor que le da su eje
        std::unordered_map<std::string, const VehiclePart*> byId;
        for (const auto& p : v.parts) byId[p.part.id] = &p;
        for (size_t i = 0; i < net.nodes.size() && i < v.netNodes.size(); ++i) {
            NetNode& n = net.nodes[i];
            for (const auto& pid : v.netNodes[i].parts) {
                auto it = byId.find(pid);
                if (it == byId.end()) continue;
                if (n.kind == "engine" && it->second->system == "engine") n.engine = it->second->engine;
                if (n.kind == "gearbox" || n.kind == "shaft" || n.kind == "propeller" || n.kind == "rudder" || n.kind == "starting_air"
                    || n.kind == "starter_motor" || n.kind == "fluid_coupling") n.shaft = it->second->shaft;
                if (n.engine >= 0 && (n.kind != "engine" || n.shaft >= 0)) break;
            }
            if (n.kind == "engine") for (const auto& pid : v.netNodes[i].parts) if (auto it = byId.find(pid); it != byId.end()) { n.shaft = it->second->shaft; break; }
        }
        for (const auto& d : v.netLinks)
            if (d.type == "shaft") {
                const int a = net.find(d.from), b = net.find(d.to);
                if (a >= 0 && b >= 0 && net.nodes[(size_t)a].kind == "engine" && net.nodes[(size_t)b].kind == "fluid_coupling") net.nodes[(size_t)b].engine = net.nodes[(size_t)a].engine;
            }
    }
    for (const auto& d : v.netLinks) {
        NetLink l; l.from = net.find(d.from); l.to = net.find(d.to); l.label = d.label;
        if (l.from < 0 || l.to < 0) continue;
        l.type = d.type == "shaft" ? NetPort::Shaft : d.type == "fuel" ? NetPort::Fuel : d.type == "air" ? NetPort::Air : d.type == "load" ? NetPort::Load : NetPort::Control;
        l.unit = l.type == NetPort::Shaft ? "N·m" : l.type == NetPort::Fuel ? "g/s" : l.type == NetPort::Air ? "bar" : l.type == NetPort::Load ? "kN" : "";
        l.cuttable = !(l.type == NetPort::Load && (net.nodes[(size_t)l.from].kind == "chassis" || net.nodes[(size_t)l.to].kind == "hull"));   // (lo que sostiene el chasis o empuja el casco no se "corta")
        if (l.type == NetPort::Load && net.nodes[(size_t)l.from].kind == "strut") l.cuttable = false;
        net.links.push_back(l);
    }
    return net;
}
}

MachineNet buildMachineNet(const VehicleDef& v, const RoadDrive* drive, const WheelRig* wheels, const PivotRig* pivots) {
    if (v.hasNet()) return netFromDecl(v);   // (29-11) LA RED ES LA MÁQUINA: la declarada manda
    MachineNet net;
    net.name = v.name;
    auto node = [&](const std::string& id, const std::string& kind, const std::string& label, int col, int row, int index = -1) {
        NetNode n; n.id = id; n.kind = kind; n.label = label; n.col = col; n.row = row; n.index = index;
        net.nodes.push_back(n);
        return (int)net.nodes.size() - 1;
    };
    auto link = [&](const std::string& a, const std::string& b, NetPort t, const std::string& label, const std::string& unit, bool cuttable = true) {
        NetLink l; l.from = net.find(a); l.to = net.find(b); l.type = t; l.label = label; l.unit = unit; l.cuttable = cuttable;
        if (l.from >= 0 && l.to >= 0) net.links.push_back(l);
    };
    auto has = [&](const char* kind) { for (const auto& p : v.parts) if (p.part.kind == kind) return true; return false; };
    const bool engine = drive && drive->hasEngine();
    // Columnas: 0 mandos y suministros · 1 motor · 2 embrague · 3 caja · 4 diferencial · 5 frenos · 6 ruedas · 7 puntales · 8 chasis.
    node("puesto", "station", "puesto de mando", 0, 0);
    node("chasis", "chassis", "chasis", 8, 0);
    if (engine) {
        node("deposito", "fuel_tank", "deposito (aceite de mana)", 0, 1);
        if (has("turbocharger")) node("turbo", "turbocharger", "turbo", 0, 2);
        node("arranque", "starter_motor", "motor de arranque", 0, 3);
        node("motor", "engine", "motor", 1, 1);
        node("embrague", "clutch", "embrague", 2, 1);
        node("caja", "gearbox", "caja de cambios", 3, 1);
        node("diferencial", "differential", "diferencial", 4, 1);
        link("puesto", "motor", NetPort::Control, "gas", "");
        link("puesto", "caja", NetPort::Control, "marcha", "");
        link("puesto", "arranque", NetPort::Control, "arranque", "");
        link("deposito", "motor", NetPort::Fuel, "aceite de mana", "g/s");
        if (net.find("turbo") >= 0) link("turbo", "motor", NetPort::Air, "admision", "bar");
        link("arranque", "motor", NetPort::Shaft, "corona", "N·m");
        link("motor", "embrague", NetPort::Shaft, "volante", "N·m");
        link("embrague", "caja", NetPort::Shaft, "primario", "N·m");
        link("caja", "diferencial", NetPort::Shaft, "cardan", "N·m");
    }
    if (drive && wheels) {
        const auto& ws = drive->wheels();
        for (size_t i = 0; i < ws.size(); ++i) {
            const std::string s = std::to_string(i);
            const int row = (int)i;
            node("freno_" + s, "brake", "freno " + s, 5, row, (int)i);
            node("rueda_" + s, "wheel", std::string("rueda ") + s + (ws[i].driven ? " (motriz)" : "") + (ws[i].steer != 0.0 ? " (dirige)" : ""), 6, row, (int)i);
            node("puntal_" + s, "strut", "puntal " + s, 7, row, (int)i);
            link("puesto", "freno_" + s, NetPort::Control, "freno", "");
            link("freno_" + s, "rueda_" + s, NetPort::Load, "par de freno", "N·m");
            if (ws[i].steer != 0.0) link("puesto", "puntal_" + s, NetPort::Control, "direccion", "°");
            if (engine && ws[i].driven) link("diferencial", "rueda_" + s, NetPort::Shaft, "semieje", "N·m");
            link("chasis", "puntal_" + s, NetPort::Load, "muelle", "kN", false);
            link("puntal_" + s, "rueda_" + s, NetPort::Load, "carga", "kN", false);
        }
    }
    if (pivots)
        for (size_t i = 0; i < pivots->pivot.size(); ++i) {
            const VehiclePivot& pv = v.pivots[(size_t)pivots->pivot[i]];
            const std::string id = "art_" + pv.id;
            const int below = std::max(drive && wheels ? (int)drive->wheels().size() : 0, engine ? 4 : 1);   // debajo de las ruedas
            node(id, pv.slide ? "slider" : "hinge", pv.id + (pv.slide ? " (desliza)" : " (bisagra)"), 1 + (int)(i % 3), below + (int)(i / 3));
            link("puesto", id, NetPort::Control, "mando", pv.slide ? "m" : "°");
            link("chasis", id, NetPort::Load, "union", "kN", false);
        }
    return net;
}

void updateMachineNet(MachineNet& net, const NetLive& L) {
    auto N = [&](const std::string& id) -> NetNode* { const int i = net.find(id); return i >= 0 ? &net.nodes[(size_t)i] : nullptr; };
    auto Lk = [&](const std::string& a, const std::string& b) -> NetLink* { const int i = net.link(a, b); return i >= 0 ? &net.links[(size_t)i] : nullptr; };
    const RoadCommand* cmd = L.cmd;
    const NetCuts cuts = machineNetCuts(net, L.wheels ? L.wheels->wheel.size() : 0, L.pivots ? L.pivots->pivot.size() : 0);
    double speed = 0.0;
    if (L.chassis) speed = glm::dot(L.chassis->velocity, L.chassis->orientation * glm::dvec3(1, 0, 0));
    if (NetNode* n = N("chasis")) { setVal(*n, "km/h", speed * 3.6); lamp(*n, NetLamp::Ok); }
    if (NetNode* n = N("puesto")) {
        if (cmd) { setVal(*n, "gas", cmd->throttle); setVal(*n, "freno", cmd->brake); setVal(*n, "volante", cmd->steer); setVal(*n, "marcha", cmd->gear); }
        lamp(*n, NetLamp::Ok);
    }
    const bool engine = L.drive && L.drive->hasEngine();
    if (engine) {
        const PistonEngine& e = L.drive->engine();
        const EngineSpec& es = e.spec();
        const double rpm = rpmOf(e.omega());
        const double idle = es.governorIdleRpm > 0.0 ? es.governorIdleRpm : 700.0;
        const double rated = es.governorRatedRpm > 0.0 ? es.governorRatedRpm : 2200.0;
        if (NetNode* n = N("motor")) {
            setVal(*n, "rpm", rpm);
            setVal(*n, "par medio N·m", L.drive->clutchTorque());
            setVal(*n, "potencia kW", L.drive->clutchTorque() * e.omega() * 1e-3);
            if (cuts.fuel) lamp(*n, NetLamp::Fail, "sin combustible");
            else if (rpm < 60.0) lamp(*n, L.starterLeft > 0.0 ? NetLamp::Warn : NetLamp::Off, L.starterLeft > 0.0 ? "arrancando" : "parado");
            else if (rpm > 1.08 * rated) lamp(*n, NetLamp::Warn, "sobrerregimen");
            else if (rpm < 0.8 * idle) lamp(*n, NetLamp::Warn, "se cala");
            else lamp(*n, NetLamp::Ok, "en marcha");
        }
        if (NetNode* n = N("deposito")) {
            const double fuel = e.readout().fuelKgPerS * 1e3;
            setVal(*n, "consumo g/s", fuel);
            lamp(*n, cuts.fuel ? NetLamp::Fail : NetLamp::Ok, cuts.fuel ? "linea cortada" : "");
            if (NetLink* l = Lk("deposito", "motor")) l->value = cuts.fuel ? 0.0 : fuel;
        }
        if (NetNode* n = N("turbo")) {
            const double bar = L.drive->boostPa() * 1e-5;
            setVal(*n, "bar abs", bar); setVal(*n, "krpm", rpmOf(L.drive->turboOmega()) * 1e-3);
            lamp(*n, bar > 1.08 ? NetLamp::Ok : NetLamp::Off, bar > 1.08 ? "soplando" : "en reposo");
            if (NetLink* l = Lk("turbo", "motor")) l->value = bar;
        }
        if (NetNode* n = N("arranque")) {
            const bool on = cmd && cmd->starter;
            setVal(*n, "par N·m", on ? L.drive->driveline().starterTorque : 0.0);
            lamp(*n, on ? NetLamp::Warn : NetLamp::Off, on ? "girando" : "");
            if (NetLink* l = Lk("arranque", "motor")) l->value = on ? L.drive->driveline().starterTorque : 0.0;
        }
        const double Tc = L.drive->clutchTorque();
        int gear = cmd ? cmd->gear : 0;
        const auto& gs = L.drive->driveline().gears;
        const double iGear = gear > 0 && gear <= (int)gs.size() ? gs[(size_t)(gear - 1)] : gear < 0 ? -L.drive->driveline().reverse : 0.0;
        if (NetNode* n = N("embrague")) {
            setVal(*n, "par N·m", Tc);
            const bool engaged = std::abs(Tc) > 1.0;
            lamp(*n, engaged ? NetLamp::Ok : NetLamp::Off, engaged ? "acoplado" : "suelto");
        }
        if (NetNode* n = N("caja")) {
            setVal(*n, "marcha", gear); setVal(*n, "relacion", iGear);
            lamp(*n, gear == 0 ? NetLamp::Off : NetLamp::Ok, gear == 0 ? "punto muerto" : (gear < 0 ? "atras" : std::to_string(gear) + "a"));
        }
        if (NetNode* n = N("diferencial")) {
            setVal(*n, "relacion", L.drive->driveline().finalDrive);
            lamp(*n, cuts.drive ? NetLamp::Fail : NetLamp::Ok, cuts.drive ? "cadena cortada" : "");
        }
        if (NetLink* l = Lk("motor", "embrague")) l->value = Tc;
        if (NetLink* l = Lk("embrague", "caja")) l->value = cuts.drive ? 0.0 : Tc;
        if (NetLink* l = Lk("caja", "diferencial")) l->value = cuts.drive ? 0.0 : Tc * iGear;
        if (NetLink* l = Lk("puesto", "motor")) l->value = cmd ? cmd->throttle : 0.0;
        if (NetLink* l = Lk("puesto", "caja")) l->value = gear;
    }
    if (L.drive && L.wheels && L.phys && L.chassis) {
        const auto& ws = L.drive->wheels();
        const auto& out = L.drive->wheelDrives();
        const glm::dmat3 R = glm::mat3_cast(L.chassis->orientation);
        const glm::dvec3 up = R * glm::dvec3(0, 1, 0);
        for (size_t i = 0; i < ws.size() && i < L.wheels->in.size(); ++i) {
            const std::string s = std::to_string(i);
            const WheelInput& in = L.wheels->in[i];
            const double vr = in.omega * ws[i].tire.radius;
            const double slip = std::abs(vr - speed) / std::max({ std::abs(speed), std::abs(vr), 2.0 });
            if (NetNode* n = N("rueda_" + s)) {
                setVal(*n, "rad/s", in.omega); setVal(*n, "carga kN", in.load * 1e-3); setVal(*n, "desliza", slip);
                if (in.load < 200.0) lamp(*n, NetLamp::Fail, "en el aire");
                else if (slip > 0.25) lamp(*n, NetLamp::Warn, "patina");
                else lamp(*n, NetLamp::Ok, "agarra");
            }
            const bool braking = cmd && cmd->brake > 0.0;
            const bool bcut = i < cuts.wheelBrake.size() && cuts.wheelBrake[i];
            if (NetNode* n = N("freno_" + s)) {
                const double T = braking && !bcut ? cmd->brake * ws[i].brakeTorque : 0.0;
                setVal(*n, "par N·m", T);
                lamp(*n, bcut ? NetLamp::Fail : (braking ? NetLamp::Warn : NetLamp::Ok), bcut ? "linea cortada" : (braking ? "frenando" : "suelto"));
                if (NetLink* l = Lk("freno_" + s, "rueda_" + s)) l->value = T;
                if (NetLink* l = Lk("puesto", "freno_" + s)) l->value = cmd ? cmd->brake : 0.0;
            }
            if (NetNode* n = N("puntal_" + s)) {
                // Recorrido: dónde está la mangueta respecto a su montaje, a lo largo del puntal (+ sube).
                const glm::dvec3 mount = L.chassis->position + R * ws[i].hubLocal;
                const double travel = glm::dot(L.wheels->knuckle[i]->position - mount, up);
                setVal(*n, "recorrido cm", travel * 100.0); setVal(*n, "carga kN", in.load * 1e-3);
                if (i < out.size()) setVal(*n, "direccion °", out[i].steerRad * 180.0 / kPi);
                const bool scut = i < cuts.wheelSteer.size() && cuts.wheelSteer[i];
                if (scut) lamp(*n, NetLamp::Fail, "direccion cortada");
                else if (travel > ws[i].susp.travel - 0.02) lamp(*n, NetLamp::Warn, "a tope arriba");
                else if (travel < -(ws[i].susp.rest + 0.06)) lamp(*n, NetLamp::Warn, "colgando");
                else lamp(*n, NetLamp::Ok, "");
                if (NetLink* l = Lk("chasis", "puntal_" + s)) l->value = in.load * 1e-3;
                if (NetLink* l = Lk("puntal_" + s, "rueda_" + s)) l->value = in.load * 1e-3;
                if (NetLink* l = Lk("puesto", "puntal_" + s)) l->value = i < out.size() ? out[i].steerRad * 180.0 / kPi : 0.0;
            }
            if (NetLink* l = Lk("diferencial", "rueda_" + s)) l->value = (i < cuts.wheelDrive.size() && cuts.wheelDrive[i]) || cuts.drive ? 0.0 : in.spinTorque;
        }
    }
    if (L.marine && !L.marine->empty()) {   // (28-11) UN BARCO: motores, acoplamientos, reductoras, ejes, hélices, timones, el casco
        const auto& drives = *L.marine;
        const DriveCommand* mc = L.marineCmd;
        const std::vector<MarineCuts> mcuts = machineNetMarineCuts(net, drives);
        double fuelGs = 0.0;
        if (NetNode* n = N("puesto")) {
            if (mc) { setVal(*n, "gas", mc->throttle); setVal(*n, "marcha", mc->gear); setVal(*n, "timon °", mc->rudderDeg); }
            lamp(*n, NetLamp::Ok);
        }
        for (auto& n : net.nodes) {
            if (n.shaft < 0 && n.engine < 0) continue;
            // la línea de eje y, en ella, el motor
            int s = -1; size_t j = 0;
            for (size_t d = 0; d < drives.size() && s < 0; ++d)
                for (size_t k = 0; k < drives[d].engineIds.size(); ++k) if (n.kind == "engine" || n.kind == "fluid_coupling") if (drives[d].engineIds[k] == n.engine) { s = (int)d; j = k; break; }
            if (s < 0 && n.shaft >= 0 && n.shaft < (int)drives.size()) s = n.shaft;
            if (s < 0) continue;
            const MarineDrive& dr = drives[(size_t)s];
            const DriveOutput& o = dr.last();
            const MarineCuts& c = mcuts[(size_t)s];
            auto cutAt = [](const std::vector<char>& v, size_t k) { return k < v.size() && v[k]; };
            if (n.kind == "engine" && j < dr.engines().size()) {
                const PistonEngine& e = dr.engines()[j];
                const double rpm = rpmOf(e.omega());
                const EngineSpec& es = e.spec();
                setVal(n, "rpm", rpm); setVal(n, "potencia kW", e.readout().brakeTorque * e.omega() * 1e-3);
                fuelGs += e.readout().fuelKgPerS * 1e3;
                const double idle = es.governorIdleRpm > 0.0 ? es.governorIdleRpm : 600.0;
                if (cutAt(c.engineFuel, j)) lamp(n, NetLamp::Fail, "sin combustible");
                else if (rpm < 0.3 * idle) lamp(n, mc && mc->starter ? NetLamp::Warn : NetLamp::Off, mc && mc->starter ? "arrancando" : "parado");
                else if (cutAt(c.engineLoose, j)) lamp(n, NetLamp::Warn, "suelto del eje");
                else lamp(n, NetLamp::Ok, "en marcha");
            } else if (n.kind == "fluid_coupling") {
                const bool loose = cutAt(c.engineLoose, j);
                lamp(n, loose ? NetLamp::Fail : NetLamp::Ok, loose ? "desacoplado" : "");
            } else if (n.kind == "gearbox") {
                const int g = mc ? mc->gear : 0;
                setVal(n, "marcha", g); setVal(n, "relacion", dr.shaft().gearRatio);
                if (c.gear) lamp(n, NetLamp::Fail, "mando cortado");
                else lamp(n, g == 0 ? NetLamp::Off : NetLamp::Ok, g == 0 ? "punto muerto" : (g > 0 ? "avante" : "atras"));
            } else if (n.kind == "shaft") {
                setVal(n, "rpm", o.propRps * 60.0); setVal(n, "par kN·m", o.prop.torque * 1e-3);
                lamp(n, c.shaft || dr.noEngine ? NetLamp::Fail : (std::abs(o.propRps) > 0.05 ? NetLamp::Ok : NetLamp::Off), c.shaft ? "cadena cortada" : dr.noEngine ? "sin motor" : "");
            } else if (n.kind == "propeller") {
                setVal(n, "rpm", o.propRps * 60.0); setVal(n, "empuje kN", o.prop.thrust * 1e-3);
                if (!o.propWet) lamp(n, NetLamp::Warn, "fuera del agua");
                else lamp(n, std::abs(o.prop.thrust) > 1.0 ? NetLamp::Ok : NetLamp::Off, "");
            } else if (n.kind == "rudder") {
                const bool steered = !dr.rudders().empty() && dr.rudders().front().steered;
                setVal(n, "angulo °", steered && mc ? mc->rudderDeg : 0.0);
                if (!steered || c.rudder) lamp(n, NetLamp::Fail, !steered ? "sin mando" : "mando cortado");
                else lamp(n, NetLamp::Ok, "");
            } else if (n.kind == "starting_air" || n.kind == "starter_motor") {
                const bool on = mc && mc->starter && !c.starter;
                lamp(n, c.starter ? NetLamp::Fail : (on ? NetLamp::Warn : NetLamp::Off), c.starter ? "cortado" : (on ? "soplando" : ""));
            }
        }
        for (auto& l : net.links) {   // lo que pasa por cada enlace
            if (l.from < 0 || l.to < 0) continue;
            const NetNode& a = net.nodes[(size_t)l.from];
            const NetNode& b = net.nodes[(size_t)l.to];
            const int s = b.shaft >= 0 ? b.shaft : a.shaft;
            if (s < 0 || s >= (int)drives.size()) continue;
            const DriveOutput& o = drives[(size_t)s].last();
            if (l.type == NetPort::Load && b.kind == "hull") l.value = a.kind == "propeller" ? o.prop.thrust * 1e-3 : 0.0;
            else if (l.type == NetPort::Shaft && (b.kind == "propeller" || b.kind == "shaft")) l.value = l.cut ? 0.0 : o.prop.torque * 1e-3;
        }
        if (NetNode* n = N("deposito")) { setVal(*n, "consumo g/s", fuelGs); if (n->lamp == NetLamp::Off) lamp(*n, NetLamp::Ok, ""); }
        if (NetNode* n = N("casco")) {
            const double kn = L.chassis ? glm::length(L.chassis->velocity) * 1.9438 : 0.0;
            setVal(*n, "nudos", kn); lamp(*n, NetLamp::Ok, "");
        }
    }
    if (L.pivots && L.def && L.phys) {
        for (size_t i = 0; i < L.pivots->pivot.size(); ++i) {
            const VehiclePivot& pv = L.def->pivots[(size_t)L.pivots->pivot[i]];
            NetNode* n = N("art_" + pv.id);
            if (!n) continue;
            PhysicsEngine::RailInfo inf;
            const bool got = L.phys->railGet(L.pivots->rail[i], inf);
            setVal(*n, pv.slide ? "posicion m" : "angulo °", got ? inf.value : L.pivots->pos[i]);
            setVal(*n, "pedido", L.pivots->target[i]);
            setVal(*n, "fuerza kN", got ? inf.force * 1e-3 : 0.0);
            const bool ccut = i < cuts.pivotControl.size() && cuts.pivotControl[i];
            if (got && inf.broken) lamp(*n, NetLamp::Fail, "rota");
            else if (ccut) lamp(*n, NetLamp::Fail, "mando cortado");
            else if (got && inf.blocked) lamp(*n, NetLamp::Warn, "bloqueada");
            else if (std::abs(L.pivots->target[i] - L.pivots->pos[i]) > 1e-3) lamp(*n, NetLamp::Warn, "moviendose");
            else lamp(*n, NetLamp::Ok, "");
            if (NetLink* l = Lk("puesto", "art_" + pv.id)) l->value = L.pivots->target[i];
            if (NetLink* l = Lk("chasis", "art_" + pv.id)) l->value = got ? inf.force * 1e-3 : 0.0;
        }
    }
}

NetCuts machineNetCuts(const MachineNet& net, size_t nWheels, size_t nPivots) {
    NetCuts c;
    c.wheelDrive.assign(nWheels, false); c.wheelBrake.assign(nWheels, false); c.wheelSteer.assign(nWheels, false);
    c.pivotControl.assign(nPivots, false);
    for (const auto& l : net.links) {
        if (!l.cut || l.from < 0 || l.to < 0) continue;
        const NetNode& a = net.nodes[(size_t)l.from];
        const NetNode& b = net.nodes[(size_t)l.to];
        if (a.id == "deposito" && b.id == "motor") c.fuel = true;
        else if ((a.id == "motor" && b.id == "embrague") || (a.id == "embrague" && b.id == "caja") || (a.id == "caja" && b.id == "diferencial")) c.drive = true;
        else if (a.id == "arranque" || (a.id == "puesto" && b.id == "arranque")) c.starter = true;
        else if (a.id == "puesto" && b.id == "motor") c.throttle = true;
        else if (a.id == "puesto" && b.id == "caja") c.gear = true;
        else if (a.id == "diferencial" && b.kind == "wheel" && b.index >= 0 && (size_t)b.index < nWheels) c.wheelDrive[(size_t)b.index] = true;
        else if ((b.kind == "brake" || a.kind == "brake") && b.index >= 0 && (size_t)b.index < nWheels) c.wheelBrake[(size_t)b.index] = true;
        else if (a.id == "puesto" && b.kind == "strut" && b.index >= 0 && (size_t)b.index < nWheels) c.wheelSteer[(size_t)b.index] = true;
        else if (a.id == "puesto" && (b.kind == "hinge" || b.kind == "slider")) {
            // la articulación: su índice en el `PivotRig` es su orden entre los nodos art_
            int k = 0;
            for (size_t i = 0; i < net.nodes.size(); ++i) {
                if (net.nodes[i].kind != "hinge" && net.nodes[i].kind != "slider") continue;
                if ((int)i == l.to) { if ((size_t)k < nPivots) c.pivotControl[(size_t)k] = true; break; }
                ++k;
            }
        }
    }
    return c;
}

std::vector<MarineCuts> machineNetMarineCuts(const MachineNet& net, const std::vector<MarineDrive>& drives) {
    std::vector<MarineCuts> out(drives.size());
    for (size_t d = 0; d < drives.size(); ++d) {
        const size_t n = drives[d].engines().size();
        out[d].engineFuel.assign(n, 0); out[d].engineThrottle.assign(n, 0); out[d].engineLoose.assign(n, 0);
    }
    auto where = [&](int engine, size_t& d, size_t& k) {   // en qué eje y en qué puesto de ese eje va el motor
        for (d = 0; d < drives.size(); ++d) for (k = 0; k < drives[d].engineIds.size(); ++k) if (drives[d].engineIds[k] == engine) return true;
        return false;
    };
    for (const auto& l : net.links) {
        if (!l.cut || l.from < 0 || l.to < 0) continue;
        const NetNode& a = net.nodes[(size_t)l.from];
        const NetNode& b = net.nodes[(size_t)l.to];
        size_t d = 0, k = 0;
        if (l.type == NetPort::Fuel && b.kind == "engine" && where(b.engine, d, k)) out[d].engineFuel[k] = 1;
        else if (l.type == NetPort::Control && a.kind == "station" && b.kind == "engine" && where(b.engine, d, k)) out[d].engineThrottle[k] = 1;
        else if (l.type == NetPort::Shaft && (a.kind == "engine" || a.kind == "fluid_coupling") && b.kind != "engine" && where(a.engine, d, k)) out[d].engineLoose[k] = 1;
        else if (l.type == NetPort::Shaft && (a.kind == "starting_air" || a.kind == "starter_motor") && a.shaft >= 0 && a.shaft < (int)out.size()) out[(size_t)a.shaft].starter = true;
        else if (l.type == NetPort::Shaft && (a.kind == "gearbox" || a.kind == "shaft") && a.shaft >= 0 && a.shaft < (int)out.size()) out[(size_t)a.shaft].shaft = true;
        else if (l.type == NetPort::Control && a.kind == "station") {
            const int s = b.shaft;
            if (s < 0 || s >= (int)out.size()) continue;
            if (b.kind == "gearbox") out[(size_t)s].gear = true;
            else if (b.kind == "rudder") out[(size_t)s].rudder = true;
            else if (b.kind == "starting_air" || b.kind == "starter_motor") out[(size_t)s].starter = true;
        }
    }
    return out;
}

void applyNetCuts(const NetCuts& cuts, RoadCommand& cmd, WheelRig& wheels) {
    if (cuts.fuel) cmd.ignition = false;
    if (cuts.drive) cmd.gear = 0;
    if (cuts.throttle) cmd.throttle = 0.0;
    if (cuts.starter) cmd.starter = false;
    auto toChar = [](const std::vector<bool>& b) { return std::vector<char>(b.begin(), b.end()); };
    wheels.cutDrive = toChar(cuts.wheelDrive); wheels.cutBrake = toChar(cuts.wheelBrake); wheels.cutSteer = toChar(cuts.wheelSteer);
}

bool machineNetSetCut(MachineNet& net, const std::string& from, const std::string& to, bool cut) {
    const int i = net.link(from, to);
    if (i < 0 || !net.links[(size_t)i].cuttable) return false;
    net.links[(size_t)i].cut = cut;
    return true;
}

std::string machineNetText(const MachineNet& net) {
    static const char* lampTxt[] = { "  ", "OK", "!!", "XX" };
    std::string s = "red de " + net.name + ":\n";
    char b[256];
    for (const auto& n : net.nodes) {
        std::snprintf(b, sizeof b, "  [%s] %-24s %s", lampTxt[(int)n.lamp], n.id.c_str(), n.note.c_str());
        s += b;
        for (const auto& kv : n.values) { std::snprintf(b, sizeof b, " · %s %.2f", kv.first.c_str(), kv.second); s += b; }
        s += "\n";
    }
    for (const auto& l : net.links) {
        if (l.from < 0 || l.to < 0) continue;
        std::snprintf(b, sizeof b, "  %s -> %s (%s, %s)%s: %.2f %s\n", net.nodes[(size_t)l.from].id.c_str(), net.nodes[(size_t)l.to].id.c_str(),
                      netPortName(l.type), l.label.c_str(), l.cut ? " CORTADO" : "", l.value, l.unit.c_str());
        s += b;
    }
    return s;
}

} // namespace Haruka::Physics::Machine
