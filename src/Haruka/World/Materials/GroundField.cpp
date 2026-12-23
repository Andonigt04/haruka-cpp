#include "Haruka/World/Materials/GroundField.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

#include <nlohmann/json.hpp>

#include "Haruka/World/Terrain/CubeSphere.h"

namespace Haruka::World::Materials {

namespace {

// La celda: cara (3 bits) | i (28 bits) | j (28 bits). Nivel hasta 28 → celdas de 3 cm en la Tierra.
uint64_t pack(int face, uint32_t i, uint32_t j) { return (uint64_t(face) << 56) | (uint64_t(i) << 28) | uint64_t(j); }
void unpack(uint64_t c, int& face, uint32_t& i, uint32_t& j) {
    face = int(c >> 56); i = uint32_t((c >> 28) & 0xFFFFFFFu); j = uint32_t(c & 0xFFFFFFFu);
}

int16_t toTemp(double c) { return (int16_t)std::clamp<long>(std::lround(c * 100.0), -32000, 32000); }
uint16_t toUnit(double v) { return (uint16_t)std::clamp<long>(std::lround(v * 65535.0), 0, 65535); }
int32_t toThick(double m) { return (int32_t)std::clamp<long long>(std::llround(m / GroundField::kThickUnitM), 0, 2000000000LL); }

/// El valor de `var` en la celda para una transición.
double envOf(EnvVar v, double tempC, double wet) { return v == EnvVar::TempC ? tempC : wet; }

struct Fnv {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, size_t n) { auto* c = (const unsigned char*)p; for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ull; } }
    template <class T> void put(T v) { bytes(&v, sizeof v); }
};

template <class T> void put(std::vector<uint8_t>& o, T v) { const auto* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof v); }
template <class T> bool get(const uint8_t*& p, const uint8_t* end, T& v) {
    if (size_t(end - p) < sizeof v) return false;
    std::memcpy(&v, p, sizeof v); p += sizeof v; return true;
}

constexpr uint32_t kFormat = 2;   // 2: + calor y cota del terreno

// Los ejes de la rejilla de cada cara en 3D (la dirección de +i y de +j), los de `cubeFaceToDir`: la cara 0 es
// p = (1, ly, −lx), así que +i (lx) va hacia −z y +j (ly) hacia +y. Lo fija el test `ground_field_axes`.
const glm::dvec3 kAxisI[6] = { {0, 0, -1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {-1, 0, 0} };
const glm::dvec3 kAxisJ[6] = { {0, 1, 0},  {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0} };

// Las 4 vecinas en la MISMA cara: +i, −i, +j, −j. Por los bordes de cara no se intercambia (ver MATERIALES.md).
bool neighbour(uint64_t c, int k, int level, uint64_t& out) {
    int face; uint32_t i, j; unpack(c, face, i, j);
    const uint32_t n = 1u << level;
    switch (k) {
    case 0: if (i + 1 >= n) return false; ++i; break;
    case 1: if (i == 0)     return false; --i; break;
    case 2: if (j + 1 >= n) return false; ++j; break;
    default: if (j == 0)    return false; --j; break;
    }
    out = pack(face, i, j); return true;
}

int32_t total(const std::vector<GroundField::Layer>& s) { int64_t t = 0; for (const auto& l : s) t += l.thick; return (int32_t)std::min<int64_t>(t, INT32_MAX); }

} // namespace

GroundField::Config GroundField::Config::fromJson(const nlohmann::json& j, const MaterialTable& table, std::vector<std::string>& errors) {
    Config c;
    if (!j.is_object()) { errors.push_back("ground: no es un objeto"); return c; }
    auto num = [&](const char* k, double& out, double lo, double hi) {
        auto it = j.find(k); if (it == j.end()) return;
        if (!it->is_number() || it->get<double>() < lo || it->get<double>() > hi) { errors.push_back(std::string("ground.") + k + " fuera de rango"); return; }
        out = it->get<double>();
    };
    double level = c.cellLevel;
    num("cellLevel", level, 4, 28); c.cellLevel = (int)level;
    num("stepS", c.stepS, 0.01, 86400);
    num("timeScale", c.timeScale, 0.001, 1e6);
    num("snowfallMPerHour", c.snowfallMPerHour, 0, 10);
    num("wetPerHour", c.wetPerHour, 0, 1e4);
    num("dryPerHour", c.dryPerHour, 0, 1e4);
    num("meltWetPerM", c.meltWetPerM, 0, 1e4);
    num("startColdC", c.startColdC, -100, 100);
    num("startMPerDegC", c.startMPerDegC, 0, 100);
    num("startMaxM", c.startMaxM, 0, 1000);
    num("fullCoverM", c.fullCoverM, 0.001, 100);
    num("planetRadiusM", c.planetRadiusM, 1, 1e9);
    num("heatCapJm2K", c.heatCapJm2K, 1, 1e12);
    num("coolPerHour", c.coolPerHour, 0, 1e4);
    num("spreadPerHour", c.spreadPerHour, 0, 1e4);
    num("windSpreadPerMs", c.windSpreadPerMs, 0, 10);
    num("fireWetMax", c.fireWetMax, 0, 1);
    num("dryPerDegCHour", c.dryPerDegCHour, 0, 10);
    num("blowKgPerMPerSPerMs", c.blowKgPerMPerSPerMs, 0, 100);
    num("blowWetGain", c.blowWetGain, 0, 1000);
    if (auto it = j.find("snow"); it != j.end()) {
        if (!it->is_string() || !(c.snowMaterial = table.find(it->get<std::string>())))
            errors.push_back("ground.snow: tiene que ser el nombre de un material de la tabla");
    }
    return c;
}

void GroundField::configure(const Config& c, const MaterialTable* table, Sky sky, Climate climate) {
    m_cfg = c; m_table = table; m_sky = std::move(sky); m_climate = std::move(climate);
    m_cells.clear(); ++m_version;
    m_step = -1; m_events.clear(); restartStep();
    // tan() no es igual al último bit en todas las bibliotecas de C: redondeada a 1e-4, sí (salvo en un borde de
    // redondeo, que para ángulos escritos a mano no ocurre). Lo trascendente nunca entra en las reglas sin esto.
    m_slope.assign(table ? table->size() + 1 : 1, 1e9);
    if (table) for (size_t m = 1; m < m_slope.size(); ++m) {
        const Material* x = table->get((MaterialId)m);
        if (x && x->phase != Phase::Solid && x->reposeDeg < 90.0)
            m_slope[m] = double(std::llround(std::tan(x->reposeDeg * 3.14159265358979323846 / 180.0) * 1e4)) / 1e4;
    }
}

double GroundField::cellM() const { return m_cfg.planetRadiusM * 1.5707963267948966 / double(1u << m_cfg.cellLevel); }
double GroundField::reposeSlope(MaterialId m) const { return m < m_slope.size() ? m_slope[m] : 1e9; }

uint64_t GroundField::cellOf(const glm::dvec3& dir) const {
    Tools::PlanetFace face; double lx, ly;
    Terrain::dirToCubeFaceClosed(glm::normalize(dir), face, lx, ly);
    const double n = double(1u << m_cfg.cellLevel);
    const auto idx = [n](double l) { return (uint32_t)std::clamp(std::floor((l * 0.5 + 0.5) * n), 0.0, n - 1.0); };
    return pack((int)face, idx(lx), idx(ly));
}

glm::dvec3 GroundField::centerOf(uint64_t cell) const {
    int face; uint32_t i, j; unpack(cell, face, i, j);
    const double n = double(1u << m_cfg.cellLevel);
    return Terrain::cubeFaceToDir((Tools::PlanetFace)face, (i + 0.5) / n * 2.0 - 1.0, (j + 0.5) / n * 2.0 - 1.0);
}

GroundField::ClimateSample GroundField::climateOf(const Cell& c) const {
    ClimateSample s; s.tempC = c.climateTempC100 / 100.0f; s.humidity = c.climateHumid / 65535.0f;
    return s;
}

void GroundField::start(uint64_t id, Cell& c, int64_t step) {
    // El clima fijo se guarda CUANTIZADO y todo lo demás sale de él: así quien reciba la celda por red (sin haber
    // llamado a `Climate`) sigue exactamente igual que quien la creó.
    const ClimateSample cl = m_climate ? m_climate(centerOf(id)) : ClimateSample{};
    c.climateTempC100 = toTemp(cl.tempC); c.climateHumid = toUnit(cl.humidity);
    c.groundCm = (int32_t)std::clamp<long long>(std::llround(double(cl.groundM) * 100.0), -2000000000LL, 2000000000LL);
    c.step = step; c.tempC100 = c.climateTempC100; c.wet = 0; c.heatC100 = 0; c.flameC100 = 0; c.layers.clear();
    const double t = c.climateTempC100 / 100.0, h = c.climateHumid / 65535.0;
    if (m_cfg.snowMaterial != kNone && t < m_cfg.startColdC)
        push(c.layers, m_cfg.snowMaterial, toThick(std::min(m_cfg.startMaxM, (m_cfg.startColdC - t) * m_cfg.startMPerDegC * (0.3 + 0.7 * h))));
}

GroundField::Cell& GroundField::touch(uint64_t cell, int64_t step) {
    auto it = m_cells.find(cell);
    if (it != m_cells.end()) return it->second;
    Cell& c = m_cells[cell];
    start(cell, c, step);
    c.changed = step;
    ++m_version;
    return c;
}

const GroundField::Cell* GroundField::find(uint64_t cell) const {
    auto it = m_cells.find(cell);
    return it == m_cells.end() ? nullptr : &it->second;
}

void GroundField::push(std::vector<Layer>& s, MaterialId m, int32_t thick) {
    if (m == kNone || thick <= 0) return;
    if (!s.empty() && s.back().material == m) s.back().thick += thick;
    else s.push_back({ m, thick });
    tidy(s);
}

void GroundField::tidy(std::vector<Layer>& s) {
    std::vector<Layer> o; o.reserve(s.size());
    for (const Layer& l : s) {
        if (l.thick <= 0 || l.material == kNone) continue;
        if (!o.empty() && o.back().material == l.material) o.back().thick += l.thick;
        else o.push_back(l);
    }
    // Más capas de las que caben: las dos de ABAJO se compactan en la de más abajo (lo enterrado se vuelve uno).
    while ((int)o.size() > kMaxLayers) { o[0].thick += o[1].thick; o.erase(o.begin() + 1); }
    s.swap(o);
}

GroundField::SkyQ GroundField::skyOf(uint64_t id, const Cell& c, int64_t n) const {
    // El cielo se cuantiza ANTES de usarlo: lo que entra en las reglas son enteros, iguales en cualquier máquina que
    // dé el mismo cielo (y casi siempre aunque difiera en el último bit).
    const SkySample sky = m_sky(centerOf(id), double(n) * m_cfg.stepS, climateOf(c));
    int face; uint32_t i, j; unpack(id, face, i, j);
    const glm::dvec3 w(sky.wind);
    SkyQ q;
    q.tempC100 = toTemp(sky.tempC);
    q.snow = toUnit(std::clamp(sky.snow, 0.0f, 1.0f));
    q.rain = toUnit(std::clamp(sky.rain, 0.0f, 1.0f));
    q.windI = (int16_t)std::clamp<long>(std::lround(glm::dot(w, kAxisI[face]) * 10.0), -32000, 32000);
    q.windJ = (int16_t)std::clamp<long>(std::lround(glm::dot(w, kAxisJ[face]) * 10.0), -32000, 32000);
    return q;
}

void GroundField::local(Cell& c, const SkyQ& q, int64_t n, int32_t heatInC100) {
    const double hours = m_cfg.stepS / 3600.0 * m_cfg.timeScale;
    const double tempAir = q.tempC100 / 100.0;
    const double snow = q.snow / 65535.0, rain = q.rain / 65535.0;
    double wet = c.wet / 65535.0;
    // El calor que traía se enfría (forma IMPLÍCITA: con cualquier paso queda algo, nunca se pasa de cero) y se suma
    // el que llega de las vecinas. Lo que arda en ESTE paso se suma después, sin enfriar: es la llama de ahora, la
    // que las vecinas recibirán en el siguiente.
    double heat = c.heatC100 / 100.0 / (1.0 + m_cfg.coolPerHour * hours) + heatInC100 / 100.0;
    // Para saber si cambió lo que se ve o se pisa (lo que hay que mandar a quien mira). La temperatura del aire no
    // cuenta: cambia en cada paso y nadie la dibuja.
    auto look = [](const Cell& x) { Fnv f; f.put(x.wet); f.put(x.heatC100); f.put(x.flameC100);
                                    for (const Layer& l : x.layers) { f.put(l.material); f.put(l.thick); } return f.h; };
    const uint64_t before = look(c);

    // 1) Lo que cae, y el agua del suelo. El calor también seca.
    if (snow > 0.0 && m_cfg.snowMaterial != kNone) push(c.layers, m_cfg.snowMaterial, toThick(snow * m_cfg.snowfallMPerHour * hours));
    wet = rain > 0.0 ? wet + rain * m_cfg.wetPerHour * hours : wet - m_cfg.dryPerHour * hours;
    wet -= heat * m_cfg.dryPerDegCHour * hours;
    wet = std::clamp(wet, 0.0, 1.0);

    // Lo que sale de una transformación: el líquido moja, el gas se va, lo demás se apila.
    auto produce = [&](MaterialId to, int32_t thick) {
        const Material* x = m_table ? m_table->get(to) : nullptr;
        if (!x || thick <= 0) return;
        if (x->phase == Phase::Liquid) wet = std::clamp(wet + thick * kThickUnitM * m_cfg.meltWetPerM, 0.0, 1.0);
        else if (x->phase != Phase::Gas) push(c.layers, to, thick);
    };

    // 2) ARDER: lo de arriba, si pasa su ignición y no está mojado. Suelta calor, y ESE calor —la llama— es lo que la
    //    fase de vecinas reparte el paso siguiente: así se propaga. Deja su producto con `yield` de la masa.
    double flame = 0.0;
    if (!c.layers.empty()) {
        const Layer top = c.layers.back();
        const Material* m = m_table ? m_table->get(top.material) : nullptr;
        if (m && m->burns && tempAir + heat >= m->burn.ignitionC && wet <= m_cfg.fireWetMax) {
            const int32_t burnt = std::min(top.thick, toThick(m->burn.rateMps * m_cfg.stepS * m_cfg.timeScale));
            if (burnt > 0) {
                c.layers.back().thick -= burnt;
                const double kgM2 = burnt * kThickUnitM * m->densityKgM3;
                flame = kgM2 * m->burn.energyJkg / m_cfg.heatCapJm2K;
                heat += flame;
                const Material* to = m_table->get(m->burn.becomes);
                if (to && to->densityKgM3 > 0.0) produce(m->burn.becomes, toThick(kgM2 * m->burn.yield / to->densityKgM3));
                tidy(c.layers);
            }
        }
    }

    // 3) Transiciones de la tabla: solo la capa de ARRIBA está al aire (lo enterrado espera a quedar arriba). Con la
    //    temperatura del SUELO: aire + calor, así que el fuego funde la nieve y la lava no se enfría al lado de uno.
    const double tempC = tempAir + heat;
    if (!c.layers.empty()) {
        Layer& top = c.layers.back();
        const Material* m = m_table ? m_table->get(top.material) : nullptr;
        if (m) for (const Transition& t : m->transitions) {
            const double v = envOf(t.var, tempC, wet);
            const double excess = t.above ? v - t.threshold : t.threshold - v;
            if (excess <= 0.0) continue;
            const int32_t moved = t.ratePerHour <= 0.0 ? top.thick
                                : std::min(top.thick, toThick(t.ratePerHour * excess * hours));
            if (moved <= 0) continue;
            top.thick -= moved;   // ⚠️ `top` deja de valer tras `produce`: no se usa más
            produce(t.becomes, moved);
            break;   // una transición por paso: la de arriba cambió
        }
        tidy(c.layers);
    }

    // 4) CONTACTO: la capa de arriba con la de debajo, si la tabla tiene su reacción (lava sobre nieve → basalto +
    //    vapor). Reacciona lo que se toca: el espesor de la menor; lo que sale se reparte a partes iguales.
    if (c.layers.size() >= 2 && m_table) {
        const size_t a = c.layers.size() - 1, b = a - 1;
        if (const Reaction* r = m_table->reaction(c.layers[a].material, c.layers[b].material); r && !r->becomes.empty()) {
            const int32_t amt = std::min(c.layers[a].thick, c.layers[b].thick);
            c.layers[a].thick -= amt; c.layers[b].thick -= amt;
            tidy(c.layers);
            const int32_t each = (int32_t)((2LL * amt) / (long long)r->becomes.size());
            for (MaterialId p : r->becomes) produce(p, each);
        }
    }

    c.heatC100 = (int32_t)std::clamp<long long>(std::llround(heat * 100.0), 0, 150000);
    c.flameC100 = (int32_t)std::clamp<long long>(std::llround(flame * 100.0), 0, 150000);
    c.tempC100 = q.tempC100;
    c.wet = toUnit(wet);
    c.step = n;
    if (look(c) != before || heatInC100 != 0) c.changed = n;
    ++m_version;
}

void GroundField::stepCell(uint64_t id, Cell& c) {
    // Un paso SOLO de la celda, sin vecinas: para ponerse al día una celda que se quedó atrás.
    const int64_t n = c.step + 1;
    local(c, skyOf(id, c, n), n, 0);
}

void GroundField::addHeat(uint64_t cell, double degC) {
    m_events.push_back({ cell, 0, kNone, (int32_t)std::clamp<long long>(std::llround(degC * 100.0), 0, 150000) });
}
void GroundField::deposit(uint64_t cell, MaterialId material, double thickM) {
    if (material == kNone || (m_table && !m_table->get(material))) return;
    m_events.push_back({ cell, 1, material, toThick(thickM) });
}

void GroundField::beginStep() {
    const int64_t n = m_step + 1;
    // Los eventos, en orden fijo (celda, tipo, material, cantidad): el orden de llegada no cuenta.
    std::sort(m_events.begin(), m_events.end(), [](const Event& a, const Event& b) {
        return std::tie(a.cell, a.kind, a.material, a.amount) < std::tie(b.cell, b.kind, b.material, b.amount); });
    for (const Event& e : m_events) {
        auto it = m_cells.find(e.cell);
        if (it == m_cells.end()) continue;   // nadie la tiene: el evento no aplica (en red, solo el dueño lo valida)
        if (e.kind == 0) it->second.heatC100 = std::min(150000, it->second.heatC100 + e.amount);
        else push(it->second.layers, e.material, e.amount);
        it->second.changed = n;
    }
    if (!m_events.empty()) ++m_version;
    m_events.clear();
    // Las del paso: las que están al día. Una que se quedó atrás se pone al día sola antes; una que va por delante
    // (creada con un paso futuro) espera.
    m_order.clear();
    for (auto& [id, c] : m_cells) {
        while (c.step < m_step) stepCell(id, c);
        if (c.step == m_step) m_order.push_back(id);
    }
    std::sort(m_order.begin(), m_order.end());
    m_skyq.resize(m_order.size());
    for (size_t k = 0; k < m_order.size(); ++k) m_skyq[k] = skyOf(m_order[k], m_cells[m_order[k]], n);
    m_out.assign(m_order.size(), 0);
    m_in.clear();
}

void GroundField::exchange(size_t k) {
    // ⚠️ SOLO LEE EL ESTADO DEL PRINCIPIO DEL PASO y escribe en `m_in` / `m_out`: así no importa en qué orden van las
    // celdas, ni dónde corte el presupuesto. Las sumas son ENTERAS (en coma flotante el orden cambiaría el bit).
    const uint64_t id = m_order[k];
    const Cell& c = m_cells.at(id);
    const SkyQ& q = m_skyq[k];
    const double hours = m_cfg.stepS / 3600.0 * m_cfg.timeScale;
    const double wind[4] = { q.windI / 10.0, -q.windI / 10.0, q.windJ / 10.0, -q.windJ / 10.0 };
    uint64_t nb[4]; bool has[4];
    for (int d = 0; d < 4; ++d) has[d] = neighbour(id, d, m_cfg.cellLevel, nb[d]) && inStep(nb[d]);

    // 1) LA LLAMA a las vecinas, inclinada hacia sotavento. Así se propaga el fuego: si a la vecina le llega más de su
    //    ignición, arde ella. ⚠️ SOLO LA LLAMA (lo que ardió el último paso), NO EL CALOR ACUMULADO: con el calor, dos
    //    celdas ya quemadas se lo pasaban la una a la otra sin perderlo y seguían a 700-1500 °C sin combustible,
    //    prendiendo hasta contra el viento (medido en `ground_reactions_fire`). Lo que ya no arde, solo se enfría.
    if (c.flameC100 > 0) for (int d = 0; d < 4; ++d) if (has[d]) {
        const double f = std::min(1.0, m_cfg.spreadPerHour * hours * std::clamp(1.0 + m_cfg.windSpreadPerMs * wind[d], 0.0, 3.0));
        const int32_t give = (int32_t)std::llround(c.flameC100 * f);
        if (give > 0) m_in[nb[d]].heatC100 += give;
    }
    if (c.layers.empty()) return;
    const Layer top = c.layers.back();
    const Material* m = m_table ? m_table->get(top.material) : nullptr;
    if (!m) return;
    int32_t out = 0;
    auto send = [&](int d, int32_t th) {
        if (th <= 0) return;
        auto& v = m_in[nb[d]].layers;
        if (!v.empty() && v.back().material == top.material) v.back().thick += th; else v.push_back({ top.material, th });
        out += th;
    };

    // 2) VIENTO: lo suelto sale hacia sotavento por encima de su umbral (que lo mojado sube). Solo a vecinas que
    //    existen: lo que iría a una que no está se queda. La masa se conserva.
    if (m->blows) {
        const double speed = std::sqrt(wind[0] * wind[0] + wind[2] * wind[2]);
        const double thr = m->blow.windMs * (1.0 + m_cfg.blowWetGain * (c.wet / 65535.0));
        if (speed > thr) {
            const double kgM2 = m_cfg.blowKgPerMPerSPerMs * (speed - thr) * hours * 3600.0 / cellM();
            const int32_t amount = std::min(top.thick, toThick(kgM2 / std::max(m->densityKgM3, 1.0)));
            double sum = 0.0;
            for (int d = 0; d < 4; ++d) if (has[d] && wind[d] > 0.0) sum += wind[d];
            if (sum > 0.0) for (int d = 0; d < 4; ++d) if (has[d] && wind[d] > 0.0)
                send(d, (int32_t)std::floor(double(amount) * (wind[d] / sum)));
        }
    }

    // 3) DESLIZAR: con más pendiente que su ángulo de reposo, la capa de arriba cede a las vecinas más bajas
    //    (avalancha, duna, escombro, lava que corre). La pendiente es la de la SUPERFICIE: terreno + pila.
    const double slope = reposeSlope(top.material);
    const int32_t left = top.thick - out;
    if (slope < 1e8 && left > 0) {
        const double cm = cellM();
        const double here = c.groundCm * 0.01 + total(c.layers) * kThickUnitM;
        int64_t want[4] = { 0, 0, 0, 0 }, sum = 0;
        for (int d = 0; d < 4; ++d) if (has[d]) {
            const Cell& v = m_cells.at(nb[d]);
            const double drop = here - (v.groundCm * 0.01 + total(v.layers) * kThickUnitM) - slope * cm;
            if (drop > 0.0) { want[d] = toThick(drop * 0.25); sum += want[d]; }   // 1/4: con 4 vecinas no se pasa
        }
        for (int d = 0; d < 4; ++d) if (want[d] > 0)
            send(d, (int32_t)(sum > left ? want[d] * left / sum : want[d]));
    }
    m_out[k] = out;
}

void GroundField::apply(size_t k) {
    const uint64_t id = m_order[k];
    auto it = m_cells.find(id);
    if (it == m_cells.end()) return;
    Cell& c = it->second;
    // Lo que se fue por arriba (sale de la capa de arriba, que sigue siendo la del principio del paso).
    if (m_out[k] > 0 && !c.layers.empty()) { c.layers.back().thick -= std::min(m_out[k], c.layers.back().thick); tidy(c.layers); }
    int32_t heatIn = 0;
    if (auto in = m_in.find(id); in != m_in.end()) {
        for (const Layer& l : in->second.layers) push(c.layers, l.material, l.thick);
        heatIn = in->second.heatC100;
    }
    local(c, m_skyq[k], m_step + 1, heatIn);
}

size_t GroundField::advance(double timeS, size_t maxCellSteps) {
    if (!configured()) return 0;
    const int64_t target = stepAt(timeS);
    if (m_step < 0) {   // el primer paso: desde la celda más atrasada (o desde ya, si no hay ninguna)
        m_step = target;
        for (const auto& [id, c] : m_cells) m_step = std::min(m_step, c.step);
    }
    // TODO el campo da cada paso a la vez, en dos fases. `maxCellSteps` cuenta celdas-fase (un paso = 2 por celda):
    // al acabarse, sigue la llamada siguiente desde `m_cursor`, con el mismo resultado.
    size_t done = 0;
    while (m_step < target && done < maxCellSteps) {
        if (m_phase == 0) { beginStep(); m_phase = 1; m_cursor = 0; }
        if (m_phase == 1) {
            while (m_cursor < m_order.size() && done < maxCellSteps) { exchange(m_cursor++); ++done; }
            if (m_cursor < m_order.size()) break;
            m_phase = 2; m_cursor = 0;
        }
        while (m_cursor < m_order.size() && done < maxCellSteps) { apply(m_cursor++); ++done; }
        if (m_cursor < m_order.size()) break;
        ++m_step; m_phase = 0; m_cursor = 0; m_in.clear();
    }
    return size_t(std::max<int64_t>(target - m_step, 0)) * m_cells.size() * 2 - std::min(m_cursor, m_cells.size() * 2);
}

GroundField::Cover GroundField::coverAt(const glm::dvec3& dirIn) const {
    Cover out;
    const glm::dvec3 dir = glm::normalize(dirIn);
    const uint64_t here = cellOf(dir);
    const Cell* c = find(here);
    if (!c) return estimateAt(dir);   // nadie la ha creado: lo mismo que pinta el shader
    out.wet = c->wet / 65535.0f; out.tempC = c->tempC100 / 100.0f;
    if (c->layers.empty()) return out;
    out.material = c->layers.back().material;
    // Espesor de ESE material arriba, interpolado con las vecinas (bilineal sobre la cara): sin escalones en el borde
    // de la celda. Una vecina con otro material arriba cuenta como 0 de este.
    Tools::PlanetFace face; double lx, ly;
    Terrain::dirToCubeFaceClosed(dir, face, lx, ly);
    const double n = double(1u << m_cfg.cellLevel);
    const double fx = (lx * 0.5 + 0.5) * n - 0.5, fy = (ly * 0.5 + 0.5) * n - 0.5;
    const double x0 = std::floor(fx), y0 = std::floor(fy), tx = fx - x0, ty = fy - y0;
    double acc = 0.0, wsum = 0.0;
    for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) {
        const double xi = x0 + dx, yi = y0 + dy;
        if (xi < 0 || yi < 0 || xi >= n || yi >= n) continue;   // borde de cara: solo las que existen
        const double w = (dx ? tx : 1 - tx) * (dy ? ty : 1 - ty);
        const Cell* v = find(pack((int)face, (uint32_t)xi, (uint32_t)yi));
        const double th = v && !v->layers.empty() && v->layers.back().material == out.material ? v->layers.back().thick * kThickUnitM : 0.0;
        acc += w * th; wsum += w;
    }
    out.thicknessM = (float)(wsum > 0 ? acc / wsum : c->layers.back().thick * kThickUnitM);
    out.amount = std::clamp(out.thicknessM / (float)m_cfg.fullCoverM, 0.0f, 1.0f);
    return out;
}

std::vector<uint64_t> GroundField::cellsAround(const glm::dvec3& dirIn, double radiusM) const {
    // Un cuadrado de puntos sobre el plano tangente, a medio tamaño de celda, y la celda de cada uno: cruza las caras
    // del cubo sin tratarlas aparte. De cerca a lejos, sin repetir.
    std::vector<uint64_t> out;
    if (radiusM <= 0.0) return out;
    const glm::dvec3 up = glm::normalize(dirIn);
    const glm::dvec3 e = glm::normalize(glm::cross(up, std::fabs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 nn = glm::cross(up, e);
    const double cm = cellM(), stepM = cm * 0.5;
    const int r = (int)std::min(2000.0, std::ceil(radiusM / stepM));
    std::vector<std::pair<double, uint64_t>> found;
    std::unordered_map<uint64_t, double> best;
    for (int y = -r; y <= r; ++y) for (int x = -r; x <= r; ++x) {
        const double dx = x * stepM, dy = y * stepM, d2 = dx * dx + dy * dy;
        if (d2 > radiusM * radiusM) continue;
        const uint64_t id = cellOf(up + (e * dx + nn * dy) / m_cfg.planetRadiusM);
        auto it = best.find(id);
        if (it == best.end() || d2 < it->second) best[id] = d2;
    }
    found.reserve(best.size());
    for (const auto& [id, d2] : best) found.emplace_back(d2, id);
    std::sort(found.begin(), found.end());
    out.reserve(found.size());
    for (const auto& [d2, id] : found) out.push_back(id);
    return out;
}

size_t GroundField::materializeAround(const glm::dvec3& dir, double radiusM, int64_t step, size_t maxNew) {
    size_t made = 0;
    const int64_t at = m_step >= 0 ? m_step : step;
    for (uint64_t id : cellsAround(dir, radiusM)) {
        if (made >= maxNew) break;
        if (find(id)) continue;
        touch(id, at); ++made;
    }
    return made;
}

GroundField::Cover GroundField::estimateAt(const glm::dvec3& dir) const {
    // ⚠️ La MISMA cuenta que `start` y que `harukaGroundCover` para una celda que no existe.
    Cover o;
    if (!m_climate || m_cfg.snowMaterial == kNone) return o;
    const ClimateSample cl = m_climate(glm::normalize(dir));
    const double t = toTemp(cl.tempC) / 100.0, h = toUnit(cl.humidity) / 65535.0;
    if (t >= m_cfg.startColdC) return o;
    const int32_t th = toThick(std::min(m_cfg.startMaxM, (m_cfg.startColdC - t) * m_cfg.startMPerDegC * (0.3 + 0.7 * h)));
    if (th <= 0) return o;
    o.material = m_cfg.snowMaterial; o.tempC = (float)t;
    o.thicknessM = (float)(th * kThickUnitM);
    o.amount = std::clamp(o.thicknessM / (float)m_cfg.fullCoverM, 0.0f, 1.0f);
    return o;
}

namespace {
uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
float    bitsf(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
}

void GroundField::packGpu(std::vector<uint32_t>& out) const {
    uint32_t cap = 0;
    if (!m_cells.empty()) { cap = 256; while (cap < m_cells.size() * 2) cap <<= 1; }
    const uint32_t nMat = m_table ? (uint32_t)m_table->size() + 1 : 1;
    // Una tabla hash con sondeo lineal; si algún hueco necesitara más de kGpuMaxProbe sondeos (el shader no mira más),
    // se dobla la capacidad. Con carga ≤ 1/2 no pasa en la práctica.
    for (;;) {
        out.assign(kGpuHeader + size_t(cap) * 4 + size_t(nMat) * 5, 0u);
        out[0] = cap; out[1] = (uint32_t)m_cfg.cellLevel; out[2] = nMat; out[3] = kGpuHeader + cap * 4;
        out[4] = fbits((float)m_cfg.startColdC); out[5] = fbits((float)m_cfg.startMPerDegC);
        out[6] = fbits((float)m_cfg.startMaxM);  out[7] = fbits((float)m_cfg.fullCoverM);
        out[8] = m_cfg.snowMaterial;
        out[9] = out[3] + nMat * 4;   // la FERTILIDAD de cada material (1 palabra): cuánto deja crecer encima
        for (uint32_t k = 0; k < cap; ++k) out[kGpuHeader + k * 4] = 0xFFFFFFFFu;
        bool ok = true;
        for (const auto& [id, c] : m_cells) {
            const uint32_t hi = uint32_t(id >> 32), lo = uint32_t(id);
            uint32_t slot = gpuHash(hi, lo, cap); int probe = 0;
            while (out[kGpuHeader + slot * 4] != 0xFFFFFFFFu && probe < kGpuMaxProbe) { slot = (slot + 1) & (cap - 1); ++probe; }
            if (probe >= kGpuMaxProbe) { ok = false; break; }
            uint32_t* e = &out[kGpuHeader + slot * 4];
            e[0] = hi; e[1] = lo;
            const Layer top = c.layers.empty() ? Layer{} : c.layers.back();
            e[2] = uint32_t(top.material) | (uint32_t(c.wet) << 16);
            e[3] = (uint32_t)std::max(top.thick, 0);
        }
        if (ok) break;
        cap <<= 1;
    }
    for (uint32_t m = 1; m < nMat; ++m) {
        const Material* x = m_table->get((MaterialId)m);
        uint32_t* e = &out[out[3] + m * 4];
        e[0] = fbits(x->look.tint[0]); e[1] = fbits(x->look.tint[1]); e[2] = fbits(x->look.tint[2]); e[3] = fbits((float)x->reposeDeg);
        out[out[9] + m] = fbits((float)x->fertility);
    }
    out[out[9]] = fbits(1.0f);   // el material 0 = el propio terreno: no quita nada
}

GroundField::Cover GroundField::coverFromPacked(const std::vector<uint32_t>& d, const glm::dvec3& dirIn, float climTempC, float climHumid) {
    // ⚠️ GEMELO de `harukaGroundCover` (lib/ground_cover.glsl): misma aritmética, mismo orden.
    Cover out;
    if (d.size() < (size_t)kGpuHeader) return out;
    const uint32_t cap = d[0];
    const float coldC = bitsf(d[4]), perDeg = bitsf(d[5]), maxM = bitsf(d[6]), fullM = bitsf(d[7]);
    const MaterialId startMat = (MaterialId)d[8];
    // La estimación de partida con el clima del punto: la de una celda que aún no existe.
    const float startM = (startMat != kNone && climTempC < coldC) ? std::min(maxM, (coldC - climTempC) * perDeg * (0.3f + 0.7f * climHumid)) : 0.0f;
    auto look = [&](uint32_t hi, uint32_t lo, MaterialId& mat, float& th, float& wet) -> bool {
        if (!cap) return false;
        uint32_t slot = gpuHash(hi, lo, cap);
        for (int p = 0; p < kGpuMaxProbe; ++p) {
            const uint32_t* e = &d[kGpuHeader + slot * 4];
            if (e[0] == 0xFFFFFFFFu) return false;
            if (e[0] == hi && e[1] == lo) { mat = MaterialId(e[2] & 0xFFFFu); wet = float(e[2] >> 16) / 65535.0f; th = float(e[3]) * 1e-6f; return true; }
            slot = (slot + 1) & (cap - 1);
        }
        return false;
    };
    Tools::PlanetFace face; double lx, ly;
    Terrain::dirToCubeFaceClosed(glm::normalize(dirIn), face, lx, ly);
    const float n = float(1u << d[1]);
    const float fx = (float(lx) * 0.5f + 0.5f) * n, fy = (float(ly) * 0.5f + 0.5f) * n;
    const uint32_t ci = (uint32_t)std::clamp(std::floor(fx), 0.0f, n - 1.0f), cj = (uint32_t)std::clamp(std::floor(fy), 0.0f, n - 1.0f);
    MaterialId mat = kNone; float th = 0.0f, wet = 0.0f;
    const uint64_t here = pack((int)face, ci, cj);
    if (!look(uint32_t(here >> 32), uint32_t(here), mat, th, wet)) { mat = startM > 0.0f ? startMat : kNone; th = startM; }
    out.material = mat; out.wet = wet;
    if (mat == kNone) return out;
    const float gx = fx - 0.5f, gy = fy - 0.5f, x0 = std::floor(gx), y0 = std::floor(gy), tx = gx - x0, ty = gy - y0;
    float acc = 0.0f, ws = 0.0f;
    for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) {
        const float xi = x0 + float(dx), yi = y0 + float(dy);
        if (xi < 0.0f || yi < 0.0f || xi >= n || yi >= n) continue;
        const float w = (dx ? tx : 1.0f - tx) * (dy ? ty : 1.0f - ty);
        const uint64_t id = pack((int)face, (uint32_t)xi, (uint32_t)yi);
        MaterialId vm = kNone; float vt = 0.0f, vw = 0.0f;
        if (!look(uint32_t(id >> 32), uint32_t(id), vm, vt, vw)) { vm = startM > 0.0f ? startMat : kNone; vt = startM; }
        acc += w * (vm == mat ? vt : 0.0f); ws += w;
    }
    out.thicknessM = ws > 0.0f ? acc / ws : th;
    out.amount = std::clamp(out.thicknessM / fullM, 0.0f, 1.0f);
    return out;
}

uint64_t GroundField::hash(const std::vector<uint64_t>& cells) const {
    std::vector<uint64_t> ids = cells;
    if (ids.empty()) for (const auto& [id, _] : m_cells) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    Fnv f; f.put(m_table ? m_table->fingerprint() : 0ull);
    for (uint64_t id : ids) {
        const Cell* c = find(id);
        f.put(id); f.put<uint8_t>(c != nullptr);
        if (!c) continue;
        f.put(c->step); f.put(c->tempC100); f.put(c->wet); f.put(c->climateTempC100); f.put(c->climateHumid);
        f.put(c->heatC100); f.put(c->groundCm); f.put(c->flameC100);
        f.put<uint32_t>((uint32_t)c->layers.size());
        for (const Layer& l : c->layers) { f.put(l.material); f.put(l.thick); }
    }
    return f.h;
}

std::vector<uint8_t> GroundField::serialize(const std::vector<uint64_t>& cells) const {
    std::vector<uint8_t> o;
    put(o, kFormat); put(o, m_table ? m_table->fingerprint() : 0ull);
    std::vector<uint64_t> ids;
    for (uint64_t id : cells) if (find(id)) ids.push_back(id);
    std::sort(ids.begin(), ids.end()); ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    put(o, (uint32_t)ids.size());
    for (uint64_t id : ids) {
        const Cell& c = *find(id);
        put(o, id); put(o, c.step); put(o, c.tempC100); put(o, c.wet); put(o, c.climateTempC100); put(o, c.climateHumid);
        put(o, c.heatC100); put(o, c.groundCm); put(o, c.flameC100);
        put(o, (uint8_t)c.layers.size());
        for (const Layer& l : c.layers) { put(o, l.material); put(o, l.thick); }
    }
    return o;
}

std::vector<std::vector<uint8_t>> GroundField::serializeChunks(const std::vector<uint64_t>& cells, size_t maxBytes) const {
    std::vector<std::vector<uint8_t>> out;
    std::vector<uint64_t> ids;
    for (uint64_t id : cells) if (find(id)) ids.push_back(id);
    std::sort(ids.begin(), ids.end()); ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    const size_t head = sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint32_t);
    std::vector<uint64_t> part; size_t bytes = head;
    auto flush = [&] { if (!part.empty()) out.push_back(serialize(part)); part.clear(); bytes = head; };
    for (uint64_t id : ids) {
        // Lo que escribe `serialize` por celda: 37 bytes fijos + 6 por capa (material u16 + espesor i32).
        const size_t one = 37 + find(id)->layers.size() * (sizeof(MaterialId) + sizeof(int32_t));
        if (!part.empty() && bytes + one > maxBytes) flush();
        part.push_back(id); bytes += one;
    }
    flush();
    return out;
}

bool GroundField::merge(const uint8_t* p, size_t n) {
    const uint8_t* end = p + n;
    uint32_t fmt = 0, count = 0; uint64_t fp = 0;
    if (!get(p, end, fmt) || fmt != kFormat || !get(p, end, fp) || !get(p, end, count)) return false;
    if (fp != (m_table ? m_table->fingerprint() : 0ull)) return false;   // otra tabla: simularía otra cosa
    std::vector<std::pair<uint64_t, Cell>> in; in.reserve(count);
    for (uint32_t k = 0; k < count; ++k) {
        uint64_t id; Cell c; uint8_t nl;
        if (!get(p, end, id) || !get(p, end, c.step) || !get(p, end, c.tempC100) || !get(p, end, c.wet) ||
            !get(p, end, c.climateTempC100) || !get(p, end, c.climateHumid) || !get(p, end, c.heatC100) ||
            !get(p, end, c.groundCm) || !get(p, end, c.flameC100) || !get(p, end, nl) || nl > kMaxLayers) return false;
        for (int i = 0; i < nl; ++i) {
            Layer l;
            if (!get(p, end, l.material) || !get(p, end, l.thick)) return false;
            if (l.thick < 0 || (m_table && !m_table->get(l.material))) return false;
            c.layers.push_back(l);
        }
        in.emplace_back(id, std::move(c));
    }
    if (p != end) return false;
    // Todo o nada: solo si TODO se leyó bien. ⚠️ Y NUNCA HACIA ATRÁS: por UDP un trozo viejo puede llegar después de uno
    // nuevo; la celda que ya va por un paso posterior se queda como está.
    for (auto& [id, c] : in) {
        auto it = m_cells.find(id);
        if (it != m_cells.end() && it->second.step > c.step) continue;
        c.changed = c.step; m_cells[id] = std::move(c);
    }
    ++m_version;
    restartStep();   // un paso a medias se rehace desde el estado nuevo
    return true;
}

} // namespace Haruka::World::Materials
