#pragma once
/**
 * @file PlanetSwell.h
 * @brief EL OLEAJE DEL PLANETA EN EL JUEGO: `SpectralOcean` sobre el océano del mundo, con el viento del clima, al día
 *        con el reloj del mundo y sin parar el frame.
 *
 * Andoni (14-11): el mar nuevo sale "liso, sin oleaje ni olas". En la franja de 30° el viento local es ~1 m/s (allí el
 * zonal cruza cero) y el mar de un sitio solo sabía de SU viento: el MAR DE FONDO que llega de borrascas lejanas no
 * existía en el juego. La física ya está (`SpectralWaves`: Plant + DIA + ST4, las constantes del HOS; `SpectralOcean`:
 * velocidad de grupo y círculos máximos). Esto es su servicio:
 *
 *   · el OCÉANO es el del mundo (`OceanFn`: el lecho del planeta bajo el nivel del mar, como el de las columnas);
 *   · el VIENTO es el del clima (una copia de `WeatherSystem` llevada a la hora del mar: el clima es determinista);
 *   · ARRANQUE: el oleaje tarda días en cruzar un océano (1 000 km/día el de 0,05 Hz), así que el modelo empieza
 *     `spinUpS` antes de la hora del mundo y corre ese pasado en un trabajo de FONDO; mientras, `ready()` es falso;
 *   · luego se mantiene al día por pasos de `stepS` (el oleaje cambia en horas: no hace falta más), también de fondo;
 *   · lo que se consulta (`spectrumAt`) es una FOTO del último paso acabado: el trabajo nunca bloquea al frame.
 *
 * GL-free: el mismo servicio vale para un servidor sin GPU.
 */
#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/SpectralOcean.h"

namespace Haruka::World { class WeatherSystem; }

namespace Haruka::World::Water {

class PlanetSwell {
public:
    struct Config {
        double cellDeg  = 5.0;            ///< celda de la malla de océano (°)
        double spinUpS  = 4.0 * 86400.0;  ///< pasado que corre al arrancar (s del mundo)
        double stepS    = 1800.0;         ///< cada cuánto (s del mundo) se pone al día
        double radius   = 6371000.0;
    };
    using OceanFn = Physics::Fluid::SpectralOcean::OceanFn;
    using ParallelFor = Physics::Fluid::SpectralOcean::ParallelFor;

    /// El OCÉANO a partir del lecho del planeta (`bed(dir)` = cota del suelo en m, la del juego): una celda es mar si
    /// la mayoría de 9 muestras repartidas en ella (`spreadRad`) está más honda que `minDepthM`. La tierra absorbe lo
    /// que le llega; una celda de 5° de media costa cuenta como lo que más tenga. La usan el juego y los tests.
    /// EL MAR DE FONDO FIJO DE LOS TESTS (22-11, ver `HARUKA_SEA_FIXED` en el .cpp). Con un 4º campo `analitico` es además un MONTAJE DE
    /// TEST analítico (regla de Andoni del 14-11: una ola fija solo como montaje de test): el mar abierto NO lo recibe y las ondas
    /// lineales de abajo entran por las consultas de las que el agua dinámica toma su borde (`OpenSea::stateAt`/`elevationAt`).
    struct FixedWave { glm::dvec2 dir{ 1.0, 0.0 }; double omega = 0.0, a = 0.0, phase = 0.0; };   ///< dir: hacia donde va (este, norte)
    static bool fixedOn();
    static bool fixedAnalytic();
    static double fixedPeakPeriod();
    static const std::vector<FixedWave>& fixedWaves();   ///< las ondas del modo analítico (vacía si no)
    static OceanFn oceanFromBed(std::function<double(const glm::dvec3&)> bed, double spreadRad = 0.03, double minDepthM = 20.0);

    PlanetSwell();
    ~PlanetSwell();

    /// La malla y su océano. No corre nada.
    void init(const Config& c, const OceanFn& ocean);
    void setParallel(ParallelFor pf);
    const Config& config() const { return m_cfg; }

    /// SÍNCRONO: lleva el modelo hasta `t` con el viento de `wx` (lo mueve de hora: pasa una copia). El arranque es
    /// `setTime(t − spinUpS)` + `advanceTo(t)`. Lo usan los tests y el trabajo de fondo.
    void advanceTo(double t, WeatherSystem& wx);
    double time() const { return m_ocean.time(); }
    void setTime(double t) { m_ocean.setTime(t); }

    /// DE FONDO: arranca (la primera vez, con el pasado) o se pone al día si va `stepS` por detrás y no hay un trabajo
    /// en marcha. `wx` se copia. Llamar cada frame es barato.
    void update(const WeatherSystem& wx, double worldTime);
    bool ready() const { return m_ready.load(); }
    /// Espera al trabajo en marcha (al cerrar, o en los tests).
    void wait();

    /// El espectro E(f, θ) en `dir` (bins de `grid()`; θ HACIA donde va la ola, desde el ESTE, antihorario mirando
    /// desde fuera), de la última foto. false si aún no hay foto.
    bool spectrumAt(const glm::dvec3& dir, std::vector<float>& E) const;
    Physics::Fluid::SpectralStats statsAt(const glm::dvec3& dir) const;
    const Physics::Fluid::SpectralGrid& grid() const { return m_cfg_grid; }
    const Physics::Fluid::SpectralOcean& model() const { return m_ocean; }   ///< solo con el trabajo parado (tests)

private:
    void publish();

    Config m_cfg;
    Physics::Fluid::SpectralGrid m_cfg_grid;
    Physics::Fluid::SpectralOcean m_ocean;          ///< el que corre (solo lo toca el trabajo)
    std::unique_ptr<Physics::Fluid::SpectralOcean> m_snap;   ///< la foto que se consulta
    mutable std::mutex m_snapMx;
    std::unique_ptr<WeatherSystem> m_wx;            ///< la copia del clima del trabajo
    std::future<void> m_job;
    std::atomic<bool> m_ready{ false };
    bool m_started = false;
};

} // namespace Haruka::World::Water
