/**
 * @file cloud_vol.frag
 * @brief NUBES VOLUMÉTRICAS: el cúmulo bajo como medio participativo, no como telón.
 *
 * ── WHY A VOLUME, NOT THE SKY PASS ──────────────────────────────────────────────────────────
 * A backdrop pass (no depth, before the scene) lets any object cover the cloud wherever it is, and has
 * *no "inside"**. Here the cloud is TRAVERSED: if the ray starts inside the slab the march starts
 * inside, and visibility loss comes from the integration itself (no "whiteout" effect to program).
 *
 * ── CÓMO ────────────────────────────────────────────────────────────────────────────────────────
 * La nube es la cáscara entre las esferas de radio R+base y R+techo. Se corta el rayo contra las
 * dos, se recorre el tramo y se acumula PROFUNDIDAD ÓPTICA; la opacidad sale de Beer-Lambert. La
 * marcha se corta contra la profundidad de la escena, así que una montaña delante tapa la nube de
 * detrás — que es justo lo que el pase de fondo no podía hacer.
 *
 * ⚠️ La profundidad se lee de una COPIA del depth de la escena (`u_sceneDepth`, volcada con
 * `blitDepth`), no del target donde se escribe: samplear la misma imagen a la que se dibuja es un
 * bucle de realimentación. Es el mismo patrón que ya usa el fluido para ocluir sus partículas.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require
#include "lib/cloud_volume.glsl"
#include "lib/aerial.glsl"
#include "lib/cloud_column.glsl"
#include "lib/fullscreen.glsl"
#include "lib/cloud_meso.glsl"

layout(location = 0) in vec3 vRayDir;
layout(location = 1) in vec2 vNdc;
layout(location = 0) out vec4 FragColor;
/// This texel's ROLE and pixel angle (main sets them): the atlas draw marches the coarse AND the band in one go.
float g_pixRad   = 0.0045;
bool  g_bandRole = false;

layout(std140, binding = 5) uniform CloudParams {
    // ⚠️ UNA SOLA INVERSA, Y ES LA DE ROTACIÓN. La escena entera se dibuja CÁMARA-RELATIVA: el UBO
    // de frame lleva `view = mat4(mat3(view))`, sin traslación. Reconstruir la profundidad con la
    // vista COMPLETA daba un punto desplazado la posición absoluta de la cámara —~6,37e6 m sobre un
    // planeta—, la distancia salía siempre enorme, el rayo no se recortaba nunca contra la escena y
    // **la nube se pintaba por encima del terreno**. Con la misma matriz que rasterizó el depth,
    // el punto reconstruido está en el mismo espacio y la comparación tiene sentido.
    mat4  u_invViewProjRot;
    vec4  u_planetC;   // xyz = centro del planeta relativo a la cámara · w = radio
    vec4  u_slab;      // x = base · y = techo · z = cobertura · w = precipitación
    vec4  u_sun;       // xyz = hacia el Sol · w = elevación
    vec4  u_sunColor;  // rgb = color · a = día[0,1]
    vec4  u_wind;      // xy = deriva · z = tiempo · w = altitud del ojo
    vec4  u_misc;      // x = atmósfera · y = pasos · z = escala del campo · w = EXTINCIÓN por metro
    // EMBUDOS. Mismo layout que `CloudParams` en ApplicationRender.cpp (hay static_assert allí).
    vec4  u_vortexPos[4];   // xyz = punto de SUELO del eje, relativo a la cámara · w = radio del núcleo
    vec4  u_vortexInfo[4];  // x = techo (m) · y = viento (m/s) · z = giro · w = 1 tromba / 0 tornado
    vec4  u_vortexN;        // x = cuántos · y = tiempo · z = ángulo de UN PÍXEL del target (rad) · w = máscara de capas (diagnóstico)
    vec4  u_aerial;         // perspectiva aérea (lib/aerial.glsl): x = 1/L · y = día
    vec4  u_blend;          // x = peso del horneado NUEVO (bindings 1/2) frente al ANTERIOR (3/4)
    vec4  u_vortexEmit[4];   // rgb = color que EMITE · w = 1 del JUEGO (hechizo: metros, sin tormenta, sin oscurecer)
    vec4  u_drift;          // xyz = DERIVA del campo con el viento: UN vector 3D para todos los puntos (ver CloudPass.cpp)
    vec4  u_band;           // HORIZON BAND (CloudPass::horizonBand): x role (0 coarse, 1 band) · y centre · z inner · w outer (rad; w 0 = off)
    vec4  u_bandT;          // ATLAS [coarse | band at a quarter] (temporal_upscale.frag): xy = phase (0/1) · z = 1 this
                            // draw marches both halves · w = the coarse's share of the target's width (0.5 atlas, 0 = 1)
    vec4  u_grid;           // xy = offset of the COARSE grid (NDC), world-anchored: its texels march the same directions
                            // while the camera turns (CloudPass::snapGridOffset) · zw = whole texels it has moved (jitter)
    vec4  u_billow[4];      // THE SCALLOP ANCHORED TO THE FIELD (CloudPass::billowAnchor), per bump size (380 m, 150 m):
                            // [2k] xyz = camera − drift − whole cells (m, small) · [2k+1] xyz = whole cells mod 8192
};

layout(binding = 0) uniform sampler2D u_sceneDepth;

/// ── LA COBERTURA, POR DIRECCION ────────────────────────────────────────────────────────────────
///
/// Coverage travels as a small equirect (`u_coverTex`) baked from the SAME `WeatherSystem` that decides the
/// weather (from orbit you see thousands of km: one scalar under the camera would paint uniform cloud on
/// the whole hemisphere). `u_slab.z` is the planet's MAXIMUM, used only for the early-out. Notes: docs/history/2026-11-27-shader-notes.md
layout(binding = 1) uniform sampler2D u_coverTex;
/// LAS CAPAS ALTAS, horneadas aparte y DESFASADAS del frente: x = cirro (frentes adelantados
/// `kCirrusLeadS`), y = nivel medio (frentes atrasados), z = humedad que ve el cielo. Ver
/// `WeatherSystem::bakeSky`. Sin textura (1x1) no hay capas altas: el escalar no las conoce.
layout(binding = 2) uniform sampler2D u_skyHiTex;
/// El horneado ANTERIOR de las dos. Cada 2 s de mundo llega uno nuevo y entre dos seguidos un
/// texel puede cambiar el techo 1,4 km y la cobertura 0,05 (medido): cambiarlo de golpe era "las
/// nubes van a tirones". Se mezcla con `u_blend.x`, que sube de 0 a 1 hasta el siguiente.
layout(binding = 3) uniform sampler2D u_coverTexPrev;
layout(binding = 4) uniform sampler2D u_skyHiTexPrev;
layout(binding = 5) uniform sampler3D u_mesoTex;      // la organización mesoescalar horneada (`World/CloudMeso.h`)

vec4 skyHiAtDir(vec3 dirFromCenter) {
    const ivec2 sz = textureSize(u_skyHiTex, 0);
    if (sz.x <= 1 || sz.y <= 1) return vec4(0.0, 0.0, 0.5, 15.0);   // sin horneado: 15 C al nivel del mar
    const vec3 d = normalize(dirFromCenter);
    const vec2 uv = vec2(0.5 + atan(d.z, d.x) * 0.1591549,
                         0.5 - asin(clamp(d.y, -1.0, 1.0)) * 0.3183099);
    return mix(texture(u_skyHiTexPrev, uv), texture(u_skyHiTex, uv), clamp(u_blend.x, 0.0, 1.0));
}

/// EL CIELO en una direccion (desde el centro del planeta): (cobertura, base m, techo m, precip).
/// Convencion equirect del motor. Sin textura (forzado de diagnostico) valen los escalares locales.
///
/// ⚠️ ANTES ERA SOLO LA COBERTURA. Base, techo y lluvia venian de UN punto (el de la camara) para
/// todo lo visible: una unica losa en todo el planeta, y las capas altas a alturas FIJAS con una
/// fraccion de la cobertura. O sea, nubes por CAPAS. Ahora cada punto lee la nube que ESE punto
/// tiene segun el clima: fina y baja en buen tiempo, torre de 6 km donde descarga.
vec4 skyAtDir(vec3 dirFromCenter) {
    const ivec2 sz = textureSize(u_coverTex, 0);
    if (sz.x <= 1 || sz.y <= 1) return vec4(u_slab.z, u_slab.x, u_slab.y, u_slab.w);
    const vec3 d = normalize(dirFromCenter);
    const vec2 uv = vec2(0.5 + atan(d.z, d.x) * 0.1591549,
                         0.5 - asin(clamp(d.y, -1.0, 1.0)) * 0.3183099);
    return mix(texture(u_coverTexPrev, uv), texture(u_coverTex, uv), clamp(u_blend.x, 0.0, 1.0));
}

/// LA HUELLA DEL EMBUDO EN SU NUBE. Un tornado no cuelga del cielo azul: cuelga de un cumulonimbo,
/// y justo encima tiene la NUBE DE PARED, una base rebajada y oscura de un par de km. Aqui se
/// imprime eso sobre lo que diga el clima: dentro de `kStormR` la cobertura se cierra y la torre
/// sube; dentro de `kWallR` la base baja. Es lo que hace que el embudo "utilice" las nubes en vez
/// de convivir con ellas — y que se vea la tormenta ANTES que el embudo, que es como se ve venir.
/// `p` es la posicion respecto al CENTRO del planeta (el marco de la marcha).
vec4 harukaStormImprint(vec4 sky, vec3 p) {
    const int n = int(u_vortexN.x);
    for (int k = 0; k < 4; ++k) {
        if (k >= n) break;
        const vec3  G = u_vortexPos[k].xyz - u_planetC.xyz;
        const float top = u_vortexInfo[k].x;
        if (top <= 1.0) continue;
        if (u_vortexEmit[k].w > 0.5) {
            // Del JUEGO: sin cumulonimbo de 6 km, pero las nubes SE JUNTAN sobre el eje (lo que
            // hay a su alrededor se espesa en un disco que luego `harukaGameSwirl` hace girar).
            const vec3  ag = normalize(G);
            const vec3  qg = p - G;
            const float dg = length(qg - ag * dot(qg, ag));
            const float gR = clamp(top * 12.0, 300.0, 3000.0);   // un tornado grande no cierra 10 km de cielo
            const float gather = 1.0 - smoothstep(gR * 0.3, gR, dg);
            sky.x = max(sky.x, 0.75 * gather);
            continue;
        }
        const vec3  a  = normalize(G);
        const vec3  q  = p - G;
        const float dH = length(q - a * dot(q, a));      // distancia horizontal al eje
        const float kStormR = 6000.0, kWallR = 1800.0;
        const float storm = 1.0 - smoothstep(kStormR * 0.5, kStormR, dH);
        if (storm <= 0.0) continue;
        const float wall = 1.0 - smoothstep(kWallR * 0.3, kWallR, dH);
        sky.x = max(sky.x, storm);                                    // cielo cerrado
        sky.z = max(sky.z, mix(sky.z, sky.y + 6500.0, storm));        // la torre
        sky.y = mix(sky.y, top * 0.55, wall);                         // la nube de pared
        sky.w = max(sky.w, 0.8 * storm);                              // y descarga
    }
    return sky;
}

// ════════════════════════════════════════════════════════════════════════════════════════════════
// UNA CASCARA DE NUBE, MARCHADA. Se saco a funcion para poder recorrer VARIAS.
//
// ⚠️ WHY: cirrus (8 km) and altocumulus (4 km) are real SHELLS here too — clipped against the scene depth,
// composited on top, crossable and visible from above (a backdrop pass makes them vanish when you climb
// past them and never shows them below you).
// ⚠️ THE STEP BUDGET DOES NOT GROW: it is SHARED. Cumulus is the body and takes most; the two high
// layers are thin veils resolved with few steps.
//
// Las globales evitan una funcion con quince parametros; se fijan una vez en `main`.
vec3  g_ro, g_dir;
vec3  g_wind;
float g_sunUp, g_jit, g_sceneT;
float g_tsum = 0.0;   // Σ distancia·densidad: la distancia MEDIA de la nube, para el aire de en medio
vec3  g_rad  = vec3(0.0);   // RADIANCIA integrada a lo largo del rayo (premultiplicada por la opacidad)

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  LA LUZ DE LA NUBE ES TRANSPORTE, NO UN PROMEDIO.
//
//  Antes: `lit/wsum` (una media de "cuanto Sol ve cada muestra") elegia entre un color de sombra y
//  uno de luz escritos a mano, con la sombra hacia el Sol multiplicada por un 0,25 a ojo y un AO por
//  bultos. Ahora la radiancia se INTEGRA por el rayo: cada muestra aporta
//      dα · albedo · [ E_sol · Σᵢ aⁱ·T_sol(bⁱ)·p(cⁱ·g) + E_cielo·Σᵢ aⁱ·T_cima(bⁱ) ]
//  donde dα es lo que esa muestra añade a la opacidad (Beer-Lambert por segmentos, la misma α que se
//  compone), `T_sol` la transmitancia hacia el Sol MARCHADA por el campo (3 muestras), `p` la fase de
//  Henyey-Greenstein de doble lobulo, y la suma en octavas (a = b = c = 0,5, Hillaire 2016) la
//  aproximacion de dispersion multiple: cada octava es luz que ya se disperso una vez mas, con menos
//  extincion y una fase mas isotropa. El ambiente es la radiancia del cielo (la misma paleta que
//  dibuja el domo), atenuada por la nube que hay encima de la muestra. El color final es la
//  radiancia dividida por α (la composicion espera color sin premultiplicar).
//  Lo que sigue sin ser fisico: la extincion `u_misc.w` es una constante (una nube real varia de
//  0,01 a 0,1/m), el albedo se toma 0,98 y la paleta del cielo no es un modelo de atmosfera.
// ═══════════════════════════════════════════════════════════════════════════════════════════════
const float HARUKA_CLOUD_ALBEDO = 0.98;
/// ⚠️ La luz del Sol ya no es una constante (`HARUKA_CLOUD_SUN_E` = 0,35 "en las unidades del
/// render"): es la del frame. Lo que queda es CONSERVAR LA ENERGIA: una nube gruesa casi no absorbe y
/// devuelve casi toda la luz que recibe (albedo ~0,98 tras muchas dispersiones). Las tres octavas de
/// `harukaMultiScatterSun` con fase isotropa suman 1 + 0,5 + 0,25 = 1,75; normalizar por eso hace que
/// una nube isotropa gruesa refleje su albedo, ni mas ni menos.
const float HARUKA_CLOUD_MS_NORM = 1.0 / 1.75;
const float HARUKA_CLOUD_HG_G   = 0.72;   ///< lobulo delantero (agua en gotas, ~0,7-0,85)
const float HARUKA_CLOUD_HG_B   = -0.30;  ///< lobulo trasero
const float HARUKA_CLOUD_HG_MIX = 0.30;   ///< peso del lobulo trasero

/// Henyey-Greenstein normalizada a 1 para isotropa (multiplicada por 4π).
float harukaHG(float c, float g) {
    const float g2 = g * g;
    return (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * c, 1.0e-4), 1.5);
}
float harukaCloudPhase(float c, float g) {
    return mix(harukaHG(c, g), harukaHG(c, HARUKA_CLOUD_HG_B), HARUKA_CLOUD_HG_MIX);
}
/// Σᵢ aⁱ·exp(−τ·bⁱ)·p(cⁱ·g), tres octavas (a = c = 0,5; b = 0,7).
/// ⚠️ b = 0.7, not Hillaire's 0.5: with 0.5 the third octave is attenuated by τ/4 and, with forward
/// phase nearly aligned with the Sun, a backlit cumulus core returns almost as much light as its edge
/// (flat cream). A real backlit cumulus is dark grey with a thin silver edge.
float harukaMultiScatterSun(float tau, float cosTh) {
    float sum = 0.0, a = 1.0, b = 1.0, c = 1.0;
    for (int i = 0; i < 3; ++i) {
        sum += a * exp(-tau * b) * harukaCloudPhase(cosTh, HARUKA_CLOUD_HG_G * c);
        a *= 0.5; b *= 0.7; c *= 0.5;
    }
    return sum;
}
/// Transmitancia DIFUSA de una losa de albedo ~1 a profundidad optica τ (dos flujos, Meador-Weaver):
/// `1 / (1 + 0,75·(1−g)·τ)`. ⚠️ No es `e^{−τ}`: la luz del cielo entra por toda la superficie y se
/// dispersa muchas veces; con las octavas del haz (`e^{−τ}`, `e^{−τ/2}`...) la panza de un cumulo de
/// 600 m salia al 7 % del cielo — negra en pantalla ("las nubes oscuras", capturas de Andoni). Con
/// dos flujos, τ = 5 → 0,64, que es lo que se mide en una base de cumulo real (0,4-0,7 del cielo).
float harukaDiffuseT(float tau) {
    return 1.0 / (1.0 + 0.75 * (1.0 - HARUKA_CLOUD_HG_G) * max(tau, 0.0));
}
vec2  g_dbgCorr = vec2(1.0, 0.0);   // (dbg & 8192): P_hueco y 1 − e^{−τ_in} de la marcha principal
float g_exhaust = 0.0; // 1 si alguna marcha agoto el presupuesto antes de salir de la losa (diagnostico)

/// The wind drift of a field whose coordinate is `metres x scale`: `g_wind` (u_drift) is in units of the climate's
/// `fscale` (metres x kFieldScale), so a field with another scale gets it in ITS units and every field moves the
/// same METRES: at the cloud-level wind, downwind (harukaCloudField3LOD reads q = p - drift). One vector for all
/// points (CloudPass.cpp: per-point east/north stretched the cloud).
vec3 harukaCloudDriftFor(float scale, float fscale) {
    return g_wind * (scale / fscale);
}

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  UNA SOLA MARCHA POR LA COLUMNA DE AIRE
//
//  ⚠️ AQUI HABIA TRES `harukaMarchShell` (cumulo, altocumulo en 3,4-5,8 km, cirro en 6,8-10 km), cada
//  una con su funcion de densidad y su `mode`. Se veian como lo que eran: tres sabanas a tres cotas
//  ("no deberian de mostrarse nubes por capas"). Ahora hay UNA marcha de la base minima al techo de
//  la atmosfera util (13 km) y en cada punto la nube es la FRACCION que da la columna de aire de ese
//  punto (`lib/cloud_column.glsl`): lo convectivo entre su base (nivel de condensacion sobre el
//  suelo) y su techo, y el vapor en altura donde el aire tiene la temperatura a la que condensa.
//  El ASPECTO sale de la fase (agua/hielo por temperatura), no de "que capa es".
//
//  `HARUKA_CLOUD_MODES` (diagnostico): 1 = lo convectivo · 2 = vapor medio · 4 = vapor alto.
// ═══════════════════════════════════════════════════════════════════════════════════════════════
/// Cierra un SEGMENTO de la marcha (ver la nota "COBERTURA Y DENSIDAD" dentro del bucle): la
/// transmitancia del segmento es `1 − c·(1 − e^{−τ})` con `c` la fraccion de nube del segmento y `τ`
/// la profundidad optica DENTRO de la nube. Con `c = 1` (de cerca) es Beer-Lambert de siempre.
/// Longitud de CORRELACION de la cobertura a lo largo del rayo, en celdas de la fundamental: cada
/// tanto se "sortea" nube nueva. 1 = celdas independientes (cierra el horizonte con un 20 % de
/// cobertura: 0,8^32 = 0,001 en la banda de 0,5-3 grados). El campo es un fbm con warp y su
/// correlacion es mayor que una celda; ver la medida en `rhi_test_main` (6-H).
const float HARUKA_CLOUD_CORR_CELLS = 0.5;
/// …and when the pixel no longer resolves the fundamental (`wFund` → 0: from high up, the fraction regime), 2 cells.
/// ⚠️ 12-12: with the same 0.5 there, a slanted ray from orbit drew a "new cloud" every half cell through the whole
/// slab (~7 draws at 60°) and the union closed: the layer at 50 % seen toward the limb covered 0.63 per pixel where
/// the resolved cloud covers 0.38 (T 0.37 vs 0.62 from 1000 km; bench `CloudCoverByAltitude`) — Andoni: "desde
/// órbita las nubes ocupan lo que no tienen que ocupar". With 2: 0.46 vs 0.38, every T within 0.10, the horizon from
/// the ground unchanged (it is in the resolved regime: 0.530 = 0.530). 4 gains little in the mean and loses contrast.
const float HARUKA_CLOUD_CORR_CELLS_FRAC = 2.0;
/// Transmitancia de la marcha con cobertura CORRELADA, en forma CONTINUA:
///     T = 1 − (1 − P_hueco)·(1 − e^{−τ_in}),   log P_hueco = Σ log(1 − cᵢ)·(sorteosᵢ)
/// donde cada paso aporta `sorteos = ds_h/L + ds_v/H` (una celda horizontal L o el espesor de la
/// capa H en vertical = un sorteo nuevo) y `τ_in` es la profundidad optica DENTRO de la nube.
/// ⚠️ ANTES ERAN SEGMENTOS con frontera cada L (`harukaCloseSeg`): al cerrar cada uno la
/// transmitancia saltaba, y como todos los rayos de una fila entran en la capa a la misma distancia
/// los saltos caian en las mismas distancias → BANDAS RECTAS paralelas al horizonte donde la nube
/// cambiaba de golpe ("se recorta con cortes rectos y parecen mas cerca", Andoni). Sin fronteras no
/// hay bandas; al nadir (ds_h = 0, ds_v = H) es un sorteo: T = 1 − c·(1 − e^{−τ}); de cerca
/// (c = 1) es Beer-Lambert; rasante la union crece con la distancia recorrida.
float harukaCorrT(float logClear, float tauIn)
{
    return 1.0 - (1.0 - exp(logClear)) * (1.0 - exp(-tauIn));
}

/// LAS NUBES QUE ARRASTRA UN TORNADO CONJURADO. Un tornado cuelga de una nube que GIRA: las nubes
/// que tenga encima (hasta `swirlR` del eje) se retuercen alrededor de él, más cerca del eje y cuanto
/// más tiempo lleva vivo. Se hace girando el PUNTO donde se lee el campo (rotación de Rodrigues sobre
/// el eje local): el campo es el mismo, visto desde un marco que da vueltas, así que la nube conserva
/// su forma y se enrolla en espiral. Solo los del JUEGO (los del clima traen su propia tormenta).
vec3 harukaGameSwirl(vec3 p) {
    const int n = int(u_vortexN.x);
    for (int k = 0; k < 4; ++k) {
        if (k >= n) break;
        if (u_vortexEmit[k].w < 0.5) continue;
        const vec3  G   = u_vortexPos[k].xyz - u_planetC.xyz;
        const vec3  a   = normalize(G);
        const vec3  q   = p - G;
        const float h   = dot(q, a);
        const vec3  rv  = q - a * h;
        const float dH  = length(rv);
        const float swirlR = clamp(u_vortexInfo[k].x * 25.0, 600.0, 5000.0);
        if (dH >= swirlR) continue;
        const float age = u_vortexInfo[k].w;
        const float w   = 1.0 - smoothstep(0.0, swirlR, dH);
        // Diferencial (más giro cerca del eje) → espiral; con la edad, más vueltas, hasta un tope.
        const float ang = u_vortexInfo[k].z * (0.5 + 0.45 * min(age, 10.0)) * w * w * 2.2;
        const float c = cos(ang), s = sin(ang);
        const vec3  rr = rv * c + cross(a, rv) * s + a * dot(a, rv) * (1.0 - c);
        p = G + a * h + rr;
    }
    return p;
}

void harukaMarchColumn(float baseA, float topA, float fscale, int steps,
                       inout float optical, inout float lit, inout float wsum)
{
    const float R = u_planetC.w;
    if (topA - baseA <= 1.0) return;
    const int mask = (u_vortexN.w > 0.5) ? int(u_vortexN.w) : 7;

    // Tramo dentro de la cascara [baseA, topA], incluido mirar desde ENCIMA (el orden se invierte).
    float b0, b1, t0, t1;
    const bool hitBase = harukaRaySphere(g_ro, g_dir, R + baseA, b0, b1);
    const bool hitTop  = harukaRaySphere(g_ro, g_dir, R + topA,  t0, t1);
    if (!hitTop) return;
    float tEnter = hitBase ? max(b1, 0.0) : max(t0, 0.0);
    float tExit  = max(t1, 0.0);
    if (hitBase && b0 > 0.0) { tEnter = max(t0, 0.0); tExit = max(b0, 0.0); }
    if (g_sceneT < 1.0e7) tExit = min(tExit, g_sceneT);   // el terreno tapa lo que hay detras
    if (tExit <= tEnter) return;

    const float kNearStep = 50.0, kGrowth = 1.09, kGrowth0 = 0.09;
    float dt = (tExit - tEnter) / float(steps);
    float growth = 1.0;
    if (dt > kNearStep) { dt = kNearStep; growth = kGrowth; }
    // Tope al paso: un tercio de la fundamental del campo convectivo (ver la nota historica en git:
    // sin tope, mirando bajo, la fundamental se muestreaba una vez por paso y salia alias por pixel).
    const float dtMax = (1.0 / (1.3 * fscale)) / 3.0;
    dt = min(dt, dtMax);
    float t = tEnter;                    // el azar va por tramo (ver MUESTREO ESTRATIFICADO)
    // La columna entera desde dentro de ella: el rayo rasante va decenas de km por nube. x6.
    const int budget = steps * 6;
    float fineK = 1.0;
    // La marcha llega SIEMPRE a `tExit`: el paso nunca baja del reparto del presupuesto que queda
    // sobre la distancia que queda (si no, rasante se agotaba a 20-30 km y salia una recta en el
    // horizonte: 8 % de los pixeles, medido en rojo con dbg 64). Y mas alla de 4 L de perspectiva
    // aerea (transmitancia 1,8 %) no se marcha.
    if (u_aerial.x > 1.0e-7) tExit = min(tExit, tEnter + 4.0 / u_aerial.x);
    // Escalas del vapor en altura (el campo de capa, banda limitada): ~1,6 km de rasgo.
    const float fscaleA = 1.0 / 1600.0;
    // THE WIND DRIFT, in each field's units (see harukaCloudDriftFor). EVERY noise of the cloud is read at its
    // coordinate MINUS its drift: body, warp, detail, top and base bumps, the cell that moves the base, the
    // temperature cell. One left fixed to the ground and the cloud slid over it (bumps that stay, a base
    // that changes height under a moving cloud).
    const vec3  wvF = g_wind;                                                   // metres * fscale
    const vec3  wvC = harukaCloudDriftFor(fscale * HARUKA_CLOUD_HORIZ_SCALE, fscale);   // cumulus pfC
    const vec3  wvA = harukaCloudDriftFor(fscaleA, fscale);                      // layers pf
    const float finoC = (1.0 / (fscale * 11.4)) * 0.6;              // detalle del cumulo (~75 m)
    const float finoA = (1.0 / (fscaleA * 1.3 * 2.0)) / 5.0;         // un quinto de la 2a octava del vapor
    // El SEGMENTO de cobertura correlada (ver "COBERTURA Y DENSIDAD" abajo): τ dentro de la nube,
    // fraccion de nube y camino HORIZONTAL recorrido desde que se abrio.
    float logClear = 0.0, tauIn = 0.0;   // ver `harukaCorrT`
    float fracMaxC = 0.0, fracMaxA = 0.0;  // the widest fraction seen in each layer (nested vertical draws)
    float opticalOld = 0.0;              // (dbg & 1024): el modelo viejo por paso, como contraprueba
    int i = 0;
    for (; i < budget && t < tExit; ++i) {
        const float stepMin = (tExit - t) / float(budget - i);
        float stepNow = max(dt, stepMin);
        const float kPixelRad = g_pixRad;
        // El INICIO del tramo: aqui se lee el clima y se decide el paso. El punto donde se evalua el
        // CAMPO es otro (`p`, mas abajo): un sitio aleatorio por pixel dentro del tramo.
        const vec3  p0   = g_ro + g_dir * t;
        const float alt0 = length(p0) - R;

        // EL CLIMA DE ESTE PUNTO: la columna de aire de su texel.
        vec4 sky = harukaStormImprint(skyAtDir(p0), p0);        // x cobertura · y base · z techo · w lluvia
        // LA ORGANIZACIÓN MESOESCALAR (`World/CloudMeso.h`): las células de 10-80 km en que se organiza la convección
        // redistribuyen la cobertura del clima (misma media). Con la deriva del campo (metros = wvF / fscale), y con la
        // huella del píxel como LOD. Sin ella el planeta desde órbita eran palomitas uniformes ("puntos aleatorios").
        const int modesM = (u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0;
        // Solo donde puede haber cúmulo: la losa posible (base − 300 m … base + 2·espesor + el desflecado), con margen
        // para los bultos de la base. Fuera de ella `fracC` es 0 diga lo que diga la cobertura, y la mayoría de los
        // pasos de un rayo están fuera (medido: calcularla en todos costaba +1,3 ms a 1080p).
        const float coverW = sky.x;   // la cobertura del CLIMA, antes de las células: decide la FORMA (la torre)
        if ((modesM & 16384) == 0 && sky.x > 0.0 && (mask & 1) != 0 &&
            alt0 > sky.y - 300.0 && alt0 < sky.y + 2.0 * max(sky.z - sky.y, HARUKA_CLOUD_MIN_THICK_M * 0.8) + 700.0)
            sky.x = harukaCloudMesoCover(u_mesoTex, sky.x, sky.w, sky.z - sky.y, p0 - wvF / fscale, t * kPixelRad);
        // EL TAMAÑO DEL CÚMULO por su espesor convectivo (×1, ×2, ×4; `harukaCloudField3Scaled`). `cs` = la escala
        // efectiva para lo que acompaña al campo (bultos, anchura de celda, sombras).
        const float csL  = ((modesM & 32768) == 0) ? harukaCloudScaleLog2(sky.z - sky.y) : 0.0;
        const float csK0 = floor(csL);
        const float csW  = smoothstep(0.46, 0.54, csL - csK0);   // ESTRECHO: en el fundido se evalúan dos campos
        const float cs   = exp2(-(csK0 + csW));
        const vec4 hi  = skyHiAtDir(p0);                        // x vapor alto · y vapor medio · z humedad · w T al nivel del mar

        // ── LO CONVECTIVO: cada cumulo con su base y su desarrollo ───────────────────────────
        // Un ruido a escala de CELDA (unas pocas nubes) mueve la base ±100 m y el desarrollo x0,7-2:
        // la base de un cielo es comun (es una cota) pero varia algo; el desarrollo no lo es nada.
        const float cv = harukaCloudVNoise3((p0 * fscale - wvF) * 0.31 + vec3(7.1, 3.3, 9.7));
        // LA BASE NO ES UN PLANO. El nivel de condensacion es una cota, pero la base de un cumulo
        // tiene bultos de 100-200 m y cuelga mas bajo su nucleo (mas gotas, mas peso, la corriente
        // ascendente se hace notar): con `base = LCL` exacta se veia una lamina desde abajo
        // (Andoni, dos veces). Ondula con el mismo campo de bultos que la cima (a otra escala) y
        // con la celda (`cv`); el domo/erosion siguen dando el borde.
        const vec3  pfB  = harukaCloudSquashedPos(p0, R, alt0, fscale) - wvC;   // (ver la nota en cloud_volume.glsl)
        const float bumpsB = harukaCloudTopBumps(pfB * 0.6 + vec3(2.7, 5.1, 8.3),                   // ~440 m, with LOD
                                                 t * kPixelRad * fscale * HARUKA_CLOUD_HORIZ_SCALE * 0.6);
        const float lBase = sky.y + (cv - 0.5) * 200.0 - (bumpsB - 1.0) * 120.0;   // bultos de ±50 m: la base de un cumulo es CASI plana
        // ⚠️ El DESARROLLO ya no es un ruido por celda (x0,7-2 con `cv²`): "hay nubes grandes que
        // salen planas" — una nube grande cruza varias celdas y la celda con x0,7 le ponia el techo
        // a 0,7 de la losa hiciera lo que hiciera su nucleo. La losa marchada es el doble del espesor
        // convectivo del clima (el maximo que puede subir) y la ALTURA la decide la nube: el domo
        // (`harukaCloudDensity`) sube con la fuerza y con el exceso del nucleo (`harukaCloudTowerMul`).
        const float lTop  = min(lBase + max((sky.z - sky.y) * 2.0, HARUKA_CLOUD_MIN_THICK_M * 1.6), topA);
        const float fracC = ((mask & 1) != 0) ? harukaColConvective(sky.x, lBase, lTop, alt0) : 0.0;

        // ── EL VAPOR EN ALTURA: condensa a su temperatura ────────────────────────────────────
        // La temperatura del punto lleva una perturbacion de celda (±3 °C a ~6 km): asi la cota a
        // la que condensa ondula, cada nube a su altura, sin bandas planas.
        const float tCell = (harukaCloudVNoise3((p0 * fscaleA - wvA) * 0.19 + vec3(51.0, 13.0, 27.0)) - 0.5) * 6.0;
        const float tC    = harukaColAirTempC(hi.w, alt0) + tCell;
        // EL VAPOR EN ALTURA ES EL DEL CLIMA y nada más (`World/CloudColumn.h`: medio y alto salen de
        // los frentes). Se lo come la convección profunda. ⚠️ Aquí había "borreguillos de buen tiempo"
        // y "jirones sueltos": ruido PROPIO del pase (escalas de 150 y 400 km) que ponía vapor donde
        // el clima no ponía nada — un velo gris por todo el cielo (Andoni, 18-10: "el fog suelto es el
        // que hace que se vea mal"; y "el clima decide; si se quiere cambiar, se cambia el clima").
        const float vaporMid = ((mask & 2) != 0) ? hi.y * (1.0 - smoothstep(3500.0, 6000.0, sky.z - sky.y)) : 0.0;
        // Vapor alto: la antesala del frente (clima) y el YUNQUE, la cima de la tormenta que se
        // desparrama — va con la lluvia del clima (`sky.w`).
        const float vaporHigh = ((mask & 4) != 0) ? max(hi.x, smoothstep(0.30, 0.75, sky.w) * 0.85) : 0.0;
        const float fracA = harukaColAloft(vaporMid, vaporHigh, tC);

        const bool convective = fracC >= fracA;
        const float coverP = clamp(convective ? fracC : fracA, 0.0, 1.0);
        // La marcha entera a saltos donde no hay nube posible, fino donde la hay.
        const float lThick = convective ? (lTop - lBase) : 900.0;
        const float finoM  = convective ? finoC : finoA;
        const float refK = (((u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0) & 32) != 0 ? 0.25 : 1.0;
        stepNow = min(dt, max(max(min(lThick / 4.0, finoM), 20.0), t * kPixelRad * 2.0) * refK) * fineK;
        stepNow = max(stepNow, stepMin);
        if (convective) stepNow = min(stepNow, max(t * 0.06, 6.0) * refK * fineK);   // de cerca, proporcional
        stepNow = max(stepNow, max(4.0, stepMin));
        // ── MUESTREO ESTRATIFICADO: el punto evaluado cae en un sitio ALEATORIO del tramo ────────
        // Antes el campo se evaluaba en el INICIO del tramo y el unico azar era el arranque
        // (`tEnter + jit·dt`, con dt = 50 m). Lejos, el paso es de 100-500 m y una funcion suave de t:
        // dos pixeles vecinos muestrean a las mismas t ± 50 m, o sea los MISMOS planos. Con la marcha
        // anclada en la camara (la banda es la columna entera, desde la base minima del planeta), la
        // altura de cada plano respecto a la capa cambia con la elevacion del pixel y una capa de
        // 600 m vista rasante se lee como BANDAS ("las nubes se ven con rayas horizontales", Andoni,
        // 20-09; con RESDIV=1, MODES=1 y 24/64 pasos igual, y sin ellas con HARUKA_CLOUD_COVER, cuya
        // banda arranca en la BASE de la capa y ancla los planos a ella). Muestrear en `t + jit·paso`
        // rompe la coherencia entre pixeles: la misma integral (el tramo es el mismo), sin planos.
        const float tSeg = t;
        t += stepNow;
        dt = min(dt * growth, dtMax);
        const vec3  p   = g_ro + g_dir * min(tSeg + g_jit * stepNow, tExit);   // nunca tras el terreno (tExit)
        const vec3  pS  = harukaGameSwirl(p);   // el campo, visto desde el marco que gira con un tornado conjurado
        const float alt = length(p) - R;
        const vec3  upS = p / (R + alt);
        // Camino HORIZONTAL de este paso (respecto a la vertical local): es lo que decorrelaciona la
        // cobertura. Un rayo vertical no avanza en horizontal y ve UNA columna; uno rasante cruza
        // una celda nueva cada `widthM`. Se acumula tambien en aire limpio: un hueco cierra el segmento.
        const float cosV  = dot(g_dir, upS);
        const float stepH = stepNow * sqrt(max(1.0 - cosV * cosV, 0.0));
        const float stepV = stepNow * abs(cosV);

        const int dbg = (u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0;
        if ((dbg & 8) != 0) {   // DIAGNOSTICO: pintar la FRACCION, sin campo
            if (coverP > 0.01) { lit += coverP; wsum += 1.0; g_tsum += t; optical += 0.2 * coverP; }
            continue;
        }
        if (coverP <= 0.01) continue;

        // ── EL CAMPO 3D REPARTE LA FRACCION EN NUBES ─────────────────────────────────────────
        const float lo = harukaCloudThreshold(coverP, convective ? HARUKA_CLOUD_SIGMA_CUMULO : HARUKA_CLOUD_SIGMA_CAPA);
        // ⚠️ LA TORRE SE MIDE CONTRA EL RÉGIMEN DEL CLIMA, no contra la cobertura local de las células. En la pared de
        // una célula abierta la cobertura local sube a ~1: `lo` baja a ~0,09, todo el campo excede el umbral en ~0,28,
        // la fuerza y la torre saturan y todas las columnas tocan el MISMO techo — una meseta (`CloudFlatTop`: 61 %).
        // Una pared real son cúmulos apiñados de alturas distintas. Las células deciden DÓNDE y CUÁNTA nube (presencia
        // y opacidad con `lo`: la media y la transmitancia no cambian); la altura de cada torre, el exceso del campo
        // sobre el umbral de la cobertura del clima. Sin células `loT == lo`: idéntico a antes.
        const float loT = (convective && coverW != sky.x)
                        ? harukaCloudThreshold(harukaColConvective(coverW, lBase, lTop, alt0), HARUKA_CLOUD_SIGMA_CUMULO) : lo;
        // Huella de ESTA muestra para el LOD: el pixel a esta distancia y el paso NOMINAL (continuo
        // en t; con `stepNow`, que salta, el campo cambiaba de golpe donde el paso cambiaba).
        const float fpPix = t * kPixelRad;
        float fpNom = min(min(kNearStep + kGrowth0 * (t - tEnter), dtMax),
                          max(max(min(lThick / 4.0, finoM), 20.0), t * kPixelRad * 2.0));
        if (convective) fpNom = min(fpNom, max(t * 0.06, 6.0));
        const float fpM   = max(fpNom, fpPix);
        float sN, dens;
        float sNd = 0.0;      // la fuerza con la que se DIBUJA (dentro de la parte nublada)
        float wFund = 1.0;    // 1 = el pixel resuelve la fundamental; 0 = orbita (sN es la fraccion)
        const float ice = harukaColIce(tC);
        float ext = u_misc.w;
        if (convective) {
            const vec3  pf  = pS * fscale - wvF;   // field-fixed (drifted), like pfC
            const float fp0U = fpPix * fscale, fpU = fpM * fscale;
            const vec3  pfC = harukaCloudSquashedPos(pS, R, alt, fscale) - wvC;   // drift already in: field gets 0
            const float fieldC = harukaCloudField3Scaled(pfC, fp0U * HARUKA_CLOUD_HORIZ_SCALE, fpU * HARUKA_CLOUD_HORIZ_SCALE, csK0, csL - csK0);
            const float sNraw = harukaCloudStrengthCumulo(fieldC, lo);
            // Lo que el LOD se ha llevado del campo: con ello, la FRACCION LOCAL de nube de esta
            // muestra y la fuerza media dentro de ella (ver `harukaCloudLocalFraction`). De cerca
            // (nada filtrado) es la fuerza de siempre; desde orbita, la probabilidad local.
            // ⚠️ `sSub` va con la huella de la MUESTRA (pixel Y paso): el campo se filtra con las dos
            // y la fraccion tiene que describir el MISMO campo. Se probo con el pixel solo, para que
            // el paso no apagara la forma en los rayos rasantes: el grano del nivel medio sube de 6 a
            // 12 % y su presencia cae de 32 a 15 % (el campo filtrado por el paso casi no cruza el
            // umbral). Medido y descartado: el manchurron lejano no se arregla por aqui.
            const float sSub = HARUKA_CLOUD_SIGMA_CUMULO * harukaCloudLodSigmaFrac(fp0U * cs * 1.3 * HARUKA_CLOUD_HORIZ_SCALE, fpU * cs * 1.3 * HARUKA_CLOUD_HORIZ_SCALE, 4);
            wFund = 1.0 - smoothstep(0.10, 0.50, sSub / HARUKA_CLOUD_SIGMA_CUMULO);
            float towerEx = fieldC - loT;   // what raises THIS cloud's top (see harukaCloudTowerMul and `loT`)
            if (wFund >= 1.0) { sN = sNraw; sNd = sNraw; }
            else {
                // The fraction AT THIS HEIGHT: the cells under the footprint tall enough to reach it (towers
                // above, the whole cover at the base), and their mean strength (see harukaCloudFieldToReach).
                const float fH  = (alt - lBase) / max(lThick, 1.0);
                // Only as much as the footprint has LOST the fundamental: near, the towers are still in the field
                // itself and raising the threshold again made them twice (grain at 25°: 39 → 60 %).
                // The FRACTION counts only the solid cells (the weak rims are translucent); the STRENGTH it is drawn
                // with is that of every cell reaching this height (the solid floor there made near clouds denser).
                const float minTopH = HARUKA_CLOUD_MIN_THICK_M / lThick;
                const float loS = mix(harukaCloudFieldToReach(fH, lo, minTopH, HARUKA_CLOUD_SOLID_STRENGTH, loT), lo, wFund);
                const float loR = mix(harukaCloudFieldToReach(fH, lo, minTopH, 0.0, loT), lo, wFund);
                const float lfS = harukaCloudLocalFraction(fieldC, loS, sSub).x;
                const float lfR = harukaCloudLocalFraction(fieldC, loR, sSub).y;
                sN  = mix(lfS, sNraw, wFund);
                sNd = mix(harukaCloudStrengthCumulo(lfR, lo), sNraw, wFund);
                towerEx = mix(lfR - loT, fieldC - loT, wFund);
            }
            if ((dbg & 1024) != 0) {   // el modelo viejo (contraprueba): la cobertura MEDIA del texel
                const float wOld = 1.0 - smoothstep(HARUKA_CLOUD_LOD0_LO, HARUKA_CLOUD_LOD0_HI, fp0U * 1.3);
                sN = mix(coverP, sNraw, wOld); sNd = sN;
            }
            if (sN <= 0.0) { fineK = min(fineK * 1.6, 1.0); continue; }
            const float f = (alt - lBase) / max(lThick, 1.0);
            // Bultos (coliflor) por la TORRE del nucleo (ver harukaCloudTowerMul): la nube grande sube.
            const float bumps = harukaCloudTopBumps(pfC * cs, fpU * cs * HARUKA_CLOUD_HORIZ_SCALE) * harukaCloudTowerMul(towerEx);
            dens = harukaCloudDensity(sNd, f, pf * 11.4, HARUKA_CLOUD_MIN_THICK_M / lThick, 1.0 / (fscale * 11.4), fpM, bumps);
            // (el AO por bultos y el sombreado por pendiente hacia el Sol se fueron: la cara al Sol y
            // la panza salen ahora de la transmitancia MARCHADA hacia el Sol, ver `g_rad`)
        } else {
            const vec3  pf  = pS * fscaleA - wvA;   // field-fixed (drifted): the layer field and its cells
            const float fp0U = fpPix * fscaleA, fpU = fpM * fscaleA;
            const float fieldL = harukaCloudFieldLayer(pf, vec3(0.0), fp0U, fpU);
            const float sNraw = harukaCloudStrength(fieldL, lo);
            // (el campo de capa devuelve estadisticas de 2 octavas; la sigma sub-huella va con ellas)
            const float sSub = HARUKA_CLOUD_SIGMA_CAPA * harukaCloudLodSigmaFrac(fp0U * 1.3, fpU * 1.3, 2);
            wFund = 1.0 - smoothstep(0.10, 0.50, sSub / HARUKA_CLOUD_SIGMA_CAPA);
            if (wFund >= 1.0) { sN = sNraw; sNd = sNraw; }
            else {
                const vec2 lf = harukaCloudLocalFraction(fieldL, lo, sSub);
                sN  = mix(lf.x, sNraw, wFund);
                sNd = mix(harukaCloudStrength(lf.y, lo), sNraw, wFund);
            }
            if ((dbg & 1024) != 0) {
                const float wOld = 1.0 - smoothstep(HARUKA_CLOUD_LOD0_LO, HARUKA_CLOUD_LOD0_HI, fp0U * 1.3);
                sN = mix(coverP, sNraw, wOld); sNd = sN;
            }
            if (sN <= 0.0) { fineK = min(fineK * 1.6, 1.0); continue; }
            // Agua: celdas con textura (el altocumulo). Hielo: velo fibroso peinado por el viento
            // de altura (el cirro). Entre medias, mezcla. La fase la decide la temperatura.
            const vec3 dn = upS;
            const float lonM = atan(dn.z, dn.x) * R, latM = asin(clamp(dn.y, -1.0, 1.0)) * R;
            const vec2 wz = vec2(lonM, latM) * 2.5e-5;
            const float along  = lonM + 20000.0 * (harukaCloudVNoise3(vec3(wz, 2.0)) - 0.5) * 2.0;
            const float across = latM + 20000.0 * (harukaCloudVNoise3(vec3(wz, 8.0)) - 0.5) * 2.0;
            // El ALTOCÚMULO son CÉLULAS: cuerpo con borde (la fuerza endurecida) y cielo entre ellas.
            // ⚠️ Con la densidad de capa a secas (0,45-1,2 según textura) y extinción 0,8 era una gasa
            // gris continua: donde el clima ponía vapor medio, el cielo entero salía con NIEBLA
            // (Andoni, 18-10: "el fog suelto es el que hace que se vea mal").
            const float dWater = harukaLayerDensity(sNd, 0.0, 1.0, pf * 11.4) * smoothstep(0.15, 0.45, sNd);
            const float dIce   = harukaCirrusDensity(sNd, 0.0, 1.0, along, across, fpPix);
            // La campana en temperatura es el perfil vertical (normalizada: el vapor ya entro en el umbral).
            const float shapeA = fracA / max(max(vaporMid, vaporHigh), 1.0e-3);
            dens = mix(dWater, dIce, ice) * shapeA;
            ext *= mix(2.4, 0.22, ice);               // célula de agua opaca · el hielo extingue mucho menos: velo
        }
        fineK = (dens > 0.0) ? 0.4 : min(fineK * 1.6, 1.0);
        if (dens <= 0.0) continue;
        const float widthM = 1.0 / (convective ? fscale * cs : fscaleA);   // la fundamental del campo (m), a su escala

        // ── COBERTURA Y DENSIDAD NO SON LO MISMO EN UN PASO GRUESO ──────────────────────────
        // La transmitancia de una muestra que la nube llena en una fraccion `c` es 1 − c·(1 − e^{−τ}).
        // ⚠️ SOLO CUANDO EL PASO ES GRUESO. `sN` es una FUERZA (cuanto pasa el campo del umbral), y
        // tratarla siempre como "fraccion de la muestra con nube" topaba el alfa de una nube floja
        // en `sN` a cualquier distancia: con sN 0,3 la nube nunca pasaba de 30 % de opacidad, y como
        // la cima de una nube floja es la parte mas debil, de lado se veia solo la base: una TORTA
        // translucida ("hay nubes grandes que salen planas"; medido en el banco de siluetas: de lado,
        // desde la base, solo una raya de 160 m). Un cumulo real es opaco a los 300 m. De cerca (la
        // huella de la muestra por debajo de 1/16 de la fundamental) la nube llena la muestra:
        // Beer-Lambert de siempre. Lejos, cuando la muestra abarca nube y aire, vuelve la fraccion.
        // ⚠️ Y LA FRACCION NO ES INDEPENDIENTE PASO A PASO. Aplicarla por paso (`Π(1 − c·a_i)`)
        // trata cada paso como una nube distinta: con 10 pasos a traves de una capa al 30 % la
        // transmitancia salia 0,7^10 = 0,03 — desde orbita, y desde cualquier sitio alto, una capa
        // ROTA se veia como una sabana blanca ("en orbita esta todo en blanco"; "las nubes tapan el
        // mar"). Un cumulo es una COLUMNA: un rayo vertical ve la misma celda de arriba abajo y su
        // transmitancia es `1 − c·(1 − e^{−τ})` ENTERA (0,7 con c = 0,3). Solo al avanzar una celda
        // en horizontal (`1/fscale`) el rayo sortea una nube nueva — y rasante, con muchas celdas, la
        // union tiende a 1, que es lo que se ve de verdad al mirar una capa rota al horizonte.
        // Asi que la fraccion y la τ interna se acumulan por SEGMENTO (`harukaCloseSeg`).
        const float wCoarse = smoothstep(widthM / 16.0, widthM / 4.0, fpM);
        const float frac  = mix(1.0, clamp(sN, 0.0, 1.0), wCoarse);
        // Con la fundamental resuelta, `dens` lleva la fuerza `sN` de ESTE punto y se normaliza por la
        // fraccion; sin ella (orbita) `dens` ya es la de la parte nublada (`sNd`) y no se divide.
        const float inner = dens / max(((dbg & 1024) != 0) ? frac : mix(1.0, frac, wFund), 1.0e-3);
        // Lo que esta muestra AÑADE a la opacidad: la transmitancia correlada antes y despues.
        const float Tb = harukaCorrT(logClear, tauIn);
        // Sorteos: uno por cada L de avance horizontal, y en VERTICAL las columnas van ANIDADAS (las torres
        // dentro de las bases): bajando o subiendo por la capa solo se sortea lo que la fraccion CRECE sobre la
        // mayor ya vista. Con la fraccion constante es UN sorteo al entrar (al nadir T = 1 − c·(1 − e^{−τ})).
        const float logOpen = log(max(1.0 - frac, 1.0e-4));
        const float corrCells = mix(HARUKA_CLOUD_CORR_CELLS_FRAC, HARUKA_CLOUD_CORR_CELLS, wFund);
        logClear += logOpen * (stepH / (corrCells / (fscale * (convective ? cs : 1.0))));
        float fracMax = convective ? fracMaxC : fracMaxA;
        if (frac > fracMax) {
            logClear += logOpen - log(max(1.0 - fracMax, 1.0e-4));
            fracMax = frac;
            if (convective) fracMaxC = fracMax; else fracMaxA = fracMax;
        }
        tauIn    += inner * stepNow * ext;
        float Ta = harukaCorrT(logClear, tauIn);
        // (dbg & 1024): EL MODELO VIEJO, como contraprueba del banco — cada paso su propia nube.
        if ((dbg & 1024) != 0) {
            opticalOld += -log(max(1.0 - frac * (1.0 - exp(-inner * stepNow * ext)), 1.0e-4));
            Ta = exp(-opticalOld);
        }
        const float dAlpha = max(Tb - Ta, 0.0);
        optical = ((dbg & 1024) != 0) ? opticalOld : -log(max(Ta, 1.0e-4));

        // ── TRANSMITANCIA HACIA EL SOL: marchada por el campo, no estimada ───────────────────
        // Tres muestras hacia el Sol dentro de la banda de esta nube, con el campo a huella gruesa
        // (1-2 octavas: la forma, no la erosion). Es lo que pone la cara al Sol clara y la panza en
        // sombra por la NUBE QUE HAY ENTRE MEDIAS, en vez de por la pendiente de un ruido.
        const float localTopM = convective ? (lBase + lThick * mix(HARUKA_CLOUD_MINTOP, 1.0, sNd)) : (alt + 300.0);
        float tauSun = 0.0;
        {
            // Hasta DOS longitudes de onda del campo: con el Sol bajo el camino por la nube es largo, y
            // topado en una sola se contaba menos nube de la que hay entre la muestra y el Sol.
            const float span = clamp(max(localTopM - alt, 30.0) / g_sunUp, 60.0, 2.0 * widthM);
            const float ds   = span / 3.0;
            for (int k = 1; k <= 3; ++k) {
                const vec3  q    = p + u_sun.xyz * (ds * (float(k) - 0.5));
                const float altQ = length(q) - R;
                float dq;
                if (convective) {
                    const float fq = harukaColConvective(sky.x, lBase, lTop, altQ);
                    if (fq <= 0.0) continue;
                    const vec3  pq  = harukaCloudSquashedPos(q, R, altQ, fscale) - wvC;
                    // ⚠️ CON EL MISMO DETALLE QUE LA MUESTRA QUE SE VE, no con la huella del tramo hacia
                    // el Sol (~1 km): ese LOD fundía las octavas a su media y, con poca cobertura, el
                    // umbral queda muy por encima de la media — las muestras hacia el Sol NUNCA
                    // encontraban nube, τ_sol ≈ 0, y la nube a contraluz recibía el Sol entero: crema
                    // brillante y plana (medido con dbg 2048/4096: solo-Sol = crema, solo-cielo = gris).
                    const float fpq = fpM * fscale * HARUKA_CLOUD_HORIZ_SCALE;
                    const float fieldQ = harukaCloudField3Scaled(pq, fpPix * fscale * HARUKA_CLOUD_HORIZ_SCALE, fpq, csK0, csL - csK0);
                    const float sq  = harukaCloudStrengthCumulo(fieldQ, lo);
                    const float fh  = (altQ - lBase) / max(lThick, 1.0);
                    // Con los bultos de la cima: es lo que pone en sombra el flanco que NO mira al Sol
                    // (sin ellos la nube marchada hacia el Sol es lisa y las dos caras salen iguales).
                    const float bq  = harukaCloudTopBumps(pq * cs, fpq * cs) * harukaCloudTowerMul(fieldQ - loT);
                    dq = harukaCloudDensity(sq, fh, (q * fscale - wvF) * 11.4, HARUKA_CLOUD_MIN_THICK_M / lThick, 1.0 / (fscale * 11.4), ds, bq);
                } else {
                    dq = dens;   // el velo: se toma homogeneo en su banda (es fino y translucido)
                }
                tauSun += dq * ds * ext;
            }
            // LA SOMBRA DE LAS NUBES VECINAS: tres muestras más LEJOS hacia el Sol (2, 4 y 8 veces el
            // tramo, hasta ~20 km). ⚠️ Con solo el tramo de la propia nube (≤ 2 longitudes de onda) un
            // cúmulo alto entre la muestra y el Sol no le hacía sombra: con el Sol bajo, las torres no
            // se sombreaban entre sí ("la luz entre cúmulos verticales no produce sombra?"). Cada una
            // vale por su segmento (span, 2·span, 4·span), con el mismo detalle que la muestra que se ve.
            if (convective) {
                float dFar = span, seg = span;
                for (int k = 0; k < 3; ++k) {
                    dFar += seg;
                    const vec3  q    = p + u_sun.xyz * dFar;
                    const float altQ = length(q) - R;
                    if (altQ > lTop + 200.0) break;   // por encima de la capa: ya no hay quien tape
                    const float fq = harukaColConvective(sky.x, lBase, lTop, altQ);
                    if (fq > 0.0) {
                        const vec3  pq  = harukaCloudSquashedPos(q, R, altQ, fscale) - wvC;
                        const float fpq = fpM * fscale * HARUKA_CLOUD_HORIZ_SCALE;
                        const float fieldQ = harukaCloudField3Scaled(pq, fpPix * fscale * HARUKA_CLOUD_HORIZ_SCALE, fpq, csK0, csL - csK0);
                        const float sq  = harukaCloudStrengthCumulo(fieldQ, lo);
                        const float fh  = (altQ - lBase) / max(lThick, 1.0);
                        const float bq  = harukaCloudTopBumps(pq * cs, fpq * cs) * harukaCloudTowerMul(fieldQ - loT);
                        tauSun += harukaCloudDensity(sq, fh, (q * fscale - wvF) * 11.4, HARUKA_CLOUD_MIN_THICK_M / lThick, 1.0 / (fscale * 11.4), ds, bq) * seg * ext;
                    }
                    seg *= 2.0;
                }
            }
        }
        const float cosTh = dot(g_dir, u_sun.xyz);
        // EL SOL QUE LE LLEGA A ESTA MUESTRA, por fisica: la irradiancia en lo alto de la atmosfera
        // por el aire que hay ENCIMA de la nube (no el del suelo). Por eso al atardecer la nube sigue
        // encendida en naranja cuando el suelo ya esta en sombra. ⚠️ Aqui habia un color de objeto
        // por `0,35` y por un factor de dia `mix(0,02, 1, dia)`. Lo unico que se fija es la
        // NORMALIZACION de las octavas (`HARUKA_CLOUD_MS_NORM`): ver su nota.
        const vec3  sunE  = uSkySunE.rgb * harukaAtmoTransmittanceToSpace(p, uSkySunDir.xyz, R, 3) * HARUKA_CLOUD_MS_NORM;
        // Ambiente: el cielo por encima y por los lados, atenuado por la nube que queda hasta la cima
        // y hasta el borde; y el suelo por debajo. La luz del cielo de ESTE frame (`SkyLight`), no una
        // paleta: de noche no hay, al atardecer es naranja.
        const float tauTop = max(localTopM - alt, 0.0) * ext * inner;
        const float fH     = convective ? clamp((alt - lBase) / max(lThick, 1.0), 0.0, 1.0) : 0.5;
        // El cielo EN ESTA MUESTRA (su Sol local, su altura), no el del ojo: ver `harukaSkyAt`.
        const float hS     = max(alt, 0.0);
        const vec2  fS     = harukaSkyCoords(upS);   // el Sol y la Luna sobre el horizonte de la muestra, una vez
        const vec3  skyZ   = harukaSkyAtF(1, fS, hS) + uSkyFlash.rgb   // la Luna directa entra por arriba, como antes
                           + harukaSkyLutF(3, fS.y, hS) * uSkyMoonE.rgb * max(dot(upS, uSkyMoonDir.xyz), 0.0);
        const vec3  skyH   = harukaSkyAtF(2, fS, hS);
        const vec3  groundS = 0.2 * (harukaSkyDirectUpAtF(upS, fS, 0.0) + harukaSkyAtF(0, fS, 0.0));   // el suelo bajo ella
        // Cielo por arriba a traves de la nube que queda hasta la cima (difusa), horizonte por los
        // lados (a traves de media anchura de nube) y suelo por abajo (albedo ~0,2, a traves de la
        // nube que queda hasta la base).
        const float tauBot = convective ? max(alt - lBase, 0.0) * ext * inner : 150.0 * ext * inner;
        const float tauSide = 0.5 * widthM * ext * inner * 0.5;
        const vec3  amb    = skyZ * 0.5 * harukaDiffuseT(tauTop)
                           + skyH * 0.5 * harukaDiffuseT(tauSide)
                           + groundS * harukaDiffuseT(tauBot);
        const float dark   = mix(1.0, 0.55, clamp(sky.w, 0.0, 1.0));   // la tormenta: mas agua = mas extincion, menos luz
        // (dbg & 2048): sin AMBIENTE, solo el Sol · (dbg & 4096): sin Sol, solo el ambiente — para ver
        // de cuál de los dos sale el brillo de una nube (a contraluz salía entera en crema).
        const float kSun = ((dbg & 4096) != 0) ? 0.0 : 1.0, kAmb = ((dbg & 2048) != 0) ? 0.0 : 1.0;
        const vec3  L      = HARUKA_CLOUD_ALBEDO * (kSun * sunE * harukaMultiScatterSun(tauSun, cosTh) + kAmb * amb) * dark;
        g_rad  += dAlpha * L;
        lit    += dAlpha;          // (diagnostico: la opacidad repartida)
        wsum   += dens;
        g_tsum += t * dens;
        if (optical > 4.0) return;
    }
    if (i >= budget && t < tExit) g_exhaust = 1.0;
    g_dbgCorr = vec2(exp(logClear), 1.0 - exp(-tauIn));
}

/// ── EL EMBUDO ──────────────────────────────────────────────────────────────────────────────────
///
/// Un tornado se VE porque el aire que gira condensa: la presión cae en el núcleo y el vapor se hace
/// nube. Así que el embudo es nube, se marcha con las mismas cuentas y se compone en el mismo pase.
/// Su forma sale de la física que ya está en `WeatherSystem::vortexWindAt`: estrecho abajo (donde
/// la succión es fuerte y la presión más baja) y abierto arriba, hasta fundirse con la base de la
/// nube madre. Y en la base del suelo, lo que levanta: polvo (tornado) o agua (tromba).
///
/// ⚠️ ES UNA REGIÓN APARTE de las cáscaras: vive ENTRE el suelo y la base de la nube, donde
/// `harukaMarchShell` no pisa nunca. Por eso tiene su propio marchado y su propio recinto.
void harukaMarchFunnels(inout float optical, inout float lit, inout float wsum, inout float dust, inout float manga,
                        inout vec3 glow, inout float glowW)
{
    const int n = int(u_vortexN.x);
    const float time = u_vortexN.y;
    for (int k = 0; k < 4; ++k) {
        if (k >= n) break;
        const vec3  G    = u_vortexPos[k].xyz - u_planetC.xyz;  // suelo del eje, respecto al CENTRO
        const float core = u_vortexPos[k].w;
        const float top  = u_vortexInfo[k].x;
        const float wind = u_vortexInfo[k].y;
        const float spin = u_vortexInfo[k].z;
        const float water = (u_vortexEmit[k].w > 0.5) ? 0.0 : u_vortexInfo[k].w;   // (del juego: w es la edad)
        if (core <= 0.0 || top <= 1.0 || wind <= 0.0) continue;
        // DEL JUEGO (un tornado conjurado): la misma manga, pero a escala de METROS y EMITIENDO su
        // color (fuego, rayo…) en vez de ser nube oscura. Los números del clima están ajustados a
        // núcleos de 60-120 m; aquí todo lo que era una constante en metros pasa a ir por el núcleo.
        const bool  game = u_vortexEmit[k].w > 0.5;
        const vec3  emitC = u_vortexEmit[k].rgb;

        const vec3  a  = normalize(G);          // el eje es la vertical LOCAL del punto
        // LA COPA (solo del juego): un disco de nube/humo que gira en espiral encima del embudo, donde
        // un tornado de verdad tiene su nube madre. Ensancha el recinto y sube por encima del techo.
        const float capR = core * 7.0;
        const float Rb = game ? capR : core * 2.4;   // radio del recinto: la manga abre hasta ~1,6 núcleos y el polvo hasta ~2,2

        // Recinto: la esfera que envuelve el cilindro (radio Rb, altura top). Un rayo que no la toca
        // no paga nada — que es casi todos los píxeles de casi todos los frames.
        float s0, s1;
        const float topX = game ? top * 1.3 : top;   // la copa sobresale por arriba
        const vec3  cen = G + a * (topX * 0.5);
        const float rad = sqrt(topX * topX * 0.25 + Rb * Rb);
        if (!harukaRaySphere(g_ro - cen, g_dir, rad, s0, s1)) continue;
        float tEnter = max(s0, 0.0);
        float tExit  = max(s1, 0.0);
        if (g_sceneT < 1.0e7) tExit = min(tExit, g_sceneT);
        if (tExit <= tEnter) continue;

        // ⚠️ PASOS SEGÚN EL NÚCLEO, no un número fijo. Con 28 pasos sobre el recinto (~1,3 km) el
        // paso era ~90 m contra una manga de 100 m: con jitter salía grano, sin jitter salían ANILLOS
        // (la marcha en pantalla). Ninguna de las dos es la nube. El paso tiene que ser una fracción
        // del núcleo, y el jitter entero para que lo que quede sea ruido y no estructura.
        const int   steps = int(clamp((tExit - tEnter) / (core * 0.22), 24.0, 96.0));
        const float dt = (tExit - tEnter) / float(steps);
        float t = tEnter + g_jit * dt;
        // el embudo es DENSO: se lee como cuerpo, no como velo. Uno de 2 m de núcleo es 50 veces más
        // estrecho que uno del clima: con la misma extinción sería transparente.
        const float ext = u_misc.w * 4.0 * (game ? 40.0 / max(core, 0.5) : 1.0);
        const float strength = clamp(wind / 70.0, 0.35, 1.3);

        for (int i = 0; i < steps; ++i, t += dt) {
            const vec3  p  = g_ro + g_dir * t;
            const vec3  q  = p - G;
            const float h  = dot(q, a);
            if (h < 0.0 || h > topX) continue;
            const vec3  rv = q - a * h;
            const float d  = length(rv);
            const float hn = h / top;

            // La MANGA: radio que crece con la altura (estrecho en el suelo, abierto en la nube).
            // Cuadrático porque un embudo se ensancha despacio abajo y deprisa cerca de la base.
            const float rF = core * mix(0.35, 1.6, hn * hn);
            // Giro: el ruido se evalúa en coordenadas que ROTAN con el vórtice, así la manga se ve
            // girar en vez de ser un cono quieto. La velocidad angular sale del viento en el núcleo.
            const float ang  = atan(dot(rv, cross(a, vec3(0.0, 0.0, 1.0))), dot(rv, cross(cross(a, vec3(0.0, 0.0, 1.0)), a)) + 1e-6);
            const float omega = spin * wind / max(core, 1.0);
            const vec3  swirl = game
                ? vec3(d / core * 3.0, hn * 9.0 - time * 1.6, ang * 3.0 + hn * 7.0 - time * omega * 0.35)
                : vec3(d * 0.05, h * 0.004 - time * 0.6, ang * 3.0 - time * omega * 0.25);
            const float noise = harukaCloudDetail(swirl);
            // El del JUEGO es turbulento (llama): el ruido abre huecos en vez de solo matizar.
            float dens = smoothstep(rF, rF * 0.45, d) * (game ? (0.15 + 1.1 * noise) : (0.85 + 0.25 * noise)) * strength;
            // Se funde con la nube madre por arriba: sin esto hay un corte seco justo en la base.
            // El del juego NO tiene nube madre: se deshilacha hacia arriba.
            dens *= game ? smoothstep(0.0, 0.35, 1.0 - hn)
                         : smoothstep(0.0, 0.08, 1.0 - hn) + smoothstep(0.92, 1.0, hn) * 0.6;

            // LO QUE LEVANTA. Un anillo BAJO y algo más ancho que la manga: polvo/escombros en tierra,
            // rociones en el mar.
            // ⚠️ ERA `hn < 0,22` (540 m de alto con la base a 2470) y 3,2 núcleos de radio: un bloque
            // de 770 × 540 m, MÁS GRANDE QUE LA MANGA, que en la captura tapaba medio cielo y —al
            // ir teñido de tierra— hacía que el tornado entero pareciera de arena. La nube de
            // escombros real tiene decenas de metros de alto, no cientos: va en METROS, no en
            // fracción de la columna, porque la altura de la nube madre no tiene nada que ver.
            const float ringH = game ? core * 0.9 : clamp(core * 0.9, 40.0, 140.0);
            const float ring = smoothstep(ringH, ringH * 0.15, h) * smoothstep(core * 2.2, core * 0.6, d)
                             * (0.45 + 0.55 * noise) * strength * 0.45;
            dens += ring;
            // COPA: disco que empieza a ~3/4 de la columna y se abre arriba, con brazos en espiral
            // que giran. Es HUMO (oscuro), iluminado desde abajo por el color del embudo.
            float cap = 0.0;
            if (game) {
                // Yunque: una losa fina (de 0,85 a 1,15 de la columna), no una bola.
                const float band = smoothstep(top * 0.82, top * 0.95, h) * (1.0 - smoothstep(top * 1.05, top * 1.18, h));
                const float rad01 = d / capR;
                const float disk = 1.0 - smoothstep(0.45, 1.0, rad01);
                // BRAZOS en espiral: el ruido en coordenadas polares que se enrollan con el radio,
                // con umbral para que haya humo y huecos (no una niebla uniforme).
                const float arms = harukaCloudDetail(vec3(rad01 * 2.5, hn * 1.5, ang * 2.0 + rad01 * 6.0 - time * omega * 0.12));
                cap = band * disk * (0.04 + 1.3 * smoothstep(0.40, 0.72, arms)) * strength;
                dens += cap;
            }
            if (dens <= 0.0) continue;

            optical += dens * dt * ext;
            // Luz: la manga es un cuerpo grueso y está a la sombra de su propia nube → oscura. El
            // polvo del suelo recibe luz de lado y se ve más claro y más cálido.
            // (la manga sale OSCURA: es un cuerpo grueso bajo su propia nube; en la captura con
            //  0,10 + 0,25·ruido se leía blanca contra el cielo)
            lit  += (0.03 + 0.12 * noise) * dens + 0.30 * ring;
            wsum += dens;
            g_tsum += t * dens;
            if (game) {
                // FUEGO: más caliente (hacia blanco-amarillo) cerca del eje, y parpadea con el ruido.
                // Las brasas del anillo brillan menos que la manga.
                const float core01 = 1.0 - clamp(d / max(rF, 1e-3), 0.0, 1.0);
                const vec3  hot = mix(emitC, vec3(1.0, 0.92, 0.65) * max(max(emitC.r, emitC.g), emitC.b), core01 * 0.3);
                // Donde el ruido es bajo, HUMO (casi negro); donde es alto, llama.
                const float flame = noise * noise;
                glow  += (dens - ring - cap) * hot * (0.08 + 1.1 * flame) * (1.0 + 0.6 * core01) + ring * emitC * 0.6
                       // humo casi negro; solo el centro, justo encima de la boca del embudo, recibe su luz
                       + cap * mix(vec3(0.05, 0.045, 0.045), emitC * 0.35, pow(clamp(1.0 - d / capR, 0.0, 1.0), 3.0));
                glowW += dens;
            } else {
                dust  += ring * (1.0 - water) * 0.6;   // tinte terroso sólo en tierra
                manga += dens - ring;                  // cuánto de lo atravesado era la manga (oscura)
            }
            if (optical > 4.0) return;
        }
    }
}

void main()
{
    const float coverMax = u_slab.z;
    // (con un embudo cerca hay nube aunque el clima diga cielo limpio: la imprime el propio vortice)
    if (coverMax <= 0.01 && u_vortexN.x < 1.0) { FragColor = vec4(0.0); return; }

    // THE ATLAS (u_bandT.z): ONE draw over [coarse | band at a quarter], each texel marches ONE role. The pass is
    // bound by the latency of its longest rays (the horizon's), not by its texels: as two draws the band's chain
    // came AFTER the coarse's (+2.5 ms at 1080p for a quarter of the texels); in one draw they run side by side.
    // Left half: the coarse, as always. Right half: band texel k is the band's full texel 2k + phase (its ray moves
    // (phase - 0.5) band texels; the NDC derivatives give the texel size AND the sign of window y, GL vs VK).
    vec2 ndcL = vNdc;
    vec3 rayD = vRayDir;
    g_bandRole = u_band.x > 0.5;
    g_pixRad   = (u_vortexN.z > 1.0e-5) ? u_vortexN.z : 0.0045;
    if (u_bandT.z > 0.5) {
        g_bandRole = vNdc.x >= 0.0;
        ndcL.x = g_bandRole ? 2.0 * vNdc.x - 1.0 : 2.0 * vNdc.x + 1.0;
        vec2 j = vec2(0.0);
        if (g_bandRole) {
            j = (u_bandT.xy - 0.5) * 0.5 * vec2(dFdx(ndcL.x), dFdy(ndcL.y));
            g_pixRad *= 0.5;   // the band's texel: half the coarse's (it is 2x2 the coarse)
        }
        rayD = harukaFullscreenRay(u_invViewProjRot, ndcL + j);
    }
    // THE COARSE GRID ANCHORED TO THE WORLD (CloudPass::snapGridOffset): its texels march the same directions while
    // the camera turns; the upsample undoes the same offset. The depth is read where the ray goes (ndcL).
    if (!g_bandRole && (u_grid.x != 0.0 || u_grid.y != 0.0)) {
        ndcL += u_grid.xy;
        rayD = harukaFullscreenRay(u_invViewProjRot, ndcL);
    }
    const vec3  dir   = normalize(rayD);
    const vec3  pc    = u_planetC.xyz;
    const float R     = u_planetC.w;
    if (R <= 1.0) { FragColor = vec4(0.0); return; }

    // ── CORTE CONTRA LA ESCENA, UNA VEZ PARA LAS TRES CAPAS ─────────────────────────────────────
    // Sin esto la nube se pintaria por delante del terreno. Se deshace la profundidad a posicion de
    // mundo (camara-relativa) y su modulo es la distancia a la que hay geometria.
    // ⚠️ UNA SOLA MUESTRA, Y ES UN PROBLEMA CONOCIDO. La copia de profundidad es de resolucion
    // COMPLETA y este pase corre a 1/4 de lado: cada pixel de nube tapa 4x4 de escena y lee UNO, asi
    // que en el borde del terreno el "cortar o no cortar" se decide a cara o cruz y el recorte de la
    // capa sale en ESCALERA de bloques (Andoni: "recortes rectos"; su hipotesis, correcta: el recorte
    // lo hace el relieve del terreno). Se probo tomar la MAS LEJANA de cuatro muestras repartidas por
    // la huella: deja de cortar del todo (la cordillera pasa de 0 % a 99,3 % de nube delante), porque
    // cualquier pixel vecino de cielo gana. Y tomar la mas CERCANA agranda el escalon. El arreglo de
    // verdad no esta aqui: es que la COMPOSICION elija, a resolucion completa, la muestra de nube
    // cuya profundidad casa con la del pixel (upsample guiado por profundidad). PENDIENTE.
    float sceneT = 1.0e30;
    {
        const float d = texture(u_sceneDepth, ndcL * 0.5 + 0.5).r;
        vec4 wp = u_invViewProjRot * vec4(ndcL, d, 1.0);
        if (abs(wp.w) > 1e-9) {
            const float st = length(wp.xyz / wp.w);
            // Con reversed-Z el "vacio" es 0.0 y reproyecta lejisimos: se descarta por su tamaño.
            if (st < 1.0e7) sceneT = st;
        }
    }

    const vec3 ro  = -pc;                       // el ojo, respecto al CENTRO del planeta
    const vec3 up0 = normalize(ro);

    // ── THE HORIZON BAND (CloudPass::horizonBand): each pass marches only ITS part ──────────────────────────────
    // The band pass only out to `outer` from the slab's horizon, the coarse pass all but the band's core (where the
    // composition reads only the band). Margin = what 2.5 of THIS pass's texels span in band distance (the B-spline
    // reaches 2 texels), from the screen derivatives: exact with any camera roll, and no wider than needed (these are
    // the most expensive rays of the whole pass).
    if (u_band.w > 0.0) {
        const float eb = harukaCloudBandDist(dir, up0, u_band, u_wind.w, u_slab.xy);
        const float mb = 2.5 * (abs(dFdx(eb)) + abs(dFdy(eb))) + 0.5 * g_pixRad;
        if (g_bandRole ? (eb > u_band.w + mb) : (eb < u_band.z - mb)) { FragColor = vec4(0.0); return; }
    }

    // ── EL PLANETA TAPA, AUNQUE LA COPIA DE DEPTH ESTÉ VACÍA ─────────────────────────────────────
    // (Hasta el 25-10 el mar no escribía profundidad; ahora sí, pero esto sigue valiendo donde el agua
    // no llega a dibujarse.) En mar abierto el fondo queda a kilómetros o
    // sin dibujar: bajo el horizonte la copia dice "vacío" y `sceneT` no recortaba nada. Con el ojo
    // bajo la base, la entrada a la cáscara es la SALIDA de la esfera interior, que para un rayo que
    // baja está AL OTRO LADO DEL PLANETA: se pintaban las nubes de las antípodas encima del agua
    // ("las nubes se sobreponen al agua"). La esfera del nivel del mar recorta: lo que hay debajo es
    // agua o roca, y la roca ya está en el depth. Con el ojo bajo el agua (`g0 < 0`) no recorta.
    {
        float g0, g1;
        if (harukaRaySphere(ro, dir, R, g0, g1) && g0 > 0.0) sceneT = min(sceneT, g0);
    }

    // JITTER: con pocos pasos, arrancar todos los rayos en el mismo sitio pone la estructura de la
    // marcha EN PANTALLA (anillos concentricos). Desplazar el arranque lo convierte en ruido.
    // ⚠️ ERA `fract(sin(dot(xy, (12.9898, 78.233))) * 43758.5)`, y ese hash tiene el jitter
    // CORRELACIONADO POR FILAS (el seno de un producto escalar casi lineal en x): en un velo fino
    // las muestras de una fila caen todas en las mismas alturas y salen ESTRIAS HORIZONTALES por
    // todo el cielo (captura desde 3 km, 16-09). Ruido de gradiente entrelazado (Jimenez 2014): sin
    // estructura por filas ni columnas, y mas barato (sin seno).
    // ⚠️ Y TAMPOCO el ruido de gradiente entrelazado (Jimenez): es un patron ORDENADO, y en un velo
    // fino los planos de la marcha salian como ANILLOS concentricos alrededor del cenit (captura).
    // Un hash entero de verdad por pixel (lowbias32 de Wellons): blanco, sin filas ni anillos.
    {
        // ⚠️ By the texel's WORLD index on the coarse grid (CloudPass::snapGridOffset): with `gl_FragCoord` alone a
        // turning head gave every direction a new jitter each frame and the march's noise swam with the turn. The sign
        // of each axis comes from the NDC derivatives (window y is down in Vulkan, up in OpenGL).
        ivec2 jc = ivec2(gl_FragCoord.xy);
        if (!g_bandRole) jc += ivec2(u_grid.zw) * ivec2(dFdx(vNdc.x) >= 0.0 ? 1 : -1, dFdy(vNdc.y) >= 0.0 ? 1 : -1);
        uint hsh = uint(jc.x) * 1664525u ^ uint(jc.y) * 1013904223u;
        hsh ^= hsh >> 16; hsh *= 0x7feb352du; hsh ^= hsh >> 15; hsh *= 0x846ca68bu; hsh ^= hsh >> 16;
        g_jit = float(hsh & 0xffffffu) / 16777216.0;
    }
    g_ro = ro; g_dir = dir;
    // No camera tangent frame: the field is indexed by POSITION (a frame from the camera would make the sky
    // travel with the player). See `lib/cloud_volume.glsl`.
    g_wind  = u_drift.xyz;
    g_sunUp = max(dot(up0, u_sun.xyz), 0.10);
    g_sceneT = sceneT;

    float optical = 0.0, lit = 0.0, wsum = 0.0;

    // ── LAS TRES CAPAS, TODAS VOLUMETRICAS ──────────────────────────────────────────────────────
    //
    // ⚠️ EL CIRRO Y EL ALTOCUMULO ESTABAN EN `sky.frag`, EN EL PASE DE FONDO. Eso los hacia un telon:
    // sin profundidad, sin componerse sobre la escena, y con una puerta que solo permitia mirar hacia
    // arriba — asi que al subir por encima de 4 km (o de 8) desaparecian y nunca se veian por debajo.
    // Aqui son cascaras de verdad y se pueden atravesar.
    //
    // Alturas y caracter de la atmosfera real. El TAMAÑO de elemento es lo que las distingue tanto
    // como la altura: un cirro son jirones de kilometros, un altocumulo borreguillos de ~1 km.
    // Y la EXTINCION es lo que las hace velo o cuerpo: un cirro deja pasar el sol, un cumulo no.
    //
    //   capa          altura        elemento   extincion   pasos
    //   cumulo        del clima     1/u_misc.z    1.00       40   <- el cuerpo, se lleva la mayoria
    //   altocumulo    4,0-4,6 km    1,2 km        0.55       12
    //   cirro         8,0-8,9 km    6,0 km        0.22       12   <- velo
    //
    // El presupuesto total sigue siendo 64 pasos: se reparte, no se suma.
    // ⚠️ LA COBERTURA SE REPARTE, NO SE REPITE. `cloudCover` del clima dice "que fraccion de cielo
    // tiene nube", UNA vez. Dandole 0,85 y 0,75 a las capas altas (los valores que traian de
    // `sky.frag`, donde se dibujaban por separado), lo tapado sale `1-(1-c1)(1-c2)(1-c3)` — con 0,10
    // pedido el cielo se cerraba al triple, y `cloud_volume_draws` lo casco. En un cielo de verdad
    // las capas altas cubren bastante menos que el cumulo: son velos, no cuerpos.
    // Los pasos de la capa principal los MANDA EL MOTOR (`kCloudSteps`). Fijarlos a 40 aqui dejaba
    // el alcance rasante en 50·(1,09^40−1)/0,09 ≈ 17 km en vez de los ≈137 km de 64 pasos: al mirar
    // al horizonte la capa se cortaba a media distancia.
    // La losa convectiva marcha la BANDA GLOBAL (base minima..techo maximo del planeta) y dentro
    // cada punto se queda con su base y su techo. Las otras dos no son capas: son condiciones.
    // ⚠️ LA BANDA QUE SE MARCHA VA MAS ALTA QUE EL TECHO DEL CLIMA. Cada nube tiene su techo
    // (`lTop` = base + grosor x0,7-2 por celda), pero se recortaba al techo GLOBAL `u_slab.y`, y
    // como casi todas lo superan, casi todas quedaban con la cima PLANA a la misma cota: desde 1 km
    // por encima, a 10-20 km, cada cumulo era una RAYA horizontal (captura de Andoni desde el cine
    // `cielo3k`; banco "encima del cumulo, -5"). Un 60 % mas de banda por arriba deja que la cima
    // de cada nube sea la suya; el aire de mas se salta con el paso adaptativo.
    // UNA marcha por la columna de aire: de la base minima del planeta al techo de la atmosfera util
    // (`u_slab.y` lo pone el motor: max(techo convectivo, 13 km)). Los pasos los manda el motor.
    harukaMarchColumn(u_slab.x, u_slab.y, u_misc.z, int(clamp(u_misc.y, 16.0, 96.0)), optical, lit, wsum);

    // Y los embudos, si hay alguno cerca (casi nunca: la salida por recinto es inmediata).
    float dust = 0.0, manga = 0.0, glowW = 0.0;
    vec3  glow = vec3(0.0);
    harukaMarchFunnels(optical, lit, wsum, dust, manga, glow, glowW);

    // (dbg & 64): PINTA EN ROJO los pixeles cuya marcha se quedo sin presupuesto antes de salir de la
    // losa: ahi la nube se CORTA por donde se acabaron los pasos (bordes rectos, Andoni con captura
    // desde 4 km). Diagnostico del banco.
    const int dbgMain = (u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0;
    if ((dbgMain & 64) != 0 && g_exhaust > 0.5) { FragColor = vec4(1.0, 0.0, 0.0, 1.0); return; }
    if ((dbgMain & 512) != 0) {   // SONDA: la distancia MEDIA a lo atravesado (g_tsum/wsum) en 16 bits sobre 20 km
        const float tm = (wsum > 0.0) ? clamp((g_tsum / wsum) / 20000.0, 0.0, 1.0) : 0.0;
        const float hi16 = floor(tm * 255.0) / 255.0, lo16 = fract(tm * 255.0);
        // B: 1 = nube OPACA (optica > 0,7, alfa > 0,5) · 0,5 = jiron · 0 = nada
        FragColor = vec4(hi16, lo16, (optical > 0.7) ? 1.0 : ((wsum > 0.0) ? 0.5 : 0.0), 1.0);
        return;
    }
    if ((dbgMain & 256) != 0) {   // SONDA de profundidad: antes de la salida "sin nube"
        FragColor = (g_sceneT < 1.0e7) ? vec4(fract(g_sceneT / 1000.0), min(g_sceneT / 30000.0, 1.0), 0.0, 1.0)
                                       : vec4(0.0, 0.0, 1.0, 1.0);
        return;
    }
    if (optical <= 0.0001) { FragColor = vec4(0.0); return; }

    // Beer-Lambert: la opacidad sale de la profundidad óptica, no de una media. Atravesar más nube
    // tapa MÁS — que es lo que distingue un volumen de una calcomanía.
    const float alpha = 1.0 - exp(-optical);
    // La radiancia integrada, sin premultiplicar (ver la nota de `g_rad`), en LINEAL y ya expuesta
    // (la luz es la de `SkyLight`). Los embudos siguen aportando por `lit` a la antigua: se funden
    // con su propia nube madre.
    vec3 col = (alpha > 1.0e-4) ? g_rad / alpha : vec3(0.0);
    // ⚠️ AQUI HABIA UNA RODILLA DE EXPOSICION propia (por encima de 0,8 se comprimia) porque el resto
    // del render vivia en [0,1] sin curva de salida. Ahora la curva es la de todo el motor
    // (`harukaDisplay`, al final), con la misma rodilla y conservando el tono.
    // Lo que no es nube (polvo, la manga) es MATERIAL: un albedo de pantalla bajo la luz que hay.
    const vec3 Emat = uSkyAmbientUp.rgb + 0.5 * uSkySunGround.rgb;
    if (wsum > 0.0 && (dust > 0.0 || manga > 0.0)) {
        const vec3 cFunnel = harukaLinear(vec3(0.55, 0.57, 0.63)) * Emat;
        col = mix(col, cFunnel, clamp((dust + manga) / wsum, 0.0, 1.0));
    }

    // (el oscurecido de tormenta va POR PUNTO dentro de la marcha, ya no es un escalar global)
    // El polvo que levanta un tornado es tierra, no nube: tinte terroso en proporción a cuánto de lo
    // atravesado era polvo. En el mar `dust` es 0 y la tromba queda del color de la nube.
    if (wsum > 0.0) {
        // La MANGA es oscura: un cuerpo grueso que se ve a contraluz de su propia nube. Con el color
        // de sombra de la nube (0,55 de gris a pleno día) salía blanca contra el cielo en la captura.
        col *= mix(1.0, 0.38, clamp(manga / wsum, 0.0, 1.0));
        col  = mix(col, harukaLinear(vec3(0.42, 0.34, 0.24)) * Emat, clamp(dust / wsum, 0.0, 0.8));
        // Embudo del JUEGO: su propio color, que EMITE — el fuego se ve igual de noche.
        if (glowW > 0.0) col = mix(col, harukaLinear(min(glow / glowW, vec3(1.0))), clamp(glowW / wsum, 0.0, 1.0));
    }

    // EL AIRE DE EN MEDIO: una nube a 100 km se ve a través de 100 km de aire. Es lo que quita las
    // "tiras" del horizonte: la capa vista de canto se funde con el cielo de su dirección en vez de
    // recortarse en blanco. La MISMA integral que el cielo y el terreno (lib/aerial.glsl), hasta la
    // distancia media de lo atravesado.
    if (wsum > 0.0) col = harukaAerialSkyLinear(col, g_dir * (g_tsum / wsum));
    // EL HOMBRO DE LA NUBE: la cara al Sol de un cúmulo vale varias veces el blanco de pantalla, y la
    // rodilla de `harukaDisplay` (corta, desde 0,8) lo clavaba todo en el MISMO blanco: la cima salía
    // plana, sin forma (Andoni, 18-10: "la luz satura"). Esta curva lleva de 0 a ~4 veces el blanco
    // a [0; 1,1] conservando el tono y la gradación; lo que queda por encima de 0,8 lo acaba la
    // rodilla de siempre. La cara al Sol sigue siendo lo más claro: solo deja de ser un plano.
    {
        const float m = max(col.r, max(col.g, col.b));
        const float W = 1.2;
        if (m > 1.0e-4) col *= (1.0 - exp(-m / W)) * W / m;
    }
    col = harukaDisplay(col);
    // (dbg & 128): SONDA — `light` en gris, `wsum` en alfa, para bisecar un negro opaco.
    // (dbg & 8192): SONDA de la transmitancia correlada — R = P_hueco (los sorteos), G = 1 − e^{−τ_in} (lo que
    // tapa la nube donde la hay), B = óptica/8. Separa "pocos sorteos" de "nube floja".
    if ((((u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0) & 8192) != 0) {
        FragColor = vec4(g_dbgCorr, min(optical, 8.0) / 8.0, 1.0);
        return;
    }
    if ((((u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0) & 128) != 0) {
        FragColor = vec4(lit / 10.0, wsum / 10.0, min(optical, 8.0) / 8.0, 1.0);
        if (isinf(wsum)) FragColor.a = 0.0;
        return;
    }
    FragColor = vec4(col, alpha * clamp(u_misc.x, 0.0, 1.0));
}
