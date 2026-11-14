#include "Haruka/Physics/Foil.h"

#include <algorithm>
#include <cmath>

namespace Haruka::Physics {

FoilForce foilForce(const FoilSpec& f, const glm::dvec3& flow, const glm::dvec3& chord, const glm::dvec3& span, double rho) {
    FoilForce out;
    const glm::dvec3 s = glm::normalize(span);
    const glm::dvec3 vp = flow - s * glm::dot(flow, s);      // solo el plano del perfil
    const double V = glm::length(vp);
    if (V < 1e-9 || f.area <= 0.0) return out;
    const glm::dvec3 vh = vp / V;
    const glm::dvec3 c = glm::normalize(chord - s * glm::dot(chord, s));
    const glm::dvec3 n = glm::cross(s, c);                    // normal del perfil
    // Ángulo con el agua viniendo por delante o por detrás (simétrico): 0..90°, el signo lo da la normal.
    const double vn = glm::dot(vh, n), vc = glm::dot(vh, c);
    const double a = std::atan2(std::abs(vn), std::abs(vc));
    const double sgn = vn >= 0.0 ? 1.0 : -1.0;
    const double as = f.stallDeg * 3.14159265358979323846 / 180.0;
    const double k = f.liftSlope(), A = f.aspect();
    double cl, cd;
    if (a <= as) {
        cl = k * a;
        cd = f.cd0 + cl * cl / (3.14159265358979323846 * f.e * A);
    } else {
        // Pasada la pérdida la sustentación CAE, continua y sin volver a subir, hasta 0 de canto (90°).
        const double clMax = k * as;
        const double t = (a - as) / (0.5 * 3.14159265358979323846 - as);
        const double c = std::cos(0.5 * 3.14159265358979323846 * t);
        cl = clMax * c * c;
        cd = f.cd0 + clMax * clMax / (3.14159265358979323846 * f.e * A) + 1.8 * std::sin(a) * std::sin(a);
    }
    // Sustentación ⟂ al agua en el plano del perfil, hacia el lado de la normal que el agua golpea por
    // detrás (el agua que viene con componente +n empuja el perfil hacia +n); resistencia a favor del agua.
    glm::dvec3 l = n - vh * glm::dot(n, vh);
    const double ll = glm::length(l);
    l = ll > 1e-12 ? l / ll : glm::dvec3(0.0);
    const double q = 0.5 * rho * V * V * f.area;
    out.force = l * (sgn * q * cl) + vh * (q * cd);
    out.alphaDeg = sgn * a * 180.0 / 3.14159265358979323846;
    out.cl = cl; out.cd = cd;
    return out;
}

} // namespace Haruka::Physics
