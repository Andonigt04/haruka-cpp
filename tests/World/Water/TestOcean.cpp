// ================================================================================================
// EL AGUA EN CPU que queda tras borrar las olas escritas (14-11): la octava fina del terreno, la marea, los
// cuerpos que flotan y son arrastrados por la corriente (con un agua de juguete), y el relleno de lagos.
// Las olas son de la física (columnas + mar abierto): sus tests están en Physics/Fluid y World/Water/OpenSea.
// ================================================================================================
#include "World/Water/OceanTestCommon.h"

void test_terrain_finest_octave() {
    beginTest("terrain_finest_octave");
    using namespace Haruka::World::Terrain;
    using namespace Haruka::World::Water;

    // Gemelo de la escalera de `TerrainDetail.h`: la octava mas fina y su amplitud.
    constexpr float kFinestLambda = 4.5f;
    constexpr float kFinestAmp    = 0.7f;
    // Gemelo de `harukaOctaveWeight`: es una RAMPA, no un interruptor.
    auto weight = [](float lambdaM, float triM) {
        const float t = lambdaM / std::max(triM * 2.0f, 1e-3f);
        return std::min(std::max(t - 1.0f, 0.0f), 1.0f);
    };

    const float wPix  = weight(kFinestLambda, (float)Haruka::World::Terrain::TERRAIN_TRIM_FLOOR_PIXEL);
    const float wGeom = weight(kFinestLambda, (float)Haruka::World::Terrain::TERRAIN_TRIM_FLOOR);
    std::printf("    piso de triM: geometria %.3f m · sombreado %.3f m\n",
                Haruka::World::Terrain::TERRAIN_TRIM_FLOOR, Haruka::World::Terrain::TERRAIN_TRIM_FLOOR_PIXEL);
    std::printf("    peso de la octava fina (lambda %.1f m, +-%.2f m):\n", kFinestLambda, kFinestAmp);
    std::printf("      con el piso del SOMBREADO : %.3f  -> aporta +-%.3f m\n", wPix,  wPix  * kFinestAmp);
    std::printf("      con el piso de la GEOMETRIA: %.3f  -> aporta +-%.3f m\n", wGeom, wGeom * kFinestAmp);

    // (a) EL PESO, no solo cruzar la guarda. ⚠️ Este test tuvo primero la aserción floja
    // (`piso < 2.25`), y la habría dado por buena con la octava al **12,5 %** — ±8,75 cm en vez de
    // ±0,7 m. Encender una octava al octavo de su amplitud es casi no encenderla; lo que hay que
    // exigir es que aporte lo que dice aportar.
    CHECK(wPix > 0.99f, "la octava mas fina entra a peso COMPLETO en el sombreado");

    // (b) Y no mas fino de lo necesario: el peso ya esta topado en 1, asi que bajar el piso solo
    // pagaria evaluaciones. `lambda/4` es el valor exacto donde llega a 1.
    CHECK(Haruka::World::Terrain::TERRAIN_TRIM_FLOOR_PIXEL >= (double)kFinestLambda / 4.0 - 1e-6,
          "y no baja de lambda/4 (por debajo se paga sin ganar amplitud)");

    // (c) ⚠️ ESTA CONTRAPRUEBA SE DIO LA VUELTA AL BORRARSE EL CLIPMAP (2026-08-24), y el cambio ES
    // el arreglo, no un efecto colateral.
    //
    // Exigia que con el piso de la GEOMETRIA la octava siguiera MUERTA: con quads de 4 m lo estaba, y
    // por eso hacian falta dos pisos. Ahora la geometria de colision son celdas de 0,5 m, asi que esa
    // octava SI cabe (Nyquist pide < 2,25 m) — y que entre es justo lo que hace que el suelo que se
    // pisa tenga el relieve que se ve. Era la disparidad ver<->pisar de 0,15-0,25 m.
    std::printf("    con el piso de la geometria (%.2f m) el peso es %.3f\n", Haruka::World::Terrain::TERRAIN_TRIM_FLOOR, wGeom);
    CHECK(wGeom > 0.99f, "con la rejilla fina la octava tambien entra en la GEOMETRIA");
    // La contraprueba con dientes pasa a ser esta: con el piso VIEJO (el quad del clipmap) estaba
    // muerta. Sin este numero no se veria lo que se ha arreglado.
    const float wOld = weight(kFinestLambda, (float)Haruka::World::Terrain::TERRAIN_CLIP_QUAD_M);
    std::printf("    CONTRAPRUEBA: con el piso VIEJO (quad del clipmap, %.2f m) el peso era %.3f\n",
                Haruka::World::Terrain::TERRAIN_CLIP_QUAD_M, wOld);
    CHECK(wOld <= 0.0f, "CONTRAPRUEBA: con el quad de 4 m la octava estaba MUERTA (era la disparidad)");
    // (d) El piso de la GEOMETRIA sigue atado a la rejilla que lo consume — misma regla, otra
    // rejilla: antes el quad del clipmap, ahora la celda del anillo de colision mas fino.
    CHECK(Haruka::World::Terrain::TERRAIN_TRIM_FLOOR == Haruka::World::Terrain::TERRAIN_RING_FINE_CELL,
          "el piso de la GEOMETRIA sigue atado a su rejilla (Nyquist, no un literal)");
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).
HARUKA_REGISTER_TESTS(
    { "terrain_finest_octave", test_terrain_finest_octave },
    { "ocean_buoyancy_drift", test_ocean_buoyancy_drift },
    { "ocean_no_water_no_float", test_ocean_no_water_no_float },
    { "ocean_whitewater_drag", test_ocean_whitewater_drag },
    { "ocean_tide", test_ocean_tide },
    { "water_fill_global", test_water_fill_global },
    { "water_bake_resolution_limit", test_water_bake_resolution_limit },
    { "water_fill_window", test_water_fill_window },
    { "water_window_policy", test_water_window_policy },
    { "water_window_shore_rises", test_water_window_shore_rises },
    { "water_window_min_lake", test_water_window_min_lake });
