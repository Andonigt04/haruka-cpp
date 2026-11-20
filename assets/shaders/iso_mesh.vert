#version 460 core
/**
 * @file iso_mesh.vert
 * @brief Dibuja la malla que escribe `iso_surface.comp`, leída del SSBO por `gl_VertexID` (sin
 *        vertex buffer: el índice es la identidad). Genérico: el marco local del campo (origen y ejes
 *        relativos al OJO) lo da quien dibuja; el material lo pone el fragment.
 */

layout(std140, binding = 0) uniform IsoMeshDraw {
    mat4 uViewProj;     // vista·proyección CAMARA-RELATIVA (sin traslación)
    vec4 uOriginEye;    // xyz = origen del marco local relativo al ojo (m)
    vec4 uAxisX;        // xyz = eje x local en el mundo
    vec4 uAxisY;        // xyz = eje y local (arriba)
    vec4 uAxisZ;        // xyz = eje z local
    vec4 uMisc;         // libre para el material (water_surface: x = profundidad para el color)
    vec4 uEdge;         // BORDE SUAVE (genérico): x = ancho (m, 0 = sin), y = la cota local a la que se funde
    vec4 uEdgeRect;     // el rectángulo local en x/z del que se mide el borde: (x0, x1, z0, z1)
    vec4 uEdgeField;    // w > 0: el borde se funde con la REJILLA `uEdgeH` (origen local x0, z0 = xy · paso z), no con uEdge.y
    vec4 uEdgeDims;     // nodos de esa rejilla (nx, nz)
};
layout(std430, binding = 5) readonly buffer IsoEdgeHeights { float uEdgeH[]; };

/// La altura de fuera en (x, z) local: bilineal en la rejilla del borde (o la cota fija `uEdge.y` sin ella).
float edgeTarget(vec2 xz) {
    if (uEdgeField.w <= 0.0) return uEdge.y;
    const ivec2 n = ivec2(uEdgeDims.xy);
    const vec2 g = clamp((xz - uEdgeField.xy) / uEdgeField.z, vec2(0.0), vec2(n - 1));
    const ivec2 a = min(ivec2(floor(g)), n - 2), b = a + 1;
    const vec2 f = g - vec2(a);
    const float h0 = mix(uEdgeH[a.y * n.x + a.x], uEdgeH[a.y * n.x + b.x], f.x);
    const float h1 = mix(uEdgeH[b.y * n.x + a.x], uEdgeH[b.y * n.x + b.x], f.x);
    return mix(h0, h1, f.y);
}

struct IsoVert { vec4 p; vec4 n; };
layout(std430, binding = 4) readonly buffer IsoVerts { IsoVert uVerts[]; };

layout(location = 0) out vec3 vFragPos;   // relativa al ojo (m)
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vAttr;     // el atributo escalar del campo (`IsoSurface::Grid::attributeOffset`), 0 sin él

void main() {
    const IsoVert v = uVerts[gl_VertexID];
    vec3 p = v.p.xyz, n = v.n.xyz;
    // EL BORDE SUAVE: en los últimos `uEdge.x` metros del rectángulo, la superficie se funde a la cota `uEdge.y` y su normal
    // a la vertical (quien dibuja algo que acaba junto a otra cosa no deja un escalón recto: la franja de líquido 3D). Con la
    // rejilla del borde (`uEdgeField`), a la altura de lo de FUERA en cada punto: con una cota fija quedaba un escalón del tamaño
    // de la ola de fuera, y una tira por la que se veía el fondo (19-11).
    if (uEdge.x > 0.0) {
        const float d = min(min(p.x - uEdgeRect.x, uEdgeRect.y - p.x), min(p.z - uEdgeRect.z, uEdgeRect.w - p.z));
        const float b = smoothstep(0.0, uEdge.x, d);
        p.y = mix(edgeTarget(p.xz), p.y, b);
        n = normalize(mix(vec3(0.0, 1.0, 0.0), n, b));
    }
    const vec3 rel = uOriginEye.xyz + uAxisX.xyz * p.x + uAxisY.xyz * p.y + uAxisZ.xyz * p.z;
    vFragPos = rel;
    vNormal  = uAxisX.xyz * n.x + uAxisY.xyz * n.y + uAxisZ.xyz * n.z;
    vAttr    = v.n.w;
    gl_Position = uViewProj * vec4(rel, 1.0);
}
