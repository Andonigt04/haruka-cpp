#pragma once
/**
 * @file WheelRig.h
 * @brief (29-11) LAS RUEDAS COMO CUERPOS de un vehículo por piezas, como las orugas del tanque: lo que monta y mueve cada rueda en la
 *        física. Lo usan el juego y los tests (el mismo camino).
 *
 * Por rueda, DOS cuerpos y DOS uniones:
 *  · la MANGUETA (su masa: su muelle y las piezas `hubOf` — semieje, diferencial: masa no suspendida) colgada del chasis por su PUNTAL (`RailSpec::Dof::Strut`): sube y baja con el
 *    muelle y el amortiguador de la pieza `suspension` (k, c, recorrido, largo libre) y, si dirige, gira sobre él;
 *  · la RUEDA (un cilindro de goma: la rueda y lo que gira con ella — llanta, buje, tambor —, con su masa) en el EJE de la mangueta
 *    (bisagra), con un MOTOR DE VELOCIDAD que pone la tracción y el freno (`RoadDrive`), y el rozamiento de la rodadura.
 * El suelo la sostiene y la hace rodar por su rozamiento; el chasis sube porque lo empujan los muelles. Nada se coloca a mano.
 *
 * La rueda, su mangueta y el chasis no chocan entre sí (van unidos: el eje del chasis pasa por dentro de la rueda); con todo lo demás, sí.
 */
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Machine/RoadDrive.h"

namespace Haruka::Physics {
class PhysicsEngine;
struct RigidBody;
}

namespace Haruka::Physics::Machine {

struct VehicleDef;

struct WheelRig {
    std::vector<std::shared_ptr<RigidBody>> wheel, knuckle;
    std::vector<int> strut, axle;          ///< ids de los raíles (puntal: chasis→mangueta; eje: mangueta→rueda)
    std::vector<WheelInput> in;            ///< lo último leído de cada rueda (giro en su eje, carga de su muelle)
    /// (29-11) LO CORTADO en la red de la máquina (`MachineNet`), por rueda: su semieje (no tira), su línea de freno (no frena), su
    /// dirección (va recta). Vacío = nada cortado.
    std::vector<char> cutDrive, cutBrake, cutSteer;
    bool ok() const { return !wheel.empty() && wheel.size() == strut.size() && wheel.size() == axle.size(); }
};

/** @brief Monta las ruedas de `drive` (las de `v`, en su orden) como cuerpos unidos a `chassis`, que ya está en `phys` con su pose.
 *  Los cuerpos se llaman `<chasis>_rueda_<i>` y `<chasis>_mangueta_<i>`. */
bool buildWheelRig(const VehicleDef& v, const RoadDrive& drive, PhysicsEngine& phys, const RigidBody& chassis, WheelRig& rig,
                   std::vector<std::string>* issues = nullptr);

/** @brief Un paso: lee el giro y la carga de cada rueda, pasa la tracción (`RoadDrive::step`) y pone el motor de cada eje y la dirección
 *  de cada puntal. Antes de `phys.advance`. */
void stepWheelRig(RoadDrive& drive, const RoadCommand& cmd, WheelRig& rig, PhysicsEngine& phys, double dt);

/** @brief Quita los cuerpos de las ruedas (y con ellos sus uniones). */
void removeWheelRig(WheelRig& rig, PhysicsEngine& phys);

/// (29-11) LAS ARTICULACIONES FÍSICAS (`VehiclePivot::physical`): cada una, un cuerpo con sus piezas unido al chasis por su raíl con
/// motor (bisagra o deslizador). La pata del remolque, la rampa, las puertas.
struct PivotRig {
    std::vector<int> pivot;                          ///< el índice de su pivote en `VehicleDef::pivots`
    std::vector<std::shared_ptr<RigidBody>> body;
    std::vector<int> rail;
    std::vector<double> pos;                         ///< lo pedido ahora (m o grados): va hacia `target` a su ritmo
    std::vector<double> target;
};
/** @brief Monta las articulaciones físicas de `v` (sus cuerpos se llaman `<chasis>_art_<id>`), cada una pidiendo su `restPos`. */
bool buildPivotRig(const VehicleDef& v, PhysicsEngine& phys, const RigidBody& chassis, PivotRig& rig, std::vector<std::string>* issues = nullptr);
/** @brief Pide a las articulaciones del grupo `group` (o la de ese id) la posición `value` (m o grados, dentro de su recorrido). */
int  pivotRigSet(const VehicleDef& v, PivotRig& rig, const std::string& group, double value);
/** @brief Un paso: cada articulación avanza hacia lo pedido a su ritmo (una manivela, un cilindro: no salta). */
void stepPivotRig(const VehicleDef& v, PivotRig& rig, PhysicsEngine& phys, double dt);
void removePivotRig(PivotRig& rig, PhysicsEngine& phys);

/** @brief LO QUE VA MONTADO JUNTO NO CHOCA ENTRE SÍ: chasis, manguetas, ruedas y articulaciones de un vehículo, todos con todos (una
 *  sola llamada por vehículo: el filtro de Jolt es UN grupo por cuerpo). Con el suelo, otros vehículos y el mundo, sí. */
void applyRigNoCollide(PhysicsEngine& phys, const RigidBody& chassis, const WheelRig* wheels, const PivotRig* pivots);

} // namespace Haruka::Physics::Machine
