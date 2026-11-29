#pragma once
/**
 * @file Network/DebugClient.h
 * @brief EL CLIENTE DE DEPURACIÓN (`--debug-client`): el clúster DGS visto desde fuera, con el motor.
 *
 * Sustituye a `dgs_viewer` (una ventana raylib en el repo del DGS, borrada): la misma imagen — cada
 * zona como una caja, cada entidad como un punto, los fantasmas distintos de las reales, en rojo lo
 * que ninguna zona cubre — pero con la cámara y las coordenadas del motor, y SIN render final: ni
 * planeta, ni cielo, ni agua, ni nubes. Puntos y líneas, para que arranque al instante y para que lo
 * que se ve sea solo lo que dice el clúster.
 *
 * Lo que dice el clúster lo sabe `DGS::Observer` (include/dgs/observer.h, probado en el DGS por
 * `observer_e2e`): lista de zonas del head + feed de observador de cada zona (con DGS_OBSERVE_TOKEN).
 * Es el feed COMPLETO, no el filtrado por percepción de un jugador: es una herramienta de operador.
 *
 * Controles: WASD/QE moverse · Shift ×10 · botón derecho + ratón mirar · F encuadrar entidades ·
 *            Z encuadrar zonas ·
 *            G fantasmas sí/no · rueda = velocidad.
 */
#ifdef HARUKA_NETWORK

#include <memory>
#include <string>
#include <glm/glm.hpp>

#include "include/dgs/observer.h"

struct SDL_Window;
namespace Haruka::Core { class Camera; }
namespace Haruka::Renderer { class DebugLines; }

namespace Haruka::Network {

struct DebugClientConfig {
    std::string headHost = "127.0.0.1";
    int         headPort = 24434;      // the head's PLAYER port (answers ZONE_LIST; needs only the CA)
    std::string token;                 // DGS_OBSERVE_TOKEN
    float       chunkSize = 1000.0f;   // DGS_CHUNK_SIZE (m): no viaja por el cable
};

/// `--debug-client [host[:port]]`. Devuelve true si se pidió; el resto sale del entorno.
bool debugClientFromArgs(int argc, char** argv, DebugClientConfig& out);

class DebugClient {
public:
    explicit DebugClient(DebugClientConfig cfg);
    ~DebugClient();

    /// Entrada + cámara (por frame, antes de dibujar). `wantMouse/Keyboard` = ImGui las quiere.
    void update(double dt, SDL_Window* window, Core::Camera& cam, bool imguiWantsMouse, bool imguiWantsKeys);
    /// Llena las líneas del frame con lo que dice el clúster.
    void build(Renderer::DebugLines& lines, const Core::Camera& cam);
    /// El panel (ImGui, entre NewFrame y Render).
    void drawUi();

    void onScroll(float dy);

private:
    void frameAll(Core::Camera& cam, bool zones);

    DebugClientConfig          m_cfg;
    DGS::Observer              m_obs;
    DGS::Observer::Snapshot    m_snap;
    double m_yaw = 0.0, m_pitch = -0.6;   // rad
    double m_speed = 200.0;               // m/s
    bool   m_showGhosts = true;
    bool   m_framed = false;
    bool   m_prevF = false, m_prevZ = false, m_prevG = false;
    int    m_waitFrames = 0;   // sin entidades aún: espera ~2 s antes de encuadrar la zona vacía
};

} // namespace Haruka::Network

#endif // HARUKA_NETWORK
