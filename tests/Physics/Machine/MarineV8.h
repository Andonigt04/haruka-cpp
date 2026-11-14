#pragma once
// La LISTA DE PIEZAS del V8 marino de gasolina de los tests (motor analítico y barco). Datos de banco:
// el de verdad del juego irá en JSON con el barco (Survival/assets/data).
#include <string>
#include <utility>
#include <vector>

#include "Haruka/Physics/Machine/PistonEngine.h"

namespace TestFixtures {
using namespace Haruka::Physics::Machine;
/// LISTA DE PIEZAS de un V8 marino de gasolina de 5,7 L (bloque pequeño): 101,6 × 88,4 mm, biela de
/// 145 mm, culata de 64 cc, junta de 1 mm, pistón de cazoleta de 5 cc. Orden de encendido de un V8 de
/// cigüeñal en cruz: 1-8-4-3-6-5-7-2, cada 90°.
inline std::vector<EnginePart> marineV8() {
    std::vector<EnginePart> P;
    auto add = [&](const std::string& id, const std::string& kind, int cyl, double kg,
                   std::vector<std::pair<std::string, double>> dims = {}, const char* mat = "steel") {
        EnginePart p; p.id = id; p.kind = kind; p.cylinder = cyl; p.massKg = kg; p.dims = std::move(dims); p.material = mat;
        P.push_back(std::move(p));
    };
    add("engine_block", "engine_block", -1, 75.0, { { "deck", 0.0006 } }, "cast_iron");
    add("crankshaft", "crankshaft", -1, 23.0, { { "stroke", 0.0884 }, { "inertia", 0.045 } }, "forged_steel");
    add("flywheel", "flywheel", -1, 14.0, { { "inertia", 0.16 } });
    add("harmonic_damper", "damper", -1, 3.5, { { "inertia", 0.02 } });
    add("camshaft", "camshaft", -1, 8.0, { { "ivcAfterBDC", 60.0 }, { "evoBeforeBDC", 55.0 } });
    add("timing_chain", "timing_chain", -1, 0.4);
    add("head_left", "cylinder_head", -1, 18.0, { { "chamberVolume", 64e-6 } }, "cast_iron");
    add("head_right", "cylinder_head", -1, 18.0, { { "chamberVolume", 64e-6 } }, "cast_iron");
    add("gasket_left", "head_gasket", -1, 0.3, { { "thickness", 0.001 } }, "composite");
    add("gasket_right", "head_gasket", -1, 0.3, { { "thickness", 0.001 } }, "composite");
    add("oil_pan", "oil_pan", -1, 4.0);
    add("intake_manifold", "intake_manifold", -1, 12.0, { { "volume", 0.004 } }, "aluminium");
    add("throttle_body", "throttle_body", -1, 1.5, { { "bore", 0.075 } }, "aluminium");
    add("idle_air_valve", "idle_air_valve", -1, 0.3, { { "area", 3.5e-5 } }, "aluminium");
    add("distributor", "distributor", -1, 2.0);
    add("exhaust_manifold_left", "exhaust_manifold", -1, 9.0, {}, "cast_iron");
    add("exhaust_manifold_right", "exhaust_manifold", -1, 9.0, {}, "cast_iron");
    for (int c = 0; c < 8; ++c) {
        const std::string n = std::to_string(c + 1);
        add("piston_" + n, "piston", c, 0.55, { { "bore", 0.1016 }, { "dome", -5e-6 } }, "aluminium");
        for (int r = 0; r < 3; ++r) add("ring_" + n + "_" + std::to_string(r), "piston_ring", c, 0.017);
        add("wrist_pin_" + n, "wrist_pin", c, 0.15);
        add("rod_" + n, "connecting_rod", c, 0.60, { { "length", 0.145 } }, "forged_steel");
        add("spark_plug_" + n, "spark_plug", c, 0.05, { { "advanceDeg", 30.0 } });
        add("ignition_wire_" + n, "ignition_wire", c, 0.08, {}, "copper");
        add("intake_valve_" + n, "intake_valve", c, 0.10);
        add("exhaust_valve_" + n, "exhaust_valve", c, 0.09);
        add("fuel_injector_" + n, "injector", c, 0.06);
    }
    return P;
}
inline EngineSpec marineV8Base() {
    EngineSpec b;
    b.cycle = Cycle::FourStroke; b.ignition = Ignition::Spark; b.fuel = Fuel::gasoline();
    b.burnDeg = 55.0;
    // 1-8-4-3-6-5-7-2 cada 90°: el cilindro n enciende en 90·(su puesto en el orden).
    const int order[8] = { 1, 8, 4, 3, 6, 5, 7, 2 };
    b.firingDeg.assign(8, 0.0);
    for (int k = 0; k < 8; ++k) b.firingDeg[order[k] - 1] = 90.0 * k;
    return b;
}
} // namespace TestFixtures
