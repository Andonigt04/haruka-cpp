#include "Haruka/Network/ZoneGround.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Haruka/World/Planet/Climate.h"

namespace Haruka::Network {

using World::Materials::GroundField;
using World::Materials::MaterialId;

bool ZoneGround::configure(const Setup& s) {
    m_set = s;
    m_players.clear(); m_lastShared = -1; m_weatherAt = -1e300;
    if (!s.table || s.table->size() == 0 || s.radius <= 0.0 || !s.groundM) return false;
    // EL MISMO CIELO QUE EL CLIENTE: semilla del mundo, misma escala de tiempo (ApplicationNetwork la copia de
    // PKT_WORLD_INFO) y, en cada paso, el reloj del mundo de ese paso.
    m_weather.configure(s.seed, s.radius);
    m_weather.setTimeScale(s.weatherTimeScale);
    GroundField::Config cfg = s.cfg;
    cfg.planetRadiusM = s.radius;
    auto sky = [this](const glm::dvec3& dir, double t, const GroundField::ClimateSample& cl) {
        if (t != m_weatherAt) { m_weather.setTime(t); m_weatherAt = t; }
        const World::WeatherSample x = m_weather.sampleAt(dir, cl.tempC, cl.humidity, cl.groundM, cl.water);
        GroundField::SkySample o; o.tempC = x.tempC; o.snow = x.snowAmount(); o.rain = x.rainAmount(); o.wind = x.wind;
        return o;
    };
    // EL MISMO CLIMA: `ClimateOutput` sobre la cota que pisa el cliente (TerrestrialPlanet::fieldSampleAt hace esto).
    auto climate = [this](const glm::dvec3& dirIn) {
        const glm::dvec3 dir = glm::normalize(dirIn);
        const double elevKm = m_set.groundM(dir) / 1000.0;
        const bool ocean = elevKm < 0.0;
        const World::Planet::ClimateOutput clim;
        GroundField::ClimateSample c;
        c.tempC = (float)clim.temperature(dir, elevKm, ocean);
        c.humidity = (float)clim.humidity(dir, elevKm, ocean);
        c.groundM = (float)(std::max(elevKm, 0.0) * 1000.0);
        c.water = ocean ? 1.0f : 0.0f;
        return c;
    };
    m_field.configure(cfg, s.table, sky, climate);
    return m_field.configured();
}

void ZoneGround::seePlayer(uint32_t uuid, const glm::dvec3& globalPos) {
    const glm::dvec3 rel = globalPos - m_set.center;
    if (glm::length(rel) < 1.0) return;
    Player& p = m_players[uuid];
    p.pos = globalPos; p.dir = glm::normalize(rel); p.seenMs = m_nowMs; p.seenNow = true;
}

bool ZoneGround::sane(const FieldEvent& e, const World::Materials::MaterialTable& table) {
    if (!std::isfinite(e.amount) || e.amount <= 0.0f) return false;
    if (e.kind == FieldHeat) return e.amount <= kFieldMaxHeatC;
    const auto* m = table.get((MaterialId)e.material);
    return e.kind == FieldDeposit && m && m->phase != World::Materials::Phase::Gas && e.amount <= kFieldMaxDepositM;
}

int ZoneGround::event(uint32_t actor, const double at[3], const FieldEvent& e) {
    if (!configured() || !sane(e, *m_set.table)) return 0;
    const float amount = e.amount;
    auto it = m_players.find(actor);
    if (it == m_players.end()) return 0;   // quien pide no es un jugador que esta zona avance
    const glm::dvec3 p(at[0], at[1], at[2]);
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return 0;
    if (glm::length(p - it->second.pos) > kFieldReachM) return 0;   // no llega
    const glm::dvec3 rel = p - m_set.center;
    if (glm::length(rel) < 1.0) return 0;
    // Sin un primer paso el campo no sabe "cuándo" es: crear la celda en el paso 0 le haría ponerse al día desde el
    // principio de los tiempos. Solo pasa en el primer tick tras arrancar la zona.
    if (m_field.fieldStep() < 0) return 0;
    const uint64_t cell = m_field.cellOf(rel);
    m_field.touch(cell, m_field.fieldStep());
    if (e.kind == FieldHeat) m_field.addHeat(cell, amount);
    else                     m_field.deposit(cell, (MaterialId)e.material, amount);
    return 1;
}

void ZoneGround::step(double worldTimeS, uint64_t nowMs, size_t budget) {
    if (!configured()) return;
    // Los que hace 30 s que no se ven se han ido (otra zona, desconexión): su cola también.
    // ⚠️ Visto en este paso (aún sin reloj: el `nowMs` de antes) cuenta como visto AHORA; y la resta se hace sin dar
    // la vuelta si el reloj del host retrocede.
    m_nowMs = nowMs;
    for (auto it = m_players.begin(); it != m_players.end();) {
        Player& p = it->second;
        if (p.seenNow) { p.seenMs = nowMs; p.seenNow = false; }
        it = (nowMs > p.seenMs && nowMs - p.seenMs > 30000) ? m_players.erase(it) : std::next(it);
    }
    const int64_t now = m_field.stepAt(worldTimeS);
    for (auto& [id, p] : m_players) m_field.materializeAround(p.dir, m_set.interestM, now, 400);
    m_field.advance(worldTimeS, budget);
    // REPARTIR, cuando el campo ha dado un paso (o alguien acaba de llegar): a cada uno lo de su alrededor que cambió
    // desde lo último que se le mandó; todo, si es nuevo o le toca el repaso.
    const int64_t s = m_field.fieldStep();
    for (auto& [id, p] : m_players) {
        const bool fresh = p.sentStep < 0;
        if (!fresh && s == p.sentStep) continue;
        const bool full = fresh || s - p.fullStep >= m_set.refreshSteps;
        std::vector<uint64_t> ids;
        for (uint64_t c : m_field.cellsAround(p.dir, m_set.interestM))
            if (full || m_field.changedAt(c) > p.sentStep) ids.push_back(c);
        p.queue.clear();   // lo viejo sin mandar queda superado por esto
        for (auto& blob : m_field.serializeChunks(ids, m_set.datagramBytes)) p.queue.push_back(std::move(blob));
        p.sentStep = s;
        if (full) p.fullStep = s;
    }
    m_lastShared = s;
}

size_t ZoneGround::nextFor(uint32_t observer, uint8_t* out, size_t cap) {
    auto it = m_players.find(observer);
    if (it == m_players.end() || it->second.queue.empty()) return 0;
    const std::vector<uint8_t>& b = it->second.queue.front();
    if (b.size() > cap) { it->second.queue.pop_front(); return 0; }   // no cabe: se descarta (el repaso lo trae)
    std::memcpy(out, b.data(), b.size());
    const size_t n = b.size();
    it->second.queue.pop_front();
    return n;
}

std::vector<uint64_t> ZoneGround::cellsIn(const glm::dvec3& center, double radius) const {
    std::vector<uint64_t> out;
    if (!configured() || !(radius > 0.0)) return out;
    for (uint64_t id : m_field.cellIds())
        if (glm::length(m_set.center + m_field.centerOf(id) * m_set.radius - center) <= radius) out.push_back(id);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<uint8_t> ZoneGround::serializeRegion(const glm::dvec3& center, double radius) const {
    const auto cells = cellsIn(center, radius);
    return cells.empty() ? std::vector<uint8_t>{} : m_field.serialize(cells);
}

bool ZoneGround::mergeRegion(const uint8_t* p, size_t n) {
    // Se incorpora tal cual (lo simuló el nodo que lo tenía); las que van por detrás se ponen al día aquí, y `merge`
    // nunca deja que una copia vieja pise una más nueva.
    return configured() && m_field.merge(p, n);
}

void ZoneGround::rejoin(uint32_t uuid) {
    auto it = m_players.find(uuid);
    if (it == m_players.end()) return;   // aún no lo conocía: ya será nuevo
    it->second.sentStep = -1; it->second.fullStep = -1; it->second.queue.clear();
}

void ZoneGround::dropRegion(const glm::dvec3& center, double radius) {
    for (uint64_t id : cellsIn(center, radius)) m_field.forget(id);
}

} // namespace Haruka::Network
