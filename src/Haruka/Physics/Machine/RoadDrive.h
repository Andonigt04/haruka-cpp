#pragma once
/**
 * @file RoadDrive.h
 * @brief LA TRACCIÓN EN TIERRA de un vehículo por piezas: lo que `MarineDrive` es para un barco. No sabe qué vehículo es (camión,
 *        tractor, coche): lee sus piezas.
 *
 * (29-11) LAS RUEDAS SON CUERPOS, como las orugas del tanque: cada una un cilindro de goma con su masa, colgado del chasis por su
 * PUNTAL (muelle y amortiguador de verdad; las delanteras giran sobre él: la dirección) y girando en su EJE (bisagra). El suelo la
 * aguanta y la hace rodar por su ROZAMIENTO (Jolt); el chasis sube porque lo empujan los muelles. Aquí ya no hay modelo de
 * neumático ni de suspensión: solo lo que la física no hace sola —
 *  · CADENA DE FUERZA: el motor de pistones por piezas (`PistonEngine`, el mismo de los barcos) → EMBRAGUE (par máximo, desliza) →
 *    CAJA → DIFERENCIAL → el MOTOR DE VELOCIDAD de cada eje motriz (velocidad del motor / relación, tope = lo que pasa el embrague).
 *  · FRENOS: ese mismo motor a velocidad 0 con el par del freno de tope. RODADURA: el rozamiento del eje (coeficiente × carga × radio).
 *  · DIRECCIÓN con Ackermann (el ángulo de cada rueda que dirige; lo pone el motor de su puntal).
 *  · TURBO: su eje se acelera con la potencia del ESCAPE y se frena con la del COMPRESOR; su velocidad da la presión de admisión.
 *
 * Las piezas, en el JSON de siempre: `wheel` (dims radius, width, friction, rolling, steer 1 delantera, driven 1 motriz, brake N·m,
 * maxSteerDeg), `suspension` (k N/m, c N·s/m, travel m, rest m = su LARGO LIBRE por debajo del montaje) — la de la rueda más cercana —,
 * `gearbox` (g1..g16, reverse), `differential` (ratio), `clutch` (torque), `starter_motor` (torque), `turbocharger` (maxBoost bar,
 * ratedRpm, inertia), `steering_gear` (torque N·m y stiffness N·m/rad: el servo de la dirección en la mangueta; sin ella, el de serie). El motor, las piezas de sistema "engine" (`assembleEngine`). SIN PIEZAS DE MOTOR (un remolque, un carro) no hay
 * cadena de fuerza: ruedas que ruedan libres y frenan. Con motor y sin caja, directo (1:1); sin diferencial, relación final 1.
 */
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Machine/PistonEngine.h"

namespace Haruka::Physics::Machine {

struct VehicleDef;

struct TireSpec {
    double radius = 0.5, width = 0.3, mass = 60.0;
    double friction = 0.9;             ///< de su goma (Coulomb de Jolt; con el terreno, √(μ·μsuelo))
    double rolling = 0.008;            ///< coeficiente de rodadura (×carga)
};
struct SuspensionSpec {
    double k = 2.0e5;                  ///< N/m
    double c = 1.5e4;                  ///< N·s/m
    double travel = 0.25;              ///< m que puede SUBIR la rueda desde el montaje (al tope)
    double rest = 0.0;                 ///< m: el LARGO LIBRE del muelle, por debajo del montaje (colgando sin carga, la rueda baja esto)
};
struct WheelMount {
    glm::dvec3 hubLocal{ 0.0 };        ///< el buje MONTADO (marco del cuerpo, +x delante, +y arriba)
    TireSpec tire;
    SuspensionSpec susp;
    double steer = 0.0;                ///< 1 = dirige
    bool   driven = false;
    double brakeTorque = 2.0e4;        ///< N·m con el freno a fondo
};
struct DrivelineSpec {
    std::vector<double> gears{ 3.5, 2.1, 1.4, 1.0, 0.8 };   ///< relaciones de la caja, 1ª…
    double reverse = 3.8;
    double finalDrive = 4.1;
    double efficiency = 0.9;
    double clutchTorque = 2500.0;      ///< N·m que transmite el embrague acoplado
    double starterTorque = 800.0;      ///< N·m del motor de arranque EN EL CIGÜEÑAL (pieza `starter_motor`, dims torque)
};
struct TurboSpec {
    bool   present = false;
    double maxBoostRatio = 2.6;        ///< π máxima (abre la válvula de descarga)
    double ratedOmega = 12000.0;       ///< rad/s a la que da πmax (~115 000 rpm)
    double inertia = 3.0e-4;           ///< kg·m² del eje (turbina + compresor)
    double exhaustFraction = 0.30;     ///< del calor del combustible, lo que lleva el escape a la turbina
    double turbineEff = 0.70, compressorEff = 0.72;
    double frictionW = 400.0;          ///< W de cojinetes a velocidad nominal
};
struct RoadCommand {
    double throttle = 0.0;             ///< 0..1
    double brake = 0.0;                ///< 0..1
    double steer = 0.0;                ///< −1..1 (+ = a la izquierda, hacia +z)
    int    gear = 0;                   ///< −1 atrás, 0 punto muerto, 1..N
    double clutch = -1.0;              ///< 1 acoplado, 0 pisado; < 0 = AUTOMÁTICO (se acopla con las vueltas, como uno centrífugo)
    bool   starter = false;
    bool   ignition = true;
};
/// Lo que la física dice de cada rueda: su giro en el eje (rad/s, + hacia delante), su carga (N, lo que empuja su muelle) y el par que
/// hizo el motor de su eje.
struct WheelInput { double omega = 0.0, load = 0.0, spinTorque = 0.0; };   ///< (spinTorque: lo que hizo el motor de su eje en el paso anterior, N·m)
/// Lo que la tracción pide a cada rueda: el MOTOR DE SU EJE (velocidad y tope; tope 0 = suelto), su rozamiento de eje y su dirección.
struct WheelDrive { double spinOmega = 0.0, spinTorque = 0.0, frictionTorque = 0.0, steerRad = 0.0; };

class RoadDrive {
public:
    RoadDrive(const EngineSpec& engine, const DrivelineSpec& line, std::vector<WheelMount> wheels, const TurboSpec& turbo,
              double maxSteerRad = 0.6);
    /// Sin cadena de fuerza (no tiene piezas de motor): solo ruedas y frenos.
    explicit RoadDrive(std::vector<WheelMount> wheels, double maxSteerRad = 0.6);
    /// Un paso: con el giro y la carga de cada rueda (de sus cuerpos), lo que hay que pedir al eje y al puntal de cada una.
    const std::vector<WheelDrive>& step(double dt, const RoadCommand& cmd, const std::vector<WheelInput>& wheels);

    bool hasEngine() const { return m_engine.has_value(); }
    PistonEngine&       engine()       { return *m_engine; }   ///< solo con `hasEngine()`
    const PistonEngine& engine() const { return *m_engine; }
    const std::vector<WheelMount>& wheels() const { return m_wheels; }
    const std::vector<WheelDrive>& wheelDrives() const { return m_out; }
    const DrivelineSpec& driveline() const { return m_line; }
    double turboOmega() const { return m_turboOmega; }
    double boostPa() const { return m_boostPa; }
    double clutchTorque() const { return m_clutchTorque; }   ///< N·m que pasó el embrague en el último paso
    /// (28-11) kg/s de combustible que quemó el motor en el último paso, MEDIA de sus subpasos (lo que gastan los depósitos).
    double fuelKgPerS() const { return m_fuelKgS; }
    double maxSteer() const { return m_maxSteer; }
    /// LA DIRECCIÓN (28-11), de la pieza `steering_gear`: el par máximo de su servo en cada mangueta y su RIGIDEZ (N·m por radián de
    /// error). Un servo de dirección es rígido: con la de serie (4·10⁵ N·m/rad) el roce del neumático al girar (~1 kN·m) lo aparta 0,15°.
    double steerTorque() const { return m_steerTorque; }
    double steerStiffness() const { return m_steerStiffness; }
    void setSteering(double torque, double stiffness) { m_steerTorque = torque; m_steerStiffness = stiffness; }

private:
    std::optional<PistonEngine> m_engine;   ///< vacío: sin cadena de fuerza
    DrivelineSpec m_line;
    std::vector<WheelMount> m_wheels;
    std::vector<WheelDrive> m_out;
    TurboSpec m_turbo;
    double m_maxSteer;
    double m_steerTorque = 3.0e4, m_steerStiffness = 4.0e5;
    double m_turboOmega = 0.0, m_boostPa = 1.0e5, m_clutchTorque = 0.0, m_teAvg = 0.0, m_fuelKgS = 0.0;
};

/** @brief De las piezas de un vehículo (`VehicleDef`: ruedas, muelles, caja, diferencial, embrague, turbo y su motor) a su tracción.
 *  `issues` dice qué falta. Sin ruedas, vacío. */
std::vector<RoadDrive> buildRoadDrives(const VehicleDef& v, std::vector<std::string>* issues = nullptr);

} // namespace Haruka::Physics::Machine
