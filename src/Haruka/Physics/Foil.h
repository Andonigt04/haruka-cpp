#pragma once
/**
 * @file Foil.h
 * @brief SUPERFICIE SUSTENTADORA genérica: timón, orza, aleta, ala. Fuerza del fluido sobre ella.
 *
 * Un timón no "gira el barco": es un ala metida en el agua que, al ponerla en ángulo, recibe una
 * sustentación lateral; esa fuerza, lejos del centro de masas, da el par que hace virar. Lo mismo
 * vale para el `aerofoil` del catálogo en el aire: cambia ρ, no la ley.
 *
 * Ley (perfil SIMÉTRICO; un timón y una orza lo son):
 *   Cl = a·α hasta la pérdida, a = 2π·AR / (2 + √(AR² + 4))   (Helmbold: línea sustentadora para
 *        alargamientos bajos, que es lo que es un timón; tiende a 2π con AR → ∞)
 *   Cd = cd0 + Cl² / (π·e·AR)    (+ placa plana 1,8·sin²α en pérdida)
 *   pasada la pérdida, Cl cae de Clmax a 0 de canto (cos² del ángulo pasado), continua y monótona.
 * Solo cuenta la velocidad en el plano perpendicular a la envergadura.
 */
#include <cmath>

#include <glm/glm.hpp>

namespace Haruka::Physics {

struct FoilSpec {
    double area = 0.2;        ///< m² (envergadura × cuerda)
    double span = 0.5;        ///< m
    double cd0 = 0.012;
    double e = 0.9;           ///< factor de Oswald
    double stallDeg = 22.0;   ///< entrada en pérdida
    double aspect() const { return span * span / area; }
    double liftSlope() const { const double A = aspect(); return 2.0 * 3.14159265358979323846 * A / (2.0 + std::sqrt(A * A + 4.0)); }
};

struct FoilForce {
    glm::dvec3 force{0.0};    ///< N sobre el perfil (mundo)
    double alphaDeg = 0.0;    ///< ángulo de ataque (con signo respecto a `normal`)
    double cl = 0.0, cd = 0.0;
};

/**
 * @param flow   velocidad del FLUIDO respecto al perfil (mundo, m/s): lo que le llega
 * @param chord  eje de la cuerda (unitario, del borde de ataque al de salida, mundo)
 * @param span   eje de la envergadura (unitario, mundo)
 */
FoilForce foilForce(const FoilSpec& f, const glm::dvec3& flow, const glm::dvec3& chord, const glm::dvec3& span, double rho);

} // namespace Haruka::Physics
