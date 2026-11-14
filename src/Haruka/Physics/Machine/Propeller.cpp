#include "Haruka/Physics/Machine/Propeller.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics::Machine {

namespace {
constexpr double kPi = 3.14159265358979323846;

/// Forma de la cuerda a lo largo del radio (x = r/R): nace en el cubo, máxima hacia 0,6-0,7 R y se
/// cierra en la punta, como una pala real. Solo importa la FORMA: la escala la fija el EAR.
double chordShape(double x, double xh) { return std::sqrt(std::max((x - xh + 0.05) * (1.0 - x + 0.03), 0.0)); }
}

PropellerResult propellerForces(const PropellerSpec& p, double Va, double n, double rho) {
    PropellerResult out;
    const double D = p.diameterM, R = 0.5 * D;
    if (D <= 0.0 || p.blades <= 0 || n == 0.0) {
        out.slipstream = Va;
        return out;
    }
    // MARCHA ATRÁS: la misma hélice girando al revés ve el perfil con la curvatura del otro lado
    // (α₀ cambia de signo) y el agua llegando por detrás. Se resuelve en su marco y se devuelve girado.
    const bool astern = n < 0.0;
    const double nn = std::abs(n), va = astern ? -Va : Va;
    const double a0z = (astern ? -p.zeroLiftDeg : p.zeroLiftDeg) * kPi / 180.0;

    const int N = std::max(4, p.elements);
    const double rh = p.hubRatio * R, dr = (R - rh) / N, w = 2.0 * kPi * nn;
    const double xh = p.hubRatio;
    // Cuerda: escala tal que Z·∫c·dr = EAR·π·R².
    double shapeInt = 0.0;
    for (int i = 0; i < N; ++i) shapeInt += chordShape((rh + (i + 0.5) * dr) / R, xh) * dr;
    const double cScale = p.areaRatio * kPi * R * R / (p.blades * shapeInt);

    std::vector<double> u(N, 0.0), vt(N, 0.0), dT(N, 0.0), dQ(N, 0.0), Fl(N, 1.0);
    int it = 0;
    for (; it < 200; ++it) {
        double change = 0.0;
        for (int i = 0; i < N; ++i) {
            const double r = rh + (i + 0.5) * dr;
            const double c = cScale * chordShape(r / R, xh);
            const double ax = va + u[i], tg = std::max(w * r - vt[i], 1e-6);
            const double phi = std::atan2(ax, tg);
            const double W2 = ax * ax + tg * tg;
            const double theta = std::atan(p.pitchRatio * D / (2.0 * kPi * r));
            const double alpha = theta - phi;
            const double cl = std::clamp(p.liftSlope * (alpha - a0z), -p.clMax, p.clMax);
            // Más allá de la pérdida el perfil sigue frenando: resistencia de placa ∝ sin²α.
            const double stalled = std::abs(p.liftSlope * (alpha - a0z)) > p.clMax ? 1.8 * std::sin(alpha) * std::sin(alpha) : 0.0;
            const double cd = p.cd0 + p.cdK * cl * cl + stalled;
            const double q = 0.5 * rho * W2 * c * p.blades * dr;
            dT[i] = q * (cl * std::cos(phi) - cd * std::sin(phi));
            dQ[i] = q * (cl * std::sin(phi) + cd * std::cos(phi)) * r;
            // Pérdida de punta de Prandtl.
            const double sphi = std::max(std::abs(std::sin(phi)), 1e-3);
            const double f = p.blades * (R - r) / (2.0 * r * sphi);
            Fl[i] = std::clamp(2.0 / kPi * std::acos(std::exp(-f)), 0.05, 1.0);
            // Cantidad de movimiento del anillo → la velocidad que la hélice induce en él.
            const double k = 4.0 * kPi * r * rho * Fl[i] * dr;
            const double disc = va * va + 4.0 * dT[i] / k;
            const double uNew = 0.5 * (-va + std::sqrt(std::max(disc, 0.0)));
            const double axNew = std::max(va + uNew, 1e-3);
            const double vtNew = dQ[i] / (k * r * axNew);
            const double du = 0.4 * (uNew - u[i]), dv = 0.4 * (vtNew - vt[i]);
            u[i] += du; vt[i] += dv;
            change = std::max(change, std::max(std::abs(du), std::abs(dv)));
        }
        if (change < 1e-7 * (w * R + std::abs(va))) break;
    }
    double T = 0.0, Q = 0.0, uA = 0.0, A = 0.0;
    for (int i = 0; i < N; ++i) {
        const double r = rh + (i + 0.5) * dr;
        T += dT[i]; Q += dQ[i];
        uA += (va + u[i]) * 2.0 * kPi * r * dr; A += 2.0 * kPi * r * dr;
    }
    out.iterations = it;
    out.thrust = astern ? -T : T;
    out.torque = astern ? -Q : Q;
    out.slipstream = astern ? -(uA / A) : uA / A;
    out.J  = va / (nn * D);
    out.KT = T / (rho * nn * nn * D * D * D * D);
    out.KQ = Q / (rho * nn * nn * D * D * D * D * D);
    out.eta0 = out.KQ > 0.0 ? out.J * out.KT / (2.0 * kPi * out.KQ) : 0.0;
    return out;
}

} // namespace Haruka::Physics::Machine
