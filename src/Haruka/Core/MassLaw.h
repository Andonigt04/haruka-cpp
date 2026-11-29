#pragma once
/**
 * @file Core/MassLaw.h
 * @brief LA LEY DE MASAS, sola y pura: lo que un panel deja pasar de un sonido. La usan el motor
 *        (`Core/Propagation`, lo que oye el jugador) y el módulo de reglas del servidor (la percepción
 *        del DGS: a quién se le manda un punto de sonido). Un solo sitio, para que cliente y servidor
 *        no puedan discrepar sobre si una pared deja oír a alguien.
 */
#include <algorithm>
#include <cmath>

namespace Haruka::Core::MassLaw {

/// Pérdida de transmisión de incidencia de campo de un panel de masa m (kg/m²) a f (Hz):
/// TL ≈ 20·log10(m·f) − 47 dB. Es la COTA de la ley de masas (sin fugas por rendijas ni coincidencia),
/// así que una puerta real deja pasar algo más; el orden entre materiales sí es este.
inline double lossDb(double kgM2, double hz = 500.0) {
    const double mf = std::max(kgM2 * hz, 1.0);
    return std::clamp(20.0 * std::log10(mf) - 47.0, 0.0, 70.0);
}

/// Factor de AMPLITUD que deja pasar (10^(−TL/20)).
inline double transmission(double kgM2, double hz = 500.0) { return std::pow(10.0, -lossDb(kgM2, hz) / 20.0); }

/// Densidad superficial de una caja de semiejes (hx,hy,hz) y masa `massKg`, cruzada por su lado más
/// fino. Sin masa (0): mampostería (~2000 kg/m³) con ese grosor — un muro más grueso aísla más.
inline double surfaceDensity(double massKg, double hx, double hy, double hz) {
    double e[3] = { hx, hy, hz };
    std::sort(e, e + 3);
    if (massKg <= 0.0) return 2000.0 * std::max(2.0 * e[0], 0.02);
    return massKg / std::max(4.0 * e[1] * e[2], 1e-4);   // la masa repartida en la cara grande
}

} // namespace Haruka::Core::MassLaw
