/**
 * @file ui_drawlist.frag
 * @brief Ver ui_drawlist.vert: textura × color del vértice, recortado al rectángulo del comando.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec2 vPx;
layout(location = 3) flat in vec4 vClip;

layout(binding = 0) uniform sampler2D uTex;

layout(location = 0) out vec4 fragColor;

void main() {
    if (vPx.x < vClip.x || vPx.y < vClip.y || vPx.x >= vClip.z || vPx.y >= vClip.w) discard;
    fragColor = vColor * texture(uTex, vUV);
}
