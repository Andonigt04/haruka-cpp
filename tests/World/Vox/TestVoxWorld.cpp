/**
 * @file TestVoxWorld.cpp
 * @brief El campo volumétrico del mundo por chunks: una sola forma de tocar el mundo, sin costuras.
 *
 * El invariante que da nombre al test es la COSTURA: un trazo a caballo de dos chunks tiene que
 * dejar un campo continuo a través del plano y dos mallas que casen — ninguna pared invisible.
 */
#include "Common/TestCommon.h"
#include "Haruka/World/Vox/VoxWorld.h"
#include "Haruka/World/Vox/VoxFineBricks.h"
#include "Haruka/World/Terrain/BakeUtil.h"
#include "Haruka/Tools/WorldEditPanel.h"

#include <algorithm>
#include <chrono>
#include <tuple>
#include <cstring>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

using namespace Haruka;

namespace {
constexpr double kR = 6371000.0;

/// Cuántos triángulos de una malla tienen sus tres vértices pegados a un plano (una "pared" en la
/// costura los tiene a cientos; una superficie que cruza el plano, casi ninguno).
int trisEnPlano(const World::Vox::CaveMesh& m, const glm::dvec3& origin, const glm::dvec3& p0, const glm::dvec3& nrm, double tol) {
    int n = 0;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        bool todos = true;
        for (int k = 0; k < 3 && todos; ++k) {
            const glm::dvec3 w = origin + glm::dvec3(m.positions[m.indices[t + k]]);
            todos = std::fabs(glm::dot(w - p0, nrm)) < tol;
        }
        if (todos) ++n;
    }
    return n;
}
} // namespace

void test_vox_world() {
    beginTest("vox: chunks bajo demanda, cuevas dentro, y SIN costura");

    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_test").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);

    World::Vox::VoxWorld w;
    World::Vox::caveSetAutoProbability(0.14f);   // este test usa una cueva SEMBRADA; el de abajo, una colocada
    w.configure(1234u, kR, tmp + "/bakes", tmp + "/save", nullptr);
    w.setSynchronousBake(true);      // en el juego va en hilo; aquí se mide el resultado, no la espera

    // ── (1) LA CLAVE: estable, y distinta un chunk más allá ────────────────────────────────────
    const glm::dvec3 d0 = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    // ⚠️ BAJO TIERRA. El campo es `min(terreno, cueva)`: una esfera picada en el AIRE (por encima
    // de la cota) no deja pared que dibujar, y eso es correcto. El chunk de prueba es el que está
    // justo debajo de la superficie (k = -1: de R-128 a R), y los trazos van a R-87 m.
    const glm::dvec3 p0 = d0 * (kR - 50.0);
    const World::Vox::VoxKey k0 = w.keyAt(p0);
    CHECK(w.keyAt(p0) == k0, "la clave de un punto es estable");
    World::Vox::VoxChunk& c0 = w.ensure(k0);
    const double N = (double)(World::Vox::kVoxN - 1);
    std::printf("    chunk: %.1f x %.1f m (nominal %.0f) · voxel %.2f x %.2f x %.2f m · %zu chunks cargados\n",
                c0.sideU, c0.sideV, World::Vox::kVoxChunkM, c0.metresPerVoxel().x, c0.metresPerVoxel().y,
                c0.metresPerVoxel().z, w.loadedCount());
    CHECK(std::fabs(c0.sideU - World::Vox::kVoxChunkM) < 0.45 * World::Vox::kVoxChunkM, "el lado real esta cerca del nominal");
    // La rejilla y la clave coinciden POR CONSTRUCCION: el nodo (N,·,·) esta en el borde y un pelo
    // mas alla ya es otro chunk; un pelo mas aca, este.
    CHECK(w.keyAt(c0.worldOfGrid(N - 1e-3, N * 0.5, 4.0)) == k0, "el ultimo nodo de la rejilla es de este chunk");
    CHECK(!(w.keyAt(c0.worldOfGrid(N + 1e-3, N * 0.5, 4.0)) == k0), "CONTRAPRUEBA: un pelo mas alla, otro chunk");
    CHECK(k0.k == -1, "el chunk de prueba es el de justo bajo la superficie");
    CHECK(w.keyAt(c0.worldOfGrid(N * 0.5, N * 0.5, N + 1.0)).k == k0.k + 1, "y hacia arriba sube k");
    // Ida y vuelta mundo→rejilla: exacta hasta el ruido del double.
    {
        const glm::dvec3 g = c0.gridOf(c0.worldOfGrid(7.25, 20.5, 3.75));
        std::printf("    ida y vuelta rejilla: (7.25, 20.5, 3.75) -> (%.6f, %.6f, %.6f)\n", g.x, g.y, g.z);
        CHECK(std::fabs(g.x - 7.25) < 1e-6 && std::fabs(g.y - 20.5) < 1e-6 && std::fabs(g.z - 3.75) < 1e-6,
              "mundo->rejilla->mundo es exacto");
    }

    // ── (2) SIN CUEVA: todo roca (y no cuesta nada) ────────────────────────────────────────────
    CHECK(w.density(p0) > 0.0f, "donde no hay cueva, bajo tierra el campo es roca");
    // AND IT TAKES NO SPACE: a solid rock chunk reserves no voxel. El
    // chunk de prueba tiene cueva sembrada (la de abajo), así que se mide en otro sin nada.
    {
        World::Vox::VoxWorld w0; w0.configure(1234u, kR, tmp + "/bakes0", "", nullptr); w0.setSynchronousBake(true);
        World::Vox::caveSetAutoProbability(0.0f);
        for (int i = 0; i < 20; ++i) { World::Vox::VoxKey k = k0; k.i += 3 * i + 50; w0.ensure(k); }
        World::Vox::caveSetAutoProbability(0.14f);
        std::printf("    20 chunks de roca maciza: %zu bytes de voxel · %zu con contenido\n", w0.voxelBytes(), w0.loadedWithContent());
        CHECK(w0.loadedCount() == 20 && w0.voxelBytes() == 0, "la roca maciza no reserva voxel");
        World::Vox::CaveMesh m; w0.buildMesh(k0, m);
        w0.ensure(k0);
        w0.stroke(w0.get(k0)->worldOfGrid(15, 15, 15), 6.0f, true);
        CHECK(w0.voxelBytes() == (size_t)World::Vox::kVoxN * World::Vox::kVoxN * World::Vox::kVoxN * sizeof(float), "CONTRAPRUEBA: al primer trazo se reserva el canal (131 KB)");
    }
    CHECK(w.density(d0 * (kR + 5.0)) < 0.0f, "CONTRAPRUEBA: por encima de la cota es AIRE (el terreno es parte del campo)");

    // ── (3) UNA CUEVA SEMBRADA APARECE EN SUS CHUNKS ───────────────────────────────────────────
    World::Vox::CaveBox box; bool hay = false;
    for (int i = 0; i < 4000 && !hay; ++i) {
        const double a = i * 0.017, b = i * 0.0031;
        const glm::dvec3 d = glm::normalize(glm::dvec3(std::cos(a) * std::cos(b), std::sin(b), std::sin(a) * std::cos(b)));
        hay = World::Vox::caveBoxAt(1234u, d, kR, box);
    }
    CHECK(hay, "hay una cueva sembrada que probar");
    int aireEnCueva = 0, muestras = 0;
    if (hay) {
        for (int j = 0; j < 12; ++j)
            for (int i = 0; i < 12; ++i) {
                const glm::vec3 l(((float)i / 11.0f - 0.5f) * 1.6f * box.radiusM,
                                  ((float)j / 11.0f - 0.5f) * 1.6f * box.radiusM, box.depthM * 0.5f);
                const glm::dvec3 p = box.toWorld(l);
                w.ensure(w.keyAt(p));
                ++muestras; if (w.density(p) < 0.0f) ++aireEnCueva;
            }
        std::printf("    cueva sembrada: %d de %d puntos a media profundidad son aire · %d cuevas en el ultimo chunk\n",
                    aireEnCueva, muestras, w.lastBakeCaves());
        CHECK(aireEnCueva > 0, "la cueva sembrada esta en los chunks");
        CHECK(aireEnCueva < muestras, "CONTRAPRUEBA: y no es todo aire");
    }

    // ── (4) LA COSTURA: un trazo a caballo de dos chunks ───────────────────────────────────────
    // La costura: el plano u = u1 del chunk, que es donde la rejilla termina (nodo N) y donde la
    // clave cambia. La normal es la direccion de crecimiento de u en ese punto.
    const glm::dvec3 seamP = c0.worldOfGrid(N, N * 0.5 + 0.7, 10.0);
    const glm::dvec3 seamN = glm::normalize(c0.worldOfGrid(N + 0.01, N * 0.5 + 0.7, 10.0)
                                          - c0.worldOfGrid(N - 0.01, N * 0.5 + 0.7, 10.0));
    const World::Vox::VoxKey kA = w.keyAt(seamP - seamN * 1.0), kB = w.keyAt(seamP + seamN * 1.0);
    CHECK(!(kA == kB), "el punto elegido esta de verdad entre dos chunks");
    const int cambiados = w.stroke(seamP, 10.0f, true);
    std::printf("    trazo r=10 m en la costura: %d voxeles a aire · chunks cargados %zu\n", cambiados, w.loadedCount());
    CHECK(cambiados > 0, "el trazo abre hueco");
    CHECK(w.get(kA) && w.get(kA)->edited && w.get(kB) && w.get(kB)->edited,
          "y ha escrito en LOS DOS chunks, no solo en el del centro");

    double peorSalto = 0.0; int fueraDeAire = 0; float prev = 0.0f; bool first = true;
    for (double s = -8.0; s <= 8.0; s += 0.25) {
        const float d = w.density(seamP + seamN * s);
        if (d >= 0.0f) ++fueraDeAire;
        if (!first) peorSalto = std::max(peorSalto, (double)std::fabs(d - prev));
        prev = d; first = false;
    }
    std::printf("    campo a traves de la costura (±8 m, paso 0,25): puntos NO aire %d · peor salto %.3f m\n",
                fueraDeAire, peorSalto);
    CHECK(fueraDeAire == 0, "todo el interior del trazo es aire A AMBOS LADOS del plano");
    CHECK(peorSalto < 0.6, "y el campo es continuo al cruzar (ningun salto mayor que un cuarto de voxel)");

    World::Vox::CaveMesh mA, mB;
    w.buildMesh(kA, mA); w.buildMesh(kB, mB);
    const int paredA = trisEnPlano(mA, mA.origin, seamP, seamN, 0.3);
    const int paredB = trisEnPlano(mB, mB.origin, seamP, seamN, 0.3);
    std::printf("    mallas: %zu + %zu triangulos · pegados al plano de costura: %d + %d\n",
                mA.triangleCount(), mB.triangleCount(), paredA, paredB);
    CHECK(mA.triangleCount() > 0 && mB.triangleCount() > 0, "las dos mitades de la esfera tienen malla");
    CHECK(paredA + paredB == 0, "NINGUNA pared en la costura: la esfera cruza el plano entera");
    // Y LAS NORMALES CASAN: un vértice que los dos chunks reconstruyen (la celda del borde, desde
    // su delantal) tiene que tener la misma normal desde los dos lados, o se ve una línea de
    // sombreado en cada costura. Se buscan pares de vértices coincidentes (< 0,3 m) y se mide el
    // peor ángulo entre sus normales.
    {
        double peorDeg = 0.0; int pares = 0;
        for (size_t i = 0; i < mA.positions.size(); ++i) {
            const glm::dvec3 pa = mA.origin + glm::dvec3(mA.positions[i]);
            if (std::fabs(glm::dot(pa - seamP, seamN)) > 6.0) continue;
            for (size_t j = 0; j < mB.positions.size(); ++j) {
                const glm::dvec3 pb = mB.origin + glm::dvec3(mB.positions[j]);
                if (glm::length(pa - pb) > 0.3) continue;
                const double c = glm::clamp((double)glm::dot(mA.normals[i], mB.normals[j]), -1.0, 1.0);
                peorDeg = std::max(peorDeg, glm::degrees(std::acos(c)));
                ++pares;
            }
        }
        std::printf("    vertices compartidos en la costura: %d · peor desviacion de normal %.2f grados\n", pares, peorDeg);
        CHECK(pares > 0, "hay vertices que los dos chunks reconstruyen");
        CHECK(peorDeg < 2.0, "y sus normales coinciden (< 2 grados): sin linea de sombreado en la costura");
    }
    w.unloadFar(c0.centerDir, -1.0);           // descarga todo (guardando los editados)
    w.ensure(kA);
    World::Vox::CaveMesh mSolo; w.buildMesh(kA, mSolo);
    const int paredSolo = trisEnPlano(mSolo, mSolo.origin, seamP, seamN, 2.5);
    std::printf("    CONTRAPRUEBA (vecino sin cargar): %d triangulos en el plano\n", paredSolo);
    CHECK(paredSolo > 0, "CONTRAPRUEBA: sin el vecino cargado si hay pared (el criterio distingue)");

    // ── (5) LOS TRAZOS SOBREVIVEN A DESCARGAR Y RECARGAR ───────────────────────────────────────
    w.ensure(kB);
    const float dReload = w.density(seamP);
    std::printf("    tras descargar y recargar: campo en el centro del trazo %.2f m\n", dReload);
    CHECK(dReload < 0.0f, "el trazo se reaplica al recargar el chunk (estado de la PARTIDA)");
    int ficheros = 0;
    for (auto& e : std::filesystem::recursive_directory_iterator(tmp + "/save", ec)) if (e.is_regular_file()) ++ficheros;
    CHECK(ficheros >= 2, "y hay un fichero de trazos por chunk editado");

    // ── (6) EL RECORTE DEL TERRENO SALE DEL MISMO CAMPO ────────────────────────────────────────
    const glm::dvec3 dSup = glm::normalize(glm::dvec3(0.7, 0.2, -0.6));
    const float cutAntes = w.surfaceCut(dSup);
    w.stroke(dSup * (kR - 4.0), 9.0f, true);
    const float cutDespues = w.surfaceCut(dSup);
    std::printf("    recorte del terreno: %.2f antes de picar · %.2f despues\n", cutAntes, cutDespues);
    CHECK(cutAntes == 0.0f, "sin picar no hay recorte");
    CHECK(cutDespues > 0.5f, "picar bajo la superficie ABRE el terreno (mismo campo, mismo gesto)");
    const int rell = w.stroke(dSup * (kR - 4.0), 9.5f, false);
    CHECK(rell > 0 && w.surfaceCut(dSup) < 0.05f, "y rellenar lo vuelve a cerrar");

    if (!std::getenv("HARUKA_KEEP_TMP")) std::filesystem::remove_all(tmp, ec);
}

void test_vox_placed_cave() {
    beginTest("vox: cueva COLOCADA a mano, y el lecho del agua");

    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_placed").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);    // el defecto del juego: nada automatico

    // Un terreno con cota: 500 m en todas partes, para que la boca tenga que subir hasta ahi.
    World::Vox::VoxWorld w;
    w.configure(99u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
    w.setSynchronousBake(true);

    const glm::dvec3 d = glm::normalize(glm::dvec3(0.2, 0.9, -0.4));
    // (1) Sin colocar: nada. Chunk bajo la superficie todo roca.
    w.ensure(w.keyAt(d * (kR + 500.0 - 30.0)));
    CHECK(w.lastBakeCaves() == 0, "sin colocar, el chunk no tiene ninguna cueva");
    CHECK(w.surfaceCut(d) == 0.0f && w.floorDepthM(d) == 0.0f, "y ni boca ni lecho hundido");

    // (2) Se coloca: la celda de `d` pasa a tener cueva, se guarda, y los chunks se rehornean.
    CHECK(w.placeCave(d), "se coloca un borrador de cueva");
    CHECK(!w.placeCave(d), "CONTRAPRUEBA: la misma celda no se coloca dos veces");
    CHECK(w.caveDefs().size() == 1 && !w.caveDefs()[0].name.empty(), "y es una DEFINICION con nombre (lo que iria a la escena)");
    const auto bocas = w.placedCaveMouths();
    CHECK(bocas.size() == 1, "tiene una boca");
    if (bocas.empty()) return;
    const glm::dvec3 m = bocas[0];
    // Cargar la columna de la boca: los chunks desde 2 por debajo hasta la superficie.
    for (int dk = -2; dk <= 0; ++dk) { World::Vox::VoxKey k = w.keyAt(m * (kR + 500.0)); k.k += dk; w.ensure(k); }
    const float cut = w.surfaceCut(m);
    const float depth = w.floorDepthM(m);
    std::printf("    boca colocada: recorte %.2f · lecho a %.0f m bajo la superficie\n", cut, depth);
    CHECK(cut > 0.5f, "la boca ROMPE el suelo donde el terreno esta (cota 500 m)");
    CHECK(depth > 5.0f, "y el lecho del agua esta en el fondo del pozo, no en el heightfield");
    CHECK(w.floorDepthM(glm::normalize(m + glm::dvec3(0.001, 0.0, 0.0))) == 0.0f,
          "CONTRAPRUEBA: a 6 km de la boca el lecho es el suelo");

    // (3) Otro mundo que reciba la MISMA definicion (como hara la escena) tiene la misma boca.
    World::Vox::VoxWorld w2;
    w2.configure(99u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
    w2.setSynchronousBake(true);
    w2.setCaves(w.caveDefs());
    CHECK(w2.placedCaveMouths().size() == 1 && glm::length(w2.placedCaveMouths()[0] - m) < 1e-12,
          "la misma definicion en otro mundo da la misma boca");

    // (2b) EL FALDÓN: la pared del pozo LLEGA al suelo. La malla del chunk de la superficie tiene
    //      vértices a la cota exacta del terreno (500 m) y ninguno por encima; sin el faldón, el
    //      vértice más alto se quedaba media celda (~2 m) por debajo.
    {
        World::Vox::CaveMesh mm; w.buildMesh(w.keyAt(m * (kR + 500.0 - 1.0)), mm);
        double maxH = -1e9; int enSuelo = 0;
        for (const glm::vec3& v : mm.positions) {
            const double h = glm::length(mm.origin + glm::dvec3(v)) - (kR + 500.0);
            maxH = std::max(maxH, h);
            if (std::fabs(h) < 0.05) ++enSuelo;
        }
        std::printf("    faldon: vertice mas alto a %+.3f m del suelo · %d vertices EN el suelo (de %zu)\n", maxH, enSuelo, mm.positions.size());
        CHECK(!mm.positions.empty(), "el chunk de la superficie tiene pared (el pozo)");
        CHECK(enSuelo > 0, "hay vertices exactamente en la cota del terreno: la pared toca el suelo");
        CHECK(maxH < 0.05, "y ninguno por encima del suelo");
    }

    // (3a) EL BORDE DEL STREAMING NO PARTE LA CUEVA. Se busca un chunk con aire de cueva cuyo
    //      vecino en +u también lo tenga; se malla SOLO el primero (el vecino sin cargar) y se cuentan
    //      los triángulos pegados al plano de la costura: con el delantal leyendo "roca" salía una
    //      pared plana (Andoni: "la cueva grande partida en dos"); con el campo horneado, ninguna.
    {
        World::Vox::VoxWorld w4;
        w4.configure(99u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
        w4.setSynchronousBake(true);
        w4.setCaves(w.caveDefs());
        int enPlano = -1, trisTotal = 0;
        const double N = (double)(World::Vox::kVoxN - 1);
        // Columnas alrededor de la boca, un chunk bajo la superficie.
        for (int i = -3; i <= 3 && enPlano < 0; ++i)
            for (int j = -3; j <= 3 && enPlano < 0; ++j) {
                const glm::dvec3 pr = glm::normalize(m + glm::dvec3(0.0, 0.0, 0.0));
                World::Vox::VoxKey k = w4.keyAt(pr * (kR + 500.0 - 70.0));
                k.i += i; k.j += j;
                World::Vox::VoxChunk& c = w4.ensure(k);
                // ¿Aire en la cara +u de este chunk?
                bool aire = false;
                for (int y = 0; y < World::Vox::kVoxN && !aire; y += 3)
                    for (int z = 0; z < World::Vox::kVoxN && !aire; z += 3) aire = c.cutAt(World::Vox::kVoxN - 1, y, z) < 0.0f;
                if (!aire) continue;
                // Vecino +u: NO se carga. Se malla este, y se cuenta lo que hay pegado al plano.
                const glm::dvec3 p0 = c.worldOfGrid(N, N * 0.5, N * 0.5);
                const glm::dvec3 nrm = glm::normalize(c.worldOfGrid(N + 0.01, N * 0.5, N * 0.5) - c.worldOfGrid(N - 0.01, N * 0.5, N * 0.5));
                World::Vox::CaveMesh solo; w4.buildMesh(k, solo);
                const int enPlanoSolo = trisEnPlano(solo, solo.origin, p0, nrm, 2.5);   // el vertice del borde queda a media celda
                // La VERDAD: con el vecino cargado. Lo que haya en el plano ahora es geometria real
                // (el final de una galeria, por ejemplo), no un artefacto del borde.
                w4.ensure(w4.keyAt(c.worldOfGrid(N + 1.0, N * 0.5, N * 0.5)));
                World::Vox::CaveMesh con; w4.buildMesh(k, con);
                const int enPlanoCon = trisEnPlano(con, con.origin, p0, nrm, 2.5);
                enPlano = enPlanoSolo - enPlanoCon;   // lo que el borde AÑADE
                trisTotal = (int)con.triangleCount();
                std::printf("    borde del streaming: en el plano %d sin vecino · %d con vecino (de %d)\n", enPlanoSolo, enPlanoCon, trisTotal);
                w4.unloadFar(pr, -1.0);
            }
        CHECK(enPlano >= 0 || trisTotal > 0, "hay un chunk con aire de cueva en su cara +u");
        // Con el delantal viejo (HARUKA_VOX_APRONROCK=1) el borde añade decenas: la pared entera.
        CHECK(std::abs(enPlano) * 20 < std::max(trisTotal, 1), "el vecino sin cargar NO añade pared en la costura (< 5 % de diferencia)");
    }

    // (3b) EN HILO, como en el juego: el chunk sale provisional (roca) y al recoger el horneado se
    //      rehace con la cueva. Es lo que quita el tirón de 1,1 s del hilo principal.
    {
        World::Vox::VoxWorld w3;
        w3.configure(99u, kR, tmp + "/bakes_async", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
        w3.setCaves(w.caveDefs());
        const World::Vox::VoxKey km = w3.keyAt(m * (kR + 500.0 - 30.0));
        w3.ensure(km);
        const bool provisional = w3.get(km) && w3.get(km)->pendingCave;
        std::printf("    en hilo: chunk provisional=%d · pendientes=%d\n", provisional ? 1 : 0, w3.cavesPending() ? 1 : 0);
        CHECK(provisional && w3.cavesPending(), "con la cueva en hilo, el chunk sale PROVISIONAL y hay trabajo pendiente");
        CHECK(w3.surfaceCut(m) == 0.0f, "y mientras tanto es roca (no se recorta nada que luego cambie de sitio)");
        w3.waitCaveJobs();
        for (int dk = -2; dk <= 0; ++dk) { World::Vox::VoxKey k = w3.keyAt(m * (kR + 500.0)); k.k += dk; w3.ensure(k); }
        std::printf("    tras recoger: recorte %.2f · pendientes=%d\n", w3.surfaceCut(m), w3.cavesPending() ? 1 : 0);
        CHECK(!w3.cavesPending() && w3.surfaceCut(m) > 0.5f, "al recoger el horneado el chunk se rehace y la boca aparece");
    }

    // (4) Quitarla la quita.
    CHECK(w.removeCave(d), "se quita");
    for (int dk = -2; dk <= 0; ++dk) { World::Vox::VoxKey k = w.keyAt(m * (kR + 500.0)); k.k += dk; w.ensure(k); }
    CHECK(w.surfaceCut(m) == 0.0f, "y el suelo vuelve a estar entero");
    std::filesystem::remove_all(tmp, ec);
}

void test_vox_draped_cave() {
    beginTest("vox: la cueva sigue al relieve (drapeada), no a un techo plano");

    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_drape").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);

    // Terreno en PENDIENTE: cota 500 m en el centro de la caja y 15 cm menos por metro hacia +e1.
    // A 300 m, el suelo esta 45 m mas bajo que el techo plano de la caja.
    static glm::dvec3 s_c, s_e1;
    const glm::dvec3 d = glm::normalize(glm::dvec3(-0.3, 0.85, 0.4));
    s_c = d;
    s_e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d));
    auto elev = [](const glm::dvec3& dir) -> float {
        const double along = glm::dot(dir - s_c, s_e1) * kR;
        return 500.0f - 0.15f * (float)along;
    };
    World::Vox::VoxWorld w;
    w.configure(7u, kR, tmp + "/bakes", tmp + "/save", elev);
    w.setSynchronousBake(true);
    CHECK(w.placeCave(d), "cueva colocada sobre la pendiente");
    const auto boxes = w.placedCaveBoxes();
    if (boxes.empty()) return;
    const World::Vox::CaveBox& b = boxes[0];
    const glm::dvec3 mouth = World::Vox::caveEntranceDir(b);

    // Se muestrea la superficie de la caja (fuera de la boca) por el lado BAJO de la pendiente:
    // ¿cuantos puntos tienen la cueva rompiendo el suelo (boquete) y cuantos tienen galeria debajo?
    int boquetes = 0, conGaleria = 0, muestras = 0;
    for (int j = -6; j <= 6; ++j)
        for (int i = 2; i <= 8; ++i) {          // i > 0: lado bajo
            const glm::vec3 l((float)i / 8.0f * b.radiusM * 0.9f, (float)j / 6.0f * b.radiusM * 0.9f, 0.0f);
            const glm::dvec3 dir = glm::normalize(b.toWorld(l));
            if (std::acos(std::clamp(glm::dot(dir, mouth), -1.0, 1.0)) * kR < World::Vox::caveEntranceRadiusM(b) + 12.0) continue;
            const double top = kR + (double)elev(dir);
            for (int dk = -3; dk <= 0; ++dk) { World::Vox::VoxKey k = w.keyAt(dir * top); k.k += dk; w.ensure(k); }
            ++muestras;
            if (w.surfaceCut(dir) > 0.5f) ++boquetes;
            bool galeria = false;
            for (double z = 8.0; z < (double)b.depthM && !galeria; z += 4.0) galeria = w.caveDensity(dir * (top - z)) < 0.0f;
            if (galeria) ++conGaleria;
        }
    std::printf("    lado bajo de la pendiente: %d puntos · boquetes en el suelo %d · con galeria debajo %d\n",
                muestras, boquetes, conGaleria);
    CHECK(muestras > 20, "hay muestras");
    CHECK(boquetes == 0, "NINGUN boquete: la cueva no asoma por encima del suelo donde el terreno baja");
    CHECK(conGaleria > 0, "y las galerias SIGUEN bajo el suelo bajo (la cueva se drapea sobre el relieve)");
    std::filesystem::remove_all(tmp, ec);
}

void test_vox_columns() {
    beginTest("vox: el streaming no se salta columnas (celdas de ~50 m en las esquinas del cubo)");
    World::Vox::VoxWorld w;
    w.configure(1u, kR, "", "", nullptr);
    // Dos sitios: el centro de una cara (celdas de ~128 m) y donde Andoni juega (31°N 131°E: cerca
    // de una esquina del cubo, celdas mucho más pequeñas). En cada uno: las columnas que devuelve
    // `columnsNear` contra la enumeración POR ÍNDICE de la caja (i,j) que las contiene.
    struct Sitio { const char* nombre; double lat, lon; };
    const Sitio sitios[] = { { "centro de cara", 0.0, 0.0 }, { "31N 131E", 31.19765, 131.62482 }, { "esquina", 35.0, 45.0 } };
    for (const Sitio& st : sitios) {
        const double la = glm::radians(st.lat), lo = glm::radians(st.lon);
        const glm::dvec3 d(std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo));
        const double radio = 500.0;
        const std::vector<World::Vox::VoxKey> cols = w.columnsNear(d, radio);
        int imin = 1 << 30, imax = -1, jmin = 1 << 30, jmax = -1;
        for (const World::Vox::VoxKey& k : cols) { imin = std::min(imin, k.i); imax = std::max(imax, k.i); jmin = std::min(jmin, k.j); jmax = std::max(jmax, k.j); }
        // Por índice: toda celda de la caja cuyo CENTRO cae a menos de `radio − diagonal/2` tiene
        // que estar (su centro está dentro seguro); ninguna a más de `radio + diagonal` puede estar.
        const double lado = w.chunkSideAt(d);
        int deben = 0, faltan = 0, sobran = 0;
        const int face = cols.empty() ? 0 : cols[0].face;
        for (int j = jmin - 1; j <= jmax + 1; ++j)
            for (int i = imin - 1; i <= imax + 1; ++i) {
                if (i < 0 || j < 0 || i >= w.chunksPerFace() || j >= w.chunksPerFace()) continue;   // mas alla de la arista: otra cara
                World::Vox::VoxKey k; k.face = face; k.i = i; k.j = j; k.k = 0;
                const double dist = std::acos(std::clamp(glm::dot(w.chunkCenterDir(k), d), -1.0, 1.0)) * kR;
                const bool esta = std::find(cols.begin(), cols.end(), k) != cols.end();
                if (dist < radio - lado) { ++deben; if (!esta) ++faltan; }
                if (dist > radio + 1.5 * lado && esta) ++sobran;
            }
        std::printf("    %-14s celda %.0f m · %zu columnas en %.0f m · por indice deben estar %d: faltan %d · sobran %d\n",
                    st.nombre, lado, cols.size(), radio, deben, faltan, sobran);
        CHECK(deben > 0 && faltan == 0, "ninguna columna del disco se salta");
        CHECK(sobran == 0, "y ninguna de fuera se cuela");
        // CONTRAPRUEBA: el barrido viejo, a 128·0,8 m, en el sitio de celdas pequeñas SÍ se salta.
        if (lado < 90.0) {
            const glm::dvec3 ref = (std::fabs(d.y) < 0.9) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
            const glm::dvec3 e1 = glm::normalize(glm::cross(ref, d)), e2 = glm::cross(d, e1);
            std::vector<World::Vox::VoxKey> viejo;
            const double step = World::Vox::kVoxChunkM * 0.8; const int n = (int)std::ceil(radio / step);
            for (int j = -n; j <= n; ++j) for (int i = -n; i <= n; ++i) {
                if ((double)(i * i + j * j) * step * step > radio * radio) continue;
                World::Vox::VoxKey k = w.keyAt(glm::normalize(d + (e1 * (i * step) + e2 * (j * step)) / kR) * kR); k.k = 0;
                if (std::find(viejo.begin(), viejo.end(), k) == viejo.end()) viejo.push_back(k);
            }
            std::printf("    CONTRAPRUEBA barrido a %.0f m: %zu columnas (de %zu)\n", step, viejo.size(), cols.size());
            CHECK(viejo.size() < cols.size(), "el barrido a pasos de 100 m se saltaba columnas aqui");
        }
    }
}

// ---------------------------------------------- TEST: una cueva DE LA ESCENA, sin semilla
// Lo que Andoni pidió: "son parte del json de la escena y debería funcionar sin semillas". Una
// `CaveDef` con sus mapas PINTADOS (un corredor recto en planta, una banda de profundidad en
// perfil) tiene que dar aire exactamente por ese corredor, y el MISMO campo con dos semillas de
// mundo distintas. Contraprueba: un borrador (sin mapas) SÍ cambia con la semilla.
void test_vox_scene_cave() {
    beginTest("vox: cueva de la ESCENA con mapas pintados, sin semilla");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_scene").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp + "/assets/vox", ec);
    World::Vox::caveSetAutoProbability(0.0f);

    // Los mapas pintados: planta = corredor de 12 texels de ancho a lo largo de u (v = 0,5);
    // perfil = hueco sólo entre el 40 % y el 60 % de la profundidad.
    const int res = 256;
    std::vector<float> planta((size_t)res * res, 0.0f), perfil((size_t)res * (res / 2), 0.0f);
    for (int y = 0; y < res; ++y)
        for (int x = 0; x < res; ++x)
            if (std::abs(y - res / 2) <= 6 && x >= res / 5 && x <= res * 4 / 5) planta[(size_t)y * res + x] = 1.0f;
    for (int y = 0; y < res / 2; ++y)
        for (int x = 0; x < res; ++x)
            if (y >= (res / 2) * 2 / 5 && y <= (res / 2) * 3 / 5) perfil[(size_t)y * res + x] = 1.0f;
    CHECK(World::Terrain::BakeUtil::savePNGGray(tmp + "/assets/vox/mina_planta.png", res, res, planta), "planta pintada a PNG");
    CHECK(World::Terrain::BakeUtil::savePNGGray(tmp + "/assets/vox/mina_perfil.png", res, res / 2, perfil), "perfil pintado a PNG");

    World::Vox::CaveDef def;
    def.name = "mina"; def.centerDir = glm::normalize(glm::dvec3(0.1, 0.9, 0.3));
    def.radiusM = 300.0f; def.depthM = 200.0f; def.mouth = glm::vec3(0.5f, 0.5f, 0.05f);
    def.planta = tmp + "/assets/vox/mina_planta.png"; def.perfil = tmp + "/assets/vox/mina_perfil.png";

    auto campo = [&](uint32_t seed, std::vector<float>& out, World::Vox::CaveBox& box) {
        World::Vox::VoxWorld w;
        w.configure(seed, kR, tmp + "/bakes", "", [](const glm::dvec3&) { return 500.0f; });
        w.setSynchronousBake(true);
        CHECK(w.placeCave(def), "la definicion se coloca");
        box = w.placedCaveBoxes()[0];
        // Chunks de toda la caja, y el campo en una rejilla de 20 m de la caja.
        for (double x = -box.radiusM; x <= box.radiusM; x += 60.0)
            for (double y = -box.radiusM; y <= box.radiusM; y += 60.0)
                for (double z = 0.0; z <= box.depthM + 10.0; z += 60.0)
                    w.ensure(w.keyAt(box.toWorld(glm::vec3((float)x, (float)y, (float)z))));
        out.clear();
        for (double x = -box.radiusM; x <= box.radiusM; x += 20.0)
            for (double y = -box.radiusM; y <= box.radiusM; y += 20.0)
                for (double z = 5.0; z <= box.depthM; z += 20.0)
                    out.push_back(w.density(box.toWorld(glm::vec3((float)x, (float)y, (float)z))));
    };
    std::vector<float> f0, f1; World::Vox::CaveBox b0, b1;
    campo(0u, f0, b0);
    campo(0u, f0, b0);   // dos veces: la primera hornea el volumen a PNG (8 bits), la segunda lo lee, como hara la de seed 1234
    campo(1234u, f1, b1);
    CHECK(f0.size() == f1.size() && f0 == f1, "seed 0 y seed 1234 dan el MISMO campo (la cueva no depende de la semilla)");

    // Aire exactamente por el corredor: a media profundidad, sobre la linea v = 0,5, aire; a 40 m
    // de lado, roca; y en el corredor pero al 15 % de profundidad (fuera de la banda), roca.
    int aireCorredor = 0, rocaLado = 0, rocaArriba = 0, n = 0;
    for (double x = -0.5 * b0.radiusM; x <= 0.5 * b0.radiusM; x += 25.0) {
        if (std::fabs(x) < 45.0) continue;   // el pozo de la boca (u = 0,5, radio 30 m) tambien es aire por encima de la banda
        ++n;
        World::Vox::VoxWorld w; w.configure(0u, kR, tmp + "/bakes", "", [](const glm::dvec3&) { return 500.0f; });
        w.setSynchronousBake(true); w.placeCave(def);
        const glm::dvec3 pc = b0.toWorld(glm::vec3((float)x, 0.0f, 0.5f * b0.depthM));
        const glm::dvec3 pl = b0.toWorld(glm::vec3((float)x, 40.0f, 0.5f * b0.depthM));
        const glm::dvec3 pa = b0.toWorld(glm::vec3((float)x, 0.0f, 0.15f * b0.depthM));
        for (const glm::dvec3& p : { pc, pl, pa }) w.ensure(w.keyAt(p));
        if (w.density(pc) < 0.0f) ++aireCorredor;
        if (w.density(pl) > 0.0f) ++rocaLado;
        if (w.density(pa) > 0.0f) ++rocaArriba;
    }
    std::printf("    corredor pintado: %d/%d puntos de aire en el corredor · %d/%d roca a 40 m de lado · %d/%d roca por encima de la banda\n",
                aireCorredor, n, rocaLado, n, rocaArriba, n);
    CHECK(aireCorredor == n, "el corredor pintado es aire");
    CHECK(rocaLado == n && rocaArriba == n, "y fuera del corredor (de lado y por encima) es roca");

    // CONTRAPRUEBA: un BORRADOR (sin mapas) si depende de la semilla.
    World::Vox::CaveDef borrador = def; borrador.name = "borrador"; borrador.planta.clear(); borrador.perfil.clear();
    std::vector<float> g0, g1; World::Vox::CaveBox c0, c1;
    {
        auto campoB = [&](uint32_t seed, std::vector<float>& out, World::Vox::CaveBox& box) {
            World::Vox::VoxWorld w; w.configure(seed, kR, tmp + "/bakes", "", [](const glm::dvec3&) { return 500.0f; });
            w.setSynchronousBake(true);
            World::Vox::CaveDef b2 = borrador; b2.draftSeed = seed;
            w.placeCave(b2); box = w.placedCaveBoxes()[0];
            for (double x = -box.radiusM; x <= box.radiusM; x += 60.0)
                for (double y = -box.radiusM; y <= box.radiusM; y += 60.0)
                    for (double z = 0.0; z <= box.depthM + 10.0; z += 60.0)
                        w.ensure(w.keyAt(box.toWorld(glm::vec3((float)x, (float)y, (float)z))));
            out.clear();
            for (double x = -box.radiusM; x <= box.radiusM; x += 20.0)
                for (double y = -box.radiusM; y <= box.radiusM; y += 20.0)
                    for (double z = 5.0; z <= box.depthM; z += 20.0)
                        out.push_back(w.density(box.toWorld(glm::vec3((float)x, (float)y, (float)z))));
        };
        campoB(0u, g0, c0); campoB(1234u, g1, c1);
    }
    CHECK(g0 != g1, "CONTRAPRUEBA: el borrador sin mapas SI cambia con la semilla");
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------------------- TEST: trazos del MUNDO (editor) y de la PARTIDA
// Dos listas por chunk: las del diseñador (carpeta `voxEdits` del planeta en la escena) y las del
// jugador (partida), aplicadas en ese orden. El juego nunca escribe en la del mundo.
void test_vox_designer_strokes() {
    beginTest("vox: trazos del mundo (editor) + trazos de la partida, en ese orden");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_designer").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.5, 0.7, -0.2));
    const glm::dvec3 pMundo = d * (kR + 500.0 - 40.0), pPartida = d * (kR + 500.0 - 70.0);

    // (1) El EDITOR: en modo diseñador, pica y guarda -> va a la carpeta del mundo.
    {
        World::Vox::VoxWorld ed; ed.configure(3u, kR, tmp + "/bakes", "", [](const glm::dvec3&) { return 500.0f; });
        ed.setSynchronousBake(true);
        ed.setDesignerDir(tmp + "/assets/vox/earth");
        ed.setDesignerMode(true);
        CHECK(ed.stroke(pMundo, 8.0f, true) > 0, "el editor pica");
        CHECK(ed.saveEdits(), "y guarda");
        CHECK(std::filesystem::exists(tmp + "/assets/vox/earth/vox") , "en la carpeta del MUNDO");
    }
    // (2) El JUEGO: carga el mundo + su partida; ve el trazo del editor; pica lo suyo y guarda.
    {
        World::Vox::VoxWorld g; g.configure(3u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
        g.setSynchronousBake(true);
        g.setDesignerDir(tmp + "/assets/vox/earth");
        g.ensure(g.keyAt(pMundo)); g.ensure(g.keyAt(pPartida));
        CHECK(g.density(pMundo) < 0.0f, "el juego ve el trazo del editor");
        CHECK(g.stroke(pPartida, 8.0f, true) > 0, "el jugador pica");
        CHECK(g.saveEdits(), "y guarda");
        CHECK(std::filesystem::exists(tmp + "/save/vox"), "en la PARTIDA");
    }
    // (3) El fichero del mundo no ha cambiado (el juego no escribe ahí); otra partida limpia ve el
    //     trazo del mundo pero NO el del jugador anterior.
    {
        size_t enMundo = 0;
        for (auto& e : std::filesystem::directory_iterator(tmp + "/assets/vox/earth/vox")) { (void)e; ++enMundo; }
        World::Vox::VoxWorld g2; g2.configure(3u, kR, tmp + "/bakes", tmp + "/save2", [](const glm::dvec3&) { return 500.0f; });
        g2.setSynchronousBake(true);
        g2.setDesignerDir(tmp + "/assets/vox/earth");
        g2.ensure(g2.keyAt(pMundo)); g2.ensure(g2.keyAt(pPartida));
        std::printf("    ficheros de trazos del mundo: %zu · campo en el trazo del mundo %+.2f · en el del jugador %+.2f\n",
                    enMundo, g2.density(pMundo), g2.density(pPartida));
        CHECK(enMundo == 1, "el juego NO escribio en la carpeta del mundo");
        CHECK(g2.density(pMundo) < 0.0f && g2.density(pPartida) > 0.0f,
              "otra partida ve lo del mundo y no lo del otro jugador (CONTRAPRUEBA)");
    }
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------------------- TEST: pincel — formas, deshacer bit a bit, rayo
void test_vox_brush() {
    beginTest("vox: pincel con formas, deshacer/rehacer bit a bit, rayo contra el campo");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_brush").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    World::Vox::VoxWorld w; w.configure(11u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
    w.setSynchronousBake(true);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.3, 0.6, 0.7));
    const glm::dvec3 up = d;
    const glm::dvec3 ref = (std::fabs(up.y) < 0.99) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 e1 = glm::normalize(glm::cross(ref, up)), e2 = glm::cross(up, e1);
    const glm::dvec3 c = d * (kR + 500.0 - 60.0);   // bajo tierra

    // ── (1) FORMAS: el mismo centro y radio con esfera, cilindro y caja dan huecos distintos ──
    auto campo = [&](const glm::dvec3& p) { w.ensure(w.keyAt(p)); return w.density(p); };
    // Radios grandes frente al vóxel de 4 m: un margen de 1 m no lo resuelve la trilineal (medido:
    // la esquina de una caja de 6 a 0,5 m del borde salía +0,39). Aquí los márgenes son de 2,5-3 m.
    // ── (0) EL REGISTRO DE CAMBIOS DE SUELO (`groundEditsSince`): lo que lee el agua de columnas
    //    para rehacer su lecho. Cada trazo, deshacer incluido, deja dónde y cuánto alcanza.
    {
        std::vector<World::Vox::VoxWorld::GroundEdit> ed; uint64_t last = 0;
        w.groundEditsSince(0, ed, &last);
        const uint64_t base = last;
        World::Vox::VoxWorld::Brush sph{ World::Vox::VoxWorld::Brush::Shape::Sphere, 5.0f, 0.0f };
        w.stroke(c, sph, true);
        CHECK(w.undo(), "deshacer el trazo de prueba");
        bool lost = true;
        w.groundEditsSince(base, ed, &last, &lost);
        std::printf("    registro de suelo: %zu cambios (trazo + deshacer) · alcance %.1f m · a %.2f m del centro\n",
                    ed.size(), ed.empty() ? 0.0 : ed[0].reachM, ed.empty() ? -1.0 : glm::length(ed[0].pos - c));
        CHECK(ed.size() == 2 && last == base + 2 && !lost, "el trazo y el deshacer quedan apuntados, en orden");
        CHECK(!ed.empty() && glm::length(ed[0].pos - c) < 1e-9 && ed[0].reachM >= 5.0, "con su centro y su alcance");
        w.groundEditsSince(last, ed, &last);
        CHECK(ed.empty(), "y lo ya leido no vuelve");
    }
    World::Vox::VoxWorld::Brush cyl{ World::Vox::VoxWorld::Brush::Shape::Cylinder, 14.0f, 20.0f };
    w.stroke(c, cyl, true);
    const float cAxis = campo(c + up * 17.0), cLat = campo(c + e1 * 16.5), cCorner = campo(c + e1 * 11.0 + e2 * 11.0);
    std::printf("    cilindro r=14 h=+-20: en el eje a +17 m %+.2f · a 16,5 m de lado %+.2f · esquina (11;11) %+.2f\n", cAxis, cLat, cCorner);
    CHECK(cAxis < 0.0f, "el cilindro abre a lo largo de su eje (17 m: fuera de una esfera de 14)");
    CHECK(cLat > 0.0f && cCorner > 0.0f, "y no de lado (la esquina a 15,6 m del eje es roca)");
    CHECK(w.undo(), "deshacer");
    World::Vox::VoxWorld::Brush box{ World::Vox::VoxWorld::Brush::Shape::Box, 14.0f, 20.0f };
    w.stroke(c, box, true);
    const float bCorner = campo(c + e1 * 11.0 + e2 * 11.0);
    std::printf("    caja 14x14x+-20: esquina (11;11) %+.2f\n", bCorner);
    CHECK(bCorner < 0.0f, "CONTRAPRUEBA: la caja SI abre la esquina que el cilindro deja en roca");
    CHECK(w.undo(), "deshacer");
    w.stroke(c, 14.0f, true);
    CHECK(campo(c + up * 17.0) > 0.0f, "CONTRAPRUEBA: la esfera de 14 no llega a +17 m");
    CHECK(w.undo(), "deshacer");

    // ── (2) DESHACER BIT A BIT: el campo de la caja de chunks vuelve exactamente ────────────
    auto muestra = [&](std::vector<float>& out) {
        out.clear();
        for (double x = -40; x <= 40; x += 4) for (double y = -40; y <= 40; y += 4) for (double h = -40; h <= 40; h += 4)
            out.push_back(w.density(c + e1 * x + e2 * y + up * h));
    };
    // Una cueva de verdad debajo y un trazo previo cargado de FICHERO (no deshacible): el deshacer
    // tiene que respetar lo que había.
    std::vector<float> antes, despues, tras;
    for (double h = -60; h <= 60; h += 30) for (double x = -60; x <= 60; x += 30) w.ensure(w.keyAt(c + e1 * x + up * h));
    w.stroke(c + e1 * 20.0, 5.0f, true);
    w.saveEdits();
    muestra(antes);
    const size_t nAntes = w.undoCount();
    w.stroke(c, World::Vox::VoxWorld::Brush{ World::Vox::VoxWorld::Brush::Shape::Cylinder, 7.0f, 30.0f }, true);
    w.stroke(c + up * 25.0, 9.0f, false);
    muestra(despues);
    CHECK(despues != antes, "los dos trazos cambian el campo");
    CHECK(w.undo() && w.undo(), "se deshacen los dos");
    muestra(tras);
    int distintos = 0; for (size_t i = 0; i < antes.size(); ++i) if (antes[i] != tras[i]) ++distintos;
    std::printf("    deshacer: %zu muestras · %d distintas de antes (bit a bit)\n", antes.size(), distintos);
    CHECK(distintos == 0, "tras deshacer, el campo es BIT A BIT el de antes");
    CHECK(w.undoCount() == nAntes && w.redoCount() == 2, "y quedan dos para rehacer");
    CHECK(w.redo() && w.redo(), "rehacer los dos");
    muestra(tras);
    CHECK(tras == despues, "rehacer devuelve exactamente el campo de despues");
    CHECK(!w.redo(), "y ya no hay mas que rehacer");
    // Deshacer sobrevive a descargar/recargar (el chunk vuelve de fichero + sesion).
    w.undo(); w.undo();
    w.unloadFar(d, -1.0);
    for (double h = -60; h <= 60; h += 30) for (double x = -60; x <= 60; x += 30) w.ensure(w.keyAt(c + e1 * x + up * h));
    muestra(tras);
    distintos = 0; for (size_t i = 0; i < antes.size(); ++i) if (antes[i] != tras[i]) ++distintos;
    CHECK(distintos == 0, "descargar y recargar tras deshacer: sigue siendo el campo de antes (el fichero se reescribio)");
    CHECK(w.density(c + e1 * 20.0) < 0.0f, "y el trazo previo (de fichero) sigue ahi");

    // ── (3) RAYO contra el campo ──────────────────────────────────────────────────────────────
    const glm::dvec3 o = d * (kR + 500.0 + 30.0);
    glm::dvec3 hit;
    CHECK(w.raycast(o, -d, 100.0, hit), "un rayo hacia abajo pega");
    std::printf("    rayo al suelo: pega a %.3f m de la cota del terreno\n", glm::length(hit) - (kR + 500.0));
    CHECK(std::fabs(glm::length(hit) - (kR + 500.0)) < 0.05, "en la superficie del terreno (a 5 cm)");
    w.stroke(d * (kR + 500.0), 10.0f, true);   // un foso de 10 m en la superficie
    CHECK(w.raycast(o, -d, 100.0, hit), "con foso, pega");
    const double prof = (kR + 500.0) - glm::length(hit);
    std::printf("    rayo al foso: pega %.2f m bajo la cota (foso de 10 m)\n", prof);
    CHECK(prof > 7.0 && prof < 11.0, "en el fondo del foso, no en el heightfield");
    CHECK(!w.raycast(o, -d, 20.0, hit), "CONTRAPRUEBA: con alcance 20 m no llega al fondo (a 40 m)");
    CHECK(!w.raycast(d * (kR + 400.0), -d, 50.0, hit), "CONTRAPRUEBA: desde dentro de la roca no hay impacto");
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------------------- TEST: the brush panel, without mouse or ImGui
// What the editor does when painting a cave's LAYER maps and pressing "Rebake", called from code:
// paint a gallery (ceiling 90 m, floor 110 m) along a corridor, save the 16-bit PNGs and place the
// cave again. The field must open air along the painted corridor (and the PNG on disk is what was
// painted). Then a LEGACY cave (footprint + profile) opened in the panel and saved becomes layers.
void test_world_edit_panel() {
    beginTest("world brush (panel): paint a cave layer and rebake; a legacy cave is saved as layers");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_world_panel").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp + "/assets/vox", ec);
    World::Vox::caveSetAutoProbability(0.0f);
    World::Vox::VoxWorld w; w.configure(0u, kR, tmp + "/bakes", "", [](const glm::dvec3&) { return 500.0f; });
    w.setSynchronousBake(true);
    World::Vox::CaveDef def;
    def.name = "mine"; def.centerDir = glm::normalize(glm::dvec3(0.2, 0.9, -0.3));
    def.radiusM = 300.0f; def.depthM = 200.0f;
    def.layers = World::Vox::caveLayerPathsFor(tmp + "/assets/vox/mine", 1);
    // The PNGs exist, ALL ROCK (ceiling at the bottom of the range, floor at the top).
    {
        World::Vox::CaveMap closedC, closedF;
        closedC.w = closedC.h = closedF.w = closedF.h = 256;
        closedC.v.assign((size_t)256 * 256, 1.0f); closedF.v.assign((size_t)256 * 256, 0.0f);
        World::Vox::caveSaveMap16(def.layers[0].ceiling, closedC);
        World::Vox::caveSaveMap16(def.layers[0].floor, closedF);
    }
    CHECK(w.placeCave(def), "scene cave placed");
    const World::Vox::CaveBox B = w.placedCaveBoxes()[0];
    // A point at mid depth, 90 m from the centre along +x: rock before painting.
    const glm::dvec3 pc = B.toWorld(glm::vec3(90.0f, 0.0f, 0.5f * B.depthM));
    w.ensure(w.keyAt(pc));
    const float before = w.density(pc);
    CHECK(before > 0.0f, "before painting, rock");

    Tools::WorldEditPanel panel;
    panel.setWorld(&w, glm::dvec3(0.0), kR);
    panel.setAssetDir(tmp + "/assets/vox/");
    panel.selectCave(0);
    CHECK(panel.mapCount() == 2, "one layer = two maps (ceiling, floor)");
    // Corridor along u at v = 0.5, from 20 % to 80 %: ceiling 90 m, floor 110 m.
    panel.setPaint(World::Vox::caveLayerFromM(B, 90.0f), 6.0f, 1.0f);
    for (int k = 0; k <= 60; ++k) panel.paintMap(0, 0.2f + 0.6f * (float)k / 60.0f, 0.5f);
    panel.setPaint(World::Vox::caveLayerFromM(B, 110.0f), 6.0f, 1.0f);
    for (int k = 0; k <= 60; ++k) panel.paintMap(1, 0.2f + 0.6f * (float)k / 60.0f, 0.5f);
    CHECK(panel.rebakeSelected(), "rebake saves the PNGs and places the cave again");
    const glm::ivec3 st = panel.lastRebakeStats();
    std::printf("    rebaked: %d air piece(s) · %d open texels\n", st.y, st.z);
    CHECK(st.z > 0 && st.y == 1, "the painted gallery has air and is ONE piece");
    // The PNG on disk is what was painted: the corridor centre texel holds 90 m, one far away does not.
    {
        World::Vox::CaveMap c;
        CHECK(World::Vox::caveLoadMap16(def.layers[0].ceiling, c) && c.w == 256, "the ceiling map was saved at its path");
        const float centre = World::Vox::caveLayerToM(B, c.v[(size_t)128 * 256 + 128]), far = World::Vox::caveLayerToM(B, c.v[(size_t)30 * 256 + 128]);
        std::printf("    ceiling on disk: corridor %.2f m · far %.2f m\n", centre, far);
        CHECK(std::fabs(centre - 90.0f) < 0.05f && far > 199.0f, "and it holds the painted corridor (90 m inside, closed outside)");
    }
    w.ensure(w.keyAt(pc));
    const float after = w.density(pc);
    std::printf("    field in the corridor: %+.2f before -> %+.2f after\n", before, after);
    CHECK(after < 0.0f, "after rebaking, the painted corridor is air in the world");
    CHECK(w.density(B.toWorld(glm::vec3(90.0f, 60.0f, 0.5f * B.depthM))) > 0.0f, "CONTROL: 60 m from the corridor it is still rock");

    // A LEGACY cave in the panel: shown as layers, saved as layers, and the scene stops naming the old maps.
    {
        World::Vox::CaveDef old;
        old.name = "old"; old.centerDir = glm::normalize(glm::dvec3(-0.4, 0.8, 0.3));
        old.radiusM = 200.0f; old.depthM = 120.0f; old.mouth = glm::vec3(0.5f, 0.5f, 0.05f);
        old.planta = tmp + "/assets/vox/old_planta.png"; old.perfil = tmp + "/assets/vox/old_perfil.png";
        std::vector<float> fp((size_t)256 * 256, 0.0f), pf((size_t)256 * 128, 0.0f);
        for (int y = 0; y < 256; ++y) for (int x = 0; x < 256; ++x) if (std::abs(y - 128) <= 6 && x > 50 && x < 200) fp[(size_t)y * 256 + x] = 1.0f;
        for (int y = 50; y < 70; ++y) for (int x = 0; x < 256; ++x) pf[(size_t)y * 256 + x] = 1.0f;
        World::Terrain::BakeUtil::savePNGGray(old.planta, 256, 256, fp);
        World::Terrain::BakeUtil::savePNGGray(old.perfil, 256, 128, pf);
        CHECK(w.placeCave(old), "legacy cave placed");
        panel.selectCave(1);
        const int maps = panel.mapCount();
        panel.paintMap(0, 0.01f, 0.01f);   // any edit enables the rebake
        CHECK(maps >= 2 && panel.rebakeSelected(), "the legacy cave opens as layers and rebakes");
        const World::Vox::CaveDef& saved = w.caveDefs().back();
        std::printf("    legacy cave -> %d map(s) in the panel · saved with %zu layer(s) · planta '%s'\n", maps, saved.layers.size(), saved.planta.c_str());
        CHECK(saved.name == "old" && (int)saved.layers.size() * 2 == maps && saved.planta.empty() && saved.perfil.empty(),
              "saved as layers, without the legacy paths");
    }
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------------------- TEST: rayo rasante sobre una cresta
// El pincel del editor lanza el rayo desde donde esté la cámara: a menudo casi paralelo al suelo.
// Un paso fijo de 2 m se saltaba una cresta con menos de 2 m de roca a lo largo del rayo y pegaba
// en la ladera de detrás ("no prioriza la parte más cercana"). El paso adaptativo baja a 25 cm
// junto a la superficie. Contraprueba: el marchador de paso fijo, reproducido aquí, la pierde.
void test_vox_raycast_grazing() {
    beginTest("vox: rayo rasante pega en la cresta mas cercana, no en la ladera de detras");
    static glm::dvec3 s_c, s_e1;
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.4, 0.8, 0.2));
    s_c = d; s_e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d));
    // Una loma de 30 m de alto y ~40 m de ancho a lo largo de e1, sobre un llano a 500 m.
    World::Vox::VoxWorld w; w.configure(1u, kR, "", "", [](const glm::dvec3& dir) -> float {
        const double along = glm::dot(dir - s_c, s_e1) * kR;
        return 500.0f + 30.0f * (float)std::exp(-(along * along) / (40.0 * 40.0));
    });
    const glm::dvec3 up = d, e1 = s_e1;
    // Rayo horizontal (tangente en el centro) a 1 cm por debajo de la cresta: roca durante ~1,5 m.
    const glm::dvec3 o = up * (kR + 529.99) - e1 * 300.9;   // 300,9: que las muestras de 2 m NO caigan justo en el eje
    glm::dvec3 hit;
    const bool ok = w.raycast(o, e1, 1000.0, hit);
    const double along = ok ? glm::dot(hit - up * kR, e1) : 1e9;
    std::printf("    cresta: impacto %s en along = %+.2f m (la cresta esta en 0, la ladera de detras en +)\n", ok ? "si" : "no", along);
    CHECK(ok, "el rayo rasante pega");
    CHECK(std::fabs(along) < 1.5, "y pega en la CRESTA (a menos de 1,5 m del eje), no detras");
    // CONTRAPRUEBA: paso fijo de 2 m.
    double tHit = -1.0;
    for (double t = 2.0; t <= 1000.0; t += 2.0) if (w.density(o + e1 * t) >= 0.0f) { tHit = t; break; }
    const double alongFijo = tHit > 0 ? tHit - 300.9 : 1e9;
    std::printf("    CONTRAPRUEBA paso fijo 2 m: %s (along %+.2f)\n", tHit > 0 ? "pega" : "no pega", alongFijo);
    CHECK(tHit < 0 || std::fabs(alongFijo) > 1.5, "el paso fijo se salta la cresta o pega fuera de ella");
}

// ---------------------------------------------- TEST: los TIPOS de pincel
// Allanar, subir, bajar, túnel (cápsula) y suavizar, cada uno con su contraprueba y con la costura
// medida después (el suavizado no toca los nodos del borde del chunk para que dos vecinos sigan
// diciendo lo mismo en su cara común).
void test_vox_brush_ops() {
    beginTest("vox: tipos de pincel (allanar, subir, bajar, tunel, suavizar)");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_ops").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    static glm::dvec3 s_c, s_e1;
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.6, 0.5, 0.6));
    s_c = d; s_e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d));
    // Ladera: 30 cm por metro a lo largo de e1.
    World::Vox::VoxWorld w; w.configure(2u, kR, tmp + "/bakes", "", [](const glm::dvec3& dir) -> float {
        return 500.0f + 0.3f * (float)(glm::dot(dir - s_c, s_e1) * kR);
    });
    w.setSynchronousBake(true);
    const glm::dvec3 up = d, e1 = s_e1, e2 = glm::cross(up, e1);
    auto at = [&](double along, double across, double h) { return up * (kR + h) + e1 * along + e2 * across; };
    auto dens = [&](const glm::dvec3& p) { w.ensure(w.keyAt(p)); return w.density(p); };

    // (1) ALLANAR en el centro (cota 500) con radio 20 y borde duro.
    {
        World::Vox::VoxWorld::Brush b; b.shape = World::Vox::VoxWorld::Brush::Shape::Cylinder; b.radiusM = 20.0f; b.halfM = 20.0f; b.op = World::Vox::VoxWorld::Brush::Op::Flatten; b.hardness = 1.0f;
        const float antesAlto = dens(at(15, 0, 502.0)), antesBajo = dens(at(-15, 0, 498.0));
        w.stroke(at(0, 0, 500.0), b);
        const float alto = dens(at(15, 0, 502.0)), bajo = dens(at(-15, 0, 498.0)), fuera = dens(at(35, 0, 508.0));
        std::printf("    allanar: ladera alta (15 m, cota 502): %+.2f -> %+.2f · ladera baja (-15 m, 498): %+.2f -> %+.2f · fuera (35 m, 508) %+.2f\n",
                    antesAlto, alto, antesBajo, bajo, fuera);
        CHECK(antesAlto > 0.0f && alto < 0.0f, "por encima del plano la ladera alta pasa a AIRE");
        CHECK(antesBajo < 0.0f && bajo > 0.0f, "por debajo del plano la ladera baja pasa a ROCA");
        CHECK(fuera > 0.0f, "CONTRAPRUEBA: fuera de la huella la ladera sigue (roca bajo su cota)");
        w.undo();
    }
    // (2) SUBIR 8 m y BAJAR 6 m, en el llano (along = 0 → cota 500).
    {
        World::Vox::VoxWorld::Brush b; b.shape = World::Vox::VoxWorld::Brush::Shape::Cylinder; b.radiusM = 20.0f; b.halfM = 20.0f; b.op = World::Vox::VoxWorld::Brush::Op::Raise; b.amountM = 8.0f; b.hardness = 1.0f;
        w.stroke(at(0, 0, 500.0), b);
        const float dentro = dens(at(0, 5, 504.0)), encima = dens(at(0, 5, 512.0)), lado = dens(at(0, 30, 504.0));
        std::printf("    subir 8 m: a +4 m %+.2f · a +12 m %+.2f · fuera de la huella a +4 m %+.2f\n", dentro, encima, lado);
        CHECK(dentro > 0.0f && encima < 0.0f, "subir pone roca hasta +8 m y no mas");
        CHECK(lado < 0.0f, "CONTRAPRUEBA: fuera de la huella sigue el aire");
        w.undo();
        b.op = World::Vox::VoxWorld::Brush::Op::Lower; b.amountM = 6.0f;
        w.stroke(at(0, 0, 500.0), b);
        const float hueco = dens(at(0, 5, 497.0)), suelo = dens(at(0, 5, 491.0)), ladoB = dens(at(0, 30, 497.0));
        std::printf("    bajar 6 m: a -3 m %+.2f · a -9 m %+.2f · fuera de la huella a -3 m %+.2f\n", hueco, suelo, ladoB);
        CHECK(hueco < 0.0f && suelo > 0.0f, "bajar abre hasta -6 m y no mas");
        CHECK(ladoB > 0.0f, "CONTRAPRUEBA: fuera de la huella sigue la roca");
        w.undo();
    }
    // (3) TÚNEL: cápsula entre dos puntos a 30 m bajo el suelo, 60 m de largo, radio 5.
    {
        const glm::dvec3 A = at(-30, 0, 470.0), B = at(30, 0, 470.0);
        World::Vox::VoxWorld::Brush b; b.shape = World::Vox::VoxWorld::Brush::Shape::Capsule; b.radiusM = 5.0f; b.op = World::Vox::VoxWorld::Brush::Op::Remove; b.capsuleEnd = B;
        w.stroke(A, b);
        const float medio = dens(at(0, 0, 470.0)), lado = dens(at(0, 12, 470.0)), extremo = dens(at(28, 0, 470.0));
        std::printf("    tunel A->B: en medio %+.2f · a 12 m de lado %+.2f · junto a B %+.2f\n", medio, lado, extremo);
        CHECK(medio < 0.0f && extremo < 0.0f, "la capsula abre todo el segmento");
        CHECK(lado > 0.0f, "y no de lado");
        w.undo();
        w.stroke(A, 5.0f, true);   // CONTRAPRUEBA: una esfera en A no llega al medio
        CHECK(dens(at(0, 0, 470.0)) > 0.0f, "CONTRAPRUEBA: una esfera en A deja el medio en roca");
        w.undo();
    }
    // (4) SUAVIZAR: un agujero de caja (aristas duras) a caballo de dos chunks; la rugosidad (suma de
    //     |laplaciano| del canal) baja, y la costura entre los dos chunks sigue exacta.
    {
        // Centro justo en una cara de chunk: el nodo N de un chunk en +u.
        w.ensure(w.keyAt(at(0, 0, 470.0)));
        const World::Vox::VoxChunk* c0 = w.get(w.keyAt(at(0, 0, 470.0)));
        const glm::dvec3 seam = c0->worldOfGrid((double)(World::Vox::kVoxN - 1), 15.0, 15.0);
        World::Vox::VoxWorld::Brush box; box.shape = World::Vox::VoxWorld::Brush::Shape::Box; box.radiusM = 12.0f; box.halfM = 12.0f; box.op = World::Vox::VoxWorld::Brush::Op::Remove;
        w.stroke(seam, box);
        auto rugosidad = [&]() {
            double sum = 0.0; int n = 0;
            const glm::dvec3 su = glm::normalize(seam);
            const glm::dvec3 rf = (std::fabs(su.y) < 0.99) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
            const glm::dvec3 t1 = glm::normalize(glm::cross(rf, su)), t2 = glm::cross(su, t1);
            for (double x = -24; x <= 24; x += 4) for (double y = -24; y <= 24; y += 4) for (double h = -24; h <= 24; h += 4) {
                const glm::dvec3 p = seam + t1 * x + t2 * y + su * h;
                const float c = w.density(p);
                const float l = w.density(p + t1 * 4.0) + w.density(p - t1 * 4.0) + w.density(p + t2 * 4.0) + w.density(p - t2 * 4.0)
                              + w.density(p + su * 4.0) + w.density(p - su * 4.0) - 6.0f * c;
                sum += std::fabs(l); ++n;
            }
            return sum / n;
        };
        const double antes = rugosidad();
        World::Vox::VoxWorld::Brush sm; sm.shape = World::Vox::VoxWorld::Brush::Shape::Sphere; sm.radiusM = 30.0f; sm.op = World::Vox::VoxWorld::Brush::Op::Smooth; sm.amountM = 1.0f; sm.hardness = 1.0f;
        for (int i = 0; i < 3; ++i) w.stroke(seam, sm);
        const double despues = rugosidad();
        int faces = 0; const float costura = w.seamMismatch(&faces);
        std::printf("    suavizar: rugosidad %.3f -> %.3f (3 pasadas) · costura peor %.4f m en %d caras\n", antes, despues, costura, faces);
        CHECK(despues < antes * 0.8, "suavizar baja la rugosidad al menos un 20 %");
        CHECK(faces > 0 && costura < 1e-4f, "y la costura entre los dos chunks sigue exacta");
        for (int i = 0; i < 4; ++i) w.undo();
    }
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------------------- TEST: esculpir (pinceles de Blender)
// Desplazamiento ± de la superficie con curva de caída, huella hexagonal y patrón de olas.
void test_vox_sculpt() {
    beginTest("vox: esculpir — olas +/-, huella hexagonal, curva de caida");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_sculpt").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    World::Vox::VoxWorld w; w.configure(3u, kR, tmp + "/bakes", "", [](const glm::dvec3&) { return 500.0f; });
    w.setSynchronousBake(true);
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.2, 0.7, 0.6));
    const glm::dvec3 ref = (std::fabs(up.y) < 0.99) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 e1 = glm::normalize(glm::cross(ref, up)), e2 = glm::cross(up, e1);
    auto at = [&](double x, double y, double h) { return up * (kR + h) + e1 * x + e2 * y; };
    auto dens = [&](const glm::dvec3& p) { w.ensure(w.keyAt(p)); return w.density(p); };
    const glm::dvec3 c = at(0, 0, 500.0);

    // (1) OLAS ±: patrón de paso 16 m, amplitud 5 m, caída constante, radio 40.
    {
        World::Vox::VoxWorld::Brush b; b.op = World::Vox::VoxWorld::Brush::Op::Sculpt; b.radiusM = 40.0f; b.amountM = 5.0f;
        b.falloff = World::Vox::VoxWorld::Brush::Falloff::FConstant; b.pattern = World::Vox::VoxWorld::Brush::Pattern::PWaves; b.patternM = 16.0f; b.hardness = 1.0f;
        w.stroke(c, b);
        const float cresta = dens(at(4, 0, 502.5)), valle = dens(at(12, 0, 497.5)), crestaAlta = dens(at(4, 0, 507.0)), valleBajo = dens(at(12, 0, 493.0));
        std::printf("    olas: cresta (x=4) a +2,5 m %+.2f · a +7 m %+.2f · valle (x=12) a -2,5 m %+.2f · a -7 m %+.2f\n", cresta, crestaAlta, valle, valleBajo);
        CHECK(cresta > 0.0f && crestaAlta < 0.0f, "en la cresta el suelo sube ~5 m (roca a +2,5, aire a +7)");
        CHECK(valle < 0.0f && valleBajo > 0.0f, "en el valle baja ~5 m (aire a -2,5, roca a -7)");
        CHECK(dens(at(60, 0, 502.5)) < 0.0f, "CONTRAPRUEBA: fuera del radio, sin olas");
        w.undo();
        CHECK(dens(at(4, 0, 502.5)) < 0.0f, "deshacer devuelve el llano");
    }
    // (2) HEXÁGONO: radio 60 (apotema 52). A 57 m en dirección de una ARISTA queda fuera; a 50 m
    //     hacia un VÉRTICE, dentro. (El círculo coge los dos.) Radio grande y +12 m para que la
    //     trilineal de 4 m no mezcle un vóxel de fuera con el punto medido (medido con r=30: a 2 m
    //     del borde el vecino de fuera dominaba y salía −2,76).
    {
        World::Vox::VoxWorld::Brush b; b.op = World::Vox::VoxWorld::Brush::Op::Sculpt; b.radiusM = 60.0f; b.amountM = 12.0f;
        b.falloff = World::Vox::VoxWorld::Brush::Falloff::FConstant; b.sides = 6; b.hardness = 1.0f;
        w.stroke(c, b);
        const double a30 = glm::radians(30.0);
        const float arista = dens(at(57, 0, 503.0)), vertice = dens(at(50 * std::cos(a30), 50 * std::sin(a30), 503.0)), centro = dens(at(0, 0, 503.0));
        std::printf("    hexagono r=60: centro %+.2f · a 57 m hacia una arista %+.2f · a 50 m hacia un vertice %+.2f\n", centro, arista, vertice);
        CHECK(centro > 0.0f && vertice > 0.0f, "dentro del hexagono el suelo ha subido");
        CHECK(arista < 0.0f, "y fuera de la arista (pero dentro del circulo) no: la huella ES hexagonal");
        w.undo();
        b.sides = 0; w.stroke(c, b);
        const float circulo = dens(at(57, 0, 503.0));
        std::printf("    circulo r=60: a 57 m %+.2f\n", circulo);
        CHECK(circulo > 0.0f, "CONTRAPRUEBA: con huella circular ese punto si sube");
        w.undo();
    }
    // (3) CAÍDA: con caída lineal y +8 m, el centro sube ~8 y a medio radio ~4.
    {
        World::Vox::VoxWorld::Brush b; b.op = World::Vox::VoxWorld::Brush::Op::Sculpt; b.radiusM = 40.0f; b.amountM = 8.0f; b.falloff = World::Vox::VoxWorld::Brush::Falloff::FLinear; b.hardness = 1.0f;
        w.stroke(c, b);
        const float c6 = dens(at(0, 0, 506.0)), c10 = dens(at(0, 0, 510.0)), m2 = dens(at(20, 0, 502.0)), m6 = dens(at(20, 0, 506.0));
        std::printf("    caida lineal +8 m: centro a +6 %+.2f, a +10 %+.2f · medio radio a +2 %+.2f, a +6 %+.2f\n", c6, c10, m2, m6);
        CHECK(c6 > 0.0f && c10 < 0.0f, "en el centro sube ~8 m");
        CHECK(m2 > 0.0f && m6 < 0.0f, "a medio radio, ~4 m");
        w.undo();
    }
    std::filesystem::remove_all(tmp, ec);
}

// ── EL REMALLADO BARATO NO CAMBIA LA MALLA ──────────────────────────────────────────────────────
// Un cráter en campo abierto remalla ~4 chunks y cada uno costaba 3-4,5 ms (medido en el juego):
// surface nets creaba un vértice por CADA celda que cruza el campo, también las del suelo, que no
// emiten quad (1 245 vértices para 6 triángulos) y aun así pagaban normal y faldón. La huella de
// abajo es la sopa de triángulos (posiciones y normales, sin orden): la de antes de optimizar se
// imprime y se compara a mano; lo permanente es que no quede ningún vértice suelto.
void test_vox_mesh_lean() {
    beginTest("vox: la malla no lleva vertices sueltos (y el remallado es el mismo)");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_lean").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::VoxWorld w;
    World::Vox::caveSetAutoProbability(0.0f);
    // Relieve con pendiente y ondas: celdas de suelo a todas las alturas del chunk.
    w.configure(77u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3& d) {
        return (float)(20.0 + 15.0 * std::sin(d.x * 4000.0) * std::cos(d.z * 3000.0) + 9000.0 * (d.y - 0.8));
    });
    w.setSynchronousBake(true);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    auto surf = [&](const glm::dvec3& dir) { return glm::normalize(dir) * (kR + (double)w.elevAt(glm::normalize(dir))); };
    const glm::dvec3 up = d, e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), up)), e2 = glm::cross(up, e1);
    w.stroke(surf(d) - up * 4.0, 8.0f, true);                                  // cráter
    w.stroke(surf(d + e1 * 6e-6) - up * 2.0, 5.0f, true);                      // otro, solapado
    w.stroke(surf(d + e2 * 8e-6) + up * 3.0, 6.0f, false);                     // un montón encima
    w.stroke(surf(d - e1 * 9e-6) - up * 30.0, 10.0f, true);                    // una bolsa enterrada

    uint64_t huella = 1469598103934665603ull;
    size_t verts = 0, usados = 0, tris = 0;
    std::vector<World::Vox::VoxKey> keys = w.loadedKeys();
    std::sort(keys.begin(), keys.end(), [](const World::Vox::VoxKey& a, const World::Vox::VoxKey& b) {
        return std::tie(a.face, a.i, a.j, a.k) < std::tie(b.face, b.i, b.j, b.k); });
    for (const World::Vox::VoxKey& k : keys) {
        World::Vox::CaveMesh m;
        w.buildMesh(k, m);
        std::vector<char> ref(m.positions.size(), 0);
        for (unsigned i : m.indices) ref[i] = 1;
        verts += m.positions.size(); tris += m.indices.size() / 3;
        for (char r : ref) usados += r ? 1 : 0;
        // Triángulo = sus tres (posición, normal) en bits, ordenados; la lista de triángulos ordenada.
        std::vector<std::array<uint32_t, 18>> sopa;
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            std::array<std::array<uint32_t, 6>, 3> v{};
            for (int c = 0; c < 3; ++c) {
                const glm::vec3 p = m.positions[m.indices[t + c]], n = m.normals[m.indices[t + c]];
                const float fs[6] = { p.x, p.y, p.z, n.x, n.y, n.z };
                std::memcpy(v[c].data(), fs, sizeof(fs));
            }
            std::sort(v.begin(), v.end());
            std::array<uint32_t, 18> tri{};
            for (int c = 0; c < 3; ++c) std::copy(v[c].begin(), v[c].end(), tri.begin() + c * 6);
            sopa.push_back(tri);
        }
        std::sort(sopa.begin(), sopa.end());
        for (const auto& tri : sopa) for (uint32_t b : tri) huella = (huella ^ b) * 1099511628211ull;
    }
    std::printf("    %zu chunks · %zu triangulos · %zu vertices (%zu usados) · huella %016llx\n",
                keys.size(), tris, verts, usados, (unsigned long long)huella);
    CHECK(tris > 100, "hay malla que comparar (crater, monton y bolsa)");
    CHECK(usados == verts, "ningun vertice sin triangulo (el suelo no se malla ni se paga)");
    std::filesystem::remove_all(tmp, ec);
}

// ── EL HOYO CRECE CON EL RADIO ──────────────────────────────────────────────────────────────────
// Lo que el suelo recorta (`surfaceCut > 0,5`) medido en área, para radios de 1 a 12 m sobre un
// suelo plano: dice cuánto cuantiza la rejilla del vóxel (4 m) el tamaño del hoyo.
void test_vox_crater_scale() {
    beginTest("vox: el hoyo que se ve crece con el radio del trazo");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_crater").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    const glm::dvec3 e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d)), e2 = glm::cross(d, e1);
    const float radios[] = { 1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 12.0f };
    double prev = -1.0; bool crece = true;
    std::vector<double> diam;
    for (float r : radios) {
        World::Vox::VoxWorld w;
        World::Vox::caveSetAutoProbability(0.0f);
        w.configure(5u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 10.0f; });
        w.setSynchronousBake(true);
        // Como `editTerrain` al picar: centro medio radio bajo el punto del suelo.
        const glm::dvec3 suelo = d * (kR + 10.0);
        w.stroke(suelo - d * (0.5 * r), r, true);
        int abiertos = 0; const double paso = 0.25; const int nn = 80;
        for (int j = -nn; j <= nn; ++j)
            for (int i = -nn; i <= nn; ++i)
                if (w.surfaceCut(glm::normalize(suelo + e1 * (i * paso) + e2 * (j * paso))) > 0.5f) ++abiertos;
        const double area = abiertos * paso * paso, dm = 2.0 * std::sqrt(area / 3.14159265);
        diam.push_back(dm);
        std::printf("    r = %4.1f m -> hoyo %6.1f m2 (diametro equivalente %5.2f m, pedido %5.2f)\n", r, area, dm, 2.0 * std::sqrt(r * r - 0.25 * r * r));
        if (dm < prev) crece = false;
        prev = dm;
    }
    CHECK(crece, "el hoyo no encoge al subir el radio");
    std::filesystem::remove_all(tmp, ec);
}

// ── THE FIELD WITHOUT THE GRID ──────────────────────────────────────────────────────────────────
// `fieldAt` evaluates the baked part and the strokes AT the point. Two claims, each with its control:
//   (1) at the NODES it equals the grid (same definition, not a similar one) — and a smooth stroke,
//       which is not a shape, DOES tell them apart: the comparison sees differences;
//   (2) between nodes it is fine: a 10 cm stroke opens a ~10 cm hole where the 4 m grid opens
//       nothing (the control is the same measurement with `density`).
void test_vox_field_fine() {
    beginTest("vox: field without the grid - equal at the nodes, decimetre holes between them");
    using Brush = World::Vox::VoxWorld::Brush;
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_fine").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    const glm::dvec3 e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d)), e2 = glm::cross(d, e1);

    // (1) PARITY AT THE NODES, with every operation that is a shape.
    {
        World::Vox::VoxWorld w;
        World::Vox::caveSetAutoProbability(0.0f);
        w.configure(77u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3& p) {
            return (float)(20.0 + 15.0 * std::sin(p.x * 4000.0) * std::cos(p.z * 3000.0)); });
        w.setSynchronousBake(true);
        auto surf = [&](const glm::dvec3& dir) { const glm::dvec3 u = glm::normalize(dir); return u * (kR + (double)w.elevAt(u)); };
        auto put = [&](const glm::dvec3& at, Brush b) { w.stroke(at, b); };
        Brush b;
        b.shape = Brush::Shape::Sphere;   b.op = Brush::Op::Remove; b.radiusM = 9.0f;  put(surf(d) - d * 4.0, b);
        b.shape = Brush::Shape::Sphere;   b.op = Brush::Op::Add;    b.radiusM = 5.0f;  put(surf(d + e1 * 2e-6) + d * 2.0, b);
        b.shape = Brush::Shape::Cylinder; b.op = Brush::Op::Remove; b.radiusM = 3.0f; b.halfM = 12.0f; put(surf(d + e2 * 3e-6), b);
        b.shape = Brush::Shape::Box;      b.op = Brush::Op::Add;    b.radiusM = 4.0f; b.halfM = 2.0f;  put(surf(d - e2 * 4e-6) + d * 1.0, b);
        b.shape = Brush::Shape::Capsule;  b.op = Brush::Op::Remove; b.radiusM = 2.5f; b.capsuleEnd = surf(d - e1 * 6e-6) - d * 6.0; put(surf(d - e1 * 2e-6) - d * 3.0, b);
        b = Brush{}; b.op = Brush::Op::Raise;   b.radiusM = 10.0f; b.amountM = 3.0f; put(surf(d + e1 * 7e-6), b);
        b = Brush{}; b.op = Brush::Op::Lower;   b.radiusM = 8.0f;  b.amountM = 2.0f; put(surf(d + e2 * 7e-6), b);
        b = Brush{}; b.op = Brush::Op::Flatten; b.radiusM = 12.0f; put(surf(d - e2 * 9e-6) + d * 1.5, b);
        b = Brush{}; b.op = Brush::Op::Sculpt;  b.radiusM = 14.0f; b.amountM = 3.0f; b.pattern = Brush::Pattern::PWaves; b.patternM = 6.0f; put(surf(d + e1 * 1e-5), b);

        // A node on the face two chunks share is ONE point with two copies; the field (and
        // `density`) answers it with the OWNER chunk (`keyAt`). Compare against that one; the copies
        // the owner never reads are counted apart (that is the grid's seam, not the fine field's).
        size_t foreign = 0, foreignSign = 0; float worstForeign = 0.0f;
        auto compare = [&](size_t& nodes, size_t& touched) {
            float worst = 0.0f; nodes = 0; touched = 0; foreign = 0; foreignSign = 0; worstForeign = 0.0f;
            for (const World::Vox::VoxKey& k : w.loadedKeys()) {
                const World::Vox::VoxChunk* c = w.get(k);
                if (!c) continue;
                for (int z = 0; z < World::Vox::kVoxN; ++z)
                    for (int y = 0; y < World::Vox::kVoxN; ++y)
                        for (int x = 0; x < World::Vox::kVoxN; ++x) {
                            const glm::dvec3 p = c->worldOfGrid(x, y, z);
                            const float t = w.terrainDensity(p);
                            const float grid = std::max(std::min(c->cutAt(x, y, z), t), c->addedAt(x, y, z));
                            const float fine = w.fieldAt(p);
                            if (!(w.keyAt(p) == k)) {
                                ++foreign;
                                if ((fine < 0.0f) != (grid < 0.0f)) ++foreignSign;
                                worstForeign = std::max(worstForeign, std::fabs(fine - grid));
                                continue;
                            }
                            worst = std::max(worst, std::fabs(fine - grid));
                            ++nodes;
                            if (grid != std::max(std::min(World::Vox::kVoxRockM, t), -World::Vox::kVoxRockM)) ++touched;
                        }
            }
            return worst;
        };
        size_t nodes = 0, touched = 0;
        const float worst = compare(nodes, touched);
        std::printf("    owned nodes: %zu (%zu touched by the 9 strokes) · worst |fine - grid| = %.6f m\n", nodes, touched, worst);
        std::printf("    foreign copies on shared faces: %zu · worst difference with the owner %.3f m · sign flipped %zu (grid seam)\n",
                    foreign, worstForeign, foreignSign);
        CHECK(touched > 1000, "the strokes really touch nodes (otherwise comparing measures nothing)");
        CHECK(worst < 1e-4f, "at the nodes, the fine field IS the grid field");
        CHECK(foreignSign == 0, "the grid seam only differs far from the walls (never in sign)");

        Brush sm; sm.op = Brush::Op::Smooth; sm.radiusM = 20.0f; sm.amountM = 1.0f; sm.hardness = 1.0f;
        w.stroke(surf(d), sm);
        const float worstSmooth = compare(nodes, touched);
        std::printf("    CONTROL with a smooth stroke: worst |fine - grid| = %.3f m\n", worstSmooth);
        CHECK(worstSmooth > 0.05f, "CONTROL: smooth (a neighbour average) separates both fields and the comparison sees it");
    }

    // (2) DECIMETRE HOLES. The pick stroke: centre half a radius below the ground. 2 cm below the
    // ground the hole is a disc of radius sqrt(r^2 - (r/2 - 0.02)^2).
    {
        const float radii[] = { 0.05f, 0.1f, 0.2f, 0.3f, 0.5f, 1.0f, 2.0f };
        float worstRel = 0.0f; bool gridNothing = true;
        for (float r : radii) {
            World::Vox::VoxWorld w;
            World::Vox::caveSetAutoProbability(0.0f);
            w.configure(5u, kR, tmp + "/bakes2", tmp + "/save2", [](const glm::dvec3&) { return 10.0f; });
            w.setSynchronousBake(true);
            const glm::dvec3 ground = d * (kR + 10.0);
            w.stroke(ground - d * (0.5 * r), r, true);
            const double step = r / 40.0, depth = 0.02; const int nn = 70;
            int fine = 0, grid = 0;
            for (int j = -nn; j <= nn; ++j)
                for (int i = -nn; i <= nn; ++i) {
                    const glm::dvec3 p = glm::normalize(ground + e1 * (i * step) + e2 * (j * step)) * (kR + 10.0 - depth);
                    if (w.fieldAt(p) < 0.0f) ++fine;
                    if (w.density(p) < 0.0f) ++grid;
                }
            const double dFine = 2.0 * std::sqrt(fine * step * step / 3.14159265);
            const double dGrid = 2.0 * std::sqrt(grid * step * step / 3.14159265);
            const double h = 0.5 * r - depth, expected = 2.0 * std::sqrt(std::max(0.0, (double)r * r - h * h));
            const float rel = (float)std::fabs(dFine - expected) / (float)expected;
            worstRel = std::max(worstRel, rel);
            if (grid > 0) gridNothing = false;
            std::printf("    r = %5.2f m -> fine hole %6.3f m (expected %6.3f, %+.1f %%) · grid %6.3f m\n",
                        r, dFine, expected, 100.0 * (dFine - expected) / expected, dGrid);
        }
        CHECK(worstRel < 0.03f, "the fine hole measures what was asked (< 3 %) from 5 cm to 2 m");
        CHECK(gridNothing, "CONTROL: the 4 m grid opens none of those holes");
    }
    std::filesystem::remove_all(tmp, ec);
}

// ── FINE BRICKS ─────────────────────────────────────────────────────────────────────────────────
// `buildFineMesh` meshes one coarse cell subdivided S times from the analytic field. Measured:
//   (1) a 15 cm pick has walls in the fine brick and none in the coarse chunk mesh (control);
//   (2) the vertices sit on the field (|f| below one fine cell) and the hole is the size asked;
//   (3) two neighbouring bricks agree on their shared face (control: a different S does not);
//   (4) the fine terrain cut opens the hole (control: the coarse cut does not); and the cost.
void test_vox_fine_mesh() {
    beginTest("vox: fine bricks - decimetre walls, seamless bricks, fine terrain cut");
    using clk = std::chrono::high_resolution_clock;
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_finemesh").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::VoxWorld w;
    World::Vox::caveSetAutoProbability(0.0f);
    w.configure(5u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 10.0f; });
    w.setSynchronousBake(true);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    const glm::dvec3 e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d)), e2 = glm::cross(d, e1);
    const glm::dvec3 ground = d * (kR + 10.0);
    const float r = 0.15f;
    w.stroke(ground - d * (0.5 * r), r, true);
    const World::Vox::VoxKey key = w.keyAt(ground - d * 0.05);
    const World::Vox::VoxChunk* c = w.get(key);
    CHECK(c != nullptr, "the chunk of the pick is loaded");
    if (!c) return;
    const glm::dvec3 g = c->gridOf(ground - d * 0.05);
    const glm::ivec3 cell((int)std::floor(g.x), (int)std::floor(g.y), (int)std::floor(g.z));
    const int S = 32;

    // (1) fine vs coarse
    World::Vox::CaveMesh fine, coarse;
    auto t0 = clk::now();
    w.buildFineMesh(key, cell, S, fine);
    const double fineMs = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    w.buildMesh(key, coarse);
    size_t coarseNear = 0;
    for (const glm::vec3& v : coarse.positions) if (glm::length(coarse.origin + glm::dvec3(v) - ground) < 2.0) ++coarseNear;
    const double cellM = glm::length(c->worldOfGrid(cell.x + 1.0 / S, cell.y, cell.z) - c->worldOfGrid(cell.x, cell.y, cell.z));
    std::printf("    fine brick (S = %d, cell %.3f m): %zu triangles in %.1f ms · coarse chunk: %zu vertices within 2 m of the pick\n",
                S, cellM, fine.triangleCount(), fineMs, coarseNear);
    CHECK(fine.triangleCount() > 20, "the 15 cm pick has walls in the fine brick");
    CHECK(coarseNear == 0, "CONTROL: the 4 m chunk mesh has nothing there");

    // (2) on the field, and the size of the hole
    float worstF = 0.0f; double widest = 0.0;
    for (const glm::vec3& v : fine.positions) {
        const glm::dvec3 p = fine.origin + glm::dvec3(v);
        worstF = std::max(worstF, std::fabs(w.fieldAt(p)));
        const glm::dvec3 rel = p - ground;
        widest = std::max(widest, glm::length(rel - d * glm::dot(rel, d)));
    }
    const double expected = std::sqrt(r * r - 0.25 * r * r);   // the opening radius at the ground
    std::printf("    vertices: worst |field| %.4f m (cell %.3f) · widest wall %.3f m from the axis (opening %.3f m)\n", worstF, cellM, widest, expected);
    CHECK(worstF < cellM, "every vertex is on the field (within one fine cell)");
    CHECK(std::fabs(widest - expected) < cellM, "the wall is as wide as the hole asked for");

    // (3) seam between two neighbouring bricks: a pick on their shared face
    {
        World::Vox::VoxWorld w2;
        w2.configure(5u, kR, tmp + "/bakes3", tmp + "/save3", [](const glm::dvec3&) { return 10.0f; });
        w2.setSynchronousBake(true);
        w2.ensure(key);
        const World::Vox::VoxChunk* c2 = w2.get(key);
        // the face x = cell.x + 1 between bricks `cell` and `cell + x`, at the ground
        const glm::dvec3 onFace = glm::normalize(c2->worldOfGrid(cell.x + 1.0, cell.y + 0.5, cell.z)) * (kR + 10.0);
        w2.stroke(onFace - glm::normalize(onFace) * 0.3, 0.6f, true);
        World::Vox::CaveMesh A, B, Bother;
        w2.buildFineMesh(key, cell, S, A);
        w2.buildFineMesh(key, cell + glm::ivec3(1, 0, 0), S, B);
        w2.buildFineMesh(key, cell + glm::ivec3(1, 0, 0), S - 8, Bother);
        // A vertex one brick builds INSIDE the other's region (its apron cell) must be one the other
        // builds too: that is what closes the seam. Checked both ways. (A vertex in a brick's own
        // last cell, used only by its own quads, need not exist in the neighbour.)
        auto match = [&](const World::Vox::CaveMesh& a, const World::Vox::CaveMesh& b, bool aIsLeft, int& cand, int& matched) {
            cand = matched = 0;
            for (const glm::vec3& v : a.positions) {
                const glm::dvec3 p = a.origin + glm::dvec3(v);
                const double gx = c2->gridOf(p).x - (cell.x + 1.0);   // signed, in coarse cells, from the face
                if (aIsLeft ? (gx <= 1e-6) : (gx >= -1e-6)) continue;  // only vertices in the OTHER brick's region
                ++cand;
                double best = 1e9;
                for (const glm::vec3& u : b.positions) best = std::min(best, glm::length(b.origin + glm::dvec3(u) - p));
                if (best < 1e-3) ++matched;
            }
        };
        int cand = 0, matched = 0, candO = 0, matchedO = 0, cand2 = 0, matched2 = 0;
        match(A, B, true, cand, matched);
        match(B, A, false, cand2, matched2);
        cand += cand2; matched += matched2;
        match(A, Bother, true, candO, matchedO);
        std::printf("    shared face: %d/%d vertices built in the neighbour's region found there (< 1 mm) · CONTROL with S = %d in B: %d/%d\n",
                    matched, cand, S - 8, matchedO, candO);
        CHECK(cand > 10 && matched == cand, "two neighbouring bricks build the same vertices on their face");
        CHECK(matchedO < candO / 2, "CONTROL: with another subdivision they do not (the check can fail)");
    }

    // (4) the fine terrain cut, and the cost of an empty brick
    const float cutIn = w.surfaceCutFine(ground), cutOut = w.surfaceCutFine(ground + e1 * (3.0 * expected));
    const float coarseIn = w.surfaceCut(ground);
    std::printf("    fine cut: centre %.2f · at 3x the radius %.2f · CONTROL coarse cut at the centre %.2f\n", cutIn, cutOut, coarseIn);
    CHECK(cutIn > 0.5f && cutOut < 0.5f, "the fine cut opens the ground in the hole and only there");
    CHECK(coarseIn < 0.5f, "CONTROL: the coarse cut does not open a 15 cm hole");
    // THE WATER BED: the bottom of the pick is 7.5 cm (its centre) + 15 cm (its radius) down.
    {
        const float bed = w.floorDepthM(ground), bedOut = w.floorDepthM(ground + e1 * (3.0 * expected));
        std::printf("    water bed: in the pick %.4f m (bottom at 0.2250) · at 3x the radius %.4f m\n", bed, bedOut);
        CHECK(std::fabs(bed - 0.225f) < 0.005f, "the water bed of a 15 cm pick is its bottom, to 5 mm");
        CHECK(bedOut == 0.0f, "CONTROL: outside the pick the bed is the ground");
    }
    {
        World::Vox::CaveMesh empty;
        auto t1 = clk::now();
        w.buildFineMesh(key, cell + glm::ivec3(0, 0, 6), S, empty);   // 24 m under: all rock
        std::printf("    an all-rock brick: %zu triangles in %.1f ms\n", empty.triangleCount(),
                    std::chrono::duration<double, std::milli>(clk::now() - t1).count());
        CHECK(empty.empty(), "a brick with no wall has no mesh");
        CHECK(!w.fineBrickMayHaveWalls(key, cell + glm::ivec3(0, 0, 6)) && w.fineBrickMayHaveWalls(key, cell),
              "the cheap pre-check skips it, and does NOT skip the brick of the pick (control)");
    }
    (void)e2;
    std::filesystem::remove_all(tmp, ec);
}

// ── CRÁTERES: EL TAMAÑO ES EL PEDIDO ────────────────────────────────────────────────────────────
// El trazo `Crater` no pasa por la rejilla de 4 m: la superficie baja exacto. Lo que se mide es lo
// que pidió Andoni ("todo lo pequeño que quieran", que dependa de la potencia): el diámetro del
// hoyo es proporcional al radio desde 0,5 m, y la profundidad del centro es la pedida.
void test_vox_crater() {
    beginTest("vox: crateres del tamano pedido (de 0,5 a 16 m), sumables, deshacibles y guardados");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_crater2").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.3, 0.8, 0.5));
    const glm::dvec3 e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d)), e2 = glm::cross(d, e1);
    auto flat = [](const glm::dvec3&) { return 10.0f; };
    const glm::dvec3 suelo = d * (kR + 10.0);
    World::Vox::VoxWorld::Brush b; b.op = World::Vox::VoxWorld::Brush::Op::Crater;

    // (1) Diámetro del hoyo (donde baja más del 5 % del hondo) frente al radio: con el perfil
    // (1−s²)² eso es s < 0,881, o sea diámetro = 1,76·r para CUALQUIER r.
    const float radios[] = { 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f };
    double peor = 0.0; bool hondoOk = true;
    for (float r : radios) {
        World::Vox::VoxWorld w; World::Vox::caveSetAutoProbability(0.0f);
        w.configure(5u, kR, tmp + "/bakes", "", flat);
        b.radiusM = r; b.amountM = 0.5f * r;
        w.stroke(suelo, b);
        const double paso = r / 40.0; int dentro = 0;
        for (int j = -50; j <= 50; ++j)
            for (int i = -50; i <= 50; ++i)
                if (w.surfaceDeltaM(suelo + e1 * (i * paso) + e2 * (j * paso)) < -0.05f * b.amountM) ++dentro;
        const double dm = 2.0 * std::sqrt(dentro * paso * paso / 3.14159265);
        const float centro = w.surfaceDeltaM(suelo);
        std::printf("    r = %5.2f m -> hoyo de %6.2f m (esperado %6.2f) · centro %+.3f m (pedido %+.3f)\n",
                    r, dm, 1.762 * r, centro, -b.amountM);
        peor = std::max(peor, std::fabs(dm / (1.762 * r) - 1.0));
        hondoOk = hondoOk && std::fabs(centro + b.amountM) < 1e-3f * std::max(1.0f, b.amountM);
    }
    CHECK(peor < 0.06, "el diametro es proporcional al radio en todo el rango (< 6 %)");
    CHECK(hondoOk, "el centro baja lo pedido");

    // (2) Suma, deshacer, y la superficie del campo (apuntar) cae en el fondo.
    {
        World::Vox::VoxWorld w; World::Vox::caveSetAutoProbability(0.0f);
        w.configure(5u, kR, tmp + "/bakes", tmp + "/save", flat);
        b.radiusM = 3.0f; b.amountM = 1.0f;
        CHECK(w.surfaceDeltaM(suelo) == 0.0f, "contraprueba: sin crateres el suelo no baja");
        w.stroke(suelo, b);
        w.stroke(suelo, b);
        CHECK(std::fabs(w.surfaceDeltaM(suelo) + 2.0f) < 1e-4f, "dos impactos en el mismo sitio ahondan el doble");
        CHECK(w.surfaceDeltaM(suelo + e1 * 3.5) == 0.0f, "fuera del radio no cambia nada");
        glm::dvec3 hit;
        CHECK(w.raycast(suelo + d * 20.0, -d, 60.0, hit) && std::fabs(glm::length(hit) - (kR + 8.0)) < 0.02,
              "un rayo contra el campo cae en el fondo del hoyo (2 m bajo el suelo)");
        w.saveEdits();
        World::Vox::VoxWorld w2; w2.configure(5u, kR, tmp + "/bakes", tmp + "/save", flat);
        w2.ensure(w2.keyAt(suelo));
        CHECK(std::fabs(w2.surfaceDeltaM(suelo) + 2.0f) < 1e-4f, "guardado y recargado: el mismo hoyo");
        w.undo();
        CHECK(std::fabs(w.surfaceDeltaM(suelo) + 1.0f) < 1e-4f, "deshacer quita uno");
        w.undo();
        CHECK(w.surfaceDeltaM(suelo) == 0.0f, "deshacer el otro deja el suelo como estaba");
    }
    std::filesystem::remove_all(tmp, ec);
}

/**
 * @brief LA RED DE SEGURIDAD DEL JUGADOR BAJO EL TECHO DE UNA CUEVA (Andoni lo vio en el juego).
 *
 * El jugador tiene una red: si su cuerpo queda por debajo de la cota del heightfield, se ha hundido
 * entre los triángulos de la malla de colisión y se le sube a la superficie. La única excepción era
 * la BOCA (`surfaceCut`): bajo el TECHO de la cueva la superficie no está recortada, así que en cuanto
 * se pasaba de la boca la red devolvía al jugador arriba. Ahora la excepción es "estás en espacio
 * EXCAVADO" (`caveDensity < 0`, lo que consulta `TerrainSampler::inCarvedAirAt`).
 *
 * Lo que se demuestra:
 *   · EL FALLO: hay galería (espacio excavado bajo la cota) con la superficie INTACTA encima, donde
 *     la excepción vieja (`surfaceCut`) no protegía. La nueva protege por definición todo lo excavado.
 *   · CONTRAPRUEBA, con roca elegida aparte (la vertical opuesta, lejos de la cueva): ahí la excepción
 *     nueva no salta, así que la red sigue subiendo a quien se hunda de verdad.
 * ⚠️ Prueba el PREDICADO, no `Player.cpp` (el jugador vive en el juego y necesita la escena entera).
 */
void test_vox_cave_roof_net() {
    beginTest("vox: bajo el techo de una cueva la red de seguridad del jugador no debe subirlo");

    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_roof").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    World::Vox::VoxWorld w;
    w.configure(99u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; });
    w.setSynchronousBake(true);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.2, 0.9, -0.4));
    CHECK(w.placeCave(d), "cueva colocada");
    const auto boxes = w.placedCaveBoxes();
    if (boxes.empty()) return;
    const World::Vox::CaveBox& b = boxes[0];
    const glm::dvec3 mouth = World::Vox::caveEntranceDir(b);

    // Puntos de GALERÍA (espacio excavado bajo la cota del heightfield), estén donde estén. Para cada
    // uno se mira si la excepción de ANTES (superficie recortada encima: la boca) lo habría protegido.
    int galeria = 0, conTechoIntacto = 0;
    for (int j = -6; j <= 6; ++j)
        for (int i = -6; i <= 6; ++i) {
            const glm::vec3 l((float)i / 6.0f * b.radiusM * 0.9f, (float)j / 6.0f * b.radiusM * 0.9f, 0.0f);
            const glm::dvec3 dir = glm::normalize(b.toWorld(l));
            const double top = kR + 500.0;
            for (int dk = -3; dk <= 0; ++dk) { World::Vox::VoxKey k = w.keyAt(dir * top); k.k += dk; w.ensure(k); }
            const bool bocaEncima = w.surfaceCut(dir) > 0.5f;
            for (double z = 8.0; z < (double)b.depthM; z += 4.0) {
                if (w.caveDensity(dir * (top - z)) >= 0.0f) continue;   // no es galería
                ++galeria;
                if (!bocaEncima) ++conTechoIntacto;   // aquí la red de ANTES subía al jugador
            }
        }
    // CONTRAPRUEBA, con roca elegida APARTE: la vertical opuesta, lejos de la cueva, a las mismas cotas.
    int roca = 0, rocaComoExcavada = 0;
    for (double z = 8.0; z < (double)b.depthM; z += 4.0) {
        const glm::dvec3 p = -d * (kR + 500.0 - z);
        w.ensure(w.keyAt(p));
        ++roca;
        if (w.caveDensity(p) < 0.0f) ++rocaComoExcavada;
    }
    std::printf("    galeria: %d puntos bajo la cota · %d con el techo intacto encima (la red de antes los subia)"
                " · roca lejos de la cueva: %d puntos, %d tomados por excavados\n",
                galeria, conTechoIntacto, roca, rocaComoExcavada);
    CHECK(conTechoIntacto > 20,
          "el fallo existe: hay galeria bajo un techo INTACTO, donde la excepcion de la boca no protegia");
    CHECK(roca > 20 && rocaComoExcavada == 0,
          "CONTRAPRUEBA: en roca maciza bajo la superficie la excepcion nueva no salta: la red sigue sacando a quien se hunda");
    std::filesystem::remove_all(tmp, ec);
}

/// `groundVersion` (perf 16-12): streaming ALL-ROCK chunks in and out must not say "the ground changed" —
/// with `version` it relaunched the near collision ring and the prop re-scatter on every chunk loaded while
/// moving, and `TerrainPads::apply` inside their sampling took ~49 % of the CPU. What does change the surface
/// (a stroke, unloading or reloading an edited chunk) must still move it.
void test_vox_ground_version() {
    beginTest("vox: groundVersion ignora el streaming de roca maciza y sigue viendo los cambios de suelo");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_groundver").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    World::Vox::VoxWorld w; w.configure(7u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 300.0f; });
    w.setSynchronousBake(true);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.2, 0.7, 0.6));
    const glm::dvec3 surf = d * (kR + 300.0 - 5.0);    // just under the ground: a 12 m sphere here opens it

    // Ground seen from outside, on a grid over the area (what the rings and the scatter read).
    const glm::dvec3 ref = (std::fabs(d.y) < 0.99) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 e1 = glm::normalize(glm::cross(ref, d)), e2 = glm::cross(d, e1);
    auto cuts = [&] {
        std::vector<float> v;
        for (int y = -20; y <= 20; ++y)
            for (int x = -20; x <= 20; ++x) v.push_back(w.surfaceCut(glm::normalize(d + (e1 * (x * 20.0) + e2 * (y * 20.0)) / kR)));
        return v;
    };
    const std::vector<float> before = cuts();

    // (1) Streaming rock: load a patch of chunks around and under the area, then unload them all.
    const uint64_t g0 = w.groundVersion(), v0 = w.version();
    int loaded = 0;
    for (int y = -3; y <= 3; ++y)
        for (int x = -3; x <= 3; ++x) {
            const glm::dvec3 p = glm::normalize(d + (e1 * (x * 128.0) + e2 * (y * 128.0)) / kR) * (kR + 300.0 - 20.0);
            World::Vox::VoxKey k = w.keyAt(p);
            for (int dk = -2; dk <= 0; ++dk) { World::Vox::VoxKey kk = k; kk.k += dk; w.ensure(kk); ++loaded; }
        }
    const uint64_t vLoaded = w.version(), gLoaded = w.groundVersion();
    const std::vector<float> withRock = cuts();
    w.unloadFar(-d, 1.0);   // the antipode: everything loaded is "far"
    const uint64_t gUnloaded = w.groundVersion();
    std::printf("    roca: %d ensure · version %llu -> %llu -> %llu · groundVersion %llu -> %llu -> %llu\n", loaded,
                (unsigned long long)v0, (unsigned long long)vLoaded, (unsigned long long)w.version(),
                (unsigned long long)g0, (unsigned long long)gLoaded, (unsigned long long)gUnloaded);
    CHECK(vLoaded > v0 && w.version() > vLoaded, "CONTRAPRUEBA: version() sube con el streaming (lo que relanzaba anillo y scatter)");
    CHECK(gLoaded == g0 && gUnloaded == g0, "groundVersion no se mueve al cargar ni al descargar roca maciza");
    CHECK(before == withRock, "y es verdad: el suelo visto desde fuera (surfaceCut) es bit a bit el mismo con la roca cargada");

    // (2) A stroke opens the ground: it must move.
    w.ensure(w.keyAt(surf));
    const uint64_t gS0 = w.groundVersion();
    World::Vox::VoxWorld::Brush sph{ World::Vox::VoxWorld::Brush::Shape::Sphere, 12.0f, 0.0f };
    w.stroke(surf, sph, true);
    const uint64_t gS1 = w.groundVersion();
    CHECK(gS1 > gS0, "un trazo mueve groundVersion");
    CHECK(cuts() != before, "CONTRAPRUEBA: y de verdad cambia el suelo visto desde fuera");
    // (3) Unloading and reloading the EDITED chunk changes the ground both times.
    w.unloadFar(-d, 1.0);
    const uint64_t gS2 = w.groundVersion();
    w.ensure(w.keyAt(surf));
    const uint64_t gS3 = w.groundVersion();
    CHECK(gS2 > gS1, "descargar un chunk editado mueve groundVersion (su hueco desaparece)");
    CHECK(gS3 > gS2, "y recargarlo también (el hueco vuelve)");
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------------------- TEST: digging with a hand tool: small balls, one over another
// What the shovel needs: (1) the volume it is told it moved is the real one; (2) the next ray lands at the BOTTOM of
// the hole, so the hole gets deeper (with the grid ray it never did); (3) what is dug and put back adds up; (4) the
// cost of a brick with hundreds of scoops in it.
void test_vox_hand_dig() {
    beginTest("vox: hand digging - measured volume, the ray follows the hole, material adds up");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_handdig").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    World::Vox::VoxWorld w; w.configure(7u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 300.0f; });
    w.setSynchronousBake(true);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.2, 0.7, 0.6));
    const double ground = kR + 300.0, r = 0.25, ball = 4.0 / 3.0 * 3.14159265358979 * r * r * r;
    const glm::dvec3 eye = d * (ground + 1.7);

    const double inRock = w.volumeIn(d * (ground - 5.0), r, true), inAir = w.volumeIn(d * (ground + 5.0), r, true);
    const double half = w.volumeIn(d * ground, r, true);
    std::printf("    bola de %.1f L: en roca %.1f L, a ras %.1f L, en el aire %.1f L\n", ball * 1e3, inRock * 1e3, half * 1e3, inAir * 1e3);
    CHECK(std::fabs(inRock - ball) < 1e-6 && inAir == 0.0, "buried it is the whole ball, in the air nothing");
    CHECK(std::fabs(half - 0.5 * ball) < 0.05 * ball, "on the surface, half (5 %)");

    double dug = 0.0, prev = ground, grid = 0.0;
    bool deeper = true;
    for (int i = 0; i < 8; ++i) {
        glm::dvec3 hit;
        if (!w.raycast(eye, -d, 8.0, hit, true)) { deeper = false; break; }
        if (i > 0 && !(glm::length(hit) < prev - 0.5 * r)) deeper = false;
        prev = glm::length(hit);
        dug += w.volumeIn(hit, r, true);
        w.stroke(hit, (float)r, true);
    }
    glm::dvec3 gHit, fHit;
    CHECK(w.raycast(eye, -d, 8.0, fHit, true), "the fine ray reaches the bottom");
    if (w.raycast(eye, -d, 8.0, gHit)) grid = ground - glm::length(gHit);
    const double depth = ground - glm::length(fHit);
    std::printf("    8 paladas: %.1f L, hondo %.2f m (rayo fino) · %.2f m (rayo de rejilla)\n", dug * 1e3, depth, grid);
    CHECK(deeper && std::fabs(depth - 8.0 * r) < 0.03, "each scoop starts at the bottom of the last one");
    CHECK(grid < 0.1, "COUNTER-PROOF: the grid ray still hits the old ground");

    // Put it back with one ball over the whole pit: it fills only the air under it.
    const double c = 1.0, R = 1.3;
    const double before = w.volumeIn(d * (ground - c), R, true), filled = w.volumeIn(d * (ground - c), R, false);
    w.stroke(d * (ground - c), (float)R, false);
    const double after = w.volumeIn(d * (ground - c), R, true);
    std::printf("    relleno: %.1f L de aire -> roca %.1f -> %.1f L\n", filled * 1e3, before * 1e3, after * 1e3);
    CHECK(std::fabs((after - before) - filled) < 1e-6 && filled > 0.0, "what the fill says it takes is what appears");

    // COST, with the scoops in three layouts: one pit going down, a 1.2 m disc (all in one brick), and a 10 m patch.
    const glm::dvec3 e1 = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), d)), e2 = glm::cross(d, e1);
    for (int layout = 0; layout < 3; ++layout) {
        World::Vox::VoxWorld v; v.configure(7u, kR, tmp + "/bakes", tmp + "/save" + std::to_string(layout), [](const glm::dvec3&) { return 300.0f; });
        v.setSynchronousBake(true);
        auto at = [&](int i) {
            const double a = i * 2.399963, R = layout == 2 ? 5.0 : 1.2, q = R * std::sqrt((i % 97) / 97.0);
            if (layout == 0) return d * (ground - 0.0075 * i) + (e1 * std::cos(a) + e2 * std::sin(a)) * 0.15;   // 3 m deep at 400
            return d * (ground - 0.3) + e1 * (q * std::cos(a)) + e2 * (q * std::sin(a));
        };
        World::Vox::VoxFineBricks bricks;
        auto settle = [&] { for (int k = 0; k < 200; ++k) { const uint64_t x = bricks.version(); bricks.update(v, d * ground); bricks.finishJobs(); if (bricks.version() == x) break; } };
        for (int i = 0; i < 400; ++i) v.stroke(at(i), (float)r, true);
        settle();
        const uint64_t v0 = bricks.version();
        v.stroke(at(400), (float)r, true);
        settle();
        const int rebuilt = (int)(bricks.version() - v0);
        double worst = 0.0; size_t walls = 0; float diff = 0.0f; int samples = 0;
        bricks.forEach([&](const World::Vox::VoxFineBricks::Brick& br) {
            World::Vox::CaveMesh m, so;
            const auto t0 = std::chrono::steady_clock::now();
            v.buildFineMesh(br.key.key, br.key.cell, 32, m, 200000, &so);
            worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            walls += m.indices.empty() ? 0 : 1;
            // EXACT: every vertex that is not on the skirt sits on the wall of the UNCULLED field.
            for (size_t i = 0; i < so.positions.size(); i += 7) { diff = std::max(diff, std::fabs(v.fieldAt(so.origin + glm::dvec3(so.positions[i])))); ++samples; }
        });
        const auto t0 = std::chrono::steady_clock::now();
        glm::dvec3 hit; v.raycast(eye, -d, 8.0, hit, true); v.volumeIn(hit, r, true);
        const double aimMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        static const char* kName[] = { "pozo hacia abajo", "disco de 1,2 m", "repartidas en 10 m" };
        std::printf("    400 paladas, %-18s: %zu ladrillos · el peor %.1f ms · una palada mas rehace %d · apuntar+medir %.2f ms · pared a %.3f m del campo (%d)\n",
                    kName[layout], bricks.size(), worst, rebuilt, aimMs, diff, samples);
        CHECK(aimMs < 5.0, "aiming and measuring does not blow up with the scoops in the chunk");
        CHECK(walls > 0 && samples > 100 && diff < 0.1f && worst < 60.0, "the culled mesh is the wall of the whole field (less than a cell)");
        CHECK(rebuilt >= 1 && rebuilt <= 8, "one scoop rebuilds the bricks it reaches, not the chunk");
    }
    std::filesystem::remove_all(tmp, ec);
}

// ---------------------------------- TEST: the same stroke on several machines
void test_vox_shared_strokes() {
    beginTest("vox: shared strokes — once each, saved with their id, taken back exactly");
    const std::string tmp = (std::filesystem::temp_directory_path() / "haruka_vox_shared").string();
    std::error_code ec; std::filesystem::remove_all(tmp, ec);
    World::Vox::caveSetAutoProbability(0.0f);
    const glm::dvec3 d = glm::normalize(glm::dvec3(0.5, 0.7, -0.2));
    const glm::dvec3 a = d * (kR + 500.0 - 40.0), b = a + glm::normalize(glm::cross(d, glm::dvec3(0, 1, 0))) * 6.0;
    using Brush = World::Vox::VoxWorld::Brush;
    Brush dig; dig.radiusM = 4.0f;
    Brush fill = dig; fill.op = Brush::Op::Add; fill.radiusM = 5.0f;
    const uint64_t idA = 0xF123456789ABCDEFull, idB = 7;   // 64 bits survive the file
    auto open = [&](World::Vox::VoxWorld& v) { v.configure(3u, kR, tmp + "/bakes", tmp + "/save", [](const glm::dvec3&) { return 500.0f; }); v.setSynchronousBake(true); };
    {
        World::Vox::VoxWorld v; open(v);
        CHECK(v.strokeShared(a, dig, idA, true), "the first time it digs");
        const float before = v.fieldAt(b);
        CHECK(!v.strokeShared(a, dig, idA, false) && !v.strokeShared(a, dig, idA, true), "and when it comes back from the server it does not");
        CHECK(v.undoCount() == 1, "one gesture, one entry to undo");
        CHECK(v.strokeShared(b, fill, idB, false) && v.undoCount() == 1, "somebody else's is not mine to undo");
        uint64_t last = 0; std::vector<World::Vox::VoxWorld::GroundEdit> ed;
        v.groundEditsSince(0, ed, &last);
        CHECK(v.retract(idB) && !v.retract(idB), "a refused one is taken back, once");
        CHECK(v.fieldAt(b) == before, "and the ground is as it was, to the bit");
        v.groundEditsSince(last, ed, &last);
        CHECK(!ed.empty(), "whoever keeps a copy of the ground is told");
        CHECK(v.saveEdits(), "save");
    }
    {
        World::Vox::VoxWorld v; open(v);
        v.ensure(v.keyAt(a));
        CHECK(v.fieldAt(a) < 0.0f, "the hole is in the save");
        CHECK(!v.strokeShared(a, dig, idA, false), "and the server's copy of it does not dig twice");
        const uint64_t e = v.strokesEpoch();
        v.setSaveDir(tmp + "/other");
        CHECK(v.strokesEpoch() != e && v.strokeShared(a, dig, idA, false), "another save: it has to be told again");
    }
    std::filesystem::remove_all(tmp, ec);
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).
HARUKA_REGISTER_TESTS(
    { "vox_world", test_vox_world },
    { "vox_ground_version", test_vox_ground_version },
    { "vox_hand_dig", test_vox_hand_dig },
    { "vox_shared_strokes", test_vox_shared_strokes },
    { "vox_mesh_lean", test_vox_mesh_lean },
    { "vox_crater_scale", test_vox_crater_scale },
    { "vox_field_fine", test_vox_field_fine },
    { "vox_fine_mesh", test_vox_fine_mesh },
    { "vox_crater", test_vox_crater },
    { "vox_placed_cave", test_vox_placed_cave },
    { "vox_draped_cave", test_vox_draped_cave },
    { "vox_cave_roof_net", test_vox_cave_roof_net },
    { "vox_columns", test_vox_columns },
    { "vox_scene_cave", test_vox_scene_cave },
    { "vox_designer_strokes", test_vox_designer_strokes },
    { "vox_brush", test_vox_brush },
    { "world_edit_panel", test_world_edit_panel },
    { "vox_raycast_grazing", test_vox_raycast_grazing },
    { "vox_brush_ops", test_vox_brush_ops },
    { "vox_sculpt", test_vox_sculpt });
