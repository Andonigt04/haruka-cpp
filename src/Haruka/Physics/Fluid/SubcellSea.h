#pragma once
/**
 * @file SubcellSea.h
 * @brief LA PARTE SUB-CELDA DEL MAR (20-11, punto 2 del agua fina en todas partes): las olas que un nivel de líquido de celda
 *        `dx` NO resuelve (λ < `kResolvedCells`·dx), sacadas del ESTADO DEL MAR determinista (el espectro E(f, θ) de
 *        `World::Water::PlanetSwell`, función pura del reloj del mundo).
 *
 * Andoni (20-11, opción b): niveles de líquido de más de 2 m hasta el horizonte, y "desde lejos se ven las olas perfectamente".
 * Un nivel de 8 m lleva el mar de fondo, pero no las olas de 10-100 m que brillan a 5 km: esas las pone esto, con la energía y la
 * dirección del estado del mar, encima de la superficie que da el líquido (su normal; la forma grande es del líquido). No es una
 * segunda agua: es lo que la rejilla de ESE nivel no puede llevar, y cada nivel pone solo lo suyo (la parte resuelta por él y la
 * de aquí se complementan sin hueco ni doble cuenta: test `subcell_sea_complement`).
 *
 * DETERMINISTA y CONTINUO entre niveles: una ola por (banda de frecuencia, dirección sorteada), con la fase de (semilla, banda,
 * muestra). Las bandas son las de `SpectralGrid` (progresión geométrica) prolongadas con la misma razón por debajo de su última
 * frecuencia (cola de saturación f⁻⁵, Phillips): dos niveles comparten EXACTAMENTE las olas que tienen en común.
 * GL-free. El shader que la evalúa es `assets/shaders/lib/subcell_sea.glsl` (misma cuenta).
 */
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/SpectralWaves.h"

namespace Haruka::Physics::Fluid {

struct SubcellWave {
    float kx = 0.0f, kz = 0.0f;   ///< número de onda (rad/m) en los ejes del MAR (x, z del marco común de los niveles)
    float omega = 0.0f;           ///< rad/s
    float amp = 0.0f;             ///< m
    float phase = 0.0f;           ///< rad
    int   band = 0;               ///< banda de frecuencia (índice global, puede pasar de `SpectralGrid::nf`: la cola)
};

class SubcellSea {
public:
    /// Un nivel resuelve las olas de λ ≥ esto · dx (regla λ/20 del agua fina, `fine-water-10km`).
    static constexpr double kResolvedCells = 20.0;
    static double cutoffLambda(double dx) { return kResolvedCells * dx; }
    /// Olas por banda de frecuencia (direcciones sorteadas con la distribución de la banda; se reparten su energía).
    static constexpr int kDirsPerBand = 2;
    static constexpr int kMaxWaves = 96;      ///< tope (el shader las suma por fragmento)
    static constexpr double kMinLambdaM = 0.3; ///< lo más corto que se pone (más corto, capilar: otra física)

    /// La frecuencia de la banda `i` (puede ser > nf − 1: la cola, con la misma razón).
    static double bandFreq(const SpectralGrid& g, int i);
    static double bandWidth(const SpectralGrid& g, int i);
    /// E(f, θ) de la banda `i` y dirección `j`: el espectro dado, o su COLA de saturación (∝ f⁻⁵ desde la última banda, con su
    /// misma distribución en dirección).
    static double energy(const SpectralGrid& g, const float* E, int i, int j);
    /// Número de onda con profundidad `depth` (m; ≤ 0 = agua honda): ω² = g·k·tanh(k·h).
    static double waveNumber(double omega, double depth, double gravity);

    /// Las olas de λ en [kMinLambdaM, cutoffLambda) del espectro `E` (nf·nd floats, índice i·nd + j), con su fase determinista.
    static std::vector<SubcellWave> build(const SpectralGrid& g, const float* E, double cutoffLambdaM, double depth, uint64_t seed,
                                          int maxWaves = kMaxWaves);
    /// La cota (m) de estas olas en (x, z) del marco del mar, en el instante `t` (s del reloj del mundo).
    static double height(const std::vector<SubcellWave>& w, double x, double z, double t);
    /// Su pendiente (∂η/∂x, ∂η/∂z).
    static glm::dvec2 slope(const std::vector<SubcellWave>& w, double x, double z, double t);
    /// Su varianza de cota (Σ a²/2) y la de su pendiente (Σ a²k²/2).
    static double variance(const std::vector<SubcellWave>& w);
    static double slopeVariance(const std::vector<SubcellWave>& w);
    /// La varianza del ESPECTRO entre λ en [lambdaMin, lambdaMax) (lo que la parte de un nivel tiene que llevar).
    static double spectrumVariance(const SpectralGrid& g, const float* E, double lambdaMin, double lambdaMax, double depth);
    /// Para la GPU: 2 vec4 por ola — (kx, kz, ω, a), (fase, λ, 0, 0).
    static void pack(const std::vector<SubcellWave>& w, std::vector<glm::vec4>& out);
};

} // namespace Haruka::Physics::Fluid
