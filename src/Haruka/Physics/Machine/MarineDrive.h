#pragma once
/**
 * @file MarineDrive.h
 * @brief UNA LÍNEA DE EJE: motor → reductora/inversora → eje → hélice, y los timones en su estela.
 *
 *  An engine component the game uses. It does not move the boat by itself: it returns FORCE and TORQUE on the
 * juego. No mueve el barco por su cuenta: devuelve FUERZA y PAR sobre el centro de masas del casco
 * (el que da `PhysicsEngine::centerOfMassWorld`), y quien lo use los suma a `externalForce/Torque`
 * junto con lo demás que empuje ese cuerpo. Un acorazado con cuatro ejes son cuatro `MarineDrive`.
 *
 * Todo sale de la misma agua que dibuja el render y que usa la flotación: la hélice y el timón
 * preguntan `waterSurfaceAt` (¿están mojados?) y `waterVelocityAt` (¿qué agua les llega?).
 *
 * Acoples, y lo que es modelo:
 *  · El motor ve la hélice POR LA REDUCTORA: Q_motor = Q_hélice / (i·η). Dentro de un paso, la carga
 *    sigue la ley de hélice local Q ∝ ω² desde el valor del principio del paso (la hélice BEM no se
 *    resuelve en cada subpaso del cigüeñal).
 *  · La inercia de la hélice y el eje entra al cigüeñal dividida por i².
 *  · El timón ve la estela de la hélice con la ley del disco actuador: a d por detrás del disco, la
 *    velocidad inducida es u·(1 + d/√(d² + R²)).
 *  · El barco recibe el par de reacción −Q a lo largo del eje (lo que escora una lancha al acelerar).
 *  · Sin estela del casco (w = 0) y sin cavitación.
 */
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/Physics/Foil.h"
#include "Haruka/Physics/Machine/PistonEngine.h"
#include "Haruka/Physics/Machine/Propeller.h"

namespace Haruka::Physics {
struct RigidBody;
class IWorldProvider;
}

namespace Haruka::Physics::Machine {

struct ShaftLine {
    PropellerSpec prop;
    glm::dvec3 propLocal{ 0.0 };            ///< centro del disco, marco LOCAL del casco
    glm::dvec3 axisLocal{ 1.0, 0.0, 0.0 };  ///< hacia proa: el empuje avante va por aquí
    double gearRatio = 2.0;                 ///< vueltas del cigüeñal por vuelta de hélice
    double gearEff = 0.97;
    double shaftInertia = 0.02;             ///< kg·m² del eje (la hélice lleva la suya)
    double starterTorque = 150.0;           ///< N·m del motor de arranque
};

struct RudderMount {
    FoilSpec foil;
    glm::dvec3 local{ 0.0 };                ///< centro de presión, marco LOCAL
    glm::dvec3 spanLocal{ 0.0, 1.0, 0.0 };  ///< eje de la mecha
    glm::dvec3 chordLocal{ -1.0, 0.0, 0.0 };///< a 0°: del canto de ataque al de salida (hacia popa)
    double maxDeg = 35.0;
    /// (28-11) le llega MANDO (en una red declarada, un enlace del puesto): si no, queda a la vía (0°) — es una aleta fija.
    bool steered = true;
};

/// (28-11) LO CORTADO en la red de la máquina, aplicado a UNA línea de eje (`MachineNet`, `machineNetMarineCuts`). Por motor del eje
/// (en el orden de `engines()`): su combustible (se para), su gas (al ralentí) y su eje (gira suelto, no carga la hélice); por eje: la
/// cadena reductora → eje → hélice (la hélice no recibe par), el inversor y el timón (se quedan donde estaban) y el arranque.
struct MarineCuts {
    std::vector<char> engineFuel, engineThrottle, engineLoose;
    bool shaft = false, gear = false, starter = false, rudder = false;
};

struct DriveCommand {
    double throttle = 0.0;   ///< 0..1
    int    gear = 0;         ///< +1 avante, 0 punto muerto, −1 atrás
    double rudderDeg = 0.0;  ///< + = gira la cuerda de −x hacia +z (ver test)
    bool   starter = false;
    bool   ignition = true;
};

struct DriveOutput {
    glm::dvec3 force{ 0.0 };    ///< N, mundo, sobre el centro de masas
    glm::dvec3 torque{ 0.0 };   ///< N·m, mundo
    PropellerResult prop;
    double propRps = 0.0;
    bool   propWet = false;
    std::vector<FoilForce> rudders;
};

class MarineDrive {
public:
    MarineDrive(const EngineSpec& engine, const ShaftLine& shaft, std::vector<RudderMount> rudders = {});
    /// VARIOS MOTORES ENGRANADOS a la misma reductora (el acorazado lleva cuatro por eje). Giran juntos:
    /// tras cada paso se igualan a la media pesada por su inercia (conserva el momento angular), y cada
    /// uno carga con su parte del par de la hélice.
    MarineDrive(const std::vector<EngineSpec>& engines, const ShaftLine& shaft, std::vector<RudderMount> rudders = {});

    /**
     * @brief Un paso: avanza el motor y devuelve lo que la hélice y los timones hacen al casco.
     * @param comWorld centro de masas del casco (`PhysicsEngine::centerOfMassWorld`)
     */
    DriveOutput step(double dt, const DriveCommand& cmd, const RigidBody& hull, const glm::dvec3& comWorld,
                     const IWorldProvider& world, double rho);

    PistonEngine&       engine()       { return m_engines.front(); }
    const PistonEngine& engine() const { return m_engines.front(); }
    std::vector<PistonEngine>&       engines()       { return m_engines; }
    const std::vector<PistonEngine>& engines() const { return m_engines; }
    /// Potencia al freno de todos los motores del eje (W), del último paso.
    double brakePowerW() const;
    const ShaftLine&    shaft()  const { return m_shaft; }
    const std::vector<RudderMount>& rudders() const { return m_rudders; }
    const DriveOutput&  last()   const { return m_last; }
    /// (28-11) lo cortado en su red, para los pasos siguientes
    void setCuts(const MarineCuts& c) { m_cuts = c; }
    const MarineCuts& cuts() const { return m_cuts; }
    /// (28-11) qué MOTOR del vehículo (el `engine` de sus piezas) es cada uno de `engines()`, para la red; y si el eje no tiene motor
    /// de verdad (en la red no le llega ninguno: la hélice gira suelta).
    std::vector<int> engineIds;
    bool noEngine = false;

private:
    std::vector<PistonEngine> m_engines;
    ShaftLine m_shaft;
    std::vector<RudderMount> m_rudders;
    DriveOutput m_last;
    MarineCuts m_cuts;
    int m_gearHeld = 0;          ///< el inversor, donde quedó (cortado su mando, no se mueve)
    double m_rudderHeld = 0.0;   ///< el timón, donde quedó
};

} // namespace Haruka::Physics::Machine
