#include "Haruka/Physics/HullVolume.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <cstdlib>
#include <cstdio>
#include <map>

namespace Haruka::Physics {

std::vector<RigidBody::HullSegment> buildHullSegments(const std::vector<RigidBody::CompoundBox>& boxes,
                                                      double cell, HullStats* stats,
                                                      std::vector<RigidBody::HullPanel>* panels) {
    std::vector<RigidBody::HullSegment> out;
    if (boxes.empty() || !(cell > 0.0)) return out;

    // 1. Rejilla: la caja envolvente de las piezas + una celda de aire alrededor (de ahí entra el agua).
    glm::dvec3 lo(std::numeric_limits<double>::max()), hi(-std::numeric_limits<double>::max());
    for (const auto& b : boxes) {
        const glm::dmat3 r = glm::mat3_cast(glm::normalize(b.rotation));
        const glm::dvec3 ext = glm::abs(r[0]) * b.halfExtents.x + glm::abs(r[1]) * b.halfExtents.y + glm::abs(r[2]) * b.halfExtents.z;
        lo = glm::min(lo, b.center - ext); hi = glm::max(hi, b.center + ext);
    }
    lo -= glm::dvec3(cell); hi += glm::dvec3(cell);
    // (28-11) El origen ANCLADO a la celda: si no, cualquier pieza que asome (una barandilla, un portillo) movía la rejilla entera y las
    // chapas inclinadas se rasterizaban de otra forma — el volumen estanco del acorazado pasaba de 32 613 a 20 422 m³ sin ningún hueco.
    lo = glm::floor(lo / cell) * cell;
    const int nx = std::max(1, (int)std::ceil((hi.x - lo.x) / cell));
    const int ny = std::max(1, (int)std::ceil((hi.y - lo.y) / cell));
    const int nz = std::max(1, (int)std::ceil((hi.z - lo.z) / cell));
    const size_t N = (size_t)nx * ny * nz;
    auto idx = [&](int i, int j, int k) { return ((size_t)k * ny + j) * nx + i; };
    auto ctr = [&](int i, int j, int k) { return lo + glm::dvec3(i + 0.5, j + 0.5, k + 0.5) * cell; };

    // 2. Sólido: la celda cuyo centro cae dentro de una pieza ENGORDADA media celda, estricto (`<`): una
    //    tabla más fina que la celda deja SIEMPRE un centro a menos de media celda, así que cierra igual
    //    y el casco no tiene poros falsos; y una cara alineada con la rejilla no gana una capa de más.
    std::vector<uint8_t> solid(N, 0);
    // MATERIAL de verdad por celda: el volumen de cada pieza repartido entre las celdas que marca. Una
    // chapa de 12 mm marca celdas de 10 cm enteras (para cerrar el casco), pero desplaza 12 mm, no 10 cm:
    // sin esto un casco con un boquete flotaba sobre sus propias paredes voxelizadas.
    // Se reparte por DÓNDE está la pieza dentro de cada celda (4×4×4 puntos): a partes iguales, una caja
    // que marca una capa de celdas de más (el borde redondea) bajaba su material medio celda.
    std::vector<float> mat(N, 0.0f);
    std::vector<size_t> marked;
    std::vector<float> weight;
    // (05-12) QUÉ PIEZAS TOCA CADA CELDA (pares celda·pieza, para la piel: una cara TAPADA por otra pieza no es piel).
    std::vector<std::pair<size_t, uint32_t>> cellBox;
    for (size_t bi = 0; bi < boxes.size(); ++bi) {
        const auto& b = boxes[bi];
        marked.clear(); weight.clear();
        const glm::dquat qi = glm::conjugate(glm::normalize(b.rotation));
        const glm::dmat3 r = glm::mat3_cast(glm::normalize(b.rotation));
        // Engordada media celda (estricto): una chapa más fina que la celda deja siempre un centro dentro.
        const glm::dvec3 he = b.halfExtents + glm::dvec3(0.5 * cell);
        // (el rango de celdas a mirar: la caja YA engordada, en ejes de la rejilla)
        const glm::dvec3 ext = glm::abs(r[0]) * he.x + glm::abs(r[1]) * he.y + glm::abs(r[2]) * he.z;
        const glm::ivec3 a = glm::max(glm::ivec3(glm::floor((b.center - ext - lo) / cell)), glm::ivec3(0));
        const glm::ivec3 z = glm::min(glm::ivec3(glm::ceil((b.center + ext - lo) / cell)), glm::ivec3(nx - 1, ny - 1, nz - 1));

        for (int k = a.z; k <= z.z; ++k)
            for (int j = a.y; j <= z.y; ++j)
                for (int i = a.x; i <= z.x; ++i) {
                    const glm::dvec3 l = qi * (ctr(i, j, k) - b.center);
                    if (std::abs(l.x) < he.x && std::abs(l.y) < he.y && std::abs(l.z) < he.z) {
                        solid[idx(i, j, k)] = 1;
                        marked.push_back(idx(i, j, k));
                        if (panels) cellBox.push_back({ idx(i, j, k), (uint32_t)bi });
                        int in = 0;
                        for (int sz = 0; sz < 4; ++sz)
                            for (int sy = 0; sy < 4; ++sy)
                                for (int sx = 0; sx < 4; ++sx) {
                                    const glm::dvec3 o = (glm::dvec3(sx, sy, sz) + 0.5) * (cell / 4.0) - 0.5 * cell;
                                    const glm::dvec3 q = qi * (ctr(i, j, k) + o - b.center);
                                    if (std::abs(q.x) <= b.halfExtents.x && std::abs(q.y) <= b.halfExtents.y && std::abs(q.z) <= b.halfExtents.z) ++in;
                                }
                        weight.push_back((float)in);
                    }
                }
        if (!marked.empty()) {
            const double V = b.volume > 0.0 ? b.volume : 8.0 * b.halfExtents.x * b.halfExtents.y * b.halfExtents.z;
            double sum = 0.0;
            for (float w : weight) sum += w;
            // Una chapa más fina que el muestreo no toca ningún punto: entonces, a partes iguales.
            for (size_t n = 0; n < marked.size(); ++n)
                mat[marked[n]] += (float)(sum > 0.0 ? V * weight[n] / sum : V / marked.size());
        }
    }

    // 3. PRIORITY-FLOOD: la cota mínima a la que el agua de fuera llega a cada celda vacía (el máximo
    //    de las cotas del camino más bajo). Semillas: las celdas vacías del borde de la rejilla.
    const float kInf = std::numeric_limits<float>::infinity();
    std::vector<float> key(N, kInf);
    std::vector<uint32_t> pass(N, 0);   // la celda más alta del mejor camino (la vía de agua)
    using Item = std::pair<float, size_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> q;
    auto yOf = [&](int j) { return (float)(lo.y + (j + 0.5) * cell); };
    for (int k = 0; k < nz; ++k)
        for (int j = 0; j < ny; ++j)
            for (int i = 0; i < nx; ++i) {
                if (i != 0 && j != 0 && k != 0 && i != nx - 1 && j != ny - 1 && k != nz - 1) continue;
                const size_t c = idx(i, j, k);
                if (solid[c]) continue;
                key[c] = yOf(j);
                pass[c] = (uint32_t)c;
                q.push({ key[c], c });
            }
    while (!q.empty()) {
        const auto [kc, c] = q.top(); q.pop();
        if (kc > key[c]) continue;
        const int i = (int)(c % nx), j = (int)((c / nx) % ny), k = (int)(c / ((size_t)nx * ny));
        const int nb[6][3] = { { i - 1, j, k }, { i + 1, j, k }, { i, j - 1, k }, { i, j + 1, k }, { i, j, k - 1 }, { i, j, k + 1 } };
        for (const auto& n : nb) {
            if (n[0] < 0 || n[1] < 0 || n[2] < 0 || n[0] >= nx || n[1] >= ny || n[2] >= nz) continue;
            const size_t d = idx(n[0], n[1], n[2]);
            if (solid[d]) continue;
            const float nk = std::max(kc, yOf(n[1]));
            if (nk < key[d]) { key[d] = nk; pass[d] = yOf(n[1]) > kc ? (uint32_t)d : pass[c]; q.push({ nk, d }); }
        }
    }

    // 4. Casco: lo sólido (estanco) y el hueco al que el agua solo llega SUBIENDO por encima de él. La
    //    cota de entrada es el suelo de la celda más alta del camino (= el canto de la borda).
    std::vector<float> spill(N, -kInf);   // −inf = no es casco
    std::vector<float> fill(N, 0.0f);     // fracción de la celda que DESPLAZA
    const float half = (float)(0.5 * cell);
    double vSolid = 0.0, vEncl = 0.0, vSealed = 0.0;
    const double cv = cell * cell * cell;
    for (int k = 0; k < nz; ++k)
        for (int j = 0; j < ny; ++j)
            for (int i = 0; i < nx; ++i) {
                const size_t c = idx(i, j, k);
                if (solid[c]) continue;
                if (key[c] > yOf(j) + half) {
                    fill[c] = 1.0f;
                    spill[c] = std::isfinite(key[c]) ? key[c] - half : kInf;
                    if (stats && std::isfinite(key[c]) && (!stats->hasLeak || key[c] - half < stats->leakY)) {
                        const size_t pc = pass[c];
                        stats->hasLeak = true;
                        stats->leakY = key[c] - half;
                        stats->leakAt = ctr((int)(pc % nx), (int)((pc / nx) % ny), (int)(pc / ((size_t)nx * ny)));
                    }
                    vEncl += cv;
                    if (!std::isfinite(key[c])) vSealed += cv;
                }
            }
    // Lo SÓLIDO. Tres casos, según a qué da la celda:
    //  · DENTRO de la envolvente (se llega a ella desde un hueco del casco por sólidos sin tocar el agua
    //    de fuera: el motor, un depósito, un mamparo): desplaza ENTERA, con la cota de su compartimento.
    //    El casco desplaza su envolvente tenga dentro lo que tenga.
    //  · PARED entre un hueco y el agua: su material + la mitad del resto (la chapa, de media, en medio).
    //  · lo demás (una pieza suelta al agua, la cara de fuera de algo macizo): solo su material.
    std::vector<uint8_t> touchOut(N, 0), inside(N, 0);
    std::vector<float> inner(N, kInf);
    std::vector<size_t> bfs;
    auto nbOf = [&](size_t c, auto&& fn) {
        const int i = (int)(c % nx), j = (int)((c / nx) % ny), k = (int)(c / ((size_t)nx * ny));
        const int nb[6][3] = { { i - 1, j, k }, { i + 1, j, k }, { i, j - 1, k }, { i, j + 1, k }, { i, j, k - 1 }, { i, j, k + 1 } };
        for (const auto& n : nb) {
            if (n[0] < 0 || n[1] < 0 || n[2] < 0 || n[0] >= nx || n[1] >= ny || n[2] >= nz) { fn(SIZE_MAX); continue; }
            fn(idx(n[0], n[1], n[2]));
        }
    };
    std::vector<uint8_t> touchIn(N, 0), mixed(N, 0);
    for (size_t c = 0; c < N; ++c) {
        if (!solid[c]) continue;
        float first = std::numeric_limits<float>::quiet_NaN();
        nbOf(c, [&](size_t d) {
            if (d == SIZE_MAX) { touchOut[c] = 1; return; }
            if (solid[d]) return;
            if (spill[d] == -kInf) touchOut[c] = 1;
            else {
                touchIn[c] = 1; inner[c] = std::min(inner[c], spill[d]);
                if (std::isnan(first)) first = spill[d]; else if (spill[d] != first) mixed[c] = 1;
            }
        });
        if (touchIn[c] && !touchOut[c]) { inside[c] = 1; bfs.push_back(c); }
    }
    // A WALL BETWEEN TWO COMPARTMENTS DOES NOT JOIN THEM: a cell touching voids at DIFFERENT levels (a deck
    // between the watertight hull and a deckhouse with windows) keeps the lower one for its own air but
    // does not PROPAGATE it through solid. And SOLID inside takes the level of the NEAREST compartment
    // (layered distance fill; tie: the lower) — with 1 m cells decks, bulkheads and machinery are one
    // block, and an open funnel's level must not reach all the ship's machinery. See docs/history/2026-11-29-vehicle-physics-changes.md
    std::vector<int> dist(N, -1);
    for (size_t c : bfs) dist[c] = 0;
    for (size_t h = 0; h < bfs.size(); ++h) {
        const size_t c = bfs[h];
        if (mixed[c]) continue;
        nbOf(c, [&](size_t d) {
            if (d == SIZE_MAX || !solid[d] || touchOut[d]) return;
            if (!inside[d]) { inside[d] = 1; inner[d] = inner[c]; dist[d] = dist[c] + 1; bfs.push_back(d); }
            else if (dist[d] == dist[c] + 1 && inner[c] < inner[d]) inner[d] = inner[c];   // misma capa: la menor
        });
    }
    for (size_t c = 0; c < N; ++c) {
        if (!solid[c]) continue;
        const float m = std::min(mat[c] / (float)cv, 1.0f);
        fill[c] = m;
        spill[c] = kInf;
        float air = 0.0f;
        if (inside[c]) air = 1.0f - m;
        else if (touchIn[c]) air = 0.5f * (1.0f - m);
        if (air > 0.0f) {
            fill[c] = std::min(1.0f, m + air);
            if (inside[c] || air > m) spill[c] = inner[c];   // se inunda con su compartimento
            const double va = (fill[c] - m) * cv;
            vEncl += va;
            if (!std::isfinite(inner[c])) vSealed += va;
        }
        vSolid += m * cv;
    }
    if (std::getenv("HARUKA_HULL_DIAG")) {   // (28-11) el estanco por franjas de 10 m de x: vacío y aire en sólidas
        std::map<int, std::pair<double, double>> by;
        for (size_t c = 0; c < N; ++c) {
            const int bin = (int)std::floor(ctr((int)(c % nx), 0, 0).x / 10.0);
            if (!solid[c]) { if (!std::isfinite(key[c])) by[bin].first += cv; }
            else if ((inside[c] || touchIn[c]) && !std::isfinite(inner[c])) by[bin].second += (fill[c] - std::min(mat[c] / (float)cv, 1.0f)) * cv;
        }
        std::printf("[Casco] estanco por x (vacio / aire en solidas):");
        for (const auto& [b, v] : by) std::printf(" %d:%.0f/%.0f", b * 10, v.first, v.second);
        std::printf("\n");
    }

    // (28-11) DIAGNÓSTICO (`HARUKA_HULL_DIAG=1`): por dónde le entra el exterior al volumen encerrado que NO es estanco — la celda más
    // alta de su camino (la "borda" por la que entraría), con cuánto volumen hay detrás de cada una.
    if (std::getenv("HARUKA_HULL_DIAG")) {
        std::map<uint32_t, double> byPass;
        for (size_t c = 0; c < N; ++c)
            if (!solid[c] && key[c] > yOf((int)((c / nx) % ny)) + half && std::isfinite(key[c])) byPass[pass[c]] += cv;
        std::vector<std::pair<double, uint32_t>> v;
        for (const auto& [pc, vol] : byPass) v.push_back({ vol, pc });
        std::sort(v.rbegin(), v.rend());
        std::printf("[Casco] encerrado NO estanco: %zu entradas\n", v.size());
        for (size_t n = 0; n < v.size() && n < 12; ++n) {
            const uint32_t pc = v[n].second;
            const glm::dvec3 at = ctr((int)(pc % nx), (int)((pc / nx) % ny), (int)(pc / ((size_t)nx * ny)));
            std::printf("[Casco]   %.0f m3 entran por (%.1f, %.1f, %.1f)\n", v[n].first, at.x, at.y, at.z);
        }
    }

    // 5. Columnas verticales de igual cota de entrada, con su área exterior por eje.
    auto isHull = [&](int i, int j, int k) {
        if (i < 0 || j < 0 || k < 0 || i >= nx || j >= ny || k >= nz) return false;
        return spill[idx(i, j, k)] != -kInf;
    };
    const float a2 = (float)(cell * cell);
    for (int k = 0; k < nz; ++k)
        for (int i = 0; i < nx; ++i) {
            int j = 0;
            while (j < ny) {
                if (!isHull(i, j, k)) { ++j; continue; }
                const float s = spill[idx(i, j, k)];
                int j1 = j;
                RigidBody::HullSegment seg;
                double segVol = 0.0;
                const float f0 = fill[idx(i, j, k)];
                // Se juntan celdas de igual cota de entrada Y de igual relleno: promediar una celda casi
                // vacía con las llenas bajaría el empuje de toda la columna.
                while (j1 < ny && isHull(i, j1, k) && spill[idx(i, j1, k)] == s && std::abs(fill[idx(i, j1, k)] - f0) < 0.02f) {
                    segVol += fill[idx(i, j1, k)] * cv;
                    if (!isHull(i + 1, j1, k)) seg.wetPos.x += a2;
                    if (!isHull(i - 1, j1, k)) seg.wetNeg.x += a2;
                    if (!isHull(i, j1, k + 1)) seg.wetPos.z += a2;
                    if (!isHull(i, j1, k - 1)) seg.wetNeg.z += a2;
                    ++j1;
                }
                if (!isHull(i, j1, k))    seg.wetPos.y += a2;
                if (!isHull(i, j - 1, k)) seg.wetNeg.y += a2;
                const glm::dvec3 c0 = ctr(i, j, k), c1 = ctr(i, j1 - 1, k);
                seg.center = glm::vec3(0.5 * (c0 + c1));
                seg.halfY  = (float)(0.5 * (j1 - j) * cell);
                seg.side   = (float)cell;
                seg.spillY = s;
                seg.fill   = (float)(segVol / ((j1 - j) * cv));
                if (seg.fill > 0.0f) out.push_back(seg);
                j = j1;
            }
        }

    // 6. LA PIEL: cada cara de cada pieza, troceada, es panel si delante de ella hay agua de fuera.
    if (panels) {
        panels->clear();
        // DELANTE de la cara: agua de fuera (−inf) o un hueco que SE INUNDA (su cota de entrada, finita): la cara de dentro de un bote abierto
        // o de un compartimento con boquete es piel en cuanto el agua entra (05-12: sin ella, una barcaza abierta hundida seguía con todo el
        // empuje del fondo y nada encima — `hull_pressure_swamps`). +inf = no (sólido, o hueco estanco: el agua no llega nunca).
        auto frontSpill = [&](const glm::dvec3& p) {
            const glm::ivec3 g = glm::ivec3(glm::floor((p - lo) / cell));
            if (g.x < 0 || g.y < 0 || g.z < 0 || g.x >= nx || g.y >= ny || g.z >= nz) return -kInf;
            const size_t c = idx(g.x, g.y, g.z);
            return solid[c] ? kInf : spill[c];
        };
        // UNA CARA TAPADA no es piel (05-12, `hull_pressure_draft` −6 %): el fondo de una pared apoyada en la chapa del fondo tiene agua
        // de fuera a celda y media (atravesando la chapa de 10 cm), pero el agua no la toca — la tapa la chapa. Justo delante de la cara
        // (una milésima de celda), ¿hay OTRA pieza? Exacto, con las piezas que marcan esa celda.
        std::sort(cellBox.begin(), cellBox.end());
        auto coveredAt = [&](const glm::dvec3& p, size_t self) {
            const glm::ivec3 g = glm::ivec3(glm::floor((p - lo) / cell));
            if (g.x < 0 || g.y < 0 || g.z < 0 || g.x >= nx || g.y >= ny || g.z >= nz) return false;
            const size_t c = idx(g.x, g.y, g.z);
            for (auto it = std::lower_bound(cellBox.begin(), cellBox.end(), std::make_pair(c, (uint32_t)0)); it != cellBox.end() && it->first == c; ++it) {
                if (it->second == self) continue;
                const auto& o = boxes[it->second];
                const glm::dvec3 l = glm::conjugate(glm::normalize(o.rotation)) * (p - o.center);
                if (std::abs(l.x) < o.halfExtents.x && std::abs(l.y) < o.halfExtents.y && std::abs(l.z) < o.halfExtents.z) return true;
            }
            return false;
        };
        const double tile = 2.0 * cell;
        for (size_t bi = 0; bi < boxes.size(); ++bi) {
            const auto& b = boxes[bi];
            if (!b.skin) continue;
            const glm::dmat3 r = glm::mat3_cast(glm::normalize(b.rotation));
            for (int ax = 0; ax < 3; ++ax) {
                const int u = (ax + 1) % 3, v = (ax + 2) % 3;
                const double lu = 2.0 * b.halfExtents[u], lv = 2.0 * b.halfExtents[v];
                const int nu = std::max(1, (int)std::ceil(lu / tile)), nv = std::max(1, (int)std::ceil(lv / tile));
                const double du = lu / nu, dv = lv / nv;
                for (int sgn = -1; sgn <= 1; sgn += 2) {
                    const glm::dvec3 n = r[ax] * (double)sgn;
                    for (int iu = 0; iu < nu; ++iu)
                        for (int iv = 0; iv < nv; ++iv) {
                            const double ou = -0.5 * lu + (iu + 0.5) * du, ov = -0.5 * lv + (iv + 0.5) * dv;
                            const glm::dvec3 c = b.center + n * b.halfExtents[ax] + r[u] * ou + r[v] * ov;
                            // Agua de fuera a celda y media de la cara: más allá del engorde de la voxelización.
                            const float sp = frontSpill(c + n * (1.5 * cell));
                            if (sp == kInf) continue;
                            if (coveredAt(c + n * (1e-3 * cell), bi)) continue;
                            RigidBody::HullPanel pn;
                            pn.spillY = sp;
                            pn.center = glm::vec3(c); pn.normal = glm::vec3(n);
                            pn.area = (float)(du * dv);
                            pn.extent = (float)(0.5 * std::max(du, dv));
                            pn.box = (uint32_t)bi;
                            panels->push_back(pn);
                        }
                }
            }
        }
    }

    if (stats) {
        stats->nx = nx; stats->ny = ny; stats->nz = nz; stats->cell = cell;
        stats->solidVolume = vSolid; stats->enclosedVolume = vEncl; stats->sealedVolume = vSealed;
        stats->segments = (int)out.size();
    }
    return out;
}

void buildHull(RigidBody& body, double cell, HullStats* stats) {
    body.hull = buildHullSegments(body.compound, cell, stats, &body.hullPanels);
}

} // namespace Haruka::Physics
