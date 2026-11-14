#pragma once
/**
 * @file SwellForcing.h
 * @brief EL OLEAJE QUE LLEGA A UN TROZO DE HOS: la energía de `SpectralOcean` en los modos del MISMO estado.
 *
 * El mar del juego es un trozo PERIÓDICO de HOS (`OpenSea`): por construcción no le entra nada de fuera, así que el
 * mar de fondo de una borrasca lejana no podía llegar nunca (Andoni 14-11: "no hay ni olas ni oleaje"). El oleaje
 * del planeta sí lo sabe (`SpectralOcean`: cuánta energía llega a cada frecuencia y dirección). Esto lo mete en el
 * HOS sin una segunda capa ni sumar mares (las reglas del agua): como TASAS por ola del propio estado, el flujo que
 * entraría por los bordes si el trozo no fuera periódico.
 *
 *  · Cada modo del estado son dos olas (A hacia +k, B hacia −k, como el abrigo de Jeffreys y `setBandRates`). La
 *    energía que el oleaje trae a la ola (k, θ) es Ψ(k, θ)·Δkx·Δky, con Ψ = E(f, θ)·(df/dk)/k = E·ω/(4π·k²) (agua
 *    honda) — la densidad del espectro por número de onda.
 *  · Solo SUBE lo que falta: si la ola del HOS ya tiene esa energía o más (su propio viento, su propia física), su
 *    tasa es 0. Así nunca se cuenta dos veces el mar local (el modelo espectral también lo tiene).
 *  · La tasa lleva a la energía que llega en el tiempo que la ola tarda en cruzar el trozo (L/c_g, mínimo `tauMinS`):
 *    γ = ln(E_llega / E_ahora) / τ, con un tope (un modo casi vacío no explota).
 *  · Fuera de lo que el espectro resuelve (f fuera de su malla de frecuencias) no toca nada: lo corto es del HOS y de
 *    la escalera.
 *
 * Las tasas se dan con `HosOcean::setBandRates` / `GpuHosOcean::setBandRates` (dA/dt += ½·γ·A, la MISMA cuenta en CPU
 * y GPU). Un modo a CERO exacto no crece con una tasa: `seedQuietModes` le pone la semilla de un mar que nunca es
 * un espejo (los modos nuevos al doblar el trozo son cero exacto: el campo de L es periódico en 2L).
 *
 * El marco del espectro: θ HACIA donde va la ola. `rotateSpectrum` lo lleva del marco del planeta al del trozo.
 */
#include <cstdint>
#include <vector>

#include "Haruka/Physics/Fluid/SpectralWaves.h"

namespace Haruka::Physics::Fluid {

class HosOcean;

struct SwellForcingStats {
    double targetHs = 0.0;    ///< Hs de lo que el oleaje trae a los modos del trozo (los que caben)
    double stateHs = 0.0;     ///< Hs del estado en esos mismos modos
    int    forced = 0;        ///< olas con tasa > 0
};

/** @brief E(f, θ) llevado a otro marco: `out(θ) = in(sign·θ + angle)`. Un giro: sign +1 y angle = ángulo del eje x
 *  del nuevo marco en el de `in`. Un marco en ESPEJO (otra mano): sign −1. */
void rotateSpectrum(const SpectralGrid& g, const float* in, double angle, float* out, int sign = 1);

/** @brief Ola de pico del espectro (m; 0 si no hay energía). */
double spectrumPeakWavelength(const SpectralGrid& g, const float* E);

/**
 * @brief Las tasas por ola (`rateA`/`rateB`, N×N como el estado) que llevan las olas del trozo a la energía que trae
 *        el oleaje `E` (ya en el marco del trozo).
 * @param tauMinS   tiempo mínimo para llegar (s)
 * @param maxLnGain tope de ln(E_llega/E_ahora) por tasa
 */
SwellForcingStats swellRates(const SpectralGrid& g, const float* E, const HosOcean& h, double tauMinS,
                             std::vector<double>& rateA, std::vector<double>& rateB, double maxLnGain = 12.0);

/**
 * @brief EL OLEAJE QUE YA HABÍA LLEGADO, como estado: cada ola del trozo con MENOS energía que la que trae `E` pasa a
 *        tenerla (ola libre, fase de `seed`); las que tienen más no se tocan. Es el estado inicial del mar de fondo (el
 *        modelo espectral dice que lleva días llegando), igual que el HOS arranca del estado arrancado; luego las
 *        tasas (`swellRates`) mantienen lo que sigue entrando. @return olas puestas.
 */
int initSwellModes(const SpectralGrid& g, const float* E, HosOcean& h, uint64_t seed);

/**
 * @brief La semilla de un mar en calma: a cada modo de |η̂| menor que `floorM` (m), una ola LIBRE de esa amplitud con
 *        fase de `seed` (hacia +k; φ̂ la suya). No toca los que ya tienen más. @return cuántos sembró.
 */
int seedQuietModes(HosOcean& h, double floorM, uint64_t seed);

} // namespace Haruka::Physics::Fluid
