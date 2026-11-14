#pragma once
/**
 * @file Vessel.h
 * @brief Un BARCO es su LISTA DE PIEZAS: de un JSON al cuerpo que flota y a la línea de eje que lo mueve.
 *
 * No hay "barco" como tipo: hay piezas con posición, tamaño, masa y medidas. De ellas sale todo:
 *  · el CUERPO: una caja por pieza con su masa (centro de masas e inercia de dónde está cada cosa),
 *    y el VOLUMEN que desplaza (`buildHullSegments` sobre esas mismas cajas);
 *  · el MOTOR: `assembleEngine` sobre las piezas de sistema "engine" (bujías, pistones, culatas…);
 *  · la LÍNEA DE EJE: la pieza `propeller` (diámetro, palas, paso, EAR) y su posición, la `gearbox`
 *    (relación, rendimiento), las piezas `rudder` (su caja da envergadura y cuerda).
 * Quitar una bujía de la lista quita un cilindro; quitar una plancha del fondo hunde el barco.
 * Cada pieza DESPLAZA masa/densidad de su `material` (tabla en Vessel.cpp), no su caja: un bloque de
 * hierro no flota. Una pieza estanca (un depósito) lo dice con `dims.displacement` (m³).
 *
 * Formato (`assets/data/vessels/<nombre>.json`):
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

struct VesselPart {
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
    int         engine = 0;                 ///< a qué MOTOR pertenece (sistema "engine")
    int         shaft  = 0;                 ///< a qué LÍNEA DE EJE (motores y piezas de "drive")
};

struct VesselDef {
    std::string name;
    double hullCell = 0.1;
    EngineSpec engineBase;                  ///< ciclo, encendido, combustible, orden de encendido
    std::vector<VesselPart> parts;
    double totalMass() const;
};

bool loadVesselJson(const std::string& path, VesselDef& out, std::string* error = nullptr);

/** @brief El cuerpo: caja por pieza con su masa, envolvente y volumen que desplaza. No lo añade a la física. */
void buildVesselBody(const VesselDef& v, RigidBody& body, HullStats* stats = nullptr);

/** @brief Piezas de la línea de eje `shaftIndex` → `ShaftLine` + timones. `issues` dice qué falta. */
void buildVesselDrive(const VesselDef& v, ShaftLine& shaft, std::vector<RudderMount>& rudders,
                      std::vector<std::string>* issues = nullptr, int shaftIndex = 0);

/** @brief Las piezas del motor `engineIndex` (sistema "engine") como lista para `assembleEngine`. */
std::vector<EnginePart> vesselEngineParts(const VesselDef& v, int engineIndex = 0);

/** @brief Ejes del barco (índices de las hélices), en orden. */
std::vector<int> vesselShafts(const VesselDef& v);
/** @brief Motores que mueven el eje `shaftIndex` (índices). */
std::vector<int> vesselEnginesOn(const VesselDef& v, int shaftIndex);

/** @brief TODA la propulsión: una `MarineDrive` por eje, con sus motores engranados y sus timones. */
std::vector<MarineDrive> buildVesselDrives(const VesselDef& v, std::vector<std::string>* issues = nullptr);

} // namespace Haruka::Physics::Machine
