/**
 * @file softbody_mesh.frag
 * @brief Una malla de autor que se mueve vértice a vértice (la piel de una criatura, una tela): color base =
 *        color por vértice x tinte x textura de color, relieve por normal map y rugosidad, con los slots y el
 *        muestreo de material de todo el motor (`lib/material_tex.glsl`) y la misma luz que los props
 *        (`harukaToonShade`), de dos caras.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

layout(location = 0) out vec4 FragColor;

layout(location = 0) in vec3 Normal;
layout(location = 1) in vec3 FragPos;
layout(location = 2) in vec2 UV;
layout(location = 3) in vec3 Color;

layout(std140, binding = 6) uniform SoftbodyMeshParams {
    vec4 u_tint;   // rgb · w sin usar
    vec4 u_pbr;    // metallic, roughness, ao (por defecto) · w = qué mapas hay (bits de material_tex)
};

#include "lib/toon_shade.glsl"     // + frame_ubo + surface_shade
#include "lib/material_tex.glsl"

void main() {
    // glTF/Blender ponen la V de las UV hacia ABAJO respecto a la imagen; el exportador ya la invierte
    // (ver tools/blender_haruka.py), así que aquí se muestrea tal cual.
    vec3 albedo = harukaMatAlbedo(u_pbr, Color * u_tint.rgb, UV);

    // Dos caras: la normal suave se gira hacia la cámara; la de cara ya se orienta sola hacia `V`.
    vec3 V = normalize(-FragPos);
    vec3 smoothN = normalize(Normal);
    if (dot(smoothN, V) < 0.0) smoothN = -smoothN;
    vec3 L = normalize(sunDirection);

    HarukaToonParams tp = harukaToonDefaults();
    vec3 N = harukaMatNormal(u_pbr, harukaLightingNormal(smoothN, FragPos, V, tp.facet), FragPos, UV);
    vec3 mra = harukaMatMRA(u_pbr, UV);
    vec3 color = harukaToonShade(albedo, N, smoothN, L, V, mra.x, mra.y, mra.z, tp, FragPos);
    FragColor = vec4(harukaOutputTonemap(color), 1.0);
}
