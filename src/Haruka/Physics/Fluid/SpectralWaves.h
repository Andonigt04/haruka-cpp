#pragma once
/**
 * @file SpectralWaves.h
 * @brief EL OLEAJE A ESCALA DE PLANETA: la energía de las olas por frecuencia y dirección, E(f, θ).
 *
 * Andoni (2026-11-14): con el mar nuevo "no hay ni oleaje ni olas ni rollos". Medido: el mar del juego solo sabe del
 * viento de SU sitio (`OpenSea`, un trozo periódico: nada entra de fuera), y el MAR DE FONDO —el oleaje que llega de
 * borrascas a miles de km aunque aquí no sople— no existía. Esto es lo que lo lleva por el océano.
 *
 * Es la familia de los modelos espectrales de los servicios meteorológicos (WAM, WAVEWATCH III): no resuelve la forma
 * de cada ola (eso es del HOS y de las columnas), sino CUÁNTA energía hay a cada frecuencia y en cada dirección, y la
 * mueve con la física de su balance:
 *
 *      ∂E/∂t + ∇·(c_g E) = S_viento + S_no-lineal + S_rotura
 *
 *  · S_viento: la LEY MEDIDA de Plant (1982), la MISMA del HOS (`AirOnWater::kPlant`): γ/ω = β·(u_⁎/c)²·cos θ mientras
 *    la ola vaya más despacio que el viento en su dirección; freno contra él. Más una semilla diminuta (un mar nunca
 *    es un espejo) para que crezca desde la calma.
 *  · S_no-lineal: las interacciones de CUATRO olas (Hasselmann 1962) en la aproximación DIA (Hasselmann et al. 1985,
 *    la de WAM): pasan energía del pico hacia frecuencias más BAJAS (el mar madura: su ola se alarga) y más altas.
 *    Conserva la energía.
 *  · S_rotura: la SATURACIÓN de ST4 (Ardhuin et al. 2010), la MISMA del HOS (`HosOcean::kSatBr/kSatC`).
 *
 * Las leyes OBSERVADAS de crecimiento (Pierson-Moskowitz, JONSWAP) solo son TESTS (`spectral_*`), nunca entradas.
 * GL-free. La propagación por el planeta va aparte (el balance local de un punto es esto).
 */
#include <cstdint>
#include <vector>

namespace Haruka::Physics::Fluid {

struct SpectralGrid {
    int    nf = 25;          ///< frecuencias, en progresión geométrica
    int    nd = 24;          ///< direcciones (15°)
    double f0 = 0.035;       ///< Hz, la más baja (T ≈ 29 s: el mar de fondo más largo)
    double fr = 1.1;         ///< razón entre frecuencias (la de WAM)
    double g  = 9.81;
    double freq(int i) const;
    double dfreq(int i) const;            ///< ancho del intervalo i (Hz)
    double dtheta() const { return 2.0 * 3.14159265358979323846 / nd; }
    double theta(int j) const { return j * dtheta(); }   ///< dirección HACIA la que va la ola (rad, desde +x)
    int    bins() const { return nf * nd; }
    /// Velocidad de grupo en agua honda, c_g = g/(4π f).
    double groupSpeed(int i) const;
};

/** @brief Lo que el balance de un punto deja medir. */
struct SpectralStats {
    double Hs = 0.0;        ///< altura significativa 4·√m0 (m)
    double fp = 0.0;        ///< frecuencia de pico (Hz)
    double meanDir = 0.0;   ///< dirección media (rad)
    double energy = 0.0;    ///< m0 (m²)
};

class SpectralWaves {
public:
    struct Params {
        double plant = 0.04;          ///< `AirOnWater::kPlant`
        double satBr = 9.0e-4;        ///< `HosOcean::kSatBr`
        double satC  = 2.2e-4;        ///< `HosOcean::kSatC`
        double satHalfAngle = 80.0 * 3.14159265358979323846 / 180.0;
        double dia_C = 3.0e7;         ///< DIA (WAM)
        double dia_lambda = 0.25;
        double rhoAirWater = 1.225 / 1025.0;
        bool   nonlinear = true, wind = true, breaking = true;
    };

    explicit SpectralWaves(const SpectralGrid& g = {});
    SpectralWaves(const SpectralGrid& g, const Params& p);

    const SpectralGrid& grid() const { return m_g; }
    Params& params() { return m_p; }

    /**
     * @brief Avanza las FUENTES de un punto `dt` s (subpasos internos), sin propagación.
     * @param E        espectro del punto, E(f, θ) en m²/(Hz·rad), `grid().bins()` valores (i·nd + j)
     * @param U10      viento a 10 m (m/s)
     * @param windDir  dirección HACIA la que sopla (rad, desde +x)
     */
    void sources(float* E, double U10, double windDir, double dt) const;

    /** @brief Solo las tasas S(f, θ) (m²/Hz/rad/s) de cada término, para medirlas (tests). */
    void rates(const float* E, double U10, double windDir, float* Sin, float* Snl, float* Sds) const;

    SpectralStats stats(const float* E) const;

private:
    void dia(const float* E, float* S, float* D) const;
    /// Viento + semilla (Sin) y rotura (Sds): lo que es lineal en E en cada intervalo.
    void linearRates(const float* E, double U10, double windDir, float* Sin, float* Sds) const;
    double interpE(const float* E, double fi, double dj) const;   ///< E en índice de frecuencia y dirección fraccionarios
    void spread(float* S, double fi, double dj, double v) const;  ///< reparte v entre los 4 vecinos

    void buildDia();

    SpectralGrid m_g;
    Params m_p;
    double m_logFr = 0.0;
    std::vector<float> m_satW;   ///< peso direccional cos² en ±80° (por diferencia de índice)
    /// El DIA PRECALCULADO: dónde caen k3 y k4 de cada frecuencia (índice, peso, cola) y los giros de dirección de las
    /// dos imágenes. Son los mismos en todas las celdas del océano: calcularlos por celda era casi todo el coste.
    struct DiaTap { int i0 = 0; float ti = 0.0f, tail = 1.0f; bool in = false, spread = false; };
    std::vector<DiaTap> m_tapP, m_tapM;
    std::vector<double> m_diaFac;
    int   m_dirP[2] = {}, m_dirM[2] = {};
    float m_tjP[2] = {}, m_tjM[2] = {};
};

} // namespace Haruka::Physics::Fluid
