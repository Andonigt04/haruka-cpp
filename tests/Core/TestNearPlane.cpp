/**
 * @file TestNearPlane.cpp
 * @brief EL PLANO CERCANO NO SE INFLA CON LA ALTITUD: lo que pierde (el objeto en la mano, a 0,45 m) y lo que
 *        supuestamente ganaba (separar el agua del lecho desde órbita).
 *
 * Andoni (12-12): "el objeto que tiene en la mano el jugador desaparece de esta si pasas de cierta altura". Por
 * encima de 30 km la app subía el near (`(alt − 30 km)·0,02`, tope 200 m): a 30 022 m ya pasaba de los 0,45 m del
 * objeto. Era el MISMO fallo del 12-08 (entonces a 2 km) con el umbral movido, justificado por el z-fight
 * agua↔lecho desde órbita.
 *
 * Con la proyección del motor (Z INVERTIDA, INFINITA, profundidad D32F) lo que se guarda es n/z: un float tiene
 * error RELATIVO fijo, así que la resolución en metros es z·2⁻²⁴ SEA CUAL SEA n. Aquí se mide con la matriz de
 * verdad de `Camera` y la aritmética float del shader: cuántos valores de profundidad distintos separan el agua
 * del lecho 1 m más abajo, vistos desde 400 km, con near 0,1 y con near 200.
 */
#include "Common/TestCommon.h"
#include "Haruka/Core/Camera.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>

namespace {
// La profundidad que escribe el rasterizador para un punto a `z` m delante de la cámara (eje −Z), en float.
float depthAt(const glm::mat4& P, float z) {
    const glm::vec4 c = P * glm::vec4(0.0f, 0.0f, -z, 1.0f);
    return c.z / c.w;
}
// Distancia en ULPs entre dos floats positivos (cuántos valores de profundidad representables hay entre ellos).
int64_t ulps(float a, float b) {
    int32_t ia, ib; std::memcpy(&ia, &a, 4); std::memcpy(&ib, &b, 4);
    return std::llabs((int64_t)ia - (int64_t)ib);
}
}

void test_near_plane_altitude() {
    beginTest("near_plane_altitude");
    Haruka::Core::Camera cam(Haruka::Tools::WorldPos(glm::dvec3(0.0)));
    const float aspect = 16.0f / 9.0f;

    for (const float z : { 30000.0f, 400000.0f, 4000000.0f }) {
        cam.setNearPlane(0.1f);
        const glm::mat4 P01 = cam.getProjectionMatrix(aspect);
        cam.setNearPlane(200.0f);
        const glm::mat4 P200 = cam.getProjectionMatrix(aspect);
        const int64_t u01  = ulps(depthAt(P01,  z), depthAt(P01,  z + 1.0f));
        const int64_t u200 = ulps(depthAt(P200, z), depthAt(P200, z + 1.0f));
        std::printf("    agua y lecho 1 m mas abajo a %.0f km: %lld valores de profundidad entre ellos con near 0,1 · %lld con near 200\n",
                    z / 1000.0f, (long long)u01, (long long)u200);
        CHECK(u01 >= 1, "con near 0,1 el agua y el lecho 1 m debajo tienen profundidades DISTINTAS (no hay z-fight)");
        CHECK(u200 <= u01 * 2, "inflar el near a 200 m no compra resolucion de profundidad (Z invertida en float: n/z)");
    }
    // Lo que el near inflado SI hacía: recortar lo cercano. El objeto en la mano está a ~0,45 m.
    cam.setNearPlane(0.1f);
    const float dHand = depthAt(cam.getProjectionMatrix(aspect), 0.45f);
    CHECK(dHand > 0.0f && dHand <= 1.0f, "con near 0,1 el objeto en la mano (0,45 m) cae dentro del rango de profundidad");
    cam.setNearPlane(0.44f);
    CHECK(depthAt(cam.getProjectionMatrix(aspect), 0.45f) <= 1.0f, "con near 0,44 aun se ve");
    cam.setNearPlane(0.46f);
    CHECK(depthAt(cam.getProjectionMatrix(aspect), 0.45f) > 1.0f, "CONTRAPRUEBA: con near 0,46 (30 023 m con la regla vieja) el objeto queda recortado");
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).
HARUKA_REGISTER_TESTS(
    { "near_plane_altitude", test_near_plane_altitude });
