#version 460 core
#extension GL_GOOGLE_include_directive : require
/**
 * @file water_surface.frag
 * @brief El MATERIAL agua sobre cualquier geometría que traiga posición relativa al ojo y normal
 *        (hoy: la superficie del líquido 3D, `iso_mesh.vert`). La luz es la del mar
 *        (`harukaOceanShade`), con la del frame y el aire de en medio: el agua se ve igual la
 *        dibuje quien la dibuje. No calcula olas: la forma ya viene de la física.
 */
#include "lib/aerial.glsl"
#include "lib/ocean_shade.glsl"

// El MISMO bloque que `iso_mesh.vert` (GL exige definiciones idénticas entre etapas: con uno más corto no enlaza).
layout(std140, binding = 0) uniform IsoMeshDraw {
    mat4 uViewProj; vec4 uOriginEye; vec4 uAxisX; vec4 uAxisY; vec4 uAxisZ;
    vec4 uMisc;         // x = profundidad (m) para el color y la opacidad (sin la del vertex) · y = 1: vista de depuración, 2: la cota · w = con la vista de la cota, su referencia; si no, el ojo: 0 no se sabe, 1 fuera del agua, 2 bajo el agua
    vec4 uEdge; vec4 uEdgeRect; vec4 uEdgeField; vec4 uEdgeDims;   // del vertex (el borde suave)
    vec4 uSubcell;      // LA PARTE SUB-CELDA DEL MAR (`Physics::Fluid::SubcellSea`): x = olas · y = reloj (s) · zw = al marco del mar
    vec4 uHole[4];      // UN SOLO DUEÑO: aquí manda un nivel más fino (x0, x1, z0, z1 locales; x0 ≥ x1 = ninguno)
    vec4 uLevel;        // del vertex: la cota por columna de un nivel integrado
};
layout(std430, binding = 6) readonly buffer SubcellWaves { vec4 uSubW[]; };
#include "lib/subcell_sea.glsl"
// THE OPEN SEA per pixel: what this level's cell does not resolve, from the SAME field the outside sea
// paints (`lib/open_sea.glsl`, cell = the level's), so water looks the same on both sides of the liquid's
// border. Not tied: `uSeaAnchor.w` = 0.
#include "lib/open_sea.glsl"

layout(location = 0) in vec3 vFragPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in float vAttr;   // la AIREACIÓN del líquido (fracción de gas atrapado, 0..1): su espuma
layout(location = 3) in float vDepth;  // la profundidad del agua aquí (m; < 0 = no se sabe)
layout(location = 0) out vec4 fragColor;

void main() {
    const vec3 wp = vFragPos - uSkyPlanet.xyz;     // relativa al centro del planeta
    const vec3 up = normalize(wp);
    // La posición LOCAL del fragmento (en el marco del parche): para los agujeros y la parte sub-celda.
    const vec3 rel = vFragPos - uOriginEye.xyz;
    const vec2 lxz = vec2(dot(rel, uAxisX.xyz), dot(rel, uAxisZ.xyz));
    const float footprint = max(length(fwidth(vFragPos)), 1e-3);   // antes de cualquier `discard` (derivadas definidas)
    for (int h = 0; h < 4; ++h)
        if (uHole[h].x < uHole[h].y && lxz.x > uHole[h].x && lxz.x < uHole[h].y && lxz.y > uHole[h].z && lxz.y < uHole[h].w) discard;
    // Debug (`HARUKA_LIQUID_DEBUG=1`), AFTER the holes (so it paints only what the game shows): the surface
    // in opaque magenta, lit by its normal, to see WHERE it is and its shape.
    // HEIGHT mode (`uMisc.y` = 2, for drawn-output tests): red = the fragment's LOCAL height relative to
    // `uMisc.w`, ±2 m (0 = 2 m or more below: sunk), green = 1 (water drawn here). What is measured is what
    // `iso_mesh.vert` outputs.
    if (uMisc.y > 1.5) {
        const float yLoc = dot(vFragPos - uOriginEye.xyz, uAxisY.xyz);
        fragColor = vec4(clamp((yLoc - uMisc.w) / 4.0 + 0.5, 0.0, 1.0), 1.0, 0.0, 1.0);
        return;
    }
    if (uMisc.y > 0.5) {
        const vec3 nd = normalize(vNormal) * (gl_FrontFacing ? 1.0 : -1.0);
        // (Las caras TRASERAS en verde: dónde se ve la superficie por detrás — pliegues, costuras, el agua desde dentro.)
        fragColor = vec4((gl_FrontFacing ? vec3(1.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0)) * (0.35 + 0.65 * max(dot(nd, normalize(uSkySunDir.xyz)), 0.0)), 1.0);
        return;
    }
    vec3 n = normalize(vNormal);
    const float depthHere = vDepth >= 0.0 ? max(vDepth, 0.05) : uMisc.x;
    // EL GRANO DEL MAR ABIERTO por píxel, ENTERO (celda 0, como el pase del terreno fuera del líquido), sobre la normal del líquido.
    // (27-11, Andoni: "hay como dos mares"): con la celda del nivel, en los niveles finos se quitaba su banda principal — el mar de VIENTO
    // (HOS) — como si el líquido la llevara, y no la lleva (por su borde entra el mar de fondo): cerca el agua salía lisa, lejos con grano.
    // Solo en la normal: la forma es la del líquido. Sin mar abierto, la parte sub-celda del estado del mar.
    if (harukaOpenSeaOn() && uLevel.z > 0.0) {
        vec3 gSea;
        harukaOpenSeaAt(vFragPos - uSeaAnchor.xyz, up, 0.0, depthHere, footprint, gSea);
        n = normalize(n - gSea);
    } else if (uSubcell.x > 0.5) {
        const vec2 s = harukaSubcellSlope(lxz + uSubcell.zw, uSubcell.y, int(uSubcell.x), footprint);
        n = normalize(n - uAxisX.xyz * s.x - uAxisZ.xyz * s.y);
    }
    // THE BACK FACE IS WATER SEEN FROM INSIDE: the liquid mesh's normal points OUT of the water, so seeing
    // its back is looking at the surface from below — `harukaOceanShade`'s branch for that (Snell window,
    // total reflection, water in between) with the normal NOT flipped (the interface's, toward the air).
    // FROM INSIDE? With the eye OUT of the water (`uMisc.w` = 1, known by the CPU), a back face is the back of
    // a wave at a mesh's EDGE, not water from below; with the eye under water (2), all from inside; unknown
    // (0, e.g. tests), by face.
    const bool fromBelow = uMisc.w > 1.5 ? true : (uMisc.w > 0.5 ? false : !gl_FrontFacing);
    const vec3 nS = fromBelow ? n : n;                     // (la de la interfaz en los dos casos: hacia el aire)
    const vec3 nL = fromBelow ? -n : n;                    // la que mira al ojo, para la luz difusa que llega
    const vec3 L = normalize(uSkySunDir.xyz);
    const vec2 fUp = harukaSkyCoords(up);   // el Sol y la Luna sobre el horizonte de ESTE punto, una vez
    const vec3 ambE = harukaSkyAmbientAtF(nL, up, fUp, 0.0) + harukaMoonAtF(fUp, 0.0) * max(dot(nL, uSkyMoonDir.xyz), 0.0)
                    + harukaLamp(nL, vFragPos);
    const vec3 Rv = reflect(normalize(vFragPos), nL);
    vec4 c = harukaOceanShade(wp, vFragPos, nS, nS, L, harukaSunAtF(fUp, 0.0), ambE, harukaSkyRadiance(Rv, up),
                              depthHere, clamp(vAttr, 0.0, 1.0), 0.0, fromBelow);
    c.rgb = harukaAerialSkyLinear(c.rgb, vFragPos);
    fragColor = vec4(harukaDisplay(c.rgb), c.a);
}
