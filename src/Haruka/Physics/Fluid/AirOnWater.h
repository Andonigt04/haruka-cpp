#pragma once
/**
 * @file AirOnWater.h
 * @brief EL AIRE SOBRE EL AGUA: las constantes que comparten TODOS los solvers de líquido
 *        (`WaterColumns`, `HosOcean`, `ApicFluid`). Una sola verdad.
 *
 * El aire empuja el agua como PRESIÓN (ráfagas de Phillips + abrigo de Jeffreys) y como ARRASTRE. Las
 * formas de ola no están aquí: solo cuánto empuja el aire.
 */
namespace Haruka::Physics::Fluid::AirOnWater {

/// ABRIGO de Jeffreys, p = s·ρa·(U − c)·|U − c|·∂η/∂ξ. Andoni, 2026-10-24: s de las MEDIDAS, no de
/// la teoría. Plant (1982) recopila la presión del aire medida sobre olas: γ/ω = 0,04·(u*/c)² para la
/// energía. Con u*² = Cd·U² y la Cd de Wu a 10 m/s (1,45e-3), eso es s·(ρa/ρw) = 0,04·Cd → s ≈ 0,047.
/// ⚠️ El 0,3 de antes (la teoría de Jeffreys) metía ~6 veces más en las olas cortas que lo medido, y el
/// mar arrancado desde la calma reventaba en g·t/U ≈ 30 (`hos_spinup`).
constexpr double kShelter = 0.047;
/// LA LEY MEDIDA, en el mar abierto (`HosOcean`, CPU y GPU; Andoni 2026-11-01): γ/ω = β·(u*/c)²·cos θ, Plant (1982),
/// para la energía de cada ola, mientras la ola vaya más despacio que el viento en su dirección (c < U·cos θ; como en
/// WAM, la entrada se corta cuando la ola lo alcanza) y como freno (cos θ < 0) en las que van contra él. ⚠️ Jeffreys con
/// el s de arriba (calibrado para U ≫ c) empujaba 3-5× menos que lo medido en las olas del PICO (c/U ~0,5: (U − c)² es
/// un cuarto de U²): el mar arrancado crecía a ~1/3 del ritmo observado (balance de `hos_breaking_diag`, 01-11). En
/// `HosOcean` el `sheltering` es una ESCALA sobre esta ley (kShelter = ×1: estados guardados y API iguales). Las
/// columnas y `ApicFluid` siguen con Jeffreys (una celda no tiene "su c").
constexpr double kPlant = 0.04;
/// Coeficiente de arrastre a 10 m de Wu (1982): u*² = Cd·U².
inline double dragCd(double U10) { return (0.8 + 0.065 * U10) * 1e-3; }
/// RÁFAGAS de Phillips: amplitud de la presión de la turbulencia en ρa·u*².
constexpr double kPhillips = 3.0;

} // namespace Haruka::Physics::Fluid::AirOnWater
