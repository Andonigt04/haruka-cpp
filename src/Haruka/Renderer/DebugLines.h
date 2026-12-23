#pragma once
/**
 * @file Renderer/DebugLines.h
 * @brief LÍNEAS DE DEPURACIÓN GENÉRICAS: segmentos, cajas y cruces en coordenadas de MUNDO (double),
 *        un color por lote. Lo que pinta el `--debug-client` (zonas del clúster y entidades como
 *        puntos), y lo que pueda pintar cualquier otra herramienta: no sabe nada de redes.
 *
 * Usa el MISMO shader que el alambre de colisión (`debug_lines.vert/.frag`: posición relativa a un
 * ancla + matriz con la traslación ancla→ojo doblada) — un shader genérico, no uno por herramienta.
 * El ancla aquí es la cámara del frame: las posiciones se restan en DOUBLE al construir el lote y
 * solo el resultado baja a float, así que a 6 371 km del origen no tiembla nada.
 *
 * Por frame: `clear()`, luego `line/box/cross`, luego `draw()` dentro de un render pass abierto.
 * Cada color es un draw con su PROPIO UBO: reescribir uno solo entre draws del mismo frame dejaría
 * en Vulkan todos los lotes del último color.
 */
#include <cstdint>
#include <map>
#include <vector>
#include <glm/glm.hpp>
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; } }

namespace Haruka::Renderer {

class DebugLines {
public:
    ~DebugLines();
    void shutdown();

    /// Empieza un frame. `eye` = posición de la cámara (mundo, double): el ancla de este frame.
    void clear(const glm::dvec3& eye);
    void line(const glm::dvec3& a, const glm::dvec3& b, const glm::vec4& color);
    /// Caja alineada a ejes (las 12 aristas).
    void box(const glm::dvec3& mn, const glm::dvec3& mx, const glm::vec4& color);
    /// Un PUNTO visible a cualquier distancia: tres ejes de `size` m centrados en `p`.
    void cross(const glm::dvec3& p, double size, const glm::vec4& color);

    size_t vertexCount() const;

    /// Dentro de un render pass abierto. `projViewRot` = proyección × vista SIN traslación.
    /// `depthTest`: false = encima de todo (el modo depuración no tiene geometría que tape).
    void draw(RHI::Context* ctx, const glm::mat4& projViewRot);

private:
    struct Batch {
        std::vector<glm::vec3> verts;   // relativos a `m_eye`, en float
        RHI::OwnedBuffer vb{}, ubo{};
        size_t vbBytes = 0;
    };
    struct ColorKey {
        uint32_t rgba;
        bool operator<(const ColorKey& o) const { return rgba < o.rgba; }
    };
    static ColorKey key(const glm::vec4& c);
    Batch& batch(const glm::vec4& c);

    glm::dvec3 m_eye{0.0};
    std::map<ColorKey, Batch> m_batches;
    RHI::OwnedPipeline m_pso{};
    bool m_psoTried = false;
};

} // namespace Haruka::Renderer
