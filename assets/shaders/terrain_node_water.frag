#version 460 core
#extension GL_GOOGLE_include_directive : require
/**
 * @file terrain_node_water.frag
 * @brief El agua del pase de nodos. Comparte el SOMBREADO del mar, no su geometria.
 *
 * ⚠️ NO REUSA `ocean.frag` Y ES DELIBERADO. Aquel lee `ClipParams` (binding 13) y un `vLoc` en
 * coordenadas de ANILLO para descartar el hueco — o sea, depende de la rejilla del clipmap, que es
 * justo lo que esta migracion viene a quitar. Reusarlo habria dejado el resto vivo por la puerta de
 * atras. Lo que si se comparte es `harukaOceanShade`, que es el aspecto y no el sitio.
 */
#include "lib/ocean_params.glsl"
#include "lib/aerial.glsl"           // el aire de en medio, por fisica
#include "lib/inland_water.glsl"     // harukaLakeLevelLL: la casilla de este píxel
#include "lib/ocean_shade.glsl"      // harukaOceanShade: absorcion, Fresnel, espuma
#include "lib/open_sea.glsl"         // harukaOpenSeaAt: el mar abierto, su pendiente POR PÍXEL

layout(std140, binding = 0) uniform NodeDraw {
    mat4  uMVP; vec4 uCenter; vec4 uCenterLo; vec4 uLod; ivec4 uGrid; ivec4 uEdgeUnused;
    vec4  uMisc; vec4 uShade; vec4 uTexAnchor; vec4 uLightDir; vec4 uAerial; vec4 uStrideRamp;
};

layout(location = 0) in vec3  vNormal;
layout(location = 1) in vec3  vFragPos;
layout(location = 2) in float vDepth;
layout(location = 4) flat in int vWStride;
layout(location = 5) flat in int vWLevel;
layout(location = 6) in float vSheet;
layout(location = 11) in vec3  vSeaG;
layout(location = 12) in float vLake;   // 1 = agua de lago (ver el vertex)
layout(location = 3) in float vFoam;   // aireación (0: la espuma la pinta el líquido)
layout(location = 10) flat in float vFromState;   // 1 = lleva el mar abierto (su pendiente por píxel)

// Lo que solo lee el pase de AGUA (el UBO 0 lo comparte con el terreno): x libre, y = ¿el ojo bajo el agua?
// `uOwner*`: el marco de la zona que tiene otro dueño (relativo al ojo): donde ÉL dibuja agua (`harukaWaterDrawnAt`), este pase no.
// Un solo agua en cada sitio, y ninguno sin ella. origen (w > 0,5: hay zona) · eje x · eje z.
layout(std140, binding = 30) uniform WaterDraw { vec4 uWaterDraw; vec4 uOwnerOrigin; vec4 uOwnerX; vec4 uOwnerZ; };
#include "lib/drawn_water.glsl"

layout(location = 0) out vec4 fragColor;

void main() {
    // Aqui no hay agua: el fondo asoma. Mismo criterio que `ocean.frag` — la orilla la decide la
    // PROFUNDIDAD, no un recorte de geometria, asi que sube y baja con la marea sola.
    // LA DE UN LAGO la decide SU CASILLA en este píxel: donde el mapa dice lago, la lámina se dibuja y el terreno la corta con su
    // profundidad; donde no (la lámina llega un vano más allá, ver el vértice), no hay agua. El suelo de todo el borde de una casilla
    // está al nivel del lago o más alto (`WaterFill.h`), así que ese recorte recto queda bajo tierra.
    if (vSheet > 0.0) {
        if (harukaLakeLevelLL(harukaLonLat(vFragPos - uCenter.xyz - uCenterLo.xyz)) <= HARUKA_NO_INLAND && (vSheet >= 0.999 || vDepth <= 0.0)) discard;
        if (vSheet < 0.999 && vDepth <= 0.0) discard;   // con un vértice de mar o seco en el triángulo, la profundidad
    } else if (vDepth <= 0.0) discard;
    // Only the SEA: lakes (baked still water) belong to this pass even inside the liquid's zone (the liquid
    // carries the sea and rain water, not lakes).
    if (uOwnerOrigin.w > 0.5 && vLake < 0.5) {
        const vec3 fromOwner = vFragPos - uOwnerOrigin.xyz;
        if (harukaWaterDrawnAt(vec2(dot(fromOwner, uOwnerX.xyz), dot(fromOwner, uOwnerZ.xyz)))) discard;
    }
    const float depthShade = (vSheet > 0.5) ? max(vDepth, 0.3) : vDepth;
    // Vistas de depuracion (`HARUKA_TERRAIN_V5_DEBUG`, uMisc.z), las mismas que el terreno: 4 = color
    // por ZANCADA, 1 = por nivel. Existen por los "bloques negros en la linea del mar" (captura,
    // 18-09): si se colorean, son nodos de agua; si no, no es el agua.
    const int dbg = int(uMisc.z);
    if (dbg == 4) { fragColor = vec4(fract(vec3(0.31, 0.57, 0.83) * float(vWStride * 3 + 1)), 1.0); return; }
    if (dbg == 1) { fragColor = vec4(fract(vec3(0.31, 0.57, 0.83) * float(vWLevel + 1)), 1.0); return; }
    const vec3 wp = vFragPos - uCenter.xyz - uCenterLo.xyz;

    const vec3 up = normalize(wp);
    const float footM = max(length(fwidth(vFragPos)), 1e-4);   // metros por pixel aqui
    // LA NORMAL: la de la superficie simulada (columnas, del vértice) más el mar abierto por píxel. Sin olas
    // escritas (Andoni 14-11: fuera el Gerstner, su rizo de viento y sus olas por píxel; las olas las pone la física).
    const bool fromState = vFromState > 0.5;
    vec3 nGeo = normalize(vNormal);
    // EL MAR ABIERTO POR PÍXEL: su pendiente del MISMO campo que levanta el vértice (`lib/open_sea.glsl`), en
    // vez de la del vértice (la malla, de metros, no lleva olas de pocos metros). Donde el píxel cubre más de un
    // téxel del trozo (lejos chispearía) vuelve a la del VÉRTICE, no a ninguna: con `− gSea·keep` el mar a media
    // distancia se quedaba sin la pendiente de sus olas y salía liso (medido: 1 nivel de luz de variación).
    if (fromState && vDepth > 0.0 && harukaOpenSeaOn()) {
        vec3 gSea;
        harukaOpenSeaAt(vFragPos - uSeaAnchor.xyz, up, 0.0, vDepth, footM, gSea);
        const float texM = uSeaBand[0].x / uSeaBandK[0].y;   // téxel del mar vivo
        const float keepPix = 1.0 - smoothstep(0.5, 2.0, footM / max(texM, 1e-4));
        nGeo = normalize(nGeo + vSeaG - mix(vSeaG, gSea, keepPix));
    }
    const vec3 nSmooth = nGeo;
    // 7 = la normal del agua (¿se mueve?) · 8 = verde la superficie del estado (columnas + mar abierto), rojo agua quieta.
    if (dbg == 7) { fragColor = vec4(nSmooth * 0.5 + 0.5, 1.0); return; }
    if (dbg == 8) { fragColor = vec4(fromState ? vec3(0.1, 0.8, 0.2) : vec3(0.9, 0.1, 0.1), 1.0); return; }

    // LA LUZ DEL FRAME (lib/sky_light.glsl): el Sol tras el aire, el cielo y el suelo como ambiente y
    // la Luna. Aquí había `vec3(1.0)` y `(0,10, 0,13, 0,18)` fijos.
    const vec2 fUp = harukaSkyCoords(up);   // el Sol y la Luna sobre el horizonte de ESTE punto, una vez
    const vec3 ambE = harukaSkyAmbientAtF(nSmooth, up, fUp, 0.0)
                    + harukaMoonAtF(fUp, 0.0) * max(dot(nSmooth, uSkyMoonDir.xyz), 0.0)
                    + harukaLamp(nSmooth, vFragPos);
    // El cielo que REFLEJA esta faceta: el de la direccion reflejada (horizonte claro, cenit oscuro).
    const vec3 Rv = reflect(normalize(vFragPos), nSmooth);
    // La espuma, de la FÍSICA: la aireación de las columnas donde su frente rompe. Sin facetas (Andoni 18-10, "anime, liso").
    vec4 c = harukaOceanShade(wp, vFragPos, nSmooth, nSmooth, normalize(uLightDir.xyz),
                              harukaSunAtF(fUp, 0.0), ambE, harukaSkyRadiance(Rv, up), depthShade, clamp(vFoam, 0.0, 1.0), 0.0,
                              // Eye under water? `uWaterDraw.y`: 1 yes, 0 no (the CPU knows), −1 unknown:
                              // decided per fragment.
                              uWaterDraw.y < -0.5 ? dot(normalize(-vFragPos), up) < 0.0 : uWaterDraw.y > 0.5);
    // El aire de en medio y a pantalla.
    c.rgb = harukaAerialSkyLinear(c.rgb, vFragPos);
    fragColor = vec4(harukaDisplay(c.rgb), c.a);
}
