#pragma once
/**
 * @file AirDrive.h
 * @brief (29-11) LO QUE HACE VOLAR a un vehículo por piezas: lo que `MarineDrive` es para un barco y `RoadDrive` para un camión. No
 *        sabe qué vehículo es: lee sus piezas y devuelve la fuerza y el par que le hacen el maná y el aire en cada paso.
 *
 *  · CRISTAL DE LEVITACIÓN (`levitation_crystal`: dims liftN, manaW, tauS): MAGIA CON NÚMERO (docs/VEHICULOS.md §16): empuja a lo
 *    largo de la vertical del cuerpo con su carga (0..1) × liftN, en su sitio (un cristal adelantado cabecea), y gasta carga × manaW
 *    de maná. La carga sigue a lo pedido con su constante de tiempo (un cristal no se enciende de golpe).
 *  · VENTILADOR ENTUBADO (`ducted_fan`: dims diameter, tauS; `pivot` = su GÓNDOLA basculante) movido por una CÁMARA DE REACCIÓN de
 *    viento+fuego (`reaction_chamber` con `fan`: dims powerW, manaW por W): ENERGÍA HÍBRIDA — la cámara elemental da la potencia, el
 *    ventilador la convierte por la TEORÍA DEL MOMENTO: T = (2·ρ·A)^⅓ · P^⅔ (estático; con velocidad axial, menos). Empuja a lo largo de
 *    su eje girado por su góndola.
 *  · SUPERFICIE AERODINÁMICA (`aero_surface`: dims area, aspect, clAlpha /rad, cd0, stallDeg, e; `normal` en el marco de la pieza;
 *    `control` pitch|roll|yaw con maxDeflDeg y sign): sustentación ½ρv²S·CL(α) y resistencia ½ρv²S·(CD0 + CL²/(πeAR)); pasada la
 *    PÉRDIDA, CL cae a la de una placa (sin(2α)/… ) — lo que hace importante a un ala. El viento relativo es el del punto de la pieza
 *    (v + ω×r). Las de mando suman su deflexión al ángulo.
 *  · DEPÓSITO DE MANÁ (`mana_reservoir`: dims capacityMJ): lo gastan cristales y cámaras; vacío, no hay levitación ni empuje.
 *  · ORBE DE EQUILIBRIO (`balance_orb`: dims gain): pieza mágica que mantiene la nave nivelada repartiendo la carga entre cristales
 *    (un PD sobre la inclinación y su velocidad). Sin orbe (o cortado), la nave se lleva a mano.
 *
 * El aire: densidad ρ = 1,225·e^(−h/8500) kg/m³ a la altura h sobre el radio del planeta.
 */
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Haruka::Physics {
struct RigidBody;
class IWorldProvider;
}

namespace Haruka::Physics::Machine {

struct VehicleDef;

struct AirCommand {
    double lift = 0.0;        ///< 0..1: carga pedida a los cristales (el colectivo)
    double throttle = 0.0;    ///< 0..1: potencia de las cámaras de los ventiladores
    double pitch = 0.0;       ///< −1..1: + morro arriba
    double roll = 0.0;        ///< −1..1: + ala derecha abajo (alabeo a la derecha)
    double yaw = 0.0;         ///< −1..1: + a la derecha
    double tiltDeg = 0.0;     ///< góndolas: 0 = empuje hacia arriba, 90 = hacia delante
    bool   ignition = false;  ///< cámaras encendidas
};

struct Crystal { glm::dvec3 pos{ 0.0 }; double liftN = 0.0, manaW = 0.0, tau = 0.5, charge = 0.0; };
struct Fan { glm::dvec3 pos{ 0.0 }; double area = 1.0, tau = 1.5, powerW = 0.0, manaPerW = 1.0, spool = 0.0, thrust = 0.0; int pivot = -1; double side = 0.0; };
struct Surface {
    glm::dvec3 pos{ 0.0 }, normal{ 0.0, 1.0, 0.0 }, chord{ 1.0, 0.0, 0.0 };   ///< normal y dirección de la cuerda (hacia delante), marco del cuerpo
    double area = 1.0, aspect = 6.0, clAlpha = 5.5, cd0 = 0.02, stall = 0.27, e = 0.8;
    int control = 0;          ///< 0 nada · 1 cabeceo · 2 alabeo · 3 guiñada
    double maxDefl = 0.35, sign = 1.0;
    double alpha = 0.0, lift = 0.0, drag = 0.0; bool stalled = false;
};

struct AirOutput {
    glm::dvec3 force{ 0.0 }, torque{ 0.0 };   ///< mundo, sobre el centro de masas
    double liftCrystals = 0.0, thrust = 0.0, liftWings = 0.0, drag = 0.0;
    double manaW = 0.0;                        ///< maná que se gasta ahora
    double airspeed = 0.0, density = 1.225, altitude = 0.0, climb = 0.0;   ///< (climb: m/s hacia arriba)
};

class AirDrive {
public:
    AirOutput step(double dt, const AirCommand& cmd, const RigidBody& body, const glm::dvec3& comWorld, const IWorldProvider& world,
                   const std::vector<double>& pivotAnglesRad, const VehicleDef& def);
    std::vector<Crystal> crystals;
    std::vector<Fan> fans;
    std::vector<Surface> surfaces;
    double manaJ = 0.0, manaCapJ = 0.0;      ///< el depósito
    double orbGain = 0.0;                    ///< 0 = sin orbe
    bool   orbCut = false;                   ///< (la red de la máquina lo corta)
    bool   empty() const { return crystals.empty() && fans.empty() && surfaces.empty(); }
    const AirOutput& last() const { return m_last; }
private:
    AirOutput m_last;
};

/** @brief De las piezas de un vehículo a lo que lo hace volar. `issues` dice qué falta. */
AirDrive buildAirDrive(const VehicleDef& v, std::vector<std::string>* issues = nullptr);

/** @brief El empuje estático de un ventilador de área A movido con potencia P (teoría del momento). */
double fanStaticThrust(double powerW, double areaM2, double rho);

} // namespace Haruka::Physics::Machine
