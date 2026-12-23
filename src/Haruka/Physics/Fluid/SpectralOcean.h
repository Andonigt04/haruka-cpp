#pragma once
/**
 * @file SpectralOcean.h
 * @brief EL OLEAJE DEL PLANETA: `SpectralWaves` en cada celda de una malla de océano, y su energía VIAJANDO.
 *
 * Una borrasca levanta mar bajo ella; su parte larga sale de allí y cruza el océano a la velocidad de GRUPO de cada
 * frecuencia (c_g = g/(4πf): las largas primero), siguiendo CÍRCULOS MÁXIMOS, hasta llegar a una costa a miles de km
 * donde ese día no sopla nada. Ese es el MAR DE FONDO que faltaba (Andoni, 14-11).
 *
 *     ∂E/∂t + 1/(R cos φ)·∂(ċ_λ E)/∂λ + 1/(R cos φ)·∂(ċ_φ E cos φ)/∂φ + ∂(θ̇ E)/∂θ = S(E, viento)
 *     ċ_λ = c_g cos θ,  ċ_φ = c_g sin θ,  θ̇ = −c_g cos θ tan φ / R   (θ desde el ESTE, antihorario)
 *
 * El último término es el giro del círculo máximo (Clairaut: cos φ · sin α constante): un oleaje que sale hacia el
 * este desde 30°N se curva hacia el ecuador. La tierra ABSORBE lo que le llega (la costa es otra historia: columnas).
 *
 * Malla: longitud × latitud de `cellDeg`, hasta ±`maxLatDeg`. Esquema: aguas arriba de primer orden en λ, φ y θ
 * (difusivo: el oleaje se ensancha más que en la Tierra, sobre todo en direcciones; ver la cabecera de los tests).
 * Las fuentes van cada `sourceDt` con el viento del clima en cada celda.
 *
 * Marco del planeta: norte = +Y; dir(φ, λ) = (cos φ cos λ, sin φ, −cos φ sin λ), así que el ESTE es
 * cross(norte, dir) — el MISMO marco que usa el clima (`WeatherSystem::windAtWith`).
 */
#include <functional>
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/SpectralWaves.h"

namespace Haruka::Physics::Fluid {

class SpectralOcean {
public:
    struct Config {
        SpectralGrid grid;
        double cellDeg = 5.0;
        double maxLatDeg = 72.0;
        double radius = 0.0;   ///< 0 = sin dar: lo pone quien conoce el planeta (no hay Tierra por defecto)
        double sourceDt = 900.0;      ///< paso de las fuentes (s)
    };
    /// ¿Es mar abierto esta dirección del planeta?
    using OceanFn = std::function<bool(const glm::dvec3& dir)>;
    /// Viento a 10 m en `n` direcciones (vector tangente en el marco del planeta, m/s).
    using WindFn = std::function<void(const glm::dvec3* dirs, int n, glm::dvec3* out)>;
    using ParallelFor = std::function<void(size_t n, const std::function<void(size_t)>& fn)>;

    void init(const Config& c, const OceanFn& isOcean);
    void setParallel(ParallelFor pf) { m_parallel = std::move(pf); }
    const Config& config() const { return m_cfg; }
    const SpectralWaves& waves() const { return m_waves; }
    SpectralWaves& waves() { return m_waves; }

    /** @brief Avanza `dt` s: propagación + fuentes con el viento de `wind` (nulo = sin viento). */
    void advance(double dt, const WindFn& wind);
    double time() const { return m_time; }
    void setTime(double t) { m_time = t; }

    int nlon() const { return m_nlon; }
    int nlat() const { return m_nlat; }
    glm::dvec3 cellDir(int ilon, int ilat) const;
    bool isOcean(int ilon, int ilat) const { return m_ocean[(size_t)ilat * m_nlon + ilon] != 0; }
    float* cell(int ilon, int ilat) { return m_E.data() + ((size_t)ilat * m_nlon + ilon) * m_cfg.grid.bins(); }
    const float* cell(int ilon, int ilat) const { return m_E.data() + ((size_t)ilat * m_nlon + ilon) * m_cfg.grid.bins(); }
    /** @brief Celda que contiene `dir` (-1 si fuera de la malla). */
    bool cellOf(const glm::dvec3& dir, int& ilon, int& ilat) const;

    /** @brief El espectro en `dir`, interpolado entre las celdas de mar (bilineal). `E` con `grid().bins()`. */
    void spectrumAt(const glm::dvec3& dir, float* E) const;
    SpectralStats statsAt(const glm::dvec3& dir) const;
    /** @brief Energía total del océano (m²·m², ∫ m0 dA), para comprobar la conservación. */
    double totalEnergy() const;

    static void latLon(const glm::dvec3& dir, double& lat, double& lon);
    static glm::dvec3 dirOf(double lat, double lon);

private:
    void propagate(double dt);
    void sources(double dt, const WindFn& wind);

    Config m_cfg;
    SpectralWaves m_waves;
    int m_nlon = 0, m_nlat = 0;
    std::vector<float> m_E, m_tmp;
    std::vector<uint8_t> m_ocean;
    double m_time = 0.0, m_sourceDue = 0.0;
    ParallelFor m_parallel;
};

} // namespace Haruka::Physics::Fluid
