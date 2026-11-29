#pragma once
/**
 * @file Core/Propagation.h
 * @brief Navegación/propagación por HUECOS: encuentra el camino de A a B rodeando obstáculos
 *        (paredes, puertas = OBBs colocados) y mide cuánta "señal" llega. Compartido por el AUDIO
 *        (sonido que entra por la puerta), por los CONJUROS serpenteantes (proyectil que rodea la
 *        pared) y por la IA (¿oye al jugador?).
 *
 * Dos caminos físicos, y gana el que más deja pasar:
 *   · RODEANDO (difracción): por los huecos — una puerta abierta, la esquina de un muro, por encima
 *     de una colina. Penaliza el rodeo (cuanto más largo el desvío, menos llega) y el terreno.
 *   · ATRAVESANDO (transmisión): en línea recta, a través de cada obstáculo, con la pérdida de la LEY
 *     DE MASAS (TL ≈ 20·log10(m·f) − 47 dB, m = densidad superficial). Por eso una puerta de madera
 *     CERRADA deja oír lo de dentro y un muro de piedra casi no: no es un "encerrado = 0,1" fijo.
 *
 * Una puerta no es un caso especial: es un obstáculo como un muro, con su densidad. ABIERTA es el
 * mismo obstáculo girado sobre la bisagra (lo que diga la física), y entonces el hueco existe.
 *
 * El núcleo es PURO (`Scene`): lo que la escena contiene se pasa, no se lee de un singleton, para
 * que los tests puedan levantar habitaciones, puertas y colinas sin el motor. `path(a,b)` /
 * `through(a,b)` sin escena usan la del motor (física + terreno del planeta activo).
 */
#include <functional>
#include <vector>
#include <glm/glm.hpp>

namespace Haruka::Physics { struct StaticOBB; }

namespace Haruka::Core {

class Propagation {
public:
    struct Scene {
        const std::vector<Physics::StaticOBB>* obstacles = nullptr;
        /// Cota del suelo (m) sobre `planetRadius` en la vertical de un punto. Vacía = sin terreno.
        std::function<double(const glm::dvec3&)> groundHeight;
        glm::dvec3 planetCenter{0.0};
        double     planetRadius = 0.0;     ///< 0 = mundo PLANO: "arriba" es +Y y el suelo es y = groundHeight
    };

    /// La escena del motor: obstáculos colocados de la física + terreno del planeta activo.
    static Scene engineScene();

    // Camino navegable A→B: [A,...,B]. Recto si no hay obstáculo en medio; si lo hay, rodea por las
    // esquinas / el hueco. Vacío si no hay paso (totalmente encerrado).
    static std::vector<glm::dvec3> path(const Scene& s, const glm::dvec3& a, const glm::dvec3& b);
    static std::vector<glm::dvec3> path(const glm::dvec3& a, const glm::dvec3& b);

    // 0 (nada) .. 1 (libre): lo que llega por el MEJOR de los dos caminos (ver arriba).
    // Para playback de audio Y consultas de IA.
    static float through(const Scene& s, const glm::dvec3& a, const glm::dvec3& b);
    static float through(const glm::dvec3& a, const glm::dvec3& b);

    /// Pérdida de transmisión de un panel de densidad superficial `kgM2` a `hz` (ley de masas, dB).
    static double massLawLossDb(double kgM2, double hz = 500.0);
    /// Factor de AMPLITUD que deja pasar un obstáculo cruzado en recta (10^(−TL/20)).
    static double transmission(const Physics::StaticOBB& o);
};

} // namespace Haruka::Core
