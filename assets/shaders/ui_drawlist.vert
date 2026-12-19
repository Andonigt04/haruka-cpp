/**
 * @file ui_drawlist.vert
 * @brief LISTAS DE DIBUJO 2D (ImGui u otra UI) pintadas en un render target, igual en GL y Vulkan.
 *
 * El vértice viene en PÍXELES del target. `ndc.y = -1` es la fila 0 en los dos backends, y la fila 0 se
 * muestrea con v = 0 en los dos: quien dibuje el target pone v = 0 arriba (UI/WorldPanels.cpp).
 *
 * Bindings PLANOS: el RHI de Vulkan desplaza cada tipo a su rango al compilar (ver ground_field.frag).
 *
 * RHI no tiene scissor: el rectángulo de recorte de cada comando viaja en el vértice (`aClip`, píxeles)
 * y el fragment descarta lo de fuera. Así un panel entero sale en un draw por textura.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 aPos;    // píxeles
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec4 aClip;   // x0, y0, x1, y1 (píxeles)

layout(std140, binding = 1) uniform UiTarget {
    vec2 targetSize;   // píxeles
    vec2 _pad;
};

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec2 vPx;
layout(location = 3) flat out vec4 vClip;

void main() {
    vUV = aUV; vColor = aColor; vPx = aPos; vClip = aClip;
    gl_Position = vec4(aPos / targetSize * 2.0 - 1.0, 0.0, 1.0);
}
