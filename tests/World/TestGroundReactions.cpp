// ================================================================================================
// LAS REACCIONES DEL CAMPO DE SUELO (World/Materials/GroundField.h, docs/guides/MATERIALES.md paso 4).
//
// Con un cielo y un terreno SINTÉTICOS se fija:
//   · los ejes de la rejilla en las 6 caras: el viento hacia una vecina lleva la arena a ESA vecina;
//   · el viento: lo suelto se mueve a sotavento, la masa se conserva al micrómetro, lo mojado no vuela;
//   · el fuego: se propaga de celda en celda, a favor del viento sí y en contra no, deja ceniza, y lo mojado no arde;
//   · deslizar: con más pendiente que el ángulo de reposo la capa baja a la vecina; con menos, nada se mueve;
//   · contacto: lava sobre nieve da basalto (y vapor, que se va);
//   · lo que pide el dgs: el mismo hash avanzando de golpe o a trocitos, y con los eventos en cualquier orden.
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
        "leaves": { "phase": "granular", "densityKgM3": 100, "reposeDeg": 45,
                    "burns": { "ignitionC": 250, "energyJkg": 1.6e7, "rateMps": 0.001, "becomes": "ash", "yield": 0.05 } },
        "ash":    { "phase": "granular", "densityKgM3": 600, "reposeDeg": 35 },
        "sand":   { "phase": "granular", "densityKgM3": 1600, "reposeDeg": 34, "blows": { "windMs": 6 } },
        "snow":   { "phase": "granular", "densityKgM3": 300, "reposeDeg": 40 },
        "lava":   { "phase": "liquid", "densityKgM3": 2600, "reposeDeg": 5 },
        "basalt": { "densityKgM3": 2900 },
        "steam":  { "phase": "gas", "densityKgM3": 0.6 }
      },
      "reactions": [ { "a": "lava", "b": "snow", "becomes": [ "basalt", "steam" ] } ] })"), e);
    for (const auto& s : e) std::printf("    tabla: %s\n", s.c_str());
    return t;
}

constexpr int kLevel = 12;
uint64_t cellAt(int face, uint32_t i, uint32_t j) { return (uint64_t(face) << 56) | (uint64_t(i) << 28) | uint64_t(j); }

struct Sky {
    glm::vec3 wind{0.0f}; float rain = 0.0f, tempC = 15.0f;
    GroundField::SkySample operator()(const glm::dvec3&, double, const GroundField::ClimateSample&) const {
        GroundField::SkySample s; s.tempC = tempC; s.rain = rain; s.wind = wind; return s;
    }
};

/// Terreno: cota = `k` · x del punto (en la cara 4, x crece con i). `k` grande = ladera empinada.
struct Ground {
    double k = 0.0; float tempC = 15.0f;
    GroundField::ClimateSample operator()(const glm::dvec3& d) const {
        GroundField::ClimateSample c; c.tempC = tempC; c.humidity = 0.3f; c.groundM = (float)(d.x * k); return c;
    }
};

GroundField make(const MaterialTable& t, Sky sky, Ground g = {}, double timeScale = 36.0) {
    GroundField f; GroundField::Config c;
    c.planetRadiusM = 6371000.0; c.cellLevel = kLevel; c.stepS = 60; c.timeScale = timeScale; c.snowMaterial = kNone;
    f.configure(c, &t, sky, g);
    return f;
}

int64_t of(const GroundField& f, uint64_t id, MaterialId m) {
    const auto* c = f.find(id); int64_t s = 0;
    if (c) for (const auto& l : c->layers) if (l.material == m) s += l.thick;
    return s;
}
MaterialId topOf(const GroundField& f, uint64_t id) {
    const auto* c = f.find(id);
    return c && !c->layers.empty() ? c->layers.back().material : kNone;
}

constexpr uint32_t kMid = 2048;

} // namespace

void test_ground_reactions_axes() {
    beginTest("ground_reactions_axes");
    const MaterialTable T = table();
    const MaterialId sand = T.find("sand");
    int ok = 0;
    for (int face = 0; face < 6; ++face) {
        for (int dir = 0; dir < 4; ++dir) {
            GroundField probe = make(T, Sky{});
            const uint64_t c0 = cellAt(face, kMid, kMid);
            const uint64_t nb[4] = { cellAt(face, kMid + 1, kMid), cellAt(face, kMid - 1, kMid),
                                     cellAt(face, kMid, kMid + 1), cellAt(face, kMid, kMid - 1) };
            // Viento de 20 m/s del centro de la celda hacia el de la vecina `dir`, tangente.
            const glm::dvec3 a = probe.centerOf(c0), b = probe.centerOf(nb[dir]);
            glm::dvec3 w = b - a; w -= a * glm::dot(w, a); w = glm::normalize(w) * 20.0;
            GroundField f = make(T, Sky{ glm::vec3(w) });
            f.touch(c0, 0); for (uint64_t n : nb) f.touch(n, 0);
            f.deposit(c0, sand, 0.5);
            f.advance(60);
            int64_t sum = of(f, c0, sand); bool right = of(f, nb[dir], sand) > 0;
            for (int k = 0; k < 4; ++k) { sum += of(f, nb[k], sand); if (k != dir && of(f, nb[k], sand) != 0) right = false; }
            ok += right && sum == 500000;
        }
    }
    std::printf("    24 vientos (6 caras x 4 vecinas): la arena va a la vecina del viento y se conserva en %d\n", ok);
    CHECK(ok == 24, "los ejes de la rejilla son los de la cara en las 6 caras");
}

void test_ground_reactions_wind() {
    beginTest("ground_reactions_wind");
    const MaterialTable T = table();
    const MaterialId sand = T.find("sand");
    auto run = [&](float rain, int64_t& before, int64_t& after, int64_t& downwind) {
        GroundField f = make(T, Sky{ glm::vec3(12.0f, 0.0f, 0.0f), rain });   // cara 4: +x = +i
        std::vector<uint64_t> ids;
        for (uint32_t i = kMid - 5; i <= kMid + 5; ++i) for (uint32_t j = kMid - 2; j <= kMid + 2; ++j) { ids.push_back(cellAt(4, i, j)); f.touch(ids.back(), 0); }
        f.advance(60);   // un paso antes: si llueve, el suelo ya está mojado cuando llega la arena
        for (uint32_t j = kMid - 2; j <= kMid + 2; ++j) f.deposit(cellAt(4, kMid, j), sand, 0.3);
        f.advance(120);  // aplica los depósitos (y un paso)
        before = 0; for (uint64_t id : ids) before += of(f, id, sand);
        f.advance(20 * 60);
        after = 0; downwind = 0;
        for (uint64_t id : ids) { after += of(f, id, sand); if (((id >> 28) & 0xFFFFFFF) > kMid) downwind += of(f, id, sand); }
    };
    int64_t b0, a0, d0, b1, a1, d1;
    run(0.0f, b0, a0, d0);
    run(1.0f, b1, a1, d1);
    std::printf("    seco: %lld µm antes, %lld después, %lld a sotavento · mojado: a sotavento %lld\n",
                (long long)b0, (long long)a0, (long long)d0, (long long)d1);
    // Lo que cruza el frente es un CAUDAL (kg por metro y segundo), no un espesor por hora: repartido en el ancho de la celda.
    const GroundField::Config ref;
    const double cell = 6371000.0 * 1.5707963267948966 / double(1u << kLevel);
    const double want = 5.0 * ref.blowKgPerMPerSPerMs * (12.0 - 6.0) * (18 * 60 * 36.0) / cell / 1600.0 * 1e6;
    std::printf("    a sotavento %lld µm; por el caudal, %.0f\n", (long long)d0, want);
    CHECK(d0 > 0.8 * want && d0 < 1.25 * want, "el viento lleva la arena a sotavento, a su caudal");
    CHECK(a0 == b0, "sin crear ni perder un micrómetro: lo que iría a una celda que no existe se queda en el borde");
    CHECK(d1 == 0 && a1 == b1, "la arena mojada no vuela (el umbral sube con la humedad)");
}

void test_ground_reactions_fire() {
    beginTest("ground_reactions_fire");
    const MaterialTable T = table();
    const MaterialId leaves = T.find("leaves"), ash = T.find("ash");
    auto run = [&](glm::vec3 wind, float rain, int& down, int& up, bool& ashOk) {
        GroundField f = make(T, Sky{ wind, rain });
        for (uint32_t i = kMid - 12; i <= kMid + 12; ++i) { const uint64_t id = cellAt(4, i, kMid); f.touch(id, 0); f.deposit(id, leaves, 0.05); }
        f.addHeat(cellAt(4, kMid, kMid), 800.0);   // una antorcha
        f.advance(12 * 60);
        down = up = 0; ashOk = true;
        for (uint32_t i = kMid - 12; i <= kMid + 12; ++i) {
            const uint64_t id = cellAt(4, i, kMid);
            const bool burnt = of(f, id, leaves) == 0;
            if (burnt && i > kMid) ++down;
            if (burnt && i < kMid) ++up;
            if (burnt && topOf(f, id) != ash) ashOk = false;
        }
    };
    int dN, uN, dW, uW, dR, uR; bool aN, aW, aR;
    run(glm::vec3(0.0f), 0.0f, dN, uN, aN);
    run(glm::vec3(5.0f, 0.0f, 0.0f), 0.0f, dW, uW, aW);   // 5 m/s hacia +i
    run(glm::vec3(0.0f), 1.0f, dR, uR, aR);
    std::printf("    12 pasos · sin viento: %d / %d celdas quemadas (+i / −i) · viento a +i: %d / %d · lloviendo: %d / %d\n",
                dN, uN, dW, uW, dR, uR);
    CHECK(dN >= 3 && dN == uN, "sin viento el fuego se propaga igual a los dos lados");
    CHECK(dW > uW && dW >= 6 && uW == 0, "con viento corre a sotavento y no avanza contra él");
    CHECK(aN && aW, "lo quemado deja ceniza encima");
    CHECK(dR == 0 && uR == 0, "lo mojado no arde");
}

void test_ground_reactions_slide() {
    beginTest("ground_reactions_slide");
    const MaterialTable T = table();
    const MaterialId snow = T.find("snow");
    auto run = [&](double k, int64_t& sum0, int64_t& sum1, double& shift) {
        GroundField f = make(T, Sky{ glm::vec3(0.0f), 0.0f, -10.0f }, Ground{ k, -10.0f });
        std::vector<uint64_t> ids;
        for (uint32_t i = kMid - 6; i <= kMid + 6; ++i) { ids.push_back(cellAt(4, i, kMid)); f.touch(ids.back(), 0); f.deposit(ids.back(), snow, 1.0); }
        f.advance(60);
        auto moment = [&](int64_t& s) { s = 0; double m = 0; for (uint64_t id : ids) { const int64_t v = of(f, id, snow); s += v; m += double(v) * double((id >> 28) & 0xFFFFFFF); } return m / double(std::max<int64_t>(s, 1)); };
        const double m0 = moment(sum0);
        f.advance(30 * 60);
        shift = moment(sum1) - m0;
    };
    int64_t s0, s1, g0, g1; double steep, gentle;
    run(1.0e7, s0, s1, steep);    // ~4,9 km de desnivel por celda de 2,4 km: mucho más que 40°
    run(1.0e6, g0, g1, gentle);   // ~0,5 km por celda: menos que 40°
    std::printf("    ladera empinada: el centro de la nieve baja %.3f celdas (masa %lld → %lld) · suave: %.6f celdas\n",
                -steep, (long long)s0, (long long)s1, -gentle);
    CHECK(steep < -0.05, "con más pendiente que el reposo la nieve baja hacia la parte baja (−i)");
    CHECK(s1 == s0, "sin perder masa");
    CHECK(gentle == 0.0 && g1 == g0, "con menos pendiente que el reposo no se mueve nada");
}

void test_ground_reactions_contact() {
    beginTest("ground_reactions_contact");
    const MaterialTable T = table();
    GroundField f = make(T, Sky{});
    const uint64_t id = cellAt(4, kMid, kMid);
    f.touch(id, 0);
    f.deposit(id, T.find("snow"), 0.3);
    f.advance(60);
    f.deposit(id, T.find("lava"), 0.1);
    f.advance(120);
    const double basalt = of(f, id, T.find("basalt")) * GroundField::kThickUnitM;
    const double snow = of(f, id, T.find("snow")) * GroundField::kThickUnitM;
    std::printf("    0,3 m de nieve + 0,1 m de lava → basalto %.4f m · nieve %.4f m · lava %.4f m\n",
                basalt, snow, of(f, id, T.find("lava")) * GroundField::kThickUnitM);
    CHECK(std::fabs(basalt - 0.1) < 1e-6 && std::fabs(snow - 0.2) < 1e-6, "lava sobre nieve: lo que se toca se vuelve basalto (el vapor se va)");
    CHECK(of(f, id, T.find("lava")) == 0 && topOf(f, id) == T.find("basalt"), "y el basalto queda encima");
}

void test_ground_reactions_replicated() {
    beginTest("ground_reactions_replicated");
    const MaterialTable T = table();
    auto scene = [&](bool reversed) {
        GroundField f = make(T, Sky{ glm::vec3(7.0f, 3.0f, 0.0f) }, Ground{ 1.0e7 });
        std::vector<uint64_t> ids;
        for (uint32_t i = kMid - 6; i <= kMid + 6; ++i) for (uint32_t j = kMid - 3; j <= kMid + 3; ++j) ids.push_back(cellAt(4, i, j));
        if (reversed) std::reverse(ids.begin(), ids.end());
        for (uint64_t id : ids) f.touch(id, 0);
        for (uint64_t id : ids) { f.deposit(id, T.find("leaves"), 0.05); f.deposit(id, T.find("sand"), 0.02); }
        f.addHeat(cellAt(4, kMid, kMid), 900.0);
        return f;
    };
    GroundField a = scene(false), b = scene(true);
    a.advance(40 * 60);
    size_t calls = 0;
    for (int s = 1; s <= 40; ++s) while (b.advance(s * 60.0, 7) > 0 && b.fieldStep() < s) ++calls;
    while (b.fieldStep() < a.fieldStep()) { b.advance(40 * 60, 7); ++calls; }
    std::printf("    de golpe vs %zu llamadas de 7 celdas-fase, eventos al revés: %016llx / %016llx\n",
                calls, (unsigned long long)a.hash(), (unsigned long long)b.hash());
    CHECK(a.hash() == b.hash() && a.fieldStep() == b.fieldStep(), "mismo estado bit a bit: no importa el presupuesto ni el orden de los eventos");
    // Y viaja: lo serializado y fundido en otro campo da el mismo hash.
    std::vector<uint64_t> all;
    for (uint32_t i = kMid - 6; i <= kMid + 6; ++i) for (uint32_t j = kMid - 3; j <= kMid + 3; ++j) all.push_back(cellAt(4, i, j));
    GroundField c = make(T, Sky{ glm::vec3(7.0f, 3.0f, 0.0f) }, Ground{ 1.0e7 });
    const auto bytes = a.serialize(all);
    CHECK(c.merge(bytes.data(), bytes.size()) && c.hash() == a.hash(), "el estado (calor y cota incluidos) viaja entero");
}

HARUKA_REGISTER_TESTS(
    { "ground_reactions_axes", test_ground_reactions_axes },
    { "ground_reactions_wind", test_ground_reactions_wind },
    { "ground_reactions_fire", test_ground_reactions_fire },
    { "ground_reactions_slide", test_ground_reactions_slide },
    { "ground_reactions_contact", test_ground_reactions_contact },
    { "ground_reactions_replicated", test_ground_reactions_replicated },
);
