/**
 * @file SeaState.h
 * @brief Lo que queda del mar escrito (14-11): el interruptor, el reloj del mar, la MAREA y la cota de la lámina.
 *
 * Las olas escritas (Gerstner, su trepada, su rizo y su espuma: `OceanWave.h` y `ocean_wave.glsl`) se borraron el
 * 2026-11-14 (Andoni: "una sola agua, las olas emergen"). Las olas son de la física: el líquido bajo la cámara
 * (`World/Water/LiquidSea`) y el mar abierto (`World/Water/OpenSea`). Sin ellos el agua queda QUIETA a su cota.
 */
#pragma once

#include <glm/glm.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace Haruka::World::Water {

/**
 * @brief ¿Está el agua APAGADA por `HARUKA_NOWATER=1`? Interruptor de biseccion.
 *
 * ⚠️ ESTA VARIABLE SE CITABA EN LAS NOTAS Y NO EXISTIA EN EL CODIGO. Se la recomende a Andoni para
 * bisecar "¿lo blanco es el agua?", corrio con ella, y no apago nada — o sea que su respuesta ("sigue
 * habiendo agua") no significaba NADA. Una sonda que no existe es peor que ninguna: devuelve algo con
 * pinta de medida.
 *
 * ⚠️ Y POR ESO SE ANUNCIA EN EL LOG la primera vez que se pregunta. Un interruptor mudo tiene el mismo
 * problema por otra puerta: si no apaga, no hay forma de distinguir "no hace efecto" de "no llego a
 * ejecutarse". Es la misma leccion que `HARUKA_REQUIRE_DEVICE`, que existe porque una cifra de GPU no
 * vale sin el nombre del dispositivo impreso al lado.
 */
inline bool oceanWaterDisabled() {
    static const bool s_off = [] {
        const char* e = std::getenv("HARUKA_NOWATER");
        const bool off = (e && e[0] == '1');
        std::fprintf(stderr, "[Ocean] HARUKA_NOWATER=%s -> agua %s\n",
                     e ? e : "(sin poner)", off ? "APAGADA" : "encendida");
        return off;
    }();
    return s_off;
}

inline float oceanClockSeconds() {
    static const auto s_start = std::chrono::steady_clock::now();
    return std::chrono::duration<float>(std::chrono::steady_clock::now() - s_start).count();
}

/// EL ESTADO DEL MAR del frame: la cota de la lámina en reposo (m sobre el nivel base), con la MAREA dentro.
/// Lo calcula `PlanetarySystem::updateOceanState`; lo leen el pase de agua (UBO) y las columnas (su depósito).
struct OceanState {
    float seaLevelM = 0.0f;
};
inline OceanState oceanDefaultState() { return OceanState{}; }

/**
 * @brief MAREA: cota de la lámina (m) en una dirección, por el término de marea de Legendre P₂.
 *
 * `h = Σ GM·(3cos²θ − 1) / (2·D³) · escala`, que es el potencial de marea de un cuerpo puntual: dos
 * abultamientos opuestos (bajo la luna y en las antípodas), que es la razón de que haya DOS pleamares
 * al día y no una. `floorD` evita la singularidad si un cuerpo pasa por el centro.
 *
 * Gemelo del cálculo que ya vivía en `ApplicationRender.cpp` para el fluido — se trae aquí para que
 * la marea que ve la física, la que dibuja el mar y la que pinza los ríos sean UNA.
 */
inline double oceanTideAt(const glm::dvec3& dir, double planetRadius,
                          const glm::dvec3* bodyPos, const double* bodyGM, int bodyCount) {
    if (!bodyPos || !bodyGM || bodyCount <= 0 || planetRadius <= 0.0) return 0.0;
    // ⚠️ EXAGERACION x3, NO x15. El x15 venia del fluido y no hacia daño porque al mar no le llegaban
    // cuerpos (marea 0,00 m en el log). Con el Sol y la Luna REALES (`SkyEphemeris.h`) daba 12 m de
    // rango en marea viva: las playas enteras se inundaban dos veces al dia. x3 da ~2,4 m en viva y
    // ~0,8 m en muerta (`sky_tide`), una costa normal: se ve subir y bajar sin tragarse la playa.
    const double scale  = (planetRadius * planetRadius / 9.8) * 3.0;
    const double floorD = planetRadius * 0.5;
    double h = 0.0;
    for (int i = 0; i < bodyCount; ++i) {
        const glm::dvec3 surf = dir * planetRadius;
        const glm::dvec3 to   = bodyPos[i] - surf;
        const double D = std::max(glm::length(to), floorD);
        const double L = std::max(glm::length(bodyPos[i]), 1.0);
        const double c = glm::dot(dir, bodyPos[i]) / L;
        h += bodyGM[i] * (3.0 * c * c - 1.0) / (2.0 * D * D * D);
    }
    return h * scale;
}

/**
 * @brief LA FUERZA DE MAREA en un punto (20-11, punto 12 del agua fina en todas partes: las mareas salen del propio líquido).
 *
 * La aceleración HORIZONTAL que, en equilibrio, inclina el agua hasta la cota de `oceanTideAt` — el MISMO potencial: a = g·∇h sobre
 * la esfera (el agua sube hacia donde empuja). Así la marea que hace el líquido (`ApicFluid::setBodyAccel`) y la que dibuja y nada el
 * resto del juego son UNA. Marco del mundo (m/s²); `dir` unitario desde el centro del planeta.
 */
inline glm::dvec3 tideAccelAt(const glm::dvec3& dir, double planetRadius, const glm::dvec3* bodyPos, const double* bodyGM, int bodyCount,
                              double gravity) {
    if (planetRadius <= 0.0 || bodyCount <= 0) return glm::dvec3(0.0);
    const glm::dvec3 ref = std::abs(dir.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 t1 = glm::normalize(glm::cross(ref, dir)), t2 = glm::cross(dir, t1);
    const double d = 1e-4;   // rad (≈ 600 m en la Tierra): la marea varía en miles de km
    auto h = [&](const glm::dvec3& q) { return oceanTideAt(glm::normalize(q), planetRadius, bodyPos, bodyGM, bodyCount); };
    const double g1 = (h(dir + t1 * d) - h(dir - t1 * d)) / (2.0 * d * planetRadius);
    const double g2 = (h(dir + t2 * d) - h(dir - t2 * d)) / (2.0 * d * planetRadius);
    return gravity * (g1 * t1 + g2 * t2);
}

} // namespace Haruka::World::Water
