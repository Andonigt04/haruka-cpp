#include "Haruka/Physics/Fluid/HullSolid.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Haruka::Physics::Fluid {

HullSolidMap buildHullSolidMap(const std::vector<RigidBody::HullSegment>& hull, float cell, int maxTexels) {
    HullSolidMap m;
    if (hull.empty()) return m;
    glm::vec2 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    float yMin = std::numeric_limits<float>::max();
    for (const auto& s : hull) {
        const float h = 0.5f * s.side;
        lo = glm::min(lo, glm::vec2(s.center.x - h, s.center.z - h));
        hi = glm::max(hi, glm::vec2(s.center.x + h, s.center.z + h));
        yMin = std::min(yMin, s.center.y - s.halfY);
    }
    const glm::vec2 ext = hi - lo;
    m.beam = std::min(ext.x, ext.y); m.length = std::max(ext.x, ext.y); m.bottomY = yMin;
    if (!(cell > 0.0f)) cell = std::max(m.beam / 32.0f, 0.02f);
    // Tope de texels: se engorda la celda hasta que quepa (un borde vacío alrededor: de ahí salen las distancias).
    while ((int)std::ceil(ext.x / cell + 2) * (int)std::ceil(ext.y / cell + 2) > maxTexels) cell *= 1.25f;
    m.cell = cell;
    m.origin = lo - glm::vec2(cell);
    m.nx = (int)std::ceil(ext.x / cell) + 2; m.nz = (int)std::ceil(ext.y / cell) + 2;
    m.texels.assign((size_t)m.nx * m.nz, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));   // vacío: abajo > arriba

    // LA COTA DE ABAJO Y LA DE ARRIBA por columna: de todos los segmentos que la cubren (cubrir = el centro del texel en su planta).
    for (const auto& s : hull) {
        const float h = 0.5f * s.side;
        const int i0 = std::max(0, (int)std::floor((s.center.x - h - m.origin.x) / cell)), i1 = std::min(m.nx - 1, (int)std::ceil((s.center.x + h - m.origin.x) / cell));
        const int k0 = std::max(0, (int)std::floor((s.center.z - h - m.origin.y) / cell)), k1 = std::min(m.nz - 1, (int)std::ceil((s.center.z + h - m.origin.y) / cell));
        for (int k = k0; k <= k1; ++k)
            for (int i = i0; i <= i1; ++i) {
                const glm::vec2 c = m.origin + (glm::vec2(i, k) + 0.5f) * cell;
                if (std::abs(c.x - s.center.x) > h || std::abs(c.y - s.center.z) > h) continue;
                glm::vec4& t = m.texels[(size_t)k * m.nx + i];
                const float b = s.center.y - s.halfY, top = s.center.y + s.halfY;
                if (t.x > t.y) { t.x = b; t.y = top; } else { t.x = std::min(t.x, b); t.y = std::max(t.y, top); }
            }
    }
    // LA SALIDA POR EL COSTADO: para cada texel lleno, el texel vacío del contorno más cercano (distancia hasta su borde y dirección).
    std::vector<glm::vec2> rim;
    auto full = [&](int i, int k) { if (i < 0 || k < 0 || i >= m.nx || k >= m.nz) return false; const glm::vec4& t = m.texels[(size_t)k * m.nx + i]; return t.x <= t.y; };
    for (int k = 0; k < m.nz; ++k)
        for (int i = 0; i < m.nx; ++i)
            if (!full(i, k) && (full(i - 1, k) || full(i + 1, k) || full(i, k - 1) || full(i, k + 1))) rim.push_back(glm::vec2(i, k) + 0.5f);
    for (int k = 0; k < m.nz; ++k)
        for (int i = 0; i < m.nx; ++i) {
            if (!full(i, k)) continue;
            const glm::vec2 c = glm::vec2(i, k) + 0.5f;
            float best = std::numeric_limits<float>::max(); glm::vec2 dir(1.0f, 0.0f);
            for (const glm::vec2& r : rim) {
                const glm::vec2 d = r - c;
                const float l2 = glm::dot(d, d);
                if (l2 < best) { best = l2; dir = d; }
            }
            const float dist = std::max(std::sqrt(best) - 0.5f, 0.0f) * cell;   // hasta el borde del texel vacío
            glm::vec4& t = m.texels[(size_t)k * m.nx + i];
            t.z = dist + 0.5f * cell;   // el punto puede estar en cualquier sitio del texel: sale medio texel más allá
            t.w = std::atan2(dir.y, dir.x);
        }
    return m;
}

double sampleLiquidPressure(const PressureGrid& g, const glm::dvec3& p, const glm::dvec3& n, double rho, double gravity) {
    if (!g.pa || !g.types || g.nx <= 0 || g.ny <= 0 || g.nz <= 0 || !(g.dx > 0.0f)) return std::numeric_limits<double>::quiet_NaN();
    const double dx = g.dx;
    // La celda de AGUA delante de la cara: a 0,75 celdas (fuera de la celda sólida de la propia cara); si aún es sólida, una más.
    for (int step = 0; step < 2; ++step) {
        const glm::dvec3 q = p + n * ((0.75 + step) * dx);
        const glm::ivec3 c = glm::ivec3(glm::floor(q / dx));
        if (c.x < 0 || c.z < 0 || c.x >= g.nx || c.z >= g.nz) return std::numeric_limits<double>::quiet_NaN();
        if (c.y >= g.ny) return 0.0;   // por encima de la rejilla: aire
        if (c.y < 0) return std::numeric_limits<double>::quiet_NaN();
        const size_t id = ((size_t)c.z * g.ny + c.y) * g.nx + c.x;
        const uint32_t t = g.types[id];
        if (t == 2u) continue;
        if (t == 0u) return 0.0;
        // + la hidrostática entre el centro de la celda y la cara: exacto en agua quieta con cualquier celda.
        const double yc = (c.y + 0.5) * dx;
        return std::max(0.0, (double)g.pa[id] + rho * gravity * (yc - p.y));
    }
    return std::numeric_limits<double>::quiet_NaN();
}

} // namespace Haruka::Physics::Fluid
