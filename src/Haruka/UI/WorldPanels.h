#pragma once
/**
 * @file WorldPanels.h
 * @brief PANELES INTERACTIVOS EN EL MUNDO: una UI de ImGui pintada sobre un objeto (una mesa, una
 *        máquina, un cartel), que ve cualquiera que mire y se maneja apuntando con la mira.
 *
 * El juego pone el CONTENIDO (llamadas de ImGui en `WorldPanel::content`) y la POSE (centro y ejes en
 * doble, cada frame si el objeto se mueve); el motor hace el resto:
 *   · `renderTargets` (Application, sin ningún render pass abierto): un frame de ImGui por panel, en su
 *     PROPIO contexto, pintado en su render target con `ui_drawlist` — igual en GL y en Vulkan.
 *   · `draw` (dentro del pase de escena): el plano cámara-relativo con `textured_quad`.
 * El ratón del panel es la MIRA: el juego llama a `pointer` con el rayo de la cámara y el botón, y lo
 * que el rayo toca recibe el puntero en píxeles. Así la UI no es del jugador: es del objeto.
 *
 * Coste: un frame de ImGui y un draw por panel A LA VISTA (dentro de `drawDistanceM` y de frente).
 */
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"

#include <glm/glm.hpp>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ImGuiContext;
struct ImFontAtlas;
struct ImDrawData;

namespace Haruka::UI {

struct WorldPanelDesc {
    std::string id;
    double widthM  = 1.0;      ///< tamaño en el mundo
    double heightM = 0.75;
    int    widthPx  = 640;     ///< resolución de su textura
    int    heightPx = 480;
    float  fontPx   = 22.0f;   ///< tamaño de letra en píxeles del panel
    double drawDistanceM = 25.0;   ///< más lejos no se pinta ni se dibuja: no se puede leer
};

class WorldPanel {
public:
    const std::string& id() const { return m_desc.id; }
    const WorldPanelDesc& desc() const { return m_desc; }

    /** @brief Dónde está: centro y ejes (`right`, `up`, unitarios). Se mira desde `cross(right, up)`. */
    void setPose(const glm::dvec3& center, const glm::dvec3& right, const glm::dvec3& up) {
        m_center = center; m_right = right; m_up = up;
    }
    const glm::dvec3& center() const { return m_center; }
    const glm::dvec3& right()  const { return m_right; }
    const glm::dvec3& up()     const { return m_up; }

    std::function<void()> content;   ///< llamadas de ImGui: la ventana ya cubre el panel entero
    bool  visible    = true;
    float brightness = 1.0f;         ///< multiplica el color (noche, apagado)

    bool hovered() const { return m_hit; }                  ///< la mira está encima este frame
    glm::vec2 pointerPx() const { return m_px; }

private:
    friend class WorldPanels;
    explicit WorldPanel(WorldPanelDesc d) : m_desc(std::move(d)) {}
    WorldPanelDesc m_desc;
    glm::dvec3 m_center{0.0}, m_right{1, 0, 0}, m_up{0, 1, 0};
    // puntero de este frame (lo pone `pointer`, lo consume `renderTargets`)
    bool m_hit = false, m_down = false; glm::vec2 m_px{0.0f}; float m_wheel = 0.0f;
    // GPU (solo existe mientras se ha pintado alguna vez)
    ImGuiContext* m_ctx = nullptr;
    RHI::OwnedRenderPass m_rt; RHI::TextureHandle m_color;
    RHI::OwnedBuffer m_uiVbo, m_uiIbo, m_uiUbo, m_quadVbo, m_quadIbo;
    bool m_painted = false;          ///< su textura tiene un frame de este frame
    bool m_everPainted = false;
};

class WorldPanels {
public:
    static WorldPanels& get();

    /** @brief Crea el panel (o devuelve el que ya tenga ese id). */
    WorldPanel* create(const WorldPanelDesc& desc);
    WorldPanel* find(const std::string& id);
    void destroy(const std::string& id);
    void clear();
    size_t size() const { return m_panels.size(); }

    /** @brief El ratón de los paneles: el rayo de la mira, el botón sostenido y la rueda. Devuelve el
     *  panel más cercano que toca dentro de `maxDist` (para que el juego no haga además otra acción
     *  con ese clic), o nullptr. Llamar una vez por frame, antes del render. */
    WorldPanel* pointer(const glm::dvec3& origin, const glm::dvec3& dir, double maxDist,
                        bool buttonDown, float wheel = 0.0f);

    /** @brief Rayo contra el rectángulo de un panel: distancia y uv (u desde la izquierda, v desde
     *  ARRIBA, 0..1). Solo por delante (lo que se mira desde `cross(right, up)`). Puro: sin GPU. */
    static bool hit(const glm::dvec3& center, const glm::dvec3& right, const glm::dvec3& up,
                    double widthM, double heightM, const glm::dvec3& origin, const glm::dvec3& dir,
                    double& t, glm::dvec2& uv);

    /** @brief Motor: un frame de ImGui por panel a la vista, pintado en su textura. SIN render pass
     *  abierto (en Vulkan no se puede abrir uno dentro de otro). */
    void renderTargets(const glm::dvec3& camPos, float dt);
    /** @brief Motor: los planos, dentro del pase de escena, con el UBO de frame en el slot 0. */
    void draw(const glm::dvec3& camPos);
    /** @brief Suelta contextos de ImGui y recursos de GPU (antes de destruir el dispositivo). */
    void shutdown();

private:
    WorldPanels() = default;
    bool ensurePipelines();
    void paint(WorldPanel& p, float dt);
    void syncTextures(ImDrawData* dd);
    static bool inView(const WorldPanel& p, const glm::dvec3& camPos);

    std::vector<std::unique_ptr<WorldPanel>> m_panels;
    ImFontAtlas* m_atlas = nullptr;   ///< compartido por todos los contextos de panel
    RHI::OwnedPipeline m_uiPso, m_quadPso;
    std::vector<RHI::OwnedTexture> m_atlasTex;   ///< texturas vivas del atlas (para soltarlas)
    bool m_triedPso = false;
};

} // namespace Haruka::UI
