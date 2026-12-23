#pragma once
/**
 * @file FarCover.h
 * @brief LA CUBIERTA DE LEJOS: lo que el terreno necesita para pintar CUALQUIER capa (hierba, árboles, arbustos, rocas) donde las
 * instancias ya no llegan. Más allá del alcance una brizna es menos de un píxel: lo que se ve es su color medio y
 * cuánto suelo tapa. El terreno lo pinta en sus propios píxeles con LA MISMA regla que la siembra
 * (`lib/cover_rule.glsl`), y entra exactamente lo que las instancias dejan de cubrir (`pxCover` de la ley de
 * píxeles): donde acaban las matas el suelo ya es ese verde, sin borde. UBO 5 de `terrain_node.frag` (std140).
 * Lo rellena quien siembra (`PropSystem::prepareCover`) cada frame. GL-free.
 */
#include <glm/glm.hpp>
#include <cstdint>

namespace Haruka::World::Terrain {

struct FarCoverKind {
    glm::vec4  bandA{0.0f};   ///< = CoverLayerGpu: humMin, humMax, tempMin, tempMax
    glm::vec4  bandB{0.0f};   ///< slopeMin, slopeMax, feather, elevFeatherM
    glm::vec4  bandC{0.0f};   ///< elevMinM, elevMaxM, clumpM, clumpAmount
    glm::vec4  dens{0.0f};    ///< density (× la parte de esta variante), buryM, 1 / esa parte, 1 = la capa RECLAMA sitio (sorteo)
    glm::uvec4 ids{0u};       ///< máscara de biomas · sal · semilla de la mancha · hondura máxima en la que crece (bits de float, `PropLayer::waterLimitM`)
    glm::vec4  look{0.0f};    ///< rgb = color medio de la malla · w = superficie de hoja por m² de suelo a densidad 1
    glm::vec4  mat{0.0f};     ///< |componente vertical| media de sus normales · metallic · roughness · ao (`lib/canopy_shade.glsl`)
    glm::vec4  law{0.0f};     ///< x: quién deja de dibujarla (0 = ley de píxeles, 1 = rangos) · y: 1 = × mapa de densidad · z: 1 = el mapa manda sobre el bioma · w: elementos por m² a densidad 1 (su GRANO; 0 = liso)
};
struct FarCoverUBO {
    static constexpr int kMaxKinds = 32;   ///< ⚠️ = HARUKA_FAR_KINDS (terrain_node.frag). La hierba va la ÚLTIMA: si no caben todas, es la que se queda sin pintar
    glm::vec4    px{0.0f};    ///< la ley de píxeles de la cubierta: focalPx, widthM, thrPx, tallM
    glm::vec4    misc{0.0f};  ///< radio del planeta (m) · nivel del mar (m) · nº de tipos · 1 = activa
    glm::vec4    rank{0.0f};  ///< los props con rango (`lib/rank_lod.glsl`): k, rango fino, rango grueso, alcance (m)
    glm::uvec4   forest{0u};  ///< biomas en los que el mapa puede poner bosque · bit del frío · del templado · del cálido
    FarCoverKind kinds[kMaxKinds];
};
static_assert(sizeof(FarCoverKind) == 128 && sizeof(FarCoverUBO) == 64 + FarCoverUBO::kMaxKinds * 128, "FarCoverUBO = FarCover (std140)");

} // namespace Haruka::World::Terrain
