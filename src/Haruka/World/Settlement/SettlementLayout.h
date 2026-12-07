/**
 * @file SettlementLayout.h
 * @brief Un ASENTAMIENTO exportado por el editor de planos (`settlement.json`, formato
 *        "haruka-settlement" 1) puesto sobre el planeta: dónde va cada pieza, cómo está girada, y qué
 *        suelo se le prepara (plataforma o cimiento). GL-free: lo testea la suite.
 *
 * ── EL FORMATO (lo escribe ../haruka, `plans/plan_game.cpp`) ──────────────────────────────────────
 *   geo        : dónde cae el 0,0 del plano (lat, lon "como se ve en el mapa", rumbo, escala, radio).
 *                ⚠️ La longitud del juego es −lonDeg (`atan2(z, x)` crece al OESTE del mapa).
 *   models     : por modelo, sus LOD (`models/<n>.lod<d>.glb`, glTF: +X este, +Y arriba, −Z norte), cuál es
 *                la malla de colisión, su caja y su HUELLA (envolvente convexa, ejes del plano).
 *   placements : cada uso de un modelo: posición (x este, y norte, z arriba; ejes del plano exportado),
 *                giro (grados, antihorario desde el este), escala, y `parent` = sobre qué colocación está
 *                (−1 = raíz). Las referencias anidadas ya vienen aplanadas.
 *
 * ── CÓMO SE PONE SOBRE LA ESFERA ──────────────────────────────────────────────────────────────────
 * Las RAÍCES (`parent` = −1) son el SITIO —el propio plano exportado: calles, murallas, distritos—.
 * Sus hijos directos son los EDIFICIOS que pisan el suelo: cada uno va a su punto de la esfera (paso
 * de círculo máximo desde el ancla, exacto) con SU vertical, no la del ancla (a 2 km, la vertical gira
 * 0,02°: 70 cm en lo alto de una torre de 2 km… y una ciudad no se inclina). Los nietos (columnas sobre
 * una casa) van RÍGIDOS con su padre: su marco, su cota.
 *
 * ── EL SUELO DE CADA EDIFICIO ─────────────────────────────────────────────────────────────────────
 * Se muestrea el terreno bajo la huella (vértices, puntos medios, centro e interior). Con
 *   · desnivel ≤ `flatMaxSpreadM`: PLATAFORMA (`Terrain::TerrainPad`) a la mediana, con un margen que
 *     crece con el desnivel (talud ≈ 1:1,5): el terreno se allana, en render y física a la vez;
 *   · más desnivel, o bajo el agua: CIMIENTO — el edificio se apoya en lo más alto (o a `minAboveSeaM`)
 *     sobre un zócalo de piedra hasta 1 m bajo lo más bajo; el terreno no se toca.
 *
 * ⚠️ El SITIO no se dibuja todavía: sus piezas (calles, murallas, muelles) miden kilómetros y tienen que
 * seguir el terreno, no ser un sólido rígido. Ver TODO.
 */
#pragma once

#include "Haruka/World/Terrain/TerrainPads.h"

#include <glm/glm.hpp>
#include <functional>
#include <string>
#include <vector>

namespace Haruka::World::Settlement {

struct ModelDef {
    std::string name;
    std::vector<std::string> lodFiles;   ///< rutas absolutas (o relativas al cwd), del más fino al más basto
    std::vector<int>         lodDetail;
    int collisionLod = -1;               ///< índice en `lodFiles`
    glm::dvec3 bmin{ 0.0 }, bmax{ 0.0 }; ///< caja en ejes del PLANO (x este, y norte, z arriba)
    std::vector<glm::dvec2> footprint;   ///< envolvente convexa (ejes del plano), antihoraria
};

/// Una ARTICULACIÓN de la pieza con su padre (hoy: la bisagra de una puerta). En ejes del MODELO de la pieza
/// (los del plano: x, y, z arriba), sin escalar.
struct JointDef {
    bool hinge = false;
    glm::dvec3 pivot{ 0.0 };
    glm::dvec3 axis{ 0.0, 0.0, 1.0 };
    glm::dvec2 limitsDeg{ 0.0, 90.0 };   ///< giro POSITIVO = antihorario mirando desde la punta del eje
};
struct PlacementDef {
    int model = -1;
    int parent = -1;
    glm::dvec3 pos{ 0.0 };   ///< ejes del plano exportado (m)
    double rotDeg = 0.0;
    double scale = 1.0;
    JointDef joint;          ///< `joint` en el fichero: la pieza se mueve (en física) respecto a su padre
};

struct Data {
    std::string name, dir;
    double latDeg = 0.0, lonDegSeen = 0.0, headingDeg = 0.0, scale = 1.0, radiusM = 0.0;
    std::vector<ModelDef> models;
    std::vector<PlacementDef> placements;
};

/// Lee `<dir>/settlement.json`. Rutas de los LOD resueltas respecto a `dir`.
bool loadSettlement(const std::string& dir, Data& out, std::string& error);
/// Ídem desde el texto (para los tests).
bool parseSettlement(const std::string& jsonText, const std::string& dir, Data& out, std::string& error);

struct GroundRules {
    double flatMaxSpreadM  = 6.0;   ///< desnivel bajo la huella hasta el que se allana
    double minMarginM      = 4.0;   ///< margen mínimo de la plataforma
    double slopeRun        = 1.5;   ///< metros de margen por metro de desnivel (talud)
    double minAboveSeaM    = 1.0;   ///< ningún edificio por debajo de esta cota (el mar está a 0)
    double plinthBelowM    = 1.0;   ///< el zócalo baja hasta esto por debajo del punto más bajo
    /// TERRAZA: bajo la ciudad, donde el terreno queda por debajo de esta cota (llanos de costa a ras de
    /// mar), se rellena hasta ella —un terraplén, como el muro de terraza del plano—. 0 = sin terraza.
    double terraceM        = 6.0;
    double terraceCellM    = 100.0; ///< casilla de la terraza (cada una, una plataforma cuadrada)
};

/// Una pieza colocada. Posiciones RELATIVAS AL CENTRO DEL PLANETA (double).
struct Placed {
    int  model = -1, parent = -1;
    bool site = false;               ///< raíz (el plano exportado): no se dibuja (ver cabecera)
    bool onGround = false;           ///< hijo directo de un sitio
    glm::dvec3 origin{ 0.0 };        ///< el 0,0,0 del modelo
    glm::dmat3 rot{ 1.0 };           ///< ejes glTF del modelo (X este, Y arriba, Z sur, ya girados) → mundo
    glm::dvec3 east{ 1, 0, 0 }, north{ 0, 0, 1 }, up{ 0, 1, 0 };   ///< marco del suelo de la pieza
    double scale = 1.0;
    double radiusM = 0.0;            ///< esfera envolvente (desde `origin`), para recortar y para el LOD
    int    joint = -1;               ///< índice en `Layout::joints` (una pieza articulada: la dibuja su cuerpo)
    double groundM = 0.0;            ///< cota del 0 del modelo (m sobre el radio)
    bool   foundation = false;
};

struct Plinth {
    glm::dvec3 center{ 0.0 };        ///< relativo al centro del planeta
    glm::dmat3 rot{ 1.0 };           ///< ejes de la caja → mundo (columna 1 = arriba)
    glm::dvec3 half{ 0.0 };
};

/// Una articulación colocada: en MUNDO (relativo al centro del planeta), con la caja de la pieza que gira.
struct JointPlaced {
    size_t piece = 0;                ///< en `Layout::placed` (su padre es el marco)
    glm::dvec3 pivot{ 0.0 };         ///< punto del eje, relativo al centro del planeta
    glm::dvec3 axis{ 0.0, 1.0, 0.0 };///< unitario, en mundo
    glm::dvec2 limitsDeg{ 0.0, 90.0 };
    glm::dvec3 boxCenter{ 0.0 };     ///< el centro de su caja en ejes glTF del modelo, ya escalado (desde `origin`)
    glm::dvec3 boxHalf{ 0.0 };       ///< media caja, ejes glTF del modelo, escalada
};
struct Layout {
    std::vector<JointPlaced> joints;
    std::vector<Placed> placed;
    std::vector<Terrain::TerrainPad> pads;
    std::vector<Plinth> plinths;
    int flattened = 0, founded = 0;
    int terraceCells = 0;            ///< plataformas de la terraza (van PRIMERO en `pads`)
};

/// Pone el asentamiento sobre un planeta de radio `radiusM`. `groundH(dir)` = cota del terreno (m sobre el
/// radio) SIN las plataformas de este asentamiento (llamar antes de añadirlas). Primero la TERRAZA
/// (`GroundRules::terraceM`), luego cada edificio sobre el suelo ya rellenado.
Layout layoutSettlement(const Data& d, double radiusM, const std::function<double(const glm::dvec3&)>& groundH,
                        const GroundRules& rules = {});

/// Dirección del punto (lat, lon del JUEGO) — la convención de `atan2(z, x)`.
glm::dvec3 dirFromLatLon(double latDeg, double gameLonDeg);
/// Dirección del punto (x este, y norte) del PLANO exportado: la misma cuenta que coloca las piezas
/// (rumbo, escala y paso de círculo máximo desde el ancla).
glm::dvec3 planToDir(const Data& d, double x, double y);

} // namespace Haruka::World::Settlement
