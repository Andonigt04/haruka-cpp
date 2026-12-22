// ================================================================================================
// EL CAMPO DE SUELO EN RED (Network/ZoneGround.h, docs/guides/MATERIALES.md paso 5).
//
//  · ZoneGround (lo que corre en el nodo de la zona) crea las celdas alrededor de cada jugador, las simula y se las
//    manda en trozos de un datagrama; un campo de CLIENTE que aplica esos trozos acaba con el MISMO hash.
//  · Tras el primer envío solo viaja lo que cambió; cada `refreshSteps`, todo otra vez (por si se perdió algo).
//  · Los eventos de jugador: el validador juzga sin estado (`sane`), la zona mira quién y dónde (`event`).
//  · Y lo mismo a través del módulo de reglas DE VERDAD, cargado con dlopen como lo carga el DGS:
//    `haruka_rules_load_materials`, `dgs_game_field_v1` (stepField / fieldFor / fieldAction) y `validateAction`.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Haruka/Network/FieldEvent.h"
#include "Haruka/Network/ZoneGround.h"

#if defined(HARUKA_NETWORK) && !defined(_WIN32)
#include <dlfcn.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <thread>
#include "include/dgs/game_module.h"
#include "include/dgs/zone_field.h"
#include "include/dgs/zone_field_wire.h"
#include "include/dgs/network.h"
#include "include/dgs/packet.h"
#include "include/dgs/client.h"
#endif

using namespace Haruka;
using namespace Haruka::World::Materials;
using nlohmann::json;

namespace {

const char* kTable = R"({
  "materials": {
    "snow":   { "phase": "granular", "densityKgM3": 300, "reposeDeg": 40,
                "transitions": [ { "var": "tempC", "above": 0, "becomes": "water", "ratePerHour": 0.01 } ] },
    "water":  { "phase": "liquid", "densityKgM3": 1000 },
    "leaves": { "phase": "granular", "densityKgM3": 100,
                "burns": { "ignitionC": 250, "energyJkg": 1.6e7, "rateMps": 0.001, "becomes": "ash", "yield": 0.05 } },
    "ash":    { "phase": "granular", "densityKgM3": 600 },
    "smoke":  { "phase": "gas", "densityKgM3": 0.6 }
  },
  "ground": { "snow": "snow", "cellLevel": 12, "stepS": 60, "timeScale": 36 }
})";

constexpr double R = 6.371e6;
const glm::dvec3 kDir = glm::normalize(glm::dvec3(0.2, 0.93, 0.3));   // latitud alta: frío, hay manto

struct Table { MaterialTable t; GroundField::Config cfg; };
Table loadTable() {
    Table x; std::vector<std::string> e;
    const json j = json::parse(kTable);
    x.t.load(j, e);
    x.cfg = GroundField::Config::fromJson(j["ground"], x.t, e);
    for (const auto& s : e) std::printf("    tabla: %s\n", s.c_str());
    return x;
}

Network::ZoneGround::Setup setupFor(const Table& T) {
    Network::ZoneGround::Setup s;
    s.table = &T.t; s.cfg = T.cfg; s.seed = 1234; s.radius = R; s.center = glm::dvec3(0.0);
    s.groundM = [](const glm::dvec3&) { return 300.0; };
    s.interestM = 6000.0;
    return s;
}

/// Un campo de CLIENTE: misma tabla, no simula (cielo y clima de relleno), solo aplica lo que llega.
GroundField clientField(const Table& T) {
    GroundField f;
    f.configure(T.cfg, &T.t, [](const glm::dvec3&, double, const GroundField::ClimateSample&) { return GroundField::SkySample{}; },
                [](const glm::dvec3&) { return GroundField::ClimateSample{}; });
    return f;
}

size_t drain(Network::ZoneGround& z, uint32_t who, GroundField& client, size_t& bytes, size_t& maxBlob) {
    uint8_t buf[1100]; size_t n = 0, k = 0;
    while ((n = z.nextFor(who, buf, sizeof buf)) > 0) {
        if (!client.merge(buf, n)) return SIZE_MAX;
        bytes += n; maxBlob = std::max(maxBlob, n); ++k;
    }
    return k;
}

/// Lo que SE VE es igual: capas, humedad, calor y llama. Entre repasos solo viaja lo que cambia a la vista; el paso
/// y la temperatura de cada celda avanzan en la zona sin mandarse (el cliente no simula) y van en el repaso.
bool sameVisible(const GroundField& a, const GroundField& b, const std::vector<uint64_t>& cells) {
    for (uint64_t id : cells) {
        const auto* x = a.find(id); const auto* y = b.find(id);
        if (!x || !y) { if (x != y) return false; continue; }
        if (x->wet != y->wet || x->heatC100 != y->heatC100 || x->flameC100 != y->flameC100 || x->layers.size() != y->layers.size()) return false;
        for (size_t i = 0; i < x->layers.size(); ++i)
            if (x->layers[i].material != y->layers[i].material || x->layers[i].thick != y->layers[i].thick) return false;
    }
    return true;
}

std::vector<uint64_t> serverCells(const Network::ZoneGround& z) {
    return z.field().cellsAround(kDir, 6000.0);
}

} // namespace

void test_zone_ground_shares() {
    beginTest("zone_ground_shares");
    const Table T = loadTable();
    Network::ZoneGround zone;
    CHECK(zone.configure(setupFor(T)), "la zona monta su campo con la tabla");
    GroundField client = clientField(T);
    const glm::dvec3 me = kDir * (R + 300.0);
    const double t0 = 3.0e6;   // reloj del mundo (s)
    uint64_t now = 1000;

    zone.seePlayer(7, me);
    zone.step(t0, now);
    const auto cells = serverCells(zone);
    size_t bytes = 0, maxBlob = 0;
    const size_t first = drain(zone, 7, client, bytes, maxBlob);
    std::printf("    al llegar: %zu celdas alrededor del jugador, %zu datagramas, %zu bytes (el mayor %zu)\n",
                cells.size(), first, bytes, maxBlob);
    CHECK(cells.size() >= 10 && first > 0 && first != SIZE_MAX, "la zona crea las celdas alrededor del jugador y se las manda");
    CHECK(maxBlob <= 1000, "cada trozo cabe en un datagrama");
    CHECK(client.hash(cells) == zone.field().hash(cells), "el cliente tiene exactamente lo que tiene la zona");
    size_t withSnow = 0;
    for (uint64_t c : cells) if (const auto* x = client.find(c); x && !x->layers.empty()) ++withSnow;
    CHECK(withSnow == cells.size(), "con su manto de partida (latitud alta)");

    // Unos pasos más: solo viaja lo que cambió.
    size_t later = 0, laterBytes = 0;
    for (int s = 1; s <= 3; ++s) { now += 60000; zone.seePlayer(7, me); zone.step(t0 + 60.0 * s, now);
                                   later += drain(zone, 7, client, laterBytes, maxBlob); }
    std::printf("    3 pasos después: %zu datagramas, %zu bytes\n", later, laterBytes);
    CHECK(sameVisible(client, zone.field(), cells), "y lo que se ve sigue igual paso a paso");
    CHECK(laterBytes <= bytes * 3, "sin mandarlo todo cada vez");

    // El repaso: cada `refreshSteps` (10) va todo, aunque no haya cambiado.
    size_t refresh = 0, refreshBytes = 0;
    for (int s = 4; s <= 13; ++s) { now += 60000; zone.seePlayer(7, me); zone.step(t0 + 60.0 * s, now);
                                    refresh += drain(zone, 7, client, refreshBytes, maxBlob); }
    CHECK(refreshBytes >= bytes * 9 / 10, "cada 10 pasos se manda todo otra vez (un datagrama perdido se recupera)");
    std::printf("    repaso: %zu datagramas, %zu bytes en 10 pasos\n", refresh, refreshBytes);

    // UDP DESORDENA: un trozo viejo que llega tarde no devuelve la celda atrás.
    {
        GroundField fresh = clientField(T);
        const auto oldBlobs = zone.field().serializeChunks(cells, 1000);   // estado de ahora…
        now += 60000; zone.seePlayer(7, me); zone.step(t0 + 60.0 * 14, now);
        const auto newBlobs = zone.field().serializeChunks(cells, 1000);   // …y el del paso siguiente
        for (const auto& b : newBlobs) fresh.merge(b.data(), b.size());
        for (const auto& b : oldBlobs) fresh.merge(b.data(), b.size());    // el viejo llega DESPUÉS
        CHECK(fresh.hash(cells) == zone.field().hash(cells), "un trozo viejo que llega después no pisa al nuevo");
        size_t dummy = 0; drain(zone, 7, client, dummy, maxBlob);
    }

    // Otro cliente que llega tarde recibe el estado de ahora, no el de partida.
    GroundField late = clientField(T);
    zone.seePlayer(8, me); now += 60000; zone.seePlayer(7, me); zone.seePlayer(8, me); zone.step(t0 + 60.0 * 15, now);
    size_t lb = 0; drain(zone, 8, late, lb, maxBlob); drain(zone, 7, client, lb, maxBlob);
    CHECK(late.hash(cells) == zone.field().hash(cells), "quien llega tarde recibe el estado exacto de ahora");
    CHECK(sameVisible(client, late, cells), "y ve lo mismo que los demás");

    // RECONEXIÓN: el mismo jugador desde otro cliente (vacío). Sin `rejoin` solo le llegarían cambios hasta el repaso
    // (a ×1, 10 minutos con el campo vacío); con él, todo en el paso siguiente.
    {
        GroundField again = clientField(T);
        zone.rejoin(7);
        now += 1000; zone.seePlayer(7, me); zone.seePlayer(8, me); zone.step(t0 + 60.0 * 15 + 1.0, now);   // mismo paso del campo
        size_t rb = 0; drain(zone, 7, again, rb, maxBlob);
        CHECK(again.hash(cells) == zone.field().hash(cells), "quien reconecta recibe todo enseguida, sin esperar al repaso");
    }

    // Un jugador que no se ve en 30 s se va: su cola también.
    now += 31000; zone.seePlayer(7, me); zone.step(t0 + 60.0 * 16, now);
    uint8_t buf[1100];
    CHECK(zone.nextFor(8, buf, sizeof buf) == 0, "a quien se fue no se le manda nada");
}

void test_zone_ground_events() {
    beginTest("zone_ground_events");
    const Table T = loadTable();
    Network::ZoneGround zone;
    zone.configure(setupFor(T));
    GroundField client = clientField(T);
    const glm::dvec3 me = kDir * (R + 300.0);
    uint64_t now = 1000; const double t0 = 3.0e6;
    zone.seePlayer(7, me); zone.step(t0, now);
    size_t b = 0, mb = 0; drain(zone, 7, client, b, mb);

    Network::FieldEvent heat; heat.magic = Network::kFieldEventMagic; heat.kind = Network::FieldHeat; heat.amount = 900.0f;
    Network::FieldEvent gas = heat; gas.kind = Network::FieldDeposit; gas.material = T.t.find("smoke"); gas.amount = 0.1f;
    Network::FieldEvent lots = gas; lots.material = T.t.find("leaves"); lots.amount = 5.0f;
    Network::FieldEvent leaves = lots; leaves.amount = 0.05f;
    Network::FieldEvent hot = heat; hot.amount = 5000.0f;
    CHECK(Network::ZoneGround::sane(heat, T.t) && Network::ZoneGround::sane(leaves, T.t), "el validador acepta fuego y hojas");
    CHECK(!Network::ZoneGround::sane(gas, T.t) && !Network::ZoneGround::sane(lots, T.t) && !Network::ZoneGround::sane(hot, T.t),
          "y rechaza echar gas, demasiado material o demasiado calor");

    const glm::dvec3 near = me + glm::normalize(glm::cross(kDir, glm::dvec3(1, 0, 0))) * 20.0;
    const glm::dvec3 far  = me + glm::normalize(glm::cross(kDir, glm::dvec3(1, 0, 0))) * 400.0;
    const double atNear[3] = { near.x, near.y, near.z }, atFar[3] = { far.x, far.y, far.z };
    CHECK(zone.event(99, atNear, heat) == 0, "un actor que no es jugador de la zona no prende nada");
    CHECK(zone.event(7, atFar, heat) == 0, "ni el jugador a 400 m (no llega)");
    CHECK(zone.event(7, atNear, leaves) == 1 && zone.event(7, atNear, heat) == 1, "a 20 m, sí: hojas y fuego");

    const uint64_t cell = zone.field().cellOf(near);
    now += 60000; zone.seePlayer(7, me); zone.step(t0 + 60.0, now); drain(zone, 7, client, b, mb);
    const auto* sc = zone.field().find(cell);
    const auto* cc = client.find(cell);
    std::printf("    la celda del fuego: zona %d c°/100 de calor · cliente %d\n", sc ? sc->heatC100 : -1, cc ? cc->heatC100 : -1);
    CHECK(sc && sc->heatC100 > 0 && cc && cc->heatC100 == sc->heatC100, "el fuego está en la zona y le llega al cliente igual");
}

void test_zone_ground_handoff() {
    beginTest("zone_ground_handoff");
    const Table T = loadTable();
    Network::ZoneGround a, b;
    a.configure(setupFor(T)); b.configure(setupFor(T));
    const glm::dvec3 me = kDir * (R + 300.0);
    uint64_t now = 1000; const double t0 = 3.0e6;
    a.seePlayer(7, me); a.step(t0, now);
    Network::FieldEvent heat; heat.magic = Network::kFieldEventMagic; heat.kind = Network::FieldHeat; heat.amount = 900.0f;
    const double at[3] = { me.x, me.y, me.z };
    a.event(7, at, heat);
    now += 60000; a.seePlayer(7, me); a.step(t0 + 60.0, now);

    const auto cells = a.cellsIn(me, 3000.0);
    const auto blob = a.serializeRegion(me, 3000.0);
    std::printf("    región de 3 km: %zu celdas, %zu bytes\n", cells.size(), blob.size());
    CHECK(!cells.empty() && b.mergeRegion(blob.data(), blob.size()), "el nodo que recibe incorpora la región");
    CHECK(b.field().hash(cells) == a.field().hash(cells), "con exactamente el mismo estado (fuego incluido)");
    a.dropRegion(me, 3000.0);
    CHECK(a.cellsIn(me, 3000.0).empty(), "y el que la cede la suelta");

    // Los dos siguen igual: el que la recibió avanza lo mismo que habría avanzado el primero.
    Network::ZoneGround ref; ref.configure(setupFor(T));
    ref.field().merge(blob.data(), blob.size());
    for (int s = 2; s <= 4; ++s) {
        now += 60000;
        b.seePlayer(7, me); b.step(t0 + 60.0 * s, now);
        ref.seePlayer(7, me); ref.step(t0 + 60.0 * s, now);
    }
    CHECK(b.field().hash(cells) == ref.field().hash(cells), "y sigue simulándola igual tras el traspaso");

    // Otra tabla (otra huella): se rechaza entera.
    Table other = loadTable();
    std::vector<std::string> e;
    json j = json::parse(kTable); j["materials"]["snow"]["densityKgM3"] = 250; other.t = MaterialTable(); other.t.load(j, e);
    Network::ZoneGround c; auto sc = setupFor(T); sc.table = &other.t; c.configure(sc);
    CHECK(!c.mergeRegion(blob.data(), blob.size()) && c.field().size() == 0, "con otra tabla de materiales no entra nada");
}

#if defined(HARUKA_NETWORK) && !defined(_WIN32)
static void* openRules() {
#ifdef HARUKA_RULES_LIB
    if (void* h = dlopen(HARUKA_RULES_LIB, RTLD_NOW)) return h;
#endif
    return dlopen("libharuka_rules.so", RTLD_NOW);
}

void test_zone_ground_module() {
    beginTest("zone_ground_module");
    void* h = openRules();
    CHECK(h != nullptr, "carga libharuka_rules.so");
    if (!h) return;
    auto entry = (const DGS::GameModule* (*)())dlsym(h, "dgs_game_module_v1");
    auto fieldEntry = (const DGS::ZoneField* (*)())dlsym(h, "dgs_game_field_v1");
    auto loadMat = (int (*)(const char*))dlsym(h, "haruka_rules_load_materials");
    CHECK(entry && fieldEntry && loadMat, "exporta dgs_game_field_v1 y haruka_rules_load_materials");
    if (!entry || !fieldEntry || !loadMat) { dlclose(h); return; }
    const DGS::GameModule* m = entry();
    const DGS::ZoneField* f = fieldEntry();
    CHECK(f && f->abiVersion == DGS::ZONE_FIELD_ABI && f->stepField && f->fieldFor && f->fieldAction && f->playerJoined,
          "con su tabla entera y su ABI");

    const auto path = std::filesystem::temp_directory_path() / "haruka_test_materials.json";
    { std::ofstream o(path); o << kTable; }
    CHECK(loadMat(path.string().c_str()) == 5, "carga la tabla de materiales del juego (el mismo fichero que el cliente)");
    std::filesystem::remove(path);

    DGS::WorldQuery w{};
    w.chunkSizeX = w.chunkSizeY = w.chunkSizeZ = 1.0f;
    w.planetRadius = R; w.seed = 1234; w.reliefStrength = 1.0f; w.weatherTimeScale = 1.0;
    w.worldTimeValid = 1; w.worldTimeMs = 3000000000LL;
    DGS::ZoneHandle z = m->createZone(&w);
    CHECK(z != nullptr, "crea la zona");
    if (!z) { dlclose(h); return; }

    const glm::dvec3 me = kDir * (R + 1.0);
    DGS::EntityTransfer e{};
    e.uuid = 7; e.type = DGS::ENT_PLAYER;
    e.pos[0] = (float)me.x; e.pos[1] = (float)me.y; e.pos[2] = (float)me.z;
    m->step(z, &e, 0.1f, &w);
    f->stepField(z, &w, 1000);
    const Table T = loadTable();
    GroundField client = clientField(T);
    uint8_t buf[DGS::MAX_FIELD_BYTES]; size_t n = 0, blobs = 0; bool merged = true;
    while ((n = f->fieldFor(z, 7, buf, sizeof buf)) > 0) { merged = merged && client.merge(buf, n); ++blobs; }
    std::printf("    módulo: %zu datagramas, %zu celdas en el cliente\n", blobs, client.size());
    CHECK(blobs > 0 && merged && client.size() > 0, "la zona del módulo simula el campo y lo manda; el cliente lo aplica (misma huella)");

    // El evento: el validador (sin estado) y luego la zona (con estado).
    Network::FieldEvent ev; ev.magic = Network::kFieldEventMagic; ev.kind = Network::FieldHeat; ev.amount = 900.0f;
    std::vector<uint8_t> blob(sizeof(DGS::ActionHeader) + sizeof ev);
    DGS::ActionHeader ah{}; ah.verb = DGS::ACT_INTERACT; ah.amount = 1.0f;
    std::memcpy(blob.data(), &ah, sizeof ah); std::memcpy(blob.data() + sizeof ah, &ev, sizeof ev);
    CHECK(m->validateAction(z, 7, blob.data(), (uint16_t)blob.size(), &w) == 1, "el validador acepta prender fuego");
    Network::FieldEvent bad = ev; bad.kind = Network::FieldDeposit; bad.material = T.t.find("smoke"); bad.amount = 0.1f;
    std::memcpy(blob.data() + sizeof ah, &bad, sizeof bad);
    CHECK(m->validateAction(z, 7, blob.data(), (uint16_t)blob.size(), &w) == 0, "y rechaza echar humo");
    const glm::dvec3 spot = me + glm::normalize(glm::cross(kDir, glm::dvec3(1, 0, 0))) * 10.0;
    const double at[3] = { spot.x, spot.y, spot.z };
    CHECK(f->fieldAction(z, 7, at, (const uint8_t*)&ev, (uint16_t)sizeof ev, &w) == 1, "aceptado, la zona lo aplica a su campo");
    CHECK(f->fieldAction(z, 99, at, (const uint8_t*)&ev, (uint16_t)sizeof ev, &w) == 0, "pero no de quien no es jugador suyo");

    // TRASPASO: la región lleva el campo, y otra zona del módulo la incorpora.
    const double c[3] = { me.x, me.y, me.z };
    const size_t need = m->serializeRegion(z, c, 5000.0, nullptr, 0);
    std::vector<uint8_t> region(need);
    CHECK(need > 12 + 4 && m->serializeRegion(z, c, 5000.0, region.data(), region.size()) == need, "la región del módulo lleva las celdas del campo");
    DGS::ZoneHandle z2 = m->createZone(&w);
    CHECK(z2 && m->mergeRegion(z2, region.data(), region.size()) == 1, "y otra zona la incorpora");
    m->dropRegion(z, c, 5000.0);
    const size_t after = m->serializeRegion(z, c, 5000.0, nullptr, 0);
    std::printf("    región del módulo: %zu bytes antes, %zu después de soltarla\n", need, after);
    CHECK(after == 12 + 4,   // cabecera (12) + bytes del campo (4) y nada más
          "el que la cede se queda sin nada en ella");
    region.back() ^= 0xFF; region.resize(region.size() - 1);
    CHECK(m->mergeRegion(z2, region.data(), region.size()) == 0, "una región cortada se rechaza");
    if (z2) m->destroyZone(z2);
    m->destroyZone(z);
    dlclose(h);
}
#endif

#if defined(HARUKA_NETWORK) && !defined(_WIN32)
// ── EN VIVO: nodos del DGS de verdad (world_node, validador_node, zone_node) con este módulo, por UDP ─────────────────
// Solo con HARUKA_DGS_BUILD=<carpeta con los binarios del dgs>; sin ella no hace nada (la suite normal no arranca
// procesos). Comprueba el camino entero: el nodo carga el módulo y la tabla, sigue el reloj y el planeta del
// world_node, ve al jugador, le manda su campo; una ACTION_INTERACT pasa por el validador y la aplica la zona.
namespace Live {
constexpr int kHead = 22981, kZone = 22983, kVal = 22985, kValUdp = 22986, kPers = 22987, kWorld = 22931, kWorldPl = 22941;
std::atomic<bool> g_stop{false};

uint64_t ms() { return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

/// Escucha y se traga lo que le manden: la cabeza y la persistencia que la zona y el validador esperan encontrar.
void sink(int port) {
    DGS::TCPSocket s;
    if (!s.listen(port)) return;
    timeval ta{}; ta.tv_usec = 200000; setsockopt(s.getSocketFD(), SOL_SOCKET, SO_RCVTIMEO, &ta, sizeof ta);
    std::vector<std::thread> conns;
    while (!g_stop) {
        const int fd = s.accept();
        if (fd < 0) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
        conns.emplace_back([&s, fd] {
            timeval tv{}; tv.tv_usec = 200000; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            std::vector<uint8_t> buf(DGS::MAX_PACKET_SIZE);
            while (!g_stop) { const int n = s.receive(fd, buf.data(), buf.size()); if (n == 0) break; }
            s.closeClient(fd);
        });
    }
    for (auto& t : conns) t.join();
}

pid_t spawn(const std::string& bin, const std::vector<std::pair<std::string, std::string>>& env, const std::string& log) {
    std::fflush(stdout);
    const pid_t p = fork();
    if (p != 0) return p;
    if (!std::freopen(log.c_str(), "w", stdout)) _exit(126);
    dup2(fileno(stdout), fileno(stderr));
    setenv("DGS_CLUSTER_SECRET", "zone-ground-live", 1);
    setenv("HEAD_SERVER_HOST", "127.0.0.1", 1); setenv("HEAD_SERVER_PORT", std::to_string(kHead).c_str(), 1);
    setenv("PERSISTENCE_HOST", "127.0.0.1", 1); setenv("PERSISTENCE_PORT", std::to_string(kPers).c_str(), 1);
    setenv("WORLD_HOST", "127.0.0.1", 1);       setenv("WORLD_PORT", std::to_string(kWorld).c_str(), 1);
    unsetenv("DGS_UDP_KEY");
    for (const auto& [k, v] : env) setenv(k.c_str(), v.c_str(), 1);
    char tmpl[] = "/tmp/haruka_zg_live_XXXXXX";
    if (const char* d = mkdtemp(tmpl)) { if (chdir(d) != 0) {} }
    execl(bin.c_str(), bin.c_str(), (char*)nullptr);
    _exit(127);
}
} // namespace Live

void test_zone_ground_live() {
    beginTest("zone_ground_live");
    const char* dgs = std::getenv("HARUKA_DGS_BUILD");
    if (!dgs || !*dgs) { std::printf("    (sin HARUKA_DGS_BUILD: no se arrancan nodos)\n"); return; }
#ifdef HARUKA_RULES_LIB
    const std::string so = HARUKA_RULES_LIB;
#else
    const std::string so = "libharuka_rules.so";
#endif
    using namespace Live;
    signal(SIGPIPE, SIG_IGN);
    const std::string bin(dgs), logs = std::getenv("HARUKA_DGS_LOGS") ? std::getenv("HARUKA_DGS_LOGS") : "/tmp";
    const auto mat = std::filesystem::temp_directory_path() / "haruka_live_materials.json";
    { std::ofstream o(mat); o << kTable; }

    g_stop = false;
    std::thread head(sink, kHead), pers(sink, kPers);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // Reloj del mundo a ×600: un paso del campo (60 s) cada 0,1 s de verdad.
    const pid_t world = spawn(bin + "/world_node", {
        { "WORLD_TCP_PORT", std::to_string(kWorld) }, { "WORLD_PLAYER_PORT", std::to_string(kWorldPl) },
        { "WORLD_SEED", "1234" }, { "WORLD_PLANET_RADIUS", "6371000" }, { "WORLD_RATE", "600" },
        { "WORLD_START_MS", "3000000000" }, { "WEATHER_TIME_SCALE", "1" }, { "WORLD_STATE_FILE", "world.state" } },
        logs + "/zg_live_world.log");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const std::vector<std::pair<std::string, std::string>> common = {
        { "GAME_MODULE_SO", so }, { "HARUKA_RULES_MATERIALS", mat.string() },
        { "CHUNK_SIZE_X", "1000.0" }, { "CHUNK_SIZE_Y", "1000.0" }, { "CHUNK_SIZE_Z", "1000.0" } };
    auto valEnv = common;
    valEnv.push_back({ "VALIDADOR_TCP_PORT", std::to_string(kVal) }); valEnv.push_back({ "VALIDADOR_UDP_PORT", std::to_string(kValUdp) });
    const pid_t val = spawn(bin + "/validador_node", valEnv, logs + "/zg_live_validator.log");
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    auto zoneEnv = common;
    for (auto kv : std::vector<std::pair<std::string, std::string>>{
             { "ZONE_UDP_PORT", std::to_string(kZone) }, { "VALIDATOR_HOST", "127.0.0.1" }, { "VALIDATOR_TCP_PORT", std::to_string(kVal) },
             { "SOCIAL_HOST", "127.0.0.1" }, { "SOCIAL_TCP_PORT", "22988" }, { "ZONE_RESTORE", "0" }, { "ZONE_PERSIST_MS", "0" },
             { "CHUNK_X_MIN", "0" }, { "CHUNK_X_MAX", "10000" }, { "CHUNK_Y_MIN", "0" }, { "CHUNK_Y_MAX", "10000" },
             { "CHUNK_Z_MIN", "0" }, { "CHUNK_Z_MAX", "10000" }, { "ENTITY_LEASE_MS", "60000" } })
        zoneEnv.push_back(kv);
    const pid_t zone = spawn(bin + "/zone_node", zoneEnv, logs + "/zg_live_zone.log");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));

    // EL JUGADOR: manda su posición cada 100 ms y recoge el campo que le llega.
    const Table T = loadTable();
    GroundField client = clientField(T);
    const glm::dvec3 me = kDir * (R + 1.7);
    const double km = 1000.0;
    auto local = [&](const glm::dvec3& g, int32_t c[3], float l[3]) {
        for (int k = 0; k < 3; ++k) { c[k] = (int32_t)std::floor(g[k] / km); l[k] = (float)(g[k] - c[k] * km); }
    };
    DGS::UDPSocket udp; udp.bind(0);
    { timeval tv{}; tv.tv_usec = 20000; setsockopt(udp.getSocketFD(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); }
    const uint32_t uuid = 7777;
    size_t blobs = 0, bad = 0, bytes = 0, maxBlob = 0;
    int ack = -1; uint32_t reqId = 0;
    uint64_t watch = 0; int hottest = 0;   // la celda del fuego y el mayor calor que le llegó (se enfría en pocos pasos)
    auto pump = [&](uint64_t forMs) {
        const uint64_t until = ms() + forMs; uint64_t nextSend = 0;
        std::vector<uint8_t> buf(DGS::MAX_PACKET_SIZE); std::string from; int port = 0;
        while (ms() < until) {
            if (ms() >= nextSend) {
                DGS::EntityTransfer e{}; e.uuid = uuid; e.type = DGS::ENT_PLAYER;
                int32_t c[3]; float l[3]; local(me, c, l);
                e.chunkX = c[0]; e.chunkY = c[1]; e.chunkZ = c[2]; e.pos[0] = l[0]; e.pos[1] = l[1]; e.pos[2] = l[2];
                DGS::Packet p; p.pack(e); udp.send("127.0.0.1", kZone, p.getRawData(), p.getSize());
                nextSend = ms() + 100;
            }
            const int n = udp.receive(buf.data(), buf.size(), from, port);
            if (n <= 0) continue;
            DGS::Packet p; p.setBuffer(buf.data(), (size_t)n);
            if (buf[0] == DGS::PKT_FIELD_STATE) {
                std::vector<uint8_t> blob;
                if (!DGS::unpackFieldState(p, blob)) { ++bad; continue; }
                ++blobs; bytes += blob.size(); maxBlob = std::max(maxBlob, blob.size());
                if (!client.merge(blob.data(), blob.size())) ++bad;
                if (const auto* w = watch ? client.find(watch) : nullptr) hottest = std::max(hottest, std::max(w->heatC100, w->flameC100));
            } else if (buf[0] == DGS::PKT_ACTION_ACK) {
                DGS::ActionAck a{};
                if (p.tryUnpackActionAck(a) && a.requestId == reqId) ack = a.accepted;
            }
        }
    };
    pump(4000);
    std::printf("    en vivo: %zu datagramas de campo (%zu bytes, el mayor %zu), %zu rechazados, %zu celdas en el cliente\n",
                blobs, bytes, maxBlob, bad, client.size());
    CHECK(blobs > 0 && bad == 0 && client.size() > 0, "EN VIVO: el nodo de zona simula el campo y se lo manda al jugador");
    CHECK(maxBlob <= 1000, "en datagramas de 1000 B como mucho");

    // FUEGO a 15 m: ACTION_INTERACT → validador → zona → campo → jugador.
    const glm::dvec3 spot = me + glm::normalize(glm::cross(kDir, glm::dvec3(1, 0, 0))) * 15.0;
    const uint64_t cell = client.cellOf(spot);
    watch = cell;
    Network::FieldEvent ev; ev.magic = Network::kFieldEventMagic; ev.kind = Network::FieldHeat; ev.amount = 900.0f;
    {
        DGS::ActionRequest a{}; a.requestId = reqId = 4242; a.actor = uuid; a.action = DGS::ACTION_INTERACT;
        int32_t c[3]; float l[3]; local(spot, c, l);
        a.chunkX = c[0]; a.chunkY = c[1]; a.chunkZ = c[2]; a.pos[0] = l[0]; a.pos[1] = l[1]; a.pos[2] = l[2];
        a.dataSize = sizeof ev; std::memcpy(a.data, &ev, sizeof ev);
        DGS::Packet p; p.pack(a); udp.send("127.0.0.1", kZone, p.getRawData(), p.getSize());
    }
    pump(4000);
    const auto* c = client.find(cell);
    std::printf("    fuego: veredicto %d · en la celda llegó hasta %d c°/100 · ahora calor %d, llama %d\n", ack, hottest,
                c ? c->heatC100 : -1, c ? c->flameC100 : -1);
    CHECK(ack == 1, "el validador acepta la ACTION_INTERACT y el jugador recibe el sí");
    CHECK(c && hottest > 0, "y el calor que puso la zona le llega al jugador en su campo");

    g_stop = true;
    for (pid_t p : { zone, val, world }) if (p > 0) kill(p, SIGTERM);
    for (pid_t p : { zone, val, world }) if (p > 0) waitpid(p, nullptr, 0);
    head.join(); pers.join();
    std::filesystem::remove(mat);
}

// ── CONTRA UN CLÚSTER DESPLEGADO (el mini PC): el cliente del dgs de verdad (login, cabeza, UDP sellado) ──────────────
// Solo con HARUKA_CLUSTER_USER (y la contraseña en HARUKA_CLUSTER_PASS_FILE, que nunca se imprime) y
// HARUKA_CLUSTER_MATERIALS = el materials.json que lleva el servidor (el del juego). Cabeza y login por defecto: los
// del mini PC, por nombre con la IP de respaldo.
void test_zone_ground_cluster() {
    beginTest("zone_ground_cluster");
    const char* user = std::getenv("HARUKA_CLUSTER_USER");
    const char* passFile = std::getenv("HARUKA_CLUSTER_PASS_FILE");
    const char* matPath = std::getenv("HARUKA_CLUSTER_MATERIALS");
    if (!user || !passFile || !matPath) { std::printf("    (sin HARUKA_CLUSTER_USER/PASS_FILE/MATERIALS: no se toca ningún clúster)\n"); return; }
    auto env = [](const char* k, const char* d) { const char* v = std::getenv(k); return std::string(v && *v ? v : d); };
    std::string pass; { std::ifstream f(passFile); std::getline(f, pass); }
    MaterialTable table; GroundField::Config cfg;
    {
        std::ifstream f(matPath); json j; f >> j; std::vector<std::string> e;
        CHECK(table.load(j, e) && j.contains("ground"), "se carga la tabla del juego");
        cfg = GroundField::Config::fromJson(j["ground"], table, e);
    }
    GroundField client;
    client.configure(cfg, &table, [](const glm::dvec3&, double, const GroundField::ClimateSample&) { return GroundField::SkySample{}; },
                     [](const glm::dvec3&) { return GroundField::ClimateSample{}; });

    DGS::Client net;
    const bool up = net.connect(env("HARUKA_CLUSTER_HEAD", "head.florem.net,192.168.0.22"), std::atoi(env("HARUKA_CLUSTER_HEAD_PORT", "24434").c_str()),
                                user, pass, env("HARUKA_CLUSTER_LOGIN", "login.florem.net,192.168.0.22"),
                                std::atoi(env("HARUKA_CLUSTER_LOGIN_PORT", "24443").c_str()));
    pass.assign(pass.size(), '\0');
    CHECK(up, "entra en el clúster (login + cabeza)");
    if (!up) return;
    for (int i = 0; i < 100 && net.worldInfo().radius <= 0.0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const DGS::WorldInfo wi = net.worldInfo();
    std::printf("    planeta del clúster: semilla %u, radio %.0f m\n", (unsigned)wi.seed, wi.radius);
    CHECK(wi.radius > 1.0, "el world_node da el planeta");
    if (wi.radius <= 1.0) { net.disconnect(); return; }
    const glm::dvec3 pc(wi.center[0], wi.center[1], wi.center[2]);
    const glm::dvec3 me = pc + kDir * (wi.radius + 1.7);
    const double km = 1000.0;
    auto local = [&](const glm::dvec3& g, int32_t c[3], float l[3]) {
        for (int k = 0; k < 3; ++k) { c[k] = (int32_t)std::floor(g[k] / km); l[k] = (float)(g[k] - c[k] * km); }
    };
    const uint32_t uuid = net.sessionId();
    const glm::dvec3 spot = me + glm::normalize(glm::cross(kDir, glm::dvec3(1, 0, 0))) * 15.0;
    const uint64_t cell = client.cellOf(spot - pc);
    size_t blobs = 0, bad = 0, bytes = 0; int hottest = 0;
    auto pump = [&](uint64_t forMs) {
        const uint64_t until = Live::ms() + forMs;
        while (Live::ms() < until) {
            int32_t c[3]; float l[3]; local(me, c, l);
            const float rot[4] = { 0, 0, 0, 1 };
            net.sendState(uuid, c[0], c[1], c[2], l, rot);
            for (const auto& blob : net.takeFieldState()) {
                ++blobs; bytes += blob.size();
                if (!client.merge(blob.data(), blob.size())) ++bad;
            }
            if (const auto* w = client.find(cell)) hottest = std::max(hottest, std::max(w->heatC100, w->flameC100));
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    };
    pump(8000);
    std::printf("    clúster: %zu datagramas de campo (%zu bytes), %zu rechazados, %zu celdas en el cliente\n", blobs, bytes, bad, client.size());
    CHECK(blobs > 0 && bad == 0 && client.size() > 0, "CLÚSTER: la zona simula el campo y se lo manda al jugador (misma huella de tabla)");

    Network::FieldEvent ev; ev.magic = Network::kFieldEventMagic; ev.kind = Network::FieldHeat; ev.amount = 900.0f;
    int32_t c[3]; float l[3]; local(spot, c, l);
    const uint32_t req = net.sendAction(uuid, DGS::ACTION_INTERACT, 0, c[0], c[1], c[2], l, 0, (const uint8_t*)&ev, (uint16_t)sizeof ev);
    int ack = -1;
    // El evento entra en el PASO siguiente del campo (60 s de reloj del mundo; en el mini PC el reloj va a ×1).
    const uint64_t until = Live::ms() + 90000;
    while (Live::ms() < until && (ack < 0 || hottest == 0)) {
        for (const auto& a : net.pollActionResults()) if (a.requestId == req) ack = a.accepted;
        pump(200);
    }
    std::printf("    fuego en el clúster: veredicto %d · en la celda llegó hasta %d c°/100\n", ack, hottest);
    CHECK(ack == 1, "el validador del clúster acepta prender fuego");
    CHECK(hottest > 0, "y el calor que puso la zona llega al jugador");
    net.disconnect();
}
#endif

HARUKA_REGISTER_TESTS(
    { "zone_ground_shares", test_zone_ground_shares },
    { "zone_ground_events", test_zone_ground_events },
    { "zone_ground_handoff", test_zone_ground_handoff },
#if defined(HARUKA_NETWORK) && !defined(_WIN32)
    { "zone_ground_module", test_zone_ground_module },
    { "zone_ground_live", test_zone_ground_live },
    { "zone_ground_cluster", test_zone_ground_cluster },
#endif
);
