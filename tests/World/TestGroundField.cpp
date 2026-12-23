// ================================================================================================
// EL CAMPO DE SUELO (World/Materials/GroundField.h, docs/guides/MATERIALES.md paso 3).
//
// Con un cielo SINTÉTICO (sabemos cuándo nieva y qué temperatura hace) se fija:
//   · que nevar deja el espesor que dicen los datos, y que fundir es la transición de la tabla (nada de "nieve" en
//     el código), con lo fundido mojando el suelo;
//   · que la estimación de partida sale solo del clima fijo del sitio;
//   · lo que pide el dgs: el mismo resultado avanzando de golpe o a trocitos con presupuesto, y una celda recibida
//     por red sigue exactamente igual que la original; una tabla distinta o unos bytes rotos se rechazan;
//   · la pila: capas iguales se juntan, lo que pasa a sólido se apila, y se compacta al pasar del límite;
//   · que lo que se lee no tiene escalones en el borde de las celdas.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Haruka/World/Materials/GroundField.h"

using namespace Haruka::World::Materials;
using nlohmann::json;

namespace {

MaterialTable table() {
    MaterialTable t; std::vector<std::string> e;
    t.load(json::parse(R"({ "materials": {
        "snow":  { "phase": "granular", "densityKgM3": 300, "cohesion": 0.3,
                   "transitions": [ { "var": "tempC", "above": 0, "becomes": "water", "ratePerHour": 0.01 },
                                    { "var": "wet", "above": 0.9, "becomes": "slush" } ] },
        "slush": { "phase": "granular", "densityKgM3": 700 },
        "ash":   { "phase": "granular", "densityKgM3": 600 },
        "water": { "phase": "liquid", "densityKgM3": 1000,
                   "transitions": [ { "var": "tempC", "below": 0, "becomes": "ice" } ] },
        "ice":   { "densityKgM3": 917, "transitions": [ { "var": "tempC", "above": 0, "becomes": "water" } ] }
      } })"), e);
    for (const auto& s : e) std::printf("    tabla: %s\n", s.c_str());
    return t;
}

/// Un cielo controlado: nieva con `snow` mientras `t < snowUntil`; la temperatura es la del clima + `warm`.
struct FakeSky {
    double snowUntil = 0.0; float snow = 1.0f, rain = 0.0f, warm = 0.0f;
    GroundField::SkySample operator()(const glm::dvec3& dir, double t, const GroundField::ClimateSample& c) const {
        GroundField::SkySample s; s.tempC = c.tempC + warm + 0.3f * (float)dir.y;   // algo que varíe por sitio
        s.snow = t < snowUntil ? snow : 0.0f; s.rain = rain; return s;
    }
};

GroundField::ClimateSample coldAt(const glm::dvec3& d) {   // frío arriba (y > 0), templado abajo
    GroundField::ClimateSample c; c.tempC = d.y > 0 ? -8.0f : 12.0f; c.humidity = 0.6f; return c;
}

GroundField make(const MaterialTable& t, FakeSky sky, double timeScale = 1.0) {
    GroundField f; GroundField::Config c;
    c.planetRadiusM = 6371000.0; c.cellLevel = 12; c.stepS = 60; c.timeScale = timeScale; c.snowMaterial = t.find("snow"); c.snowfallMPerHour = 0.05;
    f.configure(c, &t, sky, coldAt);
    return f;
}

double topM(const GroundField& f, uint64_t id) {
    const auto* c = f.find(id);
    return c && !c->layers.empty() ? c->layers.back().thick * GroundField::kThickUnitM : 0.0;
}

const glm::dvec3 kWarmDir = glm::normalize(glm::dvec3(1.0, -0.3, 0.2));
const glm::dvec3 kColdDir = glm::normalize(glm::dvec3(1.0, 0.3, 0.2));

} // namespace

void test_ground_field_snow() {
    beginTest("ground_field_snow");
    const MaterialTable T = table();
    const auto snow = T.find("snow");

    // Partida: manto donde el clima fijo está bajo cero, nada donde no; y lo mismo la creen antes o después.
    GroundField f = make(T, FakeSky{});
    const uint64_t warm = f.cellOf(kWarmDir), cold = f.cellOf(kColdDir);
    f.touch(warm, 0); f.touch(cold, 0);
    const double start = topM(f, cold);
    std::printf("    manto de partida: frío %.3f m · templado %.3f m\n", start, topM(f, warm));
    CHECK(start > 0.2 && f.find(cold)->layers.back().material == snow, "donde el clima es bajo cero se empieza con manto de nieve");
    CHECK(f.find(warm)->layers.empty(), "donde no, se empieza sin nada encima");
    GroundField g = make(T, FakeSky{}); g.touch(cold, 5000);
    CHECK(g.find(cold)->layers.back().thick == f.find(cold)->layers.back().thick, "la partida no depende de en qué paso se crea la celda");

    // Nevar 1 h a intensidad 1 en el sitio templado (+0: el clima 12 °C no funde con warm -15).
    FakeSky sky; sky.snowUntil = 3600; sky.warm = -15.0f;
    GroundField s = make(T, sky); s.touch(warm, 0);
    s.advance(3600);   // pasos 1..60 en t = 60..3600; nieva mientras t < 3600 → 59 pasos
    std::printf("    1 h nevando a 0,05 m/h → %.5f m (59 pasos: %.5f)\n", topM(s, warm), 0.05 * 59 / 60);
    CHECK(std::fabs(topM(s, warm) - 0.05 * 59.0 / 60.0) < 0.00005, "nevar deja exactamente lo que dice la config (sin perder por redondeo)");

    // Fundir: la MISMA nieve con +20 °C (clima 12 + warm 8 → ~20 °C, 20 de exceso, 0,01 m/h/°C → 0,2 m/h).
    FakeSky hot; hot.warm = 8.0f;
    GroundField m = make(T, hot); m.touch(cold, 0);    // el sitio frío con su manto, ahora con calor: -8 + 8 = ~0..0,3 °C
    GroundField m2 = make(T, hot); m2.touch(warm, 0);
    GroundField::push(m2.touch(warm, 0).layers, snow, (int32_t)(0.1 / GroundField::kThickUnitM));
    m2.advance(2400);   // ~19,9 °C → ~0,2 m/h: 0,1 m en ~30 min; 40 para que acabe
    GroundField dry = make(T, hot); dry.touch(warm, 0); dry.advance(2400);   // la misma celda sin nieve
    std::printf("    0,1 m de nieve a ~20 °C, 40 min → %.4f m · humedad %.3f (sin nieve %.3f)\n", topM(m2, warm),
                m2.find(warm)->wet / 65535.0, dry.find(warm)->wet / 65535.0);
    CHECK(topM(m2, warm) < 0.01, "con calor la nieve se funde (transición de la tabla, no código de nieve)");
    CHECK(m2.find(warm)->wet > dry.find(warm)->wet + 1000 && m2.find(warm)->layers.empty(),
          "lo fundido (líquido) moja el suelo en vez de apilarse");

    // Escala de juego: con timeScale 36 la misma hora deja 36 veces más.
    GroundField fast = make(T, sky, 36.0); fast.touch(warm, 0);
    fast.advance(100);
    CHECK(std::fabs(topM(fast, warm) - 0.05 * 36.0 * 60.0 / 3600.0) < 0.002, "timeScale acelera lo que deja cada paso");
}

void test_ground_field_replicated() {
    beginTest("ground_field_replicated");
    const MaterialTable T = table();
    FakeSky sky; sky.snowUntil = 2000; sky.snow = 0.7f; sky.warm = 3.0f;

    // Muchas celdas en sitios distintos (unas frías, otras no).
    std::vector<uint64_t> ids;
    GroundField a = make(T, sky);
    for (int k = 0; k < 40; ++k) {
        const glm::dvec3 d = glm::normalize(glm::dvec3(1.0, std::sin(k * 0.37) * 0.8, std::cos(k * 0.53) * 0.8));
        ids.push_back(a.cellOf(d)); a.touch(ids.back(), 0);
    }
    GroundField b = a;   // mismo punto de partida
    a.advance(7200);
    // b: a trocitos, con un presupuesto ridículo y saltos de reloj irregulares (otro PC, otros fps).
    double t = 0; int calls = 0;
    while (t < 7200) { t = std::min(7200.0, t + 37.3); while (b.advance(t, 3) > 0) ++calls; ++calls; }
    std::printf("    de golpe vs %d llamadas con presupuesto de 3 pasos: %016llx / %016llx\n", calls,
                (unsigned long long)a.hash(), (unsigned long long)b.hash());
    CHECK(a.hash() == b.hash(), "el mismo resultado de golpe que a trocitos con presupuesto (no depende de los fps)");

    // Por red: el nodo manda las celdas; el cliente las recibe y sigue igual.
    GroundField client = make(T, sky);
    const auto bytes = a.serialize(ids);
    CHECK(client.merge(bytes.data(), bytes.size()), "las celdas recibidas se aceptan");
    CHECK(client.hash(ids) == a.hash(ids), "recibidas, son iguales bit a bit");
    a.advance(10800); client.advance(10800);
    CHECK(client.hash(ids) == a.hash(ids), "y siguen iguales al avanzar los dos por su cuenta");

    // Lo que NO se acepta: otra tabla (simularía otra cosa) y bytes rotos. Y no deja nada a medias.
    MaterialTable other = table(); { std::vector<std::string> e; json j = json::parse(R"({"materials":{"snow":{"densityKgM3":301}}})"); other.load(j, e); }
    GroundField wrong = make(other, sky);
    CHECK(!wrong.merge(bytes.data(), bytes.size()) && wrong.size() == 0, "con otra tabla se rechaza");
    GroundField cut = make(T, sky);
    CHECK(!cut.merge(bytes.data(), bytes.size() - 3) && cut.size() == 0, "bytes cortados: se rechaza todo, nada a medias");
}

void test_ground_field_stack() {
    beginTest("ground_field_stack");
    const MaterialTable T = table();
    const auto snow = T.find("snow"), ash = T.find("ash"), slush = T.find("slush");
    std::vector<GroundField::Layer> s;
    GroundField::push(s, ash, 100); GroundField::push(s, ash, 50);
    CHECK(s.size() == 1 && s[0].thick == 150, "el mismo material encima se junta en una capa");
    GroundField::push(s, snow, 200);
    CHECK(s.size() == 2 && s.back().material == snow, "otro material se apila encima");
    GroundField::push(s, ash, 0); GroundField::push(s, 0, 999);
    CHECK(s.size() == 2, "nada de espesor 0 ni de material nulo");
    int total = 0; for (const auto& l : s) total += l.thick;
    for (int k = 0; k < 20; ++k) GroundField::push(s, k % 2 ? snow : ash, 10);
    int after = 0; for (const auto& l : s) after += l.thick;
    CHECK((int)s.size() <= GroundField::kMaxLayers, "la pila no pasa del límite: lo de abajo se compacta");
    CHECK(after == total + 200, "compactar no pierde espesor");

    // Una transición a SÓLIDO apila (nieve empapada → aguanieve), y lo de debajo queda debajo.
    FakeSky wetSky; wetSky.rain = 1.0f; wetSky.warm = -30.0f;   // llueve mucho sin fundir (a -38 °C: solo para el test)
    GroundField f = make(T, wetSky);
    const uint64_t id = f.cellOf(kColdDir);
    auto& c = f.touch(id, 0);
    c.layers.clear(); GroundField::push(c.layers, ash, 300); GroundField::push(c.layers, snow, 400);
    f.advance(3600);
    const auto* cc = f.find(id);
    std::printf("    pila tras 1 h de lluvia: %zu capas, arriba %d\n", cc->layers.size(), cc->layers.empty() ? 0 : cc->layers.back().material);
    CHECK(cc->layers.size() == 2 && cc->layers[0].material == ash && cc->layers.back().material == slush,
          "con el suelo empapado la nieve de arriba pasa a aguanieve y la ceniza sigue debajo");
}

void test_ground_field_smooth() {
    beginTest("ground_field_smooth");
    const MaterialTable T = table();
    GroundField f = make(T, FakeSky{});
    // Una fila de celdas con espesores distintos; leer a lo largo no debe dar saltos en los bordes.
    const glm::dvec3 a = glm::normalize(glm::dvec3(1.0, 0.30, 0.0)), b = glm::normalize(glm::dvec3(1.0, 0.30, 0.004));
    for (int k = 0; k <= 400; ++k) {
        const glm::dvec3 d = glm::normalize(glm::mix(a, b, k / 400.0));
        auto& c = f.touch(f.cellOf(d), 0);
        c.layers.clear(); GroundField::push(c.layers, T.find("snow"), (int32_t)((0.1 + 0.09 * (f.cellOf(d) % 7)) / GroundField::kThickUnitM));
    }
    double worst = 0, prev = -1;
    for (int k = 0; k <= 4000; ++k) {
        const double v = f.coverAt(glm::normalize(glm::mix(a, b, k / 4000.0))).thicknessM;
        if (prev >= 0) worst = std::max(worst, std::fabs(v - prev));
        prev = v;
    }
    std::printf("    mayor salto entre lecturas vecinas: %.5f m (celdas de 0,1 a 0,64 m)\n", worst);
    CHECK(worst < 0.01, "el espesor leído es continuo: sin escalones en el borde de las celdas");
    CHECK(f.coverAt(glm::dvec3(0, 0, -1)).material == kNone, "donde no hay celda no hay nada encima");

    std::vector<std::string> e;
    const auto cfg = GroundField::Config::fromJson(json::parse(R"({ "snow": "snow", "stepS": 30, "timeScale": 36 })"), T, e);
    CHECK(e.empty() && cfg.snowMaterial == T.find("snow") && cfg.stepS == 30 && cfg.timeScale == 36, "el bloque ground se lee");
    GroundField::Config::fromJson(json::parse(R"({ "snow": "nieve", "stepS": -1 })"), T, e);
    CHECK(e.size() == 2, "y rechaza material desconocido y valores fuera de rango");
}

void test_ground_field_gpu_twin() {
    beginTest("ground_field_gpu_twin");
    const MaterialTable T = table();
    FakeSky sky; sky.snowUntil = 1500; sky.snow = 0.8f; sky.warm = -2.0f;
    GroundField f = make(T, sky);
    // Una zona de celdas materializadas, con nieve que ha ido cayendo, y alrededor celdas que NO existen.
    const glm::dvec3 c0 = glm::normalize(glm::dvec3(1.0, 0.31, 0.05));
    const double k = 2.0 / double(1 << 12);
    for (int y = -6; y <= 6; ++y) for (int x = -6; x <= 6; ++x) f.touch(f.cellOf(c0 + glm::dvec3(0, y * k * 0.7, x * k * 0.7)), 0);
    f.advance(3600);
    std::vector<uint32_t> packed; f.packGpu(packed);
    double worst = 0.0; int same = 0, total = 0;
    for (int y = -30; y <= 30; ++y) for (int x = -30; x <= 30; ++x) {
        const glm::dvec3 d = glm::normalize(c0 + glm::dvec3(0, y * k * 0.11, x * k * 0.11));
        const auto cpu = f.coverAt(d);
        if (cpu.material == kNone) continue;
        // ¿todas sus vecinas existen? (donde falta alguna, la GPU usa la estimación y la CPU 0: no se compara)
        bool inside = true;
        for (int dy = -1; dy <= 1 && inside; ++dy) for (int dx = -1; dx <= 1; ++dx)
            if (!f.find(f.cellOf(d + glm::dvec3(0, dy * k * 0.5, dx * k * 0.5)))) { inside = false; break; }
        if (!inside) continue;
        const auto gpu = GroundField::coverFromPacked(packed, d, 0.0f, 0.0f);
        ++total; same += gpu.material == cpu.material;
        worst = std::max(worst, (double)std::fabs(gpu.thicknessM - cpu.thicknessM));
    }
    std::printf("    %d puntos dentro: material igual en %d, mayor diferencia de espesor %.6f m\n", total, same, worst);
    CHECK(total > 200 && same == total, "el gemelo del shader lee el mismo material que el campo");
    CHECK(worst < 1e-4, "y el mismo espesor (< 0,1 mm: float frente a double)");

    // Una celda que no existe: la GPU usa la estimación con el clima del punto; al crearla, sale ese mismo manto.
    const glm::dvec3 far = glm::normalize(glm::dvec3(1.0, 0.6, -0.4));
    const auto cl = coldAt(far);
    const auto est = GroundField::coverFromPacked(packed, far, cl.tempC, cl.humidity);
    f.touch(f.cellOf(far), 0);
    const double made = topM(f, f.cellOf(far));
    std::printf("    celda sin crear: estimación %.4f m · al crearla %.4f m\n", est.thicknessM, made);
    CHECK(est.material == T.find("snow") && std::fabs(est.thicknessM - made) < 1e-3, "la estimación de una celda sin crear es lo que tendrá al crearse");
    std::vector<uint32_t> none; GroundField().packGpu(none);
    CHECK(GroundField::coverFromPacked(none, far, 20.0f, 0.5f).material == kNone, "sin campo y sin frío: nada encima");
}

HARUKA_REGISTER_TESTS(
    { "ground_field_snow", test_ground_field_snow },
    { "ground_field_replicated", test_ground_field_replicated },
    { "ground_field_stack", test_ground_field_stack },
    { "ground_field_smooth", test_ground_field_smooth },
    { "ground_field_gpu_twin", test_ground_field_gpu_twin },
);
