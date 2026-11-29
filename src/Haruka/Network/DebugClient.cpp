// El cliente de depuración del clúster (ver DebugClient.h). Solo existe con HARUKA_NETWORK.
#include "Haruka/Network/DebugClient.h"

#ifdef HARUKA_NETWORK

#include "Haruka/Core/Camera.h"
#include "Haruka/Renderer/DebugLines.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace Haruka::Network {

namespace {
    glm::vec4 hue(int i, int n) {
        // Un color por zona, repartidos de cian a magenta. ⚠️ NUNCA ROJO: el rojo es "entidad en un
        // chunk sin zona", y con una sola zona el reparto por el círculo entero la pintaba roja (visto
        // en la primera captura en vivo: la caja y la alarma del mismo color).
        const float t = n > 1 ? (float)i / (float)(n - 1) : 0.0f;   // 0..1 entre zonas
        const float h = 3.0f + 2.0f * t;                              // sextante 3 (cian) .. 5 (magenta)
        const float x = 1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f);
        glm::vec3 c = h < 1 ? glm::vec3(1, x, 0) : h < 2 ? glm::vec3(x, 1, 0) : h < 3 ? glm::vec3(0, 1, x)
                    : h < 4 ? glm::vec3(0, x, 1) : h < 5 ? glm::vec3(x, 0, 1) : glm::vec3(1, 0, x);
        return glm::vec4(0.25f + 0.75f * c, 1.0f);
    }
    const glm::vec4 kGhost(0.55f, 0.55f, 0.60f, 1.0f);
    const glm::vec4 kUncovered(1.0f, 0.1f, 0.1f, 1.0f);
}

bool debugClientFromArgs(int argc, char** argv, DebugClientConfig& out) {
    bool want = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--debug-client") != 0) continue;
        want = true;
        if (i + 1 < argc && argv[i + 1][0] != '-') {   // host[:port]
            std::string hp = argv[i + 1];
            const size_t c = hp.rfind(':');
            if (c != std::string::npos) { out.headPort = std::atoi(hp.c_str() + c + 1); hp.resize(c); }
            if (!hp.empty()) out.headHost = hp;
        }
    }
    if (!want) return false;
    if (const char* t = std::getenv("DGS_OBSERVE_TOKEN")) out.token = t;
    if (const char* c = std::getenv("DGS_CHUNK_SIZE")) { const float v = (float)std::atof(c); if (v > 0) out.chunkSize = v; }
    return true;
}

DebugClient::DebugClient(DebugClientConfig cfg) : m_cfg(std::move(cfg)), m_obs(m_cfg.chunkSize) {
    m_obs.start(m_cfg.headHost, m_cfg.headPort, m_cfg.token);
}

DebugClient::~DebugClient() { m_obs.stop(); }

void DebugClient::onScroll(float dy) {
    m_speed = std::clamp(m_speed * std::pow(1.25, (double)dy), 1.0, 1e7);
}

void DebugClient::frameAll(Core::Camera& cam, bool zones) {
    // Encuadra las ENTIDADES (donde pasa algo) o las ZONAS. El mundo puede estar a miles de km del
    // origen y una cámara en (0,0,0) no vería nada. ⚠️ Por defecto entidades: encuadrando una zona de
    // 100 km, ocho jugadores andando en un corro eran UN punto en el centro (primera captura en vivo).
    glm::dvec3 mn(std::numeric_limits<double>::max()), mx(-std::numeric_limits<double>::max());
    bool any = false;
    const double cs = m_snap.chunkSize;
    if (!zones) for (const auto& e : m_snap.entities) {
        mn = glm::min(mn, glm::dvec3(e.gx, e.gy, e.gz)); mx = glm::max(mx, glm::dvec3(e.gx, e.gy, e.gz)); any = true;
    }
    if (!any) for (const auto& z : m_snap.zones) {
        mn = glm::min(mn, glm::dvec3(z.info.chunkXMin, z.info.chunkYMin, z.info.chunkZMin) * cs);
        mx = glm::max(mx, glm::dvec3(z.info.chunkXMax + 1, z.info.chunkYMax + 1, z.info.chunkZMax + 1) * cs);
        any = true;
    }
    if (!any) return;
    const glm::dvec3 c = 0.5 * (mn + mx);
    const double r = std::max(glm::length(mx - mn) * 0.5, 50.0);
    const glm::dvec3 fwd(std::cos(m_pitch) * -std::sin(m_yaw), std::sin(m_pitch), std::cos(m_pitch) * -std::cos(m_yaw));
    cam.position = c - fwd * (r * 1.8);
    m_speed = std::clamp(r * 0.25, 10.0, 1e7);
    m_framed = true;
}

void DebugClient::update(double dt, SDL_Window* window, Core::Camera& cam, bool imguiWantsMouse, bool imguiWantsKeys) {
    m_snap = m_obs.snapshot();
    if (!m_framed && !m_snap.entities.empty()) frameAll(cam, false);
    else if (!m_framed && !m_snap.zones.empty() && ++m_waitFrames > 120) frameAll(cam, true);   // zona vacía

    const bool* k = SDL_GetKeyboardState(nullptr);
    float mdx = 0, mdy = 0;
    const SDL_MouseButtonFlags mb = SDL_GetRelativeMouseState(&mdx, &mdy);
    if (!imguiWantsMouse && (mb & SDL_BUTTON_RMASK)) {
        m_yaw   -= mdx * 0.0035;
        m_pitch  = std::clamp(m_pitch - mdy * 0.0035, -1.55, 1.55);
    }
    (void)window;
    cam.orientation = glm::angleAxis(m_yaw, glm::dvec3(0, 1, 0)) * glm::angleAxis(m_pitch, glm::dvec3(1, 0, 0));
    if (!imguiWantsKeys && k) {
        const glm::dvec3 fwd = glm::dvec3(cam.getFront());
        const glm::dvec3 right = glm::normalize(glm::cross(fwd, glm::dvec3(0, 1, 0)));
        glm::dvec3 v(0.0);
        if (k[SDL_SCANCODE_W]) v += fwd;
        if (k[SDL_SCANCODE_S]) v -= fwd;
        if (k[SDL_SCANCODE_D]) v += right;
        if (k[SDL_SCANCODE_A]) v -= right;
        if (k[SDL_SCANCODE_E]) v += glm::dvec3(0, 1, 0);
        if (k[SDL_SCANCODE_Q]) v -= glm::dvec3(0, 1, 0);
        const double boost = (k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_RSHIFT]) ? 10.0 : 1.0;
        if (glm::dot(v, v) > 0.0) cam.position += glm::normalize(v) * (m_speed * boost * dt);
        if (k[SDL_SCANCODE_F] && !m_prevF) frameAll(cam, false);
        if (k[SDL_SCANCODE_Z] && !m_prevZ) frameAll(cam, true);
        if (k[SDL_SCANCODE_G] && !m_prevG) m_showGhosts = !m_showGhosts;
        m_prevF = k[SDL_SCANCODE_F]; m_prevZ = k[SDL_SCANCODE_Z]; m_prevG = k[SDL_SCANCODE_G];
    }
}

void DebugClient::build(Renderer::DebugLines& lines, const Core::Camera& cam) {
    const glm::dvec3 eye(cam.position);
    lines.clear(eye);
    const double cs = m_snap.chunkSize;
    const int nz = (int)m_snap.zones.size();
    for (int i = 0; i < nz; ++i) {
        const auto& z = m_snap.zones[(size_t)i].info;
        // +1: los límites son INCLUSIVOS ([min,max] en chunks); max-min dejaba un hueco entre vecinas.
        lines.box(glm::dvec3(z.chunkXMin, z.chunkYMin, z.chunkZMin) * cs,
                  glm::dvec3(z.chunkXMax + 1, z.chunkYMax + 1, z.chunkZMax + 1) * cs, hue(i, nz));
    }
    for (size_t i = 0; i < m_snap.entities.size(); ++i) {
        const auto& e = m_snap.entities[i];
        if (e.ghost && !m_showGhosts) continue;
        const glm::dvec3 p(e.gx, e.gy, e.gz);
        // Tamaño constante EN PANTALLA (~1 % de la distancia): un punto a 50 km se sigue viendo.
        const double size = std::max(glm::length(p - eye) * 0.012, 0.5);
        const int zi = m_snap.zoneOf[i];
        const glm::vec4 col = e.ghost ? kGhost : (zi < 0 ? kUncovered : hue(zi, nz));
        if (e.ghost) {
            // Un fantasma es una PROYECCIÓN, no una entidad: caja hueca, no cruz.
            lines.box(p - glm::dvec3(size * 0.4), p + glm::dvec3(size * 0.4), col);
        } else {
            lines.cross(p, size, col);
        }
    }
}

void DebugClient::drawUi() {
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("DGS debug client")) { ImGui::End(); return; }
    ImGui::Text("head %s:%d  %s", m_cfg.headHost.c_str(), m_cfg.headPort, m_snap.headUp ? "UP" : "DOWN");
    if (!m_snap.tokenSet)
        ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "DGS_OBSERVE_TOKEN sin fijar: las zonas rechazan");
    int acked = 0, rejected = 0, real = 0, ghosts = 0, uncovered = 0;
    for (const auto& z : m_snap.zones) { acked += z.acked; rejected += z.rejected; }
    for (size_t i = 0; i < m_snap.entities.size(); ++i) {
        if (m_snap.entities[i].ghost) ++ghosts; else ++real;
        if (!m_snap.entities[i].ghost && m_snap.zoneOf[i] < 0) ++uncovered;
    }
    ImGui::Text("zonas %zu (observando %d, rechazan %d)", m_snap.zones.size(), acked, rejected);
    ImGui::Text("entidades %d  fantasmas %d", real, ghosts);
    if (uncovered) ImGui::TextColored(ImVec4(1, 0.2f, 0.2f, 1), "%d entidades en chunks SIN zona", uncovered);
    ImGui::Text("RTT %d ms (min %d)  feed %lld dat/s  %.1f kB/s", m_snap.rttLastMs, m_snap.rttMinMs,
                m_snap.feedDatagramsPerS, m_snap.feedBytesPerS / 1024.0);
    ImGui::Text("velocidad %.0f m/s (rueda)  chunk %.0f m", m_speed, m_snap.chunkSize);
    ImGui::Checkbox("fantasmas (G)", &m_showGhosts);
    if (ImGui::CollapsingHeader("zonas", ImGuiTreeNodeFlags_DefaultOpen)) {
        const int nz = (int)m_snap.zones.size();
        for (int i = 0; i < nz; ++i) {
            const auto& z = m_snap.zones[(size_t)i];
            const glm::vec4 c = hue(i, nz);
            ImGui::TextColored(ImVec4(c.r, c.g, c.b, 1), "%s  x[%d,%d] y[%d,%d] z[%d,%d]  %zu ent  %lld dat/s%s",
                               z.endpoint.c_str(), z.info.chunkXMin, z.info.chunkXMax, z.info.chunkYMin, z.info.chunkYMax,
                               z.info.chunkZMin, z.info.chunkZMax, z.entities, z.datagramsPerS,
                               z.rejected ? "  RECHAZA" : (z.acked ? "" : "  (sin ack)"));
        }
    }
    if (ImGui::CollapsingHeader("entidades")) {
        for (const auto& e : m_snap.entities)
            ImGui::Text("%u%s  (%.1f, %.1f, %.1f)", e.uuid, e.ghost ? " fantasma" : "", e.gx, e.gy, e.gz);
    }
    ImGui::TextDisabled("WASD/QE · Shift x10 · botón dcho mirar · F entidades · Z zonas");
    ImGui::End();
}

} // namespace Haruka::Network

#endif // HARUKA_NETWORK
