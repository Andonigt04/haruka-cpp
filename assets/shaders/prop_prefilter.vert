/**
 * @file prop_prefilter.vert
 * @brief CUALQUIER PROP DE LEJOS como su volumen prefiltrado: la caja del nivel que toca, por instancia. El mismo stream
 *        compacto que `prop_inst.vert`; en los bits 0-15 de la máscara va QUÉ prop es (los que tienen partes rotas van
 *        de malla). Con eso un solo dibujo, ordenado de lejos a cerca, lleva todos los prototipos mezclados.
 *
 * In: aPos (0) = esquina del cubo unidad · lib/instance.glsl. UBOs: PerFrameData (0), PropParams (6; `u_flags.x` = focal en px).
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 aPos;
#include "lib/instance.glsl"
#include "lib/frame_ubo.glsl"
#include "lib/aerial.glsl"
#include "lib/prop_params.glsl"
#include "lib/instance_lod.glsl"
#include "lib/prop_volume.glsl"

layout(location = 0) out vec3 LocalPos;
layout(location = 1) flat out vec3 LocalEye;
layout(location = 2) flat out ivec2 Which;      // prop · nivel
layout(location = 3) flat out vec4 Quat;
layout(location = 4) flat out vec3 Scale;
layout(location = 5) flat out vec3 Tint;
layout(location = 6) flat out vec3 AerialT;
layout(location = 7) flat out vec3 AerialS;
layout(location = 8) flat out float Fade;       // se va por transparencia, no encogiendo

void main() {
    const vec3  root = iPos + u_originRel.xyz;
    const float dist = max(length(root), 1.0);
    const float fade = harukaInstanceLodFade(dist, u_lodA, u_lodB);
    const vec4  q = harukaInstanceQuat();
    const vec3  s = iScale;
    const uint  proto = uint(iBreakMask) & 0xFFFFu;
    const float pxPerM = u_flags.x / dist * max(abs(s.x), max(abs(s.y), abs(s.z)));
    const int   li = pvPickLevel(proto, pxPerM);
    const PropVolLevel L = pvLevel(proto, li);
    LocalEye = harukaQuatRotate(vec4(-q.xyz, q.w), -root) / s;
    Which = ivec2(int(proto), li); Quat = q; Scale = s; Tint = harukaInstanceTint();
    AerialT = vec3(1.0); AerialS = vec3(0.0); Fade = fade;
    LocalPos = vec3(0.0);
    if (fade <= 0.0 || pvData[proto * PV_HEADER] == 0u) { gl_Position = vec4(0.0); return; }   // área cero
    // Un píxel de más por lado: el que solo roza el objeto también tiene su parte de cobertura.
    const vec3 ext = vec3(L.dim) * L.h, pad = vec3(1.0 / max(pxPerM, 1e-6)) * max(abs(s.x), max(abs(s.y), abs(s.z))) / abs(s);
    LocalPos = L.lo - pad + aPos * (ext + 2.0 * pad);
    harukaAerialTS(root, AerialT, AerialS);
    gl_Position = projection * view * vec4(harukaQuatRotate(q, s * LocalPos) + root, 1.0);
}
