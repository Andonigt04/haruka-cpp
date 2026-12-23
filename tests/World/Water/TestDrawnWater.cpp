// DÓNDE CEDE EL PASE DE AGUA DEL TERRENO (`World/Water/DrawnWater.h`): solo donde el fluido que manda en la zona dibuja.
// (23-12, Andoni: "el agua se corta": cedía el rectángulo entero, con media celda de borde y las calas estrechas sin agua de nadie.)
#include "World/Water/OceanTestCommon.h"
#include "Haruka/World/Water/DrawnWater.h"

void test_drawn_water() {
    beginTest("drawn_water");
    using Haruka::World::Water::DrawnWater;
    // Una raíz de 10×10 columnas de 122 m con agua en x < 5 y, dentro, un hijo de 61 m con una cala que la raíz no ve.
    const float dx = 122.0f; const int n = 10;
    std::vector<float> root(n * n, 0.0f), child(8 * 8, 0.0f);
    for (int k = 0; k < n; ++k) for (int i = 0; i < 5; ++i) root[k * n + i] = 1.0f;
    for (int k = 0; k < 8; ++k) child[k * 8 + 5] = 1.0f;
    DrawnWater d;
    const float cx = 4.0f * dx + 30.5f, cz = 2.0f * dx + 30.5f;   // centro de la columna 0 del hijo
    d.add(cx, cz, 61.0f, 8, 8, 0.5f, child);
    d.add(0.5f * dx, 0.5f * dx, dx, n, n, 0.0f, root);
    CHECK(!d.at(0.25f * dx, 5.0f * dx), "en la media celda del borde el liquido no llega: dibuja el terreno");
    CHECK(d.at(0.75f * dx, 5.0f * dx), "pasado el centro de la primera columna, el liquido");
    CHECK(d.at(5.0f * dx, 8.0f * dx), "el cuadro entre una columna mojada y una seca se dibuja (la orilla)");
    CHECK(!d.at(6.0f * dx, 8.0f * dx), "sin columna mojada no dibuja: ahi el agua es del terreno");
    CHECK(d.at(cx + 5.2f * 61.0f, cz + 3.0f * 61.0f), "la cala que solo ve el hijo la dibuja el hijo");
    CHECK(!d.at(cx + 2.0f * 61.0f, cz + 3.0f * 61.0f), "donde manda el hijo, seco es seco aunque el padre tenga agua");
    CHECK(d.at(cx + 0.25f * 61.0f, cz + 3.0f * 61.0f), "junto al borde del hijo manda aun el padre");
    CHECK(DrawnWater{}.packed().at(0) == 0u && !DrawnWater{}.at(0, 0), "sin niveles no cede nada");
}

HARUKA_REGISTER_TESTS(
    { "drawn_water", test_drawn_water });
