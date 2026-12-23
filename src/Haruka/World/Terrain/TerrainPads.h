/**
 * @file TerrainPads.h
 * @brief PLATAFORMAS: el suelo que se ALLANA bajo lo que se construye (un edificio, una plaza), encima
 *        del bake y del detalle, y que leen IGUAL el render y la física.
 *
 *     altura del suelo = pads( bake(dir) + detalle(dir) )
 *
 * ── POR QUÉ NO ES `TerrainDeform` NI `levelTerrain` ────────────────────────────────────────────────
 * `levelTerrain` edita una malla que el bake tapa (no tiene efecto; ver `PlanetarySystem.cpp`), y
 * `TerrainDeform` es una rejilla de 512 m anclada al jugador: una ciudad de 5 km no cabe, y lo que
 * está fuera del parche vuelve a su cota. Una plataforma es una FORMA (polígono convexo + cota + borde)
 * guardada en el mundo: no tiene resolución ni ancla, vale igual a 10 m que a 10 km, y no se pierde al
 * alejarse.
 *
 * ── LA FORMA ───────────────────────────────────────────────────────────────────────────────────────
 * Un polígono CONVEXO de hasta `kMaxVerts` lados en el plano tangente de su centro (metros: x por
 * `east`, y por `north`). Dentro, el suelo está a `heightM` (sobre el radio base, como `sampleHeight`)
 * más `slope · (x, y)`: una forma con pendiente es una RAMPA (`slope` = m de subida por m hacia este y
 * norte; 0 = plataforma llana). La cota del plano vale también en el borde, fuera.
 * Fuera, se funde con el terreno en `marginM` metros (smoothstep de la distancia al polígono). Varias
 * que se pisan se aplican EN ORDEN (la última manda donde las dos pesan 1).
 *
 * Fuera, el peso es `(1 − d²/m²)²` con `d` la distancia EUCLÍDEA al polígono y `m` el margen: vale 1
 * en el lado, 0 a `m` metros, con pendiente nula en los dos extremos (C1: sin arista al pie ni en el
 * canto). Se trabaja con `d²` para no necesitar `sqrt` (el `sqrt` double de GLSL en GL es de precisión
 * degradada en AMD). ⚠️ No con "el máximo de las distancias a los lados": en una esquina de ángulo θ
 * eso alcanza `m / sin(θ/2)` más allá del vértice — ilimitado en esquinas agudas, y el índice
 * (que reserva `m`) la perdía.
 *
 * ── UN SOLO DATO PARA LOS DOS LADOS ────────────────────────────────────────────────────────────────
 * ⚠️ La CPU NO evalúa desde los structs: evalúa desde el MISMO buffer de floats que sube a la GPU
 * (`packed()`), con las mismas operaciones en el mismo orden (`lib/terrain_pads.glsl`). Así la
 * paridad render↔física no depende de que dos representaciones coincidan: es un único dato.
 * Los centros van en DOS floats (alto + bajo: un float de dirección unitaria son 0,4 m en la
 * superficie); los ejes y los lados en float (su error crece con la distancia al centro: µm).
 *
 * ── ÍNDICE ─────────────────────────────────────────────────────────────────────────────────────────
 * Las plataformas se agrupan en GRUPOS (un asentamiento). Cada grupo tiene su plano tangente y una
 * rejilla de celdas con la lista de plataformas que tocan cada una (en orden de índice). Un punto mira
 * los grupos (pocos), la celda que le toca y solo esas plataformas. Cómo se hace la lista corta (celda,
 * toque exacto, la que tapa quita las de antes): `buildGroup`. Cada grupo guarda su índice: añadir o quitar
 * uno no rehace los demás (solo se vuelve a empaquetar, copiando).
 *
 * ⚠️ ENCIMA, LAS ZONAS: QUÉ GRUPOS MIRAR. Un punto recorría TODOS los grupos (proyección fp64 al plano del
 * grupo + una división fp64 cada uno) para descartar los que no le tocan. Con un grupo por asentamiento eran
 * pocos; pero cada vía de `RoadSystem` es un grupo, y la capital con sus carreteras son 143: medido en
 * partida (18-12, HARUKA_GPU_SPIKE_MS), `v5.gen` (generar nodos, `harukaTerrainPads` por texel) se comía
 * 25-83 ms de GPU por frame, y `TerrainPads::apply` el 36 % de la CPU de los jobs. Los grupos cuyos casquetes
 * se pisan forman una ZONA con su rejilla gruesa (`buildZones`): cada celda lista, en orden creciente, los
 * grupos que la alcanzan. El punto busca su celda en cada zona (pocas) y aplica solo esos grupos, en el
 * MISMO orden que antes: los que no lista no le tocan (la prueba es conservadora), así que la altura es
 * bit a bit la de recorrerlos todos (`terrain_pads_zones_exact`).
 *
 * ── HILOS ──────────────────────────────────────────────────────────────────────────────────────────
 * ⚠️ `sampleHeight` se llama desde los workers (anillos de colisión, props) mientras el hilo principal
 * puede añadir un asentamiento. El buffer publicado es INMUTABLE: cada cambio construye uno nuevo y lo
 * publica con un puntero atómico (leerlo es un `load` acquire, sin cerrojo: es el camino caliente). El
 * viejo no se libera enseguida — un lector puede estar a mitad de un `apply` (microsegundos)—: se
 * retira y se libera en un cambio posterior, pasados `kRetireSeconds`. Escribir (`addGroup`,
 * `removeGroup`, `clear`, `setRadius`) solo desde UN hilo.
 *
 * GL-free (tests en tests/World/Terrain/TestTerrainPads.cpp).
 */
#pragma once

#include "Haruka/World/Terrain/TerrainRelief.h"   // crestas, valles y cortados: van en el mismo buffer, debajo de las plataformas
#include <cassert>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <cstdint>
#include <cstring>
#include <vector>

namespace Haruka::World::Terrain {

/// Una plataforma, como la describe quien construye.
struct TerrainPad {
    static constexpr int kMaxVerts = 8;
    glm::dvec3 center{ 0.0, 1.0, 0.0 };   ///< dirección unitaria del centro
    glm::dvec3 east{ 1.0, 0.0, 0.0 };     ///< ejes del plano tangente en el centro (unitarios, ortogonales a `center`)
    glm::dvec3 north{ 0.0, 0.0, 1.0 };
    glm::dvec2 poly[kMaxVerts]{};         ///< el polígono CONVEXO, antihorario, en metros (x este, y norte)
    int        count = 0;
    double     heightM = 0.0;             ///< cota del suelo dentro, en el centro (m sobre el radio base)
    glm::dvec2 slope{ 0.0, 0.0 };         ///< pendiente (m por m, hacia east y north): una rampa; 0 = llana
    double     marginM = 4.0;             ///< ancho de la fusión con el terreno, fuera (m)
    /// LO QUE HAY ENCIMA dentro del polígono (sin el margen): el id de su fila en la tabla de materiales
    /// (`World/Materials/MaterialTable.h`), p. ej. la losa de una vía o el suelo de una casa. 0 = el propio terreno.
    /// Quien lo lee (la cubierta del suelo: crece según la `fertility` de ese material) lo hace por `surfaceAt`.
    uint16_t   surface = 0;
};

/// El marco tangente de una dirección: `east` = el ESTE DEL MAPA (longitud del juego `atan2(z, x)` DEcreciente:
/// el mapa se ve espejado), `north` hacia el polo +y; east × north = arriba.
inline void tangentFrame(const glm::dvec3& dir, glm::dvec3& east, glm::dvec3& north) {
    const glm::dvec3 up = glm::normalize(dir);
    glm::dvec3 e = glm::cross(glm::dvec3(0.0, 1.0, 0.0), up);
    if (glm::dot(e, e) < 1e-20) e = glm::dvec3(1.0, 0.0, 0.0);
    east = glm::normalize(e);
    north = glm::cross(up, east);
}

/// A pad given as a WORLD OBJECT (scene type `TerrainPad`): its polygon lies in the object's own horizontal plane
/// (corner = `position` + `orientation`·(x, 0, z), the object's local x and z) and is seen in the tangent plane of
/// the planet at the object's point. `planetCenter` = where the planet is. Corners in either turn (made
/// counter-clockwise here); more than `kMaxVerts` or fewer than 3 give `count` = 0 (an empty pad).
inline TerrainPad padFromLocalPolygon(const glm::dvec3& position, const glm::dquat& orientation, const glm::dvec3& planetCenter,
                                      const std::vector<glm::dvec2>& polyXZ, double heightM, double marginM) {
    TerrainPad pad;
    pad.center = glm::normalize(position - planetCenter);
    tangentFrame(pad.center, pad.east, pad.north);
    pad.heightM = heightM;
    pad.marginM = marginM;
    if (polyXZ.size() < 3 || polyXZ.size() > (size_t)TerrainPad::kMaxVerts) return pad;
    pad.count = (int)polyXZ.size();
    double area = 0.0;
    for (size_t k = 0; k < polyXZ.size(); ++k) {
        const glm::dvec3 d = orientation * glm::dvec3(polyXZ[k].x, 0.0, polyXZ[k].y);
        pad.poly[k] = { glm::dot(d, pad.east), glm::dot(d, pad.north) };
    }
    for (int k = 0; k < pad.count; ++k) {
        const glm::dvec2& a = pad.poly[k], & b = pad.poly[(k + 1) % pad.count];
        area += a.x * b.y - b.x * a.y;
    }
    if (area < 0.0) std::reverse(pad.poly, pad.poly + pad.count);
    return pad;
}

/**
 * @brief El conjunto de plataformas del planeta, empaquetado.
 *
 * Disposición de `packed()` (palabras de 32 bits; los enteros van como sus bits en un float):
 *   [0] nº de grupos (u) · [1] nº de ZONAS (u) · [2] palabra de la primera zona (u) · [3] palabra del RELIEVE (u; 0 = no hay)
 *   relieve: nº de juegos (u) · 0 · 0 · 0 · un grupo de 20 palabras por juego (sus listas son palabras de tramo) · los tramos (`relief::kWords`)
 *   grupo g en 4 + 20·g: chi.xyz · clo.xyz · east.xyz · north.xyz · x0 · y0 · celda (m) · nx (u) · ny (u) · celdas (u: palabra) · 0 · 0
 *   celdas: por celda 2 u — (palabra de su lista, cuántas)
 *   listas: u — palabra de cada plataforma
 *   zona z en [2] + 20·z: como un grupo, pero sus listas son ÍNDICES DE GRUPO (u, crecientes)
 *   plataforma: chi.xyz · clo.xyz · east.xyz · north.xyz · cota · margen² · lados (u) · material de encima (u, 0 = terreno) · pendiente.xy · 8 × (ax, ay, dx, dy, 1/|d|²)
 */
class TerrainPads {
public:
    static constexpr int kGroupWords = 20;
    static constexpr int kPadWords   = 18 + 5 * TerrainPad::kMaxVerts;   // 58
    static constexpr int kEdgeWord   = 18;                                // el primer lado

    static constexpr double kRetireSeconds = 5.0;

    TerrainPads() { rebuild(); }   // `packed()` vale desde el principio (4 palabras, 0 grupos)
    TerrainPads(const TerrainPads&) = delete;
    TerrainPads& operator=(const TerrainPads&) = delete;

    /// El radio base del planeta con que se dimensiona el índice (el MISMO que se pasará a `apply`).
    void setRadius(double radiusM) {
        if (radiusM > 0.0 && radiusM != m_radius) { m_radius = radiusM; m_index.clear(); for (ReliefSet& r : m_reliefs) r.g = GroupIndex{}; rebuild(); }   // el índice depende del radio
    }
    double radius() const { return m_radius; }
    /// Vacía todo.
    void clear() { m_groups.clear(); m_index.clear(); m_reliefs.clear(); ++m_reliefRevision; rebuild(); }
    /// Añade un juego de líneas de RELIEVE (una sierra: `TerrainRelief.h`). Va debajo de todas las plataformas. Devuelve su índice.
    int addRelief(std::vector<ReliefStroke> strokes) {
        m_reliefs.push_back(ReliefSet{ std::move(strokes), {} });
        rebuild();
        ++m_reliefRevision;
        return (int)m_reliefs.size() - 1;
    }
    void removeRelief(int r) {
        if (r < 0 || r >= (int)m_reliefs.size()) return;
        m_reliefs[(size_t)r] = ReliefSet{};
        rebuild();
        ++m_reliefRevision;
    }
    /// Sube cuando cambia el RELIEVE (no con las plataformas): quien rellenó las cuencas de los lagos las rehace. Solo el hilo que escribe.
    uint64_t reliefRevision() const { return m_reliefRevision; }
    /// Añade un GRUPO de plataformas (un asentamiento). Devuelve su índice.
    int addGroup(std::vector<TerrainPad> pads) {
        m_groups.push_back(std::move(pads));
        rebuild();
        return (int)m_groups.size() - 1;
    }
    /// Quita un grupo (sus plataformas dejan de allanar).
    void removeGroup(int g) {
        if (g < 0 || g >= (int)m_groups.size()) return;
        m_groups[(size_t)g].clear();
        m_index[(size_t)g] = GroupIndex{};
        rebuild();
    }
    bool   empty() const { return m_padCountLive.load(std::memory_order_acquire) == 0; }
    size_t padCount() const { return m_padCountLive.load(std::memory_order_acquire); }
    /// Sube con cada cambio: quien cachea alturas (nodos, colisión) lo compara.
    uint64_t revision() const { return m_revision.load(std::memory_order_acquire); }
    /// El buffer publicado que leen la CPU (`apply`) y la GPU (`lib/terrain_pads.glsl`). Inmutable;
    /// válido al menos `kRetireSeconds` tras el siguiente cambio.
    const std::vector<float>& packed() const { return *m_live.load(std::memory_order_acquire); }

    /// Casquete de cada grupo (dirección + coseno del radio angular, margen incluido): para saber qué
    /// nodos o parches de colisión hay que rehacer. Solo desde el hilo que escribe.
    struct Cap { glm::dvec3 center; double cosRadius; };
    const std::vector<Cap>& caps() const { return m_caps; }

    /**
     * @brief La altura `h` (m) en `dir` tras las plataformas. `radiusM` = el radio base del planeta
     *  (el mismo que el render: `uMisc.x` en `terrain_node.comp`).
     *  ⚠️ GEMELO de `harukaTerrainPads` (lib/terrain_pads.glsl): mismas operaciones, mismo orden.
     */
    static float apply(const float* w, size_t words, const glm::dvec3& dir, double radiusM, float h, float minFeatureM = 0.5f) {
        if (!w || words < 4) return h;
        h = applyRelief(w, dir, radiusM, h, minFeatureM);
        const uint32_t nz = bitsU(w[1]), zoneWord = bitsU(w[2]);
        double hd = (double)h;
        for (uint32_t z = 0; z < nz; ++z) {
            const float* Z = w + zoneWord + (size_t)kGroupWords * z;
            uint32_t list = 0, cnt = 0;
            if (!cellOf(w, Z, dir, radiusM, list, cnt)) continue;
            for (uint32_t k = 0; k < cnt; ++k) hd = groupApply(w, bitsU(w[list + k]), dir, radiusM, hd);
        }
        return (float)hd;
    }
    /// Solo el relieve dibujado (`TerrainRelief.h`), debajo de las plataformas. ⚠️ GEMELO de la primera mitad de `harukaTerrainGround`.
    static float applyRelief(const float* w, const glm::dvec3& dir, double radiusM, float h, float minFeatureM) {
        const uint32_t base = bitsU(w[3]);
        if (base == 0u) return h;
        relief::State st;
        glm::dvec3 p(0.0), wv(0.0);
        bool any = false;
        const uint32_t n = bitsU(w[base]);
        for (uint32_t g = 0; g < n; ++g) {
            uint32_t list = 0, cnt = 0;
            if (!cellOf(w, w + base + 4 + (size_t)kGroupWords * g, dir, radiusM, list, cnt)) continue;
            if (cnt > 0 && !any) { any = true; p = dir * radiusM; wv = relief::warp(p); }
            for (uint32_t k = 0; k < cnt; ++k) relief::stroke(w + bitsU(w[list + k]), dir, wv, radiusM, (double)h, st);
        }
        return any ? (float)relief::finish(st, p, (double)h, minFeatureM) : h;
    }
    /// Recorrer TODOS los grupos, sin zonas: la referencia de `terrain_pads_zones_exact` (lo que `apply` hacía hasta el 18-12).
    static float applyAllGroups(const float* w, size_t words, const glm::dvec3& dir, double radiusM, float h) {
        if (!w || words < 4) return h;
        h = applyRelief(w, dir, radiusM, h, 0.5f);
        const uint32_t ng = bitsU(w[0]);
        double hd = (double)h;
        for (uint32_t g = 0; g < ng; ++g) hd = groupApply(w, g, dir, radiusM, hd);
        return (float)hd;
    }
    /**
     * @brief EL MATERIAL DE ENCIMA en `dir`: el `surface` de la última plataforma (en el orden de `apply`) que tiene
     *  uno y cuyo polígono contiene el punto; 0 = ninguna (el terreno). El margen no cuenta: ahí ya es terreno.
     *  ⚠️ GEMELO de `harukaTerrainSurface` (lib/terrain_pads.glsl).
     */
    static uint32_t surfaceAt(const float* w, size_t words, const glm::dvec3& dir, double radiusM) {
        if (!w || words < 4) return 0u;
        const uint32_t nz = bitsU(w[1]), zoneWord = bitsU(w[2]);
        uint32_t s = 0u;
        for (uint32_t z = 0; z < nz; ++z) {
            const float* Z = w + zoneWord + (size_t)kGroupWords * z;
            uint32_t list = 0, cnt = 0;
            if (!cellOf(w, Z, dir, radiusM, list, cnt)) continue;
            for (uint32_t k = 0; k < cnt; ++k) {
                uint32_t gl = 0, gc = 0;
                const uint32_t g = bitsU(w[list + k]);
                if (!cellOf(w, w + 4 + (size_t)kGroupWords * g, dir, radiusM, gl, gc)) continue;
                for (uint32_t j = 0; j < gc; ++j) s = padSurface(w + bitsU(w[gl + j]), dir, radiusM, s);
            }
        }
        return s;
    }
    uint32_t surfaceAt(const glm::dvec3& dir, double radiusM) const {
        const std::vector<float>* p = m_live.load(std::memory_order_acquire);
        return p->size() > 4 ? surfaceAt(p->data(), p->size(), dir, radiusM) : 0u;
    }
    /**
     * @brief A cuántos metros de `dir` está lo CONSTRUIDO más cercano (una plataforma cuyo `surface` cumple `blocks(id)`):
     *  0 = dentro de ella, `maxM` = nada tan cerca. Lo pide quien instala algo ANCHO (la masa de lejanía de 40-120 m):
     *  mirar solo su centro la dejaba encima de las calles y las casas de al lado.
     */
    template <class Blocks>
    double surfacedDistance(const glm::dvec3& dir, double radiusM, double maxM, Blocks&& blocks) const {
        const std::vector<float>& P = packed();
        const float* w = P.data();
        double best = maxM;
        if (P.size() <= 4) return best;
        for (uint32_t g = 0; g < bitsU(w[0]) && best > 0.0; ++g) {
            const float* G = w + 4 + (size_t)kGroupWords * g;
            const int nx = (int)bitsU(G[15]), ny = (int)bitsU(G[16]);
            if (nx <= 0 || ny <= 0) continue;
            const glm::dvec3 q = dir - loadD(G);
            const double cell = (double)G[14];
            const double x = radiusM * (q.x * (double)G[6] + q.y * (double)G[7] + q.z * (double)G[8]) - (double)G[12];
            const double y = radiusM * (q.x * (double)G[9] + q.y * (double)G[10] + q.z * (double)G[11]) - (double)G[13];
            if (x < -best || y < -best || x > nx * cell + best || y > ny * cell + best) continue;
            const int i0 = std::max(0, (int)std::floor((x - best) / cell)), i1 = std::min(nx - 1, (int)std::floor((x + best) / cell));
            const int j0 = std::max(0, (int)std::floor((y - best) / cell)), j1 = std::min(ny - 1, (int)std::floor((y + best) / cell));
            for (int j = j0; j <= j1; ++j)
                for (int i = i0; i <= i1; ++i) {
                    const float* C = w + bitsU(G[17]) + 2u * ((uint32_t)j * (uint32_t)nx + (uint32_t)i);
                    for (uint32_t k = 0; k < bitsU(C[1]); ++k) {
                        const float* pad = w + bitsU(w[bitsU(C[0]) + k]);
                        const uint32_t s = bitsU(pad[15]);
                        if (s != 0u && blocks(s)) best = std::min(best, padDistance(pad, dir, radiusM));
                    }
                }
        }
        return best;
    }
    /// Una plataforma: su `surface` si lo tiene y el punto cae en su polígono; si no, `cur`. ⚠️ Gemelo de `harukaPadSurface`.
    static uint32_t padSurface(const float* P, const glm::dvec3& dir, double radiusM, uint32_t cur) {
        const uint32_t s = bitsU(P[15]);
        if (s == 0u) return cur;
        const glm::dvec3 q = dir - loadD(P);
        const double lx = radiusM * (q.x * (double)P[6] + q.y * (double)P[7] + q.z * (double)P[8]);
        const double ly = radiusM * (q.x * (double)P[9] + q.y * (double)P[10] + q.z * (double)P[11]);
        const uint32_t n = bitsU(P[14]);
        for (uint32_t i = 0; i < n; ++i) {
            const float* E = P + kEdgeWord + 5 * i;
            const double px = lx - (double)E[0], py = ly - (double)E[1];
            if ((double)E[2] * py - (double)E[3] * px < 0.0) return cur;   // fuera de un lado
        }
        return n >= 3u ? s : cur;
    }
    /// `minFeatureM` = lo que mide el triángulo que llevará esta altura (como en `terrainDetail`): solo lo usa el relieve.
    float apply(const glm::dvec3& dir, double radiusM, float h, float minFeatureM = 0.5f) const {
        const std::vector<float>* p = m_live.load(std::memory_order_acquire);
        return p->size() > 4 ? apply(p->data(), p->size(), dir, radiusM, h, minFeatureM) : h;
    }

private:
    static uint32_t bitsU(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
    static float    uBits(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
    static glm::dvec3 loadD(const float* p) {
        return glm::dvec3((double)p[0] + (double)p[3], (double)p[1] + (double)p[4], (double)p[2] + (double)p[5]);
    }
    static void storeD(float* p, const glm::dvec3& v) {
        for (int k = 0; k < 3; ++k) { const float hi = (float)v[k]; p[k] = hi; p[3 + k] = (float)(v[k] - (double)hi); }
    }

    /// La celda de `dir` en la rejilla con cabecera `G` (un grupo o una zona: misma forma): su lista y cuántas.
    /// false = fuera de la rejilla. ⚠️ Gemelo de `harukaPadCell`.
    static bool cellOf(const float* w, const float* G, const glm::dvec3& dir, double radiusM, uint32_t& list, uint32_t& cnt) {
        const glm::dvec3 c = loadD(G);
        const glm::dvec3 e((double)G[6], (double)G[7], (double)G[8]);
        const glm::dvec3 n((double)G[9], (double)G[10], (double)G[11]);
        const glm::dvec3 q = dir - c;
        const double lx = radiusM * (q.x * e.x + q.y * e.y + q.z * e.z);
        const double ly = radiusM * (q.x * n.x + q.y * n.y + q.z * n.z);
        const double cell = (double)G[14];
        const double fx = (lx - (double)G[12]) / cell, fy = (ly - (double)G[13]) / cell;
        const uint32_t nx = bitsU(G[15]), ny = bitsU(G[16]);
        if (fx < 0.0 || fy < 0.0 || fx >= (double)nx || fy >= (double)ny) return false;
        const uint32_t ci = (uint32_t)fy * nx + (uint32_t)fx;
        const float* C = w + bitsU(G[17]) + 2u * ci;
        list = bitsU(C[0]); cnt = bitsU(C[1]);
        return true;
    }
    /// Metros de `dir` al polígono de una plataforma (0 = dentro).
    static double padDistance(const float* P, const glm::dvec3& dir, double radiusM) {
        const glm::dvec3 q = dir - loadD(P);
        const glm::dvec2 p(radiusM * (q.x * (double)P[6] + q.y * (double)P[7] + q.z * (double)P[8]),
                           radiusM * (q.x * (double)P[9] + q.y * (double)P[10] + q.z * (double)P[11]));
        bool inside = true;
        double d = 1e30;
        for (uint32_t i = 0; i < bitsU(P[14]); ++i) {
            const float* E = P + kEdgeWord + 5 * i;
            const glm::dvec2 a((double)E[0], (double)E[1]), e((double)E[2], (double)E[3]);
            if (cross2(e, p - a) < 0.0) inside = false;
            d = std::min(d, segPointDist(a, a + e, p));
        }
        return inside ? 0.0 : d;
    }
    /// Las plataformas del grupo `g` sobre `hd`. ⚠️ Gemelo de `harukaPadGroup`.
    static double groupApply(const float* w, uint32_t g, const glm::dvec3& dir, double radiusM, double hd) {
        uint32_t list = 0, cnt = 0;
        if (!cellOf(w, w + 4 + (size_t)kGroupWords * g, dir, radiusM, list, cnt)) return hd;
        for (uint32_t k = 0; k < cnt; ++k) hd = padApply(w + bitsU(w[list + k]), dir, radiusM, hd);
        return hd;
    }

    /// Una plataforma sobre la altura `h`. ⚠️ Gemelo de `harukaPadApply`.
    static double padApply(const float* P, const glm::dvec3& dir, double radiusM, double h) {
        const glm::dvec3 c = loadD(P);
        const glm::dvec3 q = dir - c;
        const double lx = radiusM * (q.x * (double)P[6] + q.y * (double)P[7] + q.z * (double)P[8]);
        const double ly = radiusM * (q.x * (double)P[9] + q.y * (double)P[10] + q.z * (double)P[11]);
        const double m2 = (double)P[13];
        const uint32_t n = bitsU(P[14]);
        bool inside = true;
        double d2 = 1e30;
        for (uint32_t i = 0; i < n; ++i) {
            const float* E = P + kEdgeWord + 5 * i;
            const double px = lx - (double)E[0], py = ly - (double)E[1];
            const double dx = (double)E[2], dy = (double)E[3];
            if (dx * py - dy * px < 0.0) inside = false;     // a la derecha del lado (antihorario): fuera
            double t = (px * dx + py * dy) * (double)E[4];
            t = t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
            const double ex = px - t * dx, ey = py - t * dy;
            d2 = std::min(d2, ex * ex + ey * ey);
        }
        if (inside) d2 = 0.0;
        if (d2 >= m2) return h;
        const double s = 1.0 - d2 / m2;
        const double top = (double)P[12] + lx * (double)P[16] + ly * (double)P[17];   // el plano: llano o rampa
        return h + (top - h) * (s * s);
    }

    // ── Geometría del índice (solo `rebuild`) ──
    static double cross2(const glm::dvec2& a, const glm::dvec2& b) { return a.x * b.y - a.y * b.x; }
    static double segPointDist(const glm::dvec2& a, const glm::dvec2& b, const glm::dvec2& p) {
        const glm::dvec2 e = b - a, w = p - a;
        const double L2 = glm::dot(e, e);
        const double t = L2 > 0.0 ? std::clamp(glm::dot(w, e) / L2, 0.0, 1.0) : 0.0;
        return glm::length(w - e * t);
    }
    /// `p` dentro del polígono convexo (cualquier giro; el borde cuenta como dentro).
    static bool insideConvex(const glm::dvec2* v, int n, const glm::dvec2& p) {
        bool pos = false, neg = false;
        for (int i = 0; i < n; ++i) {
            const double c = cross2(v[(i + 1) % n] - v[i], p - v[i]);
            pos |= c > 0.0; neg |= c < 0.0;
        }
        return !(pos && neg);
    }
    static bool segsCross(const glm::dvec2& a, const glm::dvec2& b, const glm::dvec2& c, const glm::dvec2& d) {
        const double d1 = cross2(b - a, c - a), d2 = cross2(b - a, d - a), d3 = cross2(d - c, a - c), d4 = cross2(d - c, b - c);
        return ((d1 > 0.0) != (d2 > 0.0)) && ((d3 > 0.0) != (d4 > 0.0));
    }
    /// Distancia entre dos polígonos convexos (0 si se pisan).
    static double convexDistance(const glm::dvec2* A, int na, const glm::dvec2* B, int nb) {
        if (insideConvex(B, nb, A[0]) || insideConvex(A, na, B[0])) return 0.0;
        double d = 1e300;
        for (int i = 0; i < na; ++i)
            for (int k = 0; k < nb; ++k) {
                const glm::dvec2 &a = A[i], &b = A[(i + 1) % na], &c = B[k], &e = B[(k + 1) % nb];
                if (segsCross(a, b, c, e)) return 0.0;
                d = std::min({ d, segPointDist(a, b, c), segPointDist(c, e, a) });
            }
        return d;
    }
    /// El polígono de la forma (antihorario, como lo lee `padApply`) contiene el cuadrilátero entero con `slack` m de
    /// holgura a cada lado: todo punto de la celda queda dentro (peso 1).
    static bool coversQuad(const glm::dvec2* poly, int n, const glm::dvec2* quad, double slack) {
        for (int i = 0; i < n; ++i) {
            const glm::dvec2 a = poly[i], e = poly[(i + 1) % n] - a;
            const double L = glm::length(e);
            if (L <= 0.0) continue;
            for (int k = 0; k < 4; ++k)
                if (cross2(e, quad[k] - a) / L < slack) return false;
        }
        return true;
    }

    /// El índice de UN grupo, guardado: `rebuild` solo indexa los grupos nuevos y empaqueta copiando los demás.
    struct GroupIndex {
        bool built = false;
        glm::dvec3 gc{ 0.0 }, ge{ 0.0 }, gn{ 0.0 };
        double x0 = 0.0, y0 = 0.0, cell = 1.0, cosMin = 1.0;
        uint32_t nx = 0, ny = 0;
        std::vector<float>    padWords;    ///< `kPadWords` por forma, en orden
        std::vector<uint32_t> cellStart;   ///< nx·ny + 1: dónde empieza la lista de cada celda en `cellPads`
        std::vector<uint32_t> cellPads;    ///< índices de forma (en el grupo), ordenados en cada celda
        /// Hasta dónde alcanza cada forma (para las ZONAS): su centro y su radio (polígono + margen + 1 m).
        std::vector<glm::dvec3> padCenter;
        std::vector<double>     padReach;
    };
    /// Un juego de líneas de relieve y su rejilla (los tramos, en `g.padWords`).
    struct ReliefSet { std::vector<ReliefStroke> strokes; GroupIndex g; };
    void buildRelief(ReliefSet& r);
    void packRelief();
    void buildZones(const std::vector<size_t>& live);
    void buildGroup(size_t g);
    void rebuild();

    std::vector<std::vector<TerrainPad>> m_groups;
    std::vector<GroupIndex> m_index;   ///< paralelo a `m_groups`
    std::vector<ReliefSet>  m_reliefs;
    uint64_t m_reliefRevision = 0;
    std::vector<float> m_packed;   ///< lo que construye `rebuild` (solo el hilo que escribe)
    std::vector<Cap>   m_caps;
    size_t   m_padCount = 0;
    std::atomic<size_t>   m_padCountLive{ 0 };
    std::atomic<uint64_t> m_revision{ 0 };
    std::unique_ptr<std::vector<float>>            m_cur;       ///< dueño del publicado
    std::atomic<const std::vector<float>*>         m_live{ nullptr };
    struct Retired { std::chrono::steady_clock::time_point at; std::unique_ptr<std::vector<float>> buf; };
    std::vector<Retired> m_retired;
    double   m_radius = 0.0;   ///< 0 hasta `setRadius`: sin radio no hay índice (no hay Tierra por defecto)
};

inline void TerrainPads::buildGroup(size_t gi) {
    const std::vector<TerrainPad>& pads = m_groups[gi];
    GroupIndex& G = m_index[gi];
    G = GroupIndex{};
    G.built = true;
    if (pads.empty()) return;
    assert(m_radius > 0.0 && "TerrainPads: setRadius antes de añadir plataformas");
    // El radio de `setRadius` dimensiona el índice; `apply` debe recibir el mismo (las cajas se inflan
    // además con el margen + 1 m).
    const double kR = m_radius;
    glm::dvec3 sum(0.0);
    for (const TerrainPad& p : pads) sum += glm::normalize(p.center);
    G.gc = glm::normalize(sum);
    tangentFrame(G.gc, G.ge, G.gn);
    // Las plataformas (bloques sin direcciones absolutas: se copian tal cual al empaquetar).
    struct Box { double lx0, ly0, lx1, ly1; };
    std::vector<Box> boxes;
    boxes.reserve(pads.size());
    G.padWords.assign(pads.size() * (size_t)kPadWords, 0.0f);
    G.cosMin = 1.0;
    for (size_t k = 0; k < pads.size(); ++k) {
        const TerrainPad& p = pads[k];
        float* P = G.padWords.data() + k * (size_t)kPadWords;
        const glm::dvec3 c = glm::normalize(p.center);
        storeD(P, c);
        for (int i = 0; i < 3; ++i) { P[6 + i] = (float)p.east[i]; P[9 + i] = (float)p.north[i]; }
        P[12] = (float)p.heightM;
        P[16] = (float)p.slope.x; P[17] = (float)p.slope.y;
        P[15] = uBits((uint32_t)p.surface);   // el material de encima (0 = el terreno)
        const double margin = std::max(p.marginM, 0.01);
        P[13] = (float)(margin * margin);
        const int n = std::clamp(p.count, 0, TerrainPad::kMaxVerts);
        P[14] = uBits((uint32_t)n);
        // Los lados: origen, vector y 1/|vector|² (polígono antihorario).
        double rx = 0.0;
        for (int i = 0; i < n; ++i) {
            const glm::dvec2 a = p.poly[i], b = p.poly[(i + 1) % n];
            float* E = P + kEdgeWord + 5 * i;
            E[0] = (float)a.x; E[1] = (float)a.y;
            E[2] = (float)(b.x - a.x); E[3] = (float)(b.y - a.y);
            const double L2 = (double)E[2] * (double)E[2] + (double)E[3] * (double)E[3];
            E[4] = (float)(L2 > 0.0 ? 1.0 / L2 : 0.0);
            rx = std::max(rx, std::sqrt(a.x * a.x + a.y * a.y));
        }
        // Su caja en el plano del grupo: el centro proyectado ± (radio + margen + 1 m).
        const glm::dvec3 q = c - G.gc;
        const double cx = kR * glm::dot(q, G.ge), cy = kR * glm::dot(q, G.gn);
        const double rr = rx + p.marginM + 1.0;
        boxes.push_back({ cx - rr, cy - rr, cx + rr, cy + rr });
        G.padCenter.push_back(c);
        G.padReach.push_back(rr);
        G.cosMin = std::min(G.cosMin, std::cos(std::acos(std::clamp(glm::dot(c, G.gc), -1.0, 1.0)) + rr / kR));
    }

    // La rejilla. Lo que paga un punto es la LONGITUD de la lista de su celda (cada entrada, hasta 8 lados en fp64,
    // en la CPU y en la GPU: vértices del agua, nodos, píxeles del terreno). Tres reglas la dejan corta:
    //  · celda = MEDIA mediana del lado de las cajas (la mitad de una plataforma típica). ⚠️ No la raíz del área
    //    media: unas pocas zonas de kilómetros (la ciudad, el golfo) la dominan, y la capital (3 300 formas) tenía
    //    celdas de 210 m con hasta 96 formas en la lista (13-12, RenderDoc: el agua y el terreno se iban en esto);
    //  · una forma entra solo en las celdas que su polígono + margen TOCA de verdad, no en todas las de su caja
    //    (la caja de una zona de 2 km en diagonal cubre kilómetros que no toca);
    //  · si una forma CUBRE una celda entera (todo dentro: peso 1), las anteriores de esa celda no cuentan (manda
    //    la última) y se quitan de la lista.
    // Capital medida (test `terrain_pads_capital_cost`): formas por punto, media 45 → 2,5 (las que lo alcanzan de
    // verdad: 1,7), máx 96 → 9. Las pruebas son conservadoras con `kSlackM` (los lados se guardan en float; el paso
    // del plano del grupo al de la forma no es afín por la curvatura: micras a kilómetros): una celda dudosa se
    // lista, nunca se pierde. Se prueba primero por BLOQUES de `kBlock`² celdas (fuera o tapado entero: de una
    // vez), y celda a celda solo en el borde: las zonas de kilómetros no recorren cientos de miles de celdas.
    constexpr double kSlackM = 1.0;
    constexpr uint32_t kBlock = 8;
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    std::vector<double> sides;
    sides.reserve(boxes.size());
    for (const Box& b : boxes) {
        x0 = std::min(x0, b.lx0); y0 = std::min(y0, b.ly0); x1 = std::max(x1, b.lx1); y1 = std::max(y1, b.ly1);
        sides.push_back(std::max(b.lx1 - b.lx0, b.ly1 - b.ly0));
    }
    std::nth_element(sides.begin(), sides.begin() + (std::ptrdiff_t)(sides.size() / 2), sides.end());
    double cell = std::max(sides[sides.size() / 2] * 0.5, 1.0);
    while ((x1 - x0) / cell * (y1 - y0) / cell > 512.0 * 512.0) cell *= 1.5;
    const uint32_t nx = (uint32_t)std::max(1.0, std::ceil((x1 - x0) / cell));
    const uint32_t ny = (uint32_t)std::max(1.0, std::ceil((y1 - y0) / cell));
    G.x0 = x0; G.y0 = y0; G.cell = cell; G.nx = nx; G.ny = ny;
    // Las esquinas de la rejilla como direcciones (exacto: las coordenadas del grupo son la proyección
    // ortográfica de la dirección sobre `ge`, `gn`).
    std::vector<glm::dvec3> corner((size_t)(nx + 1) * (ny + 1));
    for (uint32_t j = 0; j <= ny; ++j)
        for (uint32_t i = 0; i <= nx; ++i) {
            const double gx = (x0 + i * cell) / kR, gy = (y0 + j * cell) / kR;
            const double a = std::sqrt(std::max(0.0, 1.0 - gx * gx - gy * gy));
            corner[(size_t)j * (nx + 1) + i] = G.gc * a + G.ge * gx + G.gn * gy;
        }
    std::vector<std::vector<uint32_t>> cells((size_t)nx * ny);
    for (size_t k = 0; k < pads.size(); ++k) {   // en orden: las listas salen ordenadas por índice
        const TerrainPad& p = pads[k];
        const Box& l = boxes[k];
        const int n = std::clamp(p.count, 0, TerrainPad::kMaxVerts);
        if (n < 3) continue;
        const glm::dvec3 pc = glm::normalize(p.center);
        const double reach = std::max(p.marginM, 0.01) + kSlackM;
        const uint32_t i0 = (uint32_t)std::clamp((l.lx0 - x0) / cell, 0.0, (double)nx - 1), i1 = (uint32_t)std::clamp((l.lx1 - x0) / cell, 0.0, (double)nx - 1);
        const uint32_t j0 = (uint32_t)std::clamp((l.ly0 - y0) / cell, 0.0, (double)ny - 1), j1 = (uint32_t)std::clamp((l.ly1 - y0) / cell, 0.0, (double)ny - 1);
        auto at = [&](uint32_t i, uint32_t j) {   // esquina (i, j) de la rejilla en el plano de la forma
            const glm::dvec3 q = corner[(size_t)j * (nx + 1) + i] - pc;
            return glm::dvec2(kR * glm::dot(q, p.east), kR * glm::dot(q, p.north));
        };
        auto put = [&](uint32_t i, uint32_t j, bool covers) {
            auto& list = cells[(size_t)j * nx + i];
            if (covers) list.clear();   // la tapa entera: manda ella
            list.push_back((uint32_t)k);
        };
        for (uint32_t bj = j0; bj <= j1; bj += kBlock)
            for (uint32_t bi = i0; bi <= i1; bi += kBlock) {
                const uint32_t ei = std::min(bi + kBlock - 1, i1), ej = std::min(bj + kBlock - 1, j1);
                if (ei > bi || ej > bj) {   // un bloque de varias celdas: fuera o tapado entero, de una vez
                    const glm::dvec2 bq[4] = { at(bi, bj), at(ei + 1, bj), at(ei + 1, ej + 1), at(bi, ej + 1) };
                    if (convexDistance(bq, 4, p.poly, n) >= reach) continue;
                    if (coversQuad(p.poly, n, bq, kSlackM)) {
                        for (uint32_t j = bj; j <= ej; ++j) for (uint32_t i = bi; i <= ei; ++i) put(i, j, true);
                        continue;
                    }
                }
                for (uint32_t j = bj; j <= ej; ++j)
                    for (uint32_t i = bi; i <= ei; ++i) {
                        const glm::dvec2 quad[4] = { at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1) };   // antihorario
                        if (convexDistance(quad, 4, p.poly, n) >= reach) continue;
                        put(i, j, coversQuad(p.poly, n, quad, kSlackM));
                    }
            }
    }
    G.cellStart.resize(cells.size() + 1);
    size_t total = 0;
    for (const auto& c : cells) total += c.size();
    G.cellPads.reserve(total);
    for (size_t c = 0; c < cells.size(); ++c) {
        G.cellStart[c] = (uint32_t)G.cellPads.size();
        G.cellPads.insert(G.cellPads.end(), cells[c].begin(), cells[c].end());
    }
    G.cellStart[cells.size()] = (uint32_t)G.cellPads.size();
}

inline void TerrainPads::rebuild() {
    // Solo se indexan los grupos NUEVOS (o todos si cambió el radio): añadir uno pequeño no rehace la capital.
    m_index.resize(m_groups.size());
    for (size_t g = 0; g < m_groups.size(); ++g)
        if (!m_index[g].built) buildGroup(g);
    m_packed.assign(4, 0.0f);
    m_caps.clear();
    m_padCount = 0;
    std::vector<size_t> live;
    for (size_t g = 0; g < m_groups.size(); ++g) if (!m_groups[g].empty()) live.push_back(g);
    m_packed[0] = uBits((uint32_t)live.size());
    m_packed.resize(4 + (size_t)kGroupWords * live.size(), 0.0f);
    for (size_t s = 0; s < live.size(); ++s) {
        const GroupIndex& G = m_index[live[s]];
        const uint32_t padBase = (uint32_t)m_packed.size();
        m_packed.insert(m_packed.end(), G.padWords.begin(), G.padWords.end());
        m_padCount += m_groups[live[s]].size();
        const size_t ncell = (size_t)G.nx * G.ny;
        const uint32_t cellWord = (uint32_t)m_packed.size();
        m_packed.resize(m_packed.size() + 2 * ncell, 0.0f);
        const uint32_t listBase = (uint32_t)m_packed.size();
        m_packed.resize(m_packed.size() + G.cellPads.size(), 0.0f);
        for (size_t c = 0; c < ncell; ++c) {
            m_packed[cellWord + 2 * c] = uBits(listBase + G.cellStart[c]);
            m_packed[cellWord + 2 * c + 1] = uBits(G.cellStart[c + 1] - G.cellStart[c]);
        }
        for (size_t k = 0; k < G.cellPads.size(); ++k)
            m_packed[listBase + k] = uBits(padBase + (uint32_t)kPadWords * G.cellPads[k]);
        float* H = m_packed.data() + 4 + (size_t)kGroupWords * s;
        storeD(H, G.gc);
        for (int k = 0; k < 3; ++k) { H[6 + k] = (float)G.ge[k]; H[9 + k] = (float)G.gn[k]; }
        H[12] = (float)G.x0; H[13] = (float)G.y0; H[14] = (float)G.cell;
        H[15] = uBits(G.nx); H[16] = uBits(G.ny); H[17] = uBits(cellWord);
        m_caps.push_back({ G.gc, G.cosMin });
    }
    buildZones(live);
    packRelief();
    // Publicar: el nuevo entra con un store release; el viejo se retira (ver la nota de HILOS).
    const auto now = std::chrono::steady_clock::now();
    m_retired.erase(std::remove_if(m_retired.begin(), m_retired.end(), [&](const Retired& r) {
        return std::chrono::duration<double>(now - r.at).count() > kRetireSeconds; }), m_retired.end());
    auto fresh = std::make_unique<std::vector<float>>(m_packed);
    m_live.store(fresh.get(), std::memory_order_release);
    if (m_cur) m_retired.push_back({ now, std::move(m_cur) });
    m_cur = std::move(fresh);
    m_padCountLive.store(m_padCount, std::memory_order_release);
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

inline void TerrainPads::buildRelief(ReliefSet& r) {
    GroupIndex& G = r.g;
    G = GroupIndex{};
    G.built = true;
    if (r.strokes.empty()) return;
    assert(m_radius > 0.0 && "TerrainPads: setRadius antes de añadir relieve");
    const double kR = m_radius;
    glm::dvec3 sum(0.0);
    for (const ReliefStroke& s : r.strokes) sum += glm::normalize(s.center);
    G.gc = glm::normalize(sum);
    tangentFrame(G.gc, G.ge, G.gn);
    G.padWords.assign(r.strokes.size() * (size_t)relief::kWords, 0.0f);
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300, narrow = 1e300;
    std::vector<double> half;
    for (size_t k = 0; k < r.strokes.size(); ++k) {
        const ReliefStroke& s = r.strokes[k];
        float* S = G.padWords.data() + k * (size_t)relief::kWords;
        const glm::dvec3 c = glm::normalize(s.center);
        storeD(S, c);
        for (int i = 0; i < 3; ++i) { S[6 + i] = (float)s.east[i]; S[9 + i] = (float)s.north[i]; }
        S[12] = (float)s.a.x; S[13] = (float)s.a.y;
        S[14] = (float)(s.b.x - s.a.x); S[15] = (float)(s.b.y - s.a.y);
        const double L2 = (double)S[14] * (double)S[14] + (double)S[15] * (double)S[15];
        S[16] = (float)(L2 > 0.0 ? 1.0 / L2 : 0.0);
        S[17] = (float)s.heightA; S[18] = (float)s.heightB;
        S[19] = (float)std::max(s.widthM, 1.0);
        S[20] = uBits((uint32_t)s.kind);
        S[21] = (float)std::clamp(s.rough, 0.0, 1.0);
        const double rr = std::max(glm::length(s.a), glm::length(s.b)) + s.reachM() + 1.0;
        const glm::dvec3 q = c - G.gc;
        const double cx = kR * glm::dot(q, G.ge), cy = kR * glm::dot(q, G.gn);
        x0 = std::min(x0, cx - rr); y0 = std::min(y0, cy - rr); x1 = std::max(x1, cx + rr); y1 = std::max(y1, cy + rr);
        half.push_back(rr); narrow = std::min(narrow, s.widthM);
        G.cosMin = std::min(G.cosMin, std::cos(std::min(3.0, std::acos(std::clamp(glm::dot(c, G.gc), -1.0, 1.0)) + rr / kR)));
    }
    double cell = std::max(narrow * 0.5, 8.0);
    while ((x1 - x0) / cell * (y1 - y0) / cell > 256.0 * 256.0) cell *= 1.25;
    G.x0 = x0; G.y0 = y0; G.cell = cell;
    G.nx = (uint32_t)std::max(1.0, std::ceil((x1 - x0) / cell));
    G.ny = (uint32_t)std::max(1.0, std::ceil((y1 - y0) / cell));
    // Las esquinas de cada celda, vistas en el plano del tramo; el lado de una celda se curva como mucho celda²/8R.
    const double slack = 1.0 + cell * cell / (4.0 * kR);
    std::vector<std::vector<uint32_t>> cells((size_t)G.nx * G.ny);
    auto corner = [&](uint32_t i, uint32_t j) {
        const double gx = (x0 + i * cell) / kR, gy = (y0 + j * cell) / kR;
        return G.gc * std::sqrt(std::max(0.0, 1.0 - gx * gx - gy * gy)) + G.ge * gx + G.gn * gy;
    };
    for (size_t k = 0; k < r.strokes.size(); ++k) {
        const ReliefStroke& s = r.strokes[k];
        const glm::dvec3 c = glm::normalize(s.center), q = c - G.gc;
        const double cx = kR * glm::dot(q, G.ge), cy = kR * glm::dot(q, G.gn), rr = half[k];
        const uint32_t i0 = (uint32_t)std::clamp((cx - rr - x0) / cell, 0.0, (double)G.nx - 1), i1 = (uint32_t)std::clamp((cx + rr - x0) / cell, 0.0, (double)G.nx - 1);
        const uint32_t j0 = (uint32_t)std::clamp((cy - rr - y0) / cell, 0.0, (double)G.ny - 1), j1 = (uint32_t)std::clamp((cy + rr - y0) / cell, 0.0, (double)G.ny - 1);
        const glm::dvec2 seg[2] = { s.a, s.b };
        auto at = [&](uint32_t i, uint32_t j) { const glm::dvec3 d = corner(i, j) - c; return glm::dvec2(kR * glm::dot(d, s.east), kR * glm::dot(d, s.north)); };
        for (uint32_t j = j0; j <= j1; ++j)
            for (uint32_t i = i0; i <= i1; ++i) {
                const glm::dvec2 quad[4] = { at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1) };
                if (convexDistance(quad, 4, seg, 2) <= s.reachM() + slack) cells[(size_t)j * G.nx + i].push_back((uint32_t)k);
            }
    }
    G.cellStart.resize(cells.size() + 1);
    for (size_t c = 0; c < cells.size(); ++c) {
        G.cellStart[c] = (uint32_t)G.cellPads.size();
        G.cellPads.insert(G.cellPads.end(), cells[c].begin(), cells[c].end());
    }
    G.cellStart[cells.size()] = (uint32_t)G.cellPads.size();
}

inline void TerrainPads::packRelief() {
    std::vector<ReliefSet*> live;
    for (ReliefSet& r : m_reliefs) {
        if (r.strokes.empty() || !(m_radius > 0.0)) continue;
        if (!r.g.built) buildRelief(r);
        live.push_back(&r);
    }
    if (live.empty()) return;
    const uint32_t base = (uint32_t)m_packed.size();
    m_packed[3] = uBits(base);
    m_packed.resize(base + 4 + (size_t)kGroupWords * live.size(), 0.0f);
    m_packed[base] = uBits((uint32_t)live.size());
    for (size_t s = 0; s < live.size(); ++s) {
        const GroupIndex& G = live[s]->g;
        const uint32_t strokes = (uint32_t)m_packed.size();
        m_packed.insert(m_packed.end(), G.padWords.begin(), G.padWords.end());
        const uint32_t cellWord = (uint32_t)m_packed.size(), listBase = cellWord + 2 * G.nx * G.ny;
        for (size_t c = 0; c < (size_t)G.nx * G.ny; ++c) {
            m_packed.push_back(uBits(listBase + G.cellStart[c]));
            m_packed.push_back(uBits(G.cellStart[c + 1] - G.cellStart[c]));
        }
        for (uint32_t k : G.cellPads) m_packed.push_back(uBits(strokes + (uint32_t)relief::kWords * k));
        float* H = m_packed.data() + base + 4 + (size_t)kGroupWords * s;
        storeD(H, G.gc);
        for (int k = 0; k < 3; ++k) { H[6 + k] = (float)G.ge[k]; H[9 + k] = (float)G.gn[k]; }
        H[12] = (float)G.x0; H[13] = (float)G.y0; H[14] = (float)G.cell;
        H[15] = uBits(G.nx); H[16] = uBits(G.ny); H[17] = uBits(cellWord);
        m_caps.push_back({ G.gc, G.cosMin });
        m_padCount += live[s]->strokes.size();
    }
}

inline void TerrainPads::buildZones(const std::vector<size_t>& live) {
    // ── LAS ZONAS: los grupos cuyos casquetes se pisan, juntos (unión-búsqueda; G pequeño: O(G²)) ──────────
    const size_t G = live.size();
    std::vector<size_t> parent(G);
    for (size_t a = 0; a < G; ++a) parent[a] = a;
    auto find = [&](size_t a) { while (parent[a] != a) a = parent[a] = parent[parent[a]]; return a; };
    std::vector<double> ang(G);
    for (size_t a = 0; a < G; ++a) ang[a] = std::acos(std::clamp(m_index[live[a]].cosMin, -1.0, 1.0));
    constexpr double kSlackM = 1.0;
    for (size_t a = 0; a < G; ++a)
        for (size_t b = a + 1; b < G; ++b) {
            const double d = std::acos(std::clamp(glm::dot(m_index[live[a]].gc, m_index[live[b]].gc), -1.0, 1.0));
            if (d <= ang[a] + ang[b] + 2.0 * kSlackM / m_radius) parent[find(a)] = find(b);
        }
    std::vector<std::vector<size_t>> zones;   // posiciones `s` (en `live`) de cada zona, crecientes
    {
        std::vector<int> zoneOf(G, -1);
        for (size_t a = 0; a < G; ++a) {
            const size_t r = find(a);
            if (zoneOf[r] < 0) { zoneOf[r] = (int)zones.size(); zones.emplace_back(); }
            zones[(size_t)zoneOf[r]].push_back(a);
        }
    }
    const double kR = m_radius;
    const uint32_t zoneWord = (uint32_t)m_packed.size();
    m_packed[1] = uBits((uint32_t)zones.size());
    m_packed[2] = uBits(zoneWord);
    m_packed.resize(m_packed.size() + (size_t)kGroupWords * zones.size(), 0.0f);
    for (size_t zi = 0; zi < zones.size(); ++zi) {
        const std::vector<size_t>& members = zones[zi];
        glm::dvec3 sum(0.0);
        for (size_t a : members) sum += m_index[live[a]].gc;
        const glm::dvec3 zc = glm::normalize(sum);
        glm::dvec3 ze, zn;
        tangentFrame(zc, ze, zn);
        // La caja de cada forma en el plano de la zona (proyección ortográfica, como la del grupo) ± su alcance.
        struct Box { double x0, y0, x1, y1; };
        std::vector<std::vector<Box>> boxes(members.size());
        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
        for (size_t m = 0; m < members.size(); ++m) {
            const GroupIndex& Gi = m_index[live[members[m]]];
            boxes[m].reserve(Gi.padCenter.size());
            for (size_t k = 0; k < Gi.padCenter.size(); ++k) {
                const glm::dvec3 q = Gi.padCenter[k] - zc;
                const double cx = kR * glm::dot(q, ze), cy = kR * glm::dot(q, zn);
                const double rr = Gi.padReach[k] + kSlackM;
                const Box b{ cx - rr, cy - rr, cx + rr, cy + rr };
                boxes[m].push_back(b);
                x0 = std::min(x0, b.x0); y0 = std::min(y0, b.y0); x1 = std::max(x1, b.x1); y1 = std::max(y1, b.y1);
            }
        }
        // Rejilla gruesa: ≥ 32 m, a lo sumo 256² celdas. Lo que paga un punto es una celda y la lista de GRUPOS
        // (en la capital: ella y las vías que pasan cerca), no las formas.
        double cell = 32.0;
        while ((x1 - x0) / cell * (y1 - y0) / cell > 256.0 * 256.0) cell *= 1.5;
        const uint32_t nx = (uint32_t)std::max(1.0, std::ceil((x1 - x0) / cell));
        const uint32_t ny = (uint32_t)std::max(1.0, std::ceil((y1 - y0) / cell));
        std::vector<std::vector<uint32_t>> cells((size_t)nx * ny);
        for (size_t m = 0; m < members.size(); ++m) {   // en orden: las listas salen crecientes
            const uint32_t gIdx = (uint32_t)members[m];
            for (const Box& b : boxes[m]) {
                const uint32_t i0 = (uint32_t)std::clamp((b.x0 - x0) / cell, 0.0, (double)nx - 1), i1 = (uint32_t)std::clamp((b.x1 - x0) / cell, 0.0, (double)nx - 1);
                const uint32_t j0 = (uint32_t)std::clamp((b.y0 - y0) / cell, 0.0, (double)ny - 1), j1 = (uint32_t)std::clamp((b.y1 - y0) / cell, 0.0, (double)ny - 1);
                for (uint32_t j = j0; j <= j1; ++j)
                    for (uint32_t i = i0; i <= i1; ++i) {
                        auto& l = cells[(size_t)j * nx + i];
                        if (l.empty() || l.back() != gIdx) l.push_back(gIdx);
                    }
            }
        }
        const uint32_t cellWord = (uint32_t)m_packed.size();
        m_packed.resize(m_packed.size() + 2 * cells.size(), 0.0f);
        for (size_t c = 0; c < cells.size(); ++c) {
            m_packed[cellWord + 2 * c] = uBits((uint32_t)m_packed.size());
            m_packed[cellWord + 2 * c + 1] = uBits((uint32_t)cells[c].size());
            for (uint32_t g : cells[c]) m_packed.push_back(uBits(g));
        }
        float* H = m_packed.data() + zoneWord + (size_t)kGroupWords * zi;
        storeD(H, zc);
        for (int k = 0; k < 3; ++k) { H[6 + k] = (float)ze[k]; H[9 + k] = (float)zn[k]; }
        H[12] = (float)x0; H[13] = (float)y0; H[14] = (float)cell;
        H[15] = uBits(nx); H[16] = uBits(ny); H[17] = uBits(cellWord);
    }
}

} // namespace Haruka::World::Terrain
