#pragma once
/**
 * @file WaterFill.h
 * @brief DÓNDE HAY AGUA QUIETA EN EL PLANETA — priority-flood GLOBAL sobre el bake de altura.
 *
 * ── WHY ──────────────────────────────────────────────────────────────────────────────────────
 *
 * Still water must be a pure FUNCTION OF POSITION (visible = collidable, the same for all clients):
 * run once over the whole planet when the world is created. A sphere has no border, so a basin's
 * result cannot depend on a patch edge. See docs/history/2026-08-24-physics-water-stub.md
 *
 * ── EL ALGORITMO ────────────────────────────────────────────────────────────────────────────────
 *
 * Priority-flood sobre los PASOS entre casillas (`FillPasses`), no sobre una altura por casilla:
 *   1. EL MAR ES LA SEMILLA: toda casilla con suelo por debajo del nivel del mar. Es por donde el agua escapa del continente.
 *   2. Se saca la más baja y se propaga: de una casilla a su vecina el agua pasa por el punto MÁS BAJO del suelo a lo largo del borde
 *      que comparten. El nivel de la vecina es el máximo entre ese paso y el nivel desde el que llegamos: su punto de derrame.
 *   3. Hay lago donde el nivel queda por encima del suelo más bajo visto en la casilla.
 *
 * ⚠️ POR QUÉ LOS PASOS (23-12, Andoni: «hay lagos que se cortan»). Con una altura por casilla el relleno no ve por dónde se escapa el
 * agua entre dos centros, y el lago acababa en el borde RECTO de la casilla con el suelo por debajo: en el planeta del juego, el 64 %
 * de las orillas del mapa global (casillas de 6,4 km), con 183 m de caída (mediana). Con los pasos no puede ocurrir: si una casilla
 * tiene nivel L y su vecina menos, L ≤ paso, o sea que TODO el borde está a L o más alto. Queda lo que cabe entre dos muestras: 0,1 %.
 * Y el nivel de una casilla grande nunca pasa del verdadero (es el mínimo de las salidas), así que el mapa global y la ventana fina se
 * combinan con `max` sin escalones inventados.
 *
 * ⚠️ SIN MAR NO HAY AGUA, Y ESO NO ES UN ATAJO: ES EL RESULTADO. Sin téxeles bajo el nivel del mar
 * no hay semilla, el montículo nace vacío y el mapa sale seco. Un cuerpo sin océano —una luna— da
 * `hasWater = false` **derivado del propio campo**, no configurado. Es lo que permite que el resto
 * del motor salga por la puerta rápida en vez de pagar un sistema de agua que no tiene nada que
 * hacer. Andoni lo pidió explícitamente: *"quiero que haya planetas sin agua"*.
 *
 * ⚠️ Y ES LO CORRECTO, no una simplificación cómoda: este relleno da el nivel MÁXIMO que una cuenca
 * puede retener (su punto de derrame), y quien lo llena es la hidrología. Sin océano no hay ciclo
 * del agua que modelar aquí.
 *
 * ── TOPOLOGÍA DE ESFERA ─────────────────────────────────────────────────────────────────────────
 *
 * ⚠️ EL MAPA ES EQUIRECT PERO EL PLANETA ES UNA ESFERA, y tratarlo como un rectángulo reintroduce
 * justo el bug del que se viene huyendo: el meridiano ±180° y los dos polos serían BORDES, o sea
 * fugas de agua donde no las hay. La longitud envuelve, y la fila del polo conecta con ella misma
 * desplazada media vuelta (`x + w/2`), que es el vecino de verdad al cruzar el polo.
 *
 * ── DETERMINISMO ────────────────────────────────────────────────────────────────────────────────
 *
 * El montículo ordena por `pair<nivel, índice>`, así que dos téxeles con el mismo nivel salen
 * SIEMPRE en el mismo orden. Sin el desempate por índice el resultado dependería del orden de
 * inserción, y dos clientes con el mismo planeta podrían obtener lagos distintos — que es
 * exactamente lo que este fichero viene a impedir.
 */

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace Haruka::World::Water { 

/// Cota que marca "aquí no hay lámina". No es 0: 0 es el nivel del mar y es una cota válida.
inline constexpr float WATER_FILL_DRY = -1.0e30f;

/// Profundidad mínima para llamar lago a una hondonada. Sin ella, cada dolina de un téxel se llena y
/// el resultado es un moteado de charcos de milímetros por todo el planeta — ruido, no lagos.
/// Es el mismo criterio (y el mismo número) que usaba `seedLakes` en el parche.
inline constexpr float WATER_FILL_MIN_DEPTH_M = 0.25f;

/**
 * @brief THE GPU COPY of a lake window (R32F: the level), with the lake level carried `dilateTexels` texels
 *        beyond the shore (the SHORE texels).
 *
 * Why: with the level known a little beyond the shore, `terrain_node_water.vert` draws those vertices as a sheet AT
 * the lake level (under the ground) and the depth test against the terrain cuts the shore per
 * pixel. The water node filter and the physics read the same levels (`lakeDrawnLevelAt`).
 *
 * ⚠️ ONLY INTO A SHORE THAT RISES (`heightM`, the ground the fill sampled): a dry texel takes a lake's
 * level only if its ground is AT OR ABOVE that level (less the fill's minimum depth: a texel left
 * dry for being too shallow is still the rim) — then the true shore lies inside it and the
 * terrain cuts the sheet there. A dry texel LOWER than the lake is its outlet, downhill: carrying the
 * level there would draw a slab hanging over falling ground, and spill one terraced lake over the
 * next. Among the lakes it may take, a texel takes the highest. `heightM == nullptr`: every neighbour
 * (only for tests that compare).
 */
inline void lakeWindowGpu(const std::vector<float>& levelM, int w, int h,
                          int dilateTexels, std::vector<float>& out, const std::vector<float>* heightM = nullptr) {
    out.assign(levelM.begin(), levelM.begin() + (std::ptrdiff_t)((size_t)w * h));
    if (dilateTexels <= 0) return;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t)y * w + x;
            if (levelM[i] > WATER_FILL_DRY) continue;   // a lake texel: as it is
            // The fill leaves dry a texel up to `WATER_FILL_MIN_DEPTH_M` under the level (too shallow
            // to call lake): that is still the rim, not the outlet.
            const float ground = heightM ? (*heightM)[i] + WATER_FILL_MIN_DEPTH_M : std::numeric_limits<float>::max();
            float best = WATER_FILL_DRY;
            for (int dy = -dilateTexels; dy <= dilateTexels; ++dy)
                for (int dx = -dilateTexels; dx <= dilateTexels; ++dx) {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    const size_t j = (size_t)ny * w + nx;
                    if (levelM[j] > best && levelM[j] <= ground) best = levelM[j];
                }
            if (best > WATER_FILL_DRY) out[i] = best;
        }
}
/// The smallest lake the fine window keeps (texels, 62.5 m each: 8 = ~3 ha at most; a texel counts with any of its ground under water).
/// On the real bake around the spawn: 4 leaves 447 lakes in 16 km and 553 rims between two of them over 1 m apart; 8, 129 and 115.
inline constexpr int WATER_WINDOW_MIN_LAKE_TEXELS = 8;
/// Texels the lake level is carried beyond the shore on the GPU (62 m each in the 256² window).
inline constexpr int LAKE_WINDOW_SHORE_TEXELS = 2;


/** Una rejilla vista por sus PASOS. `right[i]` = el suelo más bajo a lo largo del borde de la casilla i con (x+1, y); `down[i]`, con
 *  (x, y+1); `low[i]` = lo más bajo visto en la casilla (metros). Con `sphere`, x envuelve y al pasarse del polo se sale por el otro lado. */
struct FillPasses {
    int w = 0, h = 0;
    bool sphere = false;
    std::vector<float> right, down, low;
    FillPasses(int w_, int h_, bool s) : w(w_), h(h_), sphere(s), right((std::size_t)w_ * h_), down((std::size_t)w_ * h_), low((std::size_t)w_ * h_) {}

    /** Los cuatro vecinos de `c` con su paso: `fn(vecino, paso)`. La topología, en UN sitio. */
    template <class Fn> void around(std::size_t c, Fn&& fn) const {
        const int x = (int)(c % (std::size_t)w), y = (int)(c / (std::size_t)w);
        const std::size_t row = (std::size_t)y * w;
        if (x + 1 < w)   fn(c + 1, right[c]);
        else if (sphere) fn(row, right[c]);
        if (x > 0)       fn(c - 1, right[c - 1]);
        else if (sphere) fn(row + w - 1, right[row + w - 1]);
        if (y + 1 < h)   fn(c + w, down[c]);
        else if (sphere) { const std::size_t n = row + (std::size_t)((x + w / 2) % w); fn(n, std::max(low[c], low[n])); }
        if (y > 0)       fn(c - w, down[c - w]);
        else if (sphere) { const std::size_t n = (std::size_t)((x + w / 2) % w); fn(n, std::max(low[c], low[n])); }
    }
    /** El borde también es suelo de la casilla de al otro lado: `low` completo. Tras rellenar los pasos por filas. */
    void shareEdges() {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const std::size_t c = (std::size_t)y * w + x;
                if (x + 1 < w || sphere) { float& l = low[(std::size_t)y * w + (x + 1) % w]; l = std::min(l, right[c]); }
                if (y + 1 < h) { float& l = low[c + w]; l = std::min(l, down[c]); }
            }
    }
};

/** El nivel de cada casilla: el menor «punto más alto del camino» hasta el mar o hasta una salida. `exits`: (nivel, casilla) por donde se
 *  sale de la rejilla. +inf si no se llega a ninguno (un cuerpo sin mar). */
inline std::vector<float> fillLevels(const FillPasses& p, float seaLevelM, const std::vector<std::pair<float, int>>& exits = {}) {
    const std::size_t N = (std::size_t)p.w * p.h;
    std::vector<float> level(N, std::numeric_limits<float>::infinity());
    // El más BAJO primero; el `int` desempata, y con él el resultado es el mismo en todas las máquinas.
    std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int>>, std::greater<std::pair<float, int>>> heap;
    auto reach = [&](std::size_t c, float l) { if (l < level[c]) { level[c] = l; heap.emplace(l, (int)c); } };
    for (std::size_t c = 0; c < N; ++c) if (p.low[c] < seaLevelM) reach(c, seaLevelM);
    for (const auto& e : exits) reach((std::size_t)e.second, std::max(e.first, seaLevelM));
    while (!heap.empty()) {
        const auto [lv, c] = heap.top(); heap.pop();
        if (lv > level[(std::size_t)c]) continue;   // ya se llegó por un sitio más bajo
        p.around((std::size_t)c, [&, l = lv](std::size_t n, float pass) { reach(n, std::max(pass, l)); });
    }
    return level;
}

/** Deja solo los lagos: `WATER_FILL_DRY` en el mar (lo decide la cota, no este mapa: dos respuestas serían un error) y donde no hay fondo. */
inline std::size_t keepLakes(const FillPasses& p, float seaLevelM, std::vector<float>& level, float& deepestM) {
    std::size_t lakes = 0;
    for (std::size_t c = 0; c < level.size(); ++c) {
        const float depth = level[c] - p.low[c];
        if (p.low[c] < seaLevelM || !std::isfinite(level[c]) || depth <= WATER_FILL_MIN_DEPTH_M) { level[c] = WATER_FILL_DRY; continue; }
        ++lakes; deepestM = std::max(deepestM, depth);
    }
    return lakes;
}

/** Recorre las masas de agua (casillas de lago unidas al MISMO nivel): `fn(casillas)`. Pila explícita: un lago continental desborda la recursión. */
template <class Fn> void forEachLake(const FillPasses& p, const std::vector<float>& level, Fn&& fn) {
    std::vector<char> seen(level.size(), 0);
    std::vector<std::size_t> stack, cells;
    for (std::size_t seed = 0; seed < level.size(); ++seed) {
        if (level[seed] <= WATER_FILL_DRY || seen[seed]) continue;
        cells.clear(); stack.assign(1, seed); seen[seed] = 1;
        while (!stack.empty()) {
            const std::size_t c = stack.back(); stack.pop_back();
            cells.push_back(c);
            p.around(c, [&](std::size_t n, float) { if (!seen[n] && level[n] == level[seed]) { seen[n] = 1; stack.push_back(n); } });
        }
        fn(cells);
    }
}

/// El resultado del relleno. `levelM` tiene un valor por téxel del bake, en el mismo orden.
struct WaterFillResult {
    std::vector<float> levelM;        ///< cota de la lámina (m sobre el nivel del mar). `WATER_FILL_DRY` si no hay.
    std::size_t        lakeCells = 0; ///< téxeles de LAGO (sin contar el océano)
    std::size_t        bodies    = 0; ///< masas de agua conexas encontradas (lagos)
    std::size_t        seaCells  = 0; ///< téxeles por debajo del nivel del mar
    bool               hasWater  = false;  ///< ¿hay océano o lagos? Derivado, no configurado.
    float              deepestM  = 0.0f;   ///< el lago más hondo encontrado (m)
};

/** Rellena las cuencas del planeta (`p` con `sphere`) hasta su punto de derrame. La marea NO entra: esto se hornea una vez. */
inline WaterFillResult waterFillSphere(const FillPasses& p, float seaLevelM = 0.0f) {
    WaterFillResult out;
    for (const float l : p.low) out.seaCells += l < seaLevelM;
    if (!out.seaCells) { out.levelM.assign(p.low.size(), WATER_FILL_DRY); return out; }   // sin mar no hay semilla: seco (ver la cabecera)
    out.levelM = fillLevels(p, seaLevelM);
    out.lakeCells = keepLakes(p, seaLevelM, out.levelM, out.deepestM);
    out.hasWater = true;
    forEachLake(p, out.levelM, [&](const std::vector<std::size_t>&) { ++out.bodies; });
    return out;
}

/** Con UNA altura por casilla (fila mayor, equirect 2:1): el paso entre dos es la más alta de las dos. Solo para suelos que de verdad
 *  son constantes en la casilla (los sintéticos de las pruebas); el planeta usa `waterFillPlanet`, que mira el suelo del borde. */
inline WaterFillResult waterFillEquirect(const float* heightM, int w, int h, float seaLevelM = 0.0f) {
    if (!heightM || w < 4 || h < 2) return {};
    FillPasses p(w, h, true);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::size_t c = (std::size_t)y * w + x;
            p.low[c]   = heightM[c];
            p.right[c] = std::max(heightM[c], heightM[(std::size_t)y * w + (x + 1) % w]);
            p.down[c]  = y + 1 < h ? std::max(heightM[c], heightM[c + w]) : heightM[c];
        }
    return waterFillSphere(p, seaLevelM);
}

/** Rellena el planeta sobre el suelo DE VERDAD: `heightAt(lon, lat)` en metros, `samples` puntos por borde. `rows(n, fn)` corre
 *  `fn(fila)` para las n filas, en el orden y los hilos que quiera. Mismas (lon, lat) por casilla que `equirectUV`. */
template <class HeightAt, class Rows>
WaterFillResult waterFillPlanet(int w, int h, int samples, HeightAt&& heightAt, Rows&& rows, float seaLevelM = 0.0f) {
    constexpr double kPi = 3.14159265358979323846;
    FillPasses p(w, h, true);
    rows((std::size_t)h, [&](std::size_t y) {
        auto at = [&](double x, double yy) { return heightAt((x / w - 0.5) * 2.0 * kPi, (0.5 - yy / h) * kPi); };
        for (int x = 0; x < w; ++x) {
            const std::size_t c = y * w + x;
            float r = std::numeric_limits<float>::max(), d = r;
            // Un paso por debajo del mar ya no puede bajar más el nivel: no hace falta seguir mirando ese borde.
            for (int k = 0; k < samples && r >= seaLevelM; ++k) r = std::min(r, (float)at(x + 1.0, y + (k + 0.5) / samples));
            for (int k = 0; k < samples && d >= seaLevelM; ++k) d = std::min(d, (float)at(x + (k + 0.5) / samples, y + 1.0));
            p.right[c] = r; p.down[c] = d;
            p.low[c] = std::min({ r, d, (float)at(x + 0.5, y + 0.5) });
        }
    });
    p.shareEdges();
    return waterFillSphere(p, seaLevelM);
}

// ════════════════════════════════════════════════════════════════════════════════════════════════
// EL PASO FINO: UNA VENTANA, SOBRE EL TERRENO DE VERDAD
//
// ⚠️ POR QUE HACE FALTA UN SEGUNDO NIVEL, CON LAS CIFRAS. El relleno de arriba corre sobre el bake de
// altura, que es una equirect de `m_mapRes` (512 por defecto). En la Tierra eso son **78,2 km por
// texel**, asi que una cuenca menor que eso NO EXISTE en el campo: el mapa da mares interiores, no
// lagos. Y no se arregla subiendo la resolucion global, porque no llega ni de lejos:
//
//     resolucion    texel      celdas      memoria (altura+nivel+fetch, cuando lo había)
//        512 x 256   78,2 km    131 k      1,6 MB
//       2048 x 1024  19,5 km    2,1 M       25 MB
//       8192 x 4096   4,9 km     34 M      402 MB       <- y un lago mide ~1 km
//
// O sea que el nivel global se paga en memoria al cuadrado y aun asi se queda dos ordenes por encima
// del tamaño de un lago. La salida es partir el problema en dos, y se puede porque las dos mitades no
// son la misma clase de cosa:
//
//   · LA COTA DE DERRAME es GLOBAL por naturaleza. `nivel(x) = min sobre caminos hasta el mar del
//     maximo de altura del camino`: depende de la cuenca entera, y no se puede refinar un trozo sin
//     saber lo que pasa fuera. Eso lo da `waterFillEquirect`, una vez, barato.
//   · LA ORILLA es LOCAL: `hay agua ⟺ h(x) < nivel`. Con la cota ya conocida, refinar la orilla es
//     volver a inundar SOLO la ventana, muestreando el terreno de verdad (base + detalle), con lo que
//     el relleno grueso dice en el BORDE como condicion de contorno.
//
// Eso es este `waterFillWindow`: el mismo relleno por PASOS, con salidas en el borde de la ventana. Cada paso del borde es una salida
// a la altura de su punto más bajo, o a la del agua que el relleno grueso ponga fuera si está más alta: un lago de la ventana nunca
// queda cortado por su borde. Un contorno equivocado puede inundar de MÁS, nunca inventar un desagüe que el suelo no tiene.
// ════════════════════════════════════════════════════════════════════════════════════════════════

/// Resultado del relleno de una ventana. Mismas unidades y centinelas que `WaterFillResult`.
struct WaterWindowResult {
    int   w = 0, h = 0;
    std::vector<float> heightM;   ///< el suelo mas bajo visto en cada celda (m)
    std::vector<float> levelM;    ///< cota de la lamina (m). `WATER_FILL_DRY` si no hay
    std::vector<uint8_t> clipped; ///< 1 = esta celda pertenece a una masa que TOCA el borde
    std::size_t lakeCells = 0;
    std::size_t bodies    = 0;
    /// Masas que tocan el borde de la ventana: siguen fuera y aqui no se ven enteras (su tamaño aqui no dice nada).
    std::size_t clippedBodies = 0;
    double texelM = 0.0;          ///< lado del texel de la ventana (m) en su latitud central
    /// The GPU copy (`lakeWindowGpu`: the level, the shore band included). Filled by
    /// the planet's window job, empty otherwise.
    std::vector<float> drawn;
    float  deepestM = 0.0f;
};

/**
 * @brief Relleno FINO de una ventana lat/lon, con el relleno grueso como condicion de contorno.
 *
 * @param w,h          resolucion de la ventana.
 * @param lonC,latC    centro de la ventana (radianes; lat en [-pi/2, pi/2]).
 * @param halfLon,halfLat  medio ancho de la ventana (radianes).
 * @param heightAt     el terreno DE VERDAD en (lon,lat): base + detalle, en metros. Es el mismo que
 *                     pisa el jugador — si aqui se muestreara el bake grueso, la ventana no veria
 *                     nada que el relleno global no viera ya.
 * @param borderLevelM lo que el relleno GRUESO dice en (lon,lat): la cota de la lamina, o
 *                     `WATER_FILL_DRY` si alli no hay agua. Solo se consulta en el BORDE.
 */
/// Puntos del suelo por borde de celda (62 m: uno cada 8 m).
inline constexpr int WATER_WINDOW_EDGE_SAMPLES = 8;
template <class HeightAt, class BorderLevel>
WaterWindowResult waterFillWindow(int w, int h, double lonC, double latC, double halfLon, double halfLat, double planetRadiusM,
                                  HeightAt&& heightAt, BorderLevel&& borderLevelM, float seaLevelM = 0.0f)
{
    WaterWindowResult out;
    if (w < 4 || h < 4) return out;
    out.w = w; out.h = h;
    const double lon0 = lonC - halfLon, lat0 = latC - halfLat;
    const double dLon = (2.0 * halfLon) / (double)w, dLat = (2.0 * halfLat) / (double)h;
    out.texelM = planetRadiusM * dLon * std::cos(latC);   // lado E-O en la latitud central

    constexpr int K = WATER_WINDOW_EDGE_SAMPLES;
    // El punto más bajo del suelo en el borde que va de (x, y) a (x+1, y) — `alongX` — o a (x, y+1).
    auto edge = [&](int x, int y, bool alongX) {
        float m = std::numeric_limits<float>::max();
        for (int k = 0; k < K; ++k) {
            const double t = (k + 0.5) / K;
            m = std::min(m, (float)heightAt(lon0 + (x + (alongX ? t : 0.0)) * dLon, lat0 + (y + (alongX ? 0.0 : t)) * dLat));
        }
        return m;
    };
    FillPasses p(w, h, false);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::size_t c = (std::size_t)y * w + x;
            p.right[c] = edge(x + 1, y, false);
            p.down[c]  = edge(x, y + 1, true);
            p.low[c]   = std::min({ p.right[c], p.down[c], (float)heightAt(lon0 + (x + 0.5) * dLon, lat0 + (y + 0.5) * dLat) });
        }
    p.shareEdges();
    // LAS SALIDAS: los cuatro lados de la ventana, con lo que el relleno grueso dice al otro lado.
    std::vector<std::pair<float, int>> exits;
    auto leave = [&](int x, int y, float pass) {
        const std::size_t c = (std::size_t)y * w + x;
        p.low[c] = std::min(p.low[c], pass);
        exits.emplace_back(std::max(pass, (float)borderLevelM(lon0 + (x + 0.5) * dLon, lat0 + (y + 0.5) * dLat)), (int)c);
    };
    for (int y = 0; y < h; ++y) { leave(0, y, edge(0, y, false)); leave(w - 1, y, p.right[(std::size_t)y * w + w - 1]); }
    for (int x = 0; x < w; ++x) { leave(x, 0, edge(x, 0, true));  leave(x, h - 1, p.down[(std::size_t)(h - 1) * w + x]); }

    out.levelM = fillLevels(p, seaLevelM, exits);
    keepLakes(p, seaLevelM, out.levelM, out.deepestM);

    // ── QUE MASAS ESTAN CORTADAS, y fuera los charcos ───────────────────────────────────────────────────────
    // ⚠️ A PUDDLE OF A FEW TEXELS IS NOT A LAKE. The detail relief's noise has a closed dip every
    // few hundred metres and the fill floods each at its own level: on the real bake around the
    // spawn, 1144 levels in the 16 km window, 925 of them 1-2 texels, side by side at different
    // heights — Andoni: "desniveles notorios y el agua no se nivela". Under `WATER_WINDOW_MIN_LAKE_TEXELS`
    // a body is dry. Not one that touches the window's edge: it goes on outside and its size here says nothing.
    out.clipped.assign(out.levelM.size(), 0);
    out.deepestM = 0.0f;   // over what is left
    std::vector<std::size_t> puddles;
    forEachLake(p, out.levelM, [&](const std::vector<std::size_t>& cells) {
        bool touches = false;
        for (const std::size_t c : cells) {
            const int x = (int)(c % (std::size_t)w), y = (int)(c / (std::size_t)w);
            touches |= x == 0 || y == 0 || x == w - 1 || y == h - 1;
        }
        if (!touches && cells.size() < (std::size_t)WATER_WINDOW_MIN_LAKE_TEXELS) { puddles.insert(puddles.end(), cells.begin(), cells.end()); return; }
        ++out.bodies; out.lakeCells += cells.size(); out.clippedBodies += touches;
        for (const std::size_t c : cells) { out.clipped[c] = touches; out.deepestM = std::max(out.deepestM, out.levelM[c] - p.low[c]); }
    });
    for (const std::size_t c : puddles) out.levelM[c] = WATER_FILL_DRY;
    out.heightM = std::move(p.low);
    return out;
}

/** EL NIVEL MÁS ALTO en un recuadro de una rejilla de niveles, sin saltarse ninguna casilla: el filtro de nodos del agua lo pregunta por
 *  la huella entera. Con un muestreo (9×9 por nodo) un lago que solo pisaba una esquina se quedaba sin dibujar AHÍ y se cortaba en el
 *  borde recto del nodo. Pirámide de máximos: unas pocas lecturas, mida lo que mida la huella. */
class LakeMaxMap {
public:
    void build(const std::vector<float>& level, int w, int h) {
        m_mips.clear();
        if (w <= 0 || h <= 0 || level.size() < (std::size_t)w * h) return;
        m_mips.push_back({ w, h, level });
        while (m_mips.back().w > 1 || m_mips.back().h > 1) {
            const Mip& a = m_mips.back();
            Mip b{ (a.w + 1) / 2, (a.h + 1) / 2, {} };
            b.v.assign((std::size_t)b.w * b.h, WATER_FILL_DRY);
            for (int y = 0; y < a.h; ++y)
                for (int x = 0; x < a.w; ++x) { float& o = b.v[(std::size_t)(y / 2) * b.w + x / 2]; o = std::max(o, a.v[(std::size_t)y * a.w + x]); }
            m_mips.push_back(std::move(b));
        }
    }
    /** El máximo de TODAS las casillas que toca [x0, x1] × [y0, y1] (en casillas; lo de fuera no cuenta). Nunca menos; a lo sumo, algo de al lado. */
    float in(double x0, double y0, double x1, double y1) const {
        if (m_mips.empty() || !(x1 >= 0.0) || !(y1 >= 0.0) || x0 >= m_mips[0].w || y0 >= m_mips[0].h) return WATER_FILL_DRY;
        int ax = std::max(0, (int)std::floor(x0)), ay = std::max(0, (int)std::floor(y0));
        int bx = (int)std::min(x1, m_mips[0].w - 1.0), by = (int)std::min(y1, m_mips[0].h - 1.0);
        std::size_t l = 0;
        while (l + 1 < m_mips.size() && std::max(bx - ax, by - ay) > 3) { ax /= 2; ay /= 2; bx /= 2; by /= 2; ++l; }
        float m = WATER_FILL_DRY;
        for (int y = ay; y <= by; ++y) for (int x = ax; x <= bx; ++x) m = std::max(m, m_mips[l].v[(std::size_t)y * m_mips[l].w + x]);
        return m;
    }
private:
    struct Mip { int w, h; std::vector<float> v; };
    std::vector<Mip> m_mips;
};

// ── EL MUESTREO DE LA VENTANA, EN UN SOLO SITIO ─────────────────────────────────────────────────
//
// ⚠️ IT LIVES HERE, NOT IN `TerrestrialPlanet`, ON PURPOSE: physics (`lakeLevelAt`), the render
// (`harukaLakeWinUV` in the .glsl, its literal twin) and the bench query it. ONE copy, and the test
// compares it with the GPU's.
//
// El recuadro se describe con su centro y el inverso de su lado: `uv = delta·inv + 0,5`. La longitud
// se desenvuelve antes, o un recuadro a caballo de ±π rechazaria la mitad de si mismo.

/// (lon, lat) de una direccion, con la MISMA convencion que `equirectUV`.
inline void waterDirToLonLat(const glm::dvec3& d, double& lon, double& lat) {
    const glm::dvec3 n = glm::normalize(d);
    lon = std::atan2(n.z, n.x);
    lat = std::asin(n.y < -1.0 ? -1.0 : (n.y > 1.0 ? 1.0 : n.y));
}

/// UV dentro del recuadro. Fuera de [0,1) = el punto no cae en la ventana. Gemelo de `harukaLakeWinUV`.
inline glm::dvec2 waterWindowUV(const glm::dvec3& dir, double lonC, double latC,
                                double invSpanLon, double invSpanLat) {
    double lon = 0.0, lat = 0.0;
    waterDirToLonLat(dir, lon, lat);
    double dLon = lon - lonC;
    const double kTwoPi = 6.28318530717958647692;
    dLon -= kTwoPi * std::floor(dLon / kTwoPi + 0.5);
    return glm::dvec2(dLon * invSpanLon + 0.5, (lat - latC) * invSpanLat + 0.5);
}

/// Cota de la lamina en la ventana, NEAREST. `WATER_FILL_DRY` si el punto cae fuera o no hay lago.
inline float waterWindowLevelAt(const WaterWindowResult& win, const glm::dvec3& dir,
                                double lonC, double latC, double invSpanLon, double invSpanLat) {
    if (win.w <= 0 || win.h <= 0 || win.levelM.empty()) return WATER_FILL_DRY;
    const glm::dvec2 uv = waterWindowUV(dir, lonC, latC, invSpanLon, invSpanLat);
    if (uv.x < 0.0 || uv.x >= 1.0 || uv.y < 0.0 || uv.y >= 1.0) return WATER_FILL_DRY;
    int x = (int)std::floor(uv.x * win.w); x = x < 0 ? 0 : (x >= win.w ? win.w - 1 : x);
    int y = (int)std::floor(uv.y * win.h); y = y < 0 ? 0 : (y >= win.h ? win.h - 1 : y);
    return win.levelM[(std::size_t)y * win.w + x];
}

/** El nivel más alto en `lonLat` = (lon0, lat0, lon1, lat1), en el mapa del planeta entero (equirect, norte en la fila 0). */
inline float waterSphereMaxIn(const LakeMaxMap& map, int w, int h, const glm::dvec4& lonLat) {
    constexpr double kPi = 3.14159265358979323846;
    const double x0 = (lonLat.x / (2.0 * kPi) + 0.5) * w, x1 = (lonLat.z / (2.0 * kPi) + 0.5) * w;
    const double y0 = (0.5 - lonLat.w / kPi) * h,         y1 = (0.5 - lonLat.y / kPi) * h;
    float m = map.in(x0, y0, x1, y1);
    if (x0 < 0.0) m = std::max(m, map.in(x0 + w, y0, x1 + w, y1));   // la longitud envuelve
    if (x1 >= w)  m = std::max(m, map.in(x0 - w, y0, x1 - w, y1));
    return m;
}
/** Lo mismo en la ventana fina (`waterWindowUV`). */
inline float waterWindowMaxIn(const LakeMaxMap& map, int w, int h, const glm::dvec4& lonLat,
                              double lonC, double latC, double invSpanLon, double invSpanLat) {
    const double kTwoPi = 6.28318530717958647692;
    const double turn = kTwoPi * std::floor((0.5 * (lonLat.x + lonLat.z) - lonC) / kTwoPi + 0.5);
    return map.in(((lonLat.x - turn - lonC) * invSpanLon + 0.5) * w, ((lonLat.y - latC) * invSpanLat + 0.5) * h,
                  ((lonLat.z - turn - lonC) * invSpanLon + 0.5) * w, ((lonLat.w - latC) * invSpanLat + 0.5) * h);
}

/**
 * @brief ¿Hay que recentrar la ventana en el observador?
 *
 * ⚠️ LA HISTERESIS NO ES UN ADORNO. Si se recalculara al pisar el BORDE, un jugador andando justo por
 * el limite dispararia un recalculo por frame — 65 536 muestras del terreno real cada vez. Y si se
 * recalculara solo al salir del todo, habria frames con el observador FUERA de la ventana y sin lago
 * donde si lo hay.
 *
 * Se recentra al salir de la MITAD interior. Con eso quedan garantizados **medio recuadro de margen
 * por delante** en cualquier direccion (4 km con el recuadro de ±8 km), que es lo que se ve, y entre
 * dos recalculos hay que recorrer al menos esa distancia. Lo fija `water_window_policy`.
 *
 * @param haveWindow  si ya hay una ventana valida (si no, siempre hay que calcularla).
 * @param lonC,latC   centro de la ventana vigente (rad).
 * @param halfM       medio lado del recuadro (m).
 */
inline bool waterWindowNeedsRecenter(const glm::dvec3& observerDir, bool haveWindow,
                                     double lonC, double latC, double halfM, double radiusM) {
    if (!haveWindow || !(radiusM > 0.0) || !(halfM > 0.0)) return true;
    const glm::dvec3 c(std::cos(latC) * std::cos(lonC), std::sin(latC),
                       std::cos(latC) * std::sin(lonC));
    const glm::dvec3 d = glm::normalize(observerDir);
    double dot = glm::dot(d, c);
    dot = dot < -1.0 ? -1.0 : (dot > 1.0 ? 1.0 : dot);
    return (std::acos(dot) * radiusM) > (halfM * 0.5);
}

} // namespace Haruka::World::Water
