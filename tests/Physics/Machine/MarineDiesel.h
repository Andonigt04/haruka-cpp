#pragma once
// LISTA DE PIEZAS de un diésel marino de 2 TIEMPOS y DOBLE EFECTO de cruceta, 9 cilindros de 420 × 580 mm:
// el motor del acorazado (cuatro por eje). Datos de banco; el del juego va en el JSON del barco
// (Survival/tools/gen_acorazado.py escribe las mismas medidas).
#include <string>
#include <utility>
#include <vector>

#include "Haruka/Physics/Machine/PistonEngine.h"

namespace TestFixtures {
using namespace Haruka::Physics::Machine;

inline std::vector<EnginePart> marineDieselDA9() {
    std::vector<EnginePart> P;
    auto add = [&](const std::string& id, const std::string& kind, int cyl, double kg,
                   std::vector<std::pair<std::string, double>> dims = {}, const char* mat = "steel") {
        EnginePart p; p.id = id; p.kind = kind; p.cylinder = cyl; p.massKg = kg; p.dims = std::move(dims); p.material = mat;
        P.push_back(std::move(p));
    };
    add("bancada", "bedplate", -1, 26000.0, {}, "cast_iron");
    add("bastidor", "engine_frame", -1, 21000.0, {}, "cast_iron");
    add("cigueñal", "crankshaft", -1, 14000.0, { { "stroke", 0.58 }, { "inertia", 600.0 } }, "forged_steel");
    add("volante", "flywheel", -1, 6000.0, { { "inertia", 1500.0 } });
    add("arbol_levas", "camshaft", -1, 1800.0);
    add("soplante", "scavenge_blower", -1, 4500.0, { { "boost", 1.35e5 } });
    for (int c = 0; c < 9; ++c) {
        const std::string n = std::to_string(c + 1);
        add("camisa_" + n, "cylinder_liner", c, 2200.0, {}, "cast_iron");
        add("tapa_superior_" + n, "cylinder_head", c, 1400.0, { { "chamberVolume", 0.0067 } }, "cast_iron");
        add("tapa_inferior_" + n, "lower_cylinder_cover", c, 1300.0, {}, "cast_iron");
        add("piston_" + n, "piston", c, 450.0, { { "bore", 0.42 } });
        for (int r = 0; r < 3; ++r) add("segmento_sup_" + n + "_" + std::to_string(r), "piston_ring", c, 5.0);
        for (int r = 0; r < 3; ++r) add("segmento_inf_" + n + "_" + std::to_string(r), "piston_ring", c, 5.0, { { "lower", 1 } });
        add("vastago_" + n, "piston_rod", c, 350.0, { { "diameter", 0.16 } }, "forged_steel");
        add("prensaestopas_" + n, "stuffing_box", c, 60.0);
        add("cruceta_" + n, "crosshead", c, 400.0, {}, "forged_steel");
        add("biela_" + n, "connecting_rod", c, 900.0, { { "length", 1.25 } }, "forged_steel");
        for (int k = 0; k < 2; ++k) add("inyector_sup_" + n + "_" + std::to_string(k), "injector", c, 12.0, { { "advanceDeg", 8.0 } });
        for (int k = 0; k < 2; ++k) add("inyector_inf_" + n + "_" + std::to_string(k), "injector", c, 12.0, { { "advanceDeg", 8.0 }, { "lower", 1 } });
        add("valvula_arranque_" + n, "starting_air_valve", c, 25.0);
        add("valvula_seguridad_" + n, "relief_valve", c, 8.0);
        add("bomba_inyeccion_" + n, "fuel_pump", c, 90.0);
    }
    return P;
}
inline EngineSpec marineDieselBase() {
    EngineSpec b;
    b.cycle = Cycle::TwoStroke; b.ignition = Ignition::Compression; b.fuel = Fuel::diesel();
    b.burnDeg = 60.0; b.portDeg = 50.0;
    b.idleRack = 0.15;   // el regulador lo deja al ralentí con ~15 % de cremallera
    // 1-6-3-2-8-7-4-9-5 cada 40°.
    const int order[9] = { 1, 6, 3, 2, 8, 7, 4, 9, 5 };
    b.firingDeg.assign(9, 0.0);
    for (int k = 0; k < 9; ++k) b.firingDeg[order[k] - 1] = 40.0 * k;
    return b;
}
} // namespace TestFixtures
