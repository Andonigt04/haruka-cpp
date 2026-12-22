#pragma once
/**
 * @file Network/ZoneGround.h
 * @brief EL CAMPO DE SUELO EN EL SERVIDOR: el nodo dueño de una zona lo simula y se lo reparte a los jugadores.
 *
 * Lo usa el módulo de reglas (`DefaultRules.cpp`), sin GL: solo simbase (el campo, la tabla, el cielo y el clima).
 *
 *  · CREA las celdas alrededor de cada jugador que la zona avanza (`seePlayer`, desde el `step` de cada entidad), en
 *    `interestM`. Es un radio de JUEGO —hasta dónde llega lo que pasa—, no de dibujo: el servidor no tiene pantalla.
 *    Lejos, cada cliente pinta la estimación de partida, que es lo que esa celda tendría al crearse.
 *  · EL MISMO CIELO Y CLIMA QUE EL CLIENTE: `WeatherSystem` con la semilla del mundo y su escala, el reloj del mundo,
 *    y `ClimateOutput` sobre la cota del suelo que pisa el cliente.
 *  · JUZGA los eventos de jugador (`event`): quién, dónde, cuánto.
 *  · REPARTE: tras cada paso del campo, a cada jugador las celdas de su alrededor que cambiaron (al llegar, todas; y
 *    todas otra vez cada `refreshSteps`, por si se perdió un datagrama). En trozos de un datagrama (`nextFor`).
 *
 * El cliente conectado NO simula: aplica lo que recibe (`GroundField::merge`). Ver docs/guides/MATERIALES.md.
 */
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/Network/FieldEvent.h"
#include "Haruka/World/Materials/GroundField.h"
#include "Haruka/World/WeatherSystem.h"

namespace Haruka::Network {

class ZoneGround {
public:
    struct Setup {
        const World::Materials::MaterialTable* table = nullptr;
        World::Materials::GroundField::Config cfg;
        uint32_t   seed = 0;                 ///< la del mundo: siembra el cielo como en el cliente
        double     weatherTimeScale = 1.0;
        glm::dvec3 center{0.0};              ///< centro del planeta (m)
        double     radius = 0.0;             ///< radio = nivel del mar (m)
        std::function<double(const glm::dvec3& dir)> groundM;   ///< cota del suelo (m) en una dirección
        double     interestM = 1500.0;       ///< radio alrededor de cada jugador en que el campo existe y se manda
        int        refreshSteps = 10;        ///< cada cuántos pasos se manda todo otra vez
        size_t     datagramBytes = 1000;     ///< tamaño de cada trozo
    };

    bool configure(const Setup& s);
    bool configured() const { return m_field.configured(); }

    /// Un jugador que la zona avanza, en su posición GLOBAL. Se le da por visto en el reloj de `step` (el `nowMs` del
    /// último paso, o el del siguiente si aún no hubo ninguno): UN solo reloj, el del host, y nadie mezcla otro.
    void seePlayer(uint32_t uuid, const glm::dvec3& globalPos);
    /// ¿Tiene sentido este evento, sin mirar el estado? (lo que juzga el VALIDADOR, que no tiene el campo de la zona)
    static bool sane(const FieldEvent& e, const World::Materials::MaterialTable& table);
    /// Un evento ya aceptado por el validador, en la zona: `at` GLOBAL. Comprueba el alcance (quien lo pide tiene que
    /// ser un jugador de esta zona y estar cerca) y lo encola al paso siguiente. 1 = aplicado.
    int  event(uint32_t actor, const double at[3], const FieldEvent& e);
    /// Un tick de la zona: crea lo que falte alrededor de los jugadores y avanza hasta `worldTimeS`.
    void step(double worldTimeS, uint64_t nowMs, size_t budgetCellPhases = 200000);
    /// El jugador volvió desde otro punto (reconexión): lo que se le mandó lo tenía un cliente que ya no está, así que
    /// en el próximo `step` va todo otra vez, como a uno recién llegado.
    void rejoin(uint32_t uuid);
    /// El siguiente trozo para `observer` (un jugador), o 0 si no hay nada pendiente.
    size_t nextFor(uint32_t observer, uint8_t* out, size_t cap);

    // ── TRASPASO DE REGIÓN (serializeRegion / mergeRegion / dropRegion del DGS) ──────────────────────────────────────
    /// Las celdas cuyo centro (a la cota del mar, GLOBAL) cae en la esfera.
    std::vector<uint64_t> cellsIn(const glm::dvec3& center, double radius) const;
    /// Esas celdas, en el formato de `GroundField::serialize` (vacío si no hay ninguna).
    std::vector<uint8_t> serializeRegion(const glm::dvec3& center, double radius) const;
    /// Lo que cedió otro nodo. false = huella de tabla distinta o datos rotos (no se aplica nada).
    bool mergeRegion(const uint8_t* p, size_t n);
    /// Suelta las celdas que ya sirve otro nodo.
    void dropRegion(const glm::dvec3& center, double radius);

    World::Materials::GroundField&       field()       { return m_field; }
    const World::Materials::GroundField& field() const { return m_field; }

private:
    uint64_t m_nowMs = 0;   ///< el `nowMs` del último `step`
    struct Player { glm::dvec3 dir{0.0}, pos{0.0}; uint64_t seenMs = 0; bool seenNow = true; int64_t sentStep = -1; int64_t fullStep = -1;
                    std::deque<std::vector<uint8_t>> queue; };
    Setup m_set;
    World::Materials::GroundField m_field;
    World::WeatherSystem m_weather;
    double m_weatherAt = -1e300;
    std::unordered_map<uint32_t, Player> m_players;
    int64_t m_lastShared = -1;
};

} // namespace Haruka::Network
