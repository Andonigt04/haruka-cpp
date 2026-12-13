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
 * los grupos (pocos), la celda que le toca y solo esas plataformas.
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
 *   [0] nº de grupos (u)
 *   grupo g en 4 + 20·g: chi.xyz · clo.xyz · east.xyz · north.xyz · x0 · y0 · celda (m) · nx (u) · ny (u) · celdas (u: palabra) · 0 · 0
 *   celdas: por celda 2 u — (palabra de su lista, cuántas)
 *   listas: u — palabra de cada plataforma
 *   plataforma: chi.xyz · clo.xyz · east.xyz · north.xyz · cota · margen² · lados (u) · 0 · pendiente.xy · 8 × (ax, ay, dx, dy, 1/|d|²)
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
    void setRadius(double radiusM) { if (radiusM > 0.0 && radiusM != m_radius) { m_radius = radiusM; rebuild(); } }
    double radius() const { return m_radius; }
    /// Vacía todo.
    void clear() { m_groups.clear(); rebuild(); }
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
    static float apply(const float* w, size_t words, const glm::dvec3& dir, double radiusM, float h) {
        if (!w || words < 4) return h;
        const uint32_t ng = bitsU(w[0]);
        double hd = (double)h;
        for (uint32_t g = 0; g < ng; ++g) {
            const float* G = w + 4 + (size_t)kGroupWords * g;
            const glm::dvec3 c = loadD(G);
            const glm::dvec3 e((double)G[6], (double)G[7], (double)G[8]);
            const glm::dvec3 n((double)G[9], (double)G[10], (double)G[11]);
            const glm::dvec3 q = dir - c;
            const double lx = radiusM * (q.x * e.x + q.y * e.y + q.z * e.z);
            const double ly = radiusM * (q.x * n.x + q.y * n.y + q.z * n.z);
            const double cell = (double)G[14];
            const double fx = (lx - (double)G[12]) / cell, fy = (ly - (double)G[13]) / cell;
            const uint32_t nx = bitsU(G[15]), ny = bitsU(G[16]);
            if (fx < 0.0 || fy < 0.0 || fx >= (double)nx || fy >= (double)ny) continue;
            const uint32_t ci = (uint32_t)fy * nx + (uint32_t)fx;
            const float* C = w + bitsU(G[17]) + 2u * ci;
            const uint32_t list = bitsU(C[0]), cnt = bitsU(C[1]);
            for (uint32_t k = 0; k < cnt; ++k) {
                const float* P = w + bitsU(w[list + k]);
                hd = padApply(P, dir, radiusM, hd);
            }
        }
        return (float)hd;
    }
    float apply(const glm::dvec3& dir, double radiusM, float h) const {
        const std::vector<float>* p = m_live.load(std::memory_order_acquire);
        return p->size() > 4 ? apply(p->data(), p->size(), dir, radiusM, h) : h;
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

    void rebuild();

    std::vector<std::vector<TerrainPad>> m_groups;
    std::vector<float> m_packed;   ///< lo que construye `rebuild` (solo el hilo que escribe)
    std::vector<Cap>   m_caps;
    size_t   m_padCount = 0;
    std::atomic<size_t>   m_padCountLive{ 0 };
    std::atomic<uint64_t> m_revision{ 0 };
    std::unique_ptr<std::vector<float>>            m_cur;       ///< dueño del publicado
    std::atomic<const std::vector<float>*>         m_live{ nullptr };
    struct Retired { std::chrono::steady_clock::time_point at; std::unique_ptr<std::vector<float>> buf; };
    std::vector<Retired> m_retired;
    double   m_radius = 6371000.0;
};

inline void TerrainPads::rebuild() {
    m_packed.assign(4, 0.0f);
    m_caps.clear();
    m_padCount = 0;
    std::vector<const std::vector<TerrainPad>*> groups;
    for (const auto& g : m_groups) if (!g.empty()) groups.push_back(&g);
    m_packed[0] = uBits((uint32_t)groups.size());
    m_packed.resize(4 + (size_t)kGroupWords * groups.size(), 0.0f);
    // Las plataformas, primero (las listas apuntan a ellas).
    struct Local { double lx0, ly0, lx1, ly1; uint32_t word; };
    std::vector<std::vector<Local>> locals(groups.size());
    std::vector<glm::dvec3> gc(groups.size()), ge(groups.size()), gn(groups.size());
    // El radio de `setRadius` dimensiona el índice; `apply` debe recibir el mismo (las cajas se inflan
    // además con el margen + 1 m).
    const double kR = m_radius;
    for (size_t g = 0; g < groups.size(); ++g) {
        glm::dvec3 sum(0.0);
        for (const TerrainPad& p : *groups[g]) sum += glm::normalize(p.center);
        gc[g] = glm::normalize(sum);
        tangentFrame(gc[g], ge[g], gn[g]);
        double cosMin = 1.0;
        for (const TerrainPad& p : *groups[g]) {
            const uint32_t word = (uint32_t)m_packed.size();
            m_packed.resize(m_packed.size() + kPadWords, 0.0f);
            float* P = m_packed.data() + word;
            const glm::dvec3 c = glm::normalize(p.center);
            storeD(P, c);
            for (int k = 0; k < 3; ++k) { P[6 + k] = (float)p.east[k]; P[9 + k] = (float)p.north[k]; }
            P[12] = (float)p.heightM;
            P[16] = (float)p.slope.x; P[17] = (float)p.slope.y;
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
            const glm::dvec3 q = c - gc[g];
            const double cx = kR * glm::dot(q, ge[g]), cy = kR * glm::dot(q, gn[g]);
            const double rr = rx + p.marginM + 1.0;
            locals[g].push_back({ cx - rr, cy - rr, cx + rr, cy + rr, word });
            cosMin = std::min(cosMin, std::cos(std::acos(std::clamp(glm::dot(c, gc[g]), -1.0, 1.0)) + rr / kR));
            ++m_padCount;
        }
        m_caps.push_back({ gc[g], cosMin });
    }
    // Las rejillas.
    for (size_t g = 0; g < groups.size(); ++g) {
        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300, area = 0.0;
        for (const Local& l : locals[g]) {
            x0 = std::min(x0, l.lx0); y0 = std::min(y0, l.ly0); x1 = std::max(x1, l.lx1); y1 = std::max(y1, l.ly1);
            area += (l.lx1 - l.lx0) * (l.ly1 - l.ly0);
        }
        // Celda ~ del tamaño de una plataforma media (pocas por celda), con tope de 512² celdas.
        double cell = std::max(std::sqrt(area / std::max<size_t>(locals[g].size(), 1)), 1.0);
        while ((x1 - x0) / cell * (y1 - y0) / cell > 512.0 * 512.0) cell *= 1.5;
        const uint32_t nx = (uint32_t)std::max(1.0, std::ceil((x1 - x0) / cell));
        const uint32_t ny = (uint32_t)std::max(1.0, std::ceil((y1 - y0) / cell));
        std::vector<std::vector<uint32_t>> cells((size_t)nx * ny);
        for (const Local& l : locals[g]) {   // en orden: las listas salen ordenadas por índice
            const uint32_t i0 = (uint32_t)std::clamp((l.lx0 - x0) / cell, 0.0, (double)nx - 1), i1 = (uint32_t)std::clamp((l.lx1 - x0) / cell, 0.0, (double)nx - 1);
            const uint32_t j0 = (uint32_t)std::clamp((l.ly0 - y0) / cell, 0.0, (double)ny - 1), j1 = (uint32_t)std::clamp((l.ly1 - y0) / cell, 0.0, (double)ny - 1);
            for (uint32_t j = j0; j <= j1; ++j) for (uint32_t i = i0; i <= i1; ++i) cells[(size_t)j * nx + i].push_back(l.word);
        }
        const uint32_t cellWord = (uint32_t)m_packed.size();
        m_packed.resize(m_packed.size() + 2 * cells.size(), 0.0f);
        for (size_t k = 0; k < cells.size(); ++k) {
            const uint32_t listWord = (uint32_t)m_packed.size();
            for (uint32_t pw : cells[k]) m_packed.push_back(uBits(pw));
            m_packed[cellWord + 2 * k] = uBits(listWord);
            m_packed[cellWord + 2 * k + 1] = uBits((uint32_t)cells[k].size());
        }
        float* G = m_packed.data() + 4 + (size_t)kGroupWords * g;
        storeD(G, gc[g]);
        for (int k = 0; k < 3; ++k) { G[6 + k] = (float)ge[g][k]; G[9 + k] = (float)gn[g][k]; }
        G[12] = (float)x0; G[13] = (float)y0; G[14] = (float)cell;
        G[15] = uBits(nx); G[16] = uBits(ny); G[17] = uBits(cellWord);
    }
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

} // namespace Haruka::World::Terrain
