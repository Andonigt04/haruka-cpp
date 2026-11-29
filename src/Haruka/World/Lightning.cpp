#include "Haruka/Core/Modules.h"
#include "Haruka/World/Lightning.h"
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/Renderer/ParticleSystem.h"
#ifdef HARUKA_MOD_AUDIO
#include "Haruka/Audio/AudioManager.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace Haruka::World {

namespace {
// Números del rayo, deterministas desde su id (ningún `rand()`: el canal es el mismo para todos).
struct Rng {
    uint32_t s;
    float next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float)(s & 0xFFFFFF) / 16777216.0f; }
    float sym() { return 2.0f * next() - 1.0f; }
    glm::dvec3 vec() { return glm::dvec3(sym(), sym(), sym()); }
};
constexpr int kRate = 22050;
}

std::vector<Lightning::Segment> Lightning::channel(const WeatherSystem::Strike& s, const glm::dvec3& top, const glm::dvec3& ground,
                                                   const glm::dvec3& up) {
    std::vector<Segment> out;
    Rng r{ s.id * 2654435761u + 1u };
    if (r.s == 0) r.s = 1;
    constexpr double kStep = 40.0, kTort = 0.35;   // tan(~16°) de desviación media por tramo, la del rayo medido
    glm::dvec3 east = glm::cross(up, glm::dvec3(0, 1, 0));
    if (glm::length(east) < 1e-6) east = glm::cross(up, glm::dvec3(1, 0, 0));
    east = glm::normalize(east);
    const glm::dvec3 north = glm::cross(east, up);
    auto branch = [&](glm::dvec3 p, glm::dvec3 dir, int steps, float w) {
        for (int k = 0; k < steps; ++k) {
            dir = glm::normalize(dir + r.vec() * 0.45 - up * 0.15);
            const glm::dvec3 q = p + dir * (kStep * 0.6);
            out.push_back({ p, q, w });
            p = q;
        }
    };
    if (s.ground) {
        // Con MEMORIA: cada tramo se desvía del anterior (el líder escalonado zigzaguea) y un tirón suave hacia el suelo lo lleva hasta
        // él. (Sin memoria — corregir hacia el suelo en cada tramo — las desviaciones se anulaban: un canal casi recto, 1,05× la recta.)
        glm::dvec3 p = top, dir = glm::normalize(ground - top);
        for (int guard = 0; guard < 400; ++guard) {
            const glm::dvec3 to = ground - p;
            const double d = glm::length(to);
            if (d <= kStep) { out.push_back({ p, ground, 1.0f }); break; }
            const double pull = d < 6.0 * kStep ? 1.5 : 0.25;   // cerca del suelo, a por él
            dir = glm::normalize(dir + (to / d) * pull + r.vec() * (kTort * 1.6));
            const glm::dvec3 q = p + dir * kStep;
            out.push_back({ p, q, 1.0f });
            if (r.next() < 0.12f) branch(q, glm::normalize(dir + r.vec() * 0.8), 4 + (int)(r.next() * 9.0f), 0.35f);
            p = q;
        }
    } else {
        // Dentro de la nube: horizontal, 2-5 km, ondulando.
        const double len = 2000.0 + 3000.0 * r.next();
        glm::dvec3 dir = glm::normalize(east * (double)r.sym() + north * (double)r.sym() + glm::dvec3(1e-6));
        glm::dvec3 p = top;
        for (double run = 0.0; run < len; run += kStep) {
            dir = glm::normalize(dir + r.vec() * kTort);
            dir -= up * glm::dot(dir, up) * 0.8;   // casi horizontal
            dir = glm::normalize(dir);
            const glm::dvec3 q = p + dir * kStep;
            out.push_back({ p, q, 0.6f });
            if (r.next() < 0.08f) branch(q, glm::normalize(dir + r.vec()), 3 + (int)(r.next() * 6.0f), 0.25f);
            p = q;
        }
    }
    return out;
}

std::vector<int16_t> Lightning::thunder(const std::vector<Segment>& ch, const glm::dvec3& ear, float peakKA, int rate, double& firstArrivalS) {
    firstArrivalS = 0.0;
    if (ch.empty()) return {};
    // Los trozos del canal (~20 m): distancia y peso de cada uno.
    struct Piece { double d; double a; };
    std::vector<Piece> ps;
    double dMin = 1e30, dMax = 0.0;
    for (const auto& s : ch) {
        const double L = glm::length(s.b - s.a);
        const int n = std::max(1, (int)std::ceil(L / 20.0));
        for (int i = 0; i < n; ++i) {
            const glm::dvec3 m = s.a + (s.b - s.a) * ((i + 0.5) / n);
            const double d = std::max(glm::length(m - ear), 30.0);
            ps.push_back({ d, (double)s.weight * (L / n) / d });   // 1/d (esférica)
            dMin = std::min(dMin, d); dMax = std::max(dMax, d);
        }
    }
    if (dMin > kHearM) return {};
    firstArrivalS = dMin / kSoundSpeed;
    const double span = std::min((dMax - dMin) / kSoundSpeed, 14.0) + 1.5;
    std::vector<float> buf((size_t)(span * rate), 0.0f);
    for (const auto& p : ps) {
        const double t = (p.d - dMin) / kSoundSpeed;
        if (t >= span - 1.0) continue;
        // LA ONDA N de un trozo: +a → −a en τ, más ancha lejos (la absorción del aire se come los agudos: ~200 Hz cerca, ~40 Hz a 10 km).
        const double tau = std::clamp(0.005 + p.d * 2.0e-6, 0.005, 0.04);
        const int i0 = (int)(t * rate), nT = std::max(2, (int)(tau * rate));
        for (int k = 0; k < nT && i0 + k < (int)buf.size(); ++k) {
            const double x = (double)k / nT;                                  // 0 → 1
            const double edge = std::sin(3.141592653589793 * x);             // bordes suaves (sin clics)
            buf[(size_t)(i0 + k)] += (float)(p.a * (1.0 - 2.0 * x) * edge);
        }
    }
    // Y LA ABSORCIÓN de todo el camino: un paso bajo de un polo con el corte del tramo más cercano, dos veces (más pendiente).
    const double fc = std::clamp(6000.0 / (1.0 + dMin / 400.0), 60.0, 3000.0);
    const float al = (float)(1.0 - std::exp(-2.0 * 3.141592653589793 * fc / rate));
    for (int pass = 0; pass < 2; ++pass) { float y = 0.0f; for (float& v : buf) { y += al * (v - y); v = y; } }
    // A 16 bits, con la sonoridad de la distancia (cerca, el máximo; ~1/d lejos) y la corriente.
    float peak = 1e-9f;
    for (float v : buf) peak = std::max(peak, std::abs(v));
    const float loud = (float)std::clamp(400.0 / dMin, 0.03, 1.0) * std::sqrt(std::max(peakKA, 1.0f) / 30.0f);
    std::vector<int16_t> pcm(buf.size());
    for (size_t i = 0; i < buf.size(); ++i) {
        const float tail = std::min(1.0f, (float)(buf.size() - i) / (0.3f * rate));   // sin corte al final
        pcm[i] = (int16_t)std::clamp(buf[i] / peak * loud * tail * 30000.0f, -32767.0f, 32767.0f);
    }
    return pcm;
}

void Lightning::update(const Planet::PlanetarySystem& planets, const glm::dvec3& eye) {
    m_recent.clear();
    glm::dvec3 pc; double pr;
    if (!planets.getActivePlanet(pc, pr)) return;
    const double now = planets.weather().time();
    if (m_last < 0.0 || now < m_last || now - m_last > 10.0) m_last = now;   // arranque, salto de reloj
    const glm::dvec3 up = glm::normalize(eye - pc);
    // LOS NUEVOS: su canal, su trueno a la espera.
    if (now > m_last && planets.lightningStrikes(m_last, now, kSeeM, m_tmp) > 0) {
        for (const auto& s : m_tmp) {
            m_recent.push_back(s);
            const glm::dvec3 gDir = s.dir;
            const double gH = planets.sampleTerrainHeight(pc + gDir * pr);
            const glm::dvec3 ground = pc + gDir * (pr + gH);
            const double base = std::max((double)planets.weatherAt(ground).cloudBaseM, 300.0);
            Rng r{ s.id * 747796405u + 7u };
            if (r.s == 0) r.s = 1;
            const glm::dvec3 lu = glm::normalize(gDir);
            glm::dvec3 side = glm::normalize(glm::cross(lu, glm::dvec3(0.3, 0.9, 0.1)));
            const glm::dvec3 top = ground + lu * base + side * (base * 0.25 * (double)r.sym());
            Bolt b;
            b.ch = channel(s, top, ground, lu);
            b.t0 = s.timeS; b.peakKA = s.peakKA; b.ground = s.ground;
            b.strokes = s.ground ? 1 + (int)(r.next() * 4.0f) : 1;
            b.strokeGapS = 0.04f + 0.06f * r.next();
#ifdef HARUKA_MOD_AUDIO
            double first = 0.0;
            std::vector<int16_t> pcm = thunder(b.ch, eye, s.peakKA, kRate, first);
            if (!pcm.empty()) {
                // De dónde suena: el tramo más cercano.
                glm::dvec3 near = ground; double dn = 1e30;
                for (const auto& sg : b.ch) { const double d = glm::length(sg.a - eye); if (d < dn) { dn = d; near = sg.a; } }
                m_thunder.push_back({ s.timeS + first, near, std::move(pcm) });
            }
#endif
            m_bolts.push_back(std::move(b));
        }
    }
    m_last = now;
    static const bool s_trace = std::getenv("HARUKA_LIGHTNING_TRACE") != nullptr;
    if (s_trace && !m_recent.empty())
        for (const auto& s : m_recent) {
            const glm::dvec3 g = pc + s.dir * pr;
            const glm::dvec3 rel = g - eye;
            std::printf("[Lightning] rayo %08x a %.0f m (este %+.0f, norte %+.0f) · %.0f kA · %s · %zu tramos · %zu particulas vivas · %zu truenos en camino\n",
                        s.id, glm::length(rel - up * glm::dot(rel, up)), glm::dot(rel, glm::normalize(glm::cross(glm::dvec3(0, 1, 0), up))),
                        glm::dot(rel, glm::normalize(glm::cross(up, glm::normalize(glm::cross(glm::dvec3(0, 1, 0), up))))), (double)s.peakKA,
                        s.ground ? "nube-tierra" : "en la nube", m_bolts.empty() ? (size_t)0 : m_bolts.back().ch.size(),
                        Renderer::ParticleSystem::get().count(), m_thunder.size());
        }
    // LAS DESCARGAS que tocan: cada una pinta el canal entero (las ramas más tenues), y vive ~0,2 s en pantalla.
    auto& parts = Renderer::ParticleSystem::get();
    for (auto& b : m_bolts) {
        while (b.drawn < b.strokes && now >= b.t0 + b.drawn * (double)b.strokeGapS) {
            const float k = std::sqrt(b.peakKA / 30.0f) * (b.drawn == 0 ? 1.0f : 0.7f);
            for (const auto& sg : b.ch) {
                const double L = glm::length(sg.b - sg.a);
                const int n = std::max(1, (int)(L / (sg.weight > 0.9f ? 3.0 : 5.0)));
                const glm::vec3 col = glm::vec3(7.0f, 7.5f, 9.0f) * (k * sg.weight);
                const float size = sg.weight > 0.9f ? 5.0f : 2.5f;
                for (int i = 0; i < n; ++i) parts.spawn(sg.a + (sg.b - sg.a) * ((i + 0.5) / n), glm::dvec3(0.0), col, 0.18f, size);
            }
            ++b.drawn;
        }
    }
    m_bolts.erase(std::remove_if(m_bolts.begin(), m_bolts.end(), [&](const Bolt& b) { return b.drawn >= b.strokes; }), m_bolts.end());
    // LOS TRUENOS que ya llegan.
#ifdef HARUKA_MOD_AUDIO
    for (size_t i = 0; i < m_thunder.size(); ) {
        if (now >= m_thunder[i].at) {
            Audio::AudioManager::get().playPcm(m_thunder[i].pos, m_thunder[i].pcm, kRate, 1.0f);
            m_thunder[i] = std::move(m_thunder.back()); m_thunder.pop_back();
        } else ++i;
    }
#endif
}

} // namespace Haruka::World
