#include "Haruka/World/Materials/MaterialTable.h"

#include <algorithm>
#include <cmath>
#include <fstream>

#include <nlohmann/json.hpp>

namespace Haruka::World::Materials {

using nlohmann::json;

const char* phaseName(Phase p) {
    switch (p) {
        case Phase::Solid:    return "solid";
        case Phase::Granular: return "granular";
        case Phase::Liquid:   return "liquid";
        case Phase::Gas:      return "gas";
    }
    return "?";
}

namespace {

struct Reader {
    std::vector<std::string>& errors;
    const std::map<std::string, MaterialId>& ids;
    std::string where;

    void fail(const std::string& what) { errors.push_back(where + ": " + what); }

    /// Número opcional, dentro de [lo, hi]. Si falta, deja `out` como está.
    void num(const json& o, const char* key, double& out, double lo, double hi) {
        auto it = o.find(key);
        if (it == o.end()) return;
        if (!it->is_number()) { fail(std::string(key) + " no es un número"); return; }
        const double v = it->get<double>();
        if (!std::isfinite(v) || v < lo || v > hi) { fail(std::string(key) + " = " + it->dump() + " fuera de [" + json(lo).dump() + ", " + json(hi).dump() + "]"); return; }
        out = v;
    }
    void str(const json& o, const char* key, std::string& out) {
        auto it = o.find(key);
        if (it == o.end()) return;
        if (!it->is_string()) { fail(std::string(key) + " no es texto"); return; }
        out = it->get<std::string>();
    }
    /// Referencia a otro material, obligatoria.
    MaterialId ref(const json& o, const char* key) {
        auto it = o.find(key);
        if (it == o.end() || !it->is_string()) { fail(std::string(key) + " falta o no es el nombre de un material"); return kNone; }
        return name(it->get<std::string>(), key);
    }
    MaterialId name(const std::string& n, const char* key) {
        auto f = ids.find(n);
        if (f == ids.end()) { fail(std::string(key) + " = \"" + n + "\": no existe ese material"); return kNone; }
        return f->second;
    }
};

constexpr double kBig = 1e12;

void readMaterial(Reader& r, const json& o, Material& m) {
    if (!o.is_object()) { r.fail("no es un objeto"); return; }
    std::string phase = "solid";
    r.str(o, "phase", phase);
    if      (phase == "solid")    m.phase = Phase::Solid;
    else if (phase == "granular") m.phase = Phase::Granular;
    else if (phase == "liquid")   m.phase = Phase::Liquid;
    else if (phase == "gas")      m.phase = Phase::Gas;
    else r.fail("phase = \"" + phase + "\": tiene que ser solid, granular, liquid o gas");
    // Lo suelto y lo fluido no tienen cohesión ni ángulo de roca por defecto.
    if (m.phase != Phase::Solid) { m.cohesion = 0.0; m.reposeDeg = m.phase == Phase::Granular ? 34.0 : 0.0; }

    if (!o.contains("densityKgM3")) r.fail("falta densityKgM3");
    r.num(o, "densityKgM3", m.densityKgM3, 0.01, 30000.0);
    r.num(o, "grainM", m.grainM, 0.0, 10.0);
    r.num(o, "cohesion", m.cohesion, 0.0, 1.0);
    r.num(o, "reposeDeg", m.reposeDeg, 0.0, 90.0);
    r.num(o, "friction", m.friction, 0.0, 2.0);
    r.num(o, "sinkM", m.sinkM, 0.0, 5.0);
    r.num(o, "speed", m.speed, 0.01, 1.0);
    r.num(o, "markLifeS", m.markLifeS, 0.0, 1e7);
    r.num(o, "fertility", m.fertility, 0.0, 1.0);
    r.num(o, "absorbs", m.absorbs, 0.0, 1.0);
    r.num(o, "kgPerUnit", m.kgPerUnit, 0.0, 1e6);
    r.num(o, "breakJm2", m.breakJm2, 0.0, kBig);
    r.str(o, "item", m.item);
    r.str(o, "sound", m.sound);

    if (auto it = o.find("dig"); it != o.end()) {
        if (!it->is_object()) r.fail("dig no es un objeto");
        else {
            r.num(*it, "impactJm3", m.dig.impactJm3, 0.0, kBig);
            if (auto t = it->find("tools"); t != it->end()) {
                if (!t->is_object()) r.fail("dig.tools no es un objeto");
                else for (auto& [tool, v] : t->items()) {
                    if (!v.is_number() || v.get<double>() <= 0.0) r.fail("dig.tools." + tool + " tiene que ser J/m³ > 0");
                    else m.dig.toolsJm3[tool] = v.get<double>();
                }
            }
        }
    }
    if (auto it = o.find("look"); it != o.end()) {
        if (!it->is_object()) r.fail("look no es un objeto");
        else {
            r.str(*it, "albedo", m.look.albedo);
            r.str(*it, "normal", m.look.normal);
            double rough = m.look.roughness; r.num(*it, "roughness", rough, 0.0, 1.0); m.look.roughness = (float)rough;
            if (auto t = it->find("tint"); t != it->end()) {
                if (!t->is_array() || t->size() != 3) r.fail("look.tint tiene que ser [r, g, b]");
                else for (int k = 0; k < 3; ++k) {
                    if (!(*t)[k].is_number() || (*t)[k].get<double>() < 0.0 || (*t)[k].get<double>() > 4.0) r.fail("look.tint fuera de [0, 4]");
                    else m.look.tint[k] = (*t)[k].get<float>();
                }
            }
        }
    }
    if (auto it = o.find("burns"); it != o.end()) {
        if (!it->is_object()) r.fail("burns no es un objeto");
        else {
            m.burns = true;
            if (!it->contains("ignitionC") || !it->contains("rateMps")) r.fail("burns necesita ignitionC y rateMps");
            r.num(*it, "ignitionC", m.burn.ignitionC, -273.0, 5000.0);
            r.num(*it, "energyJkg", m.burn.energyJkg, 0.0, 1e9);
            r.num(*it, "rateMps", m.burn.rateMps, 1e-9, 10.0);
            r.num(*it, "yield", m.burn.yield, 0.0, 1.0);
            m.burn.becomes = r.ref(*it, "becomes");
        }
    }
    if (auto it = o.find("blows"); it != o.end()) {
        if (!it->is_object()) r.fail("blows no es un objeto");
        else {
            m.blows = true;
            if (m.phase == Phase::Solid) r.fail("blows en un sólido: solo vuela lo suelto (granular) o lo ligero");
            if (!it->contains("windMs")) r.fail("blows necesita windMs");
            r.num(*it, "windMs", m.blow.windMs, 0.01, 200.0);
        }
    }
    if (auto it = o.find("foam"); it != o.end()) {
        if (!it->is_object()) r.fail("foam no es un objeto");
        else {
            m.foams = true;
            if (m.phase != Phase::Liquid) r.fail("foam en algo que no es líquido");
            r.num(*it, "shear", m.foam.shear, 0.0, 1e4);
            r.num(*it, "gain", m.foam.gain, 0.0, 1e4);
            r.num(*it, "spray", m.foam.spray, 0.0, 1e4);
            r.num(*it, "life", m.foam.life, 0.0, 1e4);
            r.num(*it, "sprayV", m.foam.sprayV, 0.0, 1e3);
            r.num(*it, "settleS", m.foam.settleS, 0.0, 1e4);
        }
    }
    if (auto it = o.find("transitions"); it != o.end()) {
        if (!it->is_array()) r.fail("transitions no es una lista");
        else for (const auto& t : *it) {
            if (!t.is_object()) { r.fail("una transición no es un objeto"); continue; }
            Transition tr;
            std::string var; r.str(t, "var", var);
            if      (var == "tempC") tr.var = EnvVar::TempC;
            else if (var == "wet")   tr.var = EnvVar::Wet;
            else { r.fail("transición: var = \"" + var + "\": tiene que ser tempC o wet"); continue; }
            const bool hasA = t.contains("above"), hasB = t.contains("below");
            if (hasA == hasB) { r.fail("transición: pon above O below (uno y solo uno)"); continue; }
            tr.above = hasA;
            const double lo = tr.var == EnvVar::Wet ? 0.0 : -273.0, hi = tr.var == EnvVar::Wet ? 1.0 : 1e4;
            r.num(t, hasA ? "above" : "below", tr.threshold, lo, hi);
            r.num(t, "ratePerHour", tr.ratePerHour, 0.0, 1e4);
            tr.becomes = r.ref(t, "becomes");
            if (tr.becomes == m.id && m.id != kNone) r.fail("transición a sí mismo");
            m.transitions.push_back(tr);
        }
    }
}

/// ¿Las dos condiciones pueden cumplirse a la vez? (a→b y b→a con la misma variable: un bucle instantáneo).
bool overlaps(const Transition& x, const Transition& y) {
    if (x.var != y.var) return false;   // variables distintas: el juego decide el orden; no es un bucle seguro
    if (x.above == y.above) return true;
    const Transition& up = x.above ? x : y;
    const Transition& dn = x.above ? y : x;
    return dn.threshold > up.threshold;   // existe v con up.threshold < v < dn.threshold
}

struct Fnv {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, size_t n) { auto* c = (const unsigned char*)p; for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ull; } }
    void i64(int64_t v) { bytes(&v, sizeof v); }   // todas las plataformas del juego son little-endian
    void num(double v) { i64((int64_t)std::llround(v * 1e6)); }
    void text(const std::string& s) { i64((int64_t)s.size()); bytes(s.data(), s.size()); }
};

uint64_t fingerprintOf(const std::vector<Material>& ms, const std::vector<Reaction>& rs) {
    Fnv f;
    for (const auto& m : ms) {
        f.text(m.name); f.i64((int64_t)m.phase);
        for (double v : { m.densityKgM3, m.grainM, m.cohesion, m.reposeDeg, m.friction, m.sinkM, m.speed, m.markLifeS,
                          m.fertility, m.absorbs, m.kgPerUnit, m.dig.impactJm3, m.breakJm2 }) f.num(v);
        f.text(m.item);
        for (const auto& [tool, j] : m.dig.toolsJm3) { f.text(tool); f.num(j); }
        f.i64(m.burns); if (m.burns) { f.num(m.burn.ignitionC); f.num(m.burn.energyJkg); f.num(m.burn.rateMps); f.i64(m.burn.becomes); f.num(m.burn.yield); }
        f.i64(m.blows); if (m.blows) f.num(m.blow.windMs);
        f.i64((int64_t)m.transitions.size());
        for (const auto& t : m.transitions) { f.i64((int64_t)t.var); f.i64(t.above); f.num(t.threshold); f.i64(t.becomes); f.num(t.ratePerHour); }
        // Aspecto, sonido y espuma NO entran: no cambian la simulación, y un cliente puede tener otra textura.
    }
    f.i64((int64_t)rs.size());
    for (const auto& r : rs) { f.i64(r.a); f.i64(r.b); for (auto b : r.becomes) f.i64(b); f.i64(-1); }
    return f.h;
}

} // namespace

bool MaterialTable::load(const json& j, std::vector<std::string>& errors) {
    m_materials.clear(); m_reactions.clear(); m_fingerprint = 0;
    const size_t before = errors.size();
    auto mats = j.find("materials");
    if (!j.is_object() || mats == j.end() || !mats->is_object() || mats->empty()) {
        errors.push_back("materials: falta, o no es un objeto con al menos un material");
        return false;
    }
    // 1) Ids estables: orden alfabético (nlohmann ya ordena las claves de un objeto, pero no se depende de ello).
    std::vector<std::string> names;
    for (auto& [name, _] : mats->items()) if (name.empty() || name[0] != '_') names.push_back(name);
    std::sort(names.begin(), names.end());
    if (names.size() > 65534) { errors.push_back("materials: demasiados (máximo 65534)"); return false; }
    std::map<std::string, MaterialId> ids;
    for (size_t i = 0; i < names.size(); ++i) ids[names[i]] = MaterialId(i + 1);

    // 2) Cada material, ya con todos los nombres conocidos para resolver referencias.
    std::vector<Material> out(names.size());
    for (size_t i = 0; i < names.size(); ++i) {
        out[i].name = names[i]; out[i].id = MaterialId(i + 1);
        Reader r{ errors, ids, "materials." + names[i] };
        readMaterial(r, (*mats)[names[i]], out[i]);
    }
    // 3) Bucles instantáneos: a→b y b→a que pueden dispararse a la vez harían oscilar la celda cada tick.
    for (const auto& a : out) for (const auto& ta : a.transitions) {
        if (ta.becomes == kNone || ta.becomes <= a.id) continue;
        for (const auto& tb : out[ta.becomes - 1].transitions)
            if (tb.becomes == a.id && overlaps(ta, tb))
                errors.push_back("materials." + a.name + " ↔ " + out[ta.becomes - 1].name + ": sus transiciones se pueden cumplir a la vez (oscilaría)");
    }
    // 4) Reacciones de contacto.
    std::vector<Reaction> reactions;
    if (auto rs = j.find("reactions"); rs != j.end()) {
        if (!rs->is_array()) errors.push_back("reactions: no es una lista");
        else for (size_t k = 0; k < rs->size(); ++k) {
            const json& o = (*rs)[k];
            Reader r{ errors, ids, "reactions[" + std::to_string(k) + "]" };
            if (!o.is_object()) { r.fail("no es un objeto"); continue; }
            Reaction re; re.a = r.ref(o, "a"); re.b = r.ref(o, "b");
            if (re.a > re.b) std::swap(re.a, re.b);
            auto b = o.find("becomes");
            if (b == o.end() || !b->is_array() || b->empty()) r.fail("becomes tiene que ser una lista con al menos un material");
            else for (const auto& n : *b) {
                if (!n.is_string()) r.fail("becomes: cada producto es el nombre de un material");
                else re.becomes.push_back(r.name(n.get<std::string>(), "becomes"));
            }
            for (const auto& prev : reactions)
                if (prev.a == re.a && prev.b == re.b && re.a != kNone) r.fail("esta pareja ya tiene reacción");
            reactions.push_back(std::move(re));
        }
    }
    if (errors.size() != before) return false;
    m_materials = std::move(out);
    m_reactions = std::move(reactions);
    m_fingerprint = fingerprintOf(m_materials, m_reactions);
    return true;
}

bool MaterialTable::loadFile(const std::string& path, std::vector<std::string>& errors) {
    std::ifstream f(path);
    if (!f) { errors.push_back(path + ": no se puede abrir"); m_materials.clear(); m_reactions.clear(); m_fingerprint = 0; return false; }
    json j = json::parse(f, nullptr, false, true);   // sin excepciones; admite comentarios
    if (j.is_discarded()) { errors.push_back(path + ": no es JSON válido"); m_materials.clear(); m_reactions.clear(); m_fingerprint = 0; return false; }
    return load(j, errors);
}

const Material* MaterialTable::get(MaterialId id) const {
    return id == kNone || id > m_materials.size() ? nullptr : &m_materials[id - 1];
}

MaterialId MaterialTable::find(const std::string& name) const {
    auto it = std::lower_bound(m_materials.begin(), m_materials.end(), name, [](const Material& m, const std::string& n) { return m.name < n; });
    return it != m_materials.end() && it->name == name ? it->id : kNone;
}

const Reaction* MaterialTable::reaction(MaterialId a, MaterialId b) const {
    if (a > b) std::swap(a, b);
    for (const auto& r : m_reactions) if (r.a == a && r.b == b) return &r;
    return nullptr;
}

} // namespace Haruka::World::Materials
