// ================================================================================================
// ASENTAMIENTOS (`World/Settlement/SettlementLayout`): un plano del editor puesto sobre el planeta.
//
//   · GEO: el 0,0 del plano cae en (lat, −lon del mapa) y el ESTE del plano es el este del MAPA
//     (longitud del juego decreciente). Contraprueba: con el signo de la longitud al revés, una casa al
//     este del ancla saldría al oeste.
//   · Cada edificio en pie, con SU vertical; los nietos rígidos con su padre (distancias del plano).
//   · Suelo: allanado = plataforma a la cota del edificio (el terreno, tras ella, está a esa cota bajo
//     la huella); acantilado = cimiento (zócalo de la cota al pie), el terreno intacto.
//   · Y sobre los DATOS REALES de la capital (Survival/assets/settlements/capital), si están.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/Settlement/SettlementLayout.h"
#include "Haruka/World/Settlement/SettlementSystem.h"
#include "Haruka/Core/Modules.h"
#include "Haruka/Physics/PhysicsEngine.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include "Haruka/World/Terrain/TerrainDetail.h"
#include "Haruka/World/Terrain/TerrainLOD.h"

using namespace Haruka::World;
using namespace Haruka::World::Settlement;

namespace {

constexpr double kR = 6371000.0;
constexpr double kDeg = 3.14159265358979323846 / 180.0;

const char* kJson = R"({
 "format": "haruka-settlement", "version": 1, "name": "test",
 "geo": { "latDeg": -41.0, "lonDeg": -130.22, "headingDeg": 0.0, "scale": 1.0, "radiusM": 6371000.0 },
 "models": [
  { "name": "site",  "lods": [ { "detail": 0, "file": "models/site.lod0.glb" } ], "collision": 0,
    "bounds": { "min": [-500, -500, 0], "max": [500, 500, 1] } },
  { "name": "house", "lods": [ { "detail": 0, "file": "models/house.lod0.glb" }, { "detail": 1, "file": "models/house.lod1.glb" } ],
    "collision": 1, "bounds": { "min": [-10, -6, 0], "max": [10, 6, 9] },
    "footprint": [ [-10, -6], [10, -6], [10, 6], [-10, 6] ] },
  { "name": "column", "lods": [ { "detail": 0, "file": "models/column.lod0.glb" } ], "collision": 0,
    "bounds": { "min": [-0.4, -0.4, 0], "max": [0.4, 0.4, 5] } }
 ],
 "placements": [
  { "model": 0, "parent": -1, "position": [0, 0, 0], "rotationDeg": 0 },
  { "model": 1, "parent": 0, "position": [200, 0, 0], "rotationDeg": 30 },
  { "model": 2, "parent": 1, "position": [208, 3, 2], "rotationDeg": 30 },
  { "model": 1, "parent": 0, "position": [-300, 100, 0], "rotationDeg": 0 }
 ]
})";

double gameLon(const glm::dvec3& d) { return std::atan2(d.z, d.x) * 180.0 / 3.14159265358979323846; }
double lat(const glm::dvec3& d) { return std::asin(glm::clamp(d.y, -1.0, 1.0)) * 180.0 / 3.14159265358979323846; }

bool orthonormalRightHanded(const glm::dmat3& m) {
    const double e = 1e-9;
    return std::abs(glm::length(m[0]) - 1) < e && std::abs(glm::length(m[1]) - 1) < e && std::abs(glm::length(m[2]) - 1) < e
        && std::abs(glm::dot(m[0], m[1])) < e && std::abs(glm::dot(m[1], m[2])) < e && std::abs(glm::dot(m[0], m[2])) < e
        && glm::determinant(m) > 0.0;
}

} // namespace

void test_settlement_geo_and_rigid() {
    Data d; std::string err;
    CHECK(parseSettlement(kJson, "/x", d, err), "lee el settlement.json de prueba");
    if (d.placements.size() != 4) return;
    const Layout L = layoutSettlement(d, kR, [](const glm::dvec3&) { return 50.0; });

    const glm::dvec3 site = glm::normalize(L.placed[0].origin);
    std::printf("    sitio en lat %.6f, lon juego %.6f (esperado -41, +130.22)\n", lat(site), gameLon(site));
    CHECK(std::abs(lat(site) + 41.0) < 1e-9 && std::abs(gameLon(site) - 130.22) < 1e-9, "el 0,0 del plano cae en (lat, -lon del mapa)");

    const glm::dvec3 house = glm::normalize(L.placed[1].origin);
    CHECK(gameLon(house) < gameLon(site), "una casa al ESTE del plano esta al este del MAPA: longitud del juego menor");
    CHECK(std::abs(lat(house) - lat(site)) < 1e-6, "y a la misma latitud (y = 0 en el plano)");
    const double arc = 2.0 * std::asin(0.5 * glm::length(house - site)) * kR;   // por la cuerda: acos pierde precision cerca de 1
    std::printf("    casa a %.4f m del sitio por el circulo maximo (plano: 200)\n", arc);
    CHECK(std::abs(arc - 200.0) < 1e-6, "la distancia del plano se conserva (circulo maximo exacto)");

    for (size_t i = 0; i < L.placed.size(); ++i)
        CHECK(orthonormalRightHanded(L.placed[i].rot), "giro de cada pieza: ortonormal y dextrogiro");
    CHECK(glm::length(L.placed[1].rot[1] - house) < 1e-12, "el edificio en pie con SU vertical (no la del ancla)");
    CHECK(L.placed[1].onGround && !L.placed[2].onGround && L.placed[0].site, "sitio / en el suelo / sobre otra pieza");

    // La columna, rígida con su casa: a sqrt(8² + 3²) en horizontal y 2 m arriba.
    const glm::dvec3 rel = L.placed[2].origin - L.placed[1].origin;
    const double up = glm::dot(rel, L.placed[1].up), horiz = glm::length(rel - L.placed[1].up * up);
    std::printf("    columna respecto a su casa: %.6f m horizontal, %.6f m arriba (plano: %.6f, 2)\n", horiz, up, std::sqrt(73.0));
    CHECK(std::abs(horiz - std::sqrt(73.0)) < 1e-6 && std::abs(up - 2.0) < 1e-6, "los hijos van rigidos con su padre");
    CHECK(std::abs(L.placed[1].groundM - 50.0) < 1e-9, "suelo llano: el edificio a la cota del terreno");
    CHECK(L.flattened == 2 && L.founded == 0 && L.pads.size() == 2, "suelo llano: dos plataformas, ningun cimiento");
}

void test_settlement_ground_rules() {
    Data d; std::string err;
    CHECK(parseSettlement(kJson, "/x", d, err), "lee el settlement.json de prueba");
    if (d.placements.size() != 4) return;
    // Terreno ondulado (±2 m) a 50 m, con un ACANTILADO de 20 m que corta la casa 3 (al oeste, en x = -300).
    const glm::dvec3 A = dirFromLatLon(-41.0, 130.22);
    glm::dvec3 E, N; Terrain::tangentFrame(A, E, N);
    auto ground = [&](const glm::dvec3& dir) {
        const double e = glm::dot(dir - A, E) * kR, n = glm::dot(dir - A, N) * kR;
        return 50.0 + 2.0 * std::sin(e * 0.3) * std::cos(n * 0.2) + (e < -300.0 ? 20.0 : 0.0);
    };
    const Layout L = layoutSettlement(d, kR, ground);
    std::printf("    allanados %d · cimientos %d · zocalos %zu\n", L.flattened, L.founded, L.plinths.size());
    CHECK(L.flattened == 1 && L.founded == 1 && L.plinths.size() == 1, "ondulado = plataforma; acantilado = cimiento");

    // Tras la plataforma, el terreno bajo la huella de la casa 1 está a SU cota.
    Terrain::TerrainPads pads; pads.setRadius(kR);
    pads.addGroup(L.pads);
    const Placed& h1 = L.placed[1];
    double worst = 0.0, before = 0.0;
    for (int i = -8; i <= 8; ++i)
        for (int j = -4; j <= 4; ++j) {
            const double a = glm::radians(30.0);
            const double x = i, y = j;   // dentro de la huella de 20 x 12
            const double e = x * std::cos(a) - y * std::sin(a), n = x * std::sin(a) + y * std::cos(a);
            const glm::dvec3 dir = glm::normalize(glm::normalize(h1.origin) + (h1.east * e + h1.north * n) / kR);
            const double g = ground(dir);
            before = std::max(before, std::abs(g - h1.groundM));
            worst = std::max(worst, std::abs((double)pads.apply(dir, kR, (float)g) - h1.groundM));
        }
    std::printf("    bajo la casa: |suelo - cota| antes %.2f m, con la plataforma %.4f m\n", before, worst);
    CHECK(before > 0.5, "CONTRAPRUEBA: sin plataforma el suelo bajo la casa no esta a su cota");
    CHECK(worst < 0.01, "con la plataforma el suelo bajo la casa esta a su cota (float: cm)");

    // El cimiento: el edificio arriba del acantilado, el zócalo hasta 1 m bajo el pie.
    const Placed& h3 = L.placed[3];
    const Plinth& pl = L.plinths[0];
    const double top = glm::dot(pl.center, glm::normalize(h3.origin)) - kR + pl.half.y;
    const double bottom = top - 2.0 * pl.half.y;
    std::printf("    cimiento: edificio a %.2f m · zocalo de %.2f a %.2f m\n", h3.groundM, bottom, top);
    CHECK(h3.foundation && h3.groundM > 69.0, "sobre cimiento, el edificio se apoya en lo mas alto (el acantilado)");
    CHECK(std::abs(top - h3.groundM) < 0.05 && bottom < 47.5, "el zocalo va de la cota del edificio a 1 m bajo lo mas bajo (el suelo no baja de 48)");
}

void test_settlement_capital_real() {
    const std::filesystem::path dir = (std::filesystem::path(__FILE__).parent_path() / "../../../../Survival/assets/settlements/capital").lexically_normal();
    if (!std::filesystem::exists(dir / "settlement.json")) {
        std::printf("    (sin datos de la capital en %s: se salta)\n", dir.string().c_str());
        return;
    }
    Data d; std::string err;
    const bool ok = loadSettlement(dir.string(), d, err);
    CHECK(ok, "carga la capital exportada");
    if (!ok) { std::printf("    %s\n", err.c_str()); return; }
    // Un terreno a 228 m con ondulación de ±3 m (la cota del bake en el ancla).
    const glm::dvec3 A = dirFromLatLon(d.latDeg, -d.lonDegSeen);
    glm::dvec3 E, N; Terrain::tangentFrame(A, E, N);
    auto ground = [&](const glm::dvec3& dir) {
        const double e = glm::dot(dir - A, E) * kR, n = glm::dot(dir - A, N) * kR;
        return 228.0 + 3.0 * std::sin(e * 0.01) * std::cos(n * 0.013);
    };
    const Layout L = layoutSettlement(d, kR, ground);
    size_t sites = 0, onGround = 0, nested = 0, filesMissing = 0;
    for (const Placed& q : L.placed) { sites += q.site; onGround += q.onGround; nested += (!q.site && !q.onGround); }
    for (const ModelDef& m : d.models) for (const std::string& f : m.lodFiles) filesMissing += !std::filesystem::exists(f);
    bool rotsOk = true;
    for (const Placed& q : L.placed) rotsOk = rotsOk && (glm::determinant(q.rot) > 0.999 && glm::determinant(q.rot) < 1.001);
    std::printf("    '%s': %zu modelos · %zu piezas (%zu sitio, %zu en el suelo, %zu encima) · %d allanados, %d cimientos · LOD que faltan: %zu\n",
                d.name.c_str(), d.models.size(), L.placed.size(), sites, onGround, nested, L.flattened, L.founded, filesMissing);
    CHECK(sites == 1 && onGround + nested + sites == L.placed.size(), "un sitio; el resto en el suelo o encima de algo");
    CHECK((size_t)(L.flattened + L.founded) == onGround, "cada edificio en el suelo tiene plataforma o cimiento");
    CHECK(filesMissing == 0, "todos los LOD citados existen");
    CHECK(rotsOk, "todas las piezas con un giro propio (det 1)");
    // Ninguna pieza "encima" lejos de su padre (las columnas están en su casa).
    double worst = 0.0;
    for (const Placed& q : L.placed)
        if (!q.site && !q.onGround) worst = std::max(worst, glm::length(q.origin - L.placed[(size_t)q.parent].origin));
    std::printf("    la pieza mas lejos de su padre: %.1f m\n", worst);
    CHECK(worst < 500.0, "las piezas anidadas estan junto a su padre");
}

// ================================================================================================
// LA CAPITAL EN LA COSTA DEL JUEGO, con el terreno REAL (el bake del juego + el detalle, la cuenta de
// `TerrestrialPlanet::sampleHeight`). El plano pone su golfo (outline "Gulf" de capital.plan) al este:
// ese golfo tiene que caer en el MAR y la ciudad en TIERRA sobre el nivel del mar.
// Necesita el bake: HARUKA_PROBE_HFIELD=<ruta> o el más reciente de Survival/build/bin/bakes.
// HARUKA_CAPITAL_SCAN=1 ensaya desplazamientos al este y rumbos (para elegir dónde ponerla).
// ================================================================================================
void test_settlement_capital_coast() {
    namespace fs = std::filesystem;
    namespace T = Haruka::World::Terrain;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../../Survival").lexically_normal();
    const fs::path dir = root / "assets/settlements/capital", planPath = root / "docs/mundo/vaeloth/capital.plan";
    std::string hf = std::getenv("HARUKA_PROBE_HFIELD") ? std::getenv("HARUKA_PROBE_HFIELD") : "";
    if (hf.empty() && fs::exists(root / "build/bin/bakes")) {
        fs::file_time_type best = fs::file_time_type::min();   // el reloj de ficheros de libstdc++ empieza en 2174: {} es "despues"
        for (const auto& e : fs::directory_iterator(root / "build/bin/bakes"))
            if (e.path().string().ends_with("_height.hfield") && e.last_write_time() > best) { best = e.last_write_time(); hf = e.path().string(); }
    }
    if (hf.empty() || !fs::exists(dir / "settlement.json") || !fs::exists(planPath)) {
        std::printf("    (sin bake, capital o plano: se salta)\n");
        return;
    }
    std::ifstream f(hf, std::ios::binary);
    char magic[4]; int32_t ver = 0, hw = 0, hh = 0; float baseR = 0.0f;
    f.read(magic, 4); f.read((char*)&ver, 4); f.read((char*)&hw, 4); f.read((char*)&hh, 4); f.read((char*)&baseR, 4);
    std::vector<float> height((size_t)hw * hh);
    f.read((char*)height.data(), (std::streamsize)(height.size() * sizeof(float)));
    CHECK(f.good() && hw > 0 && hh > 0, "el bake del juego carga");
    if (!f.good()) return;
    const float triM = T::terrainTriM(0.0);
    auto ground = [&](const glm::dvec3& d) -> double {   // == TerrestrialPlanet::sampleHeight sin plataformas
        const float baseH = T::sampleHeightField(d, hw, hh, height.data());
        float det = T::terrainDetail(glm::vec3(d), baseR + baseH, triM) * T::seaLevelAttenuation(baseH);
        if (baseH > 0.0f) det = glm::max(det, -baseH);
        return (double)baseH + (double)det;
    };
    Data d; std::string err;
    CHECK(loadSettlement(dir.string(), d, err), "carga la capital exportada");
    // El golfo del plano.
    std::vector<glm::dvec2> gulf;
    {
        std::ifstream pf(planPath);
        const nlohmann::json pj = nlohmann::json::parse(pf, nullptr, false);
        for (const auto& L : pj["levels"])
            for (const auto& e : L["elements"])
                if (e.value("kind", "") == "outline" && e.value("material", "") == "water" && e.value("name", "") == "Gulf")
                    for (const auto& p : e["points"]) gulf.push_back({ p[0].get<double>(), p[1].get<double>() });
    }
    CHECK(gulf.size() >= 3, "el golfo esta en el plano");
    if (gulf.size() < 3) return;
    auto inside = [&](double x, double y) {
        bool in = false;
        for (size_t i = 0, j = gulf.size() - 1; i < gulf.size(); j = i++)
            if ((gulf[i].y > y) != (gulf[j].y > y) &&
                x < (gulf[j].x - gulf[i].x) * (y - gulf[i].y) / (gulf[j].y - gulf[i].y) + gulf[i].x) in = !in;
        return in;
    };
    glm::dvec2 lo(1e30), hi(-1e30);
    for (const glm::dvec2& p : gulf) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
    struct Score { double gulfWet, cityDry, belowSea; int founded, buildings, terrace; };
    auto score = [&](const Data& dd) {
        Score s{ 0, 0, 0, 0, 0, 0 };
        const Layout L = layoutSettlement(dd, kR, ground);
        // El suelo CON las plataformas de la ciudad (terraza + edificios), como queda en el juego.
        Terrain::TerrainPads pads;
        pads.setRadius(kR);
        if (!L.pads.empty()) pads.addGroup(L.pads);
        auto after = [&](const glm::dvec3& dir) { return (double)pads.apply(dir, kR, (float)ground(dir)); };
        int nG = 0, wet = 0;
        for (double y = lo.y; y <= hi.y; y += 50.0)
            for (double x = lo.x; x <= hi.x; x += 50.0)
                if (inside(x, y)) { ++nG; wet += after(planToDir(dd, x, y)) < 0.0; }
        s.gulfWet = nG ? (double)wet / nG : 0.0;
        int dry = 0, below = 0;
        for (const Placed& q : L.placed) {
            if (!q.onGround) continue;
            ++s.buildings;
            const double g = after(glm::normalize(q.origin));   // el suelo bajo su origen
            dry += q.groundM > 1.0 && g > 1.0; below += g < 0.0;
        }
        s.cityDry = s.buildings ? (double)dry / s.buildings : 0.0;
        s.belowSea = below;
        s.founded = L.founded;
        s.terrace = L.terraceCells;
        return s;
    };
    const Score now = score(d);
    std::printf("    ancla lon %.4f lat %.4f rumbo %.1f: golfo en el mar %.0f %% · edificios en seco %.0f %% (%d de %d sobre cimiento, %.0f bajo el mar) · terraza %d casillas\n",
                d.lonDegSeen, d.latDeg, d.headingDeg, 100.0 * now.gulfWet, 100.0 * now.cityDry, now.founded, now.buildings, now.belowSea, now.terrace);
    if (std::getenv("HARUKA_CAPITAL_SCAN")) {
        std::printf("      perfil por el ancla (y = 0 del plano), cada km al este: terreno del juego (bake + detalle)\n       ");
        for (int km = -3; km <= 16; ++km) std::printf(" %+d:%.0f", km, ground(planToDir(d, km * 1000.0, 0.0)));
        std::printf("\n");
        const double kmPerDegLon = kR * kDeg * std::cos(d.latDeg * kDeg) / 1000.0;
        for (double hd : { 0.0, 6.4 })
            for (double km = -2.0; km <= 2.01; km += 0.5) {
                Data t = d; t.headingDeg = hd; t.lonDegSeen = d.lonDegSeen + km / kmPerDegLon;
                const Score s = score(t);
                std::printf("      +%4.1f km este, rumbo %4.1f: golfo en el mar %3.0f %% · ciudad seca %3.0f %% · cimientos %4d · bajo el mar %4.0f · terraza %d\n",
                            km, hd, 100.0 * s.gulfWet, 100.0 * s.cityDry, s.founded, s.belowSea, s.terrace);
            }
    }
    CHECK(now.gulfWet > 0.8, "el golfo del plano cae en el MAR del juego (mas del 80 %)");
    CHECK(now.cityDry > 0.95, "la ciudad cae en TIERRA sobre el nivel del mar (mas del 95 % de los edificios)");
}

// ================================================================================================
// UNA PUERTA: la pieza con `joint` (bisagra) de un edificio girado 90°. La colocación pone el eje en la vertical
// del edificio y en el 0 de la hoja; la física (los MISMOS cuerpos y raíl que usa el juego, `addJointBodies`)
// abre la hoja hacia SU izquierda —el lado que dibuja el plano— hasta el tope de 100°, y no pasa de 0° al
// empujarla al revés. El dibujo sigue a la física (`jointPose`: el 0 de la pieza se queda en el eje).
// ================================================================================================
namespace {
struct DoorWorld : Haruka::Physics::IWorldProvider {
    double radius = 6371000.0;
    std::vector<Haruka::Physics::GravBody> grav;
    DoorWorld() { grav.push_back({ glm::dvec3(0.0), 9.81 * radius * radius / 6.67430e-11 }); }
    bool       hasActivePlanet()    const override { return true; }
    glm::dvec3 activePlanetCenter() const override { return glm::dvec3(0.0); }
    double     activePlanetRadius() const override { return radius; }
    const std::vector<Haruka::Physics::GravBody>& gravBodies() const override { return grav; }
    double     terrainHeightAt(const glm::dvec3&) const override { return 0.0; }
};
}
void test_settlement_door_hinge() {
    const std::string json = R"({"format":"haruka-settlement","version":1,"name":"door",
      "geo":{"latDeg":10.0,"lonDeg":-20.0,"headingDeg":0.0,"scale":1.0,"radiusM":6371000.0},
      "models":[
        {"name":"site","lods":[{"detail":0,"file":"site.glb"}],"collision":0,"bounds":{"min":[-50,-50,0],"max":[50,50,0]},"footprint":[]},
        {"name":"house","lods":[{"detail":0,"file":"house.glb"}],"collision":0,"bounds":{"min":[-4,-3,0],"max":[4,3,3]},"footprint":[[-4,-3],[4,-3],[4,3],[-4,3]]},
        {"name":"door","lods":[{"detail":0,"file":"door.glb"}],"collision":0,"bounds":{"min":[0,-0.04,0],"max":[1.2,0.04,2.4]},"footprint":[]}],
      "placements":[
        {"model":0,"position":[0,0,0],"rotationDeg":0,"parent":-1},
        {"model":1,"position":[0,0,0],"rotationDeg":90,"parent":0},
        {"model":2,"position":[2.89,-0.6,0],"rotationDeg":90,"parent":1,
         "joint":{"type":"hinge","pivot":[0,0,0],"axis":[0,0,1],"limitsDeg":[0,100]}}]})";
    Data d; std::string err;
    CHECK(parseSettlement(json, ".", d, err), "carga un asentamiento con una puerta");
    CHECK(d.placements.size() == 3 && d.placements[2].joint.hinge && !d.placements[1].joint.hinge, "solo la hoja trae articulacion");
    const double R = 6371000.0;
    const Layout L = layoutSettlement(d, R, [](const glm::dvec3&) { return 50.0; });
    CHECK(L.joints.size() == 1 && L.placed[2].joint == 0 && L.placed[1].joint < 0, "una articulacion, en su pieza");
    if (L.joints.size() != 1) return;
    const JointPlaced& j = L.joints[0];
    const Placed& house = L.placed[1];
    const Placed& leafQ = L.placed[2];
    CHECK(glm::length(j.axis - house.up) < 1e-9, "el eje: la vertical del edificio");
    CHECK(glm::length(j.pivot - leafQ.origin) < 1e-9, "el pivote: el 0 de la hoja (su canto, a media hoja, en el umbral)");
    CHECK(glm::length(j.boxHalf - glm::dvec3(0.6, 1.2, 0.04)) < 1e-9, "la caja de la hoja, en ejes glTF");

#ifdef HARUKA_MOD_PHYSICS
    Haruka::Physics::PhysicsEngine phys; DoorWorld w; phys.setWorldProvider(&w);
    const int rail = SettlementSystem::addJointBodies(phys, j, leafQ, glm::dvec3(0.0), "door:frame", "door:leaf");
    CHECK(rail >= 0, "marco anclado + hoja + bisagra en Jolt");
    auto leaf = phys.getBody("door:leaf");
    if (rail < 0 || !leaf) return;
    // La izquierda de la hoja (el +y de su modelo) en mundo: hacia ahí abre un giro positivo.
    const glm::dvec3 left = glm::normalize(leafQ.rot * glm::dvec3(0.0, 0.0, -1.0));   // plano +y = glTF −Z
    const glm::dvec3 along0 = glm::normalize(leafQ.rot * glm::dvec3(1.0, 0.0, 0.0));
    Haruka::Physics::PhysicsEngine::RailInfo ri;
    for (int i = 0; i < 180; ++i) { leaf->externalTorque = j.axis * 300.0; phys.advance(1.0 / 60.0); }
    phys.railGet(rail, ri);
    const glm::dvec3 along1 = glm::normalize(leaf->orientation * glm::dvec3(1.0, 0.0, 0.0));
    std::printf("    empujada a favor: %.1f deg · el canto libre hacia su izquierda %.2f (1 = del todo)\n", ri.value, glm::dot(along1, left));
    CHECK(ri.value > 95.0 && ri.value < 101.0, "abre hasta el tope de 100 grados");
    CHECK(glm::dot(along1, left) > 0.95, "abre hacia SU izquierda: el lado de la cara que dibuja el plano");
    glm::dvec3 org; glm::dquat rot;
    SettlementSystem::jointPose(j, glm::dvec3(0.0), leaf->position, leaf->orientation, org, rot);
    std::printf("    el 0 de la pieza dibujada, a %.4f m del eje\n", glm::length(org - j.pivot));
    CHECK(glm::length(org - j.pivot) < 0.02, "el dibujo sigue a la fisica: el canto de la hoja sigue en el eje");
    double lowest = 1e9;
    for (int i = 0; i < 240; ++i) {
        leaf->externalTorque = j.axis * -300.0; phys.advance(1.0 / 60.0);
        phys.railGet(rail, ri); lowest = std::min(lowest, ri.value);
    }
    const glm::dvec3 along2 = glm::normalize(leaf->orientation * glm::dvec3(1.0, 0.0, 0.0));
    std::printf("    empujada en contra: %.1f deg (lo mas bajo %.1f) · cerrada %.3f\n", ri.value, lowest, glm::dot(along2, along0));
    CHECK(lowest > -3.0 && glm::dot(along2, along0) > 0.99, "al reves se cierra y no pasa del marco (tope de 0)");
#endif
}

HARUKA_REGISTER_TESTS(
    { "settlement_geo_and_rigid", test_settlement_geo_and_rigid },
    { "settlement_ground_rules", test_settlement_ground_rules },
    { "settlement_capital_real", test_settlement_capital_real },
    { "settlement_capital_coast", test_settlement_capital_coast },
    { "settlement_door_hinge", test_settlement_door_hinge },
);
