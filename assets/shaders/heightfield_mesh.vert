#version 460 core
#extension GL_GOOGLE_include_directive : require
/**
 * @file heightfield_mesh.vert
 * @brief Dibuja una REJILLA DE ALTURAS con máscara (genérico: `lib/level_surface.glsl`) sin vertex buffer: dos triángulos por cuadro
 *        entre centros de columna, `gl_VertexID` = cuadro·6 + esquina. La cota y la máscara las da el buffer de alturas (binding 7);
 *        un cuadro sin ninguna columna con agua no se dibuja. (27-11: los niveles INTEGRADOS del líquido — una cota por columna — se
 *        dibujaban extrayendo su rejilla 3D con `iso_surface.comp`: caro, limitado a la altura de esa rejilla y con la malla dual
 *        acabando a media celda. Ahora así: sin campo ni extracción y a cualquier altura, también el agua sobre tierra.)
 *        El material, el mismo fragment que la malla del extractor (`water_surface.frag`).
 */

#include "lib/level_surface.glsl"

layout(location = 0) out vec3 vFragPos;   // relativa al ojo (m)
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vAttr;     // (sin aireación en una rejilla de alturas)
layout(location = 3) out float vDepth;    // la profundidad del agua aquí (m)

void main() {
    const ivec2 n = ivec2(uLevel.xy);
    const int N = n.x * n.y, H = uLevelHeightPart * N, M = uLevelMaskPart * N;
    const int quad = gl_VertexID / 6, corner = gl_VertexID % 6;
    const ivec2 q = ivec2(quad % (n.x - 1), quad / (n.x - 1));
    // El giro de cada triángulo hace su cara DELANTERA hacia arriba (+y): con (0,0)→(1,0)→(1,1) en (x, z) la normal geométrica iba hacia
    // abajo y desde arriba se veía la cara trasera — el material la pinta como agua vista DESDE DENTRO (azul oscuro plano, 27-11).
    const ivec2 cornerOf[6] = ivec2[6](ivec2(0, 0), ivec2(0, 1), ivec2(1, 1), ivec2(0, 0), ivec2(1, 1), ivec2(1, 0));
    // Las cuatro columnas del cuadro: sin ninguna con agua, el cuadro no se dibuja (los tres vértices al mismo punto, fuera de la vista).
    const ivec2 c00 = q, c10 = q + ivec2(1, 0), c01 = q + ivec2(0, 1), c11 = q + ivec2(1, 1);
    const float m00 = uLevelH[M + c00.y * n.x + c00.x], m10 = uLevelH[M + c10.y * n.x + c10.x];
    const float m01 = uLevelH[M + c01.y * n.x + c01.x], m11 = uLevelH[M + c11.y * n.x + c11.x];
    vAttr = 0.0;
    if (max(max(m00, m10), max(m01, m11)) < 0.05) {
        vFragPos = vec3(0.0); vNormal = vec3(0.0, 1.0, 0.0); vDepth = 0.0;
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    const ivec2 c = q + cornerOf[corner];
    const int ic = c.y * n.x + c.x;
    vec3 p = vec3((vec2(c) + 0.5) * uLevel.z, 0.0).xzy;
    // La cota: la de la columna si tiene agua; si no (la orilla dentro del cuadro), la media de las del cuadro que sí (plana: el terreno
    // tapa lo que quede por debajo de él).
    if (uLevelH[M + ic] >= 0.05) p.y = uLevelH[H + ic];
    else {
        float w;
        p.y = wetBilinear(uLevelH[H + c00.y * n.x + c00.x], uLevelH[H + c10.y * n.x + c10.x], uLevelH[H + c01.y * n.x + c01.x],
                          uLevelH[H + c11.y * n.x + c11.x], m00, m10, m01, m11, vec2(0.5), w);
    }
    const vec2 g = colGrad(c, n, H, M);
    const vec3 nrm = normalize(vec3(-g.x, 1.0, -g.y));
    vDepth = uLevelH[uLevelDepthPart * N + ic];
    levelSurfaceFinish(p, nrm, vFragPos, vNormal, gl_Position);
}
