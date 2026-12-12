#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>

namespace Haruka::World {

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  EL MOVIMIENTO DE LAS NUBES ENTRE FRAMES — lo que hace que vayan (o no) a tirones.
//
//  Dos piezas que vivian sueltas en `ApplicationRender.cpp` y que por eso nadie podia medir:
//    · la DERIVA del campo con el viento: era `viento(ahora) × simT` (un cambio de 0,1 m/s con un
//      reloj de horas movia el cielo cientos de km en un frame); es una INTEGRAL, y aqui se integra;
//    · el FUNDIDO entre dos horneados del cielo (cada ~2 s de mundo): se cambiaba de golpe, y entre
//      dos horneados un texel salta 1,4 km de techo y 0,05 de cobertura (medido).
//  `test_cloud_motion` mide las dos: frame a frame, cuanto salta lo que llega al shader.
// ═══════════════════════════════════════════════════════════════════════════════════════════════

/// La deriva del campo de nubes, integrada en doble. Unidades del campo (1 = ~1,4 km). `V` es el vector: el pase de
/// nubes la lleva en 3D (`CloudDrift3`, ver CloudPass.cpp: una deriva por ESTE/NORTE de cada punto estiraba la nube).
template <class V>
struct CloudDriftOf {
    V          offset{0.0};
    double     lastSimT = 0.0;
    bool       init     = false;
    /// Tope al dt de un frame: un salto del reloj (carga, pausa, reloj del cluster) NO es viento.
    static constexpr double kMaxStepS = 5.0;

    /// `windEN`: viento a nivel de nube en unidades del campo por segundo (este, norte).
    /// Devuelve cuanto se movio el campo en este frame (para medirlo).
    V advance(const V& windEN, double simT) {
        if (!init) {   // arranca en viento × simT para que el cielo no empiece en el origen del campo
            offset = windEN * simT; lastSimT = simT; init = true; return V(0.0);
        }
        const double dts = std::clamp(simT - lastSimT, 0.0, kMaxStepS);
        const V d = windEN * dts;
        offset += d; lastSimT = simT;
        return d;
    }
};
using CloudDrift  = CloudDriftOf<glm::dvec2>;
using CloudDrift3 = CloudDriftOf<glm::dvec3>;

/// EL GIRO DE LA RETÍCULA DE RACIMOS (`World/ShellClumps.h`) CON EL VIENTO. Los cúmulos de malla no
/// son un campo de ruido que se desplaza: son sitios de una retícula de la esfera. Que el viento los
/// lleve es GIRAR la retícula entera alrededor del centro del planeta: en el sitio de la cámara el
/// giro es exactamente el viento de ahí (un círculo máximo en su dirección), y ninguna nube se
/// recoloca. Integrado en doble frame a frame, con el mismo tope de paso que `CloudDrift`.
struct CloudSpin {
    glm::dquat rot{1.0, 0.0, 0.0, 0.0};   ///< marco de la retícula → planeta
    double     lastSimT = 0.0;
    bool       init     = false;

    /// `windW`: viento a nivel de nube (m/s, mundo) · `upCam`: vertical de la cámara · `shellR`:
    /// radio de la cáscara (m). Devuelve cuántos metros se movió la retícula en el sitio de la cámara.
    double advance(const glm::dvec3& windW, const glm::dvec3& upCam, double shellR, double simT) {
        if (!init) { lastSimT = simT; init = true; return 0.0; }
        const double dts = std::clamp(simT - lastSimT, 0.0, CloudDrift::kMaxStepS);
        lastSimT = simT;
        const glm::dvec3 wh = windW - upCam * glm::dot(windW, upCam);   // solo lo horizontal
        const double speed = glm::length(wh);
        if (dts <= 0.0 || speed < 1e-9 || shellR <= 0.0) return 0.0;
        const glm::dvec3 axis = glm::normalize(glm::cross(upCam, wh));  // gira `up` hacia el viento
        rot = glm::normalize(glm::angleAxis(speed * dts / shellR, axis) * rot);
        return speed * dts;
    }
};

/// El fundido entre el horneado anterior y el nuevo. El peso del nuevo sube de 0 a 1 en una
/// fraccion del intervalo entre horneados, para que ESTE en 1 cuando llegue el siguiente: si
/// llegara antes de terminar, el cambio de "anterior" daria un salto (de mix(A,B,f) a B).
struct BakeBlend {
    double bakeWorldT = -1.0;   ///< tiempo de mundo en que se RECOGIO el ultimo horneado
    double intervalW  = 2.0;    ///< cuanto tardo en llegar respecto al anterior
    bool   havePrev   = false;  ///< hay un "anterior" con el que fundir
    /// El fundido dura este tanto del intervalo: el horneado llega con retraso variable (va en un
    /// hilo, 50-220 ms) y con 1,0 a veces no habia terminado cuando llegaba el siguiente.
    static constexpr double kBlendFraction = 0.75;

    void onBake(double worldNow) {
        if (bakeWorldT >= 0.0) { intervalW = std::max(worldNow - bakeWorldT, 0.5); havePrev = true; }
        bakeWorldT = worldNow;
    }
    /// Peso del horneado NUEVO en este instante.
    double factor(double worldNow) const {
        if (!havePrev || bakeWorldT < 0.0) return 1.0;
        return std::clamp((worldNow - bakeWorldT) / (intervalW * kBlendFraction), 0.0, 1.0);
    }
};

} // namespace Haruka::World
