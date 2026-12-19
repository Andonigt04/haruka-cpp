/**
 * @file TestWorldPanelsGPU.cpp
 * @brief UN PANEL DEL MUNDO SE PINTA Y SE PULSA, en GL y en Vulkan (UI/WorldPanels.h).
 *
 * El contenido es mitad de arriba ROJA y mitad de abajo VERDE (rectángulos de ImGui, que muestrean el píxel
 * blanco del ATLAS: si el atlas dinámico no se crea, salen negros) con texto encima y un botón invisible que
 * cubre el panel. El plano se dibuja llenando la pantalla con `draw` y se lee:
 *   · arriba ROJO y abajo VERDE: el panel se pinta, el atlas existe y la orientación casa (v = 0 arriba).
 *     El borde de arriba del panel cae en NDC y = +1, y en los DOS backends esa es la zona de filas altas
 *     de `readPixels` (GL lee de abajo arriba; en Vulkan la +1 de NDC es abajo y se lee de arriba abajo).
 *   · la mira encima y el botón pulsado un frame y soltado al siguiente: el botón cuenta UN clic.
 *   · por detrás no se pinta (no se lee) y nada se dibuja.
 */
#include "RHI/Common/RHITestCommon.h"
#include "Haruka/UI/WorldPanels.h"
#include <imgui.h>

using namespace Haruka::RHI;

void testWorldPanels() {
    BEGIN("WorldPanels");
    const bool isVk = g_dev->backend() == Backend::Vulkan;
    auto& wp = Haruka::UI::WorldPanels::get();
    wp.clear();
    Haruka::UI::WorldPanelDesc d; d.id = "mesa"; d.widthM = 2.0; d.heightM = 2.0; d.widthPx = 256; d.heightPx = 256;
    auto* p = wp.create(d);
    p->setPose({0, 0, 0}, {1, 0, 0}, {0, 1, 0});       // se lee desde +Z
    int clicks = 0;
    p->content = [&] {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(0, 0),   ImVec2(256, 128), IM_COL32(255, 0, 0, 255));
        dl->AddRectFilled(ImVec2(0, 128), ImVec2(256, 256), IM_COL32(0, 255, 0, 255));
        ImGui::SetCursorScreenPos(ImVec2(8, 8));
        ImGui::TextUnformatted("Banco de trabajo");
        ImGui::SetCursorScreenPos(ImVec2(0, 0));
        if (ImGui::InvisibleButton("todo", ImVec2(256, 256))) ++clicks;
    };

    // Cámara a 1 m delante del panel; proyección propia: x, y relativos ya son NDC y z = -1 → 0,5.
    const glm::dvec3 cam(0, 0, 1);
    std::vector<float> ubo(60, 0.0f);
    glm::mat4 view(1.0f), proj(1.0f); proj[3][2] = 1.5f;
    std::memcpy(&ubo[0], &view[0][0], 64); std::memcpy(&ubo[16], &proj[0][0], 64);
    BufferHandle frameUbo = g_dev->createBuffer(BufferUsage::Uniform, ubo.size() * 4, ubo.data(), BufferMemory::Dynamic);
    const int W = 256, H = 256;   // la ventana del banco

    auto frame = [&](bool aim, bool down, unsigned char top[4], unsigned char bottom[4]) {
        if (aim) wp.pointer(cam, {0, 0, -1}, 5.0, down);
        else     wp.pointer(cam, {0, 0, 1}, 5.0, false);
        Context* c = g_dev->beginFrame();
        wp.renderTargets(cam, 1.0f / 60.0f);
        ClearValues cv; cv.clearColor = true; cv.color[0] = cv.color[1] = cv.color[2] = 0.0f; cv.color[3] = 1.0f;
        cv.clearDepth = true; cv.depth = 0.0f;
        c->beginRenderPass({}, cv);
        c->setViewport(0, 0, W, H);
        c->bindUniformBuffer(0, frameUbo);
        wp.draw(cam);
        c->endRenderPass();
        auto read = [&] { g_dev->readPixels(W / 8, H * 3 / 4, 1, 1, Format::RGBA8, top);
                          g_dev->readPixels(W / 8, H / 4,     1, 1, Format::RGBA8, bottom); };
        if (!isVk) read();
        g_dev->endFrame();
        pumpWindowEvents();
        if (isVk) read();
    };

    unsigned char top[4], bottom[4];
    frame(false, false, top, bottom);   // primer frame: el atlas nace (glifos), el panel ya se pinta
    frame(true, false, top, bottom);    // la mira entra (hover)
    std::printf("  arriba (%d,%d,%d) · abajo (%d,%d,%d)\n", top[0], top[1], top[2], bottom[0], bottom[1], bottom[2]);
    CHECK(top[0] > 200 && top[1] < 60 && top[2] < 60, "la mitad de ARRIBA del panel sale arriba y roja (v = 0 arriba, atlas vivo)");
    CHECK(bottom[1] > 200 && bottom[0] < 60 && bottom[2] < 60, "la mitad de ABAJO sale abajo y verde");

    frame(true, true, top, bottom);     // pulsa
    frame(true, false, top, bottom);    // suelta → clic
    frame(true, false, top, bottom);
    CHECK(clicks == 1, "mira encima + pulsar y soltar = UN clic en el botón del panel");

    // Por detrás: no se pinta ni se dibuja (queda el negro del clear).
    p->setPose({0, 0, 0}, {-1, 0, 0}, {0, 1, 0});      // ahora se lee desde -Z
    frame(false, false, top, bottom);
    CHECK(top[0] < 20 && top[1] < 20 && bottom[1] < 20, "por detrás el panel no se dibuja");

    g_dev->destroy(frameUbo);
    wp.shutdown();   // como Application al cerrar: pipelines y atlas son de ESTE dispositivo
}
