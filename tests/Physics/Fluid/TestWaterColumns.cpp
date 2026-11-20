// ================================================================================================
// Tests del AGUA EN COLUMNAS (`Physics/Fluid/WaterColumns`): el nivel grueso del líquido, el que
// cubre el planeta entero. Andoni, 2026-10-23: "siendo todo dinámico ... si cavas se adapta como haría
// el agua". Cada propiedad se mide con su contraprueba:
//   · un lago en reposo SIGUE en reposo (también cruzando un cambio de nivel de tesela);
//   · el agua se conserva al cruzar la arista entre dos caras del cubo;
//   · cavar una zanja VACÍA un lago en la cuenca de al lado;
//   · cavar un canal desde la costa deja ENTRAR EL MAR en una hondonada seca;
//   · partir y unir teselas no crea ni pierde agua;
//   · y lo que cuesta un paso.
// Un planeta pequeño (R = 10 km) para que pocas teselas cubran lo que interesa.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Core/Modules.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>
#include <cstdio>
#include <thread>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <glm/glm.hpp>

#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Physics/Fluid/WaterColumns.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/World/Water/PlanetWater.h"

namespace {
using Haruka::Physics::Fluid::WaterColumns;
constexpr double kR = 10000.0;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Coordenadas planas (m) alrededor del centro de la cara FRONT (+x): x' hacia −z, y' hacia +y.
glm::dvec2 local(const glm::dvec3& d) { return { -d.z / d.x * kR, d.y / d.x * kR }; }
glm::dvec3 dirAt(double x, double y) { return glm::normalize(glm::dvec3(kR, y, -x)); }

WaterColumns::TileKey key(int face, int level, int x, int y) {
    WaterColumns::TileKey k; k.face = (uint8_t)face; k.level = (uint8_t)level; k.x = (uint32_t)x; k.y = (uint32_t)y;
    return k;
}
// Las 4 teselas de nivel 3 del centro de FRONT (~3,9 km de lado, celdas de 61 m).
void centreTiles(WaterColumns& w) {
    for (int y = 3; y <= 4; ++y) for (int x = 3; x <= 4; ++x) w.addTile(key(0, 3, x, y));
}
} // namespace

void test_columns_lake_at_rest() {
    beginTest("columns_lake_at_rest");
    // Un cuenco de 20 m con el agua a la cota 0 (lago de ~1 km de radio), y una de las cuatro
    // teselas partida: el lago cruza el cambio de nivel.
    WaterColumns w;
    w.init(kR, [](const glm::dvec3& d, double) { const glm::dvec2 p = local(d); return 2e-5 * glm::dot(p, p) - 20.0; },
              [](const glm::dvec3&) { return 0.0; });
    centreTiles(w);
    CHECK(w.split(key(0, 3, 3, 4)), "se parte una tesela");
    const double v0 = w.totalVolume();
    for (int i = 0; i < 600; ++i) w.step(1.0);
    const double v1 = w.totalVolume();
    std::printf("    lago %.0f m3 · tras 600 s: |v| max %.2e m/s · volumen %+.2e (relativo)\n",
                v0, w.maxSpeed(), (v1 - v0) / v0);
    CHECK(v0 > 1e7, "hay un lago de verdad");
    CHECK(w.maxSpeed() < 1e-6, "en reposo sigue en reposo, tambien en la frontera grueso-fino");
    CHECK(std::abs(v1 - v0) < 1e-9 * v0, "y no gana ni pierde agua");

    // UNIR conserva la COTA (cambiar de resolución remuestrea, ver `split`) y deja el lago quieto.
    CHECK(w.merge(key(0, 3, 3, 4)), "se unen las hijas");
    for (int i = 0; i < 300; ++i) w.step(1.0);
    const double sMerged = w.surfaceAt(dirAt(-300, 300));
    std::printf("    tras unir: cota %.2e m · |v| max %.2e m/s\n", sMerged, w.maxSpeed());
    CHECK(std::abs(sMerged) < 1e-9, "unir deja el agua a su cota");
    CHECK(w.maxSpeed() < 1e-6, "y el lago sigue quieto");

    // CONTRAPRUEBA: el mismo lago con la superficie inclinada 1 m NO está en reposo.
    WaterColumns t;
    t.init(kR, [](const glm::dvec3& d, double) { const glm::dvec2 p = local(d); return 2e-5 * glm::dot(p, p) - 20.0; },
              [](const glm::dvec3& d) { return local(d).x * 1e-3; });
    centreTiles(t);
    for (int i = 0; i < 20; ++i) t.step(1.0);
    CHECK(t.maxSpeed() > 0.01, "CONTRAPRUEBA: una superficie inclinada si corre");
}

void test_columns_velocity() {
    beginTest("columns_velocity");
    // LA VELOCIDAD PARA LA FÍSICA (`velocityAt`): lo que flota y nada lee la corriente del MISMO estado
    // que se dibuja. Una corriente uniforme de 0,3 m/s puesta con `setFlow` en el lago del cuenco (con
    // una tesela partida: hay celdas junto a la frontera grueso-fino) se lee tal cual en el interior, en
    // el borde entre teselas y al otro lado del cambio de nivel. Contrapruebas: el lago en reposo da 0,
    // lo seco da 0, y la corriente al revés da la velocidad al revés.
    auto bowl = [](const glm::dvec3& d, double) { const glm::dvec2 p = local(d); return 2e-5 * glm::dot(p, p) - 20.0; };
    // x' local (hacia −z), tangente a la esfera en cada punto.
    auto east = [](const glm::dvec3& d) { const glm::dvec3 e(0.0, 0.0, -1.0); return glm::normalize(e - d * glm::dot(e, d)); };
    const double U = 0.3;
    // Interior de una tesela gruesa, junto a la frontera entre dos gruesas (x' = 0), y en la partida.
    const glm::dvec3 pts[] = { dirAt(400, -400), dirAt(15, -400), dirAt(-15, -400), dirAt(-400, 400), dirAt(-15, 15) };
    double worst = 0.0, rest = 0.0, back = 0.0;
    for (int run = 0; run < 3; ++run) {
        WaterColumns w;
        w.init(kR, bowl, [](const glm::dvec3&) { return 0.0; });
        centreTiles(w);
        CHECK(w.split(key(0, 3, 3, 4)), "se parte una tesela");
        const double sgn = run == 2 ? -1.0 : 1.0;
        if (run > 0) w.setFlow([=](const glm::dvec3& d) { return east(d) * (sgn * U); });
        for (const glm::dvec3& d : pts) {
            const glm::dvec3 v = w.velocityAt(d);
            if (run == 0) rest = std::max(rest, glm::length(v));
            else if (run == 1) {
                worst = std::max(worst, glm::length(v - east(d) * U) / U);
                if (std::getenv("COLUMNS_VEL_DUMP")) std::printf("      (%.0f, %.0f): |v| %.4f · a lo largo %.4f · error %.2f %%\n", local(d).x, local(d).y,
                                                                 glm::length(v), glm::dot(v, east(d)), 100.0 * glm::length(v - east(d) * U) / U);
            }
            else back = std::max(back, glm::length(v + east(d) * U) / U);
        }
        if (run == 1) {
            const glm::dvec3 vd = w.velocityAt(dirAt(1800, 0));   // fuera del cuenco: seco
            CHECK(glm::length(vd) == 0.0, "CONTRAPRUEBA: lo seco no tiene corriente");
        }
    }
    std::printf("    corriente 0,3 m/s: error max %.2f %% (interior, borde, frontera grueso-fino) · al reves %.2f %% · en reposo %.1e m/s\n",
                100.0 * worst, 100.0 * back, rest);
    CHECK(worst < 0.03, "se lee la corriente que hay (3 %)");
    CHECK(back < 0.03, "y al reves, al reves");
    CHECK(rest == 0.0, "CONTRAPRUEBA: el lago en reposo no corre");
    // AL CAMBIAR DE LUPA LA CORRIENTE SIGUE (15-11): unir la tesela partida y volver a partirla no puede pararla.
    // Antes las teselas nuevas nacían con todos sus caudales a 0: en el juego el lazo de ms parte y une en el borde de
    // la zona fina, justo por donde entra el mar, y cada vez le quitaba a la ola su energía cinética.
    {
        WaterColumns w;
        w.init(kR, bowl, [](const glm::dvec3&) { return 0.0; });
        centreTiles(w);
        CHECK(w.split(key(0, 3, 3, 4)), "se parte una tesela");
        w.setFlow([=](const glm::dvec3& d) { return east(d) * U; });
        const glm::dvec3 in = dirAt(-15, 15);   // en la tesela que se une y se vuelve a partir
        const bool merged = w.merge(key(0, 3, 3, 4));
        const double eMerge = glm::length(w.velocityAt(in) - east(in) * U) / U;
        const bool split = w.split(key(0, 3, 3, 4));
        double eSplit = 0.0;
        for (const glm::dvec3& d : pts) eSplit = std::max(eSplit, glm::length(w.velocityAt(d) - east(d) * U) / U);
        if (std::getenv("COLUMNS_VEL_DUMP")) for (const glm::dvec3& d : pts) std::printf("      (%.0f, %.0f): error %.2f %%\n", local(d).x, local(d).y, 100.0 * glm::length(w.velocityAt(d) - east(d) * U) / U);
        std::printf("    al unir y volver a partir: error %.2f %% tras unir · %.2f %% tras partir (max en los 5 puntos)\n", 100.0 * eMerge, 100.0 * eSplit);
        CHECK(merged && split, "se une y se vuelve a partir con la corriente");
        CHECK(eMerge < 0.05, "la corriente sigue tras unir (5 %; antes 100 %: nacía quieta)");
        CHECK(eSplit < 0.05, "y tras partir");
    }
}
void test_columns_coriolis() {
    beginTest("columns_coriolis");
    // CORIOLIS (15-11, Andoni "pon coriolis"): el marco del planeta gira, y una corriente libre gira con él a la
    // FRECUENCIA INERCIAL f = 2Ω·arriba (oscilación inercial: a la derecha si f > 0). Exacto para una corriente uniforme
    // lejos de las orillas: el ángulo tras t es −f·t y la rapidez no cambia. Ω grande (el eje por la vertical del lago,
    // f = 0,04 1/s) para verlo en 10 s; en el juego Ω = 7,3e-5 y una vuelta tarda ~17 h a 45°. Contraprueba: sin giro, nada.
    auto bowl = [](const glm::dvec3& d, double) { const glm::dvec2 p = local(d); return 2e-5 * glm::dot(p, p) - 20.0; };
    auto east = [](const glm::dvec3& d) { const glm::dvec3 e(0.0, 0.0, -1.0); return glm::normalize(e - d * glm::dot(e, d)); };
    const double U = 0.3, T = 10.0, dt = 0.1;
    const glm::dvec3 omega(0.02, 0.0, 0.0);
    const glm::dvec3 at = dirAt(-15, 15);
    double ang[2] = { 0, 0 }, spd[2] = { 0, 0 };
    for (int run = 0; run < 2; ++run) {
        WaterColumns w;
        w.init(kR, bowl, [](const glm::dvec3&) { return 0.0; });
        centreTiles(w);
        w.setManning(0.0f);
        if (run == 0) w.setFrameRotation(omega);
        w.setFlow([=](const glm::dvec3& d) { return east(d) * U; });
        const glm::dvec3 v0 = w.velocityAt(at);
        for (int i = 0; i < (int)std::lround(T / dt); ++i) w.step(dt);
        glm::dvec3 v = w.velocityAt(at);
        v -= at * glm::dot(v, at);   // la tangente (sin la W del no hidrostático)
        ang[run] = std::atan2(glm::dot(glm::cross(v0, v), at), glm::dot(v0, v));
        spd[run] = glm::length(v) / glm::length(v0);
    }
    const double f = 2.0 * glm::dot(omega, at), want = -f * T;
    std::printf("    corriente 0,3 m/s, f %.4f 1/s, %.0f s: giro %.4f rad (teoria %.4f, error %+.1f %%) · rapidez x%.3f · sin giro %.1e rad\n",
                f, T, ang[0], want, 100.0 * (ang[0] - want) / want, spd[0], ang[1]);
    CHECK(std::abs(ang[0] - want) < 0.03 * std::abs(want), "la corriente gira a la frecuencia inercial (3 %)");
    CHECK(std::abs(spd[0] - 1.0) < 0.03, "sin perder rapidez (3 %)");
    CHECK(std::abs(ang[1]) < 0.01 * std::abs(want), "CONTRAPRUEBA: sin giro del marco no gira");
}
void test_columns_lod_loop() {
    beginTest("columns_lod_loop");
    // EL LAZO DE MS DE LAS COLUMNAS (B12, `PlanetWater`): con sus constantes y su forma de medir (un
    // paso cada kStepS, no cada frame: la media es POR FRAME). Modelo de coste: paso = C·detalle² (la
    // celda cercana es 1/detalle: 4× celdas al afinar el doble), y las teselas llegan al detalle pedido
    // con retraso (τ 3 s: partir va en el pool). Un mar con olas que cuesta el doble del presupuesto se
    // asienta EN el presupuesto sin bailar; uno en calma afina hasta el tope.
    using PW = Haruka::World::Water::PlanetWater;
    auto run = [](double C, double& avgOut, double& swingOut) {
        Haruka::World::Props::LoadController lod = PW::makeLod(0.0);
        const double dt = 1.0 / 60.0;
        double acc = 0.0, have = 1.0, sum = 0.0, lo = 1e9, hi = -1e9, winMs = 0.0, winT = 0.0;
        int frames = 0, winN = 0;
        for (int i = 0; i < 60 * 240; ++i) {
            const double t = i * dt;
            have += (lod.detail - have) * (dt / 3.0);
            acc += dt;
            double ms = 0.0;
            while (acc >= PW::kStepS) { ms += C * have * have; acc -= PW::kStepS; }
            // Como `PlanetWater::update`: la media por frame de cada ventana.
            winMs += ms; ++winN; winT += dt;
            if (winT >= PW::kLodWindowS) { lod.update(std::max(winMs / winN, 1e-6), t, false); winMs = 0.0; winN = 0; winT = 0.0; }
            if (t > 180.0) { sum += ms; ++frames; lo = std::min(lo, (double)lod.detail); hi = std::max(hi, (double)lod.detail); }
        }
        avgOut = sum / frames; swingOut = hi - lo;
        return (double)lod.detail;
    };
    double avgA, swA, avgB, swB;
    const double dA = run(2.0 * PW::kBudgetMs * PW::kStepS * 60.0, avgA, swA);   // a detalle 1, el doble del presupuesto por frame
    const double dB = run(0.6, avgB, swB);    // mar en calma: 0,1 ms por frame
    std::printf("    con olas: detalle %.2f · %.2f ms por frame (presupuesto %.1f) · vaiven %.3f\n", dA, avgA, PW::kBudgetMs, swA);
    std::printf("    en calma: detalle %.2f · %.2f ms por frame · vaiven %.3f\n", dB, avgB, swB);
    CHECK(std::abs(avgA / PW::kBudgetMs - 1.0) < 0.25, "con olas se asienta en el presupuesto");
    CHECK(swA < 0.1, "y no baila");
    CHECK(dA < 1.0, "engruesa (cuesta el doble)");
    CHECK(dB == (double)PW::kDetailMax, "en calma afina hasta el tope");
}
void test_columns_split_coast() {
    beginTest("columns_split_coast");
    // ⚠️ EL FALLO DEL JUEGO (31.08,126.10): una celda gruesa de la COSTA tiene el lecho del terreno
    // SUAVIZADO a su escala —cientos de metros bajo el mar aunque media celda sea playa—. Al partirla
    // conservando su volumen, ese "agua" se repartía sobre la costa fina: 1 056 m de calado. Aquí el
    // lecho depende de la escala igual: grueso, −500 m; fino, playa a +2 m al este y mar a −10 al oeste.
    WaterColumns w;
    w.init(kR, [](const glm::dvec3& d, double cellM) {
                   if (cellM > 100.0) return -500.0;
                   return local(d).x > 0.0 ? 2.0 : -10.0;
               },
              [](const glm::dvec3&) { return 0.0; });
    w.addTile(key(0, 2, 1, 1)); w.addTile(key(0, 2, 2, 1));   // celdas de ~120 m: ven el lecho suavizado
    const glm::dvec3 pBeach = dirAt(300, -300), pSea = dirAt(-300, -300);
    CHECK(w.depthAt(pBeach) > 400.0, "en grueso la playa es mar hondo (lecho suavizado)");
    CHECK(w.split(key(0, 2, 1, 1)) && w.split(key(0, 2, 2, 1)), "se parten");
    const double beach = w.depthAt(pBeach), sea = w.surfaceAt(pSea);
    for (int i = 0; i < 120; ++i) w.step(1.0);
    std::printf("    tras partir: calado en la playa %.3f m · cota del mar %.3f m · |v| %.2e m/s\n",
                beach, sea, w.maxSpeed());
    CHECK(beach < 1e-9, "la playa fina queda SECA (no hereda el agua del lecho suavizado)");
    CHECK(std::abs(sea) < 1e-9, "el mar fino queda a la cota que tenia");
    CHECK(w.maxSpeed() < 1e-6, "y todo en reposo");
}

void test_columns_cube_edge() {
    beginTest("columns_cube_edge");
    // Rotura de presa sobre la ARISTA entre FRONT (+x) y LEFT (−z): fondo plano a −10 m, el lado
    // FRONT con el agua 5 m más alta.
    WaterColumns w;
    w.init(kR, [](const glm::dvec3&, double) { return -10.0; },
              [](const glm::dvec3& d) { return std::abs(d.x) >= std::abs(d.z) ? 5.0 : 0.0; });
    for (int y = 3; y <= 4; ++y) { w.addTile(key(0, 3, 7, y)); w.addTile(key(5, 3, 0, y)); }
    const glm::dvec3 probe = glm::normalize(glm::dvec3(0.97, 0.0, -1.0));   // ya en LEFT, junto a la arista
    const double d0 = w.depthAt(probe), v0 = w.totalVolume();
    for (int i = 0; i < 300; ++i) w.step(1.0);
    const double d1 = w.depthAt(probe), v1 = w.totalVolume();
    std::printf("    calado junto a la arista en LEFT: %.3f -> %.3f m · volumen %+.2e (relativo)\n",
                d0, d1, (v1 - v0) / v0);
    CHECK(d1 > d0 + 0.5, "el agua cruza a la otra cara");
    CHECK(std::abs(v1 - v0) < 1e-12 * v0, "sin crear ni perder agua en la costura");
}

void test_columns_dig_drains_lake() {
    beginTest("columns_dig_drains_lake");
    // Dos cuencas separadas por tierra a +5 m: A (fondo −10, llena a 0) y B (fondo −20, seca).
    static bool dug = false;
    dug = false;
    auto bed = [](const glm::dvec3& d, double) {
        const glm::dvec2 p = local(d);
        if (glm::length(p - glm::dvec2(0, -500)) < 300) return -10.0;
        if (glm::length(p - glm::dvec2(0, 500)) < 300) return -20.0;
        if (dug && std::abs(p.x) < 90 && std::abs(p.y) < 520) return -12.0;   // la zanja
        return 5.0;
    };
    WaterColumns w;
    w.init(kR, bed, [](const glm::dvec3& d) { return local(d).y < 0.0 ? 0.0 : kNaN; });
    centreTiles(w);
    const glm::dvec3 A = dirAt(0, -500), B = dirAt(0, 500);
    for (int i = 0; i < 120; ++i) w.step(1.0);
    const double bBefore = w.depthAt(B);
    CHECK(bBefore < 1e-6, "CONTRAPRUEBA: sin zanja la cuenca B sigue seca");
    const double v0 = w.totalVolume();
    dug = true;
    w.editBed(dirAt(0, 0), 700.0);
    for (int i = 0; i < 3600; ++i) w.step(1.0);
    const double v1 = w.totalVolume();
    std::printf("    tras cavar y 1 h: calado en A %.2f m · en B %.2f m · volumen %+.2e (relativo)\n",
                w.depthAt(A), w.depthAt(B), (v1 - v0) / v0);
    CHECK(w.depthAt(A) < 0.5, "el lago A se vacia por la zanja");
    CHECK(w.depthAt(B) > 1.0, "y su agua llena la cuenca B");
    CHECK(std::abs(v1 - v0) < 1e-9 * v0, "toda el agua sigue ahi");
}

void test_columns_sea_enters_canal() {
    beginTest("columns_sea_enters_canal");
    // Mar (fondo −50, cota 0) al sur; tierra a +2 m; una hondonada seca a −5 m tierra adentro.
    static bool dug = false;
    dug = false;
    auto bed = [](const glm::dvec3& d, double) {
        const glm::dvec2 p = local(d);
        if (p.y < -800) return -50.0;
        if (glm::length(p - glm::dvec2(0, 500)) < 300) return -5.0;
        if (dug && std::abs(p.x) < 90 && p.y < 520) return -3.0;   // el canal
        return 2.0;
    };
    WaterColumns w;
    w.init(kR, bed, [](const glm::dvec3& d) { return local(d).y < -800 ? 0.0 : kNaN; });
    centreTiles(w);
    // Más mar al sur, hasta la arista de la cara: que llenar la hondonada no lo vacíe.
    for (int y = 0; y <= 2; ++y) for (int x = 3; x <= 4; ++x) w.addTile(key(0, 3, x, y));
    const glm::dvec3 hollow = dirAt(0, 500);
    for (int i = 0; i < 120; ++i) w.step(1.0);
    CHECK(w.depthAt(hollow) < 1e-6, "CONTRAPRUEBA: sin canal el hoyo NO es mar");
    dug = true;
    w.editBed(dirAt(0, 0), 1500.0);
    for (int i = 0; i < 7200; ++i) w.step(1.0);
    const double s = w.surfaceAt(hollow), sea = w.surfaceAt(dirAt(0, -1500));
    std::printf("    tras cavar y 2 h: cota en la hondonada %.3f m (calado %.2f) · en el mar %.4f m\n",
                s, w.depthAt(hollow), sea);
    CHECK(w.depthAt(hollow) > 4.5, "el mar entra y llena la hondonada (fondo a -5 m)");
    // Lo que queda es la oscilación del conjunto (mar pequeño + canal): decímetros, no metros.
    CHECK(std::isfinite(s) && std::abs(s - sea) < 0.2, "y queda a su nivel (salvo el vaiven que aun queda)");
}

void test_columns_tide() {
    beginTest("columns_tide");
    // Mar abierto (fondo −300 m: el depósito) con una plataforma costera a −2 m, tierra a +2 m, una
    // hondonada a −1 m unida al mar por un canal y otra igual SIN canal. La marea sube 1,5 m.
    auto bed = [](const glm::dvec3& d, double) {
        const glm::dvec2 p = local(d);
        if (p.y < -1200) return -300.0;
        if (p.y < -700) return -2.0;
        if (glm::length(p - glm::dvec2(-600, 400)) < 250) return -1.0;     // con canal
        if (glm::length(p - glm::dvec2(600, 400)) < 250) return -1.0;      // sin canal
        if (std::abs(p.x + 600) < 60 && p.y < 420) return -1.0;            // el canal
        return 2.0;
    };
    // Arranca EN REPOSO: el mar, el canal y su hondonada a la cota 0 (lo que traería el mundo).
    auto start = [](const glm::dvec3& d) {
        const glm::dvec2 p = local(d);
        const bool sea = p.y < -700, canal = std::abs(p.x + 600) < 60 && p.y < 420;
        return (sea || canal || glm::length(p - glm::dvec2(-600, 400)) < 250) ? 0.0 : kNaN;
    };
    WaterColumns w;
    w.init(kR, bed, start);
    centreTiles(w);
    for (int y = 0; y <= 2; ++y) for (int x = 3; x <= 4; ++x) w.addTile(key(0, 3, x, y));
    w.setOpenSea(0.0);
    for (int i = 0; i < 60; ++i) w.step(1.0);
    const glm::dvec3 withC = dirAt(-600, 400), noC = dirAt(600, 400);
    const double d0 = w.depthAt(withC);
    const int awakeCalm = w.awakeTiles();
    // La marea SUBE en una hora (como una marea, no como un tsunami) y se queda arriba otra hora.
    for (int i = 0; i < 7200; ++i) {
        if (i % 10 == 0) w.setOpenSea(1.5 * std::min(1.0, i / 3600.0));
        w.step(1.0);
    }
    std::printf("    marea +1,5 m en 1 h: hondonada con canal %.2f -> %.2f m · sin canal %.3f m · despiertas en calma %d\n",
                d0, w.depthAt(withC), w.depthAt(noC), awakeCalm);
    CHECK(std::abs(d0 - 1.0) < 0.01, "en reposo la hondonada con canal tiene su metro de agua");
    CHECK(std::abs(w.depthAt(withC) - 2.5) < 0.15, "la marea entra por el canal: 1 + 1,5 m");
    CHECK(w.depthAt(noC) < 1e-6, "CONTRAPRUEBA: la hondonada sin canal sigue seca");
    CHECK(awakeCalm == 0, "con la marea quieta todo duerme, tambien el oceano fijado");
}

void test_columns_sleep() {
    beginTest("columns_sleep");
    // Un océano en calma (una cara entera de la Tierra a nivel 3) se DUERME y deja de costar; un bulto
    // lo despierta, la onda despierta a las vecinas, y cuando se calma vuelve a dormirse.
    WaterColumns w;
    w.init(6371000.0, [](const glm::dvec3& d, double) { return d.y > 0.3 ? 200.0 : -4000.0; },
                      [](const glm::dvec3&) { return 0.0; });
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) w.addTile(key(0, 3, x, y));
    for (int i = 0; i < 20; ++i) w.step(1.0);
    const int asleep = w.awakeTiles();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) w.step(60.0);
    const double msCalm = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 100;
    std::printf("    calma: %d de %d teselas despiertas · %.4f ms por paso\n", asleep, w.tileCount(), msCalm);
    CHECK(asleep == 0, "un oceano en calma se duerme entero");
    CHECK(msCalm < 0.1, "y dormido no cuesta");

    const double v0 = w.totalVolume();
    // Un bulto de ~650 m en una celda de 39 km (1e12 m³), en la esquina de cuatro teselas.
    w.addVolume(glm::dvec3(1, 0, 0), 1e12);
    const int woke1 = w.awakeTiles();
    for (int i = 0; i < 720; ++i) w.step(5.0);
    const int woke2 = w.awakeTiles();
    std::printf("    bulto: %d despiertas al verter · %d tras 1 h\n", woke1, woke2);
    CHECK(woke1 >= 4, "verter despierta su tesela y las que tocan su borde");
    CHECK(woke2 >= 1 && woke2 < w.tileCount(), "la onda sigue despierta; lo lejano (y lo que no recibe nada) duerme");
    CHECK(std::abs(w.totalVolume() - v0 - 1e12) < 1e-9 * v0, "sin perder agua por dormir o despertar");

    // CONTRAPRUEBA de que dormir no cambia el resultado: el mismo bulto sin dormir nunca (cada paso se
    // despierta todo vertiendo cero en cada tesela) da la misma cota en un punto lejano.
    WaterColumns ref;
    ref.init(6371000.0, [](const glm::dvec3& d, double) { return d.y > 0.3 ? 200.0 : -4000.0; },
                        [](const glm::dvec3&) { return 0.0; });
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) ref.addTile(key(0, 3, x, y));
    for (int i = 0; i < 20; ++i) ref.step(1.0);
    ref.addVolume(glm::dvec3(1, 0, 0), 1e12);
    for (int i = 0; i < 720; ++i) {
        for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) {   // despierta todas
            const double lx = -1.0 + 0.25 * (x + 0.5), ly = -1.0 + 0.25 * (y + 0.5);
            ref.addVolume(glm::normalize(glm::dvec3(1.0, ly, -lx)), 0.0);
        }
        ref.step(5.0);
    }
    // La onda entera, no un punto: 200 muestras sobre una línea que la cruza. Un punto en el flanco
    // de la onda cambia metros con un desfase de segundos y no mide nada.
    double d2 = 0.0, a2 = 0.0;
    for (int i = 0; i < 200; ++i) {
        const double t = -0.15 + 0.3 * i / 199.0;
        const glm::dvec3 p = glm::normalize(glm::dvec3(1.0, t, -t * 0.5));
        const double a = w.surfaceAt(p), b = ref.surfaceAt(p);
        if (!std::isfinite(a) || !std::isfinite(b)) continue;
        d2 += (a - b) * (a - b); a2 += b * b;
    }
    const double rel = std::sqrt(d2 / std::max(a2, 1e-30));
    std::printf("    onda tras 1 h: RMS %.3f m (siempre despierto) · diferencia al dormir %.2f %%\n",
                std::sqrt(a2 / 200.0), 100.0 * rel);
    CHECK(a2 > 1.0, "la onda llega a la linea que se mira");
    CHECK(rel < 0.01, "dormir no cambia lo que hace el agua (1 %)");
}

void test_columns_scratch_sleeping() {
    beginTest("columns_scratch_sleeping");
    // B11: lo que solo vive dentro de un paso (scratch) y el viento por celda los tienen SOLO las
    // teselas que se calculan (despiertas y las dormidas que tocan su borde). Una cara a nivel 3: viento
    // en una franja, un bulto que despierta otra zona, el resto duerme. La huella (cotas + volumen) es
    // para comparar bit a bit con el almacén de antes.
    WaterColumns w;
    w.init(6371000.0, [](const glm::dvec3& d, double) { return d.y > 0.3 ? 200.0 : -4000.0; },
                      [](const glm::dvec3&) { return 0.0; });
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) w.addTile(key(0, 3, x, y));
    for (int i = 0; i < 20; ++i) w.step(1.0);
    const auto calmM = w.memoryBytes();
    const size_t calm = calmM.total();
    w.setWind([](const glm::dvec3& d) {
        const glm::dvec3 e(0.0, 0.0, -1.0);
        return d.z > 0.55 ? 12.0 * glm::normalize(e - d * glm::dot(e, d)) : glm::dvec3(0.0);
    });
    w.addVolume(glm::normalize(glm::dvec3(1.0, -0.5, 0.2)), 1e12);
    for (int i = 0; i < 200; ++i) w.step(5.0);
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&](double v) { uint64_t b; std::memcpy(&b, &v, 8); hash = (hash ^ b) * 1099511628211ull; };
    for (int i = 0; i < 4000; ++i) {
        const double lx = -0.99 + 1.98 * (i % 80) / 79.0, ly = -0.99 + 1.98 * (i / 80) / 49.0;
        mix(w.surfaceAt(glm::normalize(glm::dvec3(1.0, ly, -lx))));
    }
    mix(w.totalVolume());
    const auto m = w.memoryBytes();
    const double kb = 1.0 / (1024.0 * w.tileCount());
    std::printf("    en calma (todo dormido): %.0f KB por tesela (estado %.0f · geometria %.0f · scratch %.0f · viento %.0f · solve NH %.0f · resto %.0f)\n",
                calm * kb, calmM.state * kb, calmM.geometry * kb, calmM.scratch * kb, calmM.wind * kb, calmM.solve * kb, calmM.other * kb);
    std::printf("    %d de %d despiertas · huella %016llx · %.0f KB por tesela (scratch %.0f · viento %.0f)\n",
                w.awakeTiles(), w.tileCount(), (unsigned long long)hash, m.total() * kb, m.scratch * kb, m.wind * kb);
    CHECK(w.awakeTiles() > 0 && w.awakeTiles() < w.tileCount(), "unas despiertas y otras dormidas");
}
void test_columns_cost() {
    beginTest("columns_cost");
    // Una cara entera a nivel 3 (64 teselas, 65 536 celdas): océano de 4 km con una costa.
    WaterColumns w;
    w.init(6371000.0, [](const glm::dvec3& d, double) { return d.y > 0.3 ? 200.0 : -4000.0; },
                      [](const glm::dvec3&) { return 0.0; });
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) w.addTile(key(0, 3, x, y));
    w.addVolume(glm::dvec3(1, 0, 0), 1e12);   // un bulto que pone el mar en marcha
    w.step(1.0 / 60.0);                       // (monta las tuberías)
    const int N = 120;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; ++i) w.step(60.0);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / N;
    std::printf("    %d celdas: %.3f ms por paso de 60 s (%d subpasos)\n", w.cellCount(), ms, w.lastSubsteps());
    CHECK(ms < 50.0, "una cara entera de oceano cabe en un paso barato");
}
void test_columns_relink_incremental() {
    beginTest("columns_relink_incremental");
    // Las tuberías de borde se rehacen SOLO alrededor de lo que cambia (`relink`). Contraprueba de que
    // no falta ni sobra ninguna: el mismo árbol hecho a base de partir y unir y hecho de golpe, con la
    // misma rotura de presa encima, tiene que dar el MISMO agua, bit a bit.
    auto bed  = [](const glm::dvec3&, double) { return -10.0; };
    auto lvl0 = [](const glm::dvec3&) { return 0.0; };
    // El árbol final: nivel 3 en el centro de FRONT, una partida a nivel 4 y una de sus hijas a 5; y
    // al otro lado de la arista, en LEFT, otra de nivel 3.
    auto finalTiles = [](WaterColumns& w) {
        w.addTile(key(0, 3, 4, 3)); w.addTile(key(0, 3, 4, 4)); w.addTile(key(0, 3, 7, 3)); w.addTile(key(5, 3, 0, 3));
        w.addTile(key(0, 3, 6, 3)); w.addTile(key(0, 3, 5, 4));
        for (int q = 1; q < 4; ++q) w.addTile(key(0, 4, 10 + (q & 1), 6 + (q >> 1)));
        for (int q = 0; q < 4; ++q) w.addTile(key(0, 5, 20 + (q & 1), 12 + (q >> 1)));
    };
    for (bool nh : { false, true }) {
        WaterColumns a, b;
        a.init(kR, bed, lvl0); b.init(kR, bed, lvl0);
        a.setNonHydrostatic(nh); b.setNonHydrostatic(nh);
        finalTiles(a);
        // b: lo mismo, pero llegando por particiones y uniones (y una unión deshecha).
        b.addTile(key(0, 3, 4, 3)); b.addTile(key(0, 3, 4, 4)); b.addTile(key(0, 3, 7, 3)); b.addTile(key(5, 3, 0, 3));
        b.addTile(key(0, 3, 6, 3)); b.addTile(key(0, 3, 5, 4)); b.addTile(key(0, 3, 5, 3));
        b.step(1.0);
        CHECK(b.split(key(0, 3, 5, 3)), "parte 5,3");
        b.step(1.0);
        CHECK(b.split(key(0, 4, 10, 6)), "parte su hija 10,6");
        b.step(1.0);
        CHECK(b.split(key(0, 3, 4, 4)) && b.merge(key(0, 3, 4, 4)), "parte y vuelve a unir 4,4");
        CHECK(a.tileCount() == b.tileCount(), "el mismo numero de teselas");
        // Agua en reposo en los dos (b quedó a la misma cota: fondo plano, agua a 0) y el MISMO bulto.
        const glm::dvec3 p = WaterColumns::cellCenterDir(key(0, 3, 5, 3), 16.0, 16.0);   // en la partida
        a.addVolume(p, 500.0); b.addVolume(p, 500.0);   // ~2 m en una celda de 15 m: régimen lineal
        for (int i = 0; i < 60; ++i) { a.step(2.0); b.step(2.0); }
        double maxDiff = 0.0, maxS = 0.0;
        for (int i = 0; i < 400; ++i) {
            // La fila de teselas 4..7 de FRONT (y = 3), cruzando gruesas, la partida y la arista.
            const glm::dvec3 d = WaterColumns::cellCenterDir(key(0, 3, 4, 3), 4.0 * 32.0 * i / 399.0, 16.0);
            const double sa = a.surfaceAt(d), sb = b.surfaceAt(d);
            if (!std::isfinite(sa) || !std::isfinite(sb)) continue;
            maxDiff = std::max(maxDiff, std::abs(sa - sb)); maxS = std::max(maxS, std::abs(sa));
        }
        std::printf("    %s · %d teselas · onda max %.3f m · diferencia max %.2e m · volumen %.6e vs %.6e\n",
                    nh ? "no hidrostatico" : "hidrostatico", a.tileCount(), maxS, maxDiff, a.totalVolume(), b.totalVolume());
        CHECK(maxS > 1e-4, "la onda llega a lo que se mira");
        // El orden de las tuberías de borde cambia el orden de las sumas: redondeo (1e-13 m). Con la
        // presión no hidrostática el solve además es ITERATIVO (converge a 1e-9 relativo): nanómetros.
        // Una tubería de más o de menos son METROS.
        CHECK(maxDiff < (nh ? 1e-6 : 1e-9), "por particiones o de golpe, el mismo agua (ni falta ni sobra una tuberia)");
        CHECK(std::abs(a.totalVolume() - b.totalVolume()) < 1e-6 * a.totalVolume(), "y el mismo volumen");
    }
}

void test_columns_cost_awake() {
    beginTest("columns_cost_awake");
    // Lo que de verdad cuesta: TODO despierto (un mar con olas largas) y partir con cientos de teselas
    // ya puestas. En el juego (31.08,126.10) eran 35-90 ns por tubería y 71-78 ms de tuberías del
    // planeta entero en cada partición.
    // Dos veces: el NÚCLEO (gravedad + rozamiento, lo que había: guarda de regresión) y TODO encendido
    // (más advección; la presión no hidrostática no entra aquí: celdas de 19 km sobre 40 m de fondo).
    auto make = [](WaterColumns& w, bool adv) {
        w.init(6371000.0, [](const glm::dvec3& d, double) { return d.y > 0.3 ? 200.0 : -40.0 + 30.0 * d.z; },
                          [](const glm::dvec3& d) { return 0.5 * std::sin(40.0 * d.z); });
        w.reserveTiles(300);   // como `PlanetWater`: el tope, de una vez
        w.setAdvection(adv);
        for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) w.addTile(key(0, 4, x, y));
        w.step(0.1);   // monta las tuberías
    };
    WaterColumns w;
    for (int adv = 0; adv <= 1; ++adv) {
        w = WaterColumns{};
        make(w, adv != 0);
        const int N = 20;
        double worst = 0.0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < N; ++i) {
            const auto s0 = std::chrono::steady_clock::now();
            w.step(0.1);
            worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count());
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / N;
        const double nsLink = 1e6 * ms / std::max(1, w.lastActiveLinks() * std::max(1, w.lastSubsteps()));
        std::printf("    %s · %d teselas (%d despiertas) · %.2f ms por paso (peor %.2f) · %d tuberias x %d subpasos · %.1f ns/tuberia\n",
                    adv ? "con adveccion" : "nucleo       ", w.tileCount(), w.awakeTiles(), ms, worst,
                    w.lastActiveLinks(), w.lastSubsteps(), nsLink);
        CHECK(w.awakeTiles() > 200, "de verdad esta despierto");
        // El núcleo daba 11,7-12,3 ns con la máquina en calma y 14,4-15,8 con carga ~3 (medido el
        // 2026-10-23, igual con y sin presión no hidrostática): el umbral deja ese margen.
        if (!adv) CHECK(nsLink < 18.0, "el nucleo: una tuberia cuesta menos de 18 ns (antes 35-90)");
        else      CHECK(nsLink < 25.0, "todo encendido, con todas las teselas rapidas: menos de 25 ns");
    }

    // PARTIR con 256 teselas puestas: solo se rehacen las tuberías de alrededor. La geometría de las
    // hijas se calcula aparte (en el juego va en el pool), como hace `PlanetWater`.
    WaterColumns::TileGeom kids[4];
    for (int q = 0; q < 4; ++q) kids[q] = WaterColumns::buildGeom(key(0, 5, 16 + (q & 1), 16 + (q >> 1)), w.radius(), w.bedFn());
    const auto p0 = std::chrono::steady_clock::now();
    CHECK(w.split(key(0, 4, 8, 8), kids), "se parte una");
    const double cutMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p0).count();
    const auto p1 = std::chrono::steady_clock::now();
    w.step(0.1);
    const double stepAfter = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p1).count();
    const double relinkMs = w.lastProfile().rebuildMs;
    const auto r0 = std::chrono::steady_clock::now();
    w.step(0.1);
    const double plainMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();
    const double splitMs = cutMs + stepAfter;
    std::printf("    partir %.2f ms + paso %.2f ms (tuberias rehechas en %.3f ms) · paso solo %.2f ms\n",
                cutMs, stepAfter, relinkMs, plainMs);
    CHECK(splitMs - plainMs < 5.0, "partir cuesta poco mas que un paso (antes: el planeta entero)");
}
void test_columns_parallel_same() {
    beginTest("columns_parallel_same");
    // El paso repartido entre hilos (`setParallel`) da el MISMO agua que en serie, bit a bit: el
    // servidor la repite en otra máquina con otro número de hilos y tiene que salir igual.
    auto make = [](WaterColumns& w) {
        w.init(6371000.0, [](const glm::dvec3& d, double) { return d.y > 0.3 ? 200.0 : -40.0 + 30.0 * d.z; },
                          [](const glm::dvec3& d) { return 0.5 * std::sin(40.0 * d.z); });
        for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) w.addTile(key(0, 3, x, y));
        w.split(key(0, 3, 3, 3));
        w.setOpenSea(0.0, -35.0);
    };
    WaterColumns a, b;
    make(a); make(b);
    // Un pool de juguete: n trozos repartidos entre 6 hilos, cada trozo a quien lo coja.
    b.setParallel([](size_t n, const std::function<void(size_t)>& fn) {
        std::atomic<size_t> next{0};
        std::vector<std::thread> th;
        for (int k = 0; k < 6; ++k) th.emplace_back([&] { for (size_t i; (i = next++) < n;) fn(i); });
        for (auto& t : th) t.join();
    });
    for (int i = 0; i < 50; ++i) { a.step(5.0); b.step(5.0); }
    double maxDiff = 0.0, maxS = 0.0;
    for (int i = 0; i < 2000; ++i) {
        const glm::dvec3 d = WaterColumns::cellCenterDir(key(0, 0, 0, 0), 32.0 * (i % 50) / 49.0, 32.0 * (i / 50) / 39.0);
        const double sa = a.surfaceAt(d), sb = b.surfaceAt(d);
        if (std::isfinite(sa) != std::isfinite(sb)) { maxDiff = 1e30; break; }
        if (!std::isfinite(sa)) continue;
        maxDiff = std::max(maxDiff, std::abs(sa - sb)); maxS = std::max(maxS, std::abs(sa));
    }
    std::printf("    %d teselas · %d despiertas · cota max %.3f m · diferencia paralelo-serie %.3e m\n",
                a.tileCount(), a.awakeTiles(), maxS, maxDiff);
    CHECK(a.awakeTiles() > 8, "hay trabajo para repartir");
    CHECK(maxDiff == 0.0, "paralelo == serie, bit a bit");
    CHECK(a.totalVolume() == b.totalVolume(), "y el mismo volumen exacto");
}
void test_columns_nh_parallel() {
    beginTest("columns_nh_parallel");
    // EL SOLVE NO HIDROSTÁTICO REPARTIDO (B14): con olas en agua honda frente a la celda (la presión no
    // hidrostática activa en todas las teselas), el paso repartido por el pool del motor da el MISMO
    // agua que en serie, bit a bit, y lo que se gana. La cara FRONT entera de un planeta de 10 km con
    // 100 m de fondo y un mar de olas cruzadas: 64 teselas (65 536 celdas de 61 m) y, con
    // `COLUMNS_NH_BIG=1`, 256 (262 144 de 30 m: el tamaño desde el que se reparte el solve).
    const bool big = std::getenv("COLUMNS_NH_BIG") != nullptr;
    auto make = [big](WaterColumns& w) {
        w.init(kR, [](const glm::dvec3&, double) { return -100.0; },
               [](const glm::dvec3& d) { const glm::dvec2 p = local(d); return 0.5 * std::sin(p.x / 300.0) * std::cos(p.y / 410.0); });
        const int lv = big ? 4 : 3, nt = 1 << lv;
        for (int y = 0; y < nt; ++y) for (int x = 0; x < nt; ++x) w.addTile(key(0, lv, x, y));
        w.setNhParallelMin(0);   // repartir siempre: lo que se comprueba es repartido == serie
    };
    WaterColumns a, b;
    make(a); make(b);
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    Haruka::Core::Jobs::JobSystem js(hw - 1);
    b.setParallel([&js](size_t n, const std::function<void(size_t)>& fn) { js.parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame); });
    double tA = 0.0, tB = 0.0;
    int iters = 0, subs = 0;
    WaterColumns::StepProfile pa, pb;
    auto acc = [](WaterColumns::StepProfile& s, const WaterColumns::StepProfile& p) {
        s.substepMs += p.substepMs; s.nhSetupMs += p.nhSetupMs; s.nhSolveMs += p.nhSolveMs; s.nhCsrMs += p.nhCsrMs; s.collectMs += p.collectMs + p.rebuildMs; s.sleepMs += p.sleepMs + p.wakeMs;
    };
    for (int i = 0; i < 20; ++i) {
        auto t0 = std::chrono::steady_clock::now(); a.step(2.0);
        auto t1 = std::chrono::steady_clock::now(); b.step(2.0);
        auto t2 = std::chrono::steady_clock::now();
        tA += std::chrono::duration<double>(t1 - t0).count(); tB += std::chrono::duration<double>(t2 - t1).count();
        iters += a.lastNhIterations(); subs += a.lastSubsteps();
        acc(pa, a.lastProfile()); acc(pb, b.lastProfile());
    }
    for (auto* p : { &pa, &pb })
        std::printf("    %s: por paso subpasos %.1f ms (NH montar %.1f, de ello filas+matriz %.1f · resolver %.1f) · resto %.1f ms · %.1f subpasos\n",
                    p == &pa ? "serie    " : "repartido", p->substepMs / 20, p->nhSetupMs / 20, p->nhCsrMs / 20, p->nhSolveMs / 20,
                    (p->collectMs + p->sleepMs) / 20, subs / 20.0);
    double maxDiff = 0.0;
    for (int i = 0; i < 4000; ++i) {
        const glm::dvec3 d = dirAt(-4800.0 + 9600.0 * (i % 80) / 79.0, -4800.0 + 9600.0 * (i / 80) / 49.0);
        const double sa = a.surfaceAt(d), sb = b.surfaceAt(d);
        if (std::isfinite(sa) != std::isfinite(sb)) { maxDiff = 1e30; break; }
        if (std::isfinite(sa)) maxDiff = std::max(maxDiff, std::abs(sa - sb));
    }
    std::printf("    %d celdas · %d iteraciones NH en 20 pasos · serie %.0f ms/paso · repartido %.0f ms/paso (x%.1f, %u hilos) · diferencia %.1e m\n",
                a.cellCount(), iters, 1e3 * tA / 20, 1e3 * tB / 20, tA / std::max(tB, 1e-9), hw, maxDiff);
    {
        const auto m = a.memoryBytes();
        const double perTile = 1.0 / (1024.0 * a.tileCount());
        std::printf("    memoria por tesela: %.0f KB (estado %.0f · geometria %.0f · scratch del paso %.0f · viento %.0f · solve NH %.0f · resto %.0f)\n",
                    m.total() * perTile, m.state * perTile, m.geometry * perTile, m.scratch * perTile, m.wind * perTile, m.solve * perTile, m.other * perTile);
    }
    CHECK(iters > 20, "la presion no hidrostatica trabaja");
    CHECK(maxDiff == 0.0, "repartido == serie, bit a bit");
    CHECK(a.totalVolume() == b.totalVolume(), "y el mismo volumen exacto");
}
void test_columns_settle() {
    beginTest("columns_settle");
    // EL ESTADO INICIAL EN REPOSO (`settle` + `sleepQuietTiles`). Lo que pasaba en el juego: el mar
    // libre nacía a 0 con la marea a −0,54 y un lago fino quedaba por encima de su borde en el lecho
    // grueso; las dos cosas corrían HORAS en celdas de 78 km (75 teselas despiertas para siempre).
    // Aquí: depósito del mar (fondo −300) al sur, plataforma libre a −20, tierra a +5 con un lago
    // DESBORDADO (fondo +1, agua a +8: su borde está a +5).
    auto bed = [](const glm::dvec3& d, double) {
        const glm::dvec2 p = local(d);
        if (p.y < -1200) return -300.0;
        if (p.y < -600) return -20.0;
        if (glm::length(p - glm::dvec2(-600, 400)) < 250) return 1.0;   // el lago desbordado
        if (glm::length(p - glm::dvec2(600, 400)) < 250) return 0.0;    // el lago TORCIDO (cuenca cerrada)
        return 5.0;
    };
    auto start = [](const glm::dvec3& d) {
        const glm::dvec2 p = local(d);
        if (p.y < -600) return 0.0;                                       // el mar, a 0 (la marea va a −0,54)
        if (glm::length(p - glm::dvec2(-600, 400)) < 250) return 8.0;     // 3 m por encima de su borde
        if (glm::length(p - glm::dvec2(600, 400)) < 250) return 2.0 + 0.004 * (p.x - 350.0);   // 2 → 4 m, bajo su borde
        return kNaN;
    };
    WaterColumns w;
    w.init(kR, bed, start);
    centreTiles(w);
    for (int y = 0; y <= 2; ++y) for (int x = 3; x <= 4; ++x) w.addTile(key(0, 3, x, y));
    w.setOpenSea(-0.54);
    const glm::dvec3 lake = dirAt(-600, 400), shelf = dirAt(0, -900);
    const glm::dvec3 tiltW = dirAt(420, 400), tiltE = dirAt(780, 400);
    const double tiltBefore = w.surfaceAt(tiltE) - w.surfaceAt(tiltW);
    const double lakeBefore = w.surfaceAt(lake), shelfBefore = w.surfaceAt(shelf);
    const double cut = w.settle();
    const int slept = w.sleepQuietTiles();
    std::printf("    lago %.2f -> %.2f m (borde +5) · plataforma %.2f -> %.2f m (marea -0,54) · %.3g m3 fuera · %d dormidas de %d\n",
                lakeBefore, w.surfaceAt(lake), shelfBefore, w.surfaceAt(shelf), cut, slept, w.tileCount());
    CHECK(std::abs(w.surfaceAt(lake) - 5.0) < 1e-9, "el lago desbordado queda a la cota de su borde");
    CHECK(std::abs(w.surfaceAt(shelf) + 0.54) < 1e-9, "el mar libre queda a la marea");
    const double tiltAfter = w.surfaceAt(tiltE) - w.surfaceAt(tiltW);
    std::printf("    lago torcido: desnivel %.3f -> %.2e m · cota %.3f m\n", tiltBefore, tiltAfter, w.surfaceAt(tiltW));
    CHECK(tiltBefore > 1.0 && std::abs(tiltAfter) < 1e-9, "el lago torcido de la cuenca cerrada queda PLANO");
    CHECK(w.surfaceAt(tiltW) > 1.9 && w.surfaceAt(tiltW) < 2.2, "a la cota mas baja que tenia (no se inventa agua)");
    CHECK(w.awakeTiles() == 0, "y todo esta en reposo: duerme ya");
    const double v0 = w.totalVolume();
    for (int i = 0; i < 600; ++i) w.step(1.0);
    std::printf("    tras 600 s: |v| max %.2e m/s · despiertas %d · volumen %+.2e\n", w.maxSpeed(), w.awakeTiles(), (w.totalVolume() - v0) / v0);
    CHECK(w.maxSpeed() < 1e-9 && w.awakeTiles() == 0, "y se queda quieto");

    // CONTRAPRUEBA: sin `settle`, el mismo arranque CORRE (el lago se vacía, la plataforma baja).
    WaterColumns r;
    r.init(kR, bed, start);
    centreTiles(r);
    for (int y = 0; y <= 2; ++y) for (int x = 3; x <= 4; ++x) r.addTile(key(0, 3, x, y));
    r.setOpenSea(-0.54);
    for (int i = 0; i < 30; ++i) r.step(1.0);
    CHECK(r.maxSpeed() > 0.01 && r.awakeTiles() > 0, "CONTRAPRUEBA: sin reposo el agua corre");
}
void test_columns_merge_bodies() {
    beginTest("columns_merge_bodies");
    // B10: UNIR/PARTIR NO DEBE MEZCLAR MASAS DE AGUA. Un lago a +8 dentro de una cresta de 40 m de ancho
    // con la cima a +10; fuera, agua libre a 0. El lecho de cada celda es el del terreno SUAVIZADO a su
    // escala (como `TerrainSampler`): con celdas de 30 m la cresta está entera; con 61 m su media es ~6,6
    // (por debajo del lago). Se parte del reposo en fino, se une la tesela que cruza la cresta, se deja
    // correr y se vuelve a partir.
    auto bed = [](const glm::dvec3& d, double cellM) {
        const double r = glm::length(local(d));
        if (r < 400.0) return 0.0;                                   // fondo del lago
        if (r < 440.0) return 10.0 * std::min(1.0, 40.0 / cellM);    // la cresta, promediada en la celda
        return -20.0;                                                // fuera: agua libre
    };
    auto start = [](const glm::dvec3& d) { return glm::length(local(d)) < 420.0 ? 8.0 : 0.0; };
    WaterColumns w;
    w.init(kR, bed, start);
    for (int y = 6; y <= 9; ++y) for (int x = 6; x <= 9; ++x) w.addTile(key(0, 4, x, y));
    w.settle();
    w.sleepQuietTiles();
    const glm::dvec3 lake = dirAt(0, 0), out = dirAt(900, 0);
    const double lake0 = w.surfaceAt(lake), out0 = w.surfaceAt(out), v0 = w.totalVolume();
    std::printf("    fino en reposo: lago %.3f · fuera %.3f · despiertas %d de %d\n", lake0, out0, w.awakeTiles(), w.tileCount());
    // La cresta cruza las cuatro teselas de nivel 3 del centro: unirlas vaciaría el lago → se NIEGA.
    int refused = 0;
    for (int y = 3; y <= 4; ++y) for (int x = 3; x <= 4; ++x) refused += !w.merge(key(0, 3, x, y));
    for (int i = 0; i < 600; ++i) w.step(1.0);
    std::printf("    unir: %d de 4 negadas · tras 600 s lago %.4f (era %.4f) · fuera %.4f · despiertas %d de %d · volumen %+.1e\n",
                refused, w.surfaceAt(lake), lake0, w.surfaceAt(out), w.awakeTiles(), w.tileCount(), (w.totalVolume() - v0) / v0);
    CHECK(refused == 4, "no se une lo que en grueso no seguiria en reposo (la cresta se borra)");
    CHECK(std::abs(w.surfaceAt(lake) - lake0) < 1e-9 && std::abs(w.surfaceAt(out) - out0) < 1e-9, "el lago y el agua de fuera, intactos");
    CHECK(w.awakeTiles() == 0 && w.totalVolume() == v0, "todo sigue dormido y sin perder agua");

    // CONTRAPRUEBA: la misma agua sin la cresta (un solo cuerpo a 0) SÍ se une, y sigue dormida.
    auto flat = [](const glm::dvec3&, double) { return -20.0; };
    WaterColumns f;
    f.init(kR, flat, [](const glm::dvec3&) { return 0.0; });
    for (int y = 6; y <= 9; ++y) for (int x = 6; x <= 9; ++x) f.addTile(key(0, 4, x, y));
    f.settle(); f.sleepQuietTiles();
    int merged = 0;
    for (int y = 3; y <= 4; ++y) for (int x = 3; x <= 4; ++x) merged += f.merge(key(0, 3, x, y));
    for (int i = 0; i < 60; ++i) f.step(1.0);
    std::printf("    contraprueba (un solo cuerpo de agua): %d de 4 unidas · despiertas %d\n", merged, f.awakeTiles());
    CHECK(merged == 4 && f.awakeTiles() == 0, "CONTRAPRUEBA: un solo cuerpo de agua en reposo se une y sigue dormido");

    // Y el agua que SE MUEVE se une como siempre (LOD de olas): despierta, se une aunque no esté en reposo.
    WaterColumns m;
    m.init(kR, bed, start);
    for (int y = 6; y <= 9; ++y) for (int x = 6; x <= 9; ++x) m.addTile(key(0, 4, x, y));
    m.addVolume(dirAt(900, 0), 1e5);   // despierta el agua de fuera
    int movingMerged = 0;
    for (int y = 3; y <= 4; ++y) for (int x = 3; x <= 4; ++x) movingMerged += m.merge(key(0, 3, x, y));
    std::printf("    con el agua moviendose: %d de 4 unidas\n", movingMerged);
    CHECK(movingMerged >= 1, "el agua despierta se une (el LOD de lo que se mueve no cambia)");
}
void test_columns_settle_mountains() {
    beginTest("columns_settle_mountains");
    // El reposo en MONTAÑA, sin mar cerca (visto en el juego: tras `settle` quedaban celdas mojadas
    // vecinas con cientos de metros de desnivel, en las teselas base de 78 km). Relieve ondulado a
    // ~1 000-2 000 m, lagos sembrados a cotas sueltas por encima del lecho; mar en otra cara.
    auto bed = [](const glm::dvec3& d, double) {
        return 1500.0 + 400.0 * std::sin(13.0 * d.x + 2.0 * d.y) * std::cos(11.0 * d.z - d.x) + 200.0 * std::sin(37.0 * d.y);
    };
    auto start = [&](const glm::dvec3& d) {
        const double b = bed(d, 0.0);
        const double r = std::sin(91.0 * d.x) * std::sin(77.0 * d.y + 3.0 * d.z);
        return r > 0.3 ? b + 300.0 * r : kNaN;   // charcos y lagos a cotas sueltas
    };
    WaterColumns w;
    w.init(6371000.0, [&](const glm::dvec3& d, double c) { return d.x < -0.9 ? -3000.0 : bed(d, c); }, start);
    for (int f = 0; f < 6; ++f) for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) w.addTile(key(f, 2, x, y));
    w.setOpenSea(0.0);
    w.settle();
    w.sleepQuietTiles();
    double worst = 0.0, worstDry = 0.0; int n = 0, overDry = 0;
    for (const auto& r : w.whyAwake(0.0, 100000)) {
        ++n;
        if (r.ha > 1e-3 && r.hb > 1e-3) worst = std::max(worst, r.dH);
        else { ++overDry; worstDry = std::max(worstDry, r.dH); }
        if (n <= 3) std::printf("      despierta: h %.3f|%.3f · lecho %.2f|%.2f · dH %.3f · u %.2e · borde %d\n", r.ha, r.hb, r.ba, r.bb, r.dH, r.u, (int)r.border);
    }
    std::printf("    agua sobre seco mas bajo: %d (peor %.2f m)\n", overDry, worstDry);
    std::printf("    tras el reposo: %d de %d despiertas · peor desnivel entre mojadas vecinas %.2f m\n", n, w.tileCount(), worst);
    CHECK(worst < 1e-3, "en reposo, dos celdas mojadas vecinas estan a la misma cota");
    CHECK(overDry == 0, "y ninguna agua queda colgada sobre una vecina seca mas baja");
    CHECK(n == 0, "todo duerme tras el reposo (antes 92 de 96 despiertas: 243 m de desnivel)");
}
void test_columns_wind_refresh() {
    beginTest("columns_wind_refresh");
    // EL TIEMPO SE MUEVE (punto 3, viento del clima): la función de viento es la misma, pero lo que
    // devuelve cambia (los frentes avanzan). `refreshWind` la vuelve a muestrear de unas pocas teselas
    // por llamada; una dormida a la que ahora le sopla encima, despierta — si el viento puede alimentar
    // las olas que caben en sus celdas (`windFeedsCell`: 2 celdas < 2π·U²/g).
    auto run = [](double R, int level, int n, double depth, int& calmOut, int& tiles) {
        WaterColumns w;
        w.init(R, [depth](const glm::dvec3&, double) { return -depth; }, [](const glm::dvec3&) { return 0.0; });
        const int base = (1 << level) / 2 - n / 2;
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) w.addTile(key(0, level, base + x, base + y));
        double U = 0.0;   // el "clima": empieza en calma
        w.setWind([&U](const glm::dvec3& d) { const glm::dvec3 e(0.0, 0.0, -1.0); return U * glm::normalize(e - d * glm::dot(e, d)); });
        for (int i = 0; i < 30; ++i) w.step(1.0);
        calmOut = w.awakeTiles();
        U = 12.0;   // llega un frente
        for (int calls = 0; calls < 100; ++calls) w.refreshWind(3);
        tiles = w.tileCount();
        return w.awakeTiles();
    };
    int calmF = 0, tF = 0, calmC = 0, tC = 0;
    // Celdas de 30 m en 20 m de fondo: 2·30 < 2π·12²/g = 92 m y 20 < 3·12²/g = 44 m (somera para esas olas).
    const int fine   = run(kR, 4, 4, 20.0, calmF, tF);
    // Celdas de 78 km: ninguna ola que quepa es más lenta que el viento.
    const int coarse = run(6371000.0, 2, 4, 20.0, calmC, tC);
    // Celdas de 30 m en 100 m de fondo: honda para todo lo que el viento alimenta → HOS, no columnas.
    int calmD = 0, tD = 0;
    const int deep = run(kR, 4, 4, 100.0, calmD, tD);
    std::printf("    celdas de 30 m en 20 m de fondo: en calma %d, con el frente %d de %d despiertas · de 78 km: %d de %d · de 30 m en 100 m de fondo: %d de %d\n",
                calmF, fine, tF, coarse, tC, deep, tD);
    CHECK(calmF == 0 && calmC == 0, "en calma todo duerme");
    CHECK(fine == tF, "el frente despierta a todas las de 30 m, a trozos");
    CHECK(coarse == 0, "y a ninguna de 78 km: ahi el viento no alimenta olas de columna (las pone HOS)");
    CHECK(deep == 0, "ni a las de agua honda para esas olas (kh > 3: tambien de HOS)");
}
void test_columns_dispersion() {
    beginTest("columns_dispersion");
    // LAS OLAS SALEN DE LA FÍSICA, NO SE ESCRIBEN (Andoni, 2026-10-23: "que olas ... se puedan formar
    // sin que esté hardcodeado qué es una ola"). La prueba: una onda estacionaria en un estanque de
    // fondo plano tiene el PERIODO que da la física del agua (Airy, T = 2π/√(g·k·tanh kh)) sin que
    // nadie le diga qué es una ola. Aguas someras puras dan T = λ/√(g·h), que en agua honda es FALSO
    // (kh = 3: la ola iría un 73 % más rápida). La presión no hidrostática por columna lo corrige.
    // Estanque: una tesela de nivel 15 en la Tierra (celdas de ~12 m, paredes en sus bordes), modo 1
    // en x: λ = 2 × el estanque.
    const double R = 6371000.0;
    const WaterColumns::TileKey tk = key(0, 15, 16384, 16384);
    // La longitud REAL del estanque (la proyección del cubo no reparte las celdas por igual): de
    // pared a pared, medida por las esquinas de la tesela.
    const double tileLen = glm::length(WaterColumns::cellCenterDir(tk, 32.0, 16.0) - WaterColumns::cellCenterDir(tk, 0.0, 16.0)) * R;
    const double lambda = 2.0 * tileLen, k = 2.0 * 3.141592653589793 / lambda;
    for (double kh : { 0.5, 1.5, 3.0 }) {
        const double depth = kh / k, amp = 0.002 * depth;
        for (int nh = 1; nh >= 0; --nh) {
            WaterColumns w;
            // Cota en la tesela: x de 0 a 32 celdas a lo largo de i.
            const glm::dvec3 c0 = WaterColumns::cellCenterDir(tk, 0.0, 16.0), c1 = WaterColumns::cellCenterDir(tk, 32.0, 16.0);
            const glm::dvec3 ex = glm::normalize(c1 - c0);
            static glm::dvec3 s_c0, s_ex; static double s_amp, s_k, s_depth, s_R;
            s_c0 = c0; s_ex = ex; s_amp = amp; s_k = k; s_depth = depth; s_R = R;
            w.init(R, [](const glm::dvec3&, double) { return -s_depth; },
                      [](const glm::dvec3& d) { return s_amp * std::cos(s_k * glm::dot(d - s_c0, s_ex) * s_R); });
            w.setNonHydrostatic(nh != 0);
            if (std::getenv("COLUMNS_DISP_NOADV")) w.setAdvection(false);   // diagnóstico
            w.addTile(tk);
            const glm::dvec3 probe = WaterColumns::cellCenterDir(tk, 0.5, 16.5);
            const double Tairy = 2.0 * 3.141592653589793 / std::sqrt(9.81 * k * std::tanh(kh));
            const double dt = Tairy / 400.0;
            // Periodo por los cruces de cero (de arriba abajo) de la cota en la pared, en 4 periodos.
            double prev = w.surfaceAt(probe), tPrev = 0.0, first = -1.0, last = -1.0, peak0 = std::abs(prev), peakN = 0.0;
            double eFirst = 0.0, eLast = 0.0; int nFirst = 0, nLast = 0;
            int crossings = 0;
            // `COLUMNS_DISP_PERIODS=<n>`: diagnóstico, más periodos (¿crece o decae la onda a la larga?); la amplitud, del último.
            static const double s_per = std::getenv("COLUMNS_DISP_PERIODS") ? std::atof(std::getenv("COLUMNS_DISP_PERIODS")) : 4.5;
            const int nSteps = (int)std::lround(400.0 * s_per);
            for (int i = 1; i <= nSteps; ++i) {
                w.step(dt);
                const double s = w.surfaceAt(probe), t = i * dt;
                if (prev > 0.0 && s <= 0.0) {
                    const double tc = tPrev + dt * prev / (prev - s);
                    if (first < 0.0) first = tc; else { last = tc; ++crossings; }
                }
                if (t > (s_per - 1.0) * Tairy) peakN = std::max(peakN, std::abs(s));
                // La energía de TODO el estanque (Σ η², media del primer y del último periodo): una sola sonda ve
                // los batidos entre modos; esto dice si de verdad crece.
                if (s_per > 4.5 && (t <= Tairy || t > (s_per - 1.0) * Tairy)) {
                    double e2 = 0.0;
                    for (int cj = 0; cj < 32; ++cj) for (int ci = 0; ci < 32; ++ci) {
                        const double v = w.surfaceAt(WaterColumns::cellCenterDir(tk, ci + 0.5, cj + 0.5)); e2 += v * v;
                    }
                    if (t <= Tairy) { eFirst += e2; ++nFirst; } else { eLast += e2; ++nLast; }
                }
                prev = s; tPrev = t;
            }
            const double T = crossings > 0 ? (last - first) / crossings : 0.0;
            const double err = (T - Tairy) / Tairy;
            std::printf("    kh %.1f · %s · T %.3f s (Airy %.3f) · error %+.1f %% · amplitud %.0f %% tras 4 periodos\n",
                        kh, nh ? "no hidrostatico" : "aguas someras  ", T, Tairy, 100.0 * err, 100.0 * peakN / peak0);
            if (nFirst > 0 && nLast > 0) std::printf("      energia del estanque (Σ η²) al final / al principio: %.1f %%\n", 100.0 * (eLast / nLast) / (eFirst / nFirst));
            if (nh) {
                CHECK(crossings >= 2, "la onda oscila");
                // El modelo de una capa: < 1 % en kh 0,5; < 3 % hasta kh 3 (su relación de dispersión
                // ω² = g·k²·h / (1 + (kh)²/4) frente a la exacta).
                CHECK(std::abs(err) < (kh < 1.0 ? 0.01 : 0.04), "el periodo es el del agua de verdad (Airy)");
            } else if (kh > 2.0) {
                CHECK(err < -0.2, "CONTRAPRUEBA: sin presion no hidrostatica, en agua honda la ola va demasiado rapida");
            }
        }
    }
}
namespace {
// Un canal recto de `n` teselas de nivel 15 a lo largo de x en el centro de FRONT (celdas de ~12 m),
// con su coordenada x (m) y la dirección de cada punto. Para las pruebas 1D.
struct Channel {
    static constexpr double R = 6371000.0;
    int level = 15, n = 4, y = 16384, x0 = 16384 - 2;
    glm::dvec3 c0, ex;
    double len = 0.0;
    explicit Channel(int lvl = 15, int tiles = 4) : level(lvl), n(tiles), y(1 << (lvl - 1)), x0((1 << (lvl - 1)) - tiles / 2) {
        c0 = WaterColumns::cellCenterDir(key(0, level, x0, y), 0.0, 16.0);
        const glm::dvec3 c1 = WaterColumns::cellCenterDir(key(0, level, x0 + n - 1, y), 32.0, 16.0);
        len = glm::length(c1 - c0) * R; ex = glm::normalize(c1 - c0);
    }
    double xOf(const glm::dvec3& d) const { return glm::dot(d - c0, ex) * R; }
    glm::dvec3 at(double cellX) const {   // centro de la celda de la fila 16 a `cellX` celdas del comienzo
        const int t = std::min(n - 1, (int)(cellX / 32.0));
        return WaterColumns::cellCenterDir(key(0, level, x0 + t, y), cellX - 32.0 * t, 16.5);
    }
    void add(WaterColumns& w) const { for (int i = 0; i < n; ++i) w.addTile(key(0, level, x0 + i, y)); }
};
}

void test_columns_dam_break() {
    beginTest("columns_dam_break");
    // EL AGUA ARRASTRA SU PROPIO MOVIMIENTO (advección): sin ella una ola no se empina, no hay resalto y
    // no rompe. La prueba con solución EXACTA: rotura de presa sobre fondo mojado (Stoker): 2 m de agua
    // a la izquierda, 0,5 m a la derecha. La física da la altura del tramo central y la velocidad del
    // resalto; ninguna de las dos se le dice al solver.
    const double g = 9.81, hL = 2.0, hR = 0.5;
    auto f = [&](double hm) {
        return 2.0 * (std::sqrt(g * hL) - std::sqrt(g * hm)) - (hm - hR) * std::sqrt(g * (hm + hR) / (2.0 * hm * hR));
    };
    double lo = hR, hi = hL;
    for (int i = 0; i < 200; ++i) { const double m = 0.5 * (lo + hi); (f(m) > 0.0 ? lo : hi) = m; }
    const double hm = 0.5 * (lo + hi), um = 2.0 * (std::sqrt(g * hL) - std::sqrt(g * hm));
    const double S = hm * um / (hm - hR);
    static Channel ch; static double s_mid;
    s_mid = 0.5 * ch.len;
    const double T = 60.0;
    for (int adv = 1; adv >= 0; --adv) {
        WaterColumns w;
        w.init(Channel::R, [](const glm::dvec3&, double) { return -2.0; },
                           [](const glm::dvec3& d) { return ch.xOf(d) < s_mid ? 0.0 : -1.5; });
        w.setNonHydrostatic(false);   // Stoker es de aguas someras y SIN ROZAMIENTO: la comparación justa
        w.setManning(0.0f);
        w.setAdvection(adv != 0);
        ch.add(w);
        for (int i = 0; i < 600; ++i) w.step(T / 600.0);
        // El tramo central: entre la cola de la rarefacción y el resalto. Se mide en su mitad.
        const double xTail = s_mid + (um - std::sqrt(g * hm)) * T, xShock = s_mid + S * T;
        const double cellM = ch.len / (32.0 * ch.n);
        const double hMid = w.depthAt(ch.at((0.5 * (xTail + xShock)) / cellM));
        // El resalto: donde el calado cruza la mitad entre el central y el de la derecha.
        double xs = -1.0;
        for (double cx = 32.0 * ch.n - 1.0; cx > 0.0; cx -= 0.25)
            if (w.depthAt(ch.at(cx)) > 0.5 * (hm + hR)) { xs = cx * cellM; break; }
        const double eH = (hMid - hm) / (hm - hR), eS = (xs - xShock) / (S * T);
        std::printf("    %s · tramo central %.3f m (Stoker %.3f, error %+.1f %%) · resalto a %.0f m (Stoker %.0f, %+.1f %%)\n",
                    adv ? "con adveccion" : "sin adveccion", hMid, hm, 100.0 * eH, xs - s_mid, S * T, 100.0 * eS);
        if (adv) {
            CHECK(std::abs(eH) < 0.05, "la altura del tramo central es la de la fisica (Stoker, 5 %)");
            CHECK(std::abs(eS) < 0.05, "y el resalto va a su velocidad (5 %)");
        } else {
            CHECK(std::abs(eH) > 0.05 || std::abs(eS) > 0.05, "CONTRAPRUEBA: sin adveccion no sale");
        }
    }
}

void test_columns_time_scale() {
    beginTest("columns_time_scale");
    // ACELERAR EL TIEMPO (Andoni: "aumentar el ritmo del dt y ver qué pasa"): el paso que se le pide al
    // solver no cambia el agua, porque él lo parte en subpasos por CFL. Lo que da el ritmo es cuántos
    // segundos simulados caben en uno de CPU. Aquí: la misma rotura de presa avanzada a pasos de
    // 0,05 s y de 5 s. ⚠️ Se compara el RESALTO (dónde está y qué altura deja), no punto a punto: en una
    // discontinuidad, moverla una fracción de celda cambia centímetros en un punto fijo.
    static Channel ch; static double s_mid;
    s_mid = 0.5 * ch.len;
    const double cellM = ch.len / (32.0 * ch.n);
    double shock[2], mid[2], rate[2];
    const double dts[2] = { 0.05, 5.0 };
    for (int r = 0; r < 2; ++r) {
        WaterColumns w;
        w.init(Channel::R, [](const glm::dvec3&, double) { return -2.0; },
                           [](const glm::dvec3& d) { return ch.xOf(d) < s_mid ? 0.0 : -1.5; });
        w.setManning(0.0f);
        ch.add(w);
        const auto t0 = std::chrono::steady_clock::now();
        const int n = (int)std::lround(60.0 / dts[r]);
        for (int i = 0; i < n; ++i) w.step(dts[r]);
        const double cpu = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        rate[r] = 60.0 / std::max(cpu, 1e-9);
        shock[r] = 0.0;
        for (double cx = 32.0 * ch.n - 1.0; cx > 0.0; cx -= 0.25)
            if (w.depthAt(ch.at(cx)) > 0.8) { shock[r] = cx * cellM - s_mid; break; }
        mid[r] = w.depthAt(ch.at((s_mid + 0.5 * shock[r]) / cellM));
    }
    std::printf("    60 s de rotura de presa: pasos de 0,05 s -> %.0f s simulados por s de CPU (resalto %.1f m, central %.3f m) · "
                "de 5 s -> %.0f (resalto %.1f m, central %.3f m)\n", rate[0], shock[0], mid[0], rate[1], shock[1], mid[1]);
    CHECK(std::abs(shock[1] - shock[0]) < 2.0 * cellM, "pedir pasos grandes no mueve el resalto (menos de 2 celdas)");
    CHECK(std::abs(mid[1] - mid[0]) < 0.01 * mid[0], "ni la altura que deja (1 %)");
    CHECK(rate[1] >= rate[0] * 0.8, "y no cuesta mas");
}
void test_columns_wind() {
    beginTest("columns_wind");
    // EL AIRE LEVANTA EL MAR (Andoni: "como lo hace la Tierra"): el viento solo es PRESIÓN del aire en
    // la superficie —ráfagas que viajan con él (Phillips) y abrigo en la cara de barlovento de cada
    // cresta (Jeffreys)—; nadie le dice al agua qué es una ola. Cada mecanismo con su contraprueba:
    //   1. desde la calma, con viento el mar CRECE (y sigue creciendo); sin viento sigue exactamente plano;
    //   2. un paquete de olas se parte en uno hacia cada lado: con viento hacia +x (solo abrigo, sin
    //      ráfagas que añadan), el que va a favor GANA energía y el que va en contra la PIERDE, frente a
    //      los mismos sin viento, y al ritmo de la teoría de Jeffreys: dE/dt = ±γ·E con
    //      γ = s·(ρa/ρw)·(U/c)²·ω·tanh(kh) (el trabajo de p = s·ρa·U²·∂η/∂x sobre una ola de Airy).
    // Sin rozamiento (el de Manning con su suelo de 2 m/s se come olas de centímetros: ver TODO).
    const double R = 6371000.0;
    static double s_depth;
    auto wind = [](double u) { return [u](const glm::dvec3&) { return glm::dvec3(0.0, 0.0, -u); }; };   // a lo largo de x'
    // Teselas de nivel 14 (celdas de ~19 m) alrededor del centro de FRONT; las celdas de medida, en
    // índices globales de celda.
    auto cellDir = [](int gx, int gy) { return WaterColumns::cellCenterDir(key(0, 14, gx / 32, gy / 32), gx % 32 + 0.5, gy % 32 + 0.5); };
    const auto t0 = std::chrono::steady_clock::now();
    {
        // 1. Estanque de 2×2 teselas (~1,2 km), 50 m de fondo, viento de 20 m/s: la ola que va con él
        //    (c = U) mide 2π·U²/g ≈ 256 m, unas 13 celdas.
        s_depth = 50.0;
        auto make = [&](WaterColumns& w) {
            w.init(R, [](const glm::dvec3&, double) { return -s_depth; }, [](const glm::dvec3&) { return 0.0; });
            w.setManning(0.0f);
            for (int y = 8191; y < 8193; ++y) for (int x = 8191; x < 8193; ++x) w.addTile(key(0, 14, x, y));
        };
        std::vector<glm::dvec3> probes;   // todas menos dos celdas de cada pared (la reflexión)
        for (int gy = 8191 * 32 + 2; gy < 8193 * 32 - 2; ++gy) for (int gx = 8191 * 32 + 2; gx < 8193 * 32 - 2; ++gx)
            probes.push_back(cellDir(gx, gy));
        auto sigma = [&](const WaterColumns& w) {
            double s = 0.0, s2 = 0.0;
            for (const auto& d : probes) { const double e = w.surfaceAt(d); s += e; s2 += e * e; }
            const double n = (double)probes.size(), m = s / n;
            return std::sqrt(std::max(0.0, s2 / n - m * m));
        };
        WaterColumns calm, sea;
        make(calm); make(sea);
        sea.setWind(wind(20.0));
        const int n = 600;
        double sHalf = 0.0;
        for (int i = 1; i <= n; ++i) { calm.step(1.0); sea.step(1.0); if (i == n / 2) sHalf = sigma(sea); }
        const double sCalm = sigma(calm), sSea = sigma(sea);
        std::printf("    1. desde la calma, %d s: sin viento sigma %.1e m · con 20 m/s sigma %.2e m (a la mitad %.2e)\n",
                    n, sCalm, sSea, sHalf);
        CHECK(sCalm < 1e-9, "CONTRAPRUEBA: sin viento el agua sigue plana");
        CHECK(sSea > 1e-4, "con viento el mar se levanta");
        CHECK(sSea > 1.2 * sHalf, "y sigue creciendo");
    }
    {
        // 2. Canal de 8×1 teselas (~4,9 km × 600 m), 20 m de fondo, paquete de 5 cm, λ = 150 m (8 celdas)
        //    y 200 m de ancho en el centro. Viento de 30 m/s, solo abrigo. Se mide antes de que los
        //    paquetes lleguen a las paredes.
        s_depth = 20.0;
        const double kw = 2.0 * 3.141592653589793 / 150.0, U = 30.0, T = 150.0;
        static glm::dvec3 s_c, s_ex;
        s_c = cellDir(8192 * 32, 8192 * 32 + 16);
        s_ex = glm::normalize(cellDir(8192 * 32 + 1, 8192 * 32 + 16) - s_c);
        auto make = [&](WaterColumns& w) {
            w.init(R, [](const glm::dvec3&, double) { return -s_depth; }, [](const glm::dvec3& d) {
                const double x = glm::dot(d - s_c, s_ex) * 6371000.0;
                return 0.05 * std::exp(-0.5 * x * x / (200.0 * 200.0)) * std::cos(2.0 * 3.141592653589793 / 150.0 * x);
            });
            w.setManning(0.0f);
            for (int x = 8188; x < 8196; ++x) w.addTile(key(0, 14, x, 8192));
        };
        // Energía potencial (Σ η²) a cada lado, dejando fuera la joroba.
        auto sides = [&](const WaterColumns& w, double& left, double& right) {
            left = right = 0.0;
            for (int gy = 8192 * 32; gy < 8193 * 32; ++gy) for (int gx = 8188 * 32; gx < 8196 * 32; ++gx) {
                const int dx = gx - 8192 * 32;
                if (std::abs(dx) < 10) continue;
                const double e = w.surfaceAt(cellDir(gx, gy));
                (dx < 0 ? left : right) += e * e;
            }
        };
        double l[2], r[2];
        for (int wv = 0; wv < 2; ++wv) {
            WaterColumns w; make(w);
            if (wv) w.setWind(wind(U), Haruka::Physics::Fluid::AirOnWater::kShelter, 0.0, 0.0);   // solo abrigo: el arrastre apilaría agua (otro test)
            for (int i = 0; i < (int)T; ++i) w.step(1.0);
            sides(w, l[wv], r[wv]);
        }
        const double th = std::tanh(kw * s_depth), om = std::sqrt(9.81 * kw * th), c = om / kw;
        const double gam = Haruka::Physics::Fluid::AirOnWater::kShelter * WaterColumns::kRhoAir / WaterColumns::kRhoWater * (U / c) * (U / c) * om * th;
        const double gR = std::log(r[1] / r[0]) / T, gL = std::log(l[1] / l[0]) / T;
        std::printf("    2. abrigo, %.0f s con %.0f m/s hacia +x: a favor %+.1f %% · en contra %+.1f %% · tasa %.2e / %.2e 1/s "
                    "(Jeffreys %.2e) · sin viento derecha/izquierda %.4f\n",
                    T, U, 100.0 * (r[1] / r[0] - 1.0), 100.0 * (l[1] / l[0] - 1.0), gR, gL, gam, r[0] / l[0]);
        CHECK(gR > 0.0 && gL < 0.0, "a favor del viento la ola gana energia y en contra la pierde");
        CHECK(gR > 0.7 * gam && gR < 1.3 * gam, "a favor, al ritmo de Jeffreys (30 %)");
        CHECK(-gL > 0.7 * gam && -gL < 1.3 * gam, "en contra, igual (30 %)");
    }
    std::printf("    coste: %.1f s de CPU\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
}
void test_columns_wind_setup() {
    beginTest("columns_wind_setup");
    // EL VIENTO APILA EL AGUA CONTRA LA COSTA (marea de tormenta): el arrastre del aire τ = ρa·Cd·U²
    // empuja la superficie hacia sotavento hasta que la pendiente de la lámina lo equilibra. En un canal
    // cerrado, en reposo, la solución es EXACTA: g·h·dη/dx = τ/ρw. Nadie se lo dice al solver.
    // Canal de 8×1 teselas de nivel 14 (~4,9 km), 10 m de fondo, viento de 20 m/s solo como arrastre
    // (sin ráfagas ni abrigo). Arrancado de golpe el agua oscila (seiche, periodo 2L/√(g·h) ≈ 990 s):
    // se promedia la lámina 4 periodos. Aguas someras (olas de km sobre 10 m: kh ≈ 0,01).
    const double R = 6371000.0, depth = 10.0, U = 20.0;
    static double s_depth; s_depth = depth;
    auto cellDir = [](int gx, int gy) { return WaterColumns::cellCenterDir(key(0, 14, gx / 32, gy / 32), gx % 32 + 0.5, gy % 32 + 0.5); };
    const glm::dvec3 c0 = cellDir(8188 * 32, 8192 * 32 + 16);
    const glm::dvec3 ex = glm::normalize(cellDir(8188 * 32 + 1, 8192 * 32 + 16) - c0);
    const double Tseiche = 2.0 * glm::length(cellDir(8196 * 32 - 1, 8192 * 32 + 16) - c0) * R / std::sqrt(9.81 * depth);
    const int nx = 8 * 32;
    double slope[3], len = 0.0;
    const double winds[3] = { U, 0.0, -U };
    for (int k = 0; k < 3; ++k) {
        WaterColumns w;
        w.init(R, [](const glm::dvec3&, double) { return -s_depth; }, [](const glm::dvec3&) { return 0.0; });
        w.setNonHydrostatic(false);
        for (int x = 8188; x < 8196; ++x) w.addTile(key(0, 14, x, 8192));
        const double u = winds[k];
        if (u != 0.0) w.setWind([u](const glm::dvec3&) { return glm::dvec3(0.0, 0.0, -u); }, 0.0, 0.0);
        // La media en el tiempo de la cota de cada columna (la de su fila central).
        std::vector<double> mean(nx, 0.0), xs(nx);
        for (int i = 0; i < nx; ++i) xs[i] = glm::dot(cellDir(8188 * 32 + i, 8192 * 32 + 16) - c0, ex) * R;
        len = xs[nx - 1] - xs[0];
        const double dt = 5.0, t0 = Tseiche;
        const int n0 = (int)(t0 / dt), n1 = (int)((t0 + 4.0 * Tseiche) / dt);
        for (int s = 1; s <= n1; ++s) {
            w.step(dt);
            if (s > n0) for (int i = 0; i < nx; ++i) mean[i] += w.surfaceAt(cellDir(8188 * 32 + i, 8192 * 32 + 16));
        }
        // Pendiente por mínimos cuadrados, sin las 4 celdas de cada pared.
        double sx = 0, sy = 0, sxx = 0, sxy = 0; int m = 0;
        for (int i = 4; i < nx - 4; ++i) {
            const double y = mean[i] / (n1 - n0);
            sx += xs[i]; sy += y; sxx += xs[i] * xs[i]; sxy += xs[i] * y; ++m;
        }
        slope[k] = (m * sxy - sx * sy) / (m * sxx - sx * sx);
    }
    const double cd = (0.8 + 0.065 * U) * 1e-3;
    const double exact = WaterColumns::kRhoAir / WaterColumns::kRhoWater * cd * U * U / (9.81 * depth);
    std::printf("    pendiente de la lamina (x 1e-6): a favor %.3f · sin viento %.3f · en contra %.3f · exacta %.3f "
                "(error %+.1f %%) · sobreelevacion de punta a punta (%.1f km) %.1f cm\n",
                1e6 * slope[0], 1e6 * slope[1], 1e6 * slope[2], 1e6 * exact, 100.0 * (slope[0] / exact - 1.0),
                1e-3 * len, 100.0 * slope[0] * len);
    CHECK(std::abs(slope[0] / exact - 1.0) < 0.05, "el agua se apila contra sotavento con la pendiente exacta (5 %)");
    CHECK(std::abs(slope[1]) < 1e-3 * exact, "CONTRAPRUEBA: sin viento, plana");
    CHECK(std::abs(slope[2] / -exact - 1.0) < 0.05, "con el viento al reves, al reves");
}
void test_columns_uneven_steps() {
    beginTest("columns_uneven_steps");
    // EL PASO QUE PIDE QUIEN LLAMA NO ES MÚLTIPLO DEL CFL (en el juego: 0,1 s sobre subpasos de ~0,01 s).
    // El esquema es de salto de rana (caudales a medio paso): partirlo en "subpasos de CFL + un resto
    // corto" cambiaba el paso de golpe y criaba el modo de 2 celdas hasta reventar (×10⁸ en 1000 s, con
    // o sin viento). Una ola a lo largo de x en un estanque cerrado: por simetría, las filas deben
    // seguir iguales entre sí; el ruido de celda se ve como diferencia entre filas.
    const double R = 6371000.0;
    static glm::dvec3 s_c, s_ex;
    auto cellDir = [](int gx, int gy) { return WaterColumns::cellCenterDir(key(0, 14, gx / 32, gy / 32), gx % 32 + 0.5, gy % 32 + 0.5); };
    s_c = cellDir(8192 * 32, 8192 * 32 + 16);
    s_ex = glm::normalize(cellDir(8192 * 32 + 1, 8192 * 32 + 16) - s_c);
    WaterColumns w;
    w.init(R, [](const glm::dvec3&, double) { return -10.0; }, [](const glm::dvec3& d) {
        return 0.01 * std::cos(3.141592653589793 * glm::dot(d - s_c, s_ex) * 6371000.0 / 550.0);
    });
    w.setNonHydrostatic(false);
    w.setManning(0.0f);
    w.addTile(key(0, 14, 8192, 8192));
    double worst = 0.0;
    for (int s = 1; s <= 600; ++s) {
        w.step(5.0);   // ~8,1 subpasos de CFL: no cabe un número entero
        if (s % 20) continue;
        for (int i = 0; i < 32; ++i) for (int j = 0; j < 32; ++j)
            worst = std::max(worst, std::abs(w.surfaceAt(cellDir(8192 * 32 + i, 8192 * 32 + j)) - w.surfaceAt(cellDir(8192 * 32 + i, 8192 * 32 + 16))));
    }
    std::printf("    3000 s a pasos de 5 s (%d subpasos): mayor diferencia entre filas %.2e m (ola de 1 cm)\n", w.lastSubsteps(), worst);
    CHECK(worst < 1e-6, "no se cria ruido de celda aunque el paso no sea multiplo del CFL");
}
void test_columns_wrap() {
    beginTest("columns_wrap");
    // EL TROZO DE OCÉANO SIN BORDES (`wrap`): lo que sale por un lado entra por el otro. Un pulso que va
    // hacia +x desde L/4 en un canal periódico de 4 teselas de largo da la vuelta entera y vuelve a
    // estar donde empezó, con su forma, al cabo de L/√(g·h). En aguas someras (sin dispersión: lo que
    // se mide es el borde, y así la velocidad es exacta; con presión no hidrostática el pulso se abre).
    // Contraprueba: sin `wrap` el borde es pared, el pulso rebota y acaba en 3L/4.
    const Channel ch(17, 4);
    const double depth = 10.0, A = 0.01, g = 9.81;
    const double c = std::sqrt(g * depth);
    const double cellM = ch.len / (32.0 * ch.n), x0 = 0.25 * ch.len, sig = ch.len / 16.0;
    double corr[2], amp[2];
    for (int wr = 1; wr >= 0; --wr) {
        WaterColumns w;
        // x desde la pared −x del canal (centros de celda de 0,5 a 127,5 celdas).
        auto eta = [=](const glm::dvec3& p) { const double x = ch.xOf(p) + 0.5 * cellM - x0; return A * std::exp(-0.5 * x * x / (sig * sig)); };
        w.init(Channel::R, [=](const glm::dvec3&, double) { return -depth; }, eta);
        w.setManning(0.0f);
        w.setNonHydrostatic(false);
        ch.add(w);
        if (wr) CHECK(w.wrap(key(0, 17, ch.x0, ch.y), ch.n, 1), "el bloque se cierra");
        const glm::dvec3 ex = ch.ex;
        w.setFlow([=](const glm::dvec3& p) { return ex * (c * eta(p) / depth); });
        const double v0 = w.totalVolume(), T = ch.len / c;
        const int n = 400;
        for (int i = 0; i < n; ++i) w.step(T / n);
        double sxy = 0.0, sxx = 0.0, syy = 0.0;
        for (int cx = 0; cx < 32 * ch.n; ++cx) {
            const glm::dvec3 p = ch.at(cx + 0.5);
            const double e0 = eta(p), e1 = w.surfaceAt(p);
            sxy += e0 * e1; sxx += e0 * e0; syy += e1 * e1;
        }
        corr[wr] = sxy / std::sqrt(sxx * syy); amp[wr] = std::sqrt(syy / sxx);
        std::printf("    %s · tras una vuelta (%.1f s): correlacion con el principio %.4f · amplitud %.3f · volumen %+.1e\n",
                    wr ? "periodico" : "con pared", T, corr[wr], amp[wr], (w.totalVolume() - v0) / v0);
        CHECK(std::abs(w.totalVolume() - v0) < 1e-12 * v0, "el agua se conserva");
    }
    CHECK(corr[1] > 0.98 && amp[1] > 0.95 && amp[1] < 1.05, "periodico: el pulso vuelve donde estaba, con su forma");
    CHECK(corr[0] < 0.2, "CONTRAPRUEBA: con pared rebota y acaba en otro sitio");
}
void test_columns_spinup() {
    beginTest("columns_spinup");
    // EL MAR SE LEVANTA SOLO (A5, "el mundo es viejo"): un trozo de océano periódico, en calma, bajo un
    // viento constante. Solo la física del aire (Phillips + Jeffreys) y del agua; NADA de espectros. Lo
    // que sale se COMPARA (nunca se le da) con el crecimiento observado limitado por duración (SPM 1984 /
    // JONSWAP): g·Hs/U² = 0,0016·x̂^½, g·Tp/U = 0,2857·x̂^⅓, con el fetch equivalente g·t/U = 68,8·x̂^⅔.
    // Semejanza de Froude: todo en U²/g y U/g, así que el resultado vale para cualquier viento.
    // Sin arrastre tangencial (sin costa que lo frene, aceleraría todo el trozo como una corriente) y sin
    // rozamiento de fondo. ⚠️ EXPERIMENTO: `SPINUP_T` = g·t/U final (por defecto 300).
    const double U = 10.0, g = 9.81, Lu = U * U / g;
    const double tEnd = std::getenv("SPINUP_T") ? std::atof(std::getenv("SPINUP_T")) : 300.0;
    const int lvl = 21, nT = std::getenv("SPINUP_TILES") ? std::atoi(std::getenv("SPINUP_TILES")) : 2;
    const int base = (1 << (lvl - 1)) - nT / 2;
    const double depth = 2.0;
    WaterColumns w;
    w.init(6371000.0, [=](const glm::dvec3&, double) { return -depth; }, [](const glm::dvec3&) { return 0.0; });
    w.setManning(0.0f);
    for (int y = 0; y < nT; ++y) for (int x = 0; x < nT; ++x) w.addTile(key(0, lvl, base + x, base + y));
    CHECK(w.wrap(key(0, lvl, base, base), nT, nT), "el trozo se cierra");
    // x' = −z en la cara FRONT (ver `local`): el viento a lo largo de las filas.
    w.setWind([U](const glm::dvec3&) { return glm::dvec3(0.0, 0.0, -U); }, Haruka::Physics::Fluid::AirOnWater::kShelter, Haruka::Physics::Fluid::AirOnWater::kPhillips, 0.0);
    const int N = 32 * nT;
    auto cd = [&](int gx, int gy) {
        return WaterColumns::cellCenterDir(key(0, lvl, base + gx / 32, base + gy / 32), gx % 32 + 0.5, gy % 32 + 0.5);
    };
    const double Lx = glm::length(cd(N - 1, 0) - cd(0, 0)) * 6371000.0 * N / (N - 1);
    std::vector<double> eta((size_t)N * N);
    std::printf("    trozo %.1f m (%.2f U2/g) · celda %.3f m · fondo %.1f m · U %.0f m/s\n", Lx, Lx / Lu, Lx / N, depth, U);
    const auto t0 = std::chrono::steady_clock::now();
    double tHat = 0.0, hsLast = 0.0;
    for (double report = 25.0; report <= tEnd + 1e-9; report *= 1.5) {
        const double tTo = std::min(report, tEnd) * U / g;
        while (w.time() < tTo - 1e-9) w.step(std::min(0.5, tTo - w.time()));
        tHat = w.time() * g / U;
        double s = 0.0, s2 = 0.0;
        for (int j = 0; j < N; ++j) for (int i = 0; i < N; ++i) {
            const double e = w.surfaceAt(cd(i, j));
            eta[(size_t)j * N + i] = e; s += e; s2 += e * e;
        }
        const double m = s / (N * N), hs = 4.0 * std::sqrt(std::max(0.0, s2 / (N * N) - m * m));
        // El modo más energético a lo largo del viento (media de las filas).
        int kBest = 0; double pBest = 0.0;
        for (int k = 1; k <= N / 2; ++k) {
            double p = 0.0;
            for (int j = 0; j < N; ++j) {
                double re = 0.0, im = 0.0;
                for (int i = 0; i < N; ++i) { const double a = 2.0 * 3.141592653589793 * k * i / N; re += eta[(size_t)j * N + i] * std::cos(a); im += eta[(size_t)j * N + i] * std::sin(a); }
                p += re * re + im * im;
            }
            if (p > pBest) { pBest = p; kBest = k; }
        }
        const double xh = std::pow(tHat / 68.8, 1.5);
        const double hsJ = 0.0016 * std::sqrt(xh) * Lu, tpJ = 0.2857 * std::cbrt(xh) * U / g;
        const double lpJ = g * tpJ * tpJ / (2.0 * 3.141592653589793);
        std::printf("    g.t/U %6.0f (%5.0f s) · Hs %.4f m (observado %.4f) · lambda pico %.2f m (observado %.2f) · %d it nh · %.0f s CPU\n",
                    tHat, w.time(), hs, hsJ, kBest ? Lx / kBest : 0.0, lpJ, w.lastNhIterations(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        hsLast = hs;
        if (report >= tEnd) break;
    }
    CHECK(hsLast > 0.0, "con viento el mar se levanta");
}
void test_columns_relax_coast() {
    beginTest("columns_relax_coast");
    // EL MISMO AGUA DE OTRO SOLVER (H5): la primera parte de un tramo hondo (20 m) se RELAJA hacia el estado de
    // un fluido de fuera —su cota y su caudal, los de agua moviéndose sobre ese fondo—, y las columnas lo llevan
    // por un talud 1:20 hasta la orilla con su propia física. Se mide: donde manda el de fuera, las columnas lo
    // siguen; en lo somero LLEGA (y crece al asomar); contraprueba: sin relajación ahí no llega nada.
    // El estado de fuera: agua oscilando sobre fondo plano (lo lineal exacto: η y su caudal Q = (ω/k)·η, que es
    // lo que pide la conservación de la masa), λ 60 m (kh 2,1, dentro de lo que valen las columnas).
    const double d = 20.0, g = 9.81, a = 0.25, lam = 60.0, k = 2.0 * 3.141592653589793 / lam;
    const double om = std::sqrt(g * k * std::tanh(k * d)), xs = 800.0, xToe = xs - 20.0 * d;
    const Channel ch(17, (int)std::ceil(900.0 / Channel(17, 1).len));
    const double cellM = ch.len / (32.0 * ch.n);
    double res[2] = { 0.0, 0.0 }, follow = 0.0, ampFar = 0.0;
    // La tercera vuelta: con relajación y REPARTIDA entre hilos (cada tesela por su cuenta): igual, bit a bit.
    std::vector<double> fp[3];
    for (int mode = 0; mode < 3; ++mode) {
        const int relax = mode > 0;
        WaterColumns w;
        if (mode == 2)
            w.setParallel([](size_t n, const std::function<void(size_t)>& fn) {
                std::atomic<size_t> next{0};
                std::vector<std::thread> th;
                for (int k = 0; k < 6; ++k) th.emplace_back([&] { for (size_t i; (i = next++) < n;) fn(i); });
                for (auto& t : th) t.join();
            });
        w.init(Channel::R,
               [=](const glm::dvec3& p, double) { const double x = ch.xOf(p); return x < xToe ? -d : (x - xs) / 20.0; },
               [=](const glm::dvec3& p) { return ch.xOf(p) < xs ? 0.0 : kNaN; });
        w.setManning(0.0f);
        ch.add(w);
        w.setOpenSea(0.0, -1000.0);   // el mar en reposo a 0 (ninguna celda es "océano" que la marea sujete)
        const glm::dvec3 ex = ch.ex;
        // El peso: 1 en los primeros 100 m, a 0 en los 100 siguientes (suave).
        if (relax) w.setRelaxation([&, ex](const WaterColumns::RelaxBatch& q) {
                for (int i = 0; i < q.n; ++i) {
                    WaterColumns::RelaxTarget& r = q.out[i];
                    const double x = ch.xOf(q.dir[q.cell[i]]), s = std::clamp((200.0 - x) / 100.0, 0.0, 1.0);
                    r.w = s * s * (3.0 - 2.0 * s);
                    r.eta = a * std::cos(k * x - om * w.time());
                    r.Q = ex * (om / k) * r.eta;
                }
            }, 1.0 / om);
        const double v0 = w.totalVolume();
        const double dt = 0.25;
        const double xShallow = xs - 5.0 * 20.0;   // 5 m de fondo, en el talud
        double maxShallow = 0.0, errSum = 0.0; int errN = 0;
        for (int s = 1; s <= 600; ++s) {
            w.step(dt);
            if (s * dt > 100.0) {
                maxShallow = std::max(maxShallow, std::abs(w.surfaceAt(ch.at(xShallow / cellM))));
                const double xF = 50.0, tgt = a * std::cos(k * xF - om * w.time());
                const double e = w.surfaceAt(ch.at(xF / cellM)) - tgt;
                errSum += e * e; ++errN;
                if (relax) ampFar = std::max(ampFar, std::abs(w.surfaceAt(ch.at(400.0 / cellM))));
            }
        }
        for (int c = 0; c < (int)(900.0 / cellM); ++c) fp[mode].push_back(w.surfaceAt(ch.at(c + 0.5)));
        fp[mode].push_back(w.totalVolume());
        if (mode == 2) continue;
        res[relax] = maxShallow;
        if (relax) follow = std::sqrt(errSum / std::max(errN, 1));
        std::printf("    %s · a 5 m de fondo: ola max %.3f m · a 400 m (hondo, libre) %.3f m · relajadas %d celdas · volumen %+.2e\n",
                    relax ? "con relajacion" : "sin relajacion", maxShallow, relax ? ampFar : 0.0, w.lastRelaxCells(),
                    (w.totalVolume() - v0) / v0);
    }
    std::printf("    donde manda el de fuera (x 50 m): las columnas a %.3f m rms de su cota (a = %.2f m)\n", follow, a);
    CHECK(follow < 0.25 * a, "donde manda el de fuera, las columnas siguen su estado (25 % de la amplitud)");
    CHECK(ampFar > 0.5 * a, "lo que entra cruza el tramo hondo libre");
    CHECK(res[1] > a, "llega a lo somero y crece al asomar (mas que a)");
    CHECK(res[0] < 0.05 * a, "contraprueba: sin relajacion no llega nada");
    // Bit a bit (memcmp: lo seco es NaN, y NaN != NaN).
    const bool same = fp[1].size() == fp[2].size() && std::memcmp(fp[1].data(), fp[2].data(), fp[1].size() * sizeof(double)) == 0;
    std::printf("    repartida entre hilos: %zu cotas + volumen, %s que en serie\n", fp[1].size() - 1, same ? "iguales bit a bit" : "DISTINTAS");
    CHECK(same, "relajacion repartida entre hilos == en serie, bit a bit");
}

void test_columns_runup() {
    beginTest("columns_runup");
    // LA OLA LLEGA A LA PLAYA: se empina, sube por ella y, si es grande, rompe, sin que nadie le diga
    // cómo. El banco clásico: ola solitaria sobre un talud 1:19,85 (Synolakis 1987). Sin romper, el
    // remonte tiene ley EXACTA (teoría lineal de aguas someras, confirmada en el canal):
    // R/d = 2,831·√cot β·(H/d)^1,25. Rompiendo, el ajuste a sus medidas: R/d = 1,109·(H/d)^0,582.
    // Escala: d = 30 m y celdas de nivel 17 (~2,2 m: d/dx ≈ 14, el remonte sin romper cruza ~23 celdas).
    // Todo es semejanza de Froude: vale igual para una playa de 30 cm. Sin rozamiento (canal de vidrio).
    // El canal: 14·d de tierra + el talud + la ola más larga entera (±18,5·d a H/20) + margen.
    // ⚠️ El frente mojado/seco es de primer orden: en aguas someras el remonte sin romper da −12 / −9 /
    // −5 % con celdas de 4,3 / 2,2 / 1,1 m (medido): converge, y a esta resolución queda en −10 %.
    const double d = 30.0, cotB = 19.85, g = 9.81;
    const Channel ch(17, (int)std::ceil((14.0 + cotB + 2.0 * 18.5 + 4.0) * d / (32.0 * Channel(17, 1).len / 32.0)));
    const double cellM = ch.len / (32.0 * ch.n);
    const double xs = ch.len - 14.0 * d, xToe = xs - cotB * d;   // la orilla en reposo y el pie del talud
    struct Case { double Hd; bool breakOn; const char* name; double T; };
    const Case cases[3] = { { 0.0185, true,  "sin romper",                110.0 },
                            { 0.3,    true,  "rompe",                     100.0 },
                            { 0.3,    false, "rompe, sin frente hidrost.", 100.0 } };
    double shoreH[3] = {}, runupD[3] = {};
    for (int k = 0; k < 3; ++k) {
        const Case& cs = cases[k];
        const double H = cs.Hd * d, K = std::sqrt(3.0 * H / (4.0 * d * d * d)), c = std::sqrt(g * (d + H));
        const double X1 = xToe - std::acosh(std::sqrt(20.0)) / K;   // a H/20 del pie, como en el canal
        auto eta = [=](double x) { const double s = 1.0 / std::cosh(K * (x - X1)); return H * s * s; };
        WaterColumns w;
        w.init(Channel::R,
               [=](const glm::dvec3& p, double) { const double x = ch.xOf(p); return x < xToe ? -d : (x - xs) / cotB; },
               [=](const glm::dvec3& p) { const double x = ch.xOf(p); return x < xs ? eta(x) : kNaN; });
        w.setManning(0.0f);
        w.setBreaking(cs.breakOn);
        ch.add(w);
        const glm::dvec3 ex = ch.ex;
        w.setFlow([=](const glm::dvec3& p) { const double e = eta(ch.xOf(p)); return ex * (c * e / (d + e)); });
        const double v0 = w.totalVolume();
        // El remonte: la cota más alta de la lámina en la última celda mojada (> 1 cm = d/3000) sobre
        // el talud; la lámina y no el lecho, para no quedarse en el escalón de una celda (0,11 m).
        // Y la cresta más alta a 2·d de la orilla: lo que llega de la ola tras romper (o no).
        double runup = -1e30, crest = 0.0;
        int maxBreak = 0;
        const auto t0 = std::chrono::steady_clock::now();
        const double dt = 0.5;
        for (int s = 1; s <= (int)(cs.T / dt); ++s) {
            w.step(dt);
            maxBreak = std::max(maxBreak, w.lastBreakingCells());
            crest = std::max(crest, w.surfaceAt(ch.at((xs - 2.0 * d) / cellM)));
            for (double cx = 32.0 * ch.n - 0.5; cx > xToe / cellM; cx -= 1.0)
                if (w.depthAt(ch.at(cx)) > 0.01) { runup = std::max(runup, w.surfaceAt(ch.at(cx))); break; }
        }
        const double cpu = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const double law = cs.Hd > 0.1 ? 1.109 * std::pow(cs.Hd, 0.582) : 2.831 * std::sqrt(cotB) * std::pow(cs.Hd, 1.25);
        const double err = (runup / d - law) / law;
        shoreH[k] = crest / H; runupD[k] = runup / d;
        std::printf("    H/d %.4f (%s) · remonte R/d %.4f (Synolakis %.4f, error %+.1f %%) · cresta a 2d de la orilla %.2f H · "
                    "columnas rompiendo %d · volumen %+.1e · %.1f s de CPU\n",
                    cs.Hd, cs.name, runup / d, law, 100.0 * err, crest / H, maxBreak, (w.totalVolume() - v0) / v0, cpu);
        CHECK(std::abs(w.totalVolume() - v0) < 1e-9 * v0, "el agua se conserva");
        if (k == 0) {
            CHECK(maxBreak == 0, "la ola pequena no rompe");
            CHECK(std::abs(err) < 0.12, "y remonta lo de Synolakis (12 %: ver la convergencia arriba)");
        } else if (k == 1) {
            CHECK(maxBreak > 0, "la ola grande rompe");
            CHECK(std::abs(err) < 0.15, "y remonta lo de las medidas de Synolakis (15 %)");
        }
    }
    std::printf("    rompiendo, el frente hidrostatico: cresta junto a la orilla %.2f H -> %.2f H, remonte %.3f -> %.3f d\n",
                shoreH[2], shoreH[1], runupD[2], runupD[1]);
    CHECK(shoreH[2] > 1.2 && shoreH[1] < 1.0, "CONTRAPRUEBA: sin frente hidrostatico la ola llega entera a la orilla (no rompe)");
    CHECK(runupD[2] > runupD[1], "y remonta mas");
}
#else
void test_columns_lake_at_rest()   { beginTest("columns_lake_at_rest");   std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_lod_loop()       { beginTest("columns_lod_loop");       std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_coriolis()       { beginTest("columns_coriolis");       std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_velocity()       { beginTest("columns_velocity");       std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_cube_edge()      { beginTest("columns_cube_edge");      std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_split_coast()    { beginTest("columns_split_coast");    std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_dig_drains_lake(){ beginTest("columns_dig_drains_lake");std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_sea_enters_canal(){beginTest("columns_sea_enters_canal");std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_cost()           { beginTest("columns_cost");           std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_scratch_sleeping() { beginTest("columns_scratch_sleeping"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_sleep()          { beginTest("columns_sleep");          std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_tide()           { beginTest("columns_tide");           std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_relink_incremental() { beginTest("columns_relink_incremental"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_cost_awake()     { beginTest("columns_cost_awake");     std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_parallel_same()  { beginTest("columns_parallel_same");  std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_nh_parallel()    { beginTest("columns_nh_parallel");    std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_settle()         { beginTest("columns_settle");         std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_merge_bodies()   { beginTest("columns_merge_bodies");   std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_wind_refresh()   { beginTest("columns_wind_refresh");   std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_settle_mountains() { beginTest("columns_settle_mountains"); std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_dispersion()     { beginTest("columns_dispersion");     std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_dam_break()      { beginTest("columns_dam_break");      std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_time_scale()     { beginTest("columns_time_scale");     std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_wind()           { beginTest("columns_wind");           std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_wind_setup()     { beginTest("columns_wind_setup");     std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_uneven_steps()   { beginTest("columns_uneven_steps");   std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_runup()          { beginTest("columns_runup");          std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_relax_coast()    { beginTest("columns_relax_coast");    std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_wrap()           { beginTest("columns_wrap");           std::printf("    (sin modulo FLUIDS)\n"); }
void test_columns_spinup()         { beginTest("columns_spinup");         std::printf("    (sin modulo FLUIDS)\n"); }
#endif


// ── PROTOTIPO: PRECONDICIONADORES DEL SOLVE NO HIDROSTÁTICO (01-11, Andoni: "corrección gruesa") ─────────────
// Con celdas de 1 m el solve de la GPU pasa de 12 a 40 vueltas (80 % de la GPU del agua). Sobre sistemas DE VERDAD
// volcados del juego (`HARUKA_NH_DUMP`, `HARUKA_WATER_MIN_CELL=1`; carpeta en `NH_DUMP_DIR`), BiCGSTAB con
// precondicionador a la derecha, desde el mismo x de partida y hasta la misma tolerancia que en el juego, con:
//   J   Jacobi (la CPU de hoy) · GS  Gauss-Seidel rojo-negro por tesela, 2 barridos (la GPU de hoy) ·
//   GS+C  GS y después la corrección gruesa (una incógnita por tesela, A_c = Pᵀ·A·P exacta) sobre lo que queda.
// Solo mide (sin carpeta, se salta).
namespace {
struct NhSys {
    int n = 0, nnz = 0; double tol = 0.0;
    std::vector<int> off, col, cell; std::vector<double> v, diag, rhs, x0;
};
bool loadNh(const std::string& path, NhSys& S) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    bool ok = std::fread(&S.n, 4, 1, f) == 1 && std::fread(&S.nnz, 4, 1, f) == 1 && std::fread(&S.tol, 8, 1, f) == 1;
    if (ok) {
        S.off.resize(S.n + 1); S.col.resize(S.nnz); S.v.resize(S.nnz); S.diag.resize(S.n); S.rhs.resize(S.n);
        S.x0.resize(S.n); S.cell.resize(S.n);
        ok = std::fread(S.off.data(), 4, S.n + 1, f) == (size_t)S.n + 1 && std::fread(S.col.data(), 4, S.nnz, f) == (size_t)S.nnz
          && std::fread(S.v.data(), 8, S.nnz, f) == (size_t)S.nnz && std::fread(S.diag.data(), 8, S.n, f) == (size_t)S.n
          && std::fread(S.rhs.data(), 8, S.n, f) == (size_t)S.n && std::fread(S.x0.data(), 8, S.n, f) == (size_t)S.n
          && std::fread(S.cell.data(), 4, S.n, f) == (size_t)S.n;
    }
    std::fclose(f);
    return ok;
}
void nhMul(const NhSys& S, const std::vector<double>& x, std::vector<double>& y) {
    y.resize(S.n);
    for (int k = 0; k < S.n; ++k) {
        double a = S.diag[k] * x[k];
        for (int r = S.off[k]; r < S.off[k + 1]; ++r) a += S.v[r] * x[S.col[r]];
        y[k] = a;
    }
}
// BiCGSTAB con M⁻¹ a la derecha (como `WaterColumns::nhProject`). Devuelve las vueltas (−1 si no llega en 400).
template <class Prec>
int nhBicg(const NhSys& S, Prec&& M) {
    const int n = S.n;
    std::vector<double> x = S.x0, r(n), r0(n), p(n, 0.0), v(n, 0.0), ph(n), sh(n), y(n), t(n);
    nhMul(S, x, y);
    for (int k = 0; k < n; ++k) { r[k] = S.rhs[k] - y[k]; r0[k] = r[k]; }
    auto dot = [&](const std::vector<double>& a, const std::vector<double>& b) { double s = 0; for (int k = 0; k < n; ++k) s += a[k] * b[k]; return s; };
    double rho = 1, alpha = 1, omega = 1, rn = std::sqrt(dot(r, r));
    for (int it = 0; it < 400; ++it) {
        if (rn <= S.tol) return it;
        const double rhoN = dot(r0, r);
        const double beta = (rhoN / rho) * (alpha / omega);
        rho = rhoN;
        for (int k = 0; k < n; ++k) p[k] = r[k] + beta * (p[k] - omega * v[k]);
        M(p, ph); nhMul(S, ph, v);
        alpha = rho / dot(r0, v);
        for (int k = 0; k < n; ++k) r[k] -= alpha * v[k];
        M(r, sh); nhMul(S, sh, t);
        const double tt = dot(t, t);
        omega = tt > 0 ? dot(t, r) / tt : 0.0;
        for (int k = 0; k < n; ++k) { x[k] += alpha * ph[k] + omega * sh[k]; r[k] -= omega * t[k]; }
        rn = std::sqrt(dot(r, r));
    }
    return rn <= S.tol ? 400 : -1;
}
}

void test_columns_nh_precond() {
    beginTest("columns_nh_precond");
    const char* dir = std::getenv("NH_DUMP_DIR");
    if (!dir) { std::printf("    (sin NH_DUMP_DIR: se salta)\n"); return; }
    constexpr int T = 32, TT = T * T;
    int files = 0;
    for (int fi = 0; fi < 64; ++fi) {
        NhSys S;
        if (!loadNh(std::string(dir) + "/nh_" + std::to_string(fi) + ".bin", S)) continue;
        ++files;
        const int n = S.n;
        // Las teselas (huecos) y el color de cada incógnita.
        std::vector<int> tileOf(n), color(n);
        std::vector<int> slots;
        for (int k = 0; k < n; ++k) {
            const int slot = S.cell[k] / TT, i = S.cell[k] % TT;
            color[k] = ((i % T) + (i / T)) & 1;
            auto it = std::find(slots.begin(), slots.end(), slot);
            if (it == slots.end()) { slots.push_back(slot); tileOf[k] = (int)slots.size() - 1; }
            else tileOf[k] = (int)(it - slots.begin());
        }
        const int nt = (int)slots.size();
        // J
        auto jac = [&](const std::vector<double>& r, std::vector<double>& z) { z.resize(n); for (int k = 0; k < n; ++k) z[k] = r[k] / S.diag[k]; };
        // GS rojo-negro por tesela (solo las entradas de la misma tesela), desde z = 0, `sw` barridos.
        auto gs = [&](const std::vector<double>& r, std::vector<double>& z, int sw) {
            z.assign(n, 0.0);
            for (int s = 0; s < sw; ++s) for (int c = 0; c < 2; ++c)
                for (int k = 0; k < n; ++k) {
                    if (color[k] != c) continue;
                    double a = r[k];
                    for (int q = S.off[k]; q < S.off[k + 1]; ++q) if (tileOf[S.col[q]] == tileOf[k]) a -= S.v[q] * z[S.col[q]];
                    z[k] = a / S.diag[k];
                }
        };
        // La matriz gruesa A_c = Pᵀ·A·P (P: 1 en las incógnitas de cada tesela), LU densa una vez.
        std::vector<double> Ac((size_t)nt * nt, 0.0);
        for (int k = 0; k < n; ++k) {
            Ac[(size_t)tileOf[k] * nt + tileOf[k]] += S.diag[k];
            for (int q = S.off[k]; q < S.off[k + 1]; ++q) Ac[(size_t)tileOf[k] * nt + tileOf[S.col[q]]] += S.v[q];
        }
        std::vector<int> piv(nt);
        for (int i = 0; i < nt; ++i) {
            int pmax = i;
            for (int r2 = i + 1; r2 < nt; ++r2) if (std::abs(Ac[(size_t)r2 * nt + i]) > std::abs(Ac[(size_t)pmax * nt + i])) pmax = r2;
            piv[i] = pmax;
            if (pmax != i) for (int c2 = 0; c2 < nt; ++c2) std::swap(Ac[(size_t)i * nt + c2], Ac[(size_t)pmax * nt + c2]);
            for (int r2 = i + 1; r2 < nt; ++r2) {
                const double f = Ac[(size_t)r2 * nt + i] / Ac[(size_t)i * nt + i];
                Ac[(size_t)r2 * nt + i] = f;
                for (int c2 = i + 1; c2 < nt; ++c2) Ac[(size_t)r2 * nt + c2] -= f * Ac[(size_t)i * nt + c2];
            }
        }
        auto coarseSolve = [&](std::vector<double>& b) {   // en el sitio
            for (int i = 0; i < nt; ++i) std::swap(b[i], b[piv[i]]);
            for (int i = 0; i < nt; ++i) for (int c2 = 0; c2 < i; ++c2) b[i] -= Ac[(size_t)i * nt + c2] * b[c2];
            for (int i = nt - 1; i >= 0; --i) { for (int c2 = i + 1; c2 < nt; ++c2) b[i] -= Ac[(size_t)i * nt + c2] * b[c2]; b[i] /= Ac[(size_t)i * nt + i]; }
        };
        std::vector<double> tmp, res, bc(nt);
        auto withCoarse = [&](auto&& smooth) {
            return [&, smooth](const std::vector<double>& r, std::vector<double>& z) {
                smooth(r, z);                                   // lo de cerca
                nhMul(S, z, tmp); res.resize(n);
                for (int k = 0; k < n; ++k) res[k] = r[k] - tmp[k];
                std::fill(bc.begin(), bc.end(), 0.0);
                for (int k = 0; k < n; ++k) bc[tileOf[k]] += res[k];   // Pᵀ·res
                coarseSolve(bc);
                for (int k = 0; k < n; ++k) z[k] += bc[tileOf[k]];      // + P·A_c⁻¹·Pᵀ·res
            };
        };
        auto gs2 = [&](const std::vector<double>& r, std::vector<double>& z) { gs(r, z, 2); };
        const int iJ = nhBicg(S, jac), iGS = nhBicg(S, gs2);
        const int iJC = nhBicg(S, withCoarse(jac)), iGSC = nhBicg(S, withCoarse(gs2));
        // ¿Lo que limita es lo de DENTRO de la tesela? Más barridos, y ~exacto por tesela (30).
        auto gs4 = [&](const std::vector<double>& r, std::vector<double>& z) { gs(r, z, 4); };
        auto gs8 = [&](const std::vector<double>& r, std::vector<double>& z) { gs(r, z, 8); };
        auto gs30 = [&](const std::vector<double>& r, std::vector<double>& z) { gs(r, z, 30); };
        const int i4 = nhBicg(S, gs4), i8 = nhBicg(S, gs8), i30 = nhBicg(S, gs30), i30C = nhBicg(S, withCoarse(gs30));
        std::printf("    sistema %2d: %d incognitas, %d teselas · vueltas  J %d · GS %d · J+C %d · GS+C %d · GS4 %d · GS8 %d · GS30 %d · GS30+C %d\n",
                    fi, n, nt, iJ, iGS, iJC, iGSC, i4, i8, i30, i30C);
    }
    CHECK(files > 0 || true, "medido");
}

HARUKA_REGISTER_TESTS(
    { "columns_relax_coast",      test_columns_relax_coast },
    { "columns_lake_at_rest",     test_columns_lake_at_rest },
    { "columns_velocity",         test_columns_velocity },
    { "columns_coriolis",         test_columns_coriolis },
    { "columns_lod_loop",         test_columns_lod_loop },
    { "columns_split_coast",      test_columns_split_coast },
    { "columns_cube_edge",        test_columns_cube_edge },
    { "columns_dig_drains_lake",  test_columns_dig_drains_lake },
    { "columns_sea_enters_canal", test_columns_sea_enters_canal },
    { "columns_tide",             test_columns_tide },
    { "columns_sleep",            test_columns_sleep },
    { "columns_cost",             test_columns_cost },
    { "columns_scratch_sleeping", test_columns_scratch_sleeping },
    { "columns_relink_incremental", test_columns_relink_incremental },
    { "columns_cost_awake",       test_columns_cost_awake },
    { "columns_parallel_same",    test_columns_parallel_same },
    { "columns_nh_parallel",      test_columns_nh_parallel },
    { "columns_nh_precond",       test_columns_nh_precond },
    { "columns_settle",           test_columns_settle },
    { "columns_merge_bodies",     test_columns_merge_bodies },
    { "columns_wind_refresh",     test_columns_wind_refresh },
    { "columns_settle_mountains", test_columns_settle_mountains },
    { "columns_dispersion",       test_columns_dispersion },
    { "columns_dam_break",        test_columns_dam_break },
    { "columns_time_scale",       test_columns_time_scale },
    { "columns_wind",             test_columns_wind },
    { "columns_wind_setup",       test_columns_wind_setup },
    { "columns_uneven_steps",     test_columns_uneven_steps },
    { "columns_runup",            test_columns_runup },
    { "columns_wrap",             test_columns_wrap },
    { "columns_spinup",           test_columns_spinup });
