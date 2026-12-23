#pragma once
// DÓNDE DIBUJA AGUA un fluido que manda en una zona (hoy el líquido, `LiquidSea`), para que el pase de agua del terreno ceda SOLO ahí
// (`lib/drawn_water.glsl`, mismas cuentas). Antes cedía todo el rectángulo y el agua se cortaba donde la malla no llega: media celda
// alrededor (61 m en la raíz: sus vértices están en el centro de las columnas) y los cuadros sin columna mojada (calas y canales más
// estrechos que la celda). Un nivel = una rejilla de cuadros entre centros de columna, y un bit por cuadro.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <glm/glm.hpp>

namespace Haruka::World::Water {

class DrawnWater {
public:
    /** Un nivel. DEL MÁS FINO AL MÁS GRUESO. (x0, z0): el centro de la columna 0 en la zona del dueño (m). `inset`: cuadros junto al borde
     *  donde aún manda el nivel de debajo (0 la raíz; 0,5 un hijo: su padre abre el agujero a una celda del borde). */
    void add(float x0, float z0, float dx, int nx, int nz, float inset, const std::vector<float>& mask) {
        if (nx < 2 || nz < 2 || dx <= 0.0f || mask.size() < (size_t)nx * nz) return;
        const uint32_t from = (uint32_t)m_bits.size();
        const size_t quads = (size_t)(nx - 1) * (nz - 1);
        m_bits.resize(from + (quads + 31) / 32, 0u);
        for (int k = 0; k + 1 < nz; ++k)
            for (int i = 0; i + 1 < nx; ++i) {
                const size_t q = (size_t)k * nx + i, b = (size_t)k * (nx - 1) + i;
                // La misma regla que `heightfield_mesh.vert`: con alguna de sus cuatro columnas con agua, el cuadro se dibuja.
                if (std::max({ mask[q], mask[q + 1], mask[q + nx], mask[q + nx + 1] }) >= 0.05f) m_bits[from + b / 32] |= 1u << (b % 32);
            }
        m_levels.push_back({ x0, z0, dx, inset, (uint32_t)nx, (uint32_t)nz, from, 0u });
    }
    /** [niveles, 0, 0, 0 | por nivel 8 palabras | bits]: lo que lee el shader. */
    std::vector<uint32_t> packed() const {
        std::vector<uint32_t> w(4 + m_levels.size() * 8);
        w[0] = (uint32_t)m_levels.size();
        const uint32_t bits = (uint32_t)w.size();
        for (size_t l = 0; l < m_levels.size(); ++l) {
            Level v = m_levels[l]; v.from += bits;
            std::memcpy(&w[4 + l * 8], &v, sizeof(v));
        }
        w.insert(w.end(), m_bits.begin(), m_bits.end());
        return w;
    }
    /** Lo que decide el shader en (x, z) de la zona. */
    bool at(float x, float z) const {
        for (const Level& l : m_levels) {
            const float gx = (x - l.x0) / l.dx, gz = (z - l.z0) / l.dx;
            if (gx < l.inset || gz < l.inset || gx > (float)(l.nx - 1) - l.inset || gz > (float)(l.nz - 1) - l.inset) continue;
            const uint32_t i = std::min((uint32_t)gx, l.nx - 2), k = std::min((uint32_t)gz, l.nz - 2), b = k * (l.nx - 1) + i;
            return (m_bits[l.from + b / 32] >> (b % 32)) & 1u;
        }
        return false;
    }
private:
    struct Level { float x0, z0, dx, inset; uint32_t nx, nz, from, pad; };
    static_assert(sizeof(Level) == 32);
    std::vector<Level> m_levels;
    std::vector<uint32_t> m_bits;
};

/** Lo que se publica en `Renderer::resources()`: el mapa y la esquina de la zona para la que se hizo (viaja con él a la GPU). */
struct DrawnWaterMap { std::vector<uint32_t> words; glm::dvec3 origin{ 0.0 }; };

} // namespace Haruka::World::Water
