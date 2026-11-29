// ================================================================================================
// Propagación (Core/Propagation): por dónde va el sonido y cuánto llega — muros, puertas abiertas y
// cerradas, colinas. Escenas montadas a mano sobre el núcleo PURO (`Propagation::Scene`), sin motor.
//
// La habitación: 10 × 10 m, muros de mampostería de 20 cm y 3 m de alto, suelo y techo. En el muro
// sur (z = −5) un HUECO de puerta de 1 × 2,2 m: dos paños a los lados y un dintel encima. La HOJA es
// madera de 4 cm (≈ 28 kg/m²): cerrada ocupa el hueco; abierta es la MISMA hoja girada 90° sobre la
// bisagra (x = −0,5) — una puerta no es un caso especial, es un obstáculo que la física mueve.
// La fuente está dentro (0, 1,5, 0); el oído fuera, a 7 m de la puerta (0, 1,5, −12).
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Core/Propagation.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Audio/SoundPoints.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using Haruka::Core::Propagation;
using Haruka::Physics::StaticOBB;

namespace {

StaticOBB box(glm::dvec3 c, glm::dvec3 he, float kgM2 = 0.0f, glm::dmat3 rot = glm::dmat3(1.0)) {
    StaticOBB o;
    o.center = c; o.halfExtents = he; o.rot = rot; o.surfaceDensityKgM2 = kgM2;
    return o;
}

glm::dmat3 rotY(double rad) {
    const double c = std::cos(rad), s = std::sin(rad);
    return glm::dmat3(c, 0, -s,  0, 1, 0,  s, 0, c);   // columnas: x', y', z'
}

constexpr float kWoodDoorKgM2 = 0.04f * 700.0f;   // 4 cm de roble ≈ 28 kg/m²

enum class Door { Sealed, Open, Closed, Opened };

/// La habitación, con el muro sur según `door`.
std::vector<StaticOBB> room(Door door) {
    std::vector<StaticOBB> w;
    const double H = 1.5, T = 0.1;                                   // media altura, medio grosor
    w.push_back(box({ 0, H, 5 },  { 5 + T, H, T }));                 // norte
    w.push_back(box({ 5, H, 0 },  { T, H, 5 }));                     // este
    w.push_back(box({ -5, H, 0 }, { T, H, 5 }));                     // oeste
    w.push_back(box({ 0, 3.0 + T, 0 }, { 5 + T, T, 5 + T }));        // techo
    w.push_back(box({ 0, -T, 0 }, { 5 + T, T, 5 + T }));             // suelo
    if (door == Door::Sealed) {
        w.push_back(box({ 0, H, -5 }, { 5 + T, H, T }));             // muro sur entero
        return w;
    }
    // Muro sur con hueco x ∈ [−0,5, 0,5], y ∈ [0, 2,2].
    w.push_back(box({ -2.75, H, -5 }, { 2.25 + T, H, T }));          // paño oeste: x ∈ [−5,1, −0,5]
    w.push_back(box({ 2.75, H, -5 },  { 2.25 + T, H, T }));          // paño este:  x ∈ [0,5, 5,1]
    w.push_back(box({ 0, 2.6, -5 },   { 0.5, 0.4, T }));             // dintel: y ∈ [2,2, 3]
    if (door == Door::Closed)
        w.push_back(box({ 0, 1.1, -5 }, { 0.49, 1.1, 0.02 }, kWoodDoorKgM2));
    if (door == Door::Opened) {
        // La misma hoja girada 90° sobre la bisagra (x = −0,5): ahora va hacia dentro, pegada al paño oeste.
        w.push_back(box({ -0.5 + 0.02, 1.1, -5 + 0.49 }, { 0.49, 1.1, 0.02 }, kWoodDoorKgM2, rotY(-1.5707963)));
    }
    return w;
}

Propagation::Scene sceneOf(const std::vector<StaticOBB>& obs) {
    Propagation::Scene s;
    s.obstacles = &obs;
    s.groundHeight = [](const glm::dvec3&) { return 0.0; };          // suelo plano en y = 0
    return s;
}

const glm::dvec3 kInside(0, 1.5, 0), kOutside(0, 1.5, -12);

float hear(Door d, glm::dvec3 from = kInside, glm::dvec3 to = kOutside) {
    const auto obs = room(d);
    return Propagation::through(sceneOf(obs), from, to);
}

} // namespace

// Lo básico: sin nada en medio llega todo y el camino es recto.
void test_propagation_free_field() {
    beginTest("propagation_free_field");
    std::vector<StaticOBB> none;
    const auto s = sceneOf(none);
    const auto p = Propagation::path(s, kInside, kOutside);
    CHECK(p.size() == 2, "sin obstáculos el camino es recto (A, B)");
    CHECK(std::fabs(Propagation::through(s, kInside, kOutside) - 1.0f) < 1e-6f, "sin obstáculos llega todo (1)");
}

// Ley de masas: el orden entre materiales y el grosor.
void test_propagation_mass_law() {
    beginTest("propagation_mass_law");
    const double door = Propagation::massLawLossDb(kWoodDoorKgM2);
    const double brick = Propagation::massLawLossDb(2000.0 * 0.2);
    std::printf("    TL @500 Hz: puerta de madera 4 cm %.1f dB, muro de 20 cm %.1f dB\n", door, brick);
    CHECK(door > 25.0 && door < 45.0, "una puerta de madera de 4 cm pierde 25-45 dB (ley de masas)");
    CHECK(brick > door + 15.0, "un muro de 20 cm aísla bastante más que la puerta");
    const StaticOBB thin = box({ 0, 0, 0 }, { 1, 1, 0.05 }), thick = box({ 0, 0, 0 }, { 1, 1, 0.20 });
    CHECK(Propagation::transmission(thick) < Propagation::transmission(thin),
          "densidad desconocida: un muro más GRUESO deja pasar menos");
    CHECK(Propagation::massLawLossDb(200.0, 1000.0) > Propagation::massLawLossDb(200.0, 250.0),
          "los agudos se pierden más que los graves (+6 dB por octava)");
}

// La habitación, en sus cuatro estados.
void test_propagation_room_doors() {
    beginTest("propagation_room_doors");
    const float sealed = hear(Door::Sealed), open = hear(Door::Open);
    const float closed = hear(Door::Closed), opened = hear(Door::Opened);
    std::printf("    sellada %.5f · puerta cerrada (madera) %.4f · hueco abierto %.3f · puerta girada %.3f\n",
                sealed, closed, open, opened);

    CHECK(sealed < 0.005f, "habitación SELLADA de mampostería: casi nada (lo que atraviesa la piedra)");
    CHECK(sealed > 0.0f, "...pero no un cero exacto: el sonido atraviesa muros, atenuado");
    CHECK(closed > sealed * 3.0f, "con la puerta de madera CERRADA se oye más que con el muro entero");
    CHECK(closed < 0.05f, "...y aun así muy poco: la puerta cerrada aísla ~35 dB");
    CHECK(open > 0.3f, "con el hueco ABIERTO llega de verdad (rodeando por la puerta)");
    CHECK(open > closed * 10.0f, "abrir la puerta cambia el orden de magnitud");
    CHECK(std::fabs(opened - open) < 0.1f * open,
          "la hoja GIRADA sobre la bisagra suena como el hueco abierto (la física manda, no un flag)");

    // El camino sale por la puerta: algún tramo cruza el plano del muro sur DENTRO del hueco.
    const auto obs = room(Door::Open);
    const auto p = Propagation::path(sceneOf(obs), kInside, kOutside);
    bool viaDoor = false;
    for (size_t i = 1; i < p.size(); ++i) {
        const glm::dvec3 a = p[i - 1], b = p[i];
        if ((a.z + 5.0) * (b.z + 5.0) > 0.0) continue;               // no cruza z = −5
        const double t = (-5.0 - a.z) / (b.z - a.z);
        const glm::dvec3 x = a + (b - a) * t;
        if (std::fabs(x.x) < 0.5 && x.y > 0.0 && x.y < 2.2) viaDoor = true;
    }
    CHECK(!p.empty() && viaDoor, "el camino del sonido cruza el muro POR el hueco de la puerta");

    const auto closedObs = room(Door::Closed);
    CHECK(Propagation::path(sceneOf(closedObs), kInside, kOutside).empty(),
          "con la puerta cerrada no hay camino RODEANDO (solo atravesando)");
}

// Desde fuera, frente a la puerta abierta o detrás del muro: el rodeo largo llega menos.
void test_propagation_room_geometry() {
    beginTest("propagation_room_geometry");
    const glm::dvec3 facing(0, 1.5, -8), behindWall(4, 1.5, -8), behindNorth(0, 1.5, 9);
    const float f = hear(Door::Open, kInside, facing);
    const float side = hear(Door::Open, kInside, behindWall);
    const float back = hear(Door::Open, kInside, behindNorth);
    std::printf("    frente a la puerta %.3f · de lado %.3f · detrás del muro norte %.3f\n", f, side, back);
    CHECK(f > side, "frente a la puerta se oye más que de lado (el desvío es más corto)");
    CHECK(side > back, "y de lado más que detrás del muro opuesto (allí hay que rodear la casa)");
}

// Un muro suelto: el sonido lo rodea por el extremo.
void test_propagation_free_standing_wall() {
    beginTest("propagation_free_standing_wall");
    // ALTO (20 m) a propósito: un muro de 3 m se rodea por ENCIMA (difracción por la arista superior,
    // que es física), y entonces su anchura no importa — lo que se mide aquí es el rodeo lateral.
    std::vector<StaticOBB> w = { box({ 0, 10.0, 0 }, { 3.0, 10.0, 0.1 }) };   // 6 m de ancho, 20 de alto
    const auto s = sceneOf(w);
    const glm::dvec3 a(0, 1.5, -4), b(0, 1.5, 4);
    const auto p = Propagation::path(s, a, b);
    const float t = Propagation::through(s, a, b);
    std::printf("    muro suelto: camino de %zu puntos, llega %.3f\n", p.size(), t);
    CHECK(p.size() >= 3, "el camino rodea el muro (pasa por una esquina)");
    CHECK(t > 0.3f && t < 1.0f, "llega bastante, pero menos que sin muro");
    std::vector<StaticOBB> wide = { box({ 0, 10.0, 0 }, { 30.0, 10.0, 0.1 }) };
    CHECK(Propagation::through(sceneOf(wide), a, b) < t, "un muro más ancho obliga a rodear más: llega menos");
}

// Una colina en medio (terreno, no obstáculo).
void test_propagation_hill() {
    beginTest("propagation_hill");
    std::vector<StaticOBB> none;
    Propagation::Scene s;
    s.obstacles = &none;
    s.groundHeight = [](const glm::dvec3& p) { return 12.0 * std::exp(-(p.z * p.z) / (2.0 * 6.0 * 6.0)); };
    const glm::dvec3 a(0, 1.5, -40), b(0, 1.5, 40);
    const auto p = Propagation::path(s, a, b);
    const float t = Propagation::through(s, a, b);
    std::printf("    colina de 12 m: camino de %zu puntos, llega %.3f\n", p.size(), t);
    CHECK(!p.empty() && p.size() >= 3, "el camino rodea o sobrevuela la colina");
    CHECK(t > 0.0f && t < 1.0f, "la colina quita parte de la señal, no toda");
}

// Integración: los puntos de sonido del juego se oyen A TRAVES de la propagación — un fuego que
// crepita dentro de la habitación, oído desde fuera, con la puerta en cada estado.
void test_propagation_sound_points_door() {
    beginTest("propagation_sound_points_door");
    auto gainFor = [](Door d) {
        const auto obs = room(d);
        const auto scene = sceneOf(obs);
        Haruka::Audio::SoundPoints sp;
        sp.setOcclusion([&](const glm::dvec3& from, const glm::dvec3& to) { return Propagation::through(scene, from, to); });
        sp.add(kInside, Haruka::Audio::Sound::Leaves, 1.0f);
        for (int i = 0; i < 90; ++i) sp.update(kOutside, glm::vec3(0, 1, 0), 1.0f / 60.0f);
        float g = 0.0f;
        for (const auto& v : sp.voices()) if (v.active) g = std::max(g, v.gain);
        return g;
    };
    const float open = gainFor(Door::Open), closed = gainFor(Door::Closed), sealed = gainFor(Door::Sealed);
    std::printf("    voz del fuego desde fuera: hueco abierto %.4f · puerta cerrada %.5f · sellada %.5f\n",
                open, closed, sealed);
    CHECK(open > closed * 10.0f, "con la puerta abierta el fuego de dentro se oye >10x mas que cerrada");
    CHECK(closed >= sealed, "y cerrada (madera) al menos tanto como tras el muro entero");
}

// Coste: un pueblo de 60 obstáculos, el sonido de una casa a otra.
void test_propagation_cost() {
    beginTest("propagation_cost");
    std::vector<StaticOBB> village;
    for (int i = 0; i < 6; ++i)
        for (const auto& o : room(i % 2 ? Door::Open : Door::Closed)) {
            StaticOBB m = o; m.center.x += 20.0 * i; village.push_back(m);
        }
    const auto s = sceneOf(village);
    const auto t0 = std::chrono::steady_clock::now();
    const int N = 50;
    float sum = 0.0f;
    for (int i = 0; i < N; ++i) sum += Propagation::through(s, { 20.0, 1.5, 0.0 }, { 20.0 * 3 + 0.3 * i, 1.5, -12.0 });
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / N;
    std::printf("    %zu obstáculos: %.3f ms por consulta (media de %d; Σ %.3f)\n", village.size(), ms, N, sum);
    CHECK(ms < 0.5, "una consulta en un pueblo de ~50 obstáculos cuesta < 0,5 ms");
}

HARUKA_REGISTER_TESTS(
    { "propagation_free_field", test_propagation_free_field },
    { "propagation_mass_law", test_propagation_mass_law },
    { "propagation_room_doors", test_propagation_room_doors },
    { "propagation_room_geometry", test_propagation_room_geometry },
    { "propagation_free_standing_wall", test_propagation_free_standing_wall },
    { "propagation_hill", test_propagation_hill },
    { "propagation_sound_points_door", test_propagation_sound_points_door },
    { "propagation_cost", test_propagation_cost });
