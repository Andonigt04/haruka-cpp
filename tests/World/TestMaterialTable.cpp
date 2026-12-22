// ================================================================================================
// LA TABLA DE MATERIALES (docs/guides/MATERIALES.md): carga, ids estables, validación y huella.
//
// Lo que se fija aquí es lo que necesita la simulación replicada en el dgs: que cliente y nodo, con el
// mismo archivo, acaben con la MISMA tabla (mismos ids, misma huella), y que un archivo roto NO deje
// una tabla a medias (cada lado simularía otra cosa) sino un error que diga dónde.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Haruka/World/Materials/MaterialTable.h"

using namespace Haruka::World::Materials;
using nlohmann::json;

namespace {

json base() {
    return json::parse(R"({
      "materials": {
        "snow":  { "phase": "granular", "densityKgM3": 300, "sinkM": 0.14, "speed": 0.62,
                   "blows": { "windMs": 5 },
                   "transitions": [ { "var": "tempC", "above": 0, "becomes": "water", "ratePerHour": 0.0005 } ] },
        "water": { "phase": "liquid", "densityKgM3": 1000,
                   "foam": { "shear": 10, "gain": 3 },
                   "transitions": [ { "var": "tempC", "below": 0, "becomes": "ice", "ratePerHour": 0.001 } ] },
        "ice":   { "phase": "solid", "densityKgM3": 917,
                   "transitions": [ { "var": "tempC", "above": 0, "becomes": "water" } ] },
        "lava":  { "phase": "liquid", "densityKgM3": 2600 },
        "basalt":{ "densityKgM3": 2900, "look": { "tint": [0.2, 0.2, 0.2] } },
        "leaves":{ "phase": "granular", "densityKgM3": 100,
                   "burns": { "ignitionC": 250, "rateMps": 0.01, "becomes": "ash" } },
        "ash":   { "phase": "granular", "densityKgM3": 600 }
      },
      "reactions": [ { "a": "water", "b": "lava", "becomes": ["basalt"] } ]
    })");
}

/// Carga `j`; devuelve los errores (vacío = cargó).
std::vector<std::string> errorsOf(const json& j, MaterialTable* out = nullptr) {
    MaterialTable t; std::vector<std::string> e;
    const bool ok = t.load(j, e);
    if (ok != e.empty()) e.push_back("load() devolvió " + std::string(ok ? "true con errores" : "false sin errores"));
    if (!ok && (t.size() != 0 || t.fingerprint() != 0)) e.push_back("una carga fallida dejó la tabla a medias");
    if (out) *out = t;
    return e;
}

bool mentions(const std::vector<std::string>& e, const std::string& what) {
    for (const auto& s : e) if (s.find(what) != std::string::npos) return true;
    return false;
}

} // namespace

void test_material_table_load() {
    beginTest("material_table_load");
    MaterialTable t;
    const auto e = errorsOf(base(), &t);
    for (const auto& s : e) std::printf("    %s\n", s.c_str());
    CHECK(e.empty(), "la tabla de ejemplo carga sin errores");
    CHECK(t.size() == 7, "siete materiales");

    // Ids estables: orden alfabético, desde 1; 0 es "nada".
    const char* order[] = { "ash", "basalt", "ice", "lava", "leaves", "snow", "water" };
    bool alpha = true;
    for (int i = 0; i < 7; ++i) alpha &= t.find(order[i]) == MaterialId(i + 1) && t.get(MaterialId(i + 1))->name == order[i];
    CHECK(alpha, "ids por orden alfabético desde 1");
    CHECK(t.find("nada") == kNone && t.get(kNone) == nullptr && t.get(99) == nullptr, "lo que no existe da kNone / nullptr");

    const Material* snow = t.byName("snow");
    CHECK(snow && snow->phase == Phase::Granular && snow->densityKgM3 == 300 && snow->sinkM == 0.14, "propiedades leídas");
    CHECK(snow && snow->cohesion == 0.0 && snow->reposeDeg == 34.0, "lo granular sin dato: sin cohesión, reposo de arena");
    CHECK(snow && snow->blows && snow->blow.windMs == 5, "la nieve vuela a partir de 5 m/s");
    CHECK(snow && snow->transitions.size() == 1 && snow->transitions[0].becomes == t.find("water") && snow->transitions[0].above, "la nieve funde en agua");
    const Material* leaves = t.byName("leaves");
    CHECK(leaves && leaves->burns && leaves->burn.becomes == t.find("ash"), "las hojas arden y dejan ceniza");
    const Material* basalt = t.byName("basalt");
    CHECK(basalt && basalt->phase == Phase::Solid && basalt->cohesion == 1.0, "sin phase: sólido");
    CHECK(t.byName("water")->foams && !t.byName("lava")->foams, "la espuma es del material que la declara");

    const Reaction* r1 = t.reaction(t.find("lava"), t.find("water"));
    const Reaction* r2 = t.reaction(t.find("water"), t.find("lava"));
    CHECK(r1 && r1 == r2 && r1->becomes.size() == 1 && r1->becomes[0] == t.find("basalt"), "la reacción se encuentra en cualquier orden");
    CHECK(t.reaction(t.find("snow"), t.find("ash")) == nullptr, "sin reacción declarada: nada");
}

void test_material_table_rejects() {
    beginTest("material_table_rejects");
    struct Case { const char* what; std::function<void(json&)> breakIt; const char* says; };
    const std::vector<Case> cases = {
        { "referencia a un material que no existe", [](json& j) { j["materials"]["leaves"]["burns"]["becomes"] = "humo"; }, "humo" },
        { "phase desconocida", [](json& j) { j["materials"]["ash"]["phase"] = "plasma"; }, "plasma" },
        { "fuera de rango", [](json& j) { j["materials"]["snow"]["speed"] = 3.0; }, "speed" },
        { "sin densidad", [](json& j) { j["materials"]["ash"].erase("densityKgM3"); }, "densityKgM3" },
        { "número que no es número", [](json& j) { j["materials"]["ash"]["friction"] = "mucho"; }, "friction" },
        { "above y below a la vez", [](json& j) { j["materials"]["ice"]["transitions"][0]["below"] = -5; }, "above O below" },
        { "variable desconocida", [](json& j) { j["materials"]["ice"]["transitions"][0]["var"] = "luz"; }, "luz" },
        { "transición a sí mismo", [](json& j) { j["materials"]["ice"]["transitions"][0]["becomes"] = "ice"; }, "sí mismo" },
        { "dos transiciones que oscilan", [](json& j) { j["materials"]["water"]["transitions"][0] = json{ {"var","tempC"}, {"below",5}, {"becomes","ice"} }; }, "oscilaría" },
        { "un sólido que vuela", [](json& j) { j["materials"]["basalt"]["blows"] = json{ {"windMs", 3} }; }, "blows" },
        { "espuma en un sólido", [](json& j) { j["materials"]["basalt"]["foam"] = json::object(); }, "foam" },
        { "lo que arde sin ignición", [](json& j) { j["materials"]["leaves"]["burns"].erase("ignitionC"); }, "ignitionC" },
        { "reacción repetida", [](json& j) { j["reactions"].push_back(json{ {"a","lava"}, {"b","water"}, {"becomes", {"ash"}} }); }, "ya tiene" },
        { "reacción sin productos", [](json& j) { j["reactions"][0]["becomes"] = json::array(); }, "becomes" },
        { "sin materiales", [](json& j) { j["materials"] = json::object(); }, "materials" },
    };
    for (const auto& c : cases) {
        json j = base(); c.breakIt(j);
        const auto e = errorsOf(j);
        const bool ok = !e.empty() && mentions(e, c.says) && !mentions(e, "a medias") && !mentions(e, "load() devolvió");
        if (!ok) { std::printf("    %s →", c.what); for (const auto& s : e) std::printf(" [%s]", s.c_str()); std::printf("\n"); }
        CHECK(ok, (std::string("rechaza: ") + c.what).c_str());
    }
    // Lo que SÍ es válido aunque lo parezca: agua→hielo bajo 0 y hielo→agua sobre 0 se tocan en 0 pero no se solapan.
    CHECK(errorsOf(base()).empty(), "umbrales que se tocan sin solaparse no son un bucle");
    // Varios errores a la vez: salen todos, no solo el primero.
    json j = base(); j["materials"]["ash"]["phase"] = "plasma"; j["materials"]["snow"]["speed"] = 3.0;
    CHECK(errorsOf(j).size() >= 2, "todos los errores, no solo el primero");
}

void test_material_table_fingerprint() {
    beginTest("material_table_fingerprint");
    MaterialTable a, b; std::vector<std::string> e;
    a.load(base(), e);
    // El mismo contenido con los materiales escritos en OTRO orden da la misma tabla (ids y huella no dependen del texto).
    std::string swapped = "{\"materials\":{" ;
    json src = base(); std::vector<std::string> keys;
    for (auto& [k, v] : src["materials"].items()) keys.insert(keys.begin(), k);   // al revés
    for (size_t i = 0; i < keys.size(); ++i) swapped += (i ? "," : "") + json(keys[i]).dump() + ":" + src["materials"][keys[i]].dump();
    swapped += "},\"reactions\":" + src["reactions"].dump() + "}";
    b.load(json::parse(swapped), e);
    CHECK(e.empty() && a.fingerprint() != 0 && a.fingerprint() == b.fingerprint(), "misma tabla → misma huella");

    json sim = base(); sim["materials"]["snow"]["transitions"][0]["ratePerHour"] = 0.0006;
    MaterialTable c; c.load(sim, e);
    CHECK(c.fingerprint() != a.fingerprint(), "cambiar algo que simula cambia la huella");

    json look = base(); look["materials"]["basalt"]["look"]["tint"] = { 0.9, 0.1, 0.1 }; look["materials"]["snow"]["sound"] = "otro";
    MaterialTable d; d.load(look, e);
    CHECK(d.fingerprint() == a.fingerprint(), "cambiar solo aspecto o sonido NO cambia la huella (no simula)");

    json added = base(); added["materials"]["aaa"] = json{ {"densityKgM3", 1} };
    MaterialTable f; f.load(added, e);
    CHECK(f.fingerprint() != a.fingerprint() && f.find("ash") == 2, "un material nuevo desplaza ids y cambia la huella");
}

void test_material_table_game_data() {
    beginTest("material_table_game_data");
    // Los datos del JUEGO, si el banco se construye dentro de su árbol (Survival copia assets/data a bin/assets).
#ifdef HARUKA_TEST_ASSET_DIR
    const std::string path = std::string(HARUKA_TEST_ASSET_DIR) + "data/materials.json";
#else
    const std::string path = "assets/data/materials.json";
#endif
    if (!std::ifstream(path)) { std::printf("    (sin %s: el banco no está en el árbol del juego)\n", path.c_str()); return; }
    MaterialTable t; std::vector<std::string> e;
    const bool ok = t.loadFile(path, e);
    for (const auto& s : e) std::printf("    %s\n", s.c_str());
    CHECK(ok, "el materials.json del juego carga sin errores");
    std::printf("    %zu materiales, %zu reacciones, huella %016llx\n", t.size(), t.reactions().size(), (unsigned long long)t.fingerprint());
    // Lo que ya existía en otras listas sigue igual al pasar a la tabla (digging.json, GroundLayer).
    const Material* sand = t.byName("sand");
    const Material* snow = t.byName("snow");
    CHECK(sand && sand->densityKgM3 == 1600 && sand->dig.impactJm3 == 2.0e6 && sand->dig.toolsJm3.at("shovel") == 14000, "la arena cuesta lo mismo que en digging.json");
    CHECK(snow && snow->sinkM == 0.14 && snow->speed == 0.62 && snow->markLifeS == 180, "la nieve hunde y frena como en GroundLayer");
}

HARUKA_REGISTER_TESTS(
    { "material_table_load", test_material_table_load },
    { "material_table_rejects", test_material_table_rejects },
    { "material_table_fingerprint", test_material_table_fingerprint },
    { "material_table_game_data", test_material_table_game_data },
);
