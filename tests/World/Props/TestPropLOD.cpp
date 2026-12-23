// ================================================================================================
// LOD de malla de los props (Tools/ProcGraph/TreeMesh.h, parámetro `detail`).
//
// Por qué hace falta un LOD si los props YA van instanciados
// ---------------------------------------------------------
// Instanciar ahorra DRAW CALLS, no trabajo de vértices. Medido con RenderDoc sobre un frame real:
// `glDrawElementsInstanced(1536, 6320)` es UN solo draw para los 6320 árboles —por el lado de la CPU
// ya está óptimo— pero la GPU ejecuta el vertex shader de los 512 triángulos POR INSTANCIA. Son
// 3,24 M de triángulos, el **85,8 % del frame**, y eso no lo cambia que vayan en un comando o en 6320.
//
// Lo que este banco fija
// ----------------------
//  1. COMPATIBILIDAD: detalle 1.0 da la malla de siempre, vértice a vértice. Sin eso, activar el LOD
//     habría cambiado el aspecto de todos los árboles ya colocados.
//  2. LA ENVOLVENTE NO CAMBIA. Es LA propiedad de un LOD usable: si la caja del árbol cambiara al
//     conmutar de nivel, el árbol daría un salto de tamaño a media distancia — el artefacto clásico.
//     Y no es teórico: las dos primeras versiones de esto encogían la copa un 33 % de ancho, y la
//     tercera la dejaba como una PESA (3,77 de ancho por 1,86 de fondo) al quedar dos blobs opuestos.
//     Los tres fallos los habría dejado pasar un test que solo contara triángulos.
//  3. La malla BAJA de verdad y de forma monótona: sin eso el LOD existe y no ahorra nada.
//  4. Sigue siendo determinista: misma semilla y mismo detalle ⇒ misma malla.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/Tools/ProcGraph/TreeMesh.h"
#include "Haruka/World/Props/PxLod.h"
#include "Haruka/World/Props/PropVolume.h"
#include "Haruka/Tools/ProcGraph/PropMesh.h"
#include <tuple>
#include "Haruka/World/Props/PropScatter.h"   // scatterPropsNear: el alcance del scatter
#include "Haruka/World/Terrain/TerrainPads.h"
#include "Haruka/World/Props/PropCollider.h"  // propTreeParams / propColliderParts por estilo

#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "Haruka/World/Props/InstancedObject.h"
#include "Haruka/Renderer/GPUInstancing.h"
#include <chrono>

using namespace Haruka::Tools::ProcGraph;

namespace {

struct Baked {
    size_t tris = 0, verts = 0, colors = 0, uvs = 0, parts = 0;
    glm::vec3 lo{0.0f}, hi{0.0f};
    bool ok = false;
};

Baked bakeAt(int seed, float detail) {
    Graph g;
    const int node = g.emplaceNode<TreeMeshNode>(seed, 6.5f, 0.35f, 1.0f, 8, detail);
    g.compile();
    TreeMeshData m;
    Baked b;
    if (!bakeTreeMesh(g, node, m)) return b;
    b.ok = true;
    b.tris = m.indices.size() / 3;
    b.verts = m.positions.size();
    b.colors = m.colors.size(); b.uvs = m.uvs.size(); b.parts = m.partId.size();
    b.lo = glm::vec3(1e9f); b.hi = glm::vec3(-1e9f);
    for (const glm::vec3& p : m.positions) { b.lo = glm::min(b.lo, p); b.hi = glm::max(b.hi, p); }
    return b;
}

/// Los niveles que el motor usa de verdad (`kLodDetail` en ApplicationRender.cpp). Si alguien los
/// cambia allí sin tocarlos aquí, el test deja de auditar lo que se dibuja — de ahí el comentario.
const float kLevels[3] = { 1.0f, 0.60f, 0.45f };


} // namespace

/// ⚠️ CADA VERTICE TIENE QUE TRAER SU COLOR, EN TODOS LOS NIVELES DE LOD.
///
/// `ApplicationRender.cpp` sube los vertices asi:
///     pv.color = (vi < tm.colors.size()) ? tm.colors[vi] : glm::vec3(1.0f);
/// El respaldo es **BLANCO**. Un LOD que devuelva menos colores que posiciones no falla, no avisa y
/// no rompe ningun test: simplemente pinta el prop de blanco. Andoni lo reporto mirando —los arboles
/// del fondo salen blancos y el de delante, coloreado— y eso es exactamente la firma de un LOD sin
/// colores. Lo mismo vale para uv y partId: `partId` de mas se lee como "parte 0", que al romper el
/// prop se lleva el objeto entero.
void test_prop_lod_attributes() {
    beginTest("prop_lod_attributes");
    std::printf("    nivel   vertices   colores   uv    partId\n");
    bool todos = true;
    for (int i = 0; i < 3; ++i) {
        const Baked b = bakeAt(1234, kLevels[i]);
        CHECK(b.ok, "el nivel hornea");
        if (!b.ok) { todos = false; continue; }
        std::printf("    %.2f    %8zu   %7zu   %4zu  %6zu%s\n",
                    kLevels[i], b.verts, b.colors, b.uvs, b.parts,
                    (b.colors == b.verts) ? "" : "   <- FALTAN COLORES: se dibuja BLANCO");
        if (b.colors != b.verts) todos = false;
    }
    CHECK(todos, "todos los niveles de LOD traen un color por vertice (si no, el prop sale BLANCO)");
}


// ================================================================================================
// EL ALCANCE DEL SCATTER ES REDONDO, NO CUADRADO.
//
// ⚠️ ESTE TEST NACE DE UN SINTOMA QUE NADIE PODIA VER: "se ve como hay un LOD cuadrado para
// maximizar el render de props en ese cuadrado". Era literal. Cada banda enumeraba un CUADRADO de
// semilado `radiusM` y cortaba por distancia de CHEBYSHEV, asi que en las diagonales los props
// llegaban `sqrt(2)` = 1,41 veces mas lejos que de frente, y el borde de la ultima banda era un
// cuadrado dibujado en el suelo.
//
// Ninguna prueba lo notaba: la suite entera paso igual antes y despues de arreglarlo. Por eso esto.
// ================================================================================================
namespace {
/// Campo llano y uniforme: aqui lo que se mide es la GEOMETRIA del alcance, no la ecologia.
class FlatField : public Haruka::World::Props::IPropSphereField {
public:
    Haruka::World::Planet::FieldSample sampleAt(const glm::vec3&) const override {
        // Llano, sin lago, un metro sobre el mar (a ras del agua la orilla mojada no deja crecer). Aqui se mide la GEOMETRIA del alcance.
        return Haruka::World::Planet::FieldSample{};
    }
    float heightAt(const glm::vec3&) const override { return 1.0f; }
};
}  // namespace

void test_prop_scatter_radial() {
    beginTest("prop_scatter_radial");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;

    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.31, 0.62, 0.72));
    const glm::dvec3 cam = pc + up * (R + 2.0);

    Haruka::World::Props::PropScatterParams params;
    params.radius = R;
    params.seed   = 7u;

    Haruka::World::Props::PropLayerTable table;
    Haruka::World::Props::PropLayer L;
    // Capa que acepta cualquier sitio: si filtrara por ecologia, un hueco en la esquina no se
    // distinguiria de un hueco por el corte, que es justo lo que este test viene a medir.
    L.mesh = "tree"; L.density = 1.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f;
    L.slopeMin = 0.0f; L.slopeMax = 1.0f;
    table.layers.push_back(L);

    FlatField field;
    const std::vector<Haruka::World::Props::ScatteredProp> props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table);

    // El alcance nominal: el radio de la ultima banda.
    double outer = 0.0;
    for (const Haruka::World::Props::PropScatterLod& l : params.lods) outer = std::max(outer, (double)l.radiusM);

    double worst = 0.0;
    for (const Haruka::World::Props::ScatteredProp& p : props) {
        // Distancia TANGENTE al jugador, que es en la que estan definidas las bandas.
        const glm::dvec3 d = glm::dvec3(p.dir);
        const glm::dvec3 rel = d - up * glm::dot(d, up);
        worst = std::max(worst, glm::length(rel) * R);
    }
    std::printf("    %zu props · alcance nominal %.0f m · el mas lejano a %.0f m (%.2fx)\n",
                props.size(), outer, worst, outer > 1.0 ? worst / outer : 0.0);

    // ⚠️ SIN ESTO EL TEST NO MIDE NADA: si el scatter no coloca props, todo lo de abajo pasa.
    CHECK(props.size() > 100, "el scatter coloca props (si no, el resto no demuestra nada)");
    // Con corte cuadrado esto daba hasta 1,41x. Se deja holgura de una celda de la banda externa.
    CHECK(worst <= outer * 1.05,
          "ningun prop pasa del radio nominal (con corte cuadrado llegaban a 1,41x en diagonal)");
    // CONTRAPRUEBA: y llegan CERCA del radio. Un scatter que solo sembrara al lado del jugador
    // pasaria la comprobacion de arriba y seria peor que el bug.
    CHECK(worst >= outer * 0.80, "y llegan hasta cerca del radio (no es que no siembre lejos)");
}


// ================================================================================================
// ¿SOBREVIVEN LOS PROPS AL CAMINAR? La estabilidad del LOD, medida.
//
// ⚠️ LA CABECERA DE `PropScatter.h` PROMETE UN FUNDIDO QUE NO EXISTE: "el radio se cubre en BANDAS
// de celda creciente con FUNDIDO en el borde de cada banda (encoge antes de cruzar), asi NO se ve un
// anillo cortado". En el codigo no hay nada de eso — ni `fade`, ni `shrink`, ni nada.
//
// Y hay algo peor que el anillo. El tamaño de CELDA sale de la BANDA, y la banda sale de la distancia
// A LA CAMARA. Asi que la rejilla del mundo cambia cuando te mueves: un prop a 1005 m vive en una
// celda de 40 m; caminas diez metros y pasa a la banda de celda 12 -> **otra rejilla, otros hashes,
// otros props**. La promesa de "determinista por celda mundial" solo se cumple DENTRO de una banda.
//
// Esto lo mide: camina en pasos cortos y cuenta cuantos props sobreviven de un paso al siguiente,
// separado por distancia. Los del borde exterior DEBEN entrar y salir; los de dentro, no.
// ================================================================================================
void test_prop_scatter_stability() {
    beginTest("prop_scatter_stability");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;

    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    const glm::dvec3 up0 = glm::normalize(glm::dvec3(0.31, 0.62, 0.72));
    const glm::dvec3 fwd = glm::normalize(glm::cross(up0, glm::dvec3(0, 1, 0)));

    Haruka::World::Props::PropScatterParams params;
    params.radius = R;
    params.seed   = 7u;
    Haruka::World::Props::PropLayerTable table;
    Haruka::World::Props::PropLayer L;
    L.mesh = "tree"; L.density = 1.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f;
    L.slopeMin = 0.0f; L.slopeMax = 1.0f;
    table.layers.push_back(L);
    FlatField field;

    // Cada prop se identifica por su `cellSeed` + su celda: si el mismo sitio del mundo da el mismo
    // prop paso tras paso, el conjunto no deberia cambiar salvo en el borde.
    auto stepAt = [&](double metros) {
        const double a = metros / R;
        const glm::dvec3 up = glm::normalize(up0 * std::cos(a) + fwd * std::sin(a));
        const glm::dvec3 cam = pc + up * (R + 2.0);
        std::vector<Haruka::World::Props::ScatteredProp> v = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table);
        return std::make_pair(cam, v);
    };

    // Bandas por distancia: se mira por separado el interior y el borde de cada una.
    const double edges[] = { 0.0, 900.0, 1100.0, 2900.0, 3100.0, 5500.0, 6000.0 };
    const char*  names[] = { "0-900 (dentro b0)", "900-1100 (BORDE b0/b1)", "1100-2900 (dentro b1)",
                             "2900-3100 (BORDE b1/b2)", "3100-5500 (dentro b2)", "5500-6000 (borde ext)" };
    const int    nb = 6;
    long long seen[6] = {0}, lost[6] = {0};

    auto prev = stepAt(0.0);
    for (int step = 1; step <= 8; ++step) {
        auto cur = stepAt(step * 5.0);          // pasos de 5 m: andar, no teletransportarse
        std::unordered_set<uint32_t> now;
        for (const Haruka::World::Props::ScatteredProp& p : cur.second) now.insert(p.cellSeed);
        for (const Haruka::World::Props::ScatteredProp& p : prev.second) {
            // Distancia del prop a la camara NUEVA: lo que decide en que banda cae ahora.
            const glm::dvec3 d = glm::dvec3(p.dir);
            const glm::dvec3 upN = glm::normalize(cur.first - pc);
            const double dist = glm::length(d - upN * glm::dot(d, upN)) * R;
            int b = -1;
            for (int k = 0; k < nb; ++k) if (dist >= edges[k] && dist < edges[k + 1]) { b = k; break; }
            if (b < 0) continue;
            ++seen[b];
            if (!now.count(p.cellSeed)) ++lost[b];
        }
        prev = std::move(cur);
    }

    std::printf("    tras 8 pasos de 5 m, props que DESAPARECEN por franja:\n");
    double worstInner = 0.0;
    for (int k = 0; k < nb; ++k) {
        const double pct = seen[k] ? 100.0 * (double)lost[k] / (double)seen[k] : 0.0;
        std::printf("      %-26s %6lld de %8lld   %5.1f%%\n", names[k], lost[k], seen[k], pct);
        if (k == 0 || k == 2 || k == 4) worstInner = std::max(worstInner, pct);   // franjas INTERIORES
    }

    // ⚠️ LO QUE SE AFIRMA: dentro de una banda, caminar 5 m NO puede hacer desaparecer props. Son el
    // mismo sitio del mundo, y desde que la celda es `(cara, nivel, i, j)` del planeta la identidad
    // no depende de donde este la camara.
    //
    // El umbral es 0,5% y NO es holgura de sobra: medido da **0,0%** (0 de 255 428 en la banda 0).
    // Estuvo en 5% mientras el cuantizador era una rejilla cubica 3D, y a ese umbral una regresion
    // desde cero no se notaria — que es como no tener test.
    //
    //     rejilla cubica, un punto por celda ....... 15,9%
    //     + sobremuestreo a cell/2 .................  3,2%
    //     + celda de CARA DE CUBO ..................  0,0%
    CHECK(worstInner < 0.5,
          "dentro de una banda los props sobreviven al caminar (si no, la rejilla se mueve contigo)");
    // CONTRAPRUEBA: en el BORDE EXTERIOR si tienen que entrar y salir — es el alcance. Si ahi tampoco
    // cambiara nada, este test no estaria midiendo el paso de la camara.
    // ⚠️ Y la contraprueba se mira en el BORDE DE BANDA, no en el exterior. En el exterior el
    // recambio es minusculo (5 m de avance sobre un anillo de 500 m: 2 de 7092 = 0,03%) y un test
    // que dependa de eso es una moneda al aire. En el borde de banda el prop cambia de nivel y por
    // tanto de celda, asi que ahi TIENE que haber recambio — y si no lo hubiera, seria que las
    // bandas no se estan aplicando y todo lo demas de este test no significa nada.
    const double pctEdge = std::max(seen[1] ? 100.0 * (double)lost[1] / (double)seen[1] : 0.0,
                                    seen[3] ? 100.0 * (double)lost[3] / (double)seen[3] : 0.0);
    std::printf("    recambio en el borde de banda: %.1f%% (tiene que ser > 0: ahi cambia el nivel)\n",
                pctEdge);
    CHECK(pctEdge > 0.1, "en el BORDE de banda si cambian (si no, las bandas no se aplican)");
}

void test_prop_lod_mesh() {
    beginTest("prop_lod_mesh");

    // ── (1) COMPATIBILIDAD: detalle 1.0 == la malla histórica ────────────────────────────────────
    //
    // La malla de referencia con estos parámetros (seed 1234, altura 6,5, tronco 0,35, copa 1,
    // segments 8) tenía 276 vértices y 464 triángulos ANTES de que existiera `detail`. Es un número
    // duro a propósito: si el generador cambia, esto salta y hay que decidir a conciencia.
    {
        const Baked full = bakeAt(1234, 1.0f);
        CHECK(full.ok, "detalle 1.0 hornea");
        CHECK(full.verts == 276 && full.tris == 464,
              "detalle 1.0 da la malla HISTORICA (276 vertices, 464 triangulos)");
    }

    // ── (2) LA ENVOLVENTE, en varias semillas ────────────────────────────────────────────────────
    //
    // Tres medidas, y cada una caza un fallo distinto (las tres verificadas por mutación):
    //   ALTURA    — la dimensión que más se nota; un árbol que crece o se hunde al alejarse. Exacta.
    //   ANCHO     — media de ancho y fondo. Tolerancia del 12 %: medido sale 4 %.
    //   PROPORCIÓN— ancho/fondo. Es la única que ve la "pesa": con dos blobs opuestos la MEDIA queda
    //               dentro de tolerancia mientras la silueta es una losa plana.
    double worstH = 0.0, worstW = 0.0, worstAsp = 0.0;
    for (int seed : { 1234, 77, 9001, 424242, 5 }) {
        const Baked ref = bakeAt(seed, kLevels[0]);
        CHECK(ref.ok, "nivel 0 hornea");
        if (!ref.ok) continue;
        const double refH = ref.hi.y - ref.lo.y;
        const double refW = 0.5 * ((ref.hi.x - ref.lo.x) + (ref.hi.z - ref.lo.z));
        CHECK(refH > 1.0 && refW > 0.5, "la referencia tiene tamaño razonable");

        for (int l = 1; l < 3; ++l) {
            const Baked b = bakeAt(seed, kLevels[l]);
            CHECK(b.ok, "el nivel reducido hornea");
            if (!b.ok) continue;
            const double h = b.hi.y - b.lo.y;
            const double w = 0.5 * ((b.hi.x - b.lo.x) + (b.hi.z - b.lo.z));
            worstH = std::max(worstH, std::abs(h - refH) / refH);
            worstW = std::max(worstW, std::abs(w - refW) / refW);
            // ⚠️ LA PROPORCIÓN ancho/fondo, no solo su media. Sin esto el test NO detecta la "pesa":
            // dos blobs en ángulos opuestos dan 3,77 de ancho por 1,86 de fondo, y la MEDIA de los dos
            // sale dentro de tolerancia mientras la silueta es una losa plana. Verificado por mutación:
            // con la media sola, reintroducir la pesa pasaba el banco en verde.
            const double refAsp = (ref.hi.x - ref.lo.x) / std::max(1e-6, (double)(ref.hi.z - ref.lo.z));
            const double asp    = (b.hi.x - b.lo.x)     / std::max(1e-6, (double)(b.hi.z - b.lo.z));
            worstAsp = std::max(worstAsp, std::abs(asp - refAsp) / refAsp);
            // La base sigue en y≈0: si un nivel flotara o se hundiera, el árbol se despegaría del suelo.
            CHECK(std::abs(b.lo.y - ref.lo.y) < 0.02, "la base no se mueve entre niveles");
        }
    }
    std::printf("    envolvente entre niveles: ALTURA %.2f %% · ANCHO %.1f %% · PROPORCION %.1f %%\n",
                100.0 * worstH, 100.0 * worstW, 100.0 * worstAsp);
    CHECK(worstH < 0.005, "la ALTURA es la misma en todos los niveles (<0,5%)");
    CHECK(worstW < 0.12,  "el ANCHO se mantiene dentro del 12%");
    CHECK(worstAsp < 0.35, "y la PROPORCION ancho/fondo no se deforma (nada de siluetas en losa)");

    // ── (3) EL LOD AHORRA DE VERDAD, y de forma monótona ─────────────────────────────────────────
    {
        std::vector<size_t> tris;
        for (float d : kLevels) tris.push_back(bakeAt(1234, d).tris);
        std::printf("    triangulos por nivel: %zu -> %zu -> %zu  (%.1fx menos en el ultimo)\n",
                    tris[0], tris[1], tris[2], (double)tris[0] / (double)std::max<size_t>(tris[2], 1));
        CHECK(tris[1] < tris[0] && tris[2] < tris[1], "cada nivel tiene MENOS triangulos que el anterior");
        CHECK(tris[0] >= tris[2] * 8, "el ultimo nivel ahorra al menos 8x");
        CHECK(tris[2] >= 6, "y no se queda en nada: sigue habiendo un solido");
    }

    // ── (4) DETERMINISMO ────────────────────────────────────────────────────────────────────────
    //
    // Los props se re-siembran cuando la cámara cruza un tramo, así que la malla se re-hornea: si no
    // fuera determinista, un árbol cambiaría de forma al caminar.
    {
        const Baked a = bakeAt(4242, 0.60f);
        const Baked b = bakeAt(4242, 0.60f);
        CHECK(a.tris == b.tris && a.verts == b.verts, "misma semilla y detalle -> misma malla");
        CHECK(a.lo == b.lo && a.hi == b.hi, "y la misma envolvente, bit a bit");
        const Baked c = bakeAt(4243, 0.60f);
        CHECK(c.tris != a.tris || c.lo != a.lo, "semilla distinta -> arbol distinto");
    }

    // ── (5) LÍMITES del parámetro ───────────────────────────────────────────────────────────────
    //
    // El detalle llega por un `float` desde el llamador: un 0 o un valor negativo no pueden producir
    // una malla vacía (un árbol invisible) ni un bucle degenerado.
    for (float d : { 0.0f, -1.0f, 0.01f, 2.0f }) {
        const Baked b = bakeAt(1234, d);
        CHECK(b.ok && b.tris > 0, "un detalle fuera de rango sigue dando una malla valida");
        CHECK(b.hi.y - b.lo.y > 1.0, "y con altura de arbol, no degenerada");
    }
}

// ================================================================================================
// BIOMA como identidad de los props (`when: biome == taiga`).
//
// Hasta aqui una capa solo podia decir "humedad entre A y B, temperatura entre C y D": todos los
// arboles del planeta eran la misma capa, y la taiga y la selva recibian el mismo prototipo. El
// bioma se clasifica de lo que el scatter YA muestrea (clima, cota, pendiente) con los MISMOS
// cortes que los materiales del terreno (0,42 de humedad, 11 °C, -12 °C, 0,55 rad), asi "donde el
// suelo se pinta de taiga" y "donde cae una conifera" son la misma frontera.
// ================================================================================================
namespace {
/// Mitad fria y mitad calida: la temperatura depende del signo de la coordenada tangente `t`.
/// Todo lo demas fijo y humedo, asi la UNICA variable entre las dos mitades es el bioma.
class TwoBiomeField : public Haruka::World::Props::IPropSphereField {
public:
    glm::vec3 up{0,1,0}, t{1,0,0};
    Haruka::World::Planet::FieldSample sampleAt(const glm::vec3& dir) const override {
        Haruka::World::Planet::FieldSample fs;
        fs.humidity = 0.6f;                              // humedo: bosque o taiga segun la temperatura
        fs.tempC    = glm::dot(dir, t) < 0.0f ? 4.0f : 22.0f;   // taiga | selva_estacional
        fs.elevKm   = 0.3f;
        return fs;
    }
    float heightAt(const glm::vec3&) const override { return 300.0f; }   // fuera de la banda de playa
};
}  // namespace

void test_prop_biome() {
    beginTest("prop_biome");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;

    // 1. El clasificador, punto a punto, con los cortes del terreno.
    auto cls = [](float T, float h, float elevM, float slope) {
        return std::string(Haruka::World::Planet::biomeKey(Haruka::World::Planet::classifyBiome(Haruka::World::Planet::BiomeSample{T, h, elevM, slope})));
    };
    CHECK(cls( 5.0f, 0.60f, 300.0f, 0.10f) == "taiga",            "frio y humedo = taiga");
    CHECK(cls(15.0f, 0.60f, 300.0f, 0.10f) == "bosque",           "templado y humedo = bosque");
    CHECK(cls(22.0f, 0.60f, 300.0f, 0.10f) == "selva_estacional", "calido y humedo = selva estacional");
    CHECK(cls(25.0f, 0.90f,  50.0f, 0.10f) == "selva",            "calido y muy humedo = selva");
    CHECK(cls(25.0f, 0.15f, 300.0f, 0.10f) == "desierto",         "calido y arido = desierto");
    CHECK(cls(15.0f, 0.50f,   3.0f, 0.10f) == "playa",            "cota 3 m y llano = playa");
    CHECK(cls(-20.0f,0.50f, 300.0f, 0.10f) == "nieve",            "-20 C = nieve");
    CHECK(cls( 2.0f, 0.30f, 3500.0f,0.10f) == "alpino",           "3500 m y frio = alpino");
    CHECK(cls(15.0f, 0.50f, -10.0f, 0.10f) == "ocean",            "bajo el mar = ocean");
    // Contrapruebas: cada corte cambia la clase al cruzarlo, no antes.
    CHECK(cls(11.0f, 0.60f, 300.0f, 0.10f) == "taiga" && cls(11.01f, 0.60f, 300.0f, 0.10f) == "bosque",
          "11 C es el corte taiga|bosque (el mismo que taiga|green del terreno)");
    CHECK(cls(15.0f, 0.419f, 300.0f, 0.10f) == "pradera" && cls(15.0f, 0.42f, 300.0f, 0.10f) == "bosque",
          "0,42 de humedad es el corte pradera|bosque (el mismo que dry|green del terreno)");
    CHECK(cls(15.0f, 0.50f, 300.0f, 0.56f) == "acantilado" && cls(15.0f, 0.50f, 300.0f, 0.54f) == "bosque",
          "0,55 rad es el corte del acantilado (el mismo que el material rock)");
    CHECK(cls(15.0f, 0.50f,   3.0f, 0.30f) == "bosque", "cota 3 m pero inclinado NO es playa");
    CHECK(Haruka::World::Planet::biomeFromKey("bosqe") == Haruka::World::Planet::Biome::COUNT && Haruka::World::Planet::biomeFromKey("bosque") == Haruka::World::Planet::Biome::TemperateForest,
          "biomeFromKey: la errata no resuelve; la clave buena si");
    for (int b = 0; b < (int)Haruka::World::Planet::Biome::COUNT; ++b)
        CHECK(Haruka::World::Planet::biomeFromKey(Haruka::World::Planet::biomeKey((Haruka::World::Planet::Biome)b)) == (Haruka::World::Planet::Biome)b, "biomeKey <-> biomeFromKey ida y vuelta");

    // 2. El `when` entiende `biome`, y el validador puede recorrer sus hojas.
    {
        std::string err;
        auto c = Haruka::World::Props::parsePropCond("biome == taiga || biome == boreal", err);
        CHECK(c != nullptr, "when con biome parsea");
        if (c) {
            CHECK( c->eval(Haruka::World::Props::PropCondCtx{"", "", "taiga"}),  "biome == taiga con bioma taiga");
            CHECK(!c->eval(Haruka::World::Props::PropCondCtx{"", "", "bosque"}), "biome == taiga con bioma bosque");
            CHECK(!c->eval(Haruka::World::Props::PropCondCtx{"", "", ""}),       "sin bioma clasificado, == es falso");
            int leaves = 0;
            c->eachCompare([&](const Haruka::World::Props::PropCondCompare& cmp) { if (cmp.var == "biome") ++leaves; });
            CHECK(leaves == 2, "eachCompare recorre las dos hojas");
        }
        auto bad = Haruka::World::Props::parsePropCond("clima == taiga", err);
        CHECK(bad == nullptr, "una identidad que no existe no parsea");
    }

    // 3. Sobre el scatter esferico: coniferas solo en la mitad fria, palmeras solo en la calida.
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    TwoBiomeField field;
    const glm::dvec3 cam = pc + glm::dvec3(field.up) * (R + 2.0);
    Haruka::World::Props::PropScatterParams params; params.radius = R; params.seed = 11u;
    params.lods = { { 800.0f, 12.0f, 0.30f } };

    auto anyLayer = [](const char* mesh, const char* when) {
        Haruka::World::Props::PropLayer L; L.mesh = mesh; L.density = 1.0f; L.when = when;
        L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f;
        L.slopeMin = 0.0f; L.slopeMax = 1.0f;
        return L;
    };
    auto count = [&](const std::vector<Haruka::World::Props::ScatteredProp>& props, const char* mesh, bool coldHalf) {
        int n = 0;
        for (const auto& p : props)
            if (p.mesh == mesh && ((glm::dot(p.dir, field.t) < 0.0f) == coldHalf)) ++n;
        return n;
    };

    Haruka::World::Props::PropLayerTable table;
    table.layers.push_back(anyLayer("conifer", "biome == taiga"));
    table.layers.push_back(anyLayer("palm",    "biome == selva_estacional || biome == selva"));
    Haruka::World::Props::PropScatterStats stats;
    const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table, &stats);
    const int cCold = count(props, "conifer", true), cWarm = count(props, "conifer", false);
    const int pCold = count(props, "palm", true),    pWarm = count(props, "palm", false);
    std::printf("    coniferas: fria %d · calida %d   palmeras: fria %d · calida %d   (celdas taiga %d, selva_est %d)\n",
                cCold, cWarm, pCold, pWarm,
                stats.cellsByBiome[(int)Haruka::World::Planet::Biome::Taiga], stats.cellsByBiome[(int)Haruka::World::Planet::Biome::TropicalSeasonalForest]);
    CHECK(cCold > 100 && pWarm > 100, "las dos capas colocan (si no, lo de abajo no demuestra nada)");
    CHECK(cWarm == 0, "ninguna conifera en la mitad calida");
    CHECK(pCold == 0, "ninguna palmera en la mitad fria");
    CHECK(stats.placedByBiome[0 * (size_t)Haruka::World::Planet::Biome::COUNT + (size_t)Haruka::World::Planet::Biome::Taiga] == cCold,
          "placedByBiome cuenta lo mismo que las instancias");

    // Contraprueba: sin `when`, las dos capas salen en las dos mitades (sorteo entre capas).
    Haruka::World::Props::PropLayerTable plain;
    plain.layers.push_back(anyLayer("conifer", ""));
    plain.layers.push_back(anyLayer("palm", ""));
    const auto props2 = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, plain);
    CHECK(count(props2, "conifer", false) > 100 && count(props2, "palm", true) > 100,
          "contraprueba: sin biome en el when, la conifera invade la mitad calida y la palmera la fria");
}

// ================================================================================================
// VARIANTES por capa y ESTILOS de arbol.
//
// Una capa decide el SITIO; la variante decide QUE arbol va (conifera en la taiga, palmera en la
// playa), y cada variante puede tener varias semillas (mallas distintas). El estilo sale del nombre
// del prototipo, y de el salen la malla, el LOD y el collider — la misma fuente para los tres.
// ================================================================================================
namespace {
struct StyleBake {
    size_t tris = 0, parts = 0, branches = 0;
    glm::vec3 lo{1e9f}, hi{-1e9f};
    bool ok = false;
};
StyleBake bakeStyle(const char* name, int seed, float detail) {
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;
    const Haruka::World::Props::PropTreeParams tp = Haruka::World::Props::propTreeParams(name);
    Graph g;
    const int node = g.emplaceNode<TreeMeshNode>(seed, tp.height, tp.trunkR, tp.canopy, tp.segments, detail, tp.style);
    g.compile();
    TreeMeshData m;
    StyleBake b;
    if (!bakeTreeMesh(g, node, m)) return b;
    b.ok = true;
    b.tris = m.indices.size() / 3;
    for (const glm::vec3& p : m.positions) { b.lo = glm::min(b.lo, p); b.hi = glm::max(b.hi, p); }
    const TreeSkeleton sk = treeSkeleton(seed, tp.height, tp.trunkR, tp.style);
    b.parts = sk.parts.size();
    for (const auto& p : sk.parts) if (p.kind == TreePartKind::Branch) ++b.branches;
    return b;
}
}  // namespace

void test_prop_variants() {
    beginTest("prop_variants");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;

    // 1. El estilo sale del nombre; `#k` no lo estropea; lo desconocido es la frondosa.
    CHECK(Haruka::World::Props::propTreeStyle("conifer#3") == TreeStyle::Conifer, "conifer#3 -> Conifer");
    CHECK(Haruka::World::Props::propTreeStyle("palmera")   == TreeStyle::Palm,    "palmera -> Palm");
    CHECK(Haruka::World::Props::propTreeStyle("hierba#0")  == TreeStyle::Grass,   "hierba#0 -> Grass");
    CHECK(Haruka::World::Props::propTreeStyle("tree")      == TreeStyle::Broadleaf, "tree -> Broadleaf");
    CHECK(Haruka::World::Props::propShapeKind("rock#2")    == Haruka::World::Props::PropShapeKind::Rock, "rock#2 sigue siendo roca");

    // 2. La frondosa NO cambia: mismo esqueleto con y sin estilo (compatibilidad con lo ya colocado).
    {
        const TreeSkeleton a = treeSkeleton(4242, 6.5f, 0.35f);
        const TreeSkeleton b = treeSkeleton(4242, 6.5f, 0.35f, TreeStyle::Broadleaf);
        bool same = a.parts.size() == b.parts.size();
        for (size_t i = 0; same && i < a.parts.size(); ++i)
            same = a.parts[i].a == b.parts[i].a && a.parts[i].b == b.parts[i].b &&
                   a.parts[i].radiusA == b.parts[i].radiusA;
        CHECK(same, "Broadleaf por defecto = el esqueleto de siempre, bit a bit");
        const Baked old = bakeAt(4242, 1.0f);
        const StyleBake now = bakeStyle("tree", 4242, 1.0f);
        CHECK(old.ok && now.ok && old.tris == now.tris && old.hi == now.hi,
              "la malla 'tree' es la de siempre (mismos triangulos y misma caja)");
    }

    // 3. Cada estilo hornea, es determinista, y tiene la silueta que dice ser.
    const char* names[] = { "conifer", "palm", "shrub", "dead", "cactus", "grass" };
    std::printf("    estilo      tris   partes ramas   alto    ancho\n");
    for (const char* n : names) {
        auto M = [&](const char* what) { static std::string s; s = std::string(n) + ": " + what; return s.c_str(); };
        const StyleBake a = bakeStyle(n, 77, 1.0f), b = bakeStyle(n, 77, 1.0f), c = bakeStyle(n, 78, 1.0f);
        const float alto = a.hi.y - a.lo.y, ancho = std::max(a.hi.x - a.lo.x, a.hi.z - a.lo.z);
        std::printf("    %-10s %5zu   %2zu    %2zu    %5.2f   %5.2f\n", n, a.tris, a.parts, a.branches, alto, ancho);
        CHECK(a.ok && a.tris > 0, M("hornea"));
        CHECK(a.tris == b.tris && a.hi == b.hi, M("determinista"));
        CHECK(a.tris != c.tris || a.hi != c.hi, M("otra semilla, otra malla (contraprueba)"));
        const Haruka::World::Props::PropTreeParams tp = Haruka::World::Props::propTreeParams(n);
        CHECK(alto > tp.height * 0.8f && alto < tp.height * 1.6f, M("la altura es la nominal"));
        // LOD: la envolvente no salta (misma regla que la frondosa).
        const StyleBake lo = bakeStyle(n, 77, 0.45f);
        const float dAlto = std::abs((lo.hi.y - lo.lo.y) - alto) / alto;
        CHECK(lo.ok && lo.tris < a.tris, M("el LOD bajo tiene menos triangulos"));
        CHECK(dAlto < 0.15f, M("el LOD bajo conserva la altura (<15%)"));
    }
    {
        const StyleBake con = bakeStyle("conifer", 77, 1.0f), bro = bakeStyle("tree", 77, 1.0f);
        const float wCon = (con.hi.x - con.lo.x) / (con.hi.y - con.lo.y);
        const float wBro = (bro.hi.x - bro.lo.x) / (bro.hi.y - bro.lo.y);
        CHECK(wCon < wBro, "la conifera es mas esbelta (ancho/alto) que la frondosa");
        CHECK(bakeStyle("palm", 77, 1.0f).branches == 0, "la palmera no tiene ramas");
        CHECK(bakeStyle("cactus", 77, 1.0f).branches == 2, "el cactus tiene dos brazos");
        CHECK(bakeStyle("grass", 77, 1.0f).parts == 0, "la hierba no tiene esqueleto");
        CHECK(Haruka::World::Props::propColliderParts("grass#1", 77).empty(), "la hierba no colisiona");
        CHECK(!Haruka::World::Props::propColliderParts("shrub", 77).empty(), "el arbusto si (contraprueba)");
        // Collider y malla del mismo estilo: la altura del fuste del collider es la del esqueleto
        // de ESE estilo, no la de la frondosa.
        const auto pc = Haruka::World::Props::propColliderParts("palm", 77);
        const TreeSkeleton sk = treeSkeleton(77, Haruka::World::Props::propTreeParams("palm").height, Haruka::World::Props::propTreeParams("palm").trunkR, TreeStyle::Palm);
        CHECK(pc.size() == 1 && std::abs(pc[0].length - sk.parts[0].length()) < 1e-4f,
              "el collider de la palmera es su fuste entero, no el 62 % de una frondosa");
    }

    // 4. Variantes en el scatter: la capa 'tree' pone coniferas (3 semillas) en la taiga y palmeras
    //    en la selva estacional; la mitad sin variante elegible queda para la siguiente capa.
    {
        const double R = 6371000.0;
        const glm::dvec3 pc(0.0);
        TwoBiomeField field;
        const glm::dvec3 cam = pc + glm::dvec3(field.up) * (R + 2.0);
        Haruka::World::Props::PropScatterParams params; params.radius = R; params.seed = 5u;
        params.lods = { { 800.0f, 12.0f, 0.30f } };

        Haruka::World::Props::PropLayer tree; tree.name = "tree"; tree.mesh = "tree"; tree.density = 1.0f; tree.claimRadius = 0.3f;
        tree.humMin = -1e3f; tree.humMax = 1e3f; tree.tempMin = -1e3f; tree.tempMax = 1e3f; tree.slopeMax = 1.0f;
        Haruka::World::Props::PropVariant con; con.mesh = "conifer"; con.when = "biome == taiga"; con.seeds = 3; con.weight = 1.0f;
        Haruka::World::Props::PropVariant plm; plm.mesh = "palm"; plm.when = "biome == selva_estacional"; plm.seeds = 1;
        tree.variants = { con, plm };
        Haruka::World::Props::PropLayer rock = tree; rock.name = "rock"; rock.mesh = "rock"; rock.variants.clear(); rock.seeds = 2;
        rock.when = "biome == selva_estacional";   // la roca solo en la mitad calida, para la contraprueba
        Haruka::World::Props::PropLayerTable table; table.layers = { tree, rock };

        const auto names = tree.prototypeNames();
        CHECK(names.size() == 4 && names[0] == "conifer#0" && names[2] == "conifer#2" && names[3] == "palm",
              "prototypeNames: conifer#0..2 y palm");

        Haruka::World::Props::PropScatterStats stats;
        const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table, &stats);
        int cCold[3] = {0,0,0}, cWarm = 0, pCold = 0, pWarm = 0, rockN = 0;
        for (const auto& p : props) {
            const bool cold = glm::dot(p.dir, field.t) < 0.0f;
            if (p.mesh.rfind("conifer#", 0) == 0) { if (cold) ++cCold[p.mesh.back() - '0']; else ++cWarm; }
            else if (p.mesh == "palm") { if (cold) ++pCold; else ++pWarm; }
            else if (p.mesh.rfind("rock", 0) == 0) ++rockN;
        }
        std::printf("    coniferas frias #0/#1/#2 = %d/%d/%d · calidas %d · palmeras frias %d calidas %d · rocas %d · sin_variante %d\n",
                    cCold[0], cCold[1], cCold[2], cWarm, pCold, pWarm, rockN, stats.noVariant[0]);
        CHECK(cCold[0] > 100 && cCold[1] > 100 && cCold[2] > 100, "las tres semillas de conifera salen en la taiga");
        CHECK(cWarm == 0 && pCold == 0, "ninguna conifera en la selva ni palmera en la taiga");
        CHECK(pWarm > 100, "palmeras en la selva estacional");
        CHECK(stats.noVariant[0] == 0, "con las dos variantes, toda celda de la capa tiene especie");
        // La roca (when selva_estacional, mismo peso) se SORTEA con la palmera en la mitad calida:
        // ni se la come el arbol por ir detras, ni se lo come ella por ir delante.
        int rockCold = 0;
        for (const auto& p : props) if (p.mesh.rfind("rock", 0) == 0 && glm::dot(p.dir, field.t) < 0.0f) ++rockCold;
        CHECK(rockN > 100 && rockCold == 0, "la roca sale sorteada en la mitad calida y solo ahi");
        CHECK(std::abs((float)rockN / (float)std::max(1, pWarm) - 1.0f) < 0.25f,
              "a igual peso, roca y palmera se reparten la mitad calida ~50/50");

        // Contraprueba: quitar la palmera deja la mitad calida SIN variante -> la roca entra ahi.
        Haruka::World::Props::PropLayerTable t2 = table; t2.layers[0].variants = { con };
        Haruka::World::Props::PropScatterStats s2;
        const auto props2 = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, t2, &s2);
        int rock2 = 0, palm2 = 0;
        for (const auto& p : props2) { if (p.mesh.rfind("rock", 0) == 0) ++rock2; if (p.mesh == "palm") ++palm2; }
        CHECK(s2.noVariant[0] > 100 && rock2 > rockN * 1.5f && palm2 == 0,
              "contraprueba: sin variante elegible la celda queda para la otra capa (la roca dobla)");
    }

    // 5. JSON de ida y vuelta con variantes.
    {
        Haruka::World::Props::PropLayerTable t;
        Haruka::World::Props::PropLayer L; L.name = "tree"; L.mesh = "tree"; L.seeds = 4;
        Haruka::World::Props::PropVariant v; v.mesh = "conifer"; v.when = "biome == taiga"; v.weight = 2.0f; v.seeds = 3;
        L.variants = { v };
        t.layers = { L };
        nlohmann::json raw; raw["propLayers"] = t.toJSON();
        const Haruka::World::Props::PropLayerTable back = Haruka::World::Props::PropLayerTable::fromJSON(raw);
        CHECK(back.layers.size() == 1 && back.layers[0].seeds == 4 && back.layers[0].variants.size() == 1 &&
              back.layers[0].variants[0].mesh == "conifer" && back.layers[0].variants[0].seeds == 3 &&
              back.layers[0].variants[0].weight == 2.0f && back.layers[0].variants[0].when == "biome == taiga",
              "toJSON/fromJSON conserva seeds y variantes");
    }
}

// ================================================================================================
// DENSIDAD que no es ruido blanco: manchas (fbm anclado al mundo), banda de cota y sorteo entre
// capas. La medida es el INDICE DE DISPERSION (varianza/media de conteos por cuadrado de 100 m):
// un Poisson da ~1; manchas dan >1 (cuadrados vacios y cuadrados llenos). Es una cifra, no "se ve
// mas natural".
// ================================================================================================
namespace {
/// Cota que sube con la coordenada tangente: 0 m en t=-1, 3000 m en t=+1. Todo lo demas fijo.
class RampField : public Haruka::World::Props::IPropSphereField {
public:
    glm::vec3 up{0,1,0}, t{1,0,0};
    float heightM(const glm::vec3& dir) const { return 3000.0f * (glm::dot(dir, t) * 1e4f + 0.5f); } // ±0.05e-3 -> 0..3000
    Haruka::World::Planet::FieldSample sampleAt(const glm::vec3& dir) const override {
        Haruka::World::Planet::FieldSample fs; fs.humidity = 0.6f; fs.tempC = 15.0f;
        fs.elevKm = heightM(dir) * 0.001f;
        return fs;
    }
    float heightAt(const glm::vec3& dir) const override { return heightM(dir); }
};
}  // namespace

namespace {
/// Clima seco (matorral) en todas partes; el mapa de bosque pintado solo en la mitad t>0.
class DryMappedField : public Haruka::World::Props::IPropSphereField {
public:
    glm::vec3 t{1,0,0};
    Haruka::World::Planet::FieldSample sampleAt(const glm::vec3&) const override {
        Haruka::World::Planet::FieldSample fs; fs.humidity = 0.12f; fs.tempC = 8.0f; fs.elevKm = 0.3f; return fs;
    }
    float heightAt(const glm::vec3&) const override { return 300.0f; }
    float mapDensityAt(const glm::vec3& dir, const std::string&) const override {
        return glm::dot(dir, t) > 0.0f ? 1.0f : 0.0f;
    }
};
}  // namespace

void test_prop_map_biome() {
    beginTest("prop_map_biome");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    DryMappedField field;
    const glm::dvec3 cam = pc + glm::dvec3(0,1,0) * (R + 2.0);
    Haruka::World::Props::PropScatterParams params; params.radius = R; params.seed = 9u;
    params.lods = { { 800.0f, 12.0f, 0.30f } };

    Haruka::World::Props::PropLayer L; L.name = "tree"; L.mesh = "tree"; L.density = 1.0f; L.densityMap = "bosque.png";
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f; L.slopeMax = 1.0f;
    Haruka::World::Props::PropVariant con; con.mesh = "conifer"; con.when = "biome == taiga";
    L.variants = { con };
    auto run = [&](bool force) {
        Haruka::World::Props::PropLayer M = L; M.mapForcesBiome = force;
        Haruka::World::Props::PropLayerTable table; table.layers = { M };
        Haruka::World::Props::PropScatterStats st;
        const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table, &st);
        int mapped = 0, unmapped = 0;
        for (const auto& p : props) (glm::dot(p.dir, field.t) > 0.0f ? mapped : unmapped)++;
        std::printf("    mapForcesBiome=%d: %d coniferas en la mitad pintada, %d fuera · sin_variante %d · celdas matorral %d\n",
                    (int)force, mapped, unmapped, st.noVariant[0], st.cellsByBiome[(int)Haruka::World::Planet::Biome::Shrubland]);
        return std::make_pair(mapped, unmapped);
    };
    const auto with = run(true), without = run(false);
    CHECK(with.first > 100 && with.second == 0, "con el mapa mandando, coniferas SOLO donde esta pintado el bosque");
    CHECK(without.first == 0 && without.second == 0, "contraprueba: sin mapForcesBiome el clima (matorral) no deja ninguna");
    // El mapa no convierte el mar ni el acantilado.
    CHECK(L.biomeFor("acantilado", 1.0f, 8.0f) == "acantilado" && L.biomeFor("ocean", 1.0f, 8.0f) == "ocean",
          "el mapa no fuerza bosque en acantilado ni en el mar");
    Haruka::World::Props::PropLayer F = L; F.mapForcesBiome = true;
    CHECK(F.biomeFor("matorral", 1.0f, 8.0f) == "taiga" && F.biomeFor("matorral", 1.0f, 15.0f) == "bosque" &&
          F.biomeFor("matorral", 1.0f, 25.0f) == "selva_estacional" && F.biomeFor("matorral", 0.2f, 15.0f) == "matorral",
          "el bosque forzado sigue la temperatura, y con el mapa < 0,5 no se fuerza");
}

void test_prop_density() {
    beginTest("prop_density");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    Haruka::World::Props::PropScatterParams params; params.radius = R; params.seed = 3u;
    params.lods = { { 800.0f, 12.0f, 0.30f } };
    auto openLayer = [](const char* mesh, float density) {
        Haruka::World::Props::PropLayer L; L.name = mesh; L.mesh = mesh; L.density = density;
        L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f; L.slopeMax = 1.0f;
        L.claimRadius = 0.5f;   // EXCLUSIVA: entra en el sorteo (0 = libre, sotobosque)
        return L;
    };
    // Coordenadas tangentes (m) de un prop respecto al jugador.
    auto tangent = [&](const glm::vec3& dir, const glm::vec3& up, const glm::vec3& t) {
        const glm::vec3 b = glm::cross(up, t);
        return glm::vec2(glm::dot(dir, t), glm::dot(dir, b)) * (float)R;
    };

    // 1. Manchas: indice de dispersion en cuadrados de 100 m dentro del disco de 800 m.
    {
        FlatField field;
        const glm::vec3 up(0,1,0), t(1,0,0);
        const glm::dvec3 cam = pc + glm::dvec3(up) * (R + 2.0);
        auto dispersion = [&](float clumpM, size_t& n) {
            Haruka::World::Props::PropLayerTable table; Haruka::World::Props::PropLayer L = openLayer("tree", 0.5f); L.clumpM = clumpM; table.layers = { L };
            const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table);
            n = props.size();
            std::vector<int> q(16 * 16, 0);
            int used = 0;
            for (const auto& p : props) {
                const glm::vec2 xy = tangent(p.dir, up, t);
                if (std::abs(xy.x) >= 500.0f || std::abs(xy.y) >= 500.0f) continue;   // cuadrado interior 1 km
                const int qx = (int)((xy.x + 500.0f) / 62.5f), qy = (int)((xy.y + 500.0f) / 62.5f);
                ++q[qy * 16 + qx]; ++used;
            }
            double mean = 0.0; for (int c : q) mean += c; mean /= (double)q.size();
            double var = 0.0; for (int c : q) var += (c - mean) * (c - mean); var /= (double)q.size();
            return mean > 0.0 ? var / mean : 0.0;
        };
        size_t nWhite = 0, nClump = 0;
        const double dWhite = dispersion(0.0f, nWhite), dClump = dispersion(150.0f, nClump);
        std::printf("    ruido blanco: %zu props, var/media %.2f · manchas 150 m: %zu props, var/media %.2f\n",
                    nWhite, dWhite, nClump, dClump);
        CHECK(nWhite > 1000 && nClump > 500, "los dos scatters colocan");
        CHECK(dWhite < 1.4, "sin manchas la distribucion es ~Poisson (var/media < 1,4)");
        CHECK(dClump > 2.0, "con manchas hay claros y espesuras (var/media > 2)");
        CHECK(nClump > nWhite * 0.3 && nClump < nWhite * 0.8,
              "la mancha (media 0,5) rebaja la densidad efectiva: entre el 30 y el 80 % del blanco");
        // Determinismo: el mismo scatter dos veces es el mismo conjunto (la mancha va anclada al mundo).
        size_t n2 = 0; const double d2 = dispersion(150.0f, n2);
        CHECK(n2 == nClump && d2 == dClump, "las manchas son deterministas");
    }

    // 2. Banda de cota: la capa con elevMaxM=1500 no sube de ahi (mas el degradado).
    {
        RampField field;
        const glm::dvec3 cam = pc + glm::dvec3(field.up) * (R + 2.0);
        Haruka::World::Props::PropLayer L = openLayer("tree", 1.0f); L.elevMaxM = 1500.0f; L.elevFeatherM = 60.0f;
        Haruka::World::Props::PropLayerTable table; table.layers = { L };
        const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table);
        float hi = -1e9f; int below = 0;
        for (const auto& p : props) { hi = std::max(hi, p.heightM); if (p.heightM < 1400.0f) ++below; }
        std::printf("    banda de cota: %zu props, el mas alto a %.0f m\n", props.size(), hi);
        CHECK(below > 500, "hay props bajo la linea");
        CHECK(hi <= 1560.0f, "ninguno por encima de 1500 m + degradado");
        Haruka::World::Props::PropLayerTable open; open.layers = { openLayer("tree", 1.0f) };
        float hi2 = -1e9f;
        for (const auto& p : Haruka::World::Props::scatterPropsNear(field, cam, pc, params, open)) hi2 = std::max(hi2, p.heightM);
        CHECK(hi2 > 2500.0f, "contraprueba: sin banda, llegan arriba");
    }

    // 4. perCell: cuatro matas por celda, todas dentro de la celda (a menos de cell*sqrt(2) de la primera).
    {
        FlatField field;
        const glm::vec3 up(0,1,0), t(1,0,0);
        const glm::dvec3 cam = pc + glm::dvec3(up) * (R + 2.0);
        Haruka::World::Props::PropLayerTable one; one.layers = { openLayer("grass", 0.5f) };
        Haruka::World::Props::PropLayerTable four = one; four.layers[0].perCell = 4;
        const auto p1 = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, one);
        const auto p4 = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, four);
        std::printf("    perCell: 1 -> %zu props · 4 -> %zu props\n", p1.size(), p4.size());
        CHECK(p4.size() == p1.size() * 4, "perCell=4 da exactamente 4x instancias");
        float worst = 0.0f; size_t distinctSeeds = 0;
        std::unordered_set<uint32_t> seeds;
        for (size_t i = 0; i + 3 < p4.size(); i += 4) {
            const glm::vec2 a = tangent(p4[i].dir, up, t);
            for (int k = 1; k < 4; ++k) {
                worst = std::max(worst, glm::length(tangent(p4[i + k].dir, up, t) - a));
                seeds.insert(p4[i + k].cellSeed);
            }
        }
        distinctSeeds = seeds.size();
        std::printf("    hermanas: la mas lejana a %.1f m de la primera (celda de 12 m) · %zu semillas distintas\n", worst, distinctSeeds);
        CHECK(worst < 12.0f * 1.5f, "las hermanas quedan dentro de la celda");
        CHECK(distinctSeeds > p1.size() * 2, "cada hermana tiene su semilla (escala/giro propios)");
    }

    // 5. maxDistM: la capa no pasa de la banda que cabe en su alcance.
    {
        FlatField field;
        const glm::vec3 up(0,1,0), t(1,0,0);
        const glm::dvec3 cam = pc + glm::dvec3(up) * (R + 2.0);
        Haruka::World::Props::PropScatterParams far = params;
        far.lods = { { 500.0f, 12.0f, 0.30f }, { 1500.0f, 40.0f, 0.30f } };
        Haruka::World::Props::PropLayerTable tbl; tbl.layers = { openLayer("grass", 1.0f) }; tbl.layers[0].maxDistM = 600.0f;
        const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, far, tbl);
        float worst = 0.0f;
        for (const auto& p : props) worst = std::max(worst, glm::length(tangent(p.dir, up, t)));
        std::printf("    maxDistM 600 con bandas 500/1500: %zu props, el mas lejano a %.0f m\n", props.size(), worst);
        CHECK(props.size() > 1000 && worst < 520.0f, "con maxDistM=600 solo la banda de 500 m instala (jitter de celda aparte)");
        tbl.layers[0].maxDistM = 0.0f;
        float worst2 = 0.0f;
        for (const auto& p : Haruka::World::Props::scatterPropsNear(field, cam, pc, far, tbl)) worst2 = std::max(worst2, glm::length(tangent(p.dir, up, t)));
        CHECK(worst2 > 1000.0f, "contraprueba: sin alcance llega a la banda de 1500 m");
    }

    // 3. Sorteo entre capas: a igual peso ~50/50; con 3:1, ~3:1. Antes la primera se lo quedaba todo.
    {
        FlatField field;
        const glm::dvec3 cam = pc + glm::dvec3(0,1,0) * (R + 2.0);
        auto ratio = [&](float dA, float dB, size_t& total) {
            Haruka::World::Props::PropLayerTable table; table.layers = { openLayer("a", dA), openLayer("b", dB) };
            const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table);
            size_t a = 0, b = 0;
            for (const auto& p : props) (p.mesh == "a" ? a : b)++;
            total = props.size();
            return b > 0 ? (double)a / (double)b : 1e9;
        };
        size_t n1 = 0, n3 = 0;
        const double r1 = ratio(1.0f, 1.0f, n1), r3 = ratio(0.9f, 0.3f, n3);
        std::printf("    sorteo: 1:1 -> a/b %.2f (%zu props) · 0,9:0,3 -> a/b %.2f (%zu props)\n", r1, n1, r3, n3);
        CHECK(std::abs(r1 - 1.0) < 0.15, "a igual peso, mitad y mitad");
        CHECK(std::abs(r3 - 3.0) < 0.5, "con 0,9 y 0,3 la primera triplica a la segunda (no se la come entera)");
        CHECK(n3 < n1 && n3 > n1 * 0.8, "la ocupacion la fija el peso mayor (0,9): baja poco respecto a 1,0");

        // Capa LIBRE (claimRadius 0): no entra en el sorteo, asi que anadir hierba no quita arboles.
        Haruka::World::Props::PropLayerTable solo; solo.layers = { openLayer("tree", 0.5f) };
        Haruka::World::Props::PropLayerTable conHierba = solo; Haruka::World::Props::PropLayer g = openLayer("grass", 0.8f); g.claimRadius = 0.0f; conHierba.layers.push_back(g);
        Haruka::World::Props::PropLayerTable conHierbaExcl = solo; conHierbaExcl.layers.push_back(openLayer("grass", 0.8f));
        auto trees = [&](const Haruka::World::Props::PropLayerTable& t) { size_t n = 0; for (const auto& p : Haruka::World::Props::scatterPropsNear(field, cam, pc, params, t)) if (p.mesh == "tree") ++n; return n; };
        const size_t tSolo = trees(solo), tLibre = trees(conHierba), tExcl = trees(conHierbaExcl);
        std::printf("    arboles: solos %zu · con hierba libre %zu · con hierba exclusiva %zu\n", tSolo, tLibre, tExcl);
        CHECK(tLibre == tSolo, "la hierba libre no quita ni un arbol");
        CHECK(tExcl < tSolo * 0.75, "contraprueba: la misma hierba como exclusiva quita mas de un cuarto de los arboles");
    }
}

// ================================================================================================
// COSTE del scatter con la tabla del JUEGO (7 capas, variantes, manchas, hierba x6 por celda).
// Andoni: "gasta demasiada RAM". Aqui va en numeros lo que cuesta cada instancia en CPU (tres
// copias: ScatteredProp del scatter, InstancedObject del registro, InstanceDataFloat del bucket) y
// cuanto tarda el scatter. Lo que no se mide aqui es la GPU: eso esta en el banco RHI
// (`instancing: anillo`). Los presupuestos son los del juego: 200 000 instancias de tope.
// ================================================================================================

void test_prop_scatter_cost() {
    beginTest("prop_scatter_cost");
    using namespace Haruka::World::Planet;
    using namespace Haruka::World::Props;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    const glm::dvec3 cam = pc + glm::dvec3(0,1,0) * (R + 2.0);
    Haruka::World::Props::PropScatterParams params; params.radius = R; params.seed = 3u;   // bandas por defecto: 1/3/6 km

    // Campo con clima de matorral (el del spawn) y un "mapa de bosque" a 1 en todas partes.
    class SpawnField : public Haruka::World::Props::IPropSphereField {
    public:
        Haruka::World::Planet::FieldSample sampleAt(const glm::vec3&) const override {
            Haruka::World::Planet::FieldSample fs; fs.humidity = 0.12f; fs.tempC = 14.5f; fs.elevKm = 1.0f; return fs;
        }
        float heightAt(const glm::vec3&) const override { return 1000.0f; }
        float mapDensityAt(const glm::vec3&, const std::string&) const override { return 1.0f; }
    } field;

    // La tabla de Survival (scenes/main.scene), transcrita: si alli cambia, esto mide otra cosa.
    auto L = [](const char* name, const char* mesh, float density, float claim, const char* when) {
        Haruka::World::Props::PropLayer l; l.name = name; l.mesh = mesh; l.density = density; l.claimRadius = claim; l.when = when;
        return l;
    };
    Haruka::World::Props::PropLayerTable t;
    { Haruka::World::Props::PropLayer r = L("rock", "rock", 0.4f, 0.4f, "!(biome == bosque || biome == taiga || biome == selva || biome == selva_estacional)");
      r.slopeMin = 0.2f; r.seeds = 3; r.clumpM = 120.0f; r.clumpAmount = 0.9f; t.layers.push_back(r); }
    { Haruka::World::Props::PropLayer a = L("tree", "tree", 0.9f, 0.3f, ""); a.humMin = 0.15f; a.tempMin = -2.0f; a.tempMax = 32.0f; a.slopeMax = 0.6f;
      a.seeds = 3; a.densityMap = "bosque.png"; a.mapForcesBiome = true; a.clumpM = 220.0f; a.clumpAmount = 0.85f; a.elevMaxM = 2400.0f;
      Haruka::World::Props::PropVariant c; c.mesh = "conifer"; c.when = "biome == taiga || biome == boreal"; c.seeds = 3;
      Haruka::World::Props::PropVariant f; f.mesh = "tree"; f.when = "biome == bosque || biome == mediterraneo"; f.seeds = 3;
      Haruka::World::Props::PropVariant p; p.mesh = "palm"; p.when = "biome == selva || biome == playa"; p.seeds = 2;
      a.variants = { c, f, p }; t.layers.push_back(a); }
    { Haruka::World::Props::PropLayer s = L("shrub", "shrub", 0.25f, 0.0f, "biome == matorral || biome == pradera"); s.seeds = 2; s.clumpM = 150.0f; s.clumpAmount = 0.8f; t.layers.push_back(s); }
    { Haruka::World::Props::PropLayer d = L("dead", "dead", 0.03f, 0.3f, "biome == matorral"); d.seeds = 2; t.layers.push_back(d); }
    Haruka::World::Props::PropLayer g = L("grass", "grass", 0.7f, 0.0f, "biome == matorral || biome == bosque"); g.seeds = 2; g.perCell = 6; g.clumpM = 80.0f; g.clumpAmount = 0.5f; g.maxDistM = 1000.0f;
    t.layers.push_back(g);

    auto run = [&](const Haruka::World::Props::PropLayerTable& table, double& ms, size_t& bytesScatter) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto props = Haruka::World::Props::scatterPropsNear(field, cam, pc, params, table);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        bytesScatter = props.capacity() * sizeof(Haruka::World::Props::ScatteredProp);
        for (const auto& p : props) if (p.mesh.size() > 15) bytesScatter += p.mesh.capacity() + 1;   // fuera del SSO
        return props.size();
    };
    double msFull = 0, msNoGrass = 0, msPer1 = 0; size_t bFull = 0, bNoGrass = 0, bPer1 = 0;
    const size_t nFull = run(t, msFull, bFull);
    Haruka::World::Props::PropLayerTable noGrass = t; noGrass.layers.pop_back();
    const size_t nNoGrass = run(noGrass, msNoGrass, bNoGrass);
    Haruka::World::Props::PropLayerTable per1 = t; per1.layers.back().perCell = 1;
    const size_t nPer1 = run(per1, msPer1, bPer1);

    const size_t perInst = sizeof(Haruka::World::Props::ScatteredProp) + sizeof(Haruka::World::Props::InstancedObject) + sizeof(Haruka::Renderer::InstanceDataFloat);
    std::printf("    tabla del juego: %zu instancias en %.0f ms · sin hierba %zu en %.0f ms · hierba x1 %zu en %.0f ms\n",
                nFull, msFull, nNoGrass, msNoGrass, nPer1, msPer1);
    std::printf("    por instancia: ScatteredProp %zu B + InstancedObject %zu B + InstanceDataFloat %zu B = %zu B "
                "-> %.1f MB en CPU para %zu (el scatter solo: %.1f MB)\n",
                sizeof(Haruka::World::Props::ScatteredProp), sizeof(Haruka::World::Props::InstancedObject), sizeof(Haruka::Renderer::InstanceDataFloat), perInst,
                (double)(perInst * nFull) / 1048576.0, nFull, (double)bFull / 1048576.0);
    CHECK(nFull > 20000, "el scatter coloca (si no, no mide nada)");
    CHECK(nFull < 200000, "no se llega al tope de 200 000 instancias (a partir de ahi el scatter se corta y faltan props lejos)");
    CHECK(perInst * nFull < 64u * 1048576u, "las tres copias de las instancias caben en 64 MB");
    // perCell NO multiplica el tiempo: las celdas son lo caro (muestrear el campo), no emitir.
    CHECK(msFull < msPer1 * 1.5 + 5.0, "hierba x6 no cuesta 1,5x mas de scatter que x1 (el coste es por celda)");
    CHECK(nFull > nPer1 + 4 * (nFull - nNoGrass) / 6, "contraprueba: x6 si multiplica las INSTANCIAS de hierba");
    CHECK(msFull < 400.0, "el scatter de la tabla del juego baja de 400 ms (era ~121 ms con 2 capas)");
}

// ================================================================================================
// CÚMULOS DE LEJANÍA EN LADERA ("semicírculos" y escalones en la costa, 05-12).
//
// La masa de lejanía es un disco de 40-120 m (pedregal, bosque…). Puesta en la VERTICAL del planeta
// sobre una ladera de θ, su borde de arriba queda enterrado y el de abajo flota r·tan θ: lo que asoma
// es medio disco, uno por celda de la rejilla. Apoyada en la NORMAL del suelo (medida a su escala),
// el borde entero va pegado al suelo. Se mide el hueco borde↔suelo con el reparto REAL del motor y la
// MISMA base que usan render y colliders (`propInstanceBasis`); contraprueba: con la vertical, el
// hueco es el de la ladera. Ver docs/history/2026-12-05-far-clumps-on-slopes.md
// ================================================================================================
namespace {
/// Ladera plana de 15° hacia `t` alrededor del jugador (cota > 0 en todo el alcance).
class SlopeField : public Haruka::World::Props::IPropSphereField {
public:
    glm::dvec3 t{1, 0, 0};
    double R = 6371000.0, k = std::tan(15.0 * 3.14159265358979 / 180.0);
    Haruka::World::Planet::FieldSample sampleAt(const glm::vec3&) const override { return {}; }
    double heightD(const glm::dvec3& d) const { return 2000.0 + k * R * glm::dot(glm::normalize(d), t); }
    float heightAt(const glm::vec3& d) const override { return (float)heightD(glm::dvec3(d)); }
};
}  // namespace

void test_prop_clump_slope() {
    beginTest("prop_clump_slope");
    using namespace Haruka::World::Props;
    const double R = 6371000.0;
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.31, 0.62, 0.72));
    SlopeField field;
    field.R = R;
    field.t = glm::normalize(glm::cross(up, glm::dvec3(0, 0, 1)));
    const glm::dvec3 cam = up * (R + 2002.0);

    PropScatterParams params; params.radius = R; params.seed = 7u;
    PropLayerTable table;
    PropLayer L;
    L.mesh = "rock"; L.density = 1.0f; L.claimRadius = 2.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f;
    L.slopeMin = 0.0f; L.slopeMax = 1.5f;
    table.layers.push_back(L);
    const std::vector<ScatteredProp> props = scatterPropsNear(field, cam, glm::dvec3(0.0), params, table);

    // Hueco máximo borde↔suelo / radio de la masa, con la normal guardada y con la vertical.
    auto rimGap = [&](const ScatteredProp& p, const glm::vec3& n) {
        const double r = 0.5 * (double)p.scale * Haruka::Tools::ProcGraph::kClumpFootprintM;
        // `dir` normalizado en DOBLE: un vec3 float tiene longitud 1 ± 6e-8, ±0,4 m de radio a 6371 km
        // (igual para todo prop, no depende de la ladera; aquí taparía lo que se mide).
        const glm::dvec3 P = glm::normalize(glm::dvec3(p.dir)) * (R + (double)p.heightM);
        const glm::dmat3 B = propInstanceBasis(p.dir, 0.0f, n);
        double worst = 0.0;
        for (int a = 0; a < 16; ++a) {
            const double ang = a * 6.283185307179586 / 16.0;
            const glm::dvec3 Q = P + B * glm::dvec3(r * std::cos(ang), 0.0, r * std::sin(ang));
            // Suelo en DOBLE: una dirección float a R = 6371 km son ~0,4 m de paso; mediría eso, no la masa.
            const double above = glm::length(Q) - R - field.heightD(Q);
            worst = std::max(worst, std::abs(above));
        }
        return worst / r;
    };
    size_t nClump = 0, nLoose = 0, looseWithUp = 0;
    double worstUp = 0.0, bestRadial = 1e9;
    for (const ScatteredProp& p : props) {
        if (p.mesh.rfind("clump#", 0) != 0) { ++nLoose; if (glm::dot(p.up, p.up) > 0.0f) ++looseWithUp; continue; }
        ++nClump;
        worstUp    = std::max(worstUp, rimGap(p, p.up));
        bestRadial = std::min(bestRadial, rimGap(p, glm::vec3(0.0f)));
    }
    std::printf("    %zu cúmulos, %zu sueltos · hueco borde/radio: normal del suelo %.4f · vertical %.3f (tan15° = %.3f)\n",
                nClump, nLoose, worstUp, bestRadial, field.k);
    CHECK(nClump > 50, "el scatter coloca cúmulos de lejanía (si no, el test no mide nada)");
    CHECK(worstUp < 0.01, "apoyado en la normal, el borde de la masa queda pegado a la ladera (<1 % del radio)");
    CHECK(bestRadial > 0.2, "contraprueba: en la vertical, el borde se entierra/flota ~tan15° del radio (el semicírculo)");
    CHECK(looseWithUp == 0, "los props sueltos siguen en la vertical (no se tumban árboles)");
}

// ================================================================================================
// LA MASA DE LEJANÍA CABE ENTERA: mide decenas de metros y el suelo se miraba solo en su centro, así que tapaba las calles
// de al lado ("la hierba sale encima de las carreteras", 22-12). Con calles de 12 m cada 150 m (plataformas de verdad),
// ninguna masa las pisa; contraprueba: sin preguntar por el sitio libre, muchas sí.
// ================================================================================================
void test_prop_clump_fits() {
    beginTest("prop_clump_fits");
    using namespace Haruka::World::Props;
    namespace T = Haruka::World::Terrain;
    namespace PG = Haruka::Tools::ProcGraph;
    const double R = 6371000.0;
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.31, 0.62, 0.72));
    // La malla no pasa de `kClumpReach`: es lo que se reserva.
    float reach = 0.0f;
    for (PG::TreeStyle st : { PG::TreeStyle::Broadleaf, PG::TreeStyle::Conifer, PG::TreeStyle::Palm, PG::TreeStyle::Shrub, PG::TreeStyle::Grass })
        for (int shape = 0; shape < 2; ++shape) for (uint32_t seed = 1; seed < 9; ++seed) for (float d : { 1.0f, 0.3f, 0.1f }) {
            const PG::TreeMeshData m = PG::bakeClumpMesh(seed, st, 9.0f, 0.3f, 1.2f, PG::kClumpFootprintM, d, shape);
            for (const glm::vec3& v : m.positions) reach = std::max(reach, std::hypot(v.x, v.z) / PG::kClumpFootprintM);
        }
    std::vector<T::TerrainPad> streets;
    for (int k = -14; k <= 14; ++k) {
        T::TerrainPad p; p.center = up; T::tangentFrame(up, p.east, p.north);
        const double x = 150.0 * k;
        p.count = 4; p.poly[0] = { x - 6, -2200 }; p.poly[1] = { x + 6, -2200 }; p.poly[2] = { x + 6, 2200 }; p.poly[3] = { x - 6, 2200 };
        p.heightM = 100.0; p.surface = 1; streets.push_back(p);
    }
    T::TerrainPads pads; pads.setRadius(R); pads.addGroup(streets);
    struct Field : IPropSphereField {
        const T::TerrainPads* pads; double R; bool ask;
        Haruka::World::Planet::FieldSample sampleAt(const glm::vec3&) const override { return {}; }
        float heightAt(const glm::vec3&) const override { return 100.0f; }
        float surfaceFertilityAt(const glm::vec3& d) const override { return pads->surfaceAt(glm::normalize(glm::dvec3(d)), R) ? 0.0f : 1.0f; }
        float freeRadiusAt(const glm::vec3& d, float m) const override {
            return ask ? (float)pads->surfacedDistance(glm::normalize(glm::dvec3(d)), R, m, [](uint32_t) { return true; }) : m;
        }
    } field;
    field.pads = &pads; field.R = R;
    PropScatterParams params; params.radius = R; params.seed = 7u;
    PropLayerTable table; PropLayer L;
    L.mesh = "shrub"; L.density = 1.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f; L.slopeMin = 0.0f; L.slopeMax = 1.5f;
    table.layers.push_back(L);
    size_t over[2] = {}, n[2] = {}; double ms[2] = {};
    for (int ask = 0; ask < 2; ++ask) {
        field.ask = ask == 1;
        const auto t0 = std::chrono::steady_clock::now();
        const auto props = scatterPropsNear(field, up * (R + 102.0), glm::dvec3(0.0), params, table);
        ms[ask] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        for (const ScatteredProp& p : props) {
            if (p.mesh.rfind("clump#", 0) != 0) continue;
            const glm::dvec3 d = glm::normalize(glm::dvec3(p.dir));
            if (std::abs(glm::dot(d - up, streets[0].east)) * R > 2000.0 || std::abs(glm::dot(d - up, streets[0].north)) * R > 2000.0) continue;
            ++n[ask];
            const double r = p.scale * PG::kClumpFootprintM * reach;
            if (pads.surfacedDistance(d, R, r, [](uint32_t) { return true; }) < r - 0.5) ++over[ask];
        }
    }
    std::printf("    malla hasta %.3f del tamaño (reserva %.2f) · pisan una calle: antes %zu de %zu, ahora %zu de %zu · siembra %.0f -> %.0f ms\n",
                reach, PG::kClumpReach, over[0], n[0], over[1], n[1], ms[0], ms[1]);
    CHECK(reach <= PG::kClumpReach, "la malla de la masa no pasa de lo que se le reserva");
    CHECK(over[0] * 5 > n[0], "CONTRAPRUEBA: mirando solo el centro, muchas masas pisan la calle");
    CHECK(over[1] == 0, "ninguna masa pisa una calle");
    CHECK(n[1] * 2 > n[0], "y entre las calles sigue habiendo masas");
}

// ================================================================================================
// SCATTER ANIDADO POR PÍXELES: moverse no hace aparecer/desaparecer nada de golpe (05-12).
//
// Con bandas, cada re-siembra (~30 m) desplazaba los anillos con la cámara: en sus bordes las celdas
// cambiaban de sueltos a masa de golpe (arcos alrededor del jugador, "semicírculos", árboles que
// aparecen). Anidado: la CPU emite un SUPERCONJUNTO y la GPU pesa con la distancia del frame
// (`propNestedWeight` = `lib/instance_lod.glsl`). Se mide, con la cámara movida 30 m:
//   1. al CAMBIAR de scatter (A → B), lo que pesa en B ya estaba en A en el mismo sitio, y lo que
//      pesaba en A sigue en B: el cambio de scatter no se ve;
//   2. el peso de cada instancia cambia poco con 30 m (se funde, no salta);
//   3. contraprueba: con bandas, ese mismo paso cambia props visibles de golpe.
// Ver docs/history/2026-12-05-props-nested-pixel-lod.md
// ================================================================================================
void test_prop_nested_stability() {
    beginTest("prop_nested_stability");
    using namespace Haruka::World::Props;
    const double R = 6371000.0;
    const glm::dvec3 up = glm::normalize(glm::dvec3(0.31, 0.62, 0.72));
    const glm::dvec3 t  = glm::normalize(glm::cross(up, glm::dvec3(0, 0, 1)));
    const glm::dvec3 camA = up * (R + 2.0);
    const glm::dvec3 camB = glm::normalize(up + t * (30.0 / R)) * (R + 2.0);

    PropLayerTable table;
    PropLayer L;
    L.mesh = "tree"; L.density = 0.6f; L.claimRadius = 2.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f;
    L.slopeMin = 0.0f; L.slopeMax = 1.5f;
    table.layers.push_back(L);
    FlatField field;

    PropScatterParams nested; nested.radius = R; nested.seed = 7u;
    nested.pixelLod.pixPerRad = 935.0f;   // 1080 px de alto, 60° de campo vertical
    nested.pixelLod.rangeM    = 6000.0f;
    const PropNestedLod nl = propNestedLod(nested.pixelLod, R, nested.lods[0].cellM);
    const auto A = scatterPropsNear(field, camA, glm::dvec3(0.0), nested, table);
    const auto B = scatterPropsNear(field, camB, glm::dvec3(0.0), nested, table);

    auto key = [](const ScatteredProp& p) {
        return ((uint64_t)p.cellSeed << 8) ^ ((uint64_t)p.lodKind << 5) ^ (uint64_t)p.lodLevel;
    };
    auto pos = [&](const ScatteredProp& p) { return glm::normalize(glm::dvec3(p.dir)) * (R + (double)p.heightM); };
    auto w = [&](const ScatteredProp& p, const glm::dvec3& cam) {
        const uint32_t h = (p.cellSeed ^ (p.cellSeed >> 15)) * 0x2C1B3C6Du;   // su sitio en la cola, uniforme
        return propNestedWeight(nl, p.lodKind, p.lodLevel, glm::length(pos(p) - cam), ((h >> 16) + 0.5) / 65536.0);
    };
    std::unordered_map<uint64_t, const ScatteredProp*> inA, inB;
    for (const auto& p : A) inA[key(p)] = &p;
    for (const auto& p : B) inB[key(p)] = &p;

    // 1. El cambio de scatter, visto desde B.
    size_t visB = 0, missInA = 0, lostFromA = 0, moved = 0;
    for (const auto& p : B) {
        if (w(p, camB) <= 1e-3f) continue;
        ++visB;
        auto it = inA.find(key(p));
        if (it == inA.end()) ++missInA;
        else if (glm::length(pos(*it->second) - pos(p)) > 1e-3) ++moved;
    }
    for (const auto& p : A)
        if (w(p, camB) > 1e-3f && inB.find(key(p)) == inB.end()) ++lostFromA;
    // 2. Cuánto cambia el peso con 30 m.
    float maxDw = 0.0f;
    for (const auto& p : A) maxDw = std::max(maxDw, std::abs(w(p, camA) - w(p, camB)));
    size_t nInd = 0, nFew = 0;
    for (const auto& p : A) (p.lodLevel == nl.lFine ? nInd : nFew)++;

    // 3. Contraprueba con bandas: props de A (dentro del alcance) que B ya no trae, o al revés.
    PropScatterParams bands; bands.radius = R; bands.seed = 7u; bands.fadeInM = 300.0f;
    auto ms = [](auto&& fn) { const auto t0 = std::chrono::steady_clock::now(); fn();
                              return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    double msNested = 1e9, msBands = 1e9;
    for (int rep = 0; rep < 3; ++rep) {
        msNested = std::min(msNested, ms([&] { (void)scatterPropsNear(field, camA, glm::dvec3(0.0), nested, table); }));
        msBands  = std::min(msBands,  ms([&] { (void)scatterPropsNear(field, camA, glm::dvec3(0.0), bands, table); }));
    }
    std::printf("    scatter: anidado %.1f ms · bandas %.1f ms\n", msNested, msBands);
    CHECK(msNested < msBands * 1.3, "el anidado no cuesta más de 1,3x el tiempo de scatter de las bandas");
    const auto LA = scatterPropsNear(field, camA, glm::dvec3(0.0), bands, table);
    const auto LB = scatterPropsNear(field, camB, glm::dvec3(0.0), bands, table);
    std::unordered_set<uint64_t> lb;
    for (const auto& p : LB) lb.insert(((uint64_t)p.cellSeed << 32) ^ std::hash<std::string>()(p.mesh));
    size_t bandPop = 0;
    for (const auto& p : LA) {
        const double d = glm::length(pos(p) - camB);
        if (d < 5500.0 && !lb.count(((uint64_t)p.cellSeed << 32) ^ std::hash<std::string>()(p.mesh))) ++bandPop;
    }

    std::printf("    anidado: %zu instancias (%zu del rango fino, %zu de los que llegan lejos; rangos %d..%d) · bandas: %zu\n",
                A.size(), nInd, nFew, nl.lTop, nl.lFine, LA.size());
    std::printf("    todos enteros hasta %.0f m, el rango fino fuera a %.0f m · visibles desde B: %zu · faltan en A: %zu · "
                "movidos: %zu · perdidos de A: %zu · peso max cambia %.3f en 30 m · bandas: %zu props de golpe\n",
                nl.wholeM(nl.lFine), nl.goneM(nl.lFine), visB, missInA, moved, lostFromA, maxDw, bandPop);
    CHECK(nInd > 1000 && nFew > 1000, "el anidado coloca de los que se van y de los que llegan lejos (si no, no mide nada)");
    CHECK(missInA == 0, "lo que pesa desde B ya estaba en el scatter de A (el cambio de scatter no hace aparecer nada)");
    CHECK(lostFromA == 0, "lo que pesaba en A sigue en B (el cambio de scatter no hace desaparecer nada)");
    CHECK(moved == 0, "y en el mismo sitio (la identidad es la celda, no la cámara)");
    // 4. SIEMPRE EL MISMO PROP: nada de masas, y cada uno a su tamaño y en su sitio, lo mire quien lo mire.
    size_t masses = 0, twice = 0, resized = 0; std::unordered_set<uint32_t> cellsA;
    for (const auto& p : A) { masses += isClumpProto(p.mesh); twice += !cellsA.insert(p.cellSeed).second; }
    for (const auto& p : B) { auto it = inA.find(key(p)); if (it != inA.end() && it->second->scale != p.scale) ++resized; }
    CHECK(masses == 0, "de lejos no hay masas: son los mismos props");
    CHECK(twice == 0 && resized == 0, "cada prop sale una vez y con el mismo tamaño desde los dos sitios");
    // 5. CUÁNTOS QUEDAN: por cada octava pasada del último entero, la cuarta parte (uno por celda de `thinPx` px).
    double near = 0.0, far = 0.0;
    const double d0 = nl.wholeM(nl.lFine);
    for (const auto& p : A) {
        const double d = glm::length(pos(p) - camA), wt = w(p, camA);
        if (d < d0) near += wt; else if (d > 1.9 * d0 && d < 2.1 * d0) far += wt;
    }
    near /= d0 * d0; far /= (2.1 * 2.1 - 1.9 * 1.9) * d0 * d0;
    std::printf("    densidad a 2 veces la distancia del último entero: %.3f de la de cerca (0,25)\n", far / near);
    CHECK(std::abs(far / near - 0.25) < 0.04, "al doble de lejos queda uno de cada cuatro");
    const double cellM2 = 4.0 * 3.14159265358979 * R * R / 6.0 / std::exp2(2.0 * nl.lFine);
    std::printf("    props por m² de cerca, contra los que cuenta el terreno (densidad 0,6): %.2f\n", near / 3.14159265358979 / (0.6 / cellM2));
    // 5b. EL GASTO DECIDE: en una pradera con pocos arbustos caben muchos más, y se dibujan más lejos; con un bosque, menos.
    for (float dens : { 0.05f, 0.6f }) {
        PropLayerTable t2 = table; t2.layers[0].density = dens;
        PropScatterParams ps = nested; float thin = 28.0f; size_t n = 0; int steps = 0; double load = 0.0, loadLast = 0.0; float thinLast = 0.0f;
        const double kMsEach = 20e-6;   // lo medido en el juego (16-19 ns por prop en el barrido)
        for (; steps < 8; ++steps) {
            ps.pixelLod.thinPx = thin;
            n = scatterPropsNear(field, camA, glm::dvec3(0.0), ps, t2).size();
            load = propLoad(0.5, 6.0, n * kMsEach, 2.0);   // 2 ms de CPU
            const float next = propThinPx(thin, load, thinLast > 0.0f ? propLoadSlope(thinLast, loadLast, thin, load) : 2.0);
            if (next == thin) break;
            thinLast = thin; loadLast = load; thin = next;
        }
        std::printf("    densidad %.2f: %zu props (%.2f ms de CPU de 2) con un representante cada %.1f px (enteros hasta %.0f m), en %d siembras\n", dens, n, n * kMsEach, thin,
                    propNestedLod(ps.pixelLod, R, 12.0f).wholeM(nl.lFine), steps + 1);
        CHECK(load < 1.0 && (load > 0.75 || thin == kThinPxMin || (load > 0.4 && propLoadSlope(thinLast, loadLast, thin, load) < 0.3)) && steps < 7, "el raleo se asienta donde lo dicen los ms, y no baila");
    }
    // 6. LO QUE FALTA LO PINTA EL TERRENO: la fracción que cree dibujada es la que hay de verdad, a cualquier distancia.
    double worst = 0.0;
    for (double lo = 200.0; lo < 5800.0; lo *= 1.25) {
        const double hi = lo * 1.25; double have = 0.0, say = 0.0, ring = 0.0;
        for (const auto& p : A) { const double d = glm::length(pos(p) - camA); if (d >= lo && d < hi) have += w(p, camA); }
        for (int i = 0; i < 32; ++i) { const double d = lo + (hi - lo) * (i + 0.5) / 32.0; say += propNestedKept(nl, d) * d; ring += d; }
        const double kept = have / ((hi * hi - lo * lo) * near), err = std::abs(kept - say / ring);
        worst = std::max(worst, err);
    }
    std::printf("    lo que el terreno cree que queda, contra lo que queda: peor error %.3f\n", worst);
    CHECK(worst < 0.05, "el terreno pinta justo la fracción que falta (±0,05)");
    // Cuántos se ven A MEDIO BORRAR. Todos a la vez durante la octava (lo de antes): `own` da igual, el peso es la parte que queda.
    size_t half = 0, halfBefore = 0, drawn = 0;
    for (const auto& p : A) {
        const double d = glm::length(pos(p) - camA);
        if (d > 0.88 * nested.pixelLod.rangeM) continue;   // el borde del alcance, aparte
        const float now = w(p, camA), before = p.lodLevel <= nl.lTop ? 1.0f : (float)std::clamp(nl.t(d) - (double)p.lodLevel + 1.0, 0.0, 1.0);
        drawn += now > 0.02f; half += now > 0.02f && now < 0.98f; halfBefore += before > 0.02f && before < 0.98f;
    }
    std::printf("    a medio borrar: %zu de %zu dibujados (antes %zu)\n", half, drawn, halfBefore);
    CHECK(halfBefore > 1000 && half * 5 < halfBefore, "casi todos se ven enteros: a medio borrar, menos de la quinta parte que antes");
    CHECK(maxDw < 0.95f, "y aun así ninguno salta: con 30 m ni el más rápido pasa de entero a nada");
    CHECK(bandPop > 50, "contraprueba: con bandas, el mismo paso cambia props de golpe");
    CHECK(A.size() < LA.size() * 13 / 10, "el anidado no cuesta más de 1,3x las instancias de las bandas");
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).

// ================================================================================================
// LO CONSTRUIDO ENCIMA: el reparto de CPU (árboles, rocas) sigue la MISMA regla que la cubierta en GPU — la
// `fertility` del material de la plataforma que cubre el punto. Un campo que dice "aquí hay losa" (0) en una
// franja de 40 m al este y "grava" (0,5) en otra al oeste: en la losa nada, en la grava menos, fuera igual.
// ================================================================================================
namespace {
class PavedField : public FlatField {
public:
    glm::dvec3 up, east;
    double R = 6371000.0;
    float surfaceFertilityAt(const glm::vec3& dir) const override {
        const double e = glm::dot(glm::dvec3(dir) - up, east) * R;
        if (e > 20.0 && e < 60.0) return 0.0f;     // la losa
        if (e < -20.0 && e > -60.0) return 0.5f;   // la grava
        return 1.0f;
    }
};
}  // namespace

void test_prop_scatter_surface() {
    beginTest("prop_scatter_surface");
    using namespace Haruka::World::Props;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0), up = glm::normalize(glm::dvec3(0.31, 0.62, 0.72));
    const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), up));
    const glm::dvec3 cam = up * (R + 2.0);
    PropScatterParams params; params.radius = R; params.seed = 7u;
    PropLayerTable table;
    PropLayer L; L.mesh = "tree"; L.density = 1.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f; L.slopeMin = 0.0f; L.slopeMax = 1.0f;
    table.layers.push_back(L);
    FlatField bare; PavedField paved; paved.up = up; paved.east = east; paved.R = R;
    const auto a = scatterPropsNear(bare, cam, pc, params, table);
    const auto b = scatterPropsNear(paved, cam, pc, params, table);
    auto zone = [&](const ScatteredProp& p) {
        const double e = glm::dot(glm::dvec3(p.dir) - up, east) * R;
        return (e > 20.0 && e < 60.0) ? 1 : ((e < -20.0 && e > -60.0) ? 2 : 0);
    };
    size_t a1 = 0, a2 = 0, a0 = 0, b1 = 0, b2 = 0, b0 = 0;
    for (const auto& p : a) { const int z = zone(p); (z == 1 ? a1 : z == 2 ? a2 : a0)++; }
    for (const auto& p : b) { const int z = zone(p); (z == 1 ? b1 : z == 2 ? b2 : b0)++; }
    std::printf("    losa: %zu -> %zu · grava (0,5): %zu -> %zu · fuera: %zu -> %zu\n", a1, b1, a2, b2, a0, b0);
    CHECK(a1 > 20 && a2 > 20, "CONTRAPRUEBA: sin nada encima sí hay árboles en las dos franjas");
    CHECK(b1 == 0, "en la losa (fertility 0) no se siembra nada");
    CHECK(b2 < a2 && b2 > 0, "en la grava (0,5) menos, pero alguno");
    CHECK(b0 == a0, "fuera, los mismos");
}

// ================================================================================================
// EL AGUA DE ENCIMA, DEL MAR O DE UN LAGO (23-12: crecían árboles dentro de los lagos; solo se miraba el mar). Un valle a 1000 m que
// baja hacia el este bajo un lago a 1000 m: el árbol se queda en la orilla seca, el junco entra hasta su hondura y la roca, hasta el fondo.
// ================================================================================================
namespace {
class LakeField : public FlatField {
public:
    glm::dvec3 up, east;
    double R = 6371000.0;
    bool lake = true;
    double eastM(const glm::vec3& d) const { return glm::dot(glm::dvec3(d) - up, east) * R; }
    float heightAt(const glm::vec3& d) const override { return 1000.0f - 0.05f * (float)eastM(d); }
    float waterLevelAt(const glm::vec3&) const override { return lake ? 1000.0f : 0.0f; }
};
}  // namespace

void test_prop_scatter_water() {
    beginTest("prop_scatter_water");
    using namespace Haruka::World::Props;
    LakeField f; f.up = glm::normalize(glm::dvec3(0.31, 0.62, 0.72)); f.east = glm::normalize(glm::cross(glm::dvec3(0, 1, 0), f.up));
    const glm::dvec3 cam = f.up * (f.R + 1002.0);
    PropScatterParams params; params.radius = f.R; params.seed = 7u;
    PropLayer L; L.mesh = "tree"; L.density = 1.0f;
    L.humMin = -1e3f; L.humMax = 1e3f; L.tempMin = -1e3f; L.tempMax = 1e3f; L.slopeMin = 0.0f; L.slopeMax = 1.0f;
    struct Got { size_t n = 0, wet = 0; float deepest = -1e9f; };
    auto sow = [&](float waterMaxM, bool lake) {
        f.lake = lake; L.waterMaxM = waterMaxM;
        PropLayerTable t; t.layers.push_back(L);
        Got g;
        for (const auto& p : scatterPropsNear(f, cam, glm::dvec3(0.0), params, t)) {
            const float depth = 1000.0f - f.heightAt(p.dir);
            ++g.n; if (depth > 0.0f) ++g.wet;
            g.deepest = std::max(g.deepest, depth);
        }
        return g;
    };
    const Got dry = sow(0.0f, false), tree = sow(0.0f, true), reed = sow(1.5f, true), rock = sow(PropLayer::kAnyWaterM, true);
    std::printf("    sin lago %zu (%zu donde irá el agua) · árbol %zu (%zu en el agua) · junco %zu (%zu, hasta %.2f m) · roca %zu (%zu)\n",
                dry.n, dry.wet, tree.n, tree.wet, reed.n, reed.wet, reed.deepest, rock.n, rock.wet);
    CHECK(dry.wet > 100, "CONTRAPRUEBA: sin lago sí crecen árboles ahí");
    CHECK(tree.wet == 0 && tree.deepest <= -PropLayer::kWetShoreM, "ningún árbol dentro del lago ni en la orilla mojada");
    CHECK(tree.n > 100 && tree.n + dry.wet <= dry.n, "en lo seco siguen creciendo");
    CHECK(reed.wet > 0 && reed.deepest <= 1.5f && reed.n < rock.n, "el que aguanta 1,5 m entra en el agua hasta esa hondura y no más");
    CHECK(rock.n == dry.n && rock.wet == dry.wet, "la roca va también en el lecho, igual que sin lago");

    // Las escenas de antes: `submerged` sigue valiendo, y lo que se guarda vuelve igual.
    auto parse = [](const char* js) { return PropLayerTable::fromJSON(nlohmann::json::parse(js)); };
    const PropLayerTable t = parse(R"({"propLayers":[{"mesh":"rock","submerged":true},{"mesh":"tree","submerged":false},{"mesh":"reed","waterMaxM":1.5}]})");
    CHECK(t.layers.size() == 3 && t.layers[0].waterMaxM == PropLayer::kAnyWaterM && t.layers[1].waterMaxM == 0.0f && t.layers[2].waterMaxM == 1.5f,
          "`submerged` de antes y `waterMaxM` se leen");
    const PropLayerTable back = PropLayerTable::fromJSON(nlohmann::json::object({ {"propLayers", t.toJSON()} }));
    CHECK(back.layers.size() == 3 && back.layers[0].waterMaxM == PropLayer::kAnyWaterM && back.layers[2].waterMaxM == 1.5f, "guardar y leer no lo cambia");
}



// ================================================================================================
// LA HIERBA POR NIVELES DE MALLA: con los niveles de los props (detalle 1 · 0,6 · 0,45) la mata pierde briznas
// deprisa — lo lejano cuesta mucho menos — pero TAPA LO MISMO (la superficie de las briznas no cambia), así que
// el paso de un nivel a otro no se ve como una franja de hierba distinta.
// ================================================================================================
void test_prop_grass_lods() {
    beginTest("prop_grass_lods");
    using namespace Haruka::Tools::ProcGraph;
    const float lv[3] = { 1.0f, 0.60f, 0.45f };   // `kLodDetail` de PropSystemBase
    size_t tris[3]; double area[3];
    for (int l = 0; l < 3; ++l) {
        Graph g;
        const int node = g.emplaceNode<TreeMeshNode>(77, 0.35f, 0.01f, 1.0f, 6, lv[l], TreeStyle::Grass);
        TreeMeshData m;
        bakeTreeMesh(g, node, m);
        tris[l] = m.indices.size() / 3;
        double a = 0.0;
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            const glm::vec3 p0 = m.positions[m.indices[t]], p1 = m.positions[m.indices[t + 1]], p2 = m.positions[m.indices[t + 2]];
            a += 0.5 * glm::length(glm::cross(p1 - p0, p2 - p0));
        }
        area[l] = a;
    }
    std::printf("    triángulos %zu · %zu · %zu · superficie %.4f · %.4f · %.4f m²\n", tris[0], tris[1], tris[2], area[0], area[1], area[2]);
    CHECK(tris[1] * 2 < tris[0] && tris[2] * 4 < tris[0], "el nivel 1 cuesta menos de la mitad y el 2 menos de un cuarto");
    CHECK(std::abs(area[1] / area[0] - 1.0) < 0.15 && std::abs(area[2] / area[0] - 1.0) < 0.15,
          "y tapan lo mismo (±15 %: las briznas que quedan tienen otras alturas)");
}


// ================================================================================================
// LA HIERBA DE LEJOS: el terreno pinta `1 − pxCover` (lo que las instancias ya no cubren, `terrain_node.frag`).
// Para que no haya borde: (1) donde las matas cubren entero, el terreno no pinta nada; (2) pasado su alcance, todo;
// (3) entre medias, lo que cubren las matas baja SIN saltos (lo que falta lo pone el terreno, también sin saltos).
// Con varios detalles del controlador (el alcance se mueve con el rendimiento).
// ================================================================================================
void test_prop_far_cover_seam() {
    beginTest("prop_far_cover_seam");
    using namespace Haruka::World::Props;
    int bad1 = 0, bad2 = 0, jumps = 0, cases = 0;
    for (float thr : { 0.6f, 1.64f, 2.29f, 8.0f }) {
        PxLod L; L.focalPx = 935.0f; L.widthM = 0.03f; L.thrPx = thr; L.tallM = 0.27f;
        const float reach = pxReachM(L);
        float prev = 1.0f;
        for (int i = 0; i <= 4000; ++i) {
            const float d = reach * 1.2f * (float)i / 4000.0f;
            const float inst = pxCover(L, d), terrain = 1.0f - inst;
            if (d < 0.99f * pxWholeM(L) && terrain > 1e-4f) ++bad1;
            if (d >= reach && terrain < 1.0f - 1e-4f) ++bad2;
            if (std::abs(inst - prev) > 0.02f) ++jumps;   // pasos de 0,03 % del alcance
            prev = inst;
        }
        ++cases;
        std::printf("    umbral %.2f px: alcance %.0f m · las matas cubren entero hasta %.0f m\n", thr, reach, pxWholeM(L));
        CHECK(reach > 160.0f, "las matas llegan hasta donde se distinguen, sobren o falten ms");
        // Lo que se dibuja es lo que se dice que tapan: la suma de opacidades × ancho, con el rango de cada grupo al azar.
        for (float f : { 0.5f, 1.5f, 4.0f }) {
            const float d = f * pxWholeM(L); if (d > 0.65f * reach) continue;
            double sum = 0.0; const int groups = 4000, K = 43;
            for (int g = 0; g < groups; ++g) for (int k = 0; k < K; ++k) sum += pxAlpha(L, K, (float)k + ((float)g + 0.5f) / groups, d);
            const double got = sum / groups / K * pxWiden(L, d);
            CHECK(std::abs(got - pxCover(L, d)) < 0.08 * std::max(pxWiden(L, d) < 1.3f ? 1.0f : pxCover(L, d), 0.05f), "y tapan lo que el terreno cree que tapan");
        }
    }
    CHECK(bad1 == 0, "donde las matas cubren entero, el terreno no pinta hierba (no se dobla)");
    CHECK(bad2 == 0, "pasado el alcance, el terreno la pinta entera (no hay hueco)");
    CHECK(jumps == 0, "y entre medias el relevo es continuo: sin franja");
}


// ================================================================================================
// EL PROP DE LEJOS COMO VOLUMEN PREFILTRADO (PropVolume.h): para CUALQUIER prop (árbol, conífera, roca), el
// volumen tiene que tapar lo mismo que la malla, píxel a píxel, a la resolución de cada nivel y desde varias
// direcciones (ejes y diagonales). Referencia: la malla trazada rayo a rayo (16 rayos por píxel). Lo que se exige:
// Con la regla de dibujo: el píxel mide 2 vóxeles del nivel usado, y solo donde el objeto ocupa ≥ 16 píxeles.
//   · cobertura TOTAL (la silueta entera): ±10 %;
//   · error medio por píxel (de 0 a 1): < 0,08 en ejes y < 0,12 en diagonales;
//   · color de lo que se ve: < 0,06 de diferencia media (0..1).
// ================================================================================================
namespace {
bool rayTri(const glm::vec3& o, const glm::vec3& d, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, float& t) {
    const glm::vec3 e1 = b - a, e2 = c - a, p = glm::cross(d, e2);
    const float det = glm::dot(e1, p);
    if (std::abs(det) < 1e-12f) return false;
    const float id = 1.0f / det; const glm::vec3 s = o - a;
    const float u = glm::dot(s, p) * id; if (u < 0.0f || u > 1.0f) return false;
    const glm::vec3 q = glm::cross(s, e1);
    const float v = glm::dot(d, q) * id; if (v < 0.0f || u + v > 1.0f) return false;
    t = glm::dot(e2, q) * id; return t > 0.0f;
}
struct VolErr { double total = 0, px = 0, col = 0; };
VolErr compareVolume(const Haruka::Tools::ProcGraph::TreeMeshData& m, const Haruka::World::Props::PropVolume& V, int li,
                     const glm::vec3& w, int* pixelsOut = nullptr) {
    using namespace Haruka::World::Props;
    const PropVolumeLevel& L = V.levels[li];
    const glm::vec3 c = propVolumeLevelLo(V, li) + 0.5f * glm::vec3(L.dim) * L.h;
    const float R = 0.5f * glm::length(glm::vec3(L.dim) * L.h) + L.h;
    const glm::vec3 e1 = glm::normalize(glm::cross(w, std::abs(w.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
    const glm::vec3 e2 = glm::cross(w, e1);
    // EL PÍXEL = 2 VÓXELES: la regla de dibujo elige el nivel cuyo vóxel mide como mucho medio píxel (Nyquist; con
    // vóxel = píxel lo que se ve es el aliasing de lo que pasa DENTRO del vóxel, que ningún prefiltrado guarda).
    const float pxM = 2.0f * L.h;
    const int np = (int)std::ceil(2.0f * R / pxM), sub = 6;
    double covM = 0, covV = 0, errPx = 0, errCol = 0, colW = 0; int pix = 0, pixMesh = 0;
    for (int py = 0; py < np; ++py)
        for (int px = 0; px < np; ++px) {
            double hm = 0, hv = 0; glm::dvec3 cm(0.0), cv(0.0);
            for (int sy = 0; sy < sub; ++sy)
                for (int sx = 0; sx < sub; ++sx) {
                    const float a = -R + ((float)px + ((float)sx + 0.5f) / sub) * pxM;
                    const float b = -R + ((float)py + ((float)sy + 0.5f) / sub) * pxM;
                    const glm::vec3 o = c + e1 * a + e2 * b - w * R;
                    float best = 1e30f; size_t bt = 0;
                    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
                        float tt;
                        if (rayTri(o, w, m.positions[m.indices[t]], m.positions[m.indices[t + 1]], m.positions[m.indices[t + 2]], tt) && tt < best) { best = tt; bt = t; }
                    }
                    if (best < 1e29f) {
                        hm += 1.0;
                        cm += m.colors.empty() ? glm::dvec3(0.5) : glm::dvec3(m.colors[m.indices[bt]]);
                    }
                    glm::vec3 col;
                    const float T = propVolumeTransmit(V, li, o, w, 2.0f * R, &col);
                    hv += 1.0 - T; cv += glm::dvec3(col);
                }
            hm /= sub * sub; hv /= sub * sub;
            if (hm > 0.0) ++pixMesh;   // la huella: píxeles que la malla toca
            if (hm <= 0.0 && hv <= 0.0) continue;
            ++pix; covM += hm; covV += hv; errPx += std::abs(hm - hv);
            if (hm > 0.25 && hv > 0.25) {
                const glm::dvec3 a = cm / (hm * sub * sub), b = cv / (hv * sub * sub);
                errCol += glm::length(a - b) / std::sqrt(3.0) * hm; colW += hm;
            }
        }
    if (pixelsOut) *pixelsOut = pixMesh;
    VolErr e;
    e.total = covM > 0 ? covV / covM - 1.0 : 0.0;
    e.px = pix ? errPx / pix : 0.0;
    e.col = colW > 0 ? errCol / colW : 0.0;
    return e;
}
} // namespace

void test_prop_volume_fidelity() {
    beginTest("prop_volume_fidelity");
    using namespace Haruka::Tools::ProcGraph;
    using namespace Haruka::World::Props;
    struct Case { const char* name; TreeMeshData m; };
    std::vector<Case> cases;
    for (auto [nm, st, hgt] : { std::tuple{ "frondosa", TreeStyle::Broadleaf, 9.0f }, std::tuple{ "conifera", TreeStyle::Conifer, 14.0f } }) {
        Graph g;
        const int node = g.emplaceNode<TreeMeshNode>(11, hgt, 0.25f, 1.0f, 6, 0.6f, st);
        g.compile();
        Case c{ nm, {} }; bakeTreeMesh(g, node, c.m); cases.push_back(std::move(c));
    }
    cases.push_back({ "roca", bakeRockMesh(5, 1.0f, 0.72f) });
    const glm::vec3 dirs[] = { {1,0,0}, {0,1,0}, {0,0,1}, glm::normalize(glm::vec3(1,1,1)), glm::normalize(glm::vec3(1,-0.4f,0.7f)) };
    double worstTot = 0, worstAx = 0, worstDiag = 0, worstCol = 0;
    for (const Case& cs : cases) {
        const PropVolume V = bakePropVolume(cs.m, 32, 4);
        CHECK(!V.empty(), "hay volumen");
        if (V.empty()) continue;
        std::printf("    %-9s %zu triángulos · nivel 0 %dx%dx%d (%.2f m) · %zu niveles · %.0f KB\n", cs.name, cs.m.indices.size() / 3,
                    V.levels[0].dim.x, V.levels[0].dim.y, V.levels[0].dim.z, V.levels[0].h, V.levels.size(), V.gpuBytes() / 1024.0);
        for (int li = 0; li < (int)V.levels.size(); ++li) {
            int pixels = 0;
            compareVolume(cs.m, V, li, dirs[0], &pixels);
            if (pixels < 16) break;   // el objeto entero en menos de 4×4 píxeles: ahí ya no hay forma que comparar
            std::printf("      nivel %d (%d px):", li, pixels);
            for (int d = 0; d < 5; ++d) {
                const VolErr e = compareVolume(cs.m, V, li, dirs[d]);
                std::printf("  [tot %+.0f%% px %.3f col %.3f]", e.total * 100, e.px, e.col);
                worstTot = std::max(worstTot, std::abs(e.total));
                (d < 3 ? worstAx : worstDiag) = std::max(d < 3 ? worstAx : worstDiag, e.px);
                worstCol = std::max(worstCol, e.col);
            }
            std::printf("\n");
        }
    }
    std::printf("    peor: total %.1f %% · píxel ejes %.3f · píxel diagonales %.3f · color %.3f\n", worstTot * 100, worstAx, worstDiag, worstCol);
    CHECK(worstTot < 0.10, "la silueta entera tapa lo mismo que la malla (±10 %)");
    CHECK(worstAx < 0.08, "píxel a píxel en los ejes, error medio < 0,08");
    CHECK(worstDiag < 0.12, "y en diagonal < 0,12");
    CHECK(worstCol < 0.06, "el color de lo que se ve es el de la malla");
}

// ================================================================================================
// EL NÚMERO DE PROPS NO BAILA (23-12: en el juego iba de 107 000 a 169 000 sin moverse del bosque). El lazo de verdad
// (`PropThinLoop`) contra un bosque de mentira: coste = props/ns por prop, medias de 1 s, siembras que tardan, y la cámara
// mirando 10 s al bosque y 10 s al cielo. La contraprueba es el lazo de antes.
// ================================================================================================
void test_prop_thin_loop_steady() {
    beginTest("prop_thin_loop_steady");
    using namespace Haruka::World::Props;
    struct Out { int changes = 0; double lo = 1e18, hi = 0.0, load = 0.0; };
    // Props con un representante cada `px`: al cuadrado, hasta que están todos (400 000).
    auto propsAt = [](double px) { return 169000.0 * std::min(std::pow(20.0 / px, 2.0), 400000.0 / 169000.0); };
    auto run = [&](bool old, double nsEach, double gpuNs, double walkMps, bool lookAway) {
        PropThinLoop L; double cpu = 0, gpu = 0, seedLeft = -1; float launch = 28.0f;
        double oldClock = -1e18, now = 0, oldGpuPeak = 0; float oldLast = 0; double oldLoad = 0;
        L.seeded(28.0f);
        Out o; float before = L.want;
        const double dt = 1.0 / 60.0;
        for (int i = 0; i < 60 * 240; ++i, now += dt) {
            const bool sky = lookAway && std::fmod(now, 20.0) > 10.0;
            const double seededN = propsAt(L.applied), drawnN = propsAt(std::max(L.shown, L.applied));
            const double c = seededN * nsEach * 1e-6 * (sky ? 0.5 : 1.0), g = drawnN * gpuNs * 1e-6 * (sky ? 0.1 : 1.0);
            cpu += (c - cpu) * 0.05; gpu += (g - gpu) * 0.05;
            bool reseed = false;
            if (!old) reseed = L.step(dt, walkMps * dt, cpu, 2.0, gpu, 6.0);
            else {
                const float want = std::max(L.want, L.applied);
                if (L.shown <= 0.0f) L.shown = want;
                const float st = std::exp2((float)dt / 3.0f);
                L.shown = std::max(L.applied, std::clamp(want, L.shown / st, L.shown * st));
                oldGpuPeak = std::max(gpu, oldGpuPeak * std::exp(-dt / 15.0));
                if (std::abs(L.shown / want - 1.0f) >= 0.02f || seedLeft >= 0 || oldClock < -1e17) oldClock = now;
                else if (now - oldClock > 2.0) {
                    oldClock = now;
                    const double load = propLoad(oldGpuPeak, 6.0, cpu, 2.0);
                    const float next = propThinPx(L.shown, load, oldLast > 0 ? propLoadSlope(oldLast, oldLoad, L.shown, load) : 2.0);
                    if (std::abs(next / L.shown - 1.0f) > 0.07f) {
                        oldGpuPeak *= (L.shown / next) * (L.shown / next);
                        oldLast = L.shown; oldLoad = load; L.want = next;
                    }
                    reseed = L.stale();
                }
            }
            if (reseed && seedLeft < 0) { launch = std::min(L.want, L.shown); seedLeft = 0.3; }
            if (seedLeft >= 0 && (seedLeft -= dt) < 0) { L.seeded(launch); oldClock = -1e18; }
            if (now > 60.0) {   // ya asentado
                o.changes += L.want != before; o.lo = std::min(o.lo, drawnN); o.hi = std::max(o.hi, drawnN);
            }
            before = L.want;
        }
        o.load = propLoad(propsAt(L.shown) * gpuNs * 1e-6, 6.0, propsAt(L.applied) * nsEach * 1e-6, 2.0);
        return o;
    };
    struct Case { const char* name; double cpuNs, gpuNs; } cases[] = { { "manda la CPU", 18.0, 10.0 }, { "manda la GPU", 5.0, 45.0 } };
    int oldChanges = 0;
    for (const Case& c : cases)
        for (int mode = 0; mode < 3; ++mode) {   // quieto · quieto girando la cabeza · andando y girando
            const double walk = mode == 2 ? 1.5 : 0.0;
            const Out a = run(true, c.cpuNs, c.gpuNs, walk, mode > 0), b = run(false, c.cpuNs, c.gpuNs, walk, mode > 0);
            oldChanges += a.changes;
            std::printf("    %s, %s: antes %d cambios (%.0f-%.0f props) · ahora %d (%.0f-%.0f), carga %.2f\n", c.name,
                        mode == 0 ? "quieto" : mode == 1 ? "girando" : "andando", a.changes, a.lo, a.hi, b.changes, b.lo, b.hi, b.load);
            CHECK(b.changes <= 1 && b.hi < 1.2 * b.lo, "asentado, como mucho un ajuste en 3 minutos: no va y viene por mirar a otro lado");
            CHECK(b.load > 0.70 && b.load < 1.0, "y se queda dentro del presupuesto, sin tirar sitio");
        }
    CHECK(oldChanges > 5, "contraprueba: el lazo de antes sí bailaba");

    // EL BOSQUE NO SE VACÍA (partida del 23-12: de 68 000 props a 426). 1) Un pico y luego se mira a otro lado. 2) Lo caro son los de
    // al lado: ralear no baja los ms. En los dos, ni un paso de más.
    auto forest = [](auto&& gpuAt) {
        PropThinLoop L; L.seeded(28.0f); double gpu = 0.0, seedLeft = -1.0; float launch = 28.0f, most = 28.0f;
        for (int i = 0; i < 60 * 180; ++i) {
            const double now = i / 60.0;
            gpu += (gpuAt(now, std::max(L.shown, L.applied)) - gpu) * 0.05;
            if (L.step(1.0 / 60.0, 0.02, 1.0, 2.0, gpu, 6.0) && seedLeft < 0) { launch = std::min(L.want, L.shown); seedLeft = 0.3; }
            if (seedLeft >= 0 && (seedLeft -= 1.0 / 60.0) < 0) L.seeded(launch);
            most = std::max(most, L.want);
        }
        return most;
    };
    const float away = forest([](double now, float) { return now < 6.0 ? 9.0 : 0.5; });
    const float near = forest([](double, float) { return 8.9; });
    std::printf("    pico y a otro lado: raleo como mucho %.0f px · caro lo de al lado: %.0f px (antes, 4445)\n", away, near);
    CHECK(away <= 57.0f && near <= 57.0f, "como mucho un paso: el bosque no se vacía");
}

HARUKA_REGISTER_TESTS(
    { "prop_thin_loop_steady", test_prop_thin_loop_steady },
    { "prop_volume_fidelity", test_prop_volume_fidelity },
    { "prop_far_cover_seam", test_prop_far_cover_seam },
    { "prop_grass_lods", test_prop_grass_lods },
    { "prop_scatter_surface", test_prop_scatter_surface },
    { "prop_scatter_water", test_prop_scatter_water },
    { "prop_lod_mesh", test_prop_lod_mesh },
    { "prop_lod_attributes", test_prop_lod_attributes },
    { "prop_scatter_radial", test_prop_scatter_radial },
    { "prop_scatter_stability", test_prop_scatter_stability },
    { "prop_biome", test_prop_biome },
    { "prop_variants", test_prop_variants },
    { "prop_density", test_prop_density },
    { "prop_map_biome", test_prop_map_biome },
    { "prop_scatter_cost", test_prop_scatter_cost },
    { "prop_clump_slope", test_prop_clump_slope },
    { "prop_clump_fits", test_prop_clump_fits },
    { "prop_nested_stability", test_prop_nested_stability });
