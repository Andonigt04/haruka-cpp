/**
 * @file textured_quad.vert
 * @brief GEOMETRÍA TEXTURIZADA EN EL MUNDO, cámara-relativa: la CPU resta la cámara en doble y aquí solo
 *        se rota y proyecta (`view` del UBO de frame no lleva traslación). Paneles, carteles, pantallas.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require
#include "lib/frame_ubo.glsl"

layout(location = 0) in vec3 aPos;     // relativo a la cámara (m)
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aTint;    // multiplica la textura (brillo, desvanecido)

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vTint;

void main() {
    vUV = aUV; vTint = aTint;
    gl_Position = projection * view * vec4(aPos, 1.0);
}
