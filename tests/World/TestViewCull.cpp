// ================================================================================================
// EL RECORTE ÚNICO (World/ViewCull.h): lo que todos los sistemas preguntan "¿esto se ve?".
//
// Lo que este banco fija
// ----------------------
//  1. LA PIRÁMIDE EN FLOAT (`Pyramid`, la de los bucles calientes) dice lo mismo que los 4 planos
//     normalizados (`sidePlanes`, los de la GPU) y que la versión en double.
//  2. NUNCA QUITA ALGO QUE SE VE: ninguna esfera descartada tiene un punto dentro de la imagen.
//     CONTRAPRUEBA: la cuenta vieja de los props (|x| > f·tanH + r, sin normalizar) sí las quitaba.
//  3. EL HORIZONTE DEL PLANETA: ninguna esfera dada por tapada tiene un punto que se vea desde la
//     cámara sin cruzar el planeta; y tapa de verdad (no devuelve siempre "se ve").
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/ViewCull.h"

#include <cmath>
#include <cstdio>
#include <random>

namespace {
using Haruka::World::ViewCull;

ViewCull makeView() {
    // Cámara cualquiera, torcida, 16:9, 60°.
    const glm::dvec3 dir = glm::normalize(glm::dvec3(0.3, -0.2, -1.0));
    return ViewCull::make(glm::dvec3(10.0, 5.0, -3.0), dir, glm::radians(60.0), 16.0 / 9.0, 1080.0, glm::dvec3(0.1, 1.0, 0.0));
}

/// ¿El punto (relativo al ojo) cae dentro de la imagen?
bool inImage(const ViewCull& v, const glm::dvec3& rel) {
    const double f = glm::dot(rel, v.viewDir);
    if (f <= 1e-9) return false;
    return std::abs(glm::dot(rel, v.right)) <= f * v.tanH && std::abs(glm::dot(rel, v.up)) <= f * v.tanV;
}

/// Puntos sobre la esfera (y su centro), para buscar alguno que se vea.
template <class Fn> bool anyPoint(const glm::dvec3& c, double r, Fn&& seen) {
    if (seen(c)) return true;
    const int n = 400;
    for (int i = 0; i < n; ++i) {   // espiral de Fibonacci
        const double z = 1.0 - 2.0 * (i + 0.5) / n, rr = std::sqrt(1.0 - z * z), a = 2.39996323 * i;
        if (seen(c + r * glm::dvec3(rr * std::cos(a), rr * std::sin(a), z))) return true;
    }
    return false;
}
}

void test_view_cull_pyramid() {
    beginTest("view_cull_pyramid");
    const ViewCull v = makeView();
    const ViewCull::Pyramid pyr = v.pyramid();
    glm::vec4 planes[4];
    v.sidePlanes(planes);
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> U(-60.0, 60.0), Rr(0.1, 8.0);
    int differ = 0, outs = 0, falseCull = 0, falseCullOld = 0;
    const int N = 200000;
    for (int i = 0; i < N; ++i) {
        const glm::dvec3 rel(U(rng), U(rng), U(rng));
        const double r = Rr(rng);
        const bool outF = pyr.outside(glm::vec3(rel), (float)r);
        bool outP = glm::dot(glm::vec3(rel), pyr.fwd) < -(float)r;
        for (int p = 0; p < 4; ++p) outP |= glm::dot(glm::vec3(rel), glm::vec3(planes[p])) < -(float)r;
        const bool outD = v.sphereOutsideFrustum(v.camPos + rel, r);
        // Solo pueden discrepar en el filo (redondeo de float): a menos de 1e-4 m del plano.
        if (outF != outP || outF != outD) {
            bool edge = std::abs(glm::dot(rel, v.viewDir) + r) < 1e-3;
            for (int p = 0; p < 4; ++p) edge |= std::abs(glm::dot(rel, glm::dvec3(glm::vec3(planes[p]))) + r) < 1e-3;
            if (!edge) ++differ;
        }
        outs += outF;
        const auto seen = [&](const glm::dvec3& q) { return inImage(v, q); };
        if (outF && anyPoint(rel, r * 0.999, seen)) ++falseCull;
        // La cuenta VIEJA de los props: |x| > f·tanH + r (sin el √(1 + tan²)).
        const double f = glm::dot(rel, v.viewDir);
        const bool outOld = f < -r || std::abs(glm::dot(rel, v.right)) > f * v.tanH + r || std::abs(glm::dot(rel, v.up)) > f * v.tanV + r;
        if (outOld && anyPoint(rel, r * 0.999, seen)) ++falseCullOld;
    }
    std::printf("    %d esferas · %d fuera · discrepan (lejos del filo) %d · quitadas viéndose: nueva %d, vieja de los props %d\n",
                N, outs, differ, falseCull, falseCullOld);
    CHECK(differ == 0, "la piramide en float == los 4 planos normalizados == la de double");
    CHECK(outs > N / 4, "y recorta de verdad");
    CHECK(falseCull == 0, "nunca quita una esfera que asoma en la imagen");
    CHECK(falseCullOld > 0, "CONTRAPRUEBA: la cuenta vieja de los props si las quitaba");
}

void test_view_cull_horizon() {
    beginTest("view_cull_horizon");
    // Planeta de 1000 km; cámara a 2 km de altura mirando al horizonte.
    const double R = 1.0e6;
    const glm::dvec3 pc(0.0);
    const glm::dvec3 cam(0.0, R + 2000.0, 0.0);
    const ViewCull v = ViewCull::make(cam, glm::dvec3(1.0, 0.0, 0.0), glm::radians(60.0), 16.0 / 9.0, 1080.0, glm::dvec3(0, 1, 0));
    // ¿Se ve q desde la cámara? El segmento no entra en la esfera del planeta.
    auto visible = [&](const glm::dvec3& q) {
        const glm::dvec3 d = q - cam;
        const double L = glm::length(d);
        const glm::dvec3 u = d / L;
        const double b = glm::dot(cam - pc, u), c = glm::dot(cam - pc, cam - pc) - R * R;
        const double disc = b * b - c;
        if (disc <= 0.0) return true;
        const double t0 = -b - std::sqrt(disc);
        return !(t0 > 0.0 && t0 < L);
    };
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> ang(0.0, 0.25), az(0.0, 6.283185307), hh(-500.0, 3000.0), rr(1.0, 400.0);
    int hidden = 0, falseHide = 0;
    const int N = 20000;
    for (int i = 0; i < N; ++i) {
        const double a = ang(rng), b = az(rng);
        const glm::dvec3 dir(std::sin(a) * std::cos(b), std::cos(a), std::sin(a) * std::sin(b));
        const double r = rr(rng);
        const glm::dvec3 c = pc + dir * (R + std::max(hh(rng), r - 500.0));
        if (!v.sphereBelowHorizon(c, r, pc, R)) continue;
        ++hidden;
        if (anyPoint(c, r * 0.999, [&](const glm::dvec3& q) { return glm::length(q - pc) >= R && visible(q); })) ++falseHide;
    }
    std::printf("    %d esferas · %d tapadas por el planeta · tapadas viéndose %d\n", N, hidden, falseHide);
    CHECK(hidden > N / 4, "el horizonte tapa de verdad");
    CHECK(falseHide == 0, "y nunca tapa algo que se ve");
}

void test_view_cull_occlusion() {
    beginTest("view_cull_occlusion");
    // LA OCLUSIÓN POR LO DIBUJADO (`OcclusionMap`, Hi-Z, 15-11): un MURO a 60 m de distancia plana que tapa un
    // rectángulo de la pantalla; el resto, cielo. El mapa se llena como lo haría la GPU (por casilla, lo más lejano:
    // una casilla con algo de cielo es cielo). Lo que fija: (1) NUNCA da por tapada una esfera con un punto que se vea
    // (en la imagen y fuera del muro, o por delante de él); (2) tapa de verdad lo que queda detrás del muro;
    // (3) CONTRAPRUEBA: lo que está delante del muro nunca sale tapado.
    using Haruka::World::OcclusionMap;
    const ViewCull v = makeView();
    const double D = 60.0, wx0 = -0.5, wx1 = 0.3, wy0 = -0.6, wy1 = 0.4;   // el muro en la pantalla (ndc de la vista)
    OcclusionMap m;
    m.w = 120; m.h = 68;
    m.camPos = v.camPos; m.viewDir = v.viewDir; m.right = v.right; m.up = v.up; m.tanH = v.tanH; m.tanV = v.tanV;
    m.far.assign((size_t)m.w * m.h, 3.0e38f);
    for (int j = 0; j < m.h; ++j) for (int i = 0; i < m.w; ++i) {
        const double x0 = -1.0 + 2.0 * i / m.w, x1 = -1.0 + 2.0 * (i + 1) / m.w, y0 = -1.0 + 2.0 * j / m.h, y1 = -1.0 + 2.0 * (j + 1) / m.h;
        if (x0 >= wx0 && x1 <= wx1 && y0 >= wy0 && y1 <= wy1) m.far[(size_t)j * m.w + i] = (float)D;
    }
    auto ndcOf = [&](const glm::dvec3& rel, double& nx, double& ny, double& f) {
        f = glm::dot(rel, v.viewDir); nx = glm::dot(rel, v.right) / (f * v.tanH); ny = glm::dot(rel, v.up) / (f * v.tanV);
    };
    auto visible = [&](const glm::dvec3& q) {
        const glm::dvec3 rel = q - v.camPos;
        if (!inImage(v, rel)) return false;
        double nx, ny, f; ndcOf(rel, nx, ny, f);
        const bool behindWall = nx >= wx0 && nx <= wx1 && ny >= wy0 && ny <= wy1 && f > D;
        return !behindWall;
    };
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> sx(-1.0, 1.0), sd(5.0, 400.0), sr(0.1, 30.0);
    int occluded = 0, falseOcc = 0, frontOcc = 0, behindCentre = 0;
    const int N = 20000;
    for (int i = 0; i < N; ++i) {
        const double nx = sx(rng), ny = sx(rng), f = sd(rng), r = sr(rng);
        const glm::dvec3 c = v.camPos + v.viewDir * f + v.right * (nx * f * v.tanH) + v.up * (ny * f * v.tanV);
        const bool centreBehind = nx > wx0 && nx < wx1 && ny > wy0 && ny < wy1 && f - r > D;
        behindCentre += centreBehind;
        if (!m.sphereOccluded(c, r)) continue;
        ++occluded;
        if (f + r < D) ++frontOcc;
        if (anyPoint(c, r * 0.999, visible)) ++falseOcc;
    }
    std::printf("    %d esferas · %d con el centro detras del muro · %d tapadas · tapadas viendose %d · tapadas por delante %d\n",
                N, behindCentre, occluded, falseOcc, frontOcc);
    CHECK(falseOcc == 0, "nunca da por tapado algo que se ve");
    CHECK(occluded > behindCentre / 3, "tapa de verdad lo que hay detras del muro");
    CHECK(frontOcc == 0, "CONTRAPRUEBA: lo de delante del muro nunca sale tapado");
    // Sin mapa (o vacío) no tapa nada.
    OcclusionMap empty;
    CHECK(!empty.sphereOccluded(v.camPos + v.viewDir * 200.0, 1.0), "sin mapa no tapa");
}

HARUKA_REGISTER_TESTS(
    { "view_cull_pyramid", test_view_cull_pyramid },
    { "view_cull_horizon", test_view_cull_horizon },
    { "view_cull_occlusion", test_view_cull_occlusion });
