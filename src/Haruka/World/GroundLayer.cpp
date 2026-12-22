#include "Haruka/World/GroundLayer.h"

#include <algorithm>
#include <cmath>

namespace Haruka::World {

float GroundLayer::lifetimeFor(GroundMaterial m) const {
    const Materials::Material* x = m_materials ? m_materials->get(m) : nullptr;
    return x ? (float)x->markLifeS : 0.0f;
}

float GroundLayer::sinkDepthFor(GroundMaterial m) const {
    const Materials::Material* x = m_materials ? m_materials->get(m) : nullptr;
    return x ? (float)x->sinkM : 0.0f;
}

float GroundLayer::speedFactorFor(GroundMaterial m) const {
    const Materials::Material* x = m_materials ? m_materials->get(m) : nullptr;
    return x ? (float)x->speed : 1.0f;
}

float GroundLayer::fade(const Stamp& s, double now) const {
    const Materials::Material* x = m_materials ? m_materials->get(s.material) : nullptr;
    const float life = x ? (float)x->markLifeS : 0.0f;
    if (life <= 0.0f) return 0.0f;
    const float t = (float)((now - s.bornAt) / (double)life);
    if (t >= 1.0f) return 0.0f;
    if (t <= 0.0f) return s.depth;
    // Curvas distintas por material, y se ven: lo SUELTO (arena) pierde la forma casi enseguida (el borde cae
    // sobre la huella) mientras que lo COHESIVO (nieve) se mantiene y desaparece al final, cuando la tapa lo que
    // sigue cayendo. Una sola curva lineal haría que las dos se comportaran igual. Lo decide la cohesión de la tabla.
    const float k = x->cohesion < 0.2
                  ? (1.0f - t) * (1.0f - t)          // desmoronamiento rápido
                  : 1.0f - t * t * t;                // persistente y luego cae
    return s.depth * std::max(0.0f, k);
}

void GroundLayer::stamp(const Stamp& s) {
    if (!m_materials || !m_materials->get(s.material) || s.depth <= 0.0f) return;
    m_stamps.push_back(s);
    // Cola acotada: la huella más vieja cede el sitio. Sin esto, cruzar el mundo andando haría crecer
    // la lista sin techo y el pase de huellas se volvería más caro cuanto más tiempo llevaras jugando.
    while (m_stamps.size() > kMaxStamps) m_stamps.pop_front();
}

void GroundLayer::update(double now) {
    // ⚠️ NO basta con tirar por delante hasta encontrar una viva, aunque estén ordenadas por
    // antigüedad: cada MATERIAL tiene su propia vida (arena 35 s, nieve 180 s), así que una huella
    // reciente en arena caduca ANTES que una vieja en nieve. Con el atajo del frente, cruzar de la
    // duna a la nieve dejaba huellas de arena muertas atrapadas detrás de una de nieve viva — se
    // seguían proyectando cada frame y ocupaban sitio en la cola acotada. n ≤ kMaxStamps y esto va
    // una vez por frame: recorrerla entera no es el coste que hay que optimizar.
    for (auto it = m_stamps.begin(); it != m_stamps.end(); ) {
        if (fade(*it, now) <= 0.0f) it = m_stamps.erase(it);
        else                        ++it;
    }
}

float GroundLayer::trampledAt(const glm::dvec3& worldPos, double now) const {
    float acc = 0.0f;
    for (const Stamp& s : m_stamps) {
        const glm::dvec3 d = worldPos - s.pos;
        const double d2 = glm::dot(d, d);   // (no `length2`: vive en glm/gtx, que exige GLM_ENABLE_EXPERIMENTAL)
        const double r  = (double)s.radius;
        if (d2 > r * r) continue;
        const float t = 1.0f - (float)(std::sqrt(d2) / r);
        acc = std::max(acc, fade(s, now) * t * t * (3.0f - 2.0f * t));
    }
    return std::min(acc, 1.0f);
}

} // namespace Haruka::World
