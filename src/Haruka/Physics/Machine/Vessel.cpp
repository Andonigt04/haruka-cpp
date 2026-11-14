#include "Haruka/Physics/Machine/Vessel.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

#include <nlohmann/json.hpp>

namespace Haruka::Physics::Machine {

namespace {
/// kg/m³ del material de una pieza: lo que desplaza es masa/densidad, no su caja.
double materialDensity(const std::string& m) {
    struct D { const char* n; double rho; };
    static const D table[] = {
        { "steel", 7850 }, { "forged_steel", 7850 }, { "stainless", 8000 }, { "cast_iron", 7200 },
        { "aluminium", 2700 }, { "bronze", 8800 }, { "copper", 8960 }, { "lead", 11340 }, { "babbitt", 7400 },
        { "grp", 1600 }, { "composite", 1800 }, { "wood", 700 }, { "glass", 2500 }, { "ceramic", 3000 },
        { "vinyl", 1300 }, { "rubber", 1100 },
    };
    for (const auto& d : table) if (m == d.n) return d.rho;
    return 0.0;
}
glm::dvec3 vec3Of(const nlohmann::json& j, glm::dvec3 def) {
    if (!j.is_array() || j.size() != 3) return def;
    return { j[0].get<double>(), j[1].get<double>(), j[2].get<double>() };
}
}

double VesselDef::totalMass() const {
    double m = 0.0;
    for (const auto& p : parts) m += p.part.massKg;
    return m;
}

bool loadVesselJson(const std::string& path, VesselDef& out, std::string* error) {
    std::ifstream f(path);
    if (!f) { if (error) *error = "no se abre " + path; return false; }
    nlohmann::json j;
    try { f >> j; } catch (const std::exception& e) { if (error) *error = e.what(); return false; }
    out = VesselDef{};
    out.name = j.value("name", std::string());
    out.hullCell = j.value("hullCell", 0.1);
    if (j.contains("engine")) {
        const auto& e = j["engine"];
        EngineSpec& b = out.engineBase;
        b.cycle = e.value("cycle", std::string("four_stroke")) == "two_stroke" ? Cycle::TwoStroke : Cycle::FourStroke;
        b.ignition = e.value("ignition", std::string("spark")) == "compression" ? Ignition::Compression : Ignition::Spark;
        b.fuel = e.value("fuel", std::string("gasoline")) == "diesel" ? Fuel::diesel() : Fuel::gasoline();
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
    if (!j.contains("parts") || !j["parts"].is_array()) { if (error) *error = "sin parts"; return false; }
    for (const auto& pj : j["parts"]) {
        VesselPart vp;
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

void buildVesselBody(const VesselDef& v, RigidBody& body, HullStats* stats) {
    body.shape = RigidBody::Shape::Compound;
    body.compound.clear();
    glm::dvec3 lo(std::numeric_limits<double>::max()), hi(-std::numeric_limits<double>::max());
    double mass = 0.0;
    for (const auto& p : v.parts) {
        if (!p.part.ok && p.part.massKg <= 0.0) continue;
        RigidBody::CompoundBox b;
        b.center = p.pos; b.rotation = p.rot; b.halfExtents = 0.5 * glm::max(p.size, glm::dvec3(1e-3));
        // Una pieza sin masa declarada pesa casi nada pero existe (si no, el reparto por pieza se cae).
        b.mass = std::max(p.part.massKg, 1e-3);
        // La hélice y el timón empujan/frenan por su modelo (BEM, perfil): sin piel, o frenarían dos veces.
        b.skin = p.part.kind != "propeller" && p.part.kind != "rudder";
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

std::vector<EnginePart> vesselEngineParts(const VesselDef& v, int engineIndex) {
    std::vector<EnginePart> out;
    for (const auto& p : v.parts) if (p.system == "engine" && p.engine == engineIndex) out.push_back(p.part);
    return out;
}

std::vector<int> vesselShafts(const VesselDef& v) {
    std::vector<int> s;
    for (const auto& p : v.parts)
        if (p.part.kind == "propeller" && std::find(s.begin(), s.end(), p.shaft) == s.end()) s.push_back(p.shaft);
    std::sort(s.begin(), s.end());
    return s;
}

std::vector<int> vesselEnginesOn(const VesselDef& v, int shaftIndex) {
    std::vector<int> e;
    for (const auto& p : v.parts)
        if (p.system == "engine" && p.shaft == shaftIndex && std::find(e.begin(), e.end(), p.engine) == e.end()) e.push_back(p.engine);
    std::sort(e.begin(), e.end());
    return e;
}

std::vector<MarineDrive> buildVesselDrives(const VesselDef& v, std::vector<std::string>* issues) {
    std::vector<MarineDrive> out;
    for (int s : vesselShafts(v)) {
        ShaftLine sh; std::vector<RudderMount> rd;
        buildVesselDrive(v, sh, rd, issues, s);
        std::vector<EngineSpec> specs;
        for (int k : vesselEnginesOn(v, s)) {
            std::vector<std::string> ei;
            specs.push_back(assembleEngine(vesselEngineParts(v, k), v.engineBase, &ei));
            if (issues) for (auto& m : ei) issues->push_back("motor " + std::to_string(k) + ": " + m);
        }
        if (specs.empty() && issues) issues->push_back("eje " + std::to_string(s) + " sin motor");
        out.emplace_back(specs, sh, rd);
    }
    return out;
}

void buildVesselDrive(const VesselDef& v, ShaftLine& shaft, std::vector<RudderMount>& rudders,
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
