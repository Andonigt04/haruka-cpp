#pragma once
/**
 * @file VehicleDef.h
 * @brief Un BARCO es su LISTA DE PIEZAS: de un JSON al cuerpo que flota y a la línea de eje que lo mueve.
 *
 * No hay "barco" como tipo: hay piezas con posición, tamaño, masa y medidas. De ellas sale todo:
 *  · el CUERPO: una caja por pieza con su masa (centro de masas e inercia de dónde está cada cosa),
 *    y el VOLUMEN que desplaza (`buildHullSegments` sobre esas mismas cajas);
 *  · el MOTOR: `assembleEngine` sobre las piezas de sistema "engine" (bujías, pistones, culatas…);
 *  · la LÍNEA DE EJE: la pieza `propeller` (diámetro, palas, paso, EAR) y su posición, la `gearbox`
 *    (relación, rendimiento), las piezas `rudder` (su caja da envergadura y cuerda).
 * Quitar una bujía de la lista quita un cilindro; quitar una plancha del fondo hunde el barco.
 * Cada pieza DESPLAZA masa/densidad de su `material` (tabla en VehicleDef.cpp), no su caja: un bloque de
 * hierro no flota. Una pieza estanca (un depósito) lo dice con `dims.displacement` (m³).
 *
 * Formato (`assets/data/vehicles/<nombre>.json`):
 * {
 *   "name": "lancha", "hullCell": 0.1,
 *   "engine": { "cycle": "four_stroke"|"two_stroke", "ignition": "spark"|"compression",
 *               "fuel": "gasoline"|"diesel", "firingOrder": [1,8,4,3,6,5,7,2], "burnDeg": 55 },
 *   "parts": [ { "id": "piston_1", "kind": "piston", "system": "engine", "cyl": 0, "mass": 0.55,
 *                "engine": 0, "shaft": 0,          (opcionales: a qué motor y a qué eje; 0 por defecto)
 *                "material": "aluminium", "pos": [x,y,z], "size": [sx,sy,sz], "rot": [w,x,y,z],
 *                "dims": { "bore": 0.1016 } }, ... ]
 * }
 * Marco del barco: +x proa, +y arriba, +z babor; origen en la quilla bajo la cuaderna maestra.
 */
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Haruka/Game/Ports/Port.h"
#include "Haruka/Physics/HullVolume.h"
#include "Haruka/Physics/Machine/MarineDrive.h"
#include "Haruka/Physics/Machine/PistonEngine.h"
#include "Haruka/Physics/PhysicsEngine.h"

namespace Haruka::Physics::Machine {

struct VehiclePart {
    EnginePart  part;                       ///< id, kind, cilindro, masa, estado, material, medidas
    std::string system;                     ///< "hull", "engine", "drive", "fit" (equipo)…
    glm::dvec3  pos{ 0.0 };                 ///< centro, marco del barco
    glm::dvec3  size{ 0.1 };                ///< caja (m)
    glm::dquat  rot{ 1.0, 0.0, 0.0, 0.0 };
    std::string shape;                      ///< forma con la que se DIBUJA ("column", "wheel", "panel"…; vacío = caja). El motor no la interpreta: la física es la caja
    /// Solo dibujo: las 4 esquinas EXACTAS de una chapa (`shape` "panel", marco del barco: c00 c01 en
    /// una cuaderna, c10 c11 en la siguiente). La caja se solapa con sus vecinas para cerrar el casco;
    /// dibujada así salía en dientes de sierra. Vacío = no es chapa.
    std::vector<glm::dvec3> corners;
    glm::dvec3  color{ -1.0 };              ///< pintura (0..1); x < 0 = el color de su material
    /// PUERTOS de la pieza (mismo formato que los de un asset, `Game/Ports`), en su marco: un puesto de
    /// mando es un puerto `interact` de `kind` "station". El motor no los interpreta.
    std::vector<Game::Ports::Port> ports;
    int         pivot = -1;                 ///< (28-11) de qué PIVOTE cuelga (`VehicleDef::pivots`; −1 = fija al casco)
    int         wheelOf = -1;               ///< (28-11) va con la RUEDA n (la llanta, el tambor): sube, gira y dirige con ella (`RoadDrive`)
    /// (29-11) va con la MANGUETA de la rueda n: sube, baja y dirige con ella pero NO gira (el semieje, el diferencial, la mangueta).
    /// Es MASA NO SUSPENDIDA: pesa sobre el neumático, no sobre el muelle.
    int         hubOf = -1;
    int         engine = 0;                 ///< a qué MOTOR pertenece (sistema "engine")
    int         shaft  = 0;                 ///< a qué LÍNEA DE EJE (motores y piezas de "drive")
};

/**
 * @brief (28-11) UNA ARTICULACIÓN del barco: lo que gira respecto al casco (una torre, la elevación de un cañón, un orbe vidente).
 *        Gira alrededor de `axis` por `origin` (marco del barco EN REPOSO; con padre, el eje y el origen van con él: la elevación de
 *        un cañón sobre el giro de su torre). `aim`: va hacia el ángulo pedido a `rateDegS` como mucho (el engranaje de giro de
 *        verdad), entre `minDeg` y `maxDeg`; `spin`: gira sin parar a `rpm`. `group` = qué mando lo apunta ("main", "secondary"…).
 *        Formato: "pivots": [ { "id": "giro_A", "origin": [x,y,z], "axis": [0,1,0], "minDeg": -150, "maxDeg": 150, "rateDegS": 4,
 *        "group": "main" }, { "id": "elev_A0", "parent": "giro_A", "axis": [0,0,1], ... }, { "id": "orbe", "mode": "spin", "rpm": 6 } ]
 *        y en cada pieza que cuelga, "pivot": "elev_A0". La física es la del casco: la pieza sigue siendo masa del barco.
 */
struct VehiclePivot {
    std::string id, parentId, group;
    int         parent = -1;
    glm::dvec3  origin{ 0.0 };
    glm::dvec3  axis{ 0.0, 1.0, 0.0 };
    double      minDeg = -180.0, maxDeg = 180.0, rateDegS = 10.0, restDeg = 0.0;
    bool        spin = false;
    double      rpm = 0.0;
    /// (28-11) Lo mueve la máquina, no un mando: `shaft` ≥ 0 = gira con las vueltas de esa LÍNEA DE EJE (una hélice; `spinSign` el
    /// sentido); `rudder` = su ángulo es el del timón mandado (la pala del timón).
    int         shaft = -1;
    double      spinSign = 1.0;
    bool        rudder = false;
    /// (29-11) FÍSICA: sus piezas no son del chasis sino un CUERPO PROPIO unido por un raíl con motor (Jolt) — choca, pesa y aguanta
    /// (la pata que sostiene el remolque, la rampa que se apoya). Sin esto, solo se dibuja girada. `slide`: un DESLIZADOR a lo largo de
    /// `axis` entre `minM` y `maxM` (m, 0 = la postura de montaje) a `rateMs`; si no, BISAGRA entre minDeg y maxDeg a rateDegS.
    /// `force`: el tope del motor (N, o N·m en la bisagra). `restPos`: a dónde va al montarse (m o grados).
    bool        physical = false;
    bool        slide = false;
    double      minM = 0.0, maxM = 0.0, rateMs = 0.1;
    double      force = 5.0e4;
    double      restPos = 0.0;
};
/** @brief La pose del pivote `idx` con sus padres para los ángulos dados (rad, uno por pivote): un punto del barco en reposo x va a
 *  `rot·x + off`. */
struct VehicleDef;
void pivotPose(const VehicleDef& v, const std::vector<double>& anglesRad, int idx, glm::dquat& rot, glm::dvec3& off);

/// (29-11) LA RED DECLARADA (docs/VEHICULOS.md §16: «la red ES la máquina»): un NODO es una parte con su clase y sus piezas; un ENLACE,
/// lo que pasa de una a otra (eje, combustible, aire, mando, carga). La física se arma DESDE aquí: una rueda tira si le llega un eje del
/// diferencial, dirige si el puesto le manda dirección, frena si tiene un freno unido. Sin `net`, la red se deduce de las piezas.
struct NetNodeDecl { std::string id, kind, label; std::vector<std::string> parts; };
struct NetLinkDecl { std::string from, to, type, label; };

struct VehicleDef {
    std::string name;
    std::vector<NetNodeDecl> netNodes;
    std::vector<NetLinkDecl> netLinks;
    bool hasNet() const { return !netNodes.empty(); }
    const NetNodeDecl* netNode(const std::string& id) const { for (const auto& n : netNodes) if (n.id == id) return &n; return nullptr; }
    /// ¿Hay un enlace de `from` a `to` (y, si se da, de ese tipo o con esa etiqueta)?
    bool netLink(const std::string& from, const std::string& to, const std::string& typeOrLabel = std::string()) const {
        for (const auto& l : netLinks) if (l.from == from && l.to == to && (typeOrLabel.empty() || l.type == typeOrLabel || l.label == typeOrLabel)) return true;
        return false;
    }
    /// El nodo que contiene la pieza `partId` (o null).
    const NetNodeDecl* netNodeOfPart(const std::string& partId) const {
        for (const auto& n : netNodes) for (const auto& p : n.parts) if (p == partId) return &n;
        return nullptr;
    }
    double hullCell = 0.1;
    EngineSpec engineBase;                  ///< ciclo, encendido, combustible, orden de encendido
    std::vector<VehiclePart> parts;
    std::vector<VehiclePivot> pivots;        ///< (28-11) lo que gira respecto al casco
    double totalMass() const;
};

bool loadVehicleJson(const std::string& path, VehicleDef& out, std::string* error = nullptr);

/// (29-11) ¿Va en el cuerpo de una RUEDA y no en el chasis? (la rueda, lo que gira con ella — `wheelOf` —, y su muelle)
bool isWheelBodyPart(const VehiclePart& p);
/// (29-11) ¿Va en un CUERPO PROPIO y no en el chasis? (lo de una rueda, o lo de una articulación física)
bool isOwnBodyPart(const VehicleDef& v, const VehiclePart& p);

/** @brief El cuerpo: caja por pieza con su masa, envolvente y volumen que desplaza. No lo añade a la física. */
void buildVehicleBody(const VehicleDef& v, RigidBody& body, HullStats* stats = nullptr);

/** @brief Piezas de la línea de eje `shaftIndex` → `ShaftLine` + timones. `issues` dice qué falta. */
void buildMarineDrive(const VehicleDef& v, ShaftLine& shaft, std::vector<RudderMount>& rudders,
                      std::vector<std::string>* issues = nullptr, int shaftIndex = 0);

/** @brief Las piezas del motor `engineIndex` (sistema "engine") como lista para `assembleEngine`. */
std::vector<EnginePart> vehicleEngineParts(const VehicleDef& v, int engineIndex = 0);

/** @brief Ejes del barco (índices de las hélices), en orden. */
std::vector<int> vehicleShafts(const VehicleDef& v);
/** @brief Motores que mueven el eje `shaftIndex` (índices). */
std::vector<int> vehicleEnginesOn(const VehicleDef& v, int shaftIndex);

/** @brief TODA la propulsión: una `MarineDrive` por eje, con sus motores engranados y sus timones. */
std::vector<MarineDrive> buildMarineDrives(const VehicleDef& v, std::vector<std::string>* issues = nullptr);

} // namespace Haruka::Physics::Machine
