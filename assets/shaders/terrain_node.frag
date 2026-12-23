#version 460 core
#extension GL_GOOGLE_include_directive : require
/**
 * @file terrain_node.frag
 * @brief Fragmento del nodo del quadtree (v5, F3). Deliberadamente MÍNIMO.
 *
 * ⚠️ NO HAY SPHERE-TRACE AQUÍ, y ésa es toda la noticia. `biome.frag` re-evalúa el detalle por píxel
 * dentro de `reanchorToFine` (hasta 16 pasos, cada uno una `harukaTerrainDetail` completa) porque la
 * geometría de la malla base no lleva relieve y hay que fingirlo. Aquí la geometría SÍ lo lleva: la
 * puso el nodo. El fragmento solo ilumina.
 *
 * El sombreado real (biomas, triplanar, materiales) es trabajo aparte y viene después: mezclarlo
 * ahora impediría comparar el coste de la GEOMETRÍA contra el camino que sustituye, que es lo que
 * este pase existe para medir.
 */
layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vFragPos;
layout(location = 2) in float vHeight;
layout(location = 3) flat in int vLevel;
layout(location = 4) in vec3 vClimate;
layout(location = 12) in float vBaseM;
layout(location = 5) in vec3 vUp;
layout(location = 6) flat in int vStride;
layout(location = 8) flat in int vKUp;   // vista 9: profundidad de caida a ancestro
layout(location = 9) in float vDispM;   // vista 10: disparidad dibujado-dato, en metros
layout(location = 10) in float vMapF;   // vista 12: mapa leido (0 propio, 1 padre, 2 abuelo; fraccion = rampa)
layout(location = 7) flat in int vFace;
layout(location = 11) in float vCrater;  // 0..1 cuenco de cráter (terrain_node.vert): tierra desnuda

// ⚠️ EL COLOR SALE DE LA MISMA LIBRERIA QUE EL CLIPMAP, NO DE UNA COPIA. Si el nodo y el clipmap
// divergen en color, la transicion entre los dos se ve como una costura — justo lo que el v5 venia
// a quitar. Ver `lib/terrain_shade.glsl`.
#include "lib/terrain_material.glsl"
#include "lib/aerial.glsl"            // harukaAerialSky: el aire de en medio, por fisica (la misma que props y nubes)
#include "lib/terrain_shade.glsl"      // harukaTerrainAlbedo
#include "lib/terrain_detail.glsl"     // harukaTerrainDetail — para la vista 11 (ver vs pisar)
#include "lib/vox_cut.glsl"             // harukaVoxCutLookup: coarse + fine cut windows
#include "lib/sea_tint.glsl"           // harukaSeaTint — vista 15 (cota sobre el mar)
#include "lib/lowpoly.glsl"            // harukaTerrainFacet + normal de cara: el estilo low-poly
#include "lib/cube_face.glsl"          // harukaDirToCubeFace, para encontrar la celda del campo de suelo
#include "lib/ground_cover.glsl"       // harukaGroundCover: lo que hay ENCIMA (nieve, ceniza…), SSBO 9
#include "lib/biome_soft.glsl"
#include "lib/world_noise.glsl"
#include "lib/instance_density.glsl"
#include "lib/cover_rule.glsl"         // harukaCoverRule: la MISMA regla que la siembra de la cubierta
#include "lib/canopy_shade.glsl"       // el manto de hojas: cuánto tapa y con qué luz (la misma de las matas)
#include "lib/px_lod.glsl"             // pxCover: cuánto cubren aún las instancias a esta distancia
#include "lib/inland_water.glsl"       // harukaLakeLevelLL: los lagos que se dibujan (18, 19, UBO 26)
#include "lib/rank_lod.glsl"           // harukaRankKept: lo mismo, para los props con rango (árboles, arbustos, rocas)
// LA CUBIERTA DE LEJOS (World/Terrain/FarCover.h, std140): lo que el terreno pinta donde no llegan las instancias.
const int HARUKA_FAR_KINDS = 32;   // = FarCoverUBO::kMaxKinds
struct HarukaFarCoverKind { vec4 bandA; vec4 bandB; vec4 bandC; vec4 dens; uvec4 ids; vec4 look; vec4 mat; vec4 law; };
layout(std140, binding = 5) uniform FarCover {
    vec4 uFcPx;     // focalPx, widthM, thrPx, tallM
    vec4 uFcMisc;   // radio · nivel del mar · nº de tipos · 1 = activa
    vec4 uFcRank;   // k, rango fino, rango grueso, alcance (lib/rank_lod.glsl)
    uvec4 uFcForest;   // biomas donde el mapa puede poner bosque · bit del bosque frío · templado · cálido
    HarukaFarCoverKind uFc[HARUKA_FAR_KINDS];
};
layout(binding = 21) uniform sampler2D uFcMap;   // el mapa de densidad de las capas que lo usan (blanco si ninguna)

layout(binding = 10) uniform sampler2D      uMacroVar;
layout(binding = 11) uniform sampler2D      uBiomeMap;
layout(binding = 12) uniform sampler2DArray uTerrainAlbedo;
layout(binding = 13) uniform sampler2DArray uTerrainNormal;
layout(binding = 14) uniform sampler2D      uZoneMap;

layout(std140, binding = 0) uniform NodeDraw {
    // ⚠️ THIS BLOCK IS AN EXACT TWIN OF `terrain_node.vert` AND `DrawUBO`: an extra or missing field compiles
    // fine and shifts EVERYTHING after it. `uCenterLo` must be in all three.
    mat4  uMVP; vec4 uCenter; vec4 uCenterLo; vec4 uLod; ivec4 uGrid; ivec4 uEdgeUnused;
    vec4  uMisc;
    // x = metros por tile · y = capa de arena de orilla · z = bits de mapas presentes
    // (1 macro | 2 biomas | 4 zonas) · w = 1 si se sombrea de verdad, 0 = luz plana de geometría
    vec4  uShade;
    vec4  uTexAnchor;   // ancla planetaria del patrón, reducida módulo el tile en doubles por CPU
    vec4  uLightDir;
    vec4  uAerial;      // x = 1/L extinción por metro · y = día (ver lib/aerial.glsl)
    vec4  uStrideRamp;  // rampa del mapa por zancada: x = radio zancada 1 · y = fracción de rampa ·
                        // z = vertexPx/errorPx · w = celda fina de colisión (ver nodeStrideMapF)
};

layout(location = 0) out vec4 fragColor;

// ── EL RECORTE DEL CAMPO VOLUMÉTRICO (bocas de cueva, lo picado) ────────────────────────────────
//
// El heightfield no sabe de aire debajo: la boca de una cueva es un AGUJERO en el suelo, y aquí se
// hace no dibujándolo. `uVoxCut` es una ventana R8 de ±320 m alrededor del pie de la cámara, cada
// téxel = `VoxWorld::surfaceCut(dir)` calculado por la CPU con la MISMA función que usa la física
// y la malla de paredes: lo que aquí desaparece es exactamente donde el campo dice aire. Borde
// suave (3 m) en el mapa y umbral a 0,5: un escalón por téxel dejaría un filo dentado.
// `uVoxCutSpace` lleva una posición RELATIVA AL OJO (como `vFragPos`) a [0,1]² de la ventana;
// `uVoxCutInfo.x` = 1 si la ventana vale (0 = no hay campo cargado: no se recorta nada).
layout(std430, binding = 3) readonly buffer TerrainPadsBuf { float uPads[]; };   // solo las vistas 11/14
#include "lib/ground_marks.glsl"     // huellas y rodadas
#include "lib/terrain_relief.glsl"   // harukaTerrainGround: relieve dibujado + plataformas (gemelo de TerrainPads.h)
layout(binding = 17) uniform sampler2D uVoxCut;
layout(std140, binding = 3) uniform VoxCut {
    mat4 uVoxCutSpace;
    vec4 uVoxCutInfo;
    mat4 uVoxCutFineSpace;   // the fine window (lib/vox_cut.glsl): position relative to the eye -> uv
    vec4 uVoxCutAtlas;       // where each window sits in the cut texture (lib/vox_cut.glsl)
};

/**
 * Vistas de depuración (`HARUKA_TERRAIN_V5_DEBUG`, en uMisc.z). Existen porque "falta terreno" tiene
 * varias causas que se ven IGUAL en la imagen final, y cada una se arregla en un sitio distinto:
 *
 *   1 = PLANO por NIVEL de nodo, sin iluminar. Si el terreno lejano aparece aquí y no en la vista
 *       normal, el problema es la NORMAL (gradiente malo, NaN) y no la geometría.
 *   2 = BLANCO plano. Si aquí tampoco aparece, no llega ni el fragmento: es geometría, profundidad
 *       o recorte — no sombreado.
 *   3 = por PROFUNDIDAD (gl_FragCoord.z, reversed-Z: cerca=1, lejos=0). Delata si el lejano cae al
 *       0 exacto, que con la comparación GREATER contra un clear de 0 no pasaría el test.
 *   4 = por STRIDE del nodo, sin iluminar. Si un pincho cae justo en una frontera de color,
 *       viene del stride por nodo o de su cosido; si cae en medio de un color, no.
 *  15 = COTA SOBRE EL NIVEL DEL MAR (vista de edición del IDE): tinte, costa e isolíneas.
 *  10 = DISPARIDAD dibujado-dato en metros: verde <5cm · amarillo 0,5 m · rojo >=2 m · azul sin dato.
 *   9 = CAIDA A ANCESTRO: verde = datos propios · amarillo->rojo = k niveles por encima.
 *   6 = LA NORMAL como color (sin iluminar): separa un pliegue de GEOMETRIA de uno de la NORMAL.
 *   5 = ATRIBUCION EXACTA, para leer con `readPixels` (no para mirar). R = nivel x 8, G = cara x 40,
 *       B = 200 + stride x 8 (marca de "aqui hay terreno" Y el stride, para atribuir). La 1 pinta por nivel pero con una paleta ciclica de
 *       8, asi que el nivel 7 y el 15 salen del mismo color: sirve para mirar y NO para atribuir.
 *       Con esta, cada agujero se puede achacar a una frontera concreta — de nivel o de CARA.
 */
vec3 debugLevelColor(int lv) {
    const vec3 pal[8] = vec3[8](vec3(1,0,0), vec3(1,0.5,0), vec3(1,1,0), vec3(0,1,0),
                                vec3(0,1,1), vec3(0,0.4,1), vec3(0.6,0,1), vec3(1,0,1));
    return pal[lv & 7];
}

void main() {
    if (uVoxCutInfo.x > 0.5) {
        const vec2 cuv = (uVoxCutSpace * vec4(vFragPos, 1.0)).xy;
        bool dentro;
        const float cut = harukaVoxCutLookup(uVoxCut, uVoxCutSpace, uVoxCutFineSpace, uVoxCutInfo, uVoxCutAtlas, vFragPos, true, dentro).r;
        // `HARUKA_VOX_DEBUG=1` (uVoxCutInfo.y): en vez de recortar, PINTA: rojo = recorte, verde =
        // dentro de la ventana. Distingue "la ventana no llega aquí" de "llega y no recorta".
        if (uVoxCutInfo.y > 1.5) {          // =2: la uv como color (R = u, G = v, B = recorte)
            fragColor = vec4(clamp(cuv, 0.0, 1.0), cut, 1.0); return;
        } else if (uVoxCutInfo.y > 0.5) {
            if (cut > 0.05) { fragColor = vec4(1.0, 0.0, 0.0, 1.0); return; }
            if (dentro)     { fragColor = vec4(0.1, 0.6, 0.1, 1.0); return; }
        } else if (cut > 0.5) {
            discard;
        }
    }
    const int dbg = int(uMisc.z);
    if (dbg == 1) { fragColor = vec4(debugLevelColor(vLevel), 1.0); return; }
    if (dbg == 5) {   // atribucion: se LEE, no se mira. Ver la nota de arriba.
        // B lleva DOS cosas: sigue siendo la marca de "aqui hay terreno" (>=200 siempre) y ademas
        // codifica el stride, para poder achacar un agujero que caiga DENTRO de un nivel — donde el
        // escalon entre niveles no puede explicarlo y el sospechoso es el cosido o el stride.
        fragColor = vec4(float(vLevel) * 8.0 / 255.0, float(vFace) * 40.0 / 255.0,
                         (200.0 + float(vStride) * 8.0) / 255.0, 1.0);
        return;
    }
    if (dbg == 2) { fragColor = vec4(1.0); return; }
    // 6 = LA NORMAL como color, sin iluminacion. Es lo que separa "la superficie tiene pliegues"
    // de "la normal los tiene": si aqui hay aristas duras, el fallo es de sombreado; si sale suave,
    // los pliegues son geometria de verdad. Ninguna vista anterior podia contestar eso.
    if (dbg == 6) { fragColor = vec4(normalize(vNormal) * 0.5 + 0.5, 1.0); return; }
    if (dbg == 3) { fragColor = vec4(vec3(pow(gl_FragCoord.z, 0.15)), 1.0); return; }
    if (dbg == 4) { fragColor = vec4(debugLevelColor(vStride * 3), 1.0); return; }
    // ── 12 = EL NIVEL ABSOLUTO DEL MAPA QUE SE LEE, en gris: `nivel del nodo − mapa`, 0,1 + 0,08·(A − 6)
    // (A = 17 = el mapa mas fino de la Tierra, casi blanco; A = 6, casi negro). Con el corte continuo
    // (`nodeStrideMapF`) tiene que ser un DEGRADADO sin escalones: en una frontera de nivel el hijo
    // lee su mapa 3,1 y el padre su 2,1, que es el MISMO mapa absoluto. ⚠️ La primera version pintaba
    // el indice RELATIVO (0..4) y Andoni vio "escalones de gris" que eran solo eso: la resta del nivel.
    // Un escalon de gris AQUI si es un escalon del corte.
    if (dbg == 12) { fragColor = vec4(vec3(clamp(0.1 + 0.08 * (float(vLevel) - vMapF - 6.0), 0.0, 1.0)), 1.0); return; }
    // ── 13 = DISTANCIA al ojo, en gris (0..2 000 m). Para que el banco sepa a que distancia esta cada
    // pixel de la vista 12 y compare el mapa leido con la ley (`nodeStrideMapF`).
    if (dbg == 13) { fragColor = vec4(vec3(clamp(length(vFragPos) / 2000.0, 0.0, 1.0)), 1.0); return; }
    // ── 11 = MAPA DE "LO QUE SE VE MENOS LO QUE SE PISA", EN METROS ─────────────────────────────
    //
    // ⚠️ ESTA ES LA VISTA QUE FALTABA, Y LA RAZON DE QUE FALTARA ES EL PATRON DE SIEMPRE: toda la
    // caza de esta disparidad se hizo con sondas NUMERICAS que dan centimetros, mientras en pantalla
    // se ve medio metro. La vista 10 (dibujado contra el texel del nodo) no vale para esto: compara
    // contra el dato del propio vertice, donde coinciden por construccion, y por eso salia verde.
    //
    // Aqui la referencia es la SUPERFICIE DE COLISION: `harukaTerrainDetail` con el corte que usa
    // `WorldSystemProvider.h`, o sea `terrainTriM(radM) = max(radM*0,002 , 0,5)` con `radM` medido
    // desde el punto del planeta bajo el ojo. Verde <5 cm · amarillo 0,25 m · rojo >= 1 m.
    //
    // ⚠️ EN DOUBLE, Y NO ES OPCIONAL: un float a 6,37e6 tiene un ulp de 0,5 m, que es justo lo que se
    // quiere medir. `vFragPos` si puede ser float porque es relativo al OJO (escala de km).
    //
    // ⚠️ Y `radM` POR LA CUERDA, no con `acos`: un nodo de nivel 17 subtiende 6e-6 rad, `cos` de eso
    // es 1,0 exacto en float y `acos` devolvia 0. La sonda del banco se comio ese fallo hasta que la
    // contraprueba de perturbar la pendiente no cambio nada.
    // ── 14 = LA VISTA 11 EN NUMEROS: |dibujado − pisado| en 16 bits (R alto, G bajo, ±64 m, B = 255 =
    // hay terreno), para que el BANCO lo lea y lo afirme (`testFrameDrawnVsBaked`). Misma referencia
    // que la 11 —el campo con el corte de la colision desde el ancla bajo el ojo— pero CON EL BAKE,
    // compuesto como `nodeFillHeights`/`terrain_node.comp`: base + detalle atenuado, sin hundir
    // tierra bajo el mar. Sin el bake la 11 en el juego compara contra un planeta sin continentes.
    // La 11 (colores) y la 14 (16 bits) comparten referencia. ⚠️ La 11 comparaba SIN bake
    // (`detail(dir, R)`): en el juego, con continentes, pintaba magenta por el propio bake.
    if (dbg == 14 || dbg == 11) {
        const float  baseH  = vBaseM;
        const dvec3  rel    = dvec3(vFragPos) - dvec3(uCenter.xyz) - dvec3(uCenterLo.xyz);
        const double r      = length(rel);
        const dvec3  dir    = rel / r;
        const dvec3  anchor = normalize(-(dvec3(uCenter.xyz) + dvec3(uCenterLo.xyz)));
        // Gemelos de TERRAIN_TRIM_SLOPE y TERRAIN_TRIM_FLOOR (`TerrainLOD.h`).
        const double radM = double(uMisc.x) * length(dir - anchor);
        const float  cut  = float(max(radM * 0.002LF, 0.5LF));
        double href = double(harukaTerrainDetail(dir, double(uMisc.x) + double(baseH), cut));
        if (uMisc.w > 0.5 || uMisc.y > 0.5) {   // con bake: la composicion de `terrain_node.comp`
            href *= double(harukaSeaLevelAttenuation(baseH));
            if (baseH > 0.0 && href < -double(baseH)) href = -double(baseH);
            href += double(baseH);
        }
        // + las plataformas, como el nodo y la física (`TerrainPads`), sobre la cota en float.
        href = double(harukaTerrainGround(dir, double(uMisc.x), float(href), cut));
        const double err  = r - (double(uMisc.x) + href);      // + = se DIBUJA por encima de lo que se pisa
        if (dbg == 14) {
            const double fs = 64.0LF;
            const double t  = clamp((err + fs) / (2.0LF * fs), 0.0LF, 1.0LF);   // 0,5 = error cero
            const uint   q  = uint(t * 65535.0LF + 0.5LF);
            fragColor = vec4(float(q >> 8u) / 255.0, float(q & 255u) / 255.0, 1.0, 1.0);
            return;
        }
        const float  a    = float(abs(err));
        vec3 col = (a < 0.05) ? vec3(0.0, 0.6, 0.1)
                 : (a < 0.25) ? mix(vec3(0.0,0.6,0.1), vec3(0.9,0.9,0.0), (a - 0.05) / 0.20)
                 : (a < 1.00) ? mix(vec3(0.9,0.9,0.0), vec3(1.0,0.0,0.0), (a - 0.25) / 0.75)
                              : vec3(1.0, 0.0, 1.0);           // magenta: fuera de escala
        // El SIGNO en el azul: oscuro = el terreno se dibuja por DEBAJO de lo que se pisa, que es
        // justo como Andoni describe el sintoma ("el terreno esta por debajo").
        col.b = mix(col.b, 0.35, err < 0.0 ? 1.0 : 0.0);
        fragColor = vec4(col, 1.0);
        return;
    }
    // ⚠️ VISTA 9 = CAIDA A ANCESTRO. Verde: el nodo dibuja con SUS datos (k=0), que es el caso sano.
    // Del amarillo al rojo, cuantos niveles por encima esta leyendo. Existe porque "escalon dentro de
    // un nodo" tiene causas distintas segun si ese nodo cayo o no, y a ojo son indistinguibles: un
    // nodo caido dibuja la superficie de su ancestro sobre su propia huella, asi que se ve terreno
    // normal, solo que mas basto de lo que le toca.
    // ⚠️ VISTA 10 = MAPA DE DISPARIDAD, la que faltaba. Verde oscuro: lo dibujado coincide con el
    // dato (< 5 cm). Amarillo: medio metro. Rojo: dos metros o mas. Azul: el nodo lee de un ancestro
    // y no hay texel fino con que comparar. La ESCALA IMPORTA — sin ella "se ve rojo" no dice cuanto.
    if (dbg == 10) {
        if (vDispM < -0.5) { fragColor = vec4(0.15, 0.25, 0.85, 1.0); return; }   // sin dato fino
        const float a = abs(vDispM);
        const float t = clamp(a / 2.0, 0.0, 1.0);
        vec3 c = (a < 0.05) ? vec3(0.05, 0.35, 0.10)
                            : mix(vec3(0.95, 0.90, 0.15), vec3(0.90, 0.08, 0.05), t);
        fragColor = vec4(c, 1.0);
        return;
    }
    if (dbg == 9) {
        if (vKUp <= 0) { fragColor = vec4(0.10, 0.65, 0.20, 1.0); return; }   // sano
        const float t = clamp(float(vKUp) / 7.0, 0.0, 1.0);                    // 7 = el mas hondo medido
        fragColor = vec4(mix(vec3(0.95, 0.90, 0.10), vec3(0.90, 0.10, 0.05), t), 1.0);
        return;
    }
    vec3 n = normalize(vNormal);

    // ⚠️ LA LUZ PLANA SE CONSERVA A PROPOSITO (uShade.w = 0). No es codigo muerto: es el lado A del
    // A/B con el que se mide lo que cuesta el sombreado de verdad. Sin un "antes" medible en la
    // MISMA ejecucion, la cifra del "despues" no significa nada.
    if (uShade.w < 0.5) {
        const vec3 L = normalize(vec3(0.4, 0.8, 0.3));
        float d = max(dot(n, L), 0.0);
        vec3 base = mix(vec3(0.22, 0.28, 0.18), vec3(0.55, 0.52, 0.45),
                        clamp(vHeight * 0.002 + 0.5, 0.0, 1.0));
        fragColor = vec4(base * (0.25 + 0.75 * d), 1.0);
        return;
    }

    const int maps = int(uShade.z);
    const float dist = length(vFragPos);
    // Los mismos desvanecidos por distancia que usa `biome.frag`: el color y la arena de orilla se
    // apagan a 3-12 km, y el normal map —que es lo caro— mucho antes, a 300-2500 m.
    const float lod    = 1.0 - smoothstep(3000.0, 12000.0, dist);
    const float lodNrm = 1.0 - smoothstep( 300.0,  2500.0, dist);

    // La normal SUAVE elige material y pesa el triplanar; facetar eso cambiaría de textura en cada
    // arista. La de CARA solo entra en la luz directa (ver lib/lowpoly.glsl).
    const vec3 nSmooth = n;

    vec3 ignoredCol; int ignoredMat;   // solo los usa `biome.frag`, para sus vistas de depuracion
    vec3 rawTex; float texW;           // vistas 7 y 8: la muestra cruda y su peso
    vec3 col = harukaTerrainAlbedo(uTerrainAlbedo, uTerrainNormal, uMacroVar, uBiomeMap, uZoneMap,
                                   (maps & 1) != 0, (maps & 2) != 0, (maps & 4) != 0,
                                   vFragPos, uTexAnchor.xyz, n, normalize(vUp),
                                   vClimate.x, vClimate.y, clamp(vClimate.z, 0.0, 1.0),
                                   uShade.x, int(uShade.y), lod, lodNrm, ignoredCol, ignoredMat,
                                   rawTex, texW);

    // ⚠️ VISTAS PARA PARTIR "EL SUELO SALE LISO" EN DOS. Medido: el detalle local del suelo esta al
    // nivel del CIELO (que es un degradado, o sea liso) en los DOS backends, cuando con `grain ~1` y
    // `lod = 1` a los pies el albedo deberia aportar el 55 % del color.
    //   · vista 7 = la muestra triplanar CRUDA. Si sale plana, el fallo es el MUESTREO.
    //   · vista 8 = el PESO con que entra (`texW`), en gris. Si sale negro, la mezcla la anula.
    if (dbg == 7) { fragColor = vec4(rawTex, 1.0); return; }
    if (dbg == 8) { fragColor = vec4(vec3(texW), 1.0); return; }

    // CRÁTER: la explosión levanta la capa de hierba/suelo — tierra removida, oscura, con la misma
    // variación de textura debajo (se conserva el grano del albedo, se le quita el color).
    // ── LO QUE HAY ENCIMA (campo de suelo: World/Materials/GroundField.h) ─────────────────────────
    // Cualquier material de la tabla, no solo nieve: su color tapa el suelo según su espesor, y no se queda en una
    // pendiente más empinada que su ángulo de reposo (la nieve resbala de un cortado). Lo mojado oscurece. Lo de
    // encima es liso: aplana el relieve fino de la normal.
    float coverThickM = 0.0;   // el espesor de lo de encima: lo usa también la cubierta de lejos (la nieve la entierra)
    {
        const vec3 planetDir = vFragPos - uCenter.xyz - uCenterLo.xyz;   // del centro del planeta al píxel
        const HarukaCover gc = harukaGroundCover(planetDir, vClimate.y, clamp(vClimate.z, 0.0, 1.0));
        coverThickM = gc.thicknessM;
        col *= 1.0 - 0.35 * gc.wet;
        if (gc.material != 0u && gc.amount > 0.0) {
            const float slopeDeg = degrees(acos(clamp(dot(nSmooth, normalize(vUp)), -1.0, 1.0)));
            const float stays = 1.0 - smoothstep(gc.reposeDeg - 6.0, gc.reposeDeg + 6.0, slopeDeg);
            const float cover = smoothstep(0.0, 1.0, gc.amount) * stays;
            col = mix(col, gc.tint, cover);
            n = normalize(mix(n, nSmooth, 0.7 * cover));
        }
    }

    // ── LAS HUELLAS: después de lo que hay encima, que es donde se pisa.
    col *= harukaGroundMarks(vFragPos, n);

    // ── LA CUBIERTA DE LEJOS (hierba y cualquier capa de cubierta) ────────────────────────────────────────────────────
    // Donde las instancias dejan de cubrir (la ley de píxeles: `pxCover` es la cobertura que aún dan; 1 cerca,
    // 0 pasado su alcance) entra EXACTAMENTE lo que falta, con la misma regla de la siembra: el verde no se acaba en un
    // borde. Aquí solo se decide CUÁNTO tapa (`harukaCanopyCover`); el color y la luz, abajo, son los de las hojas.
    vec3  farLeaf = vec3(0.0), farMat = vec3(0.0);   // de la mezcla de capas: color de hoja y (metallic, roughness, ao)
    float farNy   = 0.0;
    float farHide = 0.0, farW = 0.0;   // vista 17: cuánta hierba de lejos pinta (rojo) y dónde le toca (verde)
    if (uFcMisc.w > 0.5) {
        const float d = length(vFragPos);
        farW = 1.0 - pxCover(uFcPx, d);
        const float gone = 1.0 - harukaRankKept(uFcRank, d);   // la parte de árboles, arbustos y rocas que ya no se dibuja
        if (max(farW, gone) > 0.001) {
            const vec3  pd    = vFragPos - uCenter.xyz - uCenterLo.xyz;
            const vec3  dirF  = normalize(pd);
            const float slope = acos(clamp(dot(nSmooth, normalize(vUp)), -1.0, 1.0));
            const float elev  = vHeight - uFcMisc.y;
            const float hum   = clamp(vClimate.z, 0.0, 1.0);
            const float fert  = harukaMaterialFertility(harukaTerrainSurface(dvec3(dirF), double(uFcMisc.x)));
            const float cosV = abs(dot(normalize(vFragPos), nSmooth));   // contra el SUELO: una ladera de frente enseña más
            const vec2  ll    = harukaLonLat(dirF);
            const float depth = max(uFcMisc.y, harukaLakeLevelLL(ll)) - vHeight;   // el agua que hay encima: del mar o de un lago
            const float mapD  = textureLod(uFcMap, vec2(0.5 + ll.x * 0.15915494, 0.5 - ll.y * 0.31830989), 0.0).r;
            const uint forest = vClimate.y <= 11.0 ? uFcForest.y : vClimate.y <= 18.0 ? uFcForest.z : uFcForest.w;
            const int   nk    = min(int(uFcMisc.z), HARUKA_FAR_KINDS);
            float dens[HARUKA_FAR_KINDS];
            // Las capas que RECLAMAN sitio se sortean la celda (PropScatter.h): se ocupa con la mayor y se reparte por peso.
            float claimSum = 0.0, claimMax = 0.0;
            float biomes[HARUKA_BIOMES];
            const uint present = fert > 0.0 ? harukaSoftBiomes(elev, slope, vClimate.y, hum, biomes) : 0u;   // sobre lo construido, nada
            bool haveClump = false; uint clumpOf = 0u; float clump = 1.0;
            for (int k = 0; k < nk; ++k) {
                dens[k] = 0.0;
                const bool ranked = uFc[k].law.x > 0.5;
                if ((ranked ? gone : farW) <= 0.001) continue;
                if (depth > uintBitsToFloat(uFc[k].ids.w)) continue;   // como la siembra: más agua de la que aguanta
                const float map = uFc[k].law.y > 0.5 ? mapD : 1.0;
                if (map <= 0.0) continue;
                float rule = harukaBiomeShare(biomes, present, uFc[k].ids.x);
                if (uFc[k].law.z > 0.5 && mapD >= 0.5)   // donde el mapa pinta bosque, el bioma ES el bosque de esa temperatura
                    rule = harukaBiomeShare(biomes, present, uFc[k].ids.x & ~uFcForest.x)
                         + ((uFc[k].ids.x & forest) != 0u ? harukaBiomeShare(biomes, present, uFcForest.x) : 0.0);
                if (rule <= 0.0) continue;
                rule *= harukaCoverBands(uFc[k].bandA, uFc[k].bandB, uFc[k].bandC, elev, slope, vClimate.y, hum);
                if (rule <= 0.0) continue;
                // La mancha es de la CAPA: sus variantes (conífera, frondosa…) van seguidas y la comparten.
                if (!haveClump || uFc[k].ids.z != clumpOf) {
                    clump = harukaClumpFactor(dirF, double(uFcMisc.x), uFc[k].bandC.z, uFc[k].bandC.w, int(uFc[k].ids.z));
                    clumpOf = uFc[k].ids.z; haveClump = true;
                }
                rule *= clump * fert;
                if (rule <= 0.0) continue;
                dens[k] = harukaInstanceDensity(rule * map, uFc[k].dens.x, uFc[k].dens.y, coverThickM);
                if (uFc[k].dens.w > 0.5) { claimSum += dens[k]; claimMax = max(claimMax, dens[k] * uFc[k].dens.z); }
            }
            // EL GRANO: las matas son sueltas y el manto pintado, liso; por eso se distinguían. En un trozo de suelo del tamaño del
            // píxel caen n matas de media y ±√n al azar: el manto varía lo mismo, anclado al mundo. De lejos caben tantas en
            // cada píxel que se alisa solo, así que no tiene distancia de final.
            const float gOct  = log2(max(2.0 * d / uFcPx.x, 0.0625)), gCell = exp2(floor(gOct));
            const dvec3 gPos  = (dvec3(vFragPos) - dvec3(uCenter.xyz) - dvec3(uCenterLo.xyz)) / double(gCell);
            const ivec3 g0 = ivec3(floor(gPos)), g1 = ivec3(floor(gPos * 0.5LF));
            const float grain = 2.0 * mix(harukaHashFloat(g0.x, g0.y, g0.z, 71), harukaHashFloat(g1.x, g1.y, g1.z, 72), fract(gOct)) - 1.0;
            float open = 1.0;   // lo que queda sin tapar (primero lo más alto: así vienen ordenadas)
            for (int k = 0; k < nk; ++k) {
                if (dens[k] <= 0.0) continue;
                const bool  ranked = uFc[k].law.x > 0.5;
                const float dk = uFc[k].dens.w > 0.5 ? dens[k] * min(claimMax / claimSum, 1.0) : dens[k];
                const float gAmp = uFc[k].law.w > 0.0 ? min(1.7 / (gCell * exp2(fract(gOct)) * sqrt(max(uFc[k].law.w * dk, 1e-3))), 0.9) : 0.0;
                const float w = open * harukaCanopyCover(uFc[k].look.w * dk * (1.0 + gAmp * grain), uFc[k].mat.x, cosV) * (ranked ? gone : farW);
                farLeaf += w * uFc[k].look.rgb * (1.0 + 0.15 * gAmp * grain); farMat += w * uFc[k].mat.yzw;
                farNy += w * uFc[k].mat.x;
                open -= w;
            }
            const float cov = 1.0 - open;
            if (cov > 1e-4) { farLeaf /= cov; farMat /= cov; farNy /= cov; }
            farHide = cov * (1.0 - vCrater);   // en un cráter la tierra está desnuda
        }
    }
    if (dbg == 17) { fragColor = vec4(farHide, farW * 0.5, uFcMisc.w > 0.5 ? 0.25 : 0.0, 1.0); return; }

    if (vCrater > 0.0) {
        const float lum = dot(col, vec3(0.299, 0.587, 0.114));
        col = mix(col, vec3(0.20, 0.15, 0.11) * (0.6 + 0.8 * lum / max(dot(col, vec3(0.333)), 0.05)), vCrater * 0.85);
    }
    // `harukaTerrainAlbedo` MODIFICA `n` con el normal map, asi que la iluminacion va despues.
    // Low-poly: la luz directa con la normal de CARA y banda ancha, conservando el detalle que el
    // normal map haya puesto en `n`. De lejos se funde a la suave (triángulos subpíxel = ruido).
    const float facet = harukaTerrainFacet(dist);
    const vec3  nForm = harukaLightingNormal(nSmooth, vFragPos, -vFragPos / max(dist, 1e-3), facet);
    const vec3  nLit  = harukaCarryDetail(nForm, nSmooth, n);
    const vec3  sunL  = normalize(uLightDir.xyz);
    const float ndl   = dot(nForm, sunL);
    const float d     = harukaFacetBand(max(ndl, 0.0), ndl, facet) * harukaDetailLight(dot(nLit, sunL), ndl);
    // ── LA LUZ, POR FISICA (lib/sky_light.glsl) ─────────────────────────────────────────────────
    // ⚠️ AQUI PONIA `col * (0.25 + 0.75 * d)`: ni color ni intensidad del Sol, ni Luna, ni cielo — el
    // suelo brillaba igual a mediodia que a medianoche. Ahora: el Sol que llega tras el aire por la
    // banda low-poly de siempre, la Luna, y el cielo y el suelo como ambiente; todo expuesto.
    const vec3 upN = normalize(vUp);
    const float hM = max(vClimate.x * 1000.0, 0.0);   // la luz de ESTE sitio (lib/sky_light.glsl: harukaSunAt)
    const vec2  fS = harukaSkyCoords(upN);             // el Sol y la Luna sobre su horizonte, una vez
    const vec3 E = harukaSunAtF(fS, hM) * d
                 + harukaMoonAtF(fS, hM) * max(dot(nLit, uSkyMoonDir.xyz), 0.0)
                 + harukaSkyAmbientAtF(nLit, upN, fS, hM)
                 + harukaLamp(nLit, vFragPos);
    vec3 lit = harukaLit(col, E);
    // LA CUBIERTA DE LEJOS, sobre el suelo ya iluminado: hojas con la luz de las hojas, no un tinte del suelo.
    if (farHide > 0.002) {
        lit = mix(lit, harukaCanopyShade(farLeaf, farNy, farMat, normalize(-vFragPos), upN, fS, hM, vFragPos), farHide);
    }
    // ── 15 = COTA SOBRE EL NIVEL DEL MAR (vista de edición del IDE): ver lib/sea_tint.glsl. La cota
    // es `r − R` en DOUBLE, como las vistas 11/14.
    if (dbg == 15) {
        const dvec3 relS = dvec3(vFragPos) - dvec3(uCenter.xyz) - dvec3(uCenterLo.xyz);
        fragColor = vec4(harukaSeaTint(float(length(relS) - double(uMisc.x)), d), 1.0);
        return;
    }
    // El aire de en medio: lo lejano se funde con el cielo de esa dirección (lib/aerial.glsl).
    // ⚠️ Con la ALTITUD del fragmento (`vClimate.x`, km): desde orbita el rayo cruza unos km de
    // aire, no cientos (ver lib/aerial.glsl: "en orbita esta todo en blanco").
    lit = harukaAerialSky(lit, vFragPos);
    fragColor = vec4(lit, 1.0);
}
