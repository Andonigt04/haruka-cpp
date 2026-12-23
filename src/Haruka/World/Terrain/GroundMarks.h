#pragma once
/**
 * @file GroundMarks.h
 * @brief LAS MARCAS DEL SUELO que se dibujan este frame (huellas, rodadas): una ventana cenital alrededor de la cámara.
 *
 * La pinta `Application::updateGroundMarks` con `Renderer::GroundField` desde la lista de `World::GroundLayer`; la lee el terreno
 * (`lib/ground_marks.glsl`). No sabe quién pisa ni sobre qué: la profundidad ya viene en metros.
 */
#include <glm/glm.hpp>
#include "Haruka/RHI/RHIResources.h"

namespace Haruka::World::Terrain {

struct GroundMarks {
    static constexpr float kFullDepthM = 0.25f;   ///< metros de hondo con el canal a 1 (el shader los recibe en su UBO)
    RHI::TextureHandle tex{};                     ///< b = hundido, a = reborde; inválida = sin marcas
    glm::dvec3 anchor{0.0};                       ///< centro de la ventana (mundo)
    glm::dvec3 east{1, 0, 0}, north{0, 0, 1};
    float      sideM = 0.0f;                      ///< lado (m)
    int        res   = 0;                         ///< téxeles por lado
};

} // namespace Haruka::World::Terrain
