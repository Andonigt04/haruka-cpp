#pragma once
/**
 * @file Propeller.h
 * @brief HÉLICE por ELEMENTO DE PALA + CANTIDAD DE MOVIMIENTO (BEM), desde su geometría.
 *
 * Una hélice no es una curva K_T(J) declarada: es Z palas con su paso, su cuerda y su perfil, y el
 * empuje sale de la sustentación de cada trozo de pala contra el agua que le llega (avance + giro +
 * lo que la propia hélice acelera). Lo que sale de aquí:
 *  · empuje T y par resistente Q a cualquier (velocidad de avance Va, revoluciones n), también
 *    a punto fijo (Va = 0) y marcha atrás;
 *  · la velocidad inducida en el disco (la estela que verá el timón: `slipstream`).
 *
 * Modelo (el clásico de Glauert para hélices, con pérdida de punta de Prandtl):
 *   por anillo r: W = (Va + u, ω·r − v_t),  φ = atan2(Va + u, ω·r − v_t),  α = θ(r) − φ
 *   dT = ½ρW²·c·Z·(Cl·cos φ − Cd·sin φ)·dr      dQ = ½ρW²·c·Z·(Cl·sin φ + Cd·cos φ)·r·dr
 *   y la cantidad de movimiento del anillo:  dT = 4π·r·ρ·(Va+u)·u·F·dr,  dQ = 4π·r²·ρ·(Va+u)·v_t·F·dr
 * resuelto por punto fijo con relajación. Perfil: Cl = a₀·(α − α₀) hasta la entrada en pérdida.
 *
 * ⚠️ Lo que NO tiene: cavitación, efecto de cascada entre palas, estela del casco (w = 0: la
 * velocidad de avance es la del agua respecto a la hélice, sin el frenado del casco).
 * GL-free, sin estado: se puede llamar con cualquier (Va, n).
 */
#include <vector>

namespace Haruka::Physics::Machine {

struct PropellerSpec {
    double diameterM   = 0.45;
    int    blades      = 3;
    double pitchRatio  = 1.0;    ///< P/D (paso geométrico constante: θ(r) = atan(P / (2π·r)))
    double areaRatio   = 0.55;   ///< área expandida / área del disco (EAR)
    double hubRatio    = 0.2;    ///< cubo / diámetro
    double liftSlope   = 2.0 * 3.14159265358979323846 * 0.9;   ///< por rad (perfil fino, con espesor)
    double zeroLiftDeg = -2.0;   ///< α₀ por la curvatura del perfil
    double clMax       = 1.2;    ///< entrada en pérdida
    double cd0         = 0.008;  ///< resistencia de perfil
    double cdK         = 0.01;   ///< Cd = cd0 + cdK·Cl²
    double massKg      = 15.0;
    double inertia     = 0.05;   ///< kg·m² (para el eje)
    int    elements    = 24;
};

struct PropellerResult {
    double thrust = 0.0;     ///< N, + hacia proa (empuja el barco hacia delante)
    double torque = 0.0;     ///< N·m que se opone al giro (lo que pide al eje)
    double slipstream = 0.0; ///< m/s: velocidad axial media en el disco (Va + u medio)
    double J = 0.0, KT = 0.0, KQ = 0.0, eta0 = 0.0;
    int    iterations = 0;
};

/**
 * @param Va   velocidad del agua hacia la hélice a lo largo del eje (m/s, + = avanzando)
 * @param n    revoluciones por segundo (+ = avante; − = atrás)
 * @param rho  densidad del agua
 */
PropellerResult propellerForces(const PropellerSpec& p, double Va, double n, double rho = 1025.0);

} // namespace Haruka::Physics::Machine
