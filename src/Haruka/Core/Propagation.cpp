#include "Haruka/Core/Propagation.h"
#include "Haruka/Core/MassLaw.h"

#include "Haruka/Core/Application.h"
#include "Haruka/World/Planet/PlanetarySystem.h"
#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/Renderer/MotorInstance.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

namespace Haruka::Core {

using Physics::StaticOBB;

// --- Segmento ∩ OBB (slab test en el espacio local de la caja) -----------------------
static bool segmentHitsOBB(const glm::dvec3& a, const glm::dvec3& b, const StaticOBB& o) {
    glm::dmat3 inv = glm::transpose(o.rot);          // rot ortonormal → inversa = transpuesta
    glm::dvec3 d = inv * (b - a);
    glm::dvec3 m = inv * (a - o.center);
    double tmin = 0.0, tmax = 1.0;
    for (int i = 0; i < 3; ++i) {
        double he = o.halfExtents[i] + 0.05;         // pelín de margen
        if (std::abs(d[i]) < 1e-9) { if (m[i] < -he || m[i] > he) return false; }
        else {
            double t1 = (-he - m[i]) / d[i], t2 = (he - m[i]) / d[i];
            if (t1 > t2) std::swap(t1, t2);
            tmin = std::max(tmin, t1); tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    return true;
}

// --- Terreno de la escena (planeta o mundo plano) ------------------------------------
static glm::dvec3 upAt(const Propagation::Scene& s, const glm::dvec3& p) {
    if (s.planetRadius <= 0.0) return glm::dvec3(0, 1, 0);
    const glm::dvec3 d = p - s.planetCenter;
    const double l = glm::length(d);
    return l > 1e-6 ? d / l : glm::dvec3(0, 1, 0);
}

/// Altura del punto SOBRE el suelo (negativa = enterrado). Sin terreno, siempre "en el aire".
static double altitude(const Propagation::Scene& s, const glm::dvec3& p) {
    if (!s.groundHeight) return 1e9;
    const double g = s.groundHeight(p);
    return (s.planetRadius > 0.0 ? glm::length(p - s.planetCenter) - s.planetRadius : p.y) - g;
}

// Oclusión del terreno entre a y b: fracción del tramo que NO queda bajo la superficie.
static float terrainOcclusion(const Propagation::Scene& s, const glm::dvec3& a, const glm::dvec3& b) {
    if (!s.groundHeight) return 1.0f;
    const int N = 8; int blocked = 0;
    for (int i = 1; i < N; ++i)
        if (altitude(s, glm::mix(a, b, (double)i / N)) < -0.5) ++blocked;
    return 1.0f - (float)blocked / (float)(N - 1);
}

// ¿El terreno corta el segmento? Bloqueo DURO (vs terrainOcclusion, gradual) → enruta el rodeo de colinas.
static bool terrainBlocks(const Propagation::Scene& s, const glm::dvec3& a, const glm::dvec3& b) {
    if (!s.groundHeight) return false;
    const int N = 12;
    for (int i = 1; i < N; ++i)
        if (altitude(s, glm::mix(a, b, (double)i / N)) < -0.3) return true;
    return false;
}

// Punto a 'clearance' metros SOBRE la superficie en la vertical de p (waypoint de aire válido).
static glm::dvec3 snapAboveTerrain(const Propagation::Scene& s, const glm::dvec3& p, double clearance) {
    if (!s.groundHeight) return p;
    const double g = s.groundHeight(p);
    if (s.planetRadius <= 0.0) return glm::dvec3(p.x, g + clearance, p.z);
    const glm::dvec3 dir = upAt(s, p);
    return s.planetCenter + dir * (s.planetRadius + g + clearance);
}

static bool blockedByObstacle(const glm::dvec3& a, const glm::dvec3& b, const std::vector<StaticOBB>* obs) {
    if (!obs) return false;
    for (const auto& o : *obs) if (segmentHitsOBB(a, b, o)) return true;
    return false;
}

// Bloqueo total (terreno O obstáculo) — para las aristas del grafo de navegación.
static bool segmentBlocked(const Propagation::Scene& s, const glm::dvec3& a, const glm::dvec3& b) {
    return terrainBlocks(s, a, b) || blockedByObstacle(a, b, s.obstacles);
}

static double distPointSegment(const glm::dvec3& p, const glm::dvec3& a, const glm::dvec3& b) {
    const glm::dvec3 ab = b - a;
    const double l2 = glm::dot(ab, ab);
    const double t = l2 > 1e-12 ? std::clamp(glm::dot(p - a, ab) / l2, 0.0, 1.0) : 0.0;
    return glm::length(p - (a + ab * t));
}

// --- Ley de masas ----------------------------------------------------------------------
double Propagation::massLawLossDb(double kgM2, double hz) {
    return MassLaw::lossDb(kgM2, hz);   // Core/MassLaw.h: la misma cuenta que usa el servidor
}

double Propagation::transmission(const StaticOBB& o) {
    // Densidad desconocida = mampostería (~2000 kg/m³) con el grosor del propio obstáculo, que es lo
    // que son los muros de construcción ya colocados: un muro más grueso aísla más.
    double m = o.surfaceDensityKgM2;
    if (m <= 0.0f) {
        const double thick = 2.0 * std::min({ o.halfExtents.x, o.halfExtents.y, o.halfExtents.z });
        m = 2000.0 * std::max(thick, 0.02);
    }
    return std::pow(10.0, -massLawLossDb(m) / 20.0);
}

// --- Camino rodeando ---------------------------------------------------------------------
std::vector<glm::dvec3> Propagation::path(const Scene& s, const glm::dvec3& a, const glm::dvec3& b) {
    if (!segmentBlocked(s, a, b)) return { a, b };     // recto: ni obstáculo ni colina en medio

    // Nodos = A, B + esquinas de los obstáculos CERCANOS del tramo + waypoints de rodeo de terreno.
    // ⚠️ LOS MÁS CERCANOS, por distancia al tramo. Antes se cortaba al pasar de 40 nodos en el ORDEN
    // de la lista de la física: en una habitación (paredes + techo + puerta) las esquinas de las
    // jambas podían quedarse fuera y el sonido "no encontraba" la puerta abierta según el orden en
    // que se hubieran colocado las piezas.
    std::vector<glm::dvec3> nodes = { a, b };
    // Los obstáculos que pueden importar a ESTE tramo: cerca de él. Con ellos se generan los nodos (los
    // 12 más cercanos) y con ellos —todos, sin truncar— se prueba el bloqueo de cada arista: probar
    // contra la escena entera hacía de un pueblo de 50 piezas 2 ms por consulta.
    std::vector<const StaticOBB*> blockers;
    if (s.obstacles) {
        const double seg = glm::length(b - a);
        std::vector<std::pair<double, const StaticOBB*>> near;
        for (const auto& o : *s.obstacles) {
            const double d = distPointSegment(o.center, a, b);
            if (d <= seg * 0.5 + glm::length(o.halfExtents) + 5.0) near.push_back({ d, &o });
        }
        std::sort(near.begin(), near.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        for (const auto& [d, o] : near) blockers.push_back(o);
        const size_t kMaxObstacles = 12;   // 12 × 20 nodos: medido en `propagation_cost`
        // Nodos en las 8 ESQUINAS y en los puntos medios de las 12 ARISTAS, apartados 0,3 m hacia fuera
        // POR EJE. ⚠️ Antes eran solo las esquinas, apartadas en DIAGONAL (`normalize(local)·0,6`): en
        // un muro fino esa diagonal casi no se aparta del plano (2,5 cm en un muro de 20 cm → el nodo
        // caía dentro del margen del propio muro, inservible), y no había ningún nodo a la altura de
        // un hueco: las esquinas quedan arriba (dentro del techo) y abajo (bajo tierra). Una puerta en
        // medio de un muro solo se rodea por las ARISTAS VERTICALES de sus jambas — lo que mide
        // `propagation_room_geometry`, que con las esquinas solas oía "de lado" a través de la piedra.
        const double kMargin = 0.3;
        for (size_t k = 0; k < near.size() && k < kMaxObstacles; ++k) {
            const StaticOBB& o = *near[k].second;
            for (int x = -1; x <= 1; ++x)
                for (int y = -1; y <= 1; ++y)
                    for (int z = -1; z <= 1; ++z) {
                        const int zeros = (x == 0) + (y == 0) + (z == 0);
                        if (zeros > 1) continue;                         // esquinas (0) y aristas (1)
                        const glm::dvec3 sgn(x, y, z);
                        nodes.push_back(o.center + o.rot * (o.halfExtents * sgn + sgn * kMargin));
                    }
        }
    }
    // Rodeo de terreno (colinas): candidatos a los lados (pegados al suelo) y por encima.
    if (s.groundHeight) {
        glm::dvec3 dir = b - a; double len = glm::length(dir);
        const glm::dvec3 up = upAt(s, a);
        if (len > 1e-6) {
            dir /= len;
            glm::dvec3 right = glm::cross(dir, up);
            if (glm::length(right) > 1e-6) right = glm::normalize(right);
            const double fr[]  = { 0.33, 0.5, 0.66 };
            const double lat[] = { 10.0, 22.0, 40.0 };
            for (double f : fr) {
                glm::dvec3 c = glm::mix(a, b, f);
                for (double L : lat) {
                    nodes.push_back(snapAboveTerrain(s, c + right * L, 2.0));
                    nodes.push_back(snapAboveTerrain(s, c - right * L, 2.0));
                }
                nodes.push_back(c + up * 25.0);
                nodes.push_back(c + up * 50.0);
            }
        }
    }

    // Fuera los nodos inservibles ANTES del grafo: dentro de un obstáculo (la arista de un muro que
    // toca a otro) o bajo tierra (las aristas de abajo de cada pieza). Cada nodo que sobrevive cuesta
    // O(n) pruebas de arista.
    auto insideAny = [&](const glm::dvec3& q) {
        for (const StaticOBB* o : blockers) {
            const glm::dvec3 m = glm::transpose(o->rot) * (q - o->center);
            if (std::abs(m.x) < o->halfExtents.x && std::abs(m.y) < o->halfExtents.y && std::abs(m.z) < o->halfExtents.z)
                return true;
        }
        return false;
    };
    {
        std::vector<glm::dvec3> kept = { nodes[0], nodes[1] };
        for (size_t i = 2; i < nodes.size(); ++i)
            if (altitude(s, nodes[i]) > 0.1 && !insideAny(nodes[i])) kept.push_back(nodes[i]);
        nodes.swap(kept);
    }
    auto edgeBlocked = [&](const glm::dvec3& u, const glm::dvec3& v) {
        for (const StaticOBB* o : blockers) if (segmentHitsOBB(u, v, *o)) return true;
        return terrainBlocks(s, u, v);                                // el terreno, lo caro, al final
    };

    // A* A(0)→B(1): aristas = segmentos sin bloqueo, coste = distancia, heurística = recta hasta B
    // (admisible: ningún rodeo es más corto que la recta).
    const int n = (int)nodes.size();
    std::vector<double> dist(n, std::numeric_limits<double>::infinity());
    std::vector<int> prev(n, -1);
    std::vector<char> closed(n, 0);
    auto h = [&](int i) { return glm::length(nodes[1] - nodes[i]); };
    std::priority_queue<std::pair<double, int>, std::vector<std::pair<double, int>>, std::greater<>> pq;
    dist[0] = 0.0; pq.push({ h(0), 0 });
    while (!pq.empty()) {
        const int u = pq.top().second; pq.pop();
        if (closed[u]) continue;
        closed[u] = 1;
        if (u == 1) break;
        for (int v = 0; v < n; ++v) {
            if (closed[v]) continue;
            const double nd = dist[u] + glm::length(nodes[v] - nodes[u]);
            if (nd >= dist[v]) continue;                              // barato antes que el test caro
            if (edgeBlocked(nodes[u], nodes[v])) continue;
            dist[v] = nd; prev[v] = u; pq.push({ nd + h(v), v });
        }
    }
    if (prev[1] < 0) return {};                                       // sin paso
    std::vector<glm::dvec3> out;
    for (int u = 1; u != -1; u = prev[u]) out.push_back(nodes[u]);
    std::reverse(out.begin(), out.end());
    return out;
}

float Propagation::through(const Scene& s, const glm::dvec3& a, const glm::dvec3& b) {
    const double direct = glm::length(b - a);

    // 1. RODEANDO: por los huecos, con la penalización del desvío y la oclusión del terreno.
    double around = 0.0;
    const std::vector<glm::dvec3> p = path(s, a, b);
    if (!p.empty()) {
        float terr = 1.0f; double len = 0.0;
        for (size_t i = 1; i < p.size(); ++i) {
            terr *= terrainOcclusion(s, p[i - 1], p[i]);
            len  += glm::length(p[i] - p[i - 1]);
        }
        const double detour = (direct > 1e-6 && len > 1e-6) ? std::clamp(direct / len, 0.3, 1.0) : 1.0;
        around = terr * detour;
    }

    // 2. ATRAVESANDO: en recta, cada obstáculo cruzado resta lo que dice su ley de masas.
    double straight = terrainOcclusion(s, a, b);
    if (s.obstacles)
        for (const auto& o : *s.obstacles)
            if (segmentHitsOBB(a, b, o)) straight *= transmission(o);

    return (float)std::clamp(std::max(around, straight), 0.0, 1.0);
}

// --- La escena del motor -------------------------------------------------------------------
Propagation::Scene Propagation::engineScene() {
    Scene s;
    Application* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return s;
    if (auto* phys = app->getPhysicsEngine()) {
        // Colocados (muros, mesas) Y transitorios (PUERTAS que se abren y cierran, muros de hechizo): un
        // sonido no distingue una pared fija de una puerta cerrada. Antes solo contaban los colocados,
        // así que una puerta —que es transitoria porque se mueve— no tapaba nada.
        thread_local std::vector<Physics::StaticOBB> merged;
        const auto& placed = phys->getPlacedOBBs();
        const auto& trans  = phys->getTransientOBBs();
        if (trans.empty()) s.obstacles = &placed;
        else {
            merged.clear();
            merged.reserve(placed.size() + trans.size());
            merged.insert(merged.end(), placed.begin(), placed.end());
            merged.insert(merged.end(), trans.begin(), trans.end());
            s.obstacles = &merged;
        }
    }
    if (auto* ps = app->getPlanetarySystem()) {
        glm::dvec3 c; double r;
        if (ps->getActivePlanet(c, r)) {
            s.planetCenter = c; s.planetRadius = r;
            s.groundHeight = [app](const glm::dvec3& q) { return (double)app->getTerrainHeightAt(q); };
        }
    }
    return s;
}

std::vector<glm::dvec3> Propagation::path(const glm::dvec3& a, const glm::dvec3& b) { return path(engineScene(), a, b); }
float Propagation::through(const glm::dvec3& a, const glm::dvec3& b) { return through(engineScene(), a, b); }

} // namespace Haruka::Core
