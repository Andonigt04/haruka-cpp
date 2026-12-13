#pragma once
/**
 * @file ViewCull.h
 * @brief LO QUE SE VE ESTE FRAME, en UN sitio: la cámara, el cono que envuelve el frustum, los
 *        radianes por píxel y los recortes (cono, horizonte del planeta). Se hace una vez por frame en
 *        `ApplicationRender` y todos los que deciden "¿esto se ve? ¿a cuántos píxeles?" lo leen de aquí.
 *
 * One cull for everyone: separate culls with different maths cannot agree (the aspect came from
 * `Camera::aspectRatio` in one place and from the framebuffer in another, and the cone cut corners).
 *
 * Los recortes por NODO del quadtree (terreno y agua comparten numeración: cara, nivel, x, y) son los
 * de `Terrain/TerrainNode.h` (`nodeBelowHorizon`, `nodeOutsideFrustum`), con los datos de aquí.
 *
 * WHO USES IT: terrain and column water (`node`), props and grass sprouts (`Pyramid` + px,
 * `PropSystemBase::makeCull`), grass cover and cloud clusters on the GPU (`sidePlanes` →
 * `lib/view_cull.glsl`, `GroundScatter`/`ShellScatter`), vox (`Pyramid`, guarded by
 * `TerrestrialPlanet::prepare`) and scene objects (`sphereOutsideFrustum` + `sphereBelowHorizon` + px,
 * `ScenePass`). Lights (`FrameLights`) cull nothing.
 * OCCLUSION: the smooth planet (the horizon) and what COVERS THE SCENE: the drawn frame's distance
 * pirámide de distancias del frame dibujado (`OcclusionMap`, la hace `Renderer/DepthPyramid` en la GPU y la lee aquí con
 * uno o dos frames de retraso). `sphereOccluded` la consulta con la vista con la que se capturó.
 *
 * Todo en double y sin GL: lo pueden usar los tests y el servidor igual.
 */
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/World/Terrain/TerrainNode.h"

namespace Haruka::World {

struct ViewCull;

/// Cuántas esferas se han consultado contra la oclusión y cuántas salieron tapadas (para el log; todos los hilos).
inline std::atomic<uint64_t> g_occlusionTested{ 0 }, g_occlusionCulled{ 0 };

/// LO QUE TAPA LA ESCENA, visto desde un frame ya dibujado: por casilla de la pantalla, la DISTANCIA PLANA (a lo largo
/// de la vista, m) de lo MÁS LEJANO que se dibujó en ella. Algo que quede entero más lejos que eso en todas sus
/// casillas está tapado. Cielo = +∞ (no tapa nada). Casillas en los ejes de `ViewCull`: x de −1 (izquierda) a +1
/// (derecha) por `right`, y de −1 (abajo) a +1 (arriba) por `up`, fila 0 abajo. La llena `Renderer/DepthPyramid`.
struct OcclusionMap {
    int w = 0, h = 0;
    std::vector<float> far;                  ///< w·h, fila a fila desde abajo
    glm::dvec3 camPos{ 0.0 }, viewDir{ 0.0, 0.0, -1.0 }, right{ 1.0, 0.0, 0.0 }, up{ 0.0, 1.0, 0.0 };
    double tanH = 1.0, tanV = 1.0;
    bool valid() const { return w > 0 && h > 0 && far.size() == (size_t)w * h; }
    /// Margen: lo tapado tiene que quedar un `kRelMargin` (y `kAbsMarginM`) más lejos que lo que tapa (el mapa es de
    /// otro frame y de casillas gruesas: mejor dibujar de más que hacer un agujero).
    static constexpr double kRelMargin = 0.02, kAbsMarginM = 1.0;
    /// Casillas como mucho por lado del rectángulo de la esfera (más grande: no se mira, se dibuja).
    static constexpr int kMaxSpan = 24;
    /// ¿La esfera (centro en el mundo, radio) queda ENTERA detrás de lo dibujado? Conservador: si se sale del mapa,
    /// toca la cámara o es muy grande en pantalla, NO.
    bool sphereOccluded(const glm::dvec3& center, double radius) const {
        if (!valid()) return false;
        const glm::dvec3 rel = center - camPos;
        const double f = glm::dot(rel, viewDir), x = glm::dot(rel, right), y = glm::dot(rel, up);
        const double fn = f - radius;               // lo más cercano de la esfera, en distancia plana
        if (!(fn > kAbsMarginM)) return false;
        // La caja de la esfera, proyectada: x'/f' en las esquinas (x ± r, f ± r) acota toda la esfera.
        const double fa = f - radius, fb = f + radius;
        const double x0 = std::min((x - radius) / fa, (x - radius) / fb) / tanH, x1 = std::max((x + radius) / fa, (x + radius) / fb) / tanH;
        const double y0 = std::min((y - radius) / fa, (y - radius) / fb) / tanV, y1 = std::max((y + radius) / fa, (y + radius) / fb) / tanV;
        if (x0 < -1.0 || x1 > 1.0 || y0 < -1.0 || y1 > 1.0) return false;   // asoma por el borde del mapa
        const int i0 = std::max(0, (int)std::floor((x0 * 0.5 + 0.5) * w)), i1 = std::min(w - 1, (int)std::floor((x1 * 0.5 + 0.5) * w));
        const int j0 = std::max(0, (int)std::floor((y0 * 0.5 + 0.5) * h)), j1 = std::min(h - 1, (int)std::floor((y1 * 0.5 + 0.5) * h));
        if (i1 - i0 >= kMaxSpan || j1 - j0 >= kMaxSpan) return false;
        float m = 0.0f;
        for (int j = j0; j <= j1; ++j) for (int i = i0; i <= i1; ++i) m = std::max(m, far[(size_t)j * w + i]);
        if (!std::isfinite(m)) return false;
        g_occlusionTested.fetch_add(1, std::memory_order_relaxed);
        const bool hit = fn > (double)m * (1.0 + kRelMargin) + kAbsMarginM;
        if (hit) g_occlusionCulled.fetch_add(1, std::memory_order_relaxed);
        return hit;
    }
};

struct ViewCull {
    glm::dvec3 camPos{ 0.0 };
    glm::dvec3 viewDir{ 0.0, 0.0, -1.0 };   ///< normalizado
    glm::dvec3 viewUp{ 0.0 };               ///< el arriba de la cámara (0 = desconocido)
    glm::dvec3 right{ 1.0, 0.0, 0.0 };      ///< base ortonormal de la cámara: viewDir × arriba
    glm::dvec3 up{ 0.0, 1.0, 0.0 };         ///< right × viewDir (el arriba de la pantalla)
    double fovYRad   = 0.7854;
    double aspect    = 16.0 / 9.0;          ///< ⚠️ el del FRAMEBUFFER, no `Camera::aspectRatio`
    double viewportH = 1080.0;
    double radPerPx  = 0.7854 / 1080.0;     ///< ángulo de un píxel (vertical)
    double tanV = 0.4142, tanH = 0.7364;    ///< tangentes del medio campo vertical / horizontal
    double coneHalf  = 0.0;                 ///< semiángulo del cono que envuelve el frustum
    bool   cone      = true;                ///< false = sin recorte de frustum (solo horizonte)
    const OcclusionMap* occ = nullptr;      ///< lo que tapa la escena (un frame dibujado antes); null = no se sabe
    /// ¿La esfera queda tapada por lo dibujado (`OcclusionMap`)? Sin mapa, no.
    bool sphereOccluded(const glm::dvec3& center, double radius) const { return occ && occ->sphereOccluded(center, radius); }

    static ViewCull make(const glm::dvec3& camPos, const glm::dvec3& viewDir, double fovYRad, double aspect,
                         double viewportH, const glm::dvec3& viewUp = glm::dvec3(0.0)) {
        ViewCull v;
        v.camPos = camPos;
        const double l = glm::length(viewDir);
        v.viewDir = l > 0.0 ? viewDir / l : glm::dvec3(0.0, 0.0, -1.0);
        v.viewUp = viewUp;
        v.fovYRad = fovYRad; v.aspect = aspect; v.viewportH = std::max(viewportH, 1.0);
        v.radPerPx = fovYRad / v.viewportH;
        v.tanV = std::tan(fovYRad * 0.5); v.tanH = v.tanV * std::max(aspect, 1e-6);
        v.coneHalf = Terrain::nodeFrustumConeHalfAngle(fovYRad, aspect);
        // La base de la pantalla: con el arriba de la cámara si lo hay; si no (o paralelo a la vista),
        // uno cualquiera perpendicular. Solo cambia la pirámide, no el cono.
        glm::dvec3 u = viewUp;
        if (glm::length(glm::cross(v.viewDir, u)) < 1e-9) u = std::abs(v.viewDir.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
        v.right = glm::normalize(glm::cross(v.viewDir, u));
        v.up = glm::cross(v.right, v.viewDir);
        return v;
    }

    /// Focal en píxeles (proyección de verdad, con la tangente): px = tamaño·focal/profundidad.
    double focalPx() const { return 0.5 * viewportH / std::max(tanV, 1e-6); }
    /// Píxeles que ocupa algo de `sizeM` metros a `distM` metros.
    double px(double sizeM, double distM) const { return sizeM / (std::max(distM, 1e-6) * radPerPx); }

    /// ¿Está la esfera (centro, radio) ENTERA fuera del cono de visión? Conservador: nunca descarta
    /// algo que asome. La MISMA cuenta que `Terrain::nodeOutsideFrustum`. Para nodos grandes del
    /// quadtree; para objetos, `sphereOutsideFrustum` (la pirámide, más ajustada en las esquinas).
    bool sphereOutside(const glm::dvec3& center, double radius) const {
        if (!cone) return false;
        return Terrain::sphereOutsideCone(camPos, viewDir, coneHalf, center, radius);
    }

    // ── LA PIRÁMIDE DE LA VISTA: los 4 planos laterales por el ojo + detrás de la cámara ─────────────
    // Normales HACIA DENTRO y NORMALIZADAS: la distancia de un punto al plano es dot(p, n) con p relativo
    // al ojo, y una esfera está fuera si para algún plano dot(p, n) < −r. ⚠️ Sin normalizar
    // (|x| > f·tanH + r, lo que hacían los props) se descartan esferas que aún asoman por el borde: la
    // distancia de verdad es (|x| − f·tanH)/√(1 + tanH²). Plano i: 0 izquierda · 1 derecha · 2 abajo · 3 arriba.
    /// Los 4 planos (xyz = normal hacia dentro, w = 0: pasan por el ojo), relativos al ojo, para la GPU
    /// (`lib/view_cull.glsl`) o un bucle en float.
    void sidePlanes(glm::vec4 out[4]) const {
        out[0] = glm::vec4(glm::vec3(glm::normalize(viewDir * tanH + right)), 0.0f);
        out[1] = glm::vec4(glm::vec3(glm::normalize(viewDir * tanH - right)), 0.0f);
        out[2] = glm::vec4(glm::vec3(glm::normalize(viewDir * tanV + up)), 0.0f);
        out[3] = glm::vec4(glm::vec3(glm::normalize(viewDir * tanV - up)), 0.0f);
    }
    /// La pirámide en float, relativa al ojo, para los bucles calientes (miles de instancias por frame).
    /// Tres proyecciones (adelante, derecha, arriba) como hacían los props, pero con el radio escalado
    /// por √(1 + tan²): es la MISMA cuenta que los 4 planos normalizados, sin normalizar nada en el bucle.
    struct Pyramid {
        glm::vec3 fwd{ 0.0f, 0.0f, -1.0f }, right{ 1.0f, 0.0f, 0.0f }, up{ 0.0f, 1.0f, 0.0f };
        float tanH = 1.0f, tanV = 1.0f, kH = 1.41421356f, kV = 1.41421356f;
        /// ¿La esfera (centro relativo al ojo, radio) está ENTERA fuera? Conservador.
        bool outside(const glm::vec3& rel, float radius) const {
            const float f = glm::dot(rel, fwd);
            if (f < -radius) return true;   // detrás de la cámara
            if (std::abs(glm::dot(rel, right)) > f * tanH + radius * kH) return true;
            if (std::abs(glm::dot(rel, up))    > f * tanV + radius * kV) return true;
            return false;
        }
    };
    Pyramid pyramid() const {
        Pyramid p;
        p.fwd = glm::vec3(viewDir); p.right = glm::vec3(right); p.up = glm::vec3(up);
        p.tanH = (float)tanH; p.tanV = (float)tanV;
        p.kH = (float)std::sqrt(1.0 + tanH * tanH); p.kV = (float)std::sqrt(1.0 + tanV * tanV);
        return p;
    }
    /// ¿La esfera (centro en el mundo, radio) está ENTERA fuera de la pirámide de la vista? (double)
    bool sphereOutsideFrustum(const glm::dvec3& center, double radius) const {
        if (!cone) return false;
        const glm::dvec3 rel = center - camPos;
        if (glm::dot(rel, viewDir) < -radius) return true;
        const glm::dvec3 n[4] = { glm::normalize(viewDir * tanH + right), glm::normalize(viewDir * tanH - right),
                                  glm::normalize(viewDir * tanV + up),    glm::normalize(viewDir * tanV - up) };
        for (const auto& p : n) if (glm::dot(rel, p) < -radius) return true;
        return false;
    }

    // ── FACING AWAY (a cluster's normal cone, `Renderer/MeshClusters.h`) ─────────────────────────────
    /// Are ALL the faces of a cluster back-facing from this eye? Cone in world space (apex, unit axis, cutoff from
    /// meshoptimizer); cutoff ≥ 1 = no usable cone, never. Exact for a perspective eye: no margin needed.
    bool coneBackfacing(const glm::dvec3& apex, const glm::dvec3& axis, double cutoff) const {
        if (cutoff >= 1.0) return false;
        const glm::dvec3 d = apex - camPos;
        const double l = glm::length(d);
        return l > 0.0 && glm::dot(d / l, axis) >= cutoff;
    }

    // ── DETRÁS DEL PLANETA (oclusión por el horizonte) ──────────────────────────────────────────────
    /// ¿La esfera (centro, radio) queda ENTERA tapada por un planeta liso de radio `planetR` (sin
    /// relieve: el relieve lo pone quien sepa cuánto sube)? Conservador: su punto más alto (centro +
    /// radio hacia fuera) tiene que estar bajo el horizonte, con el radio angular de la esfera de margen.
    /// Cámara dentro del planeta: no se recorta.
    bool sphereBelowHorizon(const glm::dvec3& center, double radius, const glm::dvec3& planetCenter, double planetR) const {
        const glm::dvec3 rc = camPos - planetCenter, ro = center - planetCenter;
        const double D = glm::length(rc), d = glm::length(ro);
        if (D <= planetR || d <= radius) return false;
        const double h = std::max(d + radius - planetR, 0.0);
        // Ángulo de horizonte total: acos(R/D) + acos(R/(R+h)), y el radio angular de la esfera vista
        // desde el centro del planeta. Fuera si el ángulo entre cámara y objeto lo pasa.
        const double horizon = std::acos(std::min(planetR / D, 1.0)) + std::acos(std::min(planetR / (planetR + h), 1.0));
        const double ang = std::acos(glm::clamp(glm::dot(rc / D, ro / d), -1.0, 1.0));
        return ang - std::asin(std::min(radius / d, 1.0)) > horizon;
    }

    /// Por qué no se ve un nodo del quadtree del planeta (terreno o agua: la misma numeración).
    enum class Hidden { No, Horizon, Frustum };
    /// `maxElevM` = lo más alto que tiene encima de la esfera (decide hasta dónde asoma por el
    /// horizonte); `boundM` = cuánto se sale de la esfera hacia arriba o abajo (infla la envolvente).
    Hidden node(const Terrain::NodeId& n, double planetRadiusM, const glm::dvec3& planetCenter,
                double maxElevM, double boundM) const {
        if (Terrain::nodeBelowHorizon(n, planetRadiusM, camPos, planetCenter, maxElevM)) return Hidden::Horizon;
        if (cone && Terrain::nodeOutsideFrustum(n, planetRadiusM, camPos, planetCenter, viewDir, coneHalf, boundM))
            return Hidden::Frustum;
        return Hidden::No;
    }
};

} // namespace Haruka::World
