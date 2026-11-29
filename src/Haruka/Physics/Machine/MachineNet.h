#pragma once
/**
 * @file MachineNet.h
 * @brief (29-11) LA RED DE UNA MÁQUINA: sus partes como NODOS y lo que pasa entre ellas como ENLACES con tipo — para MIRARLA (qué
 *        entra y sale de cada parte, sus testigos) y para INTERVENIRLA (cortar un enlace cambia la física).
 *
 * Se monta SOLA desde las piezas del vehículo (`VehicleDef`) y lo que la física ya monta de ellas (`RoadDrive`, `WheelRig`, `PivotRig`):
 *   puesto ─mando→ motor, caja, frenos, puntales (dirección), arranque, articulaciones
 *   depósito ─combustible→ motor · turbo ─aire→ motor · arranque ─eje→ motor
 *   motor ─eje→ embrague ─eje→ caja ─eje→ diferencial ─semieje→ cada rueda motriz
 *   freno_i ─par→ rueda_i · chasis ─carga→ puntal_i ─carga→ rueda_i · chasis ─carga→ cada articulación
 * Cada nodo lleva sus VALORES de este paso y un TESTIGO (apagado / bien / aviso / fallo) con su motivo; cada enlace, lo que pasa por él.
 *
 * CORTAR (`cut`) un enlace: el combustible → el motor se para; un eje de la cadena → no hay tracción; un semieje → esa rueda no tira; la
 * línea de freno de una rueda → no frena; su dirección → no gira; el mando de una articulación → no obedece. Lo aplica quien la usa
 * (`machineNetCuts` dice qué está cortado).
 */
#include <string>
#include <vector>

namespace Haruka::Physics {
class PhysicsEngine;
struct RigidBody;
}

namespace Haruka::Physics::Machine {

struct VehicleDef;
class RoadDrive;
struct RoadCommand;
class MarineDrive;
struct DriveCommand;
struct MarineCuts;
struct WheelRig;
struct PivotRig;

enum class NetPort { Shaft, Fuel, Air, Control, Load };
enum class NetLamp { Off, Ok, Warn, Fail };

struct NetNode {
    std::string id, kind, label;
    NetLamp lamp = NetLamp::Off;
    std::string note;                                      ///< por qué el testigo está así ("patina", "calado", "a tope")
    std::vector<std::pair<std::string, double>> values;    ///< lo que mide ahora (nombre con su unidad, valor)
    int col = 0, row = 0;                                  ///< dónde va en el dibujo (columna de la cadena, fila)
    int index = -1;                                        ///< la rueda o articulación que es (−1 = ninguna)
    int engine = -1;                                       ///< (28-11) el MOTOR del vehículo que es (o al que va: un acoplamiento)
    int shaft = -1;                                        ///< (28-11) la LÍNEA DE EJE a la que pertenece (reductora, eje, hélice, timón, arranque)
};

struct NetLink {
    int from = -1, to = -1;
    NetPort type = NetPort::Control;
    std::string label;
    bool cut = false;
    bool cuttable = true;
    double value = 0.0;                                    ///< lo que pasa ahora (par, caudal, señal, carga…)
    std::string unit;
};

struct MachineNet {
    std::string name;
    std::vector<NetNode> nodes;
    std::vector<NetLink> links;
    int find(const std::string& id) const;
    int link(const std::string& from, const std::string& to) const;
};

/// Lo que la física sabe de la máquina en este paso (todo puede faltar: un barco no tiene ruedas, un remolque no tiene motor).
struct NetLive {
    const VehicleDef* def = nullptr;
    const RoadDrive* drive = nullptr;
    const WheelRig* wheels = nullptr;
    const PivotRig* pivots = nullptr;
    const PhysicsEngine* phys = nullptr;
    const RigidBody* chassis = nullptr;
    const RoadCommand* cmd = nullptr;
    double starterLeft = 0.0;
    std::string couplingTo;                                ///< con quién va enganchada (la quinta rueda), si va
    const std::vector<MarineDrive>* marine = nullptr;      ///< (28-11) un barco: sus líneas de eje
    const DriveCommand* marineCmd = nullptr;
};

/** @brief Monta la red desde las piezas y lo que la física montó de ellas. */
MachineNet buildMachineNet(const VehicleDef& v, const RoadDrive* drive, const WheelRig* wheels, const PivotRig* pivots);
/** @brief Pone los valores y los testigos de este paso. */
void updateMachineNet(MachineNet& net, const NetLive& live);

/// Lo que está cortado, por efecto.
struct NetCuts {
    bool fuel = false, drive = false, starter = false, throttle = false, gear = false;
    std::vector<bool> wheelDrive, wheelBrake, wheelSteer, pivotControl;
};
NetCuts machineNetCuts(const MachineNet& net, size_t nWheels, size_t nPivots);

/** @brief LO CORTADO, APLICADO: al mando de este paso (combustible → encendido fuera; un eje de la cadena → sin marcha; gas y arranque
 *  sueltos) y a las ruedas (semieje, freno, dirección por rueda). El mismo camino en el juego y en los tests. */
void applyNetCuts(const NetCuts& cuts, RoadCommand& cmd, WheelRig& wheels);

/** @brief (28-11) LO CORTADO, para cada LÍNEA DE EJE de un barco (en el orden de `drives`): por motor, su combustible, su gas y su eje
 *  (gira suelto); por eje, la cadena reductora → eje → hélice, el inversor, el arranque y el timón. */
std::vector<MarineCuts> machineNetMarineCuts(const MachineNet& net, const std::vector<MarineDrive>& drives);

/** @brief Corta (o une) el enlace `from → to`. false si no existe o no se puede cortar. */
bool machineNetSetCut(MachineNet& net, const std::string& from, const std::string& to, bool cut);

/** @brief La red en texto (consola): nodos con su testigo y valores, y los enlaces con lo que pasa. */
std::string machineNetText(const MachineNet& net);

const char* netPortName(NetPort p);

} // namespace Haruka::Physics::Machine
