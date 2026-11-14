#pragma once
/**
 * @file HullVolume.h
 * @brief De las PIEZAS de un cuerpo al VOLUMEN QUE DESPLAZA: `RigidBody::hull`.
 *
 * Un barco no flota por la madera, flota por el hueco que encierra. Y ese hueco solo desplaza agua
 * mientras el agua no entre: un bote abierto flota hasta que el agua pasa la borda; con un boquete en
 * el fondo, no flota. Esto lo saca de la geometría y nada más, sin que nadie diga "esto es estanco":
 *
 *  1. Voxeliza las cajas de las piezas (conservador: una tabla de 5 cm cierra una celda de 25 cm).
 *  2. PRIORITY-FLOOD desde fuera (el algoritmo de llenado de depresiones de un MDT): para cada celda
 *     vacía, la cota MÍNIMA que tiene que alcanzar el agua de fuera para llegar a ella por celdas
 *     vacías conectadas por caras. Fuera del casco es su propia cota; dentro de un bote abierto, la
 *     borda; en un compartimento cerrado, infinito.
 *  3. Casco = celdas sólidas (estancas) + celdas vacías cuya cota de entrada queda POR ENCIMA de ellas.
 *  4. Las junta en columnas verticales (eje Y local) de igual cota de entrada: un casco de 150 m no
 *     puede ser un millón de cubos.
 *  5. (opcional) La PIEL: las caras de las piezas que dan al agua de fuera (la celda de delante de la
 *     cara es exterior), troceadas en paneles de ≤ 2 celdas, con su normal real. Ahí empuja el agua.
 *
 * El eje "arriba" es el +Y LOCAL del cuerpo (el del montaje). Es el VEHICULOS §8 ("flood fill del
 * volumen sellado"), en el motor porque lo usa la física y no tiene nada de juego.
 */
#include <vector>

#include "Haruka/Physics/PhysicsEngine.h"

namespace Haruka::Physics {

struct HullStats {
    int    nx = 0, ny = 0, nz = 0;      ///< rejilla
    double cell = 0.0;
    double solidVolume = 0.0;           ///< m³ de material de verdad (el de las piezas, no el de sus celdas)
    double enclosedVolume = 0.0;        ///< m³ de hueco que desplaza mientras no entre el agua
    double sealedVolume = 0.0;          ///< de ese, el que no se inunda nunca (cerrado)
    int    segments = 0;
    /// LA VÍA DE AGUA más baja: si hay hueco que se inunda (no estanco), el punto LOCAL por donde entra
    /// el agua que lo llena antes (el paso más alto de su camino desde fuera) y la cota a la que entra.
    /// Es dónde está la rendija o el boquete.
    bool       hasLeak = false;
    glm::dvec3 leakAt{ 0.0 };
    double     leakY = 0.0;
};

/**
 * @param boxes  las cajas del cuerpo en su marco LOCAL (las mismas que `RigidBody::compound`)
 * @param cell   lado de la celda (m). Manda la tabla más fina que tiene que cerrar el casco.
 */
std::vector<RigidBody::HullSegment> buildHullSegments(const std::vector<RigidBody::CompoundBox>& boxes,
                                                      double cell, HullStats* stats = nullptr,
                                                      std::vector<RigidBody::HullPanel>* panels = nullptr);

/** @brief Lo de arriba para un cuerpo: `hull` y `hullPanels` desde su `compound`. */
void buildHull(RigidBody& body, double cell, HullStats* stats = nullptr);

} // namespace Haruka::Physics
