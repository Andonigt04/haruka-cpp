// LA MAREA: la cota de la lámina por los cuerpos que la levantan (`World/Water/SeaState.h`, `oceanTideAt`).
// (Vivía en TestOceanBreak.cpp, con las olas escritas que se borraron el 14-11.)
#include "World/Water/OceanTestCommon.h"

// -------------------------------------------------- TEST 7: la marea tiene DOS abultamientos (P2)
void test_ocean_tide() {
    beginTest("ocean_tide");
    using Haruka::World::Water::oceanTideAt;

    const double R = 6371000.0;
    // Una luna en +X, a distancia lunar y con el GM de la Luna.
    const glm::dvec3 moon(3.844e8, 0, 0);
    const double gm = 4.9048695e12;

    const double under = Haruka::World::Water::oceanTideAt(glm::dvec3( 1, 0, 0), R, &moon, &gm, 1);  // bajo la luna
    const double anti  = Haruka::World::Water::oceanTideAt(glm::dvec3(-1, 0, 0), R, &moon, &gm, 1);  // antipodas
    const double side  = Haruka::World::Water::oceanTideAt(glm::dvec3( 0, 1, 0), R, &moon, &gm, 1);  // cuadratura
    std::printf("    marea de una luna: bajo ella %+.3f m · antipodas %+.3f m · a 90 grados %+.3f m\n",
                under, anti, side);

    // LAS DOS PLEAMARES. El término P₂ = (3cos²θ − 1)/2 vale +1 en θ=0 Y en θ=180: por eso hay dos
    // mareas altas al día y no una. Que las antípodas suban es la prueba de que esto es el potencial
    // de marea y no "atracción hacia la luna", que daría un solo abultamiento.
    CHECK(under > 0.0, "hay pleamar BAJO la luna");
    CHECK(anti  > 0.0, "y tambien en las ANTIPODAS (la segunda pleamar del dia)");
    CHECK(side  < 0.0, "y bajamar a 90 grados");
    // Los dos abultamientos son casi iguales: la pequeña asimetría es el término de distancia (1/D³
    // evaluado en la superficie, no en el centro), que es real.
    std::printf("    asimetria entre los dos abultamientos: %.2f %%\n",
                100.0 * std::abs(under - anti) / std::max(under, 1e-9));
    CHECK(std::abs(under - anti) / std::max(under, 1e-9) < 0.15, "los dos abultamientos son casi iguales");

    // CONTRAPRUEBA: sin cuerpos no hay marea. Si devolviera algo, el mar tendría un nivel inventado.
    const double none = Haruka::World::Water::oceanTideAt(glm::dvec3(1, 0, 0), R, nullptr, nullptr, 0);
    std::printf("    CONTRAPRUEBA: sin cuerpos masivos la marea es %.3f m\n", none);
    CHECK(none == 0.0, "CONTRAPRUEBA: sin cuerpos la marea es exactamente 0");
}
