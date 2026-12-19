/**
 * @file textured_quad.frag
 * @brief Ver textured_quad.vert: textura × tinte, con alfa (lo transparente del panel no tapa).
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vTint;

layout(binding = 0) uniform sampler2D uTex;

layout(location = 0) out vec4 fragColor;

void main() {
    vec4 c = texture(uTex, vUV) * vTint;
    if (c.a < 0.01) discard;
    fragColor = c;
}
