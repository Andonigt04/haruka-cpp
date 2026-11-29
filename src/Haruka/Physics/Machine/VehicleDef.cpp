#include "Haruka/Physics/Machine/VehicleDef.h"
#include <functional>
#include <unordered_map>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

#include <nlohmann/json.hpp>

namespace Haruka::Physics::Machine {

void pivotPose(const VehicleDef& v, const std::vector<double>& anglesRad, int idx, glm::dquat& rot, glm::dvec3& off) {
    rot = glm::dquat(1.0, 0.0, 0.0, 0.0); off = glm::dvec3(0.0);
    // De la hoja a la raíz: x → q·x + t, con pose(i) = pose(padre) ∘ giro propio alrededor de su origen.
    for (int guard = 0; idx >= 0 && idx < (int)v.pivots.size() && guard < 16; ++guard) {
        const VehiclePivot& p = v.pivots[(size_t)idx];
        const double a = idx < (int)anglesRad.size() ? anglesRad[(size_t)idx] : 0.0;
        const glm::dquat q = glm::angleAxis(a, p.axis);
        const glm::dvec3 t = p.origin - q * p.origin;
        // (rot, off) ∘ (q, t) ya acumulado por debajo: primero el propio (más cerca de la pieza), luego el padre.
        off = q * off + t;
        rot = q * rot;
        idx = p.parent;
    }
}

namespace {
/// kg/m³ del material de una pieza: lo que desplaza es masa/densidad, no su caja.
double materialDensity(const std::string& m) {
    struct D { const char* n; double rho; };
    static const D table[] = {
        { "steel", 7850 }, { "forged_steel", 7850 }, { "stainless", 8000 }, { "cast_iron", 7200 },
        { "aluminium", 2700 }, { "bronze", 8800 }, { "copper", 8960 }, { "lead", 11340 }, { "babbitt", 7400 },
        { "grp", 1600 }, { "composite", 1800 }, { "wood", 700 }, { "glass", 2500 }, { "ceramic", 3000 },
        { "vinyl", 1300 }, { "rubber", 1100 }, { "brass", 8500 }, { "crystal", 2650 },
    };
    for (const auto& d : table) if (m == d.n) return d.rho;
    return 0.0;
}
glm::dvec3 vec3Of(const nlohmann::json& j, glm::dvec3 def) {
    if (!j.is_array() || j.size() != 3) return def;
    return { j[0].get<double>(), j[1].get<double>(), j[2].get<double>() };
}
}

double VehicleDef::totalMass() const {
    double m = 0.0;
    for (const auto& p : parts) m += p.part.massKg;
    return m;
}

bool loadVehicleJson(const std::string& path, VehicleDef& out, std::string* error) {
    std::ifstream f(path);
    if (!f) { if (error) *error = "no se abre " + path; return false; }
    nlohmann::json j;
    try { f >> j; } catch (const std::exception& e) { if (error) *error = e.what(); return false; }
    out = VehicleDef{};
    out.name = j.value("name", std::string());
    out.hullCell = j.value("hullCell", 0.1);
    if (j.contains("engine")) {
        const auto& e = j["engine"];
        EngineSpec& b = out.engineBase;
        b.cycle = e.value("cycle", std::string("four_stroke")) == "two_stroke" ? Cycle::TwoStroke : Cycle::FourStroke;
        b.ignition = e.value("ignition", std::string("spark")) == "compression" ? Ignition::Compression : Ignition::Spark;
        {
            const std::string fu = e.value("fuel", std::string("gasoline"));
            b.fuel = fu == "diesel" ? Fuel::diesel() : fu == "mana_oil" ? Fuel::manaOil() : Fuel::gasoline();
            b.fuel.lhvJkg = e.value("lhv", b.fuel.lhvJkg);       // (o el que diga el dato)
            b.fuel.stoichAFR = e.value("afr", b.fuel.stoichAFR);
        }
        b.burnDeg = e.value("burnDeg", b.burnDeg);
        b.advanceDeg = e.value("advanceDeg", b.advanceDeg);
        b.portDeg = e.value("portDeg", b.portDeg);
        b.idleRack = e.value("idleRack", b.idleRack);
        b.lambdaMin = e.value("lambdaMin", b.lambdaMin);
        if (e.contains("firingOrder") && e["firingOrder"].is_array()) {
            // Orden de encendido (cilindros desde 1) → PMS de encendido de cada uno, a intervalos iguales.
            const auto& fo = e["firingOrder"];
            const int n = (int)fo.size();
            b.firingDeg.assign(n, 0.0);
            for (int k = 0; k < n; ++k) {
                const int c = fo[k].get<int>() - 1;
                if (c >= 0 && c < n) b.firingDeg[c] = k * b.cycleDeg() / n;
            }
        }
    }
    // LOS PIVOTES (28-11): antes que las piezas, que los nombran.
    if (j.contains("pivots") && j["pivots"].is_array()) {
        for (const auto& pj : j["pivots"]) {
            VehiclePivot pv;
            pv.id = pj.value("id", std::string());
            pv.parentId = pj.value("parent", std::string());
            if (pj.contains("origin")) pv.origin = vec3Of(pj["origin"], pv.origin);
            if (pj.contains("axis")) pv.axis = glm::normalize(vec3Of(pj["axis"], pv.axis));
            pv.minDeg = pj.value("minDeg", pv.minDeg); pv.maxDeg = pj.value("maxDeg", pv.maxDeg);
            pv.rateDegS = pj.value("rateDegS", pv.rateDegS);
            const std::string mode = pj.value("mode", std::string("aim"));
            pv.spin = mode == "spin";
            pv.rudder = mode == "rudder";
            if (mode == "shaft") pv.shaft = pj.value("shaft", 0);
            pv.spinSign = pj.value("spinSign", 1.0);
            pv.rpm = pj.value("rpm", pv.rpm);
            pv.group = pj.value("group", std::string());
            pv.restDeg = pj.value("restDeg", 0.0);
            pv.physical = pj.value("physical", false);
            pv.slide = pj.value("joint", std::string("hinge")) == "slide";
            pv.minM = pj.value("minM", pv.minM); pv.maxM = pj.value("maxM", pv.maxM); pv.rateMs = pj.value("rateMs", pv.rateMs);
            pv.force = pj.value("force", pv.force);
            pv.restPos = pj.value("restPos", 0.0);
            out.pivots.push_back(std::move(pv));
        }
        for (auto& pv : out.pivots) {
            pv.parent = -1;
            for (size_t i = 0; i < out.pivots.size(); ++i) if (!pv.parentId.empty() && out.pivots[i].id == pv.parentId) pv.parent = (int)i;
        }
    }
    // (29-11) LA RED DECLARADA
    if (j.contains("net") && j["net"].is_object()) {
        const auto& nj = j["net"];
        if (nj.contains("nodes"))
            for (const auto& n : nj["nodes"]) {
                NetNodeDecl d; d.id = n.value("id", std::string()); d.kind = n.value("kind", std::string()); d.label = n.value("label", d.id);
                if (n.contains("parts")) for (const auto& p : n["parts"]) d.parts.push_back(p.get<std::string>());
                out.netNodes.push_back(std::move(d));
            }
        if (nj.contains("links"))
            for (const auto& l : nj["links"]) {
                NetLinkDecl d; d.from = l.value("from", std::string()); d.to = l.value("to", std::string());
                d.type = l.value("type", std::string()); d.label = l.value("label", std::string());
                out.netLinks.push_back(std::move(d));
            }
    }
    if (!j.contains("parts") || !j["parts"].is_array()) { if (error) *error = "sin parts"; return false; }
    for (const auto& pj : j["parts"]) {
        VehiclePart vp;
        vp.part.id = pj.value("id", std::string());
        vp.part.kind = pj.value("kind", std::string());
        vp.part.cylinder = pj.value("cyl", -1);
        vp.part.massKg = pj.value("mass", 0.0);
        vp.part.ok = pj.value("ok", true);
        vp.part.material = pj.value("material", std::string());
        vp.system = pj.value("system", std::string("hull"));
        vp.shape = pj.value("shape", std::string());
        if (pj.contains("corners") && pj["corners"].is_array() && pj["corners"].size() == 4)
            for (const auto& c : pj["corners"]) vp.corners.push_back(vec3Of(c, glm::dvec3(0.0)));
        if (pj.contains("color")) vp.color = vec3Of(pj["color"], vp.color);
        if (pj.contains("ports") && pj["ports"].is_array())
            for (const auto& e : pj["ports"]) {
                Game::Ports::Port port;
                if (Game::Ports::parsePortJson(e, port)) vp.ports.push_back(std::move(port));
            }
        vp.wheelOf = pj.value("wheelOf", -1);
        vp.hubOf = pj.value("hubOf", -1);
        if (pj.contains("pivot")) {
            const std::string pid = pj.value("pivot", std::string());
            for (size_t i = 0; i < out.pivots.size(); ++i) if (out.pivots[i].id == pid) vp.pivot = (int)i;
        }
        vp.engine = pj.value("engine", 0);
        vp.shaft = pj.value("shaft", 0);
        if (pj.contains("dims") && pj["dims"].is_object())
            for (auto it = pj["dims"].begin(); it != pj["dims"].end(); ++it)
                if (it.value().is_number()) vp.part.dims.emplace_back(it.key(), it.value().get<double>());
        if (pj.contains("pos")) vp.pos = vec3Of(pj["pos"], vp.pos);
        if (pj.contains("size")) vp.size = vec3Of(pj["size"], vp.size);
        if (pj.contains("rot") && pj["rot"].is_array() && pj["rot"].size() == 4)
            vp.rot = glm::normalize(glm::dquat(pj["rot"][0].get<double>(), pj["rot"][1].get<double>(),
                                               pj["rot"][2].get<double>(), pj["rot"][3].get<double>()));
        out.parts.push_back(std::move(vp));
    }
    return true;
}

bool isWheelBodyPart(const VehiclePart& p) {
    return p.part.kind == "wheel" || p.wheelOf >= 0 || p.hubOf >= 0 || p.part.kind == "suspension";
}

bool isOwnBodyPart(const VehicleDef& v, const VehiclePart& p) {
    if (isWheelBodyPart(p)) return true;
    return p.pivot >= 0 && p.pivot < (int)v.pivots.size() && v.pivots[(size_t)p.pivot].physical;
}

void buildVehicleBody(const VehicleDef& v, RigidBody& body, HullStats* stats) {
    body.shape = RigidBody::Shape::Compound;
    body.noDefaultDamping = true;   // (29-11) lo que frena a un vehículo son sus piezas, no el 0,05/s de serie de Jolt
    body.compound.clear();
    glm::dvec3 lo(std::numeric_limits<double>::max()), hi(-std::numeric_limits<double>::max());
    double mass = 0.0;
    for (const auto& p : v.parts) {
        if (!p.part.ok && p.part.massKg <= 0.0) continue;
        // (29-11) LO QUE VA CON UNA RUEDA no es del chasis: la rueda, lo que gira con ella (`wheelOf`: llanta, buje, tambor) y su muelle
        // (la mangueta) son CUERPOS PROPIOS, colgados por su puntal (`vehicleWheelBodies`). Su masa va en ellos.
        if (isOwnBodyPart(v, p)) continue;   // (y lo de una articulación física: su cuerpo)
        RigidBody::CompoundBox b;
        b.center = p.pos; b.rotation = p.rot; b.halfExtents = 0.5 * glm::max(p.size, glm::dvec3(1e-3));
        // Una pieza sin masa declarada pesa casi nada pero existe (si no, el reparto por pieza se cae).
        b.mass = std::max(p.part.massKg, 1e-3);
        // La hélice y el timón empujan/frenan por su modelo (BEM, perfil): sin piel, o frenarían dos veces.
        // (28-11: y su FORMA — palas y núcleo, `propeller_*` —, que solo se dibuja: el empuje es el de la pieza `propeller`.)
        b.skin = p.part.kind.rfind("propeller", 0) != 0 && p.part.kind != "rudder";
        // Lo que desplaza: `displacement` (m³) si la pieza lo dice (un depósito estanco desplaza su caja),
        // si no masa/densidad de su material; sin material conocido, la caja entera.
        const double rho = materialDensity(p.part.material);
        b.volume = p.part.dim("displacement", 0.0) > 0.0 ? p.part.dim("displacement") : (rho > 0.0 ? b.mass / rho : 0.0);
        mass += b.mass;
        body.compound.push_back(b);
        const glm::dmat3 r = glm::mat3_cast(p.rot);
        const glm::dvec3 ext = glm::abs(r[0]) * b.halfExtents.x + glm::abs(r[1]) * b.halfExtents.y + glm::abs(r[2]) * b.halfExtents.z;
        lo = glm::min(lo, p.pos - ext); hi = glm::max(hi, p.pos + ext);
    }
    body.mass = mass;
    // Envolvente centrada en el origen del barco (la usan la eslora de la fricción y la broad-phase).
    body.halfExtents = glm::max(glm::abs(lo), glm::abs(hi));
    body.radius = glm::length(body.halfExtents);
    buildHull(body, v.hullCell, stats);
}

std::vector<EnginePart> vehicleEngineParts(const VehicleDef& v, int engineIndex) {
    std::vector<EnginePart> out;
    for (const auto& p : v.parts) if (p.system == "engine" && p.engine == engineIndex) out.push_back(p.part);
    return out;
}

std::vector<int> vehicleShafts(const VehicleDef& v) {
    std::vector<int> s;
    for (const auto& p : v.parts)
        if (p.part.kind == "propeller" && std::find(s.begin(), s.end(), p.shaft) == s.end()) s.push_back(p.shaft);
    std::sort(s.begin(), s.end());
    return s;
}

std::vector<int> vehicleEnginesOn(const VehicleDef& v, int shaftIndex) {
    std::vector<int> e;
    for (const auto& p : v.parts)
        if (p.system == "engine" && p.shaft == shaftIndex && std::find(e.begin(), e.end(), p.engine) == e.end()) e.push_back(p.engine);
    std::sort(e.begin(), e.end());
    return e;
}

std::vector<MarineDrive> buildMarineDrives(const VehicleDef& v, std::vector<std::string>* issues) {
    std::vector<MarineDrive> out;
    auto note = [&](const std::string& m) { if (issues) issues->push_back(m); };
    // (28-11) LA RED DECLARADA MANDA (docs/VEHICULOS.md §16), como en tierra: un eje lleva los MOTORES que tienen un camino de EJES
    // (enlaces "shaft") hasta su hélice; un timón gobierna si el puesto le manda; el arranque mueve los motores a los que llega su eje.
    std::unordered_map<std::string, const VehiclePart*> byId;
    if (v.hasNet()) for (const auto& p : v.parts) byId[p.part.id] = &p;
    auto nodeWith = [&](const std::function<bool(const VehiclePart&)>& f) -> const NetNodeDecl* {
        for (const auto& n : v.netNodes) for (const auto& pid : n.parts) { auto it = byId.find(pid); if (it != byId.end() && f(*it->second)) return &n; }
        return nullptr;
    };
    auto shaftPath = [&](const std::string& a, const std::string& b) {
        std::vector<std::string> todo{ a }, seen{ a };
        while (!todo.empty()) {
            const std::string x = todo.back(); todo.pop_back();
            if (x == b) return true;
            for (const auto& l : v.netLinks)
                if (l.from == x && l.type == "shaft" && std::find(seen.begin(), seen.end(), l.to) == seen.end()) { seen.push_back(l.to); todo.push_back(l.to); }
        }
        return false;
    };
    auto engineOfNode = [&](const NetNodeDecl& n) {
        for (const auto& pid : n.parts) { auto it = byId.find(pid); if (it != byId.end() && it->second->system == "engine") return it->second->engine; }
        return -1;
    };
    for (int s : vehicleShafts(v)) {
        ShaftLine sh; std::vector<RudderMount> rd;
        buildMarineDrive(v, sh, rd, issues, s);
        std::vector<int> engs = vehicleEnginesOn(v, s);
        bool noEngine = false;
        if (v.hasNet()) {
            const NetNodeDecl* pn = nodeWith([&](const VehiclePart& p) { return p.part.kind == "propeller" && p.shaft == s; });
            engs.clear();
            if (pn)
                for (const auto& n : v.netNodes)
                    if (n.kind == "engine" && shaftPath(n.id, pn->id)) { const int k = engineOfNode(n); if (k >= 0 && std::find(engs.begin(), engs.end(), k) == engs.end()) engs.push_back(k); }
            if (engs.empty()) { noEngine = true; note("eje " + std::to_string(s) + ": en su red no le llega ningun motor (la helice gira suelta)"); }
            // los timones de este eje, en el orden de `buildMarineDrive`: gobiernan si el PUESTO les manda
            size_t r = 0;
            for (const auto& p : v.parts) {
                if (p.shaft != s || p.part.kind != "rudder" || !p.part.ok) continue;
                const NetNodeDecl* rn = v.netNodeOfPart(p.part.id);
                bool cmd = false;
                if (rn) for (const auto& l : v.netLinks) if (l.to == rn->id && l.type == "control") if (const NetNodeDecl* a = v.netNode(l.from)) cmd |= a->kind == "station";
                if (r < rd.size()) { rd[r].steered = cmd; if (!cmd) note("timon " + p.part.id + ": sin mando en su red (queda a la via)"); }
                ++r;
            }
            // el arranque: el de este eje, si su eje llega a alguno de sus motores
            const NetNodeDecl* st = nodeWith([&](const VehiclePart& p) { return (p.part.kind == "starter_motor" || p.part.kind == "starting_air_system") && p.shaft == s; });
            bool reaches = false;
            if (st) for (const auto& l : v.netLinks) if (l.from == st->id && l.type == "shaft") if (const NetNodeDecl* e = v.netNode(l.to)) reaches |= std::find(engs.begin(), engs.end(), engineOfNode(*e)) != engs.end();
            if (!reaches) { sh.starterTorque = 0.0; note("eje " + std::to_string(s) + ": su arranque no llega a sus motores"); }
        }
        std::vector<EngineSpec> specs;
        for (int k : engs) {
            std::vector<std::string> ei;
            specs.push_back(assembleEngine(vehicleEngineParts(v, k), v.engineBase, &ei));
            if (issues) for (auto& m : ei) issues->push_back("motor " + std::to_string(k) + ": " + m);
        }
        if (specs.empty() && !noEngine) note("eje " + std::to_string(s) + " sin motor");
        out.emplace_back(specs, sh, rd);
        out.back().engineIds = engs;
        out.back().noEngine = noEngine || specs.empty();
    }
    return out;
}

void buildMarineDrive(const VehicleDef& v, ShaftLine& shaft, std::vector<RudderMount>& rudders,
                      std::vector<std::string>* issues, int shaftIndex) {
    auto note = [&](const std::string& s) { if (issues) issues->push_back(s); };
    shaft = ShaftLine{};
    rudders.clear();
    bool prop = false, gear = false;
    for (const auto& p : v.parts) {
        if (p.shaft != shaftIndex) continue;
        const EnginePart& e = p.part;
        if (e.kind == "propeller") {
            prop = true;
            shaft.prop.diameterM = e.dim("diameter", shaft.prop.diameterM);
            shaft.prop.blades = (int)std::lround(e.dim("blades", shaft.prop.blades));
            shaft.prop.pitchRatio = e.dim("pitchRatio", shaft.prop.pitchRatio);
            shaft.prop.areaRatio = e.dim("areaRatio", shaft.prop.areaRatio);
            shaft.prop.hubRatio = e.dim("hubRatio", shaft.prop.hubRatio);
            shaft.prop.massKg = e.massKg;
            // Inercia de un disco de palas: ≈ m·(0,3·D)² si no la dice.
            shaft.prop.inertia = e.dim("inertia", e.massKg * std::pow(0.3 * shaft.prop.diameterM, 2.0));
            shaft.propLocal = p.pos;
            if (!e.ok) { shaft.prop.diameterM = 0.0; note("helice rota: no empuja"); }
        } else if (e.kind == "gearbox") {
            gear = true;
            shaft.gearRatio = e.dim("ratio", shaft.gearRatio);
            shaft.gearEff = e.dim("efficiency", shaft.gearEff);
        } else if (e.kind == "propeller_shaft") {
            shaft.shaftInertia = e.dim("inertia", 0.5 * e.massKg * std::pow(0.5 * std::min(p.size.y, p.size.z), 2.0));
            const glm::dvec3 ax = p.rot * glm::dvec3(1.0, 0.0, 0.0);
            shaft.axisLocal = glm::normalize(ax.x >= 0.0 ? ax : -ax);   // hacia proa
        } else if (e.kind == "starter_motor" || e.kind == "starting_air_system") {
            // Motor de arranque eléctrico (lancha) o botellas de aire comprimido (diésel grande): el par
            // que da a CADA motor del eje mientras se arranca.
            shaft.starterTorque = e.ok ? e.dim("torque", shaft.starterTorque) : 0.0;
        } else if (e.kind == "rudder" && e.ok) {
            RudderMount r;
            r.local = p.pos;
            r.spanLocal = glm::normalize(p.rot * glm::dvec3(0.0, 1.0, 0.0));
            r.chordLocal = glm::normalize(p.rot * glm::dvec3(-1.0, 0.0, 0.0));
            r.foil.span = p.size.y;
            r.foil.area = p.size.y * p.size.x;
            r.maxDeg = e.dim("maxDeg", r.maxDeg);
            rudders.push_back(r);
        }
    }
    if (!prop) note("sin helice");
    if (!gear) note("sin reductora: relacion de la base");
    if (rudders.empty()) note("sin timon");
}

} // namespace Haruka::Physics::Machine
