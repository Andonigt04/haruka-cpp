// Application — DGS network bridge.
// Thin adapters between the engine's world-space transforms/chat and the DGS
// client (chunk-local quantisation, connection setup, status queries). Entire
// file compiles to nothing when networking is disabled.

#include "Application.h"

#ifdef HARUKA_NETWORK
// PlaceAction / ActionHeader: el payload que el modulo de reglas lee detras de la cabecera.
#include "include/dgs/game_module.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

namespace Haruka { namespace Core {

void Application::sendPlayerState(uint32_t uuid, const Haruka::Tools::WorldPos& pos, const Haruka::Tools::Rotation& rot,
                                  const uint8_t* data, uint16_t size) {
    if (!m_dgs.isConnected()) return;
    int32_t cx = (int32_t)std::floor(pos.x / Haruka::Tools::Units::KM);
    int32_t cy = (int32_t)std::floor(pos.y / Haruka::Tools::Units::KM);
    int32_t cz = (int32_t)std::floor(pos.z / Haruka::Tools::Units::KM);
    float localPos[3] = {
        (float)(pos.x - cx * Haruka::Tools::Units::KM),
        (float)(pos.y - cy * Haruka::Tools::Units::KM),
        (float)(pos.z - cz * Haruka::Tools::Units::KM)
    };
    float rotF[4] = { (float)rot.x, (float)rot.y, (float)rot.z, (float)rot.w };
    m_dgs.sendState(uuid, cx, cy, cz, localPos, rotF, data, size);
}



uint32_t Application::sendPlacePiece(uint32_t actor, uint16_t typeId,
                                const Haruka::Tools::WorldPos& pos, const glm::dquat& orient) {
    if (!m_dgs.isConnected()) return 0;

    // El payload que el modulo espera detras de la cabecera: `PlaceAction`. Posicion GLOBAL en
    // doubles y cuaternion, que es como el cliente valida su propia colocacion — el servidor corre
    // exactamente la misma comprobacion, no una reimplementacion parecida.
    DGS::PlaceAction pa{};
    pa.typeId  = typeId;
    pa.pos[0]  = pos.x; pa.pos[1] = pos.y; pa.pos[2] = pos.z;
    pa.quat[0] = orient.x; pa.quat[1] = orient.y; pa.quat[2] = orient.z; pa.quat[3] = orient.w;

    const int32_t cx = (int32_t)std::floor(pos.x / Haruka::Tools::Units::KM);
    const int32_t cy = (int32_t)std::floor(pos.y / Haruka::Tools::Units::KM);
    const int32_t cz = (int32_t)std::floor(pos.z / Haruka::Tools::Units::KM);
    const float local[3] = {
        (float)(pos.x - cx * Haruka::Tools::Units::KM),
        (float)(pos.y - cy * Haruka::Tools::Units::KM),
        (float)(pos.z - cz * Haruka::Tools::Units::KM)
    };

    return m_dgs.sendAction(actor, DGS::ACTION_PLACE, /*target*/0, cx, cy, cz, local, 0,
                     (const uint8_t*)&pa, (uint16_t)sizeof(pa));
}

uint32_t Application::sendDropItem(uint32_t actor, const Haruka::Tools::WorldPos& pos, const std::string& kind) {
    if (!m_dgs.isConnected()) return 0;
    const int32_t cx = (int32_t)std::floor(pos.x / Haruka::Tools::Units::KM);
    const int32_t cy = (int32_t)std::floor(pos.y / Haruka::Tools::Units::KM);
    const int32_t cz = (int32_t)std::floor(pos.z / Haruka::Tools::Units::KM);
    const float local[3] = {
        (float)(pos.x - cx * Haruka::Tools::Units::KM),
        (float)(pos.y - cy * Haruka::Tools::Units::KM),
        (float)(pos.z - cz * Haruka::Tools::Units::KM)
    };
    // El payload es QUE es: el vecino no puede adivinar que una piedra es una piedra. Sin `PlaceAction`
    // porque no hay pieza que encajar — tirar no es construir.
    return m_dgs.sendAction(actor, DGS::ACTION_DROP, /*target*/0, cx, cy, cz, local, 0,
                            (const uint8_t*)kind.c_str(), (uint16_t)kind.size());
}


uint32_t Application::sendEntityAction(uint16_t action, uint32_t target, uint32_t other) {
    if (!m_dgs.isConnected()) return 0;
    const float local[3] = { 0.0f, 0.0f, 0.0f };   // sobre algo que existe: la zona lo busca por uuid
    return m_dgs.sendAction(m_dgs.sessionId(), action, target, 0, 0, 0, local, 0,
                            other ? (const uint8_t*)&other : nullptr, other ? (uint16_t)sizeof(other) : (uint16_t)0);
}

uint32_t Application::sendRemoveObject(uint32_t uuid) {
    const uint32_t req = sendEntityAction(DGS::ACTION_REMOVE, uuid, 0);
    if (req) m_entitySync.releaseWorldObject(uuid);
    return req;
}

std::vector<DGS::ActionAck> Application::pollActionResults() {
    std::vector<DGS::ActionAck> out;
    out.swap(m_gameAcks);
    return out;
}

void Application::syncNetwork() {
    m_entitySync.sync(m_dgs, _currentScene, m_digSync);

    const auto retract = [this](uint64_t id) { if (_planetarySystem) _planetarySystem->retractGroundStroke(id); };
    for (const auto& ack : m_dgs.pollActionResults())
        if (!m_digSync.onAck(ack.requestId, ack.accepted != 0, retract) && m_gameAcks.size() < 1024) m_gameAcks.push_back(ack);

    const bool online = m_dgs.isConnected();
    if (!_planetarySystem) return;
    if (!online) {
        _planetarySystem->setGroundShare({});
        m_digSync.clear();
        return;
    }
    _planetarySystem->setGroundShare([this](World::GroundStroke& s) { return m_digSync.submit(s); });

    auto* tp = _planetarySystem->activeTerrestrialMut();
    if (!tp || !tp->vox().configured()) return;
    if (const uint64_t e = tp->vox().strokesEpoch(); e != m_groundEpoch) { m_groundEpoch = e; m_digSync.groundReset(); }
    m_digSync.pump(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(),
                   [this](const Network::DigSync::Request& q) {
                       return m_dgs.sendAction(m_dgs.sessionId(), DGS::ACTION_APPEND, 0, q.chunk[0], q.chunk[1], q.chunk[2], q.pos, 0, q.data, q.size);
                   }, retract);
    // Arriving where much has been dug is thousands of strokes: a slice per frame, not a stall.
    m_digSync.apply(2.0, [this](const World::GroundStroke& s, uint64_t id) { _planetarySystem->applyGroundStroke(s, id, /*mine*/false); });
}

uint32_t Application::networkSessionUuid() const {
    return m_dgs.sessionId();
}

// ONE door for the player's state: the speed is set by the zone (`client_claims_e2e`), and health,
// damage and inventory are GAME data (they differ per game and need not look like `DGS::Stats`), so
// they travel in the opaque payload of `sendPlayerState`. See docs/history/2026-09-07-send-player-state-one-door.md

bool Application::networkHasWorldTime() const {
    return m_dgs.hasWorldTime();
}

double Application::networkWorldTimeSeconds() const {
    return m_dgs.worldTimeSeconds();
}

Application::NetLinkStats Application::networkLinkStats() {
    NetLinkStats o;
    if (!m_dgs.isConnected()) return o;
    const DGS::Client::LinkStats s = m_dgs.stats();
    o.txBytes = s.txBytes; o.rxBytes = s.rxBytes;
    o.headMs = s.headRttMs; o.headMinMs = s.headRttMinMs; o.headAvgMs = s.headRttAvgMs; o.headMaxMs = s.headRttMaxMs;
    o.zoneMs = s.zoneRttMs; o.zoneMinMs = s.zoneRttMinMs; o.zoneAvgMs = s.zoneRttAvgMs; o.zoneMaxMs = s.zoneRttMaxMs; o.pingsLost = s.pingsLost;
    o.zone = m_dgs.zoneEndpoint();
    return o;
}


void Application::sendPlayerChat(uint32_t uuid, const std::string& username, const std::string& text,
                                 uint8_t channel) {
    if (!m_dgs.isConnected()) return;
    m_dgs.sendChat(uuid, username, text, channel);
}

std::vector<DGS::ChatMessage> Application::pollPlayerChats() {
    return m_dgs.pollChats();
}

bool Application::connectDGS(const std::string& headHost, int headPort,
                               const std::string& email,    const std::string& password,
                               const std::string& apiHost,  int apiPort) {
    return m_dgs.connect(headHost, headPort, email, password,
                         apiHost.empty() ? headHost : apiHost,
                         apiPort <= 0   ? headPort + 1 : apiPort);
}

// EL MUNDO LO DESCRIBE EL SERVIDOR (PKT_WORLD_INFO del world_node). El planeta de la escena trae su
// propia seed (o ninguna → hash del nombre), y las zonas/el validador evalúan terreno y clima con la
// del world_node: dos fuentes para el mismo mundo = el cliente pisa un suelo que el servidor no ve y
// mira una tormenta que el servidor no tiene. Así que con sesión manda el servidor: se escribe su
// descripción en el objeto planeta de la escena y se regenera por el MISMO camino que el editor
// (`updatePlanetFromScene`), para que el planeta salga idéntico a uno que ya trajera esos valores.
// Se aplica una vez por `version` (hash de la descripción): reconectar con el mismo mundo no regenera.
void Application::applyWorldInfo() {
    const DGS::WorldInfo wi = m_dgs.worldInfo();
    if (wi.version == 0 || wi.version == m_worldInfoApplied) return;
    if (!_planetarySystem || !_currentScene) return;   // sin escena aún: se reintenta el próximo frame
    m_worldInfoApplied = wi.version;   // antes de aplicar: un fallo no se repite cada frame

    // El clima toma la seed de `m_planets` (idempotente por seed, ver WeatherSystem::configure),
    // así que basta con regenerar el planeta; el ritmo va aparte.
    _planetarySystem->weatherMut().setTimeScale(wi.weatherTimeScale);

    std::shared_ptr<Scene::SceneObject> home;
    for (auto& o : _currentScene->getObjectsMutable())
        if (o && o->flags.originShiftingTarget && o->surfaceConfig.is_object() && !o->surfaceConfig.empty()) {
            home = o; break;
        }
    if (!home) {
        HARUKA_LOGW("Network", "world_node describe un planeta (seed %u, r=%.0f m) pero la escena no tiene "
                    "planeta hogar: no hay nada que regenerar", wi.seed, wi.radius);
        return;
    }

    bool changed = false;
    const uint32_t sceneSeed = home->surfaceConfig.value("seed", 0u);
    if (wi.seed == 0) {
        // seed 0 en el servidor = deriveWorldParams(0); en el motor = hash(nombre). Nunca coinciden.
        HARUKA_LOGW("Network", "world_node manda seed 0: el motor usaría hash('%s') — se deja la de la escena "
                    "y cliente/servidor NO verán el mismo terreno. Fija la seed en el world_node.",
                    home->name.c_str());
    } else if (sceneSeed != wi.seed) {
        HARUKA_LOGW("Network", "'%s': seed de la escena %u -> la del servidor %u (regenerando)",
                    home->name.c_str(), sceneSeed, wi.seed);
        home->surfaceConfig["seed"] = wi.seed;
        changed = true;
    }
    if (wi.radius > 0.0) {
        const double cur = std::max({ home->scale.x, home->scale.y, home->scale.z });
        if (std::abs(cur - wi.radius) > 0.5) {
            HARUKA_LOGW("Network", "'%s': radio de la escena %.0f m -> el del servidor %.0f m (regenerando)",
                        home->name.c_str(), cur, wi.radius);
            home->scale = Tools::DScale(wi.radius);
            changed = true;
        }
    }
    // ⚠️ RELIEF Y PROFILE NO DECIDEN NADA EN ESTA RAMA, ni aquí ni en el servidor. Solo los lee el
    // muestreador analítico (`sampleTerrainV2`, World/Terrain/TerrainSample.h), que es un STUB que
    // devuelve 0; el terreno real sale del BAKE del planeta (geología del seed + mapa/rango de elevación
    // de la escena). Lo que hace que cliente y servidor pisen el mismo suelo es: seed + radio (arriba) +
    // el CAMPO DE ALTURA horneado entregado al módulo de reglas (`haruka_rules_set_height_field`,
    // Network/HeightField.h). Atar relief/profile a la geología cambiaría el bake y rompería esa paridad.
    if (wi.relief != 1.0f || wi.profile != 0)
        HARUKA_LOGI("Network", "world_node manda relief=%.2f profile=%d: el terreno de este motor no los usa "
                    "(lo deciden seed, radio y el campo de altura horneado)", wi.relief, wi.profile);

    if (changed) _planetarySystem->updatePlanetFromScene(*_currentScene, home->name);
}

bool Application::isNetworkConnected() const { return m_dgs.isConnected(); }
int  Application::getGhostCount()      const { return (int)m_ghostObjects.size(); }

}} // namespace Haruka::Core

#endif // HARUKA_NETWORK
