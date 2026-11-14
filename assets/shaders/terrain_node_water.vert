#version 460 core
#extension GL_GOOGLE_include_directive : require
#extension GL_ARB_gpu_shader_fp64      : require
/**
 * @file terrain_node_water.vert
 * @brief EL AGUA SOBRE EL QUADTREE DEL TERRENO. Mata el ultimo resto del clipmap.
 *
 * ── QUE SUSTITUYE, Y POR QUE ────────────────────────────────────────────────────────────────────
 *
 * El mar cercano no tenia geometria propia: reusaba `m_ringGridVB`, la rejilla CUADRADA que dejo el
 * clipmap del terreno al borrarse, con sus `ClipParams` por anillo y anclada bajo la camara. De ahi
 * colgaban todos sus defectos de sitio:
 *
 *   · CUADRADA con desvanecido RADIAL: la ola vivia en un disco inscrito y las esquinas (x1,41 mas
 *     lejos) se dibujaban planas. Geometria pagada y tirada.
 *   · ANCLADA A LA CAMARA: no movia la ola —el campo es funcion de la posicion del mundo— pero si el
 *     muestreo, y obligaba a mantener el marco, los anillos y sus UBOs solo para el agua.
 *   · UNA LEY DE LOD PROPIA (`4 m por segmento`, desvanecida a ojo entre 1200 y 9000 m) que no se
 *     hablaba con la del terreno y que, medida, dibujaba ola a plena amplitud sobre quads de 1 024 m.
 *
 * Aqui el agua usa EL MISMO nodo que el terreno: mismas instancias, mismo grid de vertices, mismo
 * direccionamiento entero por (cara, nivel, i, j) y el mismo LOD por error en pantalla. El agua deja
 * de tener sitio propio: esta donde esta el terreno, que es lo unico que tiene sentido.
 *
 * ── LO QUE ESTE SHADER **NO** HACE, A PROPOSITO ─────────────────────────────────────────────────
 *
 * Ni mapa de alturas del nodo, ni caida a ancestro, ni geomorph. El agua es una LAMINA: su cota no
 * sale del relieve del nodo sino del campo de agua (mar + lago horneado), asi que las 400 lineas que
 * `terrain_node.vert` dedica a leer el texel correcto de la cadena de ancestros aqui no pintan nada.
 * Por eso es un shader aparte y no un modo del otro: compartir el fichero habria significado meter
 * un `if` en el shader mas delicado del motor para no usar el 80 % de lo que hace.
 *
 * ⚠️ T-JUNCTIONS: no se cose. Dos nodos vecinos con stride distinto dejan una grieta del orden de la
 * sagita de la ola sobre un vano — milimetros sobre una superficie suave y continua en el mundo (la
 * fase de Gerstner depende solo de la posicion, asi que los dos lados evaluan LO MISMO donde
 * coinciden). En el terreno eso valia metros y por eso alli si se cose.
 */
#include "lib/backend.glsl"          // INSTANCE_INDEX: gl_InstanceID en GL, gl_InstanceIndex en Vulkan
#include "lib/cube_face.glsl"        // harukaCubeFaceToDir
#include "lib/terrain_detail.glsl"   // harukaSampleHeightField / harukaEquirectUV
#include "lib/ocean_params.glsl"     // harukaSeaLevelM, harukaWaveAt
#include "lib/ocean_wave.glsl"       // harukaGerstner
#include "lib/inland_water.glsl"     // harukaWaterLevelAt (mar + lago horneado + parche)
#include "lib/node_surface_view.glsl" // harukaNodeViewAt: la cota del agua de columnas por nodo
#include "lib/vox_cut.glsl"           // harukaVoxCutLookup
#include "lib/surface_bowls.glsl"     // harukaSurfaceBowls: los cráteres hunden también el FONDO
#include "lib/open_sea.glsl"          // harukaOpenSeaAt: el mar de viento de agua honda (HOS, bandas)

layout(location = 0) in vec2 aTexel;

layout(std140, binding = 0) uniform NodeDraw {
    mat4  uMVP; vec4 uCenter; vec4 uCenterLo; vec4 uLod; ivec4 uGrid; ivec4 uEdgeUnused;
    vec4  uMisc;        // x = radio del planeta · y = ¿hay bake equirect? · w = ¿hay campo de cubo?
    vec4  uShade;
    vec4  uTexAnchor;
    vec4  uLightDir;
    vec4  uAerial;      // x = 1/L extinción por metro · y = día (ver lib/aerial.glsl)
    vec4  uStrideRamp;  // rampa del mapa por zancada: x = radio zancada 1 · y = fracción de rampa ·
                        // z = vertexPx/errorPx · w = celda fina de colisión (ver nodeStrideMapF)
};
struct NodeInst { ivec4 node; ivec4 edge; ivec4 slot; vec4 misc; };
layout(std430, binding = 2) readonly buffer Insts { NodeInst uInst[]; };
layout(binding = 16) uniform sampler2D uHeightTex;
// La ventana de recorte del campo volumétrico (ver `terrain_node.frag`): aquí se lee el LECHO.
layout(binding = 17) uniform sampler2D uVoxCut;
layout(std140, binding = 3) uniform VoxCut {
    mat4 uVoxCutSpace;
    vec4 uVoxCutInfo;
    mat4 uVoxCutFineSpace;   // the fine window (lib/vox_cut.glsl): position relative to the eye -> uv
    vec4 uVoxCutAtlas;       // where each window sits in the cut texture (lib/vox_cut.glsl)
};

layout(location = 6) out float vSheet;   // 1 = lake sheet (cut by the terrain's depth, not discarded)
layout(location = 0) out vec3  vNormal;
layout(location = 1) out vec3  vFragPos;
layout(location = 2) out float vDepth;    // profundidad del agua: < 0 = tierra, el fragmento descarta
layout(location = 3) out float vFoam;
layout(location = 4) flat out int vWStride;   // vista 4 (HARUKA_TERRAIN_V5_DEBUG): color por zancada, tambien el agua
layout(location = 5) flat out int vWLevel;
// Para las olas que la malla no lleva, por píxel (`harukaWaveSlopeResidual`): el quad del nodo y el fetch.
layout(location = 7) flat out float vQuadM;
layout(location = 8) out float vFetch;
layout(location = 11) out vec3  vSeaG;
layout(location = 12) flat out float vColCell;   // la celda de las columnas del nodo (m)   // pendiente del mar abierto en el vértice (el fragmento la cambia por la suya)
layout(location = 10) flat out float vFromState;   // 1 = la superficie es la del estado (columnas): sin olas escritas
layout(location = 9) out float vBed;      // fondo SUAVE bajo el agua en reposo: lleva la fase (`harukaTrainPhase`)

void main() {
    const NodeInst I = uInst[INSTANCE_INDEX];
    const int   stride = 1 << I.slot.z;
    const int   cells  = uGrid.y;

    // ── EL TEXEL, CON LA ZANCADA DEL NODO ───────────────────────────────────────────────────────
    // El grid de vertices es el mismo que el del terreno; la zancada lo diezma. Se recorta al rango
    // para que el borde caiga EXACTAMENTE en la arista del nodo y no se pase.
    const ivec2 t = ivec2(min(int(aTexel.x) * stride, cells),
                          min(int(aTexel.y) * stride, cells));

    // ── COORDENADA DE CARA DESDE ENTEROS, gemelo de `nodeTexelFaceCoord` ────────────────────────
    // Numerador entero, UNA division, sin float por el camino: es lo que hace que dos nodos vecinos
    // coincidan BIT A BIT en su arista compartida.
    precise double cellsD = double(cells);
    precise double den    = double(1u << uint(I.node.y)) * cellsD;
    precise double lx     = -1.0LF + 2.0LF * ((double(I.node.z) * cellsD + double(t.x)) / den);
    precise double ly     = -1.0LF + 2.0LF * ((double(I.node.w) * cellsD + double(t.y)) / den);
    const dvec3  dirD = harukaCubeFaceToDir(I.node.x, lx, ly);
    const vec3   dir  = vec3(dirD);

    const float R = uMisc.x;

    // ── EL SUELO PRIMERO, QUE LA COTA DEL AGUA DEPENDE DE EL ───────────────────────────────────
    //
    // El orden importa: el parche dinamico publica METROS DE LAMINA, no cota, y se apoya en ESTE
    // suelo (ver `harukaInlandWaterDepthAt`). Calcular el nivel antes obligaria a restar dos suelos
    // distintos, que es de donde salio la pelicula blanca.
    //
    // ── LA PROFUNDIDAD, contra EL SUELO QUE SE DIBUJA (bake + relieve) ─────────────────────────
    //
    // ⚠️ AQUI ESTABA EL AGUA QUE ATRAVESABA EL CERRO. Esto restaba `baseH`, el bake equirect A PELO,
    // y decia en su titulo que era "el MISMO bake que dibuja el terreno y que pisa la fisica". NO LO
    // ERA: el nodo le suma `harukaTerrainDetail` encima (`terrain_node.comp`, el bloque de `uMisc.z`)
    // y `sampleTerrainHeight` —la fisica, y el suelo con el que el fluido MIDE su lamina— tambien.
    //
    // Las dos puntas de la cadena median con campos distintos, asi que la resta acumulaba el relieve
    // entero. La cota que publica el parche de aguas someras es `suelo_COMPLETO + charco`
    // (`FluidHost.cpp`, "publicar la superficie del agua interior"), de modo que aqui salia:
    //
    //     profundidad = (bake + relieve + charco) − bake = relieve + charco
    //
    // Un charco de 5 cm sobre una ladera con 60 m de relieve se dibujaba como 60 m de agua, y esa
    // lamina plana se extendia hasta donde el BAKE subia por encima de ella — cortando el cerro de
    // verdad, con el borde recto donde acaba el soporte del parche. Reportado como "agua dinamica en
    // terreno sin agua inicial, con forma de cuadrado, que se mueve": el cuadrado es el parche de
    // 420 m anclado bajo el jugador, y lo que lo hacia visible era esta resta.
    //
    // El relieve llega a ±915 m (ver la nota de las dos octavas continentales en
    // `lib/terrain_detail.glsl`), y `harukaSeaLevelAttenuation` solo lo apaga por debajo de 5 m de
    // cota — por eso el MAR (nivel 0) se veia bien y el agua interior no. El sintoma vivia entero en
    // los lagos, los rios y el parche.
    //
    // ⚠️ LA BANDERA SALE DE LA PROPIA TEXTURA, NO DE `uMisc.y`. Ese flag lo escribe el pase de
    // TERRENO para SU textura de altura, y el agua ata la suya: con un cuerpo donde el terreno no
    // tenia bake pero el agua si, `uMisc.y` valia 0, `baseH` salia 0, la profundidad 0 y **el agua se
    // descartaba entera**. Lo cazo `testNodeWaterDraws` con 0 pixeles en las dos pasadas. El relleno
    // que se ata cuando no hay bake es de 1x1, asi que el tamano lo distingue sin ambiguedad.
    const ivec2 hSize = textureSize(uHeightTex, 0);
    const float baseH = (hSize.x > 2)
                      ? harukaSampleHeightField(uHeightTex, hSize, harukaEquirectUV(dir))
                      : 0.0;

    // El relieve, con EL MISMO orden de operaciones que `terrain_node.comp` —incluido el tope de "el
    // detalle no hunde tierra bajo el mar"—, para que la orilla que se ve sea la del suelo que se ve.
    //
    // ⚠️ EL CORTE ES EL DEL VANO DIBUJADO (texel x ZANCADA), NO EL TEXEL DEL NODO. Es la diferencia
    // entre que la lamina se apoye en el suelo o flote sobre el. Con `stride > 1` el terreno NO
    // dibuja su propio mapa: lee el del ANCESTRO `log2(stride)` niveles arriba, que se horneo con el
    // corte `texel x stride`. Cortando mas fino, el agua seca se apoyaba en un relieve que el terreno
    // no dibuja —el fino— y quedaba por ENCIMA de la superficie real: lamina en el aire. Es el mismo
    // error que mide `v5 F3` por zancada (0,0752 m con stride 1 · 0,1260 con 2 · 0,3857 con 4), y con
    // el corte del vano desaparece por construccion en el interior del nodo.
    const float quadM = float(uLod.z) / float(1 << I.node.y) / float(cells) * float(stride);
    // ── Y CON LA RAMPA DEL MAPA POR ZANCADA, COMO EL TERRENO ───────────────────────────────────
    // `terrain_node.vert` ya no lee el mapa de la zancada a secas: mezcla el mapa `floor(fMap)` con
    // el siguiente por la distancia del vertice (gemelo de `nodeStrideMapF`; ver
    // `TERRAIN_NODE_STRIDE_RAMP`). El fondo del agua tiene que ser ESE, o la lamina se apoya en un
    // suelo distinto del que se dibuja justo en la rampa: aqui se evaluan los dos cortes y se
    // mezclan igual. La segunda evaluacion solo se paga dentro de la rampa (`fracMap > 0`).
    int   iMap = I.slot.z;
    float fracMap = 0.0;
    // Los ruidos del detalle, UNA vez para los tres cortes que siguen (ver `harukaTerrainDetailNoises`):
    // la guarda es el corte mas fino que se puede pedir, el texel del nodo a la zancada del vertice
    // (`iMap >= I.slot.z`), asi que ningun ruido se evalua para pesarlo a cero.
    float detN[7];
    if (hSize.x > 2)
        harukaTerrainDetailNoises(dirD, double(R) + double(baseH),
                                  float(uLod.z) / float(1 << I.node.y) / float(cells) * float(stride), detN);
    {
        // La distancia AL TERRENO, como el vertice del terreno (que la mide a su mapa del abuelo:
        // corte a 4 texeles). Aqui, el campo analitico al mismo corte; la diferencia entre los dos
        // es la interpolacion bilineal del mapa, centimetros, que en la ley son ~1e-4 de mapa.
        float hElev = baseH;
        if (hSize.x > 2) {
            const float quad4 = float(uLod.z) / float(1 << I.node.y) / float(cells) * 4.0;
            float d4 = harukaTerrainDetailFrom(detN, quad4) * harukaSeaLevelAttenuation(baseH);
            if (baseH > 0.0 && d4 < -baseH) d4 = -baseH;
            hElev = baseH + d4;
        }
        const float dist     = max(length(dir * (R + hElev) + uCenter.xyz + uCenterLo.xyz), 1.0);
        const float texOwn   = float(uLod.z) / float(1 << I.node.y) / float(cells);
        const float collWant = max(uStrideRamp.w, dist / float(cells / 2)) / max(texOwn, 1e-9);
        float clampC;
        if (uStrideRamp.y <= 0.0) {
            clampC = (dist <= uStrideRamp.x) ? 1.0 : (dist <= 2.0 * uStrideRamp.x) ? 2.0 : 4.0;
        } else {
            float f = 0.0;
            for (int k = 0; k < 2; ++k) {
                const float D = uStrideRamp.x * exp2(float(k));
                f += clamp((dist - D * (1.0 - uStrideRamp.y)) / (D * uStrideRamp.y), 0.0, 1.0);
            }
            clampC = exp2(f);
        }
        const float want = min(min(uStrideRamp.z, collWant), clampC);
        float f = clamp(log2(max(want, 1.0)), 0.0, 2.0);
        if (dist > 2.0 * uStrideRamp.x) {            // el corte continuo, como el terreno
            const float texelPx = texOwn / max(dist * uLod.x, 1e-12);
            f = max(f, min(log2(max(uStrideRamp.z * uLod.y / max(texelPx, 1e-9), 1.0)), 6.0));
        }
        const float fEff = max(f, float(I.slot.z));
        iMap    = int(floor(fEff));
        fracMap = fEff - float(iMap);
        if (iMap >= 6) { iMap = 6; fracMap = 0.0; }
    }
    const float quadOwn = float(uLod.z) / float(1 << I.node.y) / float(cells) * exp2(float(iMap));
    float groundH = baseH;
    if (hSize.x > 2) {
        float det = harukaTerrainDetailFrom(detN, quadOwn);
        if (fracMap > 0.0)
            det = mix(det, harukaTerrainDetailFrom(detN, quadOwn * 2.0), fracMap);
        det *= harukaSeaLevelAttenuation(baseH);
        if (baseH > 0.0 && det < -baseH) det = -baseH;
        groundH = baseH + det;
    }

    // ── EL LECHO BAJO UNA BOCA DE CUEVA ─────────────────────────────────────────────────────────
    // El suelo del agua no es el heightfield donde hay boca: es el fondo del foso (canal G de la
    // ventana de recorte, en metros). Así una lámina que cubra la boca se dibuja DENTRO, apoyada en
    // el lecho, y una que quede por debajo del lecho no se dibuja. Misma ventana que recorta el suelo.
    const vec3  posRelEye = dir * R + uCenter.xyz;
    if (uVoxCutInfo.x > 0.5) {
        // The fine window too: a pit dug near the eye has its bed in tenths of a metre.
        bool inside;
        const vec4 vc = harukaVoxCutLookup(uVoxCut, uVoxCutSpace, uVoxCutFineSpace, uVoxCutInfo, uVoxCutAtlas, posRelEye + uCenterLo.xyz, true, inside);
        if (inside && vc.r > 0.5) groundH -= harukaVoxCutBedM(vc);
    }

    // ── LOS CRÁTERES, TAMBIÉN BAJO EL AGUA ──────────────────────────────────────────────────────
    // ⚠️ AQUÍ FALTABAN. El terreno hunde el cuenco (`terrain_node.vert`) y la física también
    // (`TerrainSampler::heightAt` suma `surfaceDeltaM`), pero el agua medía su profundidad contra el
    // suelo SIN el hoyo: un cráter en el fondo del mar se dibujaba con el agua de antes, y uno en la
    // playa que bajaba de la cota del mar se quedaba seco a la vista mientras el cuerpo nadaba en él.
    // Mismo punto que el terreno (el suelo, en double y con `uCenter` partido): en float, a radio
    // terrestre, el error es de medio metro, del tamaño del propio hoyo.
    {
        precise dvec3 pG = dirD * (double(R) + double(groundH)) + dvec3(uCenter.xyz);
        vec3  bowlG;
        float bowlW;
        groundH += harukaSurfaceBowls(vec3(pG) + uCenterLo.xyz, bowlG, bowlW);
    }

    // ── Y AHORA SI, LA COTA DEL AGUA, en UNA respuesta ─────────────────────────────────────────
    // Con vista de COLUMNAS (`I.misc.w` = su hueco en el atlas) es ella: el agua simulada del planeta,
    // la misma que nada la física. Sin vista (aún no hecha, o el agua de columnas apagada), lo de
    // antes: mar, lago horneado, ventana o parche.
    const int   colSlot = int(I.misc.w);
    // EL AGUA DESDE SU ESTADO (Andoni, 2026-10-19/23: un solo render y una sola física; las olas salen
    // de la física, no se escriben). Con vista de columnas la superficie ES la de las columnas: ni
    // trepada (`harukaSwash`) ni Gerstner encima. Lo que las columnas resuelven (olas de ≥ 2 celdas,
    // resaltos, mareas, lo que entra al cavar) es lo que se ve; el mar de viento lo pondrá HOS. Sin
    // vista, lo de antes.
    const bool  fromState = colSlot >= 0;
    const float level = fromState ? harukaNodeViewAt(colSlot, vec2(t) / float(cells))
                                  : harukaWaterLevelAt(posRelEye, dir, harukaSeaLevelM(), groundH);

    const float depthRest0 = level - groundH;
    // El FONDO SUAVE (`HARUKA_PHASE_BED_M`, sin el rizo fino), el que lleva la FASE de la ola: con el
    // fondo del vertice la fase saltaba de uno a otro. Mismo orden que `groundH` y que la fisica
    // (`TerrestrialPlanet::sampleHeight(dir, OCEAN_PHASE_BED_M)`); sin crateres ni cuevas, y medido
    // desde el agua EN REPOSO (si siguiera a la trepada, la fase latiria con ella).
    float bedM = HARUKA_NO_BED;
    if (hSize.x > 2) {
        float detP = harukaTerrainDetailFrom(detN, HARUKA_PHASE_BED_M) * harukaSeaLevelAttenuation(baseH);
        if (baseH > 0.0 && detP < -baseH) detP = -baseH;
        bedM = level - (baseH + detP);
    }
    vBed = bedM;
    const float fetchHere  = harukaWaterFetchAt(posRelEye, dir);

    // ── LA TREPADA (swash): la lamina sube y baja por la arena ──────────────────────────────────
    // ⚠️ ESTO FALTABA DESDE QUE EL AGUA PASO A LOS NODOS, y por eso la orilla que se VE estaba quieta
    // con cualquier viento. La fisica (`PlanetarySystem::sampleWaterSurface`) si la aplicaba —su nota
    // dice "MISMO ORDEN QUE ocean.tese"—, pero `ocean.tese` se borro con el clipmap y la llamada no se
    // llevo al pase de nodos: se nadaba una orilla que no se dibujaba. Mismo orden que la fisica:
    // primero trepa la lamina (solo donde hay agua en reposo) y la ola se evalua sobre la profundidad
    // ya trepada. Fase desde el ANCLA del mar, en double como el resto del vertice.
    float swash = 0.0;
    if (!fromState && depthRest0 > 0.0) {
        precise dvec3 pLv = dirD * (double(R) + double(level)) + dvec3(uCenter.xyz);
        const vec3 wpRest = vec3(pLv) + uCenterLo.xyz - uOceanAnchor.xyz;
        swash = harukaSwash(depthRest0, wpRest, dir, harukaOceanTime(), fetchHere, bedM);
    }
    // EL MAR ABIERTO (HOS, `World/Water/OpenSea`): el mismo agua, la parte que las columnas de este nodo no pueden
    // contener (su celda, `I.misc.z`), encima de ellas. Lo que sí pueden ya lo llevan (relajadas hacia él en su
    // frontera, H5). Lo mismo que suma la colisión (`OpenSea::elevationAt`).
    float seaEta = 0.0;
    vec3  seaG   = vec3(0.0);
    if (fromState && depthRest0 > 0.0 && harukaOpenSeaOn()) {
        precise dvec3 pLs = dirD * (double(R) + double(level)) + dvec3(uCenter.xyz);
        const vec3 wpSea = vec3(pLs) + uCenterLo.xyz - uSeaAnchor.xyz;
        seaEta = harukaOpenSeaAt(wpSea, dir, I.misc.z, 1e6, seaG);   // la malla no lleva lo de la escalera: el píxel sí
    }
    const float levelSw   = level + swash + seaEta;
    const float depthRest = levelSw - groundH;
    vDepth = depthRest;

    // ── Y LA COTA A LA QUE SE DIBUJA EL VERTICE, QUE NO ES LA MISMA ─────────────────────────────
    //
    // ⚠️ AQUI ESTABAN LOS CUBOS. `harukaWaterLevelAt` devuelve `max(nivelDelMar, agua interior)`, asi
    // que un vertice SIN agua interior no devuelve "no hay agua": devuelve **la cota 0**. El
    // fragmento lo descarta (`vDepth <= 0`) y por eso parecia inofensivo — pero el VERTICE ya se
    // habia colocado ahi. Un charco a 1 025 m rodeado de vertices secos generaba triangulos que
    // caian de 1 025 m a 0 m: una CORTINA vertical de agua colgando del charco hasta el nivel del
    // mar. Lo que se ve de esa cortina es la parte con `vDepth > 0` mas lo que el terreno no tapa:
    // una caja con la cara de arriba rizada por Gerstner y paredes verticales. Reportado como
    // "aparecen cubos con relieve en la cara superior" y como "estela hacia abajo" — la estela es la
    // cortina cayendo por la ladera.
    //
    // El arreglo no toca el criterio: `vDepth` sigue siendo `nivel - suelo` y sigue descartando. Lo
    // que se corrige es la GEOMETRIA — en seco el vertice se apoya en el suelo en vez de desplomarse
    // al nivel del mar, asi que el borde del agua es una cuña que muere en la orilla y no una pared.
    //
    // ⚠️ EL MAR NO CAMBIA: alli `level` es 0 y `groundH` es negativo, o sea `max` = 0, el mismo
    // vertice de siempre. Por eso el oceano nunca enseño cubos y el agua interior si.
    // ⚠️ AND ON THE SHORE OF A LAKE, THE SHEET STAYS AT THE LAKE'S LEVEL (11-10). The lake window
    // carries the level a little past the shore (`lakeWindowGpuRG`); a dry vertex there is drawn AT
    // that level — under the ground — and the fragment does not discard it, so the DEPTH TEST against
    // the terrain cuts the shoreline per pixel. Before, the shore was where the interpolated depth
    // crossed zero, against a neighbour with the sea's level (0 m): straight-edged lakes drawn by the
    // 62 m texels and the water mesh (Andoni's capture). Only lakes from the window: the sea and the
    // global bake keep their rule, and far from any lake this is the same `max(level, groundH)`.
    const float lakeLv = harukaWindowLakeAt(dir);
    const bool  sheet  = lakeLv > HARUKA_NO_INLAND && lakeLv >= level - 1e-3;
    vSheet = sheet ? 1.0 : 0.0;
    const float drawLevel = sheet ? level : max(levelSw, groundH);

    // ── LA PENDIENTE DEL FONDO, para que la ola REFRACTE ────────────────────────────────────────
    //
    // Unitario en el plano tangente hacia agua MENOS profunda. Sale del MISMO campo del que sale la
    // profundidad (`uHeightTex`, bilineal), asi que la ola gira por el fondo que de verdad tiene
    // debajo y no por otro. Cuatro muestras, diferencias centradas en las dos tangentes.
    //
    // ⚠️ EL PASO ES UN TEXEL DEL BAKE, y sigue siendo lo correcto AQUI aunque la PROFUNDIDAD ya lleve
    // relieve (ver arriba). Lo que refracta una ola es la forma del fondo a la escala de su longitud
    // de onda —decenas de metros—, no el rizado del relieve fino: el campo base es justo esa escala.
    // Un paso mas fino giraria las crestas con detalle que la ola no puede sentir.
    vec3 slope = vec3(0.0);
    if (!fromState && hSize.x > 2) {
        vec3 s1 = normalize(abs(dir.y) < 0.99 ? cross(dir, vec3(0,1,0)) : cross(dir, vec3(1,0,0)));
        vec3 s2 = cross(dir, s1);
        float e = 6.2831853 / float(hSize.x);          // un texel de longitud, en radianes
        float h1p = harukaSampleHeightField(uHeightTex, hSize, harukaEquirectUV(normalize(dir + s1*e)));
        float h1m = harukaSampleHeightField(uHeightTex, hSize, harukaEquirectUV(normalize(dir - s1*e)));
        float h2p = harukaSampleHeightField(uHeightTex, hSize, harukaEquirectUV(normalize(dir + s2*e)));
        float h2m = harukaSampleHeightField(uHeightTex, hSize, harukaEquirectUV(normalize(dir - s2*e)));
        vec3 g = s1 * (h1p - h1m) + s2 * (h2p - h2m);  // hacia el fondo que SUBE = hacia la orilla
        float gl = length(g);
        slope = (gl > 1.0e-6) ? (g / gl) : vec3(0.0);  // nulo = fondo llano = sin refraccion
    }

    // ── LA OLA ──────────────────────────────────────────────────────────────────────────────────
    //
    // ⚠️ EL `quad` SALE DEL NODO, y ese es medio motivo de esta migracion. `harukaGerstner` apaga
    // cada tren cuando su longitud baja de dos quads (Nyquist); con la rejilla del clipmap ese dato
    // habia que reconstruirlo replicando su ley, y aqui es sencillamente el paso del nodo.
    // ⚠️ LA POSICION EN DOUBLE Y CON `uCenter` PARTIDO, igual que el terreno y por lo mismo: en float
    // el ulp a radio terrestre son 0,5 m, o sea que el agua temblaria al mover la camara. Ver la nota
    // larga de `terrain_node.vert`.
    precise dvec3 pRel = dirD * (double(R) + double(drawLevel)) + dvec3(uCenter.xyz);
    const vec3 posRel = vec3(pRel) + uCenterLo.xyz;   // relativa al OJO, exacta al milimetro

    // ⚠️ LA OLA SE EVALUA EN LA POSICION RELATIVA AL ANCLA DEL MAR, NO EN `dir * R`. La fase es
    // `k * dot(D, x) - w * t` con `D` en el plano tangente de `dir`; con `x = dir * R` ese producto
    // es CERO en todo el mar y la fase valia `-w*t` en todas partes: el oceano entero subia y bajaba
    // en bloque y "las olas" eran el ruido de float de un producto escalar a 6,4e6 m (medido: sigma
    // espacial de la cota 1 cm contra 62 cm en marco plano). Ver `OceanState::phase`.
    const vec3 wp = posRel - uOceanAnchor.xyz;
    vec3  n  = dir;
    float foam = 0.0;
    vec3  disp = vec3(0.0);
    if (fromState && depthRest > 0.0) {
        // LA NORMAL DE LA PROPIA SUPERFICIE: diferencias centradas a una celda de columna en cada eje
        // del nodo. Las tangentes, con el punto EXACTO del cubo (double) más lo que sube el agua; una
        // vecina seca toma la cota de aquí (la orilla no inventa pendiente hacia −∞).
        const int    cc = max(cells / HARUKA_VIEW_CELLS, 1);   // téxeles del nodo por celda de columna
        precise double cl = 2.0LF * double(cc) / den;
        const vec2  fC = vec2(t) / float(cells), dF = vec2(float(cc) / float(cells), 0.0);
        float hxp = harukaNodeViewAt(colSlot, fC + dF.xy), hxm = harukaNodeViewAt(colSlot, fC - dF.xy);
        float hyp = harukaNodeViewAt(colSlot, fC + dF.yx), hym = harukaNodeViewAt(colSlot, fC - dF.yx);
        if (hxp < HARUKA_VIEW_NONE * 0.5) hxp = level;
        if (hxm < HARUKA_VIEW_NONE * 0.5) hxm = level;
        if (hyp < HARUKA_VIEW_NONE * 0.5) hyp = level;
        if (hym < HARUKA_VIEW_NONE * 0.5) hym = level;
        const vec3 tx = vec3((harukaCubeFaceToDir(I.node.x, lx + cl, ly) - harukaCubeFaceToDir(I.node.x, lx - cl, ly)) * double(R))
                      + dir * (hxp - hxm);
        const vec3 ty = vec3((harukaCubeFaceToDir(I.node.x, lx, ly + cl) - harukaCubeFaceToDir(I.node.x, lx, ly - cl)) * double(R))
                      + dir * (hyp - hym);
        const vec3 nn = cross(tx, ty);
        n = (dot(nn, nn) > 1e-12) ? normalize(nn) * sign(dot(nn, dir)) : dir;
        n = normalize(n - seaG);   // + la pendiente del mar abierto (0 sin él)
    } else if (depthRest > 0.0) {
        disp = harukaGerstner(wp, dir, harukaOceanTime(), depthRest, fetchHere, quadM, 1.0,
                              slope, bedM, n, foam);
    }
    vNormal = n;
    vFromState = fromState ? 1.0 : 0.0;
    vSeaG = seaG;
    vColCell = I.misc.z;
    vFoam   = foam;
    vQuadM  = quadM;
    vFetch  = fetchHere;
    vWStride = I.slot.z;
    vWLevel  = I.node.y;

    vFragPos = posRel + disp;
    gl_Position = uMVP * vec4(vFragPos, 1.0);
}
