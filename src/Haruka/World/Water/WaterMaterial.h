#pragma once
/**
 * @file World/Water/WaterMaterial.h
 * @brief EL AGUA COMO MATERIAL de un líquido (`Physics::Fluid::ApicFluid::Config::aeration*`): lo que hace espuma y rociada es del
 *        material, no de quien lo simula (la espuma es aireación genérica de cualquier líquido). Antes en `LiquidPatch` (la franja,
 *        quitada el 27-11: el mar entero es `LiquidSea`).
 */

#include "Haruka/Renderer/IsoSurface.h"

namespace Haruka::World::Water {

struct WaterMaterial {
    /// LA AIREACIÓN DEL AGUA: el labio que cae desgarra el agua a ~10-30 1/s (frente de ~3 m/s sobre ~0,2 m); las olas que no rompen,
    /// < 1 1/s. La espuma de mar dura unos segundos (las burbujas suben y revientan). Medido en `ApicFluidCalmFoam`.
    static constexpr float kAerationShear = 10.0f, kAerationGain = 3.0f, kAerationSpray = 6.0f, kAerationLife = 2.5f;
    /// La gota de agua que cae atrapa aire a partir de ~1 m/s (la rociada de una rompiente va a 5-7 m/s; el ruido de una superficie
    /// que no rompe, ≤ 0,4 m/s: `ApicFluidCalmFoam`).
    static constexpr float kAerationSprayV = 1.0f;
    /// Lo que tarda en asentarse un agua recién sembrada (s): mientras, su movimiento no es un desgarro y no gana espuma. Con 4 /s de
    /// umbral y sin esto la franja salía blanca entera al nacer (14-11); con 10 /s solo cuenta el labio que cae.
    static constexpr double kAerationSettleS = 4.0;

    /// LO QUE EL MATERIAL (`water_surface.frag`) LEE DEL MAR ABIERTO (`lib/open_sea.glsl`: UBO 27, SSBO 22 y 23) para el grano que la
    /// celda no resuelve. Sin mar abierto (handles vacíos), rellenos a cero: `uSeaAnchor.w` = 0 → no se lee nada.
    static void seaBindings(RHI::BufferHandle params, RHI::BufferHandle surface, RHI::BufferHandle levels, Renderer::IsoSurface::Binding out[3]) {
        out[0] = { 27, params, true }; out[1] = { 22, surface, false }; out[2] = { 23, levels, false };
    }
};

} // namespace Haruka::World::Water
