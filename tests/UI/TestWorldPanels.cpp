/**
 * @file TestWorldPanels.cpp
 * @brief EL RATÓN DE UN PANEL DEL MUNDO ES LA MIRA (UI/WorldPanels.h): el rayo de la cámara contra el
 *        rectángulo del panel da el píxel que se apunta. Si esto falla, se pulsa el botón de al lado.
 *
 *   · centro → uv (0,5, 0,5); esquina de arriba a la izquierda → (0, 0): v crece hacia ABAJO, como ImGui.
 *   · por detrás, de canto o fuera del rectángulo: no toca.
 *   · a escala de planeta (centro a 6,4e6 m) el píxel sigue siendo exacto: todo va en doble.
 *   · `pointer` elige el MÁS CERCANO de dos paneles alineados y respeta la distancia máxima.
 */
#include "Common/TestCommon.h"
#include "Haruka/UI/WorldPanels.h"
#include <cmath>

using Haruka::UI::WorldPanels;

void test_world_panel_hit() {
    beginTest("world_panel_hit");
    const glm::dvec3 R(1, 0, 0), U(0, 1, 0);           // se lee desde +Z
    double t; glm::dvec2 uv;

    CHECK(WorldPanels::hit({0, 0, 0}, R, U, 2.0, 1.0, {0, 0, 3}, {0, 0, -1}, t, uv), "de frente al centro: toca");
    CHECK(std::abs(t - 3.0) < 1e-12 && std::abs(uv.x - 0.5) < 1e-12 && std::abs(uv.y - 0.5) < 1e-12, "centro → uv (0,5, 0,5), a 3 m");

    const glm::dvec3 toTopLeft = glm::normalize(glm::dvec3(-0.999, 0.499, 0) - glm::dvec3(0, 0, 3));
    CHECK(WorldPanels::hit({0, 0, 0}, R, U, 2.0, 1.0, {0, 0, 3}, toTopLeft, t, uv), "casi en la esquina: toca");
    CHECK(uv.x < 0.001 && uv.y < 0.002, "arriba a la izquierda → uv ≈ (0, 0): v crece hacia abajo, como ImGui");

    CHECK(!WorldPanels::hit({0, 0, 0}, R, U, 2.0, 1.0, {0, 0, -3}, {0, 0, 1}, t, uv), "por detrás no toca (no se lee)");
    CHECK(!WorldPanels::hit({0, 0, 0}, R, U, 2.0, 1.0, {0, 0, 3}, {1, 0, 0}, t, uv), "de canto no toca");
    CHECK(!WorldPanels::hit({0, 0, 0}, R, U, 2.0, 1.0, {1.2, 0, 3}, {0, 0, -1}, t, uv), "fuera del rectángulo no toca");
    CHECK(!WorldPanels::hit({0, 0, 0}, R, U, 2.0, 1.0, {0, 0, 3}, {0, 0, 1}, t, uv), "mirando hacia otro lado no toca");

    // A escala de planeta: el panel en la superficie (6,4e6 m), un píxel de 640 px en 1 m = 1,6 mm.
    const glm::dvec3 C(0, 6.4e6, 0);
    CHECK(WorldPanels::hit(C, R, glm::dvec3(0, 0, -1), 1.0, 0.75, C + glm::dvec3(0.25, 2.0, 0), {0, -1, 0}, t, uv),
          "a 6,4e6 m del origen: toca");
    CHECK(std::abs(uv.x * 640.0 - 480.0) < 1e-3, "a 6,4e6 m el píxel apuntado es exacto (doble)");
}

void test_world_panel_pointer() {
    beginTest("world_panel_pointer");
    auto& wp = WorldPanels::get();
    wp.clear();
    Haruka::UI::WorldPanelDesc d; d.widthM = 1.0; d.heightM = 1.0; d.widthPx = 100; d.heightPx = 100;
    d.id = "lejos";  auto* far  = wp.create(d); far->setPose({0, 0, -5}, {1, 0, 0}, {0, 1, 0});
    d.id = "cerca";  auto* near = wp.create(d); near->setPose({0.25, 0, -2}, {1, 0, 0}, {0, 1, 0});
    CHECK(wp.create(d) == near && wp.size() == 2, "mismo id → el mismo panel, no otro");

    auto* hit = wp.pointer({0, 0, 0}, {0, 0, -1}, 10.0, true);
    CHECK(hit == near, "dos paneles en la línea de la mira: gana el más cercano");
    CHECK(near->hovered() && !far->hovered(), "solo el que se toca tiene el puntero");
    CHECK(std::abs(near->pointerPx().x - 25.0f) < 1e-3f && std::abs(near->pointerPx().y - 50.0f) < 1e-3f,
          "el píxel: 0,25 m a la izquierda del centro del cercano → (25, 50)");

    CHECK(wp.pointer({0, 0, 0}, {0, 0, -1}, 1.5, true) == nullptr, "más allá de la distancia máxima: nada");
    near->visible = false;
    CHECK(wp.pointer({0, 0, 0}, {0, 0, -1}, 10.0, false) == far, "el oculto no tapa: llega al de detrás");
    wp.clear();
    CHECK(wp.size() == 0, "clear los quita todos");
}

HARUKA_REGISTER_TESTS({ "world_panel_hit", test_world_panel_hit }, { "world_panel_pointer", test_world_panel_pointer });
