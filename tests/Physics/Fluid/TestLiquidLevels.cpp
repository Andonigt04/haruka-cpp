// ================================================================================================
// EL AGUA FINA EN TODAS PARTES (20-11, opción b) — las REGLAS, en la CPU (sin GPU):
//   · `liquid_levels_criterion`: la celda que pide cada sitio por física (`LiquidLevels::neededDx`);
//   · `liquid_levels_plan`: la disposición de los niveles (anidados con margen, alineados, ≤ 4 hijos, presupuesto);
//   · `liquid_levels_time`: el paso de cada nivel y el subciclado (potencias de 2, sin pasar de lo que admite);
//   · `liquid_levels_budget`: el presupuesto en lazo cerrado converge;
//   · `liquid_levels_curvature`: la caída del planeta y su aproximación r²/2R (la del dibujo);
//   · `tide_accel`: la fuerza de marea es g·∇ de la cota de marea (equilibrio = `oceanTideAt`);
//   · `subcell_sea_complement`: lo que un nivel resuelve más su parte sub-celda = el mar entero, sin hueco ni doble cuenta,
//     determinista y con las mismas olas compartidas entre niveles.
// Escritos el 20-11 SIN CORRERLOS (Andoni: "solo compila y después mira").
// ================================================================================================
#include <chrono>
#include <limits>
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <vector>

#include "Haruka/Core/Modules.h"
#include "Haruka/Physics/Fluid/LiquidLevels.h"
#include "Haruka/Physics/Fluid/SubcellSea.h"
#include "Haruka/World/Water/SeaState.h"

using Haruka::Physics::Fluid::LiquidLevels;
using Haruka::Physics::Fluid::SubcellSea;
using Haruka::Physics::Fluid::SpectralGrid;

namespace {
constexpr double kPi = 3.14159265358979323846;
bool near(double a, double b, double rel) { return std::abs(a - b) <= rel * std::max(std::abs(b), 1e-12); }
}

void test_liquid_levels_criterion() {
    beginTest("liquid_levels_criterion");
    const double fin = 0.12;
    LiquidLevels::Local calm;
    CHECK(std::isinf(LiquidLevels::neededDx(calm, fin)), "en calma no pide nada (la raiz basta)");
    // Mar de fondo lineal (a 0,5 m, λ 100 m, hondo): ka 0,03 → sin armónicos; λ/20 = 5 m, sin regla de amplitud.
    LiquidLevels::Local swell; swell.amp = 0.5; swell.lambda = 100.0;
    CHECK(near(LiquidLevels::neededDx(swell, fin), 5.0, 1e-9), "mar de fondo lineal: lambda/20 (5 m)");
    // La ola de `ApicFluidNested` (a 0,1, λ 13, h 1,3): el fondo manda (h/6 = 0,217 m): 0,24 no basta, 0,12 sí (lo medido).
    LiquidLevels::Local shoal; shoal.amp = 0.1; shoal.lambda = 13.0; shoal.depth = 1.3;
    const double dShoal = LiquidLevels::neededDx(shoal, fin);
    std::printf("    ola asomerando (a 0,1, lambda 13, h 1,3): %.3f m\n", dShoal);
    CHECK(dShoal < 0.24 && dShoal >= 0.12, "la ola asomerada pide menos de 0,24 m (medido: 0,24 desfasaba H2/H3)");
    // Empinada (ka 0,3): armónicos hasta el 3.º → λ/3/20.
    LiquidLevels::Local steep; steep.amp = 0.3 * 10.0 / (2.0 * kPi); steep.lambda = 10.0;
    CHECK(near(LiquidLevels::neededDx(steep, fin), 10.0 / 3.0 / 20.0, 1e-9), "ola empinada: resolver su 3.er armonico");
    LiquidLevels::Local br = shoal; br.breaking = true;
    CHECK(LiquidLevels::neededDx(br, fin) == fin, "la rotura pide la celda mas fina");
    LiquidLevels::Local body; body.bodyRadius = 0.8;
    CHECK(near(LiquidLevels::neededDx(body, fin), 0.2, 1e-9), "un cuerpo de r 0,8 m pide celdas de 0,2 m");
    CHECK(LiquidLevels::resolves(0.5, 100.0, 4.0) && !LiquidLevels::resolves(0.5, 100.0, 8.0), "resolves: 4 m si, 8 m no (lambda 100)");
}

void test_liquid_levels_plan() {
    beginTest("liquid_levels_plan");
    const LiquidLevels::Rect root{ 0.0, 0.0, 256.0, 256.0 };
    const double dxRoot = 8.0; const int levels = 4, band = 4;
    std::vector<LiquidLevels::Need> one{ { glm::dvec2(128.0, 128.0), 5.0, 1.0, 1 } };
    const auto p = LiquidLevels::plan(one, root, dxRoot, levels, band, 16, 100000000L);
    std::printf("    una peticion de 1 m: %zu niveles\n", p.size());
    CHECK(p.size() == 4, "una peticion de 1 m con raiz de 8 m: niveles de 4, 2 y 1 m");
    bool nested = true, aligned = true, inside = true;
    for (size_t L = 1; L < p.size(); ++L) {
        const double dxP = dxRoot / std::pow(2.0, (double)L - 1);
        for (const auto& r : p[L]) {
            bool hasParent = false;
            for (const auto& pr : p[L - 1]) {
                const double m = (band + 1) * dxP - 1e-6;
                if (r.x0 >= pr.x0 + m && r.x1 <= pr.x1 - m && r.z0 >= pr.z0 + m && r.z1 <= pr.z1 - m) hasParent = true;
            }
            nested = nested && hasParent;
            for (double v : { r.x0, r.x1, r.z0, r.z1 }) if (std::abs(v / dxP - std::round(v / dxP)) > 1e-6) aligned = false;
            if (!(r.x0 < 128.0 && r.x1 > 128.0 && r.z0 < 128.0 && r.z1 > 128.0)) inside = false;
        }
    }
    CHECK(nested, "cada nivel dentro de su padre con la banda de margen");
    CHECK(aligned, "alineado con la rejilla del padre");
    CHECK(inside, "y cubre lo que se pidio");
    // Muchas peticiones separadas: como mucho 4 hijos por padre.
    std::vector<LiquidLevels::Need> many;
    for (int a = 0; a < 6; ++a) for (int b = 0; b < 6; ++b) many.push_back({ glm::dvec2(40.0 + a * 35.0, 40.0 + b * 35.0), 2.0, 4.0, 1 });
    const auto q = LiquidLevels::plan(many, root, dxRoot, 2, band, 16, 100000000L);
    CHECK(q.size() == 2 && !q[1].empty() && (int)q[1].size() <= LiquidLevels::kMaxChildren, "36 peticiones: como mucho 4 hijos");
    // El presupuesto: con pocas celdas, la de menos prioridad se cae primero.
    // Dentro de los márgenes de banda de los tres niveles (~70 m del borde de la raíz).
    std::vector<LiquidLevels::Need> two{ { glm::dvec2(90.0, 90.0), 4.0, 1.0, 5 }, { glm::dvec2(170.0, 170.0), 4.0, 1.0, 1 } };
    const long rootCells = 32L * 32L * 16L;
    const auto fullP = LiquidLevels::plan(two, root, dxRoot, levels, band, 16, 1000000000L);
    long need1 = 0;
    { const auto o = LiquidLevels::plan({ two[0] }, root, dxRoot, levels, band, 16, 1000000000L);
      need1 = LiquidLevels::planCells(o, dxRoot, 16); }   // (con los pasos: cada nivel da 2^L por paso de la raíz)
    const auto cut = LiquidLevels::plan(two, root, dxRoot, levels, band, 16, need1);
    bool keptHigh = false, droppedLow = true;
    for (const auto& r : cut.back()) { if (r.x0 < 90.0 && r.x1 > 90.0) keptHigh = true; if (r.x0 < 170.0 && r.x1 > 170.0) droppedLow = false; }
    CHECK(fullP.size() == 4 && need1 > rootCells, "(las dos caben sin tope)");
    CHECK(keptHigh && droppedLow, "sin presupuesto para las dos, se queda la de mas prioridad");
}

// THE COST OF PLANNING: with the game's requests (10.2 km root, 11 depths; ~200 sea-state requests over
// the coast, ~40 of the water's own and the body's), trying "ask for double" steps one by one is far too
// slow. Expected: the SAME result as one by one (the reference below) in under 5 ms. Notes: docs/history/2026-11-28-engine-test-notes.md
void test_liquid_levels_plan_cost() {
    beginTest("liquid_levels_plan_cost");
    const double dxRoot = 122.88, half = 5099.52; const int levels = 11, band = 4, ny = 32;
    const LiquidLevels::Rect root{ -half, -half, half, half };
    std::vector<LiquidLevels::Need> needs;
    const double step = 2.0 * half / 24.0;
    for (int b = 0; b < 24; ++b) for (int a = 0; a < 24; ++a) {   // el estado del mar: solo en la franja de costa (x > 0), 6,6 m
        const double xs = -half + (a + 0.5) * step, zs = -half + (b + 0.5) * step;
        if (xs < 0.0 || ((a * 7 + b * 3) % 5) == 0) continue;
        needs.push_back({ glm::dvec2(xs, zs), 0.75 * step, 6.6 - 0.05 * ((a + b) % 7), 1 });
    }
    const double wants[] = { 30.72, 15.36, 1.92, 0.96, 0.48, 0.12 };
    for (int q = 0; q < 42; ++q) needs.push_back({ glm::dvec2(300.0 * std::sin(q * 1.7), 300.0 * std::cos(q * 2.3)), 0.75 * 4 * wants[q % 6] * 2.0, wants[q % 6], 3 });
    needs.push_back({ glm::dvec2(3.0, -2.0), 3.6, 0.12, 5 });   // el cuerpo del jugador
    double w[12] = { 0.20, 2.66, 3.06, 3.16, 3.22, 3.30, 3.21, 3.19, 1.82, 1.82, 1.82, 1.82 };
    // La referencia: los pasos UNO A UNO (lo de antes del 27-11).
    auto reference = [&](long maxCells) {
        std::vector<LiquidLevels::Need> nd = needs;
        std::stable_sort(nd.begin(), nd.end(), [](const LiquidLevels::Need& a, const LiquidLevels::Need& b) { return a.priority > b.priority; });
        for (;;) {
            const auto lay = LiquidLevels::plan(nd, root, dxRoot, levels, band, ny, std::numeric_limits<long>::max(), w);
            if (LiquidLevels::planCells(lay, dxRoot, ny, w) <= maxCells || nd.empty()) return lay;
            nd.back().wantDx *= 2.0;
            if (nd.back().wantDx >= dxRoot * (1.0 - 1e-9)) nd.pop_back();
        }
    };
    auto same = [](const std::vector<std::vector<LiquidLevels::Rect>>& a, const std::vector<std::vector<LiquidLevels::Rect>>& b) {
        if (a.size() != b.size()) return false;
        for (size_t L = 0; L < a.size(); ++L) {
            if (a[L].size() != b[L].size()) return false;
            for (size_t i = 0; i < a[L].size(); ++i)
                if (a[L][i].x0 != b[L][i].x0 || a[L][i].z0 != b[L][i].z0 || a[L][i].x1 != b[L][i].x1 || a[L][i].z1 != b[L][i].z1) return false;
        }
        return true;
    };
    int equal = 0, cases = 0; double worstMs = 0.0; bool fitsAll = true, bodyKept = true;
    for (double scale : { 0.02, 0.1, 0.3, 1.0, 3.0 }) {
        const long maxCells = (long)(14137965.0 * scale);
        const auto t0 = std::chrono::steady_clock::now();
        const auto got = LiquidLevels::plan(needs, root, dxRoot, levels, band, ny, maxCells, w);
        worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        const auto ref = reference(maxCells);
        ++cases; if (same(got, ref)) ++equal;
        if (LiquidLevels::planCells(got, dxRoot, ny, w) > maxCells && got.size() > 1) fitsAll = false;
        {   // la del cuerpo (prioridad 5) se queda con lo más fino que quepa: el nivel más hondo la cubre
            bool in = false;
            for (const auto& r : got.back()) if (r.x0 < 3.0 && r.x1 > 3.0 && r.z0 < -2.0 && r.z1 > -2.0) in = true;
            if (got.size() > 1 && !in) bodyKept = false;
        }
        std::printf("    presupuesto x%.2f: %zu niveles, %ld de %ld celdas\n", scale, got.size(), LiquidLevels::planCells(got, dxRoot, ny, w), maxCells);
    }
    std::printf("    %zu peticiones · el peor plan %.2f ms · igual a probar paso a paso en %d de %d\n", needs.size(), worstMs, equal, cases);
    CHECK(equal == cases, "la misma disposicion que probar los pasos uno a uno");
    CHECK(fitsAll, "y cabe en el presupuesto");
    CHECK(bodyKept, "la de mas prioridad (el cuerpo) se queda con el nivel mas hondo");
    CHECK(worstMs < 5.0, "planificar con las peticiones del juego, en menos de 5 ms");
}

void test_liquid_levels_time() {
    beginTest("liquid_levels_time");
    const double g = 9.81;
    double prev = 0.0; bool mono = true;
    for (double dx : { 0.12, 0.24, 0.48, 1.0, 2.0, 8.0 }) { const double d = LiquidLevels::allowedDt(dx, g, 3.0); if (d <= prev) mono = false; prev = d; }
    CHECK(mono, "una celda mayor admite un paso mayor");
    CHECK(LiquidLevels::allowedDt(0.12, g, 3.0) <= 0.02 + 1e-12, "a 0,12 m, como mucho 0,02 s (CFL de 3 m/s)");
    // THE INTEGRATED LEVEL: the long wave of its deepest depth with 2D Courant (forward-backward on a C grid: c·dt/dx ≤ 1/√2), and never
    // que el 3D. El caso del fallo: nieto de 0,5 m sobre 4,1 m de fondo — con el paso del 3D (0,0637 s) iba a 0,97 y la cota llegaba a ±10 m.
    {
        bool okI = true;
        for (double dx : { 0.25, 0.5, 2.0, 122.88 }) for (double h : { 0.0, 2.3, 4.1, 10.0, 1000.0 }) {
            const double d = LiquidLevels::allowedDtIntegrated(dx, g, 3.0, h);
            if (d > LiquidLevels::allowedDt(dx, g, 3.0) + 1e-12 || (3.0 + std::sqrt(g * h)) * d / dx > 1.0 / std::sqrt(2.0)) okI = false;
        }
        CHECK(okI, "integrado: Courant de la onda larga bajo 1/raiz(2) y nunca mas que el 3D");
        CHECK((3.0 + std::sqrt(g * 4.1)) * 0.0637 / 0.5 > 0.9 && LiquidLevels::allowedDtIntegrated(0.5, g, 3.0, 4.1) < 0.04,
              "integrado: 0,5 m sobre 4,1 m ya no va con el paso del 3D (0,064 s, Courant 0,97)");
    }
    bool ok = true;
    for (double dtP : { 0.25, 0.1, 0.0166 }) for (double allow : { 0.3, 0.05, 0.007, 0.004 }) {   // hasta 64 subpasos (su tope)
        const int r = LiquidLevels::timeRatio(dtP, allow);
        if ((r & (r - 1)) != 0 || dtP / r > allow * (1.0 + 1e-9) || (r > 1 && dtP / (r / 2) <= allow)) ok = false;
    }
    CHECK(ok, "el subciclado: la menor potencia de 2 que no pasa de lo que admite el hijo");
    CHECK(LiquidLevels::timeRatio(0.25, 1e-6) == 64, "como mucho 64 subpasos por paso del padre");
}

void test_liquid_levels_budget() {
    beginTest("liquid_levels_budget");
    // Un coste lineal en las celdas (ms = 12·escala) con 5 ms de presupuesto: converge a 5/12.
    double s = 1.0;
    for (int it = 0; it < 60; ++it) s = LiquidLevels::budgetStep(s, 12.0 * s, 5.0);
    std::printf("    escala tras 60 frames: %.3f (objetivo %.3f)\n", s, 5.0 / 12.0);
    CHECK(near(12.0 * s, 5.0, 0.05), "el coste llega al presupuesto (5 %)");
    CHECK(LiquidLevels::budgetStep(0.5, 100.0, 5.0) >= 0.5 * 0.8 - 1e-12, "no baja mas de un 20 % por frame (sin tirones)");
    CHECK(LiquidLevels::budgetStep(0.5, 0.0, 5.0) == 0.5, "sin medida, no cambia");
}

void test_liquid_levels_curvature() {
    beginTest("liquid_levels_curvature");
    const double R = 6371000.0;
    const double d10 = LiquidLevels::curvatureDrop(10000.0, R);
    std::printf("    a 10 km: cae %.3f m (r2/2R %.3f)\n", d10, 1e8 / (2.0 * R));
    CHECK(near(d10, 7.848, 0.001), "a 10 km la superficie cae ~7,85 m (lo que el dibujo baja)");
    CHECK(std::abs(d10 - 1e8 / (2.0 * R)) < 1e-4, "y r2/2R (la del vertex) se aparta menos de 0,1 mm");
    CHECK(LiquidLevels::curvatureDrop(0.0, R) == 0.0, "en el punto de tangencia, 0");
}

void test_tide_accel() {
    beginTest("tide_accel");
    using namespace Haruka::World::Water;
    const double R = 6371000.0, g = 9.81;
    const glm::dvec3 moon(384400000.0, 0.0, 0.0);
    const double gm = 4.9048695e12;
    // Bajo la Luna y a 90°, la marea es máxima/mínima: sin pendiente. A 45°, la mayor.
    const glm::dvec3 sub(1, 0, 0), side(0, 0, 1), mid = glm::normalize(glm::dvec3(1, 0, 1));
    const double aSub = glm::length(tideAccelAt(sub, R, &moon, &gm, 1, g)), aMid = glm::length(tideAccelAt(mid, R, &moon, &gm, 1, g));
    const double aSide = glm::length(tideAccelAt(side, R, &moon, &gm, 1, g));
    std::printf("    |a| bajo la Luna %.2e · a 45 grados %.2e · a 90 grados %.2e m/s2\n", aSub, aMid, aSide);
    // (`oceanTideAt` usa la distancia EXACTA a la Luna: además de P₂ lleva P₃, del orden R/d ≈ 1/60 — a 90° queda ~1,7 % de pendiente.)
    CHECK(aSub < 0.03 * aMid && aSide < 0.03 * aMid, "sin pendiente bajo la Luna y a 90 grados (salvo el termino P3, R/d)");
    // Equilibrio: a = g·∇h → la cota de marea entre dos puntos cercanos sube a·Δx/g.
    const glm::dvec3 a = tideAccelAt(mid, R, &moon, &gm, 1, g);
    const glm::dvec3 t = glm::normalize(a);
    const double dth = 2e-4;
    const double dh = oceanTideAt(glm::normalize(mid + t * dth), R, &moon, &gm, 1) - oceanTideAt(glm::normalize(mid - t * dth), R, &moon, &gm, 1);
    CHECK(near(dh, glm::length(a) / g * 2.0 * dth * R, 0.02), "la cota de marea sube a/g en la direccion de la fuerza (2 %)");
}

void test_subcell_sea_complement() {
    beginTest("subcell_sea_complement");
    SpectralGrid grid;
    std::vector<float> E((size_t)grid.bins(), 0.0f);
    // Un mar de prueba: pico en 0,1 Hz (λ ≈ 156 m), reparto cos² alrededor de 30°.
    for (int i = 0; i < grid.nf; ++i) for (int j = 0; j < grid.nd; ++j) {
        const double f = grid.freq(i), x = std::log(f / 0.1);
        const double dir = std::cos(0.5 * (grid.theta(j) - 30.0 * kPi / 180.0));
        E[(size_t)i * grid.nd + j] = (float)(2.0 * std::exp(-8.0 * x * x) * std::max(dir, 0.0) * std::max(dir, 0.0));
    }
    const double total = SubcellSea::spectrumVariance(grid, E.data(), SubcellSea::kMinLambdaM, 1e9, 0.0);
    bool ok = true;
    for (double dx : { 0.12, 0.5, 2.0, 8.0 }) {
        const double cut = SubcellSea::cutoffLambda(dx);
        const auto w = SubcellSea::build(grid, E.data(), cut, 0.0, 7u, 100000);
        const double sub = SubcellSea::variance(w), want = SubcellSea::spectrumVariance(grid, E.data(), SubcellSea::kMinLambdaM, cut, 0.0);
        const double resolved = SubcellSea::spectrumVariance(grid, E.data(), cut, 1e9, 0.0);
        std::printf("    dx %.2f m: sub-celda %.4e (espectro %.4e) + resuelto %.4e = %.4e (total %.4e)\n", dx, sub, want, resolved, sub + resolved, total);
        if (!near(sub, want, 1e-4) || !near(sub + resolved, total, 1e-4)) ok = false;
    }
    CHECK(ok, "lo resuelto + lo sub-celda = el mar entero en cada nivel (sin hueco ni doble cuenta)");
    const auto a = SubcellSea::build(grid, E.data(), 40.0, 0.0, 99u), b = SubcellSea::build(grid, E.data(), 40.0, 0.0, 99u);
    CHECK(a.size() == b.size() && SubcellSea::height(a, 12.3, 45.6, 789.0) == SubcellSea::height(b, 12.3, 45.6, 789.0), "determinista");
    // Dos niveles comparten EXACTAMENTE las olas comunes (la misma banda y muestra, misma fase).
    const auto coarse = SubcellSea::build(grid, E.data(), 160.0, 0.0, 5u, 100000), fine = SubcellSea::build(grid, E.data(), 2.4, 0.0, 5u, 100000);
    bool shared = !fine.empty();
    for (const auto& f : fine) {
        bool found = false;
        for (const auto& c : coarse) if (c.band == f.band && c.kx == f.kx && c.kz == f.kz && c.phase == f.phase && c.amp == f.amp) found = true;
        if (!found) shared = false;
    }
    CHECK(shared, "las olas del fino son las mismas que esas bandas en el grueso (continuidad entre niveles)");
    const auto w8 = SubcellSea::build(grid, E.data(), SubcellSea::cutoffLambda(8.0), 0.0, 3u);
    CHECK((int)w8.size() <= SubcellSea::kMaxWaves, "como mucho kMaxWaves olas (lo que el shader suma)");
}

// ── EL PLAN DEL JUEGO CON UN CASCO (05-12, diagnóstico): ¿por qué no le da la celda que lo resuelve? ───────────────────────────────────
// Lee `HARUKA_LIQUID_NEEDS_DUMP` de una partida (`LVP_DUMP=<fichero>`; sin él, se salta) y rehace `plan` con lo mismo: la disposición,
// lo que cuesta cada profundidad (celdas · peso = medido por celda × pasos por paso de la raíz / 2^d + dibujo) y la celda que llega al
// casco (la petición de prioridad 6). Y lo mismo contando los pasos de cada profundidad por SU CFL (`allowedDt`) en vez de ×2 por nivel.
void test_liquid_levels_plan_hull_dump() {
    beginTest("liquid_levels_plan_hull_dump");
    using Haruka::Physics::Fluid::LiquidLevels;
    const char* path = std::getenv("LVP_DUMP");
    if (!path) { std::printf("    (sin LVP_DUMP: nada que medir)\n"); return; }
    FILE* fi = std::fopen(path, "r");
    CHECK(fi != nullptr, "el volcado se abre");
    if (!fi) return;
    LiquidLevels::Rect root{}; double dxRoot = 0; int maxLevels = 0, band = 0, ny = 0; long maxC = 0;
    std::fscanf(fi, "root %lf %lf %lf %lf dxRoot %lf maxLevels %d band %d ny %d max %ld\n", &root.x0, &root.z0, &root.x1, &root.z1, &dxRoot, &maxLevels, &band, &ny, &maxC);
    constexpr int D = LiquidLevels::kMaxDepths;
    double w[D]{}, base[D]{}, steps[D]{}, draw[D]{};
    for (int d = 0; d < D; ++d) std::fscanf(fi, "%lf", &w[d]);
    long budget = 0; double ms = 0, dtRoot = 0, frameDt = 0;
    std::fscanf(fi, " partes budget %ld msGPU %lf dtRoot %lf frameDt %lf\n", &budget, &ms, &dtRoot, &frameDt);
    for (int d = 0; d < D; ++d) std::fscanf(fi, "%lf %lf %lf", &base[d], &steps[d], &draw[d]);
    std::vector<LiquidLevels::Need> needs;
    LiquidLevels::Need n;
    while (std::fscanf(fi, "%lf %lf %lf %lf %d", &n.center.x, &n.center.y, &n.radius, &n.wantDx, &n.priority) == 5) needs.push_back(n);
    std::fclose(fi);
    const LiquidLevels::Need* hull = nullptr;
    for (const auto& q : needs) if (q.priority == 6) hull = &q;
    std::printf("    %zu peticiones · presupuesto %ld (plan hasta %ld) · GPU medida %.2f ms · casco: %s\n", needs.size(), budget, maxC, ms,
                hull ? "pide celda" : "NO está");
    if (hull) std::printf("    casco en (%.0f, %.0f) pide %.3f m en %.1f m\n", hull->center.x, hull->center.y, hull->wantDx, hull->radius);
    auto report = [&](const char* title, const double* wt) {
        const auto lay = LiquidLevels::plan(needs, root, dxRoot, maxLevels, band, ny, maxC, wt);
        const long total = LiquidLevels::planCells(lay, dxRoot, ny, wt);
        std::printf("    %s: %zu profundidades · coste %ld de %ld (%.0f %%)\n", title, lay.size(), total, maxC, 100.0 * total / std::max(maxC, 1L));
        double hullDx = 0.0;
        for (size_t L = 0; L < lay.size(); ++L) {
            const double d = dxRoot / std::pow(2.0, (double)L);
            std::vector<std::vector<LiquidLevels::Rect>> one(L + 1); one[L] = lay[L];
            const long c = LiquidLevels::planCells(one, dxRoot, ny, wt);
            long cols = 0; for (const auto& r : lay[L]) cols += std::lround(r.w() / d) * std::lround(r.h() / d);
            std::printf("      prof %2zu (%.3f m): %zu rect · %ld columnas · coste %ld (%.0f %%) · peso %.3f\n", L, d, lay[L].size(), cols, c, 100.0 * c / std::max(maxC, 1L),
                        wt[std::min(L, (size_t)D - 1)]);
            if (hull) for (const auto& r : lay[L]) if (hull->center.x >= r.x0 && hull->center.x <= r.x1 && hull->center.y >= r.z0 && hull->center.y <= r.z1) hullDx = d;
        }
        if (hull) std::printf("      → al casco llega la celda %.3f m (pide %.3f)\n", hullDx, hull->wantDx);
        return hullDx;
    };
    report("como en el juego", w);
    // Los pasos de cada profundidad por SU CFL (los de un nivel 3D de esa celda), no ×2 por nivel de la cascada.
    double wc[D];
    for (int d = 0; d < D; ++d) {
        const double dx = dxRoot / std::pow(2.0, (double)d);
        const double cfl = std::max(1.0, dtRoot / LiquidLevels::allowedDt(dx, 9.81, 3.0));
        wc[d] = base[d] * std::min(cfl, steps[d]) / std::pow(2.0, (double)d) + draw[d];
        std::printf("      prof %2d (%.3f m): pasos por paso de la raíz %.0f en el juego · %.1f por su CFL\n", d, dx, steps[d], cfl);
    }
    report("pasos por su CFL", wc);
    // LO QUE COSTARÍA DARLE SU CELDA: solo la cadena del casco por debajo de 1,92 m (lo de arriba ya está en el plan del juego), con lo
    // que pide (0,465 m: el plan lo redondea a la profundidad de celda ≤, 0,24 m) y con 0,48 m.
    if (hull) for (double want : { hull->wantDx, dxRoot / std::pow(2.0, 9.0) })
        for (int v = 0; v < 2; ++v) {
            const double* wt = v == 0 ? w : wc;
            LiquidLevels::Need h1 = *hull; h1.wantDx = want;
            const auto lay = LiquidLevels::plan({ h1 }, root, dxRoot, maxLevels, band, ny, 1L << 60, wt);
            double extra = 0.0; std::string parts;
            for (size_t L = 8; L < lay.size(); ++L) {
                std::vector<std::vector<LiquidLevels::Rect>> one(L + 1); one[L] = lay[L];
                const double d = dxRoot / std::pow(2.0, (double)L);
                long cols = 0; for (const auto& r : lay[L]) cols += std::lround(r.w() / d) * std::lround(r.h() / d);
                const double c = (double)LiquidLevels::planCells(one, dxRoot, ny, wt);
                extra += c;
                char buf[96]; std::snprintf(buf, sizeof buf, " · %.2f m %ld col %.0f %%", d, cols, 100.0 * c / std::max(maxC, 1L)); parts += buf;
            }
            std::printf("    casco pidiendo %.3f m (%s): bajo 1,92 m %.0f %% del plan%s\n", want, v == 0 ? "pesos del juego" : "pasos por CFL",
                        100.0 * extra / std::max(maxC, 1L), parts.c_str());
        }
}

HARUKA_REGISTER_TESTS(
    { "liquid_levels_plan_hull_dump", test_liquid_levels_plan_hull_dump },
    { "liquid_levels_criterion", test_liquid_levels_criterion },
    { "liquid_levels_plan", test_liquid_levels_plan },
    { "liquid_levels_plan_cost", test_liquid_levels_plan_cost },
    { "liquid_levels_time", test_liquid_levels_time },
    { "liquid_levels_budget", test_liquid_levels_budget },
    { "liquid_levels_curvature", test_liquid_levels_curvature },
    { "tide_accel", test_tide_accel },
    { "subcell_sea_complement", test_subcell_sea_complement });
