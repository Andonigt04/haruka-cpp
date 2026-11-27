#version 460 core
#extension GL_GOOGLE_include_directive : require
/**
 * @file iso_mesh.vert
 * @brief Dibuja la malla que escribe `iso_surface.comp`, leída del SSBO por `gl_VertexID` (sin
 *        vertex buffer: el índice es la identidad). Genérico: el marco local del campo (origen y ejes
 *        relativos al OJO) lo da quien dibuja; el material lo pone el fragment.
 */

#include "lib/level_surface.glsl"

struct IsoVert { vec4 p; vec4 n; };
layout(std430, binding = 4) readonly buffer IsoVerts { IsoVert uVerts[]; };

layout(location = 0) out vec3 vFragPos;   // relativa al ojo (m)
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vAttr;     // el atributo escalar del campo (`IsoSurface::Grid::attributeOffset`), 0 sin él
layout(location = 3) out float vDepth;    // la profundidad del agua aquí (m; < 0 = no se sabe: el material usa la suya)

void main() {
    const IsoVert v = uVerts[gl_VertexID];
    vec3 p = v.p.xyz, n = v.n.xyz;
    vDepth = -1.0;
    // LAS COLUMNAS CON COTA: la superficie a su cota exacta (solo la capa de la superficie: lo que esté lejos de ella no es su agua).
    if (uLevel.w > 0.0) {
        float m; vec2 gr;
        const float lv = levelAt(p.xz, m, gr);
        vDepth = levelDepthAt(p.xz);
        if (m > 0.0 && abs(p.y - lv) < 2.0 * uLevel.z) {
            p.y = mix(p.y, lv, m);
            n = normalize(mix(n, normalize(vec3(-gr.x, 1.0, -gr.y)), m));
        }
    }
    levelSurfaceFinish(p, n, vFragPos, vNormal, gl_Position);
    vAttr    = v.n.w;
}
