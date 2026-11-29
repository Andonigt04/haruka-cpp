#pragma once
/**
 * @file World/Lightning.h
 * @brief LOS RAYOS QUE SE VEN Y SE OYEN (27-11). El clima dice dónde y cuándo cae cada rayo (`WeatherSystem::lightningStrikes`, puro);
 *        esto le da cuerpo a cada uno junto al jugador:
 *          · su CANAL: un camino aleatorio guiado (tramos de 40 m, la tortuosidad medida en los rayos, ~16°) de la base de la nube al
 *            suelo con ramas que no llegan, o uno horizontal dentro de la nube; determinista (la semilla es el id del rayo): dos clientes
 *            ven el mismo canal;
 *          · sus DESCARGAS: 1-4 sobre el mismo canal, ~60 ms entre ellas (el parpadeo de un rayo de verdad), dibujadas con las
 *            partículas aditivas genéricas (`Renderer::ParticleSystem`: el bloom hace el resplandor). La luz que da al mundo la pone la
 *            luz del cielo (`PlanetarySystem::lightningFlashAt` → `SkyLight`);
 *          · su TRUENO, por física: cada trozo del canal emite una onda N que llega al oído a d/343 s, más ancha y más grave cuanto más
 *            lejos (la absorción del aire se come los agudos) y con 1/d de amplitud. Su suma ES el trueno — el chasquido del tramo
 *            cercano y el retumbar de los lejanos salen de la geometría del canal, no de un sonido grabado. Suena cuando llega la onda del
 *            tramo más cercano.
 *        Para el juego: `recent()` = los rayos que han caído este frame (daño, fuego, sustos).
 */
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/World/WeatherSystem.h"

namespace Haruka::World::Planet { class PlanetarySystem; }

namespace Haruka::World {

class Lightning {
public:
    struct Segment { glm::dvec3 a, b; float weight = 1.0f; };   ///< weight: 1 el canal principal, menos las ramas

    /// Cada frame: los rayos nuevos alrededor de `eye` (30 km), sus descargas pendientes y sus truenos cuando llegan.
    void update(const Planet::PlanetarySystem& planets, const glm::dvec3& eye);
    /// Los rayos que han caído desde el frame anterior.
    const std::vector<WeatherSystem::Strike>& recent() const { return m_recent; }

    /// El canal de un rayo (mundo): de `top` (en la nube) a `ground`, o horizontal desde `top` si no llega al suelo. `up` = la vertical.
    static std::vector<Segment> channel(const WeatherSystem::Strike& s, const glm::dvec3& top, const glm::dvec3& ground, const glm::dvec3& up);
    /// El trueno de un canal oído en `ear`: PCM mono a `rate` Hz desde que llega la primera onda; `firstArrivalS` = cuándo llega ésa
    /// tras el rayo (d/343 del tramo más cercano). Vacío si está demasiado lejos para oírse (25 km).
    static std::vector<int16_t> thunder(const std::vector<Segment>& ch, const glm::dvec3& ear, float peakKA, int rate, double& firstArrivalS);

    static constexpr double kSoundSpeed = 343.0;
    static constexpr double kHearM = 25000.0;
    static constexpr double kSeeM = 30000.0;

private:
    struct Bolt {
        std::vector<Segment> ch;
        double t0 = 0.0;              ///< reloj del clima del rayo
        float  peakKA = 30.0f;
        bool   ground = true;
        int    strokes = 1, drawn = 0;
        float  strokeGapS = 0.06f;
    };
    struct Thunder { double at = 0.0; glm::dvec3 pos{0.0}; std::vector<int16_t> pcm; };
    double m_last = -1.0;
    std::vector<Bolt> m_bolts;
    std::vector<Thunder> m_thunder;
    std::vector<WeatherSystem::Strike> m_recent, m_tmp;
};

} // namespace Haruka::World
