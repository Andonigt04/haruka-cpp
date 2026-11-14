#pragma once
/**
 * @file ViewCull.h
 * @brief LO QUE SE VE ESTE FRAME, en UN sitio: la cámara, el cono que envuelve el frustum, los
 *        radianes por píxel y los recortes (cono, horizonte del planeta). Se hace una vez por frame en
 *        `ApplicationRender` y todos los que deciden "¿esto se ve? ¿a cuántos píxeles?" lo leen de aquí.
 *
 * Andoni, 2026-10-23: *"el cull no debería de ser un sitio y que los demás utilicen ese culling?"*.
 * Hasta hoy cada sistema se montaba el suyo con sus cuentas: el terreno (horizonte + cono), los props
 * (esfera contra 4 planos), la hierba y las cáscaras (sus planos), el vox (6 planos), las luces... y el
 * agua de columnas NINGUNO (partía igual lo que había detrás de la cámara que lo de delante). Dos
 * recortes con cuentas distintas no pueden estar de acuerdo, y ya costó un fallo: el aspecto salía de
 * `Camera::aspectRatio` en un sitio y del framebuffer en otro, y el cono cortaba las esquinas.
 *
 * Los recortes por NODO del quadtree (terreno y agua comparten numeración: cara, nivel, x, y) son los
 * de `Terrain/TerrainNode.h` (`nodeBelowHorizon`, `nodeOutsideFrustum`), con los datos de aquí.
 *
 * QUIÉN LO USA (2026-10-25, todo migrado): terreno y agua de columnas (`node`), props y brotes de
 * hierba (`Pyramid` + px, `PropSystemBase::makeCull`), cubierta de hierba y racimos de nubes en la GPU
 * (`sidePlanes` → `lib/view_cull.glsl`, `GroundScatter`/`ShellScatter`), vox (`Pyramid`, guardada por
 * `TerrestrialPlanet::prepare`) y objetos de escena (`sphereOutsideFrustum` + `sphereBelowHorizon` +
 * px, `ScenePass`; antes por anillos de distancia). Las luces (`FrameLights`) no recortan nada.
 * ⚠️ OCLUSIÓN: solo la del planeta liso (el horizonte). Lo que tapa una montaña NO se recorta: haría
 * falta una pirámide de profundidad (Hi-Z) del frame anterior, que consultarían todos desde aquí.
 *
 * Todo en double y sin GL: lo pueden usar los tests y el servidor igual.
 */
#include <cmath>
#include <glm/glm.hpp>

#include "Haruka/World/Terrain/TerrainNode.h"

namespace Haruka::World {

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
