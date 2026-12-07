#pragma once
/**
 * @file HullSolid.h
 * @brief UN CASCO DENTRO DEL LÍQUIDO (05-12): lo que el líquido necesita para verlo como sólido y lo que el cuerpo lee de vuelta.
 *
 * Ida: `buildHullSolidMap` — de los segmentos del casco (`RigidBody::hull`, lo que DESPLAZA, en el marco del cuerpo) a un mapa por columna
 * de su planta: cota de abajo y de arriba, y la distancia y dirección al borde de la planta (por donde sale el agua que cae dentro). Es lo que
 * `ApicFluid::HullSolid` sube a la GPU.
 *
 * Vuelta: `sampleLiquidPressure` — la presión del líquido junto a una cara de la piel (`RigidBody::hullPanels`), de la rejilla leída de un
 * nivel 3D: la celda de agua delante de la cara, más la hidrostática entre su centro y la cara (exacto en agua quieta con cualquier celda).
 * La usa el juego (`LiquidSea`, para `IWorldProvider::waterPressureAt`) y los tests, con el mismo código.
 */
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/PhysicsEngine.h"

namespace Haruka::Physics::Fluid {

struct HullSolidMap {
    glm::vec2 origin{ 0.0f };    ///< (x, z) del cuerpo de la esquina del texel (0, 0)
    float     cell = 0.0f;
    int       nx = 0, nz = 0;
    std::vector<glm::vec4> texels;   ///< (y abajo, y arriba, distancia al borde, ángulo de la salida); vacío: abajo > arriba
    float     bottomY = 0.0f;    ///< la cota local más baja (la quilla)
    float     beam = 0.0f, length = 0.0f;   ///< planta: lo corto y lo largo (m)
    bool empty() const { return texels.empty(); }
};

/// El mapa de un casco. `cell` 0 = automático (la manga / 32, con un tope de `maxTexels`).
HullSolidMap buildHullSolidMap(const std::vector<RigidBody::HullSegment>& hull, float cell = 0.0f, int maxTexels = 8192);

/// Una rejilla de presión LEÍDA de un nivel 3D, en sus coordenadas locales (x, y, z desde su esquina, y desde su fondo).
struct PressureGrid {
    int   nx = 0, ny = 0, nz = 0;
    float dx = 0.0f;
    const float*    pa = nullptr;      ///< Pa por celda (i + nx·(j + ny·k))
    const uint32_t* types = nullptr;   ///< 0 aire · 1 agua · 2 sólido
};

/// La presión (Pa manométricos) del agua sobre la cara en `p` con normal `n` (hacia el agua), coordenadas locales de la rejilla. NaN si la
/// rejilla no la tiene (fuera, o sin agua resoluble delante: sólido también detrás). 0 en el aire.
double sampleLiquidPressure(const PressureGrid& g, const glm::dvec3& p, const glm::dvec3& n, double rho = 1025.0, double gravity = 9.81);

} // namespace Haruka::Physics::Fluid
