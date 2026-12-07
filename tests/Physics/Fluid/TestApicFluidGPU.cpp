// ================================================================================================
// A 3D LIQUID THAT DOES NOT KNOW IT IS A WAVE (Physics/Fluid/ApicFluid + assets/shaders/apic_fluid.comp)
//
// Rollers must come from ordinary physics, not from a wave model. A lab WAVE TANK: still water, a
// paddle that pushes once and a sloping beach. The solver has no breaker, roller or foam.
//
//   1. Still: without the paddle the water stays still (no currents invented by pressure) and keeps
//      its volume.
//   2. Breaker: a large solitary wave (H/h ≈ 0.4) on a 1:15 beach PLUNGES (tank slope parameter
//      S0 = 1.521·s/√(H/h) ≈ 0.16, plunging between 0.025 and 0.3): an AIR POCKET under a water lip.
//   3. Counter-proof: the same beach with a small wave (H/h ≈ 0.1, S0 ≈ 0.32) runs up without
//      overturning: zero pockets.
// Notes: docs/history/2026-11-28-apic-fluid-test-notes.md
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Physics/Fluid/ApicFluid.h"
#include "Haruka/Physics/Fluid/HullSolid.h"
#include "Haruka/Physics/HullVolume.h"
#include "Haruka/World/Water/WaterMaterial.h"
// La relajación de la zona de mar de la franja del juego (`LiquidPatch::kZoneRelaxPerPeriod`, la franja quitada el 27-11): en los
// tests de la franja, la misma (ApicFluidFollowsSea rms 142 % → 22 %, ApicFluidRollo).
static constexpr double kStripZoneRelaxPerPeriod = 80.0;
#include "Haruka/IO/ImageWriter.h"
#include <cstring>
#include <string>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <map>

namespace {
using Haruka::Physics::Fluid::ApicFluid;

/// Avanza `steps` pasos repartidos en frames (el anillo de descriptores de Vulkan es por frame).
void advance(ApicFluid& f, int steps) {
    const int perFrame = std::max(1, 1800 / f.dispatchesPerStep());
    while (steps > 0) {
        const int n = std::min(steps, perFrame);
        if (Context* c = g_dev->beginFrame()) { f.step(c, n); g_dev->endFrame(); pumpWindowEvents(); }
        steps -= n;
    }
}

/// Ocupación en el plano (x, y) sumando el través: celdas con al menos `minCount` partículas.
struct Occupancy {
    int nx = 0, ny = 0;
    std::vector<int> n;
    bool wet(int i, int j, int minCount) const { return i >= 0 && i < nx && j >= 0 && j < ny && n[(size_t)j * nx + i] >= minCount; }
};
Occupancy occupancy(const std::vector<ApicFluid::ParticleState>& ps, const ApicFluid::Config& c) {
    Occupancy o; o.nx = c.nx; o.ny = c.ny; o.n.assign((size_t)c.nx * c.ny, 0);
    for (const auto& p : ps) {
        const int i = (int)std::floor(p.x.x / c.dx), j = (int)std::floor(p.x.y / c.dx);
        if (i >= 0 && i < c.nx && j >= 0 && j < c.ny) ++o.n[(size_t)j * c.nx + i];
    }
    return o;
}

/// El tubo: en una columna, un tramo de AIRE (≥ 2 celdas) con AGUA (≥ 2 celdas) encima, empezando a
/// contar desde el lecho. Devuelve la mayor racha de columnas seguidas con bolsillo (m) y su x.
struct Pocket { double lengthM = 0.0, xM = 0.0, gapM = 0.0; };
Pocket findPocket(const Occupancy& o, const ApicFluid::Config& c, int minCount) {
    Pocket best; int run = 0; double runGap = 0.0;
    for (int i = 0; i < o.nx; ++i) {
        int j = 0;
        while (j < o.ny && (j + 0.5f) * c.dx < c.bed[(size_t)i]) ++j;   // primera celda sobre el lecho
        bool pocket = false; int gapCells = 0;
        while (j < o.ny) {
            while (j < o.ny && o.wet(i, j, minCount)) ++j;               // agua (o nada) de abajo
            int air = 0; while (j < o.ny && !o.wet(i, j, minCount)) { ++air; ++j; }
            int top = 0; while (j < o.ny && o.wet(i, j, minCount)) { ++top; ++j; }
            if (air >= 2 && top >= 2 && j <= o.ny) { pocket = true; gapCells = std::max(gapCells, air); }
            if (top == 0) break;
        }
        if (pocket) { ++run; runGap = std::max(runGap, gapCells * (double)c.dx); }
        else run = 0, runGap = 0.0;
        if (run * (double)c.dx > best.lengthM) best = { run * (double)c.dx, (i + 0.5) * c.dx, runGap };
    }
    return best;
}

/// Cota de la superficie en la columna i (la celda mojada más alta + 1).
double surfaceAt(const Occupancy& o, const ApicFluid::Config& c, int i, int minCount) {
    for (int j = o.ny - 1; j >= 0; --j) if (o.wet(i, j, minCount)) return (j + 1) * (double)c.dx;
    return 0.0;
}

ApicFluid::Config beachTank(float stroke) {
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.025f; c.nx = 500; c.ny = 40; c.nz = 4;      // 12,5 m × 1 m × 0,1 m (través periódico)
    c.dt = 0.004f;
    c.fillLevel = 0.5f;                                    // h = 0,5 m en la parte llana
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        const float x = (i + 0.5f) * c.dx;
        c.bed[(size_t)k * c.nx + i] = x > 2.5f ? (x - 2.5f) / 15.0f : 0.0f;   // playa 1:15
    }
    // Pala de ola solitaria (Goring, aproximada): x(t) = S/2·(1 + tanh(k·c·(t − t0))).
    // Para H/h = 0,4: k = √(3H/4h³) = 1,10 /m, c = √(g(h+H)) = 2,62 m/s → τ = 1/(k c) = 0,35 s;
    // carrera S = 2H/(k h) = 0,73 m. Una carrera menor da una ola menor con la misma pala.
    c.wallStroke = stroke; c.wallT0 = 1.2f; c.wallTau = 0.35f;
    if (const char* e = std::getenv("APIC_IT")) c.pressureIters = std::atoi(e);
    return c;
}

struct BeachRun { Pocket best; double bestT = 0.0; double maxEta = 0.0; int lost = 0; double secs = 0.0; };
BeachRun runBeach(float stroke, double seconds) {
    BeachRun r;
    ApicFluid f;
    const ApicFluid::Config cfg = beachTank(stroke);
    if (!f.init(g_dev, cfg)) return r;
    const int minCount = 8;   // 4 celdas de través × 8 por celda = 32 en reposo
    const int perSample = (int)std::lround(0.05 / cfg.dt);
    const int samples = (int)std::lround(seconds / 0.05);
    const int probeI = (int)(2.0 / cfg.dx);
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<ApicFluid::ParticleState> ps;
    for (int s = 0; s < samples; ++s) {
        advance(f, perSample);
        if (!f.readParticles(ps)) break;
        const Occupancy o = occupancy(ps, cfg);
        r.maxEta = std::max(r.maxEta, surfaceAt(o, cfg, probeI, minCount) - cfg.fillLevel);
        const Pocket p = findPocket(o, cfg, minCount);
        if (p.lengthM > r.best.lengthM) { r.best = p; r.bestT = f.simTime(); }
        // `APIC_DUMP=<carpeta>`: el perfil (x, y) de cada muestra en PGM, para mirarlo a ojo.
        if (const char* d = std::getenv("APIC_DUMP")) {
            char path[512]; std::snprintf(path, sizeof path, "%s/apic_%.2f_%03d.pgm", d, stroke, s);
            if (FILE* fp = std::fopen(path, "wb")) {
                std::fprintf(fp, "P5 %d %d 255\n", o.nx, o.ny);
                for (int j = o.ny - 1; j >= 0; --j) for (int i = 0; i < o.nx; ++i) {
                    const bool bed = (j + 0.5f) * cfg.dx < cfg.bed[(size_t)i];
                    const unsigned char v = bed ? 90 : o.wet(i, j, minCount) ? 255 : 0;
                    std::fputc(v, fp);
                }
                std::fclose(fp);
            }
            std::printf("      t %.2f  bolsillo %.3f m en x %.2f\n", f.simTime(), p.lengthM, p.xM);
        }
    }
    r.secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (const auto& p : ps)
        if (!std::isfinite(p.x.x) || p.x.y < -0.01f || p.x.x < -0.01f || p.x.x > cfg.nx * cfg.dx + 0.01f) ++r.lost;
    return r;
}
} // namespace

void testApicFluidStill() {
    BEGIN("liquido APIC: el agua quieta se queda quieta y no pierde volumen (GL y Vulkan)");
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.05f; c.nx = 40; c.ny = 24; c.nz = 4; c.dt = 0.005f;
    c.fillLevel = 0.6f;
    if (const char* e = std::getenv("APIC_DG")) c.densityGain = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_IT")) c.pressureIters = std::atoi(e);
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i)
        c.bed[(size_t)k * c.nx + i] = i > 25 ? (i - 25) * c.dx * 0.5f : 0.0f;   // con rampa: el lecho no es solo el suelo
    ApicFluid f;
    const bool ok = f.init(g_dev, c);
    CHECK(ok, "solver creado (pipeline + buffers)");
    if (!ok) return;
    std::vector<ApicFluid::ParticleState> ps0, ps;
    f.readParticles(ps0);
    const Occupancy o0 = occupancy(ps0, c);
    int wet0 = 0; for (int v : o0.n) wet0 += v >= 8;
    advance(f, 400);   // 2 s
    f.readParticles(ps);
    double vmax = 0.0, ymax = 0.0;
    for (const auto& p : ps) { vmax = std::max(vmax, (double)glm::length(p.v)); ymax = std::max(ymax, (double)p.x.y); }
    const Occupancy o = occupancy(ps, c);
    int wet = 0; for (int v : o.n) wet += v >= 8;
    double sMin = 1e9, sMax = 0.0;
    for (int i = 2; i < 24; ++i) { const double s = surfaceAt(o, c, i, 8); sMin = std::min(sMin, s); sMax = std::max(sMax, s); }
    std::printf("    %d partículas · |v| max %.3f m/s · cota max %.3f m · superficie %.3f..%.3f m · celdas mojadas %d -> %d (%.1f %%)\n",
                f.particleCount(), vmax, ymax, sMin, sMax, wet0, wet, 100.0 * (wet - wet0) / std::max(1, wet0));
    CHECK(vmax < 0.15, "a los 2 s nada se mueve más de 0,15 m/s");
    CHECK(ymax < c.fillLevel + 3 * c.dx, "nada salta por encima de la superficie");
    CHECK(sMax - sMin <= 2 * c.dx, "la superficie está plana (±1 celda)");
    CHECK(std::abs(wet - wet0) <= wet0 * 0.05, "el volumen mojado se conserva (±5 %)");
}

void testApicFluidBreaker() {
    BEGIN("liquido APIC: una ola grande en una playa 1:15 rompe en TUBO sin ninguna regla de ola");
    const BeachRun big = runBeach(0.73f, 6.0);
    std::printf("    ola grande: altura en x = 2 m %.3f m (H/h %.2f) · bolsillo %.3f m de largo, %.3f m de alto, en x = %.2f m, t = %.2f s · %.1f s de GPU\n",
                big.maxEta, big.maxEta / 0.5, big.best.lengthM, big.best.gapM, big.best.xM, big.bestT, big.secs);
    CHECK(big.lost == 0, "ninguna partícula se escapa del tanque ni se vuelve NaN");
    CHECK(big.maxEta > 0.12, "la pala levanta una ola grande (H > 0,12 m sobre h = 0,5 m)");
    CHECK(big.best.lengthM >= 0.075, "hay TUBO: agua sobre un bolsillo de aire en >= 3 columnas seguidas");
    CHECK(big.best.xM > 2.5, "el tubo está sobre la playa, no en la parte llana");

    const BeachRun small = runBeach(0.18f, 6.0);
    std::printf("    ola pequeña: altura %.3f m (H/h %.2f) · bolsillo %.3f m · %.1f s de GPU\n",
                small.maxEta, small.maxEta / 0.5, small.best.lengthM, small.secs);
    CHECK(small.lost == 0, "contraprueba: nada se escapa");
    CHECK(small.maxEta > 0.02 && small.maxEta < big.maxEta * 0.5, "contraprueba: la ola es claramente menor");
    CHECK(small.best.lengthM < 0.075, "contraprueba: la ola pequeña NO forma tubo (el medidor no ve tubos en ruido)");
}

// ── LA OLA ENTRA POR EL BORDE, SIN PALA ───────────────────────────────────────────────────────────
// La entrada desde columnas (`setInflowColumns`), sin escribir ninguna ola: se graba lo que pasa por x = 2 m en el tanque
// con pala —solo cota y velocidad promediada, lo que sabe un nivel de columnas— y se reproduce como borde de un tanque
// cortado ahí. Si la entrada vale, el tubo sale donde salía con la pala. Sin entrada, el agua se queda quieta.
// ── LA FRANJA CASA CON EL MAR QUE LA ALIMENTA (15-11, Andoni: "hay que poner test de clamp de lo esperado") ─────────────
// En el juego la franja 3D (`LiquidPatch`) se veía como un rectángulo que primero BAJA entero al llegar la ola y luego SUBE
// como una línea recta que sobresale del agua de alrededor. Lo esperado, acotado: alimentada por su borde con una ola
// conocida (Airy lineal sobre fondo llano, H/h 0,1, T 2 s, λ ≈ 4 m: fixture de test), por dentro tiene que REPRODUCIRLA:
//  1. su nivel medio no se va (|media| ≤ 0,2·a): el "mínimo" del rectángulo;
//  2. ni cresta ni valle de más (dentro de ±1,25·a): la "línea que sobresale";
//  3. la misma ola (rms de la diferencia con la analítica ≤ 35 % de la suya, fase incluida).
// Tanque de 20 m y la ventana de medida antes de que vuelva el rebote de la pared del fondo.
// ── BURBUJAS FALSAS (16-11, Andoni: "una burbuja se genera cuando el agua baja ... en línea, solo con movimiento") ─────
// Celdas marcadas AIRE (tipo 0) con agua (LÍQUIDA) al menos 2 celdas más arriba en su columna: aire DENTRO del agua. En una ola
// que no rompe no hay ninguna; si salen, son huecos de muestreo (pocas partículas) que el solver toma por aire.
/// Lo mismo en lo que se DIBUJA: nodos del campo bajo el umbral (0,5) con nodos de agua al menos 2 más arriba en su columna.
int countDrawnBubbles(const std::vector<float>& field, glm::ivec3 d) {
    int n = 0;
    for (int k = 0; k < d.z; ++k) for (int i = 0; i < d.x; ++i) {
        int top = -1;
        for (int j = d.y - 1; j >= 0; --j) if (field[((size_t)k * d.y + j) * d.x + i] >= 0.5f) { top = j; break; }
        for (int j = 1; j + 2 <= top; ++j) if (field[((size_t)k * d.y + j) * d.x + i] < 0.5f) {
            ++n;
            // `APIC_DRAWN_DUMP=1` (diagnóstico): dónde está el nodo, su valor y los de debajo/encima.
            static const bool s_dump = std::getenv("APIC_DRAWN_DUMP") != nullptr;
            if (s_dump && n <= 12) {
                auto at = [&](int jj) { return field[((size_t)k * d.y + jj) * d.x + i]; };
                std::printf("        [nodo dibujado] i %d j %d k %d (cima %d de %d): %.3f · abajo %.3f · arriba %.3f\n", i, j, k, top, d.y, at(j), at(j - 1), at(j + 1));
            }
        }
    }
    return n;
}
int countFalseBubbles(const std::vector<uint32_t>& types, const ApicFluid::Config& c) {
    int n = 0;
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        int topLiquid = -1;
        for (int j = c.ny - 1; j >= 0; --j) if (types[(size_t)(k * c.ny + j) * c.nx + i] == 1u) { topLiquid = j; break; }
        for (int j = 0; j + 2 <= topLiquid; ++j) if (types[(size_t)(k * c.ny + j) * c.nx + i] == 0u) {
            ++n;
            // `APIC_BUBBLE_DUMP=1`: dónde está (para saber qué la hace) — j, lecho, la cima del agua y las 6 vecinas.
            static const bool s_dump = std::getenv("APIC_BUBBLE_DUMP") != nullptr;
            if (s_dump && n <= 12) {
                auto ty = [&](int ii, int jj, int kk) -> char {
                    if (jj < 0) return 'S'; if (jj >= c.ny) return 'a';
                    if (ii < 0 || ii >= c.nx) return 'W'; kk = ((kk % c.nz) + c.nz) % c.nz;
                    const uint32_t t = types[(size_t)(kk * c.ny + jj) * c.nx + ii]; return t == 0u ? 'a' : t == 1u ? 'L' : 'S'; };
                std::printf("      burbuja i %d j %d k %d · lecho %.3f m · cima del agua j %d · vecinas x-%c x+%c y-%c y+%c z-%c z+%c\n",
                            i, j, k, c.bed[(size_t)k * c.nx + i], topLiquid, ty(i - 1, j, k), ty(i + 1, j, k), ty(i, j - 1, k), ty(i, j + 1, k), ty(i, j, k - 1), ty(i, j, k + 1));
            }
        }
    }
    return n;
}

void testApicFluidMatchesSea() {
    BEGIN("liquido APIC: alimentado por el borde con una ola conocida, por dentro la REPRODUCE (nivel medio, crestas, forma)");
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.025f; c.nx = 800; c.ny = 32; c.nz = 4;          // 20 m × 0,8 m × 0,1 m
    c.dt = 0.004f; c.fillLevel = 0.5f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    c.wallStroke = 0.0f;
    if (const char* e = std::getenv("APIC_DG")) c.densityGain = (float)std::atof(e);
    const double h = 0.5, a = 0.025, T = 2.0, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T;
    double k = om * om / g;
    for (int it = 0; it < 50; ++it) k = om * om / (g * std::tanh(k * h));   // ω² = g·k·tanh(k·h)
    const double cg = 0.5 * om / k * (1.0 + 2.0 * k * h / std::sinh(2.0 * k * h)), L = c.nx * (double)c.dx;
    const double ramp = 2.0 * T;
    auto ref = [&](double x, double t) {   // la ola de entrada, encendida en `ramp` (el encendido viaja a c_g)
        const double tt = t - x / cg;
        const double r = tt <= 0.0 ? 0.0 : std::min(1.0, tt / ramp);
        return r * a * std::sin(om * t - k * x);
    };
    ApicFluid f;
    if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
    const float band = 0.5f;
    f.setInflowColumns(band);
    std::vector<float> eta((size_t)c.nx * c.nz, (float)h);
    std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
    const int bandCols = (int)std::ceil(band / c.dx) + 4;
    const double stations[4] = { 1.5, 2.5, 3.5, 4.5 };
    const int perSample = (int)std::lround(0.05 / c.dt);
    // 4. EL NIVEL MEDIO DE TODA LA FRANJA, con la ola entrando (en el juego bajaba ~0,1 m/min: el rectángulo que se hunde).
    //    Media de 3 a 6 m (la zona sin rebote ni banda) en los primeros y en los últimos 20 s: deriva ≤ 0,2·a.
    static const double s_tEnd = std::getenv("APIC_MATCH_T") ? std::atof(std::getenv("APIC_MATCH_T")) : 120.0;
    const double tEnd = s_tEnd;
    double sum = 0.0, n = 0.0, lo = 1e9, hi = -1e9, d2 = 0.0, r2 = 0.0;
    double mFirst = 0.0, nFirst = 0.0, mLast = 0.0, nLast = 0.0;
    ApicFluid::LevelLoop levelLoop;
    int bubbleTick = 0, bubbleMax = 0, bubbleN = 0; double bubbleSum = 0.0;
    std::vector<float> gFaces, gField; std::vector<uint32_t> gTypes; int drawnMax = 0;
    size_t pFirst = 0, pLast = 0;   // partículas vivas: ¿se PIERDE agua o se COMPRIME? (para leer la deriva)
    std::vector<ApicFluid::ParticleState> psCount;
    std::vector<float> surf;
    for (double t = 0.0; t < tEnd; t += perSample * c.dt) {
        for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < bandCols && i < c.nx; ++i) {
            const double x = (i + 0.5) * c.dx, e = ref(x, t);
            const double tt = t - x / cg, r = tt <= 0.0 ? 0.0 : std::min(1.0, tt / ramp);
            const size_t cc = (size_t)kz * c.nx + i;
            eta[cc] = (float)(h + e);
            vel[cc] = glm::vec3((float)(r * a * om / (k * h) * std::sin(om * t - k * x)), (float)(r * a * om * std::cos(om * t - k * x)), 0.0f);
        }
        f.updateInflowColumns(eta, vel);
        advance(f, perSample);
        if (!f.readSurface(surf)) continue;
        const double tNow = t + perSample * c.dt;
        {   // el nivel medio de la franja (3-6 m)
            double m = 0.0; int mn = 0;
            for (int kz = 0; kz < c.nz; ++kz) for (int i = (int)(3.0 / c.dx); i < (int)(6.0 / c.dx); ++i) { m += surf[(size_t)kz * c.nx + i] - h; ++mn; }
            m /= std::max(mn, 1);
            // EL LAZO DEL NIVEL (`ApicFluid::LevelLoop`, el mismo de la franja del juego): el error = su nivel medio − el de
            // fuera (aquí el reposo). `APIC_LEVEL_LOOP=0` lo apaga (para ver la deriva sola).
            static const bool s_loop = !(std::getenv("APIC_LEVEL_LOOP") && std::getenv("APIC_LEVEL_LOOP")[0] == '0');
            if (s_loop && !std::getenv("APIC_DG")) levelLoop.drive(f, m, perSample * c.dt);
            // `APIC_MATCH_DIAG=1`: cada 10 s, el lazo y la masa por fuente (lo que mete el borde, lo que quita el remuestreo, los
            // permisos de quitar que quedan sin gastar).
            static const bool s_diag = std::getenv("APIC_MATCH_DIAG") != nullptr;
            if (s_diag && std::fmod(tNow + 1e-6, 10.0) < perSample * c.dt) {
                ApicFluid::MassCounters mc; f.readMassCounters(mc);
                std::printf("      t %4.0f s · nivel %+.1f mm (filtrado %+.1f) · gain %.4f · masa %+.3f mm/s · borde +%lld -%lld · remuestreo +%lld -%lld · permisos de quitar %lld\n",
                            tNow, 1e3 * m, 1e3 * levelLoop.errSmooth, f.config().densityGain, 1e3 * levelLoop.massRate,
                            (long long)mc.edgeIn, (long long)mc.edgeOut, (long long)mc.resampleAdd, (long long)mc.resampleRemove, (long long)mc.budget);
            }
            if (tNow > ramp + 6.0 / cg && tNow <= ramp + 6.0 / cg + 20.0) { mFirst += m; nFirst += 1; if (!pFirst && f.readParticles(psCount)) pFirst = psCount.size(); }
            if (tNow > tEnd - 20.0) { mLast += m; nLast += 1; }
            if (tNow > tEnd - 0.2 && !pLast && f.readParticles(psCount)) pLast = psCount.size();
        }
        if (++bubbleTick % 20 == 0 && f.readGrid(gFaces, gTypes) && f.readField(gField)) { const int b = countFalseBubbles(gTypes, c); bubbleMax = std::max(bubbleMax, b); bubbleSum += b; ++bubbleN; drawnMax = std::max(drawnMax, countDrawnBubbles(gField, f.fieldDims())); }
        for (double xs : stations) {
            // La ventana: la ola ya entera aquí (encendido + un periodo) y aún sin el rebote del fondo (ida y vuelta a c_g).
            if (tNow < ramp + xs / cg + T || tNow > (2.0 * L - xs) / cg - T) continue;
            const int i = (int)(xs / c.dx);
            double e = 0.0;
            for (int kz = 0; kz < c.nz; ++kz) e += surf[(size_t)kz * c.nx + i];
            e = e / c.nz - h;
            const double er = ref(xs, tNow);
            sum += e; n += 1; lo = std::min(lo, e); hi = std::max(hi, e);
            d2 += (e - er) * (e - er); r2 += er * er;
        }
    }
    CHECK(n > 20, "hay muestras en la ventana sin rebote");
    if (n <= 20) return;
    const double mean = sum / n, rmsRel = std::sqrt(d2 / std::max(r2, 1e-12));
    std::printf("    ola de Airy a = %.3f m, T %.1f s, λ %.2f m · en 1,5-4,5 m: nivel medio %+.4f m (%.2f a) · cresta %+.4f · valle %+.4f (%.2f / %.2f a) · rms de la diferencia %.0f %% de la ola · %.0f muestras\n",
                a, T, 2.0 * kPi / k, mean, mean / a, hi, lo, hi / a, lo / a, 100.0 * rmsRel, n);
    CHECK(std::abs(mean) <= 0.2 * a, "el nivel medio no se va (0,2 a): sin el rectangulo que baja");
    CHECK(hi <= 1.25 * a && lo >= -1.25 * a, "ni cresta ni valle de mas (1,25 a): sin la linea que sobresale");
    CHECK(rmsRel <= 0.35, "por dentro, la misma ola (rms de la diferencia <= 35 %)");
    const double drift = (nLast > 0 && nFirst > 0) ? mLast / nLast - mFirst / nFirst : 0.0;
    std::printf("    nivel medio de la franja (3-6 m): %+.4f m al principio · %+.4f m a los %.0f s · deriva %+.4f m (%.2f a) · particulas vivas %zu -> %zu (%+.2f %%)\n",
                nFirst > 0 ? mFirst / nFirst : 0.0, nLast > 0 ? mLast / nLast : 0.0, tEnd, drift, drift / a, pFirst, pLast,
                pFirst ? 100.0 * ((double)pLast - (double)pFirst) / (double)pFirst : 0.0);
    CHECK(nFirst > 0 && nLast > 0 && std::abs(drift) <= 0.2 * a, "el nivel medio de la franja no se va con el tiempo (0,2 a)");
    std::printf("    burbujas falsas (aire con agua encima, ola que no rompe): max %d celdas · media %.1f · %d lecturas · en el DIBUJO max %d nodos\n", bubbleMax, bubbleN ? bubbleSum / bubbleN : 0.0, bubbleN, drawnMax);
    CHECK(bubbleN > 0 && bubbleMax == 0, "sin burbujas falsas: ni una celda de aire con agua encima en una ola que no rompe");
    CHECK(bubbleN > 0 && drawnMax == 0, "sin burbujas dibujadas: ni un nodo bajo el umbral con agua encima");
}

// ── CON FONDO FALSO, ATADA AL MAR EN TODA SU ZONA (16-11, Andoni "relajar a columnas") ─────────────────────────────────
// En el juego la franja tiene un fondo SÓLIDO a ~1,5 m (`kMaxDepthM`) aunque el mar sea más hondo: una ola larga la cruza a
// √(g·1,5) en vez de a su celeridad de verdad, y por dentro se desfasa del mar de fuera (las "crestas rectas" que no casan,
// rms de la diferencia ≈ la ola). Lo esperado, acotado: alimentada en TODA su zona por un mar de 2 m de fondo (Airy, cota y
// velocidad de superficie, lo que le da el juego), un tanque de 0,5 m reproduce ESA ola, no la suya (rms ≤ 35 %, nivel
// medio ≤ 0,2 a, crestas ≤ 1,25 a). `APIC_ZONE_RELAX=<1/s>` cambia la tasa (0 = sin relajación de zona: debe FALLAR).
void testApicFluidFollowsSea() {
    BEGIN("liquido APIC: con fondo falso (0,5 m) sobre un mar de 2 m, atado en toda su zona, reproduce la ola de FUERA");
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.025f; c.nx = 800; c.ny = 40; c.nz = 4;          // 20 m × 1 m × 0,1 m
    // dt 0,008: los mismos PASOS POR PERIODO que la franja del juego (ola de ~30 m, T ~4,4 s, a 60 Hz: ~260).
    c.dt = std::getenv("APIC_ZONE_DT") ? (float)std::atof(std::getenv("APIC_ZONE_DT")) : 0.008f; c.fillLevel = 0.5f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    const double h = 0.5, H = 2.0, a = 0.025, T = 2.0, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T;
    // La tasa, como la pone la franja: `kStripZoneRelaxPerPeriod` por periodo de pico.
    static const float s_rate = std::getenv("APIC_ZONE_RELAX") ? (float)std::atof(std::getenv("APIC_ZONE_RELAX"))
                                                               : (float)(kStripZoneRelaxPerPeriod / T);
    c.zoneRelaxRate = s_rate;
    auto waveK = [&](double depth) { double k = om * om / g; for (int it = 0; it < 60; ++it) k = om * om / (g * std::tanh(k * depth)); return k; };
    const double k = waveK(H), kh = waveK(h);
    const double cg = 0.5 * om / k * (1.0 + 2.0 * k * H / std::sinh(2.0 * k * H));
    const double cgShallow = 0.5 * om / kh * (1.0 + 2.0 * kh * h / std::sinh(2.0 * kh * h)), L = c.nx * (double)c.dx;
    const double ramp = 2.0 * T;
    auto env = [&](double x, double t) { const double tt = t - x / cg; return tt <= 0.0 ? 0.0 : std::min(1.0, tt / ramp); };
    auto ref = [&](double x, double t) { return env(x, t) * a * std::sin(om * t - k * x); };
    ApicFluid f;
    if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
    f.setInflowColumns(0.5f);
    std::vector<float> eta((size_t)c.nx * c.nz, (float)h);
    std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
    const double stations[5] = { 2.0, 4.0, 6.0, 8.0, 10.0 };
    const int perSample = (int)std::lround(0.05 / c.dt);
    const double uSurf = a * om / std::tanh(k * H);          // la velocidad de SUPERFICIE del mar de 2 m
    double sum = 0.0, n = 0.0, lo = 1e9, hi = -1e9, d2 = 0.0, r2 = 0.0;
    ApicFluid::LevelLoop levelLoop;
    std::vector<float> surf;
    int bubbleTick = 0, bubbleMax = 0, bubbleN = 0; double bubbleSum = 0.0;
    std::vector<float> gFaces, gField; std::vector<uint32_t> gTypes; int drawnMax = 0;
    const double tEnd = ramp + 10.0 / cg + 6.0 * T;
    for (double t = 0.0; t < tEnd; t += perSample * c.dt) {
        for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < c.nx; ++i) {
            const double x = (i + 0.5) * c.dx, r = env(x, t), ph = om * t - k * x;
            const size_t cc = (size_t)kz * c.nx + i;
            eta[cc] = (float)(h + r * a * std::sin(ph));
            vel[cc] = glm::vec3((float)(r * uSurf * std::sin(ph)), (float)(r * a * om * std::cos(ph)), 0.0f);
        }
        f.updateInflowColumns(eta, vel);
        advance(f, perSample);
        if (!f.readSurface(surf)) continue;
        const double tNow = t + perSample * c.dt;
        {   // el mismo lazo del nivel que el juego (la compresión del líquido no es lo que se mide aquí)
            double m = 0.0; int mn = 0;
            for (int kz = 0; kz < c.nz; ++kz) for (int i = (int)(1.0 / c.dx); i < (int)(12.0 / c.dx); ++i) {
                m += surf[(size_t)kz * c.nx + i] - eta[(size_t)kz * c.nx + i]; ++mn; }
            levelLoop.drive(f, m / std::max(mn, 1), perSample * c.dt);
        }
        if (++bubbleTick % 20 == 0 && f.readGrid(gFaces, gTypes) && f.readField(gField)) { const int b = countFalseBubbles(gTypes, c); bubbleMax = std::max(bubbleMax, b); bubbleSum += b; ++bubbleN; drawnMax = std::max(drawnMax, countDrawnBubbles(gField, f.fieldDims())); }
        for (double xs : stations) {
            // La ola ya entera aquí, y aún sin el rebote de la pared del fondo (que vuelve, como pronto, a la celeridad somera).
            if (tNow < ramp + xs / cg + T || tNow > (2.0 * L - xs) / std::max(cg, cgShallow) - T) continue;
            const int i = (int)(xs / c.dx);
            double e = 0.0;
            for (int kz = 0; kz < c.nz; ++kz) e += surf[(size_t)kz * c.nx + i];
            e = e / c.nz - h;
            const double er = ref(xs, tNow);
            sum += e; n += 1; lo = std::min(lo, e); hi = std::max(hi, e);
            d2 += (e - er) * (e - er); r2 += er * er;
        }
    }
    CHECK(n > 20, "hay muestras en la ventana sin rebote");
    if (n <= 20) return;
    const double mean = sum / n, rmsRel = std::sqrt(d2 / std::max(r2, 1e-12));
    std::printf("    relajacion de zona %.2f 1/s · mar de %.1f m (λ %.2f m) en un tanque de %.1f m (λ propia %.2f m) · en 2-10 m: nivel medio %+.4f m (%.2f a) · cresta %+.4f · valle %+.4f (%.2f / %.2f a) · rms de la diferencia %.0f %% de la ola · %.0f muestras\n",
                s_rate, H, 2.0 * kPi / k, h, 2.0 * kPi / kh, mean, mean / a, hi, lo, hi / a, lo / a, 100.0 * rmsRel, n);
    CHECK(std::abs(mean) <= 0.2 * a, "el nivel medio no se va (0,2 a)");
    CHECK(hi <= 1.25 * a && lo >= -1.25 * a, "ni cresta ni valle de mas (1,25 a)");
    CHECK(rmsRel <= 0.35, "por dentro, la ola de FUERA aunque su fondo sea falso (rms de la diferencia <= 35 %)");
    std::printf("    burbujas falsas (aire con agua encima, ola que no rompe): max %d celdas · media %.1f · %d lecturas · en el DIBUJO max %d nodos\n", bubbleMax, bubbleN ? bubbleSum / bubbleN : 0.0, bubbleN, drawnMax);
    CHECK(bubbleN > 0 && bubbleMax == 0, "sin burbujas falsas: ni una celda de aire con agua encima en una ola que no rompe");
    CHECK(bubbleN > 0 && drawnMax == 0, "sin burbujas dibujadas: ni un nodo bajo el umbral con agua encima");
}

void testApicFluidColumnInflow() {
    BEGIN("liquido APIC: una ola que entra por el borde desde columnas rompe en TUBO igual que con la pala");
    const float cutX = 2.0f, band = 0.5f;
    const int perSample = 5;
    const ApicFluid::Config full = beachTank(0.73f);
    const int cut = (int)std::lround(cutX / full.dx), keep = (int)std::lround(band / full.dx) + 4;
    const int nx = full.nx, ny = full.ny, nz = full.nz;
    struct Sample { std::vector<float> eta, u, top; };
    std::vector<Sample> rec;
    {
        ApicFluid f;
        if (!f.init(g_dev, full)) { CHECK(false, "tanque con pala creado"); return; }
        const int samples = (int)std::lround(6.0 / (perSample * full.dt));
        const size_t numU = (size_t)(nx + 1) * ny * nz;
        std::vector<float> eta, faces; std::vector<uint32_t> types;
        for (int s = 0; s < samples; ++s) {
            advance(f, perSample);
            if (!f.readSurface(eta) || !f.readGrid(faces, types)) break;
            Sample sm; sm.eta.assign((size_t)keep, 0.0f); sm.u.assign((size_t)keep, 0.0f); sm.top.assign((size_t)keep, 0.0f);
            for (int q = 0; q < keep; ++q) {
                const int i = cut + q;
                double eSum = 0.0, uSum = 0.0, wSum = 0.0; int uN = 0;
                for (int k = 0; k < nz; ++k) {
                    eSum += eta[(size_t)k * nx + i];
                    int jTop = -1;
                    for (int j = 0; j < ny; ++j) {
                        if (types[(size_t)(k * ny + j) * nx + i] != 1u) continue;
                        const size_t row = (size_t)(k * ny + j) * (nx + 1);
                        uSum += 0.5 * (faces[row + i] + faces[row + i + 1]); ++uN; jTop = j;
                    }
                    if (jTop >= 0) wSum += faces[numU + (size_t)(k * (ny + 1) + jTop + 1) * nx + i];
                }
                sm.eta[(size_t)q] = (float)(eSum / nz); sm.u[(size_t)q] = uN ? (float)(uSum / uN) : 0.0f; sm.top[(size_t)q] = (float)(wSum / nz);
            }
            rec.push_back(std::move(sm));
        }
    }
    CHECK(!rec.empty(), "se grabó el paso de la ola");
    if (rec.empty()) return;

    ApicFluid::Config c = full;
    c.nx = nx - cut; c.wallStroke = 0.0f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = full.bed[(size_t)k * nx + i + cut];
    ApicFluid f;
    if (!f.init(g_dev, c)) { CHECK(false, "tanque cortado creado"); return; }
    f.setInflowColumns(band);
    std::vector<float> eta((size_t)c.nx * c.nz, 0.0f);
    std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
    Pocket best; double bestT = 0.0;
    std::vector<ApicFluid::ParticleState> ps;
    int sinceRead = 0;
    for (size_t s = 0; s < rec.size(); ++s) {
        for (int k = 0; k < c.nz; ++k) for (int q = 0; q < keep; ++q) {
            const size_t cc = (size_t)k * c.nx + q;
            eta[cc] = rec[s].eta[(size_t)q]; vel[cc] = glm::vec3(rec[s].u[(size_t)q], rec[s].top[(size_t)q], 0.0f);
        }
        f.updateInflowColumns(eta, vel);
        advance(f, perSample);
        if (++sinceRead * perSample * c.dt < 0.05f) continue;
        sinceRead = 0;
        if (!f.readParticles(ps)) break;
        const Occupancy o = occupancy(ps, c);
        const Pocket p = findPocket(o, c, 8);
        if (p.lengthM > best.lengthM) { best = p; bestT = f.simTime(); }
        if (const char* d = std::getenv("APIC_DUMP")) {
            char path[512]; std::snprintf(path, sizeof path, "%s/inflow_%03zu.pgm", d, s);
            if (FILE* fp = std::fopen(path, "wb")) {
                std::fprintf(fp, "P5 %d %d 255\n", o.nx, o.ny);
                for (int j = o.ny - 1; j >= 0; --j) for (int i = 0; i < o.nx; ++i)
                    std::fputc((j + 0.5f) * c.dx < c.bed[(size_t)i] ? 90 : o.wet(i, j, 8) ? 255 : 0, fp);
                std::fclose(fp);
            }
        }
    }
    int lost = 0;
    for (const auto& p : ps) if (!std::isfinite(p.x.x) || p.x.y < -0.01f) ++lost;
    const double xFull = best.xM + cutX;
    std::printf("    sin pala: bolsillo %.3f m de largo, %.3f m de alto, en x = %.2f m (en el tanque entero), t = %.2f s · %d muestras\n",
                best.lengthM, best.gapM, xFull, bestT, (int)rec.size());
    CHECK(lost == 0, "nada se vuelve NaN");
    CHECK(best.lengthM >= 0.075, "hay TUBO sin pala: agua sobre un bolsillo de aire en >= 3 columnas seguidas");
    CHECK(xFull > 8.5 && xFull < 10.0, "y rompe en el mismo tramo que con la pala (9,2 m)");
}

// ── A ROLLER ON DEMAND: an ANALYTIC wave entering through the border, and does it break? ─────────
// What is hand-written is the ARRIVING wave (a Boussinesq solitary wave, height and velocity, through the
// border band via `setInflowColumns` / `updateInflowColumns`, the game's path). What it does on the beach
// is the 3D liquid's.
//   · ANALYTIC (CPU): a solitary wave on a SLOPE breaks at Grilli, Svendsen and Subramanya (1997),
//     Hb/hb = 0.841·e^(6.421·S0), with Green (H ∝ h^−¼) until then — not McCowan (flat bottom). The
//     liquid's FIRST overturn must come out there; the tube falls later, before the shore.
//   · RHI: the liquid on the GPU, the tube meter and IMAGES of the breaker in `HARUKA_SHOT_DIR`.
//   · Counter-proof: the same inflow with a small wave (H/h = 0.1) makes no tube. Notes: docs/history/2026-11-28-apic-fluid-test-notes.md
int countVisibleFoam(const std::vector<float>& field, glm::ivec3 d, float thr, float* aerMax);
void looseSpeeds(ApicFluid& f, const ApicFluid::Config& c, std::vector<float>& out);
namespace {
struct RolloRun { Pocket best; double bestT = 0.0; int lost = 0; double secs = 0.0; std::vector<ApicFluid::ParticleState> atBest;
                  std::vector<double> stX, stH;
                  double firstX = -1.0, firstT = -1.0;
                  int foamBefore = 0, foamAfter = 0;
                  int bubBand = 0, bubInner = 0, bubEnd = 0;   ///< con aireación: burbujas dibujadas ANTES del vuelco, max, por zona
                  std::vector<float> looseAfter; };   ///< con aireación: columnas de espuma visible, max antes / después del 1.er vuelco   ///< el PRIMER vuelco (agua sobre aire en alguna columna)   ///< estaciones: x y la cresta más alta que pasó (m sobre el reposo)

/// `lam`: escala de FROUDE del tanque de laboratorio (h 0,5 m): longitudes ×λ, tiempos ×√λ. Un líquido sin constantes con
/// unidades escondidas rompe IGUAL a cualquier tamaño.
/// `zonePerPeriod` > 0: además del borde, TODA la zona atada a un mar que no rompe (la solitaria sin asomerar, lo que daría un
/// nivel grueso), como la franja del juego (`kStripZoneRelaxPerPeriod`): la rotura tiene que seguir siendo suya.
/// `aerated`: con la aireación del AGUA (`WaterMaterial::kAeration*`) y su asiento, y cuenta la espuma visible.
RolloRun runRollo(double Hrel, double seconds, const char* shotTag, double lam = 1.0, double zonePerPeriod = 0.0, bool aerated = false) {
    RolloRun r;
    ApicFluid::Config c = beachTank(0.0f);
    c.wallStroke = 0.0f;
    if (aerated) {
        using Haruka::World::Water::WaterMaterial;
        c.aerationShear = WaterMaterial::kAerationShear; c.aerationGain = WaterMaterial::kAerationGain;
        c.aerationSpray = WaterMaterial::kAerationSpray; c.aerationLife = WaterMaterial::kAerationLife;
        c.aerationSprayV = WaterMaterial::kAerationSprayV;
    }
    std::vector<float> foamField;
    const float L = (float)lam, T = (float)std::sqrt(lam);
    c.dx *= L; c.dt *= T; c.fillLevel *= L;
    for (auto& b : c.bed) b *= L;
    seconds *= T;
    if (zonePerPeriod > 0.0) {   // periodo de la solitaria: su largo efectivo (2·4/κ) a su celeridad
        const double h0 = c.fillLevel, H0 = Hrel * h0;
        const double per = (8.0 / std::sqrt(3.0 * H0 / (4.0 * h0 * h0 * h0))) / std::sqrt(9.81 * (h0 + H0));
        c.zoneRelaxRate = (float)(zonePerPeriod / per);
    }
    ApicFluid f;
    if (!f.init(g_dev, c)) return r;
    const float band = 0.5f * L;
    f.setInflowColumns(band);
    const double h = c.fillLevel, H = Hrel * h, g = 9.81;
    const double kap = std::sqrt(3.0 * H / (4.0 * h * h * h)), cel = std::sqrt(g * (h + H));
    const double x0 = -4.0 / kap;                      // la cresta empieza fuera: entra entera, sin escalón
    const int keep = (int)std::lround(band / c.dx) + 4;
    std::vector<float> eta((size_t)c.nx * c.nz, 0.0f);
    std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
    const int perUpdate = 2;                           // la entrada se rehace cada 2 pasos (8 ms)
    const int perRead = (int)std::lround(0.05 * T / c.dt);
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<ApicFluid::ParticleState> ps;
    int sinceRead = 0;
    // LA PELÍCULA: el perfil de TODO el tanque cada 0,5·√λ s, apilado (de arriba abajo) en una imagen.
    std::vector<std::vector<unsigned char>> film;
    double nextFilm = 0.0;
    r.stX = { 1.5, 2.5, 4.0, 5.5, 7.0, 8.5, 9.5 };
    for (auto& x : r.stX) x *= lam;
    r.stH.assign(r.stX.size(), 0.0);
    for (double t = 0.0; t < seconds; t += perUpdate * c.dt) {
        if (aerated) f.setAerationActive(t > Haruka::World::Water::WaterMaterial::kAerationSettleS * T);
        const int fed = zonePerPeriod > 0.0 ? c.nx : keep;
        for (int q = 0; q < fed; ++q) {
            const double x = (q + 0.5) * c.dx, xi = kap * (x - x0 - cel * t);
            const double sech = 1.0 / std::cosh(xi), e = H * sech * sech;
            const double u = cel * e / (h + e);                                   // Boussinesq: u = c·η/(h + η)
            const double w = 2.0 * kap * cel * e * std::tanh(xi);                 // ∂η/∂t en la superficie
            for (int k = 0; k < c.nz; ++k) {
                const size_t cc = (size_t)k * c.nx + q;
                const bool dry = h + e <= c.bed[cc];                              // la orilla: fuera no hay agua
                eta[cc] = (float)std::max(h + e, (double)c.bed[cc]);
                vel[cc] = dry ? glm::vec3(0.0f) : glm::vec3((float)u, (float)w, 0.0f);
            }
        }
        f.updateInflowColumns(eta, vel);
        advance(f, perUpdate);
        sinceRead += perUpdate;
        if (sinceRead < perRead) continue;
        sinceRead = 0;
        if (!f.readParticles(ps)) break;
        const Occupancy o = occupancy(ps, c);
        const Pocket p = findPocket(o, c, 8);
        if (p.lengthM > r.best.lengthM) { r.best = p; r.bestT = f.simTime(); r.atBest = ps; }
        if (r.firstX < 0.0 && p.lengthM > 0.0) { r.firstX = p.xM; r.firstT = f.simTime(); }
        if (aerated && f.readField(foamField, true)) {
            // THE OVERTURN SEEN IN THE DRAWN FIELD: air with water ABOVE it and above REST can only be the lip of
            // an overturning crest (the tube). Air trapped BELOW rest is the spurious bubble forbidden before
            // breaking.
            if (r.firstX < 0.0) {
                const glm::ivec3 d = f.fieldDims();
                const int jRest = (int)std::ceil(h / c.dx);
                for (int k = 0; k < d.z && r.firstX < 0.0; ++k) for (int i = 0; i < d.x && r.firstX < 0.0; ++i) {
                    auto wet = [&](int j) { return foamField[((size_t)k * d.y + j) * d.x + i] >= 0.5f; };
                    int top = -1;
                    for (int j = d.y - 1; j >= 0; --j) if (wet(j)) { top = j; break; }
                    for (int j = jRest; j + 2 <= top; ++j) if (!wet(j)) { r.firstX = i * c.dx; r.firstT = f.simTime(); break; }
                }
            }
            const int nf = countVisibleFoam(foamField, f.fieldDims(), 0.3f, nullptr);
            int& slot = r.firstX < 0.0 ? r.foamBefore : r.foamAfter;
            slot = std::max(slot, nf);
            if (r.firstX >= 0.0) looseSpeeds(f, c, r.looseAfter);
            if (r.firstX < 0.0) {   // antes de romper no hay aire dentro: por zonas (banda de entrada · interior · extremo de tierra)
                const glm::ivec3 d = f.fieldDims();
                const int iBand = (int)std::ceil(band / c.dx) + 2;
                int nb = 0, ni = 0, ne = 0;
                for (int k = 0; k < d.z; ++k) for (int i = 0; i < d.x; ++i) {
                    const float bed = std::max(c.bed[(size_t)k * c.nx + std::min(i, c.nx - 1)], c.bed[(size_t)k * c.nx + std::max(i - 1, 0)]);
                    const int jBed = (int)std::ceil(bed / c.dx) + 1;
                    auto wet = [&](int j) { return foamField[((size_t)k * d.y + j) * d.x + i] >= 0.5f; };
                    int top = -1;
                    for (int j = d.y - 1; j >= 0; --j) if (wet(j)) { top = j; break; }
                    for (int j = std::max(jBed, 1); j + 2 <= top; ++j) if (!wet(j)) {
                        (i <= iBand ? nb : i >= d.x - 3 ? ne : ni)++;
                        // `APIC_BREAK_WHERE=1` (diagnóstico): dónde está, con el lecho y la cima de la columna.
                        static const bool s_where = std::getenv("APIC_BREAK_WHERE") != nullptr;
                        if (s_where && i > iBand && i < d.x - 3)
                            std::printf("        [rompiente burbuja] t %.2f s · i %d j %d k %d · lecho %.3f m (j %d) · cima j %d · campo %.2f (abajo %.2f, arriba %.2f)\n",
                                        f.simTime(), i, j, k, bed, jBed, top, foamField[((size_t)k * d.y + j) * d.x + i],
                                        foamField[((size_t)k * d.y + j - 1) * d.x + i], foamField[((size_t)k * d.y + j + 1) * d.x + i]);
                    }
                }
                r.bubBand = std::max(r.bubBand, nb); r.bubInner = std::max(r.bubInner, ni); r.bubEnd = std::max(r.bubEnd, ne);
            }
        }
        if (f.simTime() >= nextFilm) {
            nextFilm += 0.5 * T;
            std::vector<unsigned char> row((size_t)o.nx * o.ny * 3, 0);
            for (int j = 0; j < o.ny; ++j)
                for (int i = 0; i < o.nx; ++i) {
                    unsigned char* px = &row[((size_t)(o.ny - 1 - j) * o.nx + i) * 3];
                    if ((j + 0.5f) * c.dx < c.bed[(size_t)i]) { px[0] = 194; px[1] = 170; px[2] = 120; }
                    else if (o.wet(i, j, 8)) { px[0] = 40; px[1] = 110; px[2] = 200; }
                    else if (o.wet(i, j, 1)) { px[0] = 200; px[1] = 225; px[2] = 245; }
                }
            film.push_back(std::move(row));
        }
        for (size_t q = 0; q < r.stX.size(); ++q) {
            const int i = (int)(r.stX[q] / c.dx);
            const double still = std::max((double)c.fillLevel, (double)c.bed[(size_t)i]);
            r.stH[q] = std::max(r.stH[q], surfaceAt(o, c, i, 8) - still);
        }
    }
    r.secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (const auto& p : ps) if (!std::isfinite(p.x.x) || p.x.y < -0.01f) ++r.lost;
    if (!film.empty()) {
        const int W = c.nx, Hf = c.ny + 2;
        std::vector<unsigned char> img((size_t)W * Hf * film.size() * 3, 255);
        for (size_t fr = 0; fr < film.size(); ++fr)
            std::memcpy(&img[(size_t)fr * Hf * W * 3], film[fr].data(), film[fr].size());
        const char* dir = std::getenv("HARUKA_SHOT_DIR");
        const std::string path = std::string(dir ? dir : "build/crashlogs") + "/" +
                                 ((g_dev->backend() == Backend::Vulkan) ? "vk_" : "gl_") + "rollo_" + shotTag + "_pelicula.png";
        if (Haruka::IO::writePNG(path, W, Hf * (int)film.size(), 3, img.data()))
            std::printf("    pelicula: %s (%zu cuadros cada %.1f s, x 0..%.0f m)\n", path.c_str(), film.size(), 0.5 * T, c.nx * c.dx);
    }

    // LA IMAGEN DE LA ROMPIENTE: el perfil de lado en el momento del tubo más largo (o el último), ×3, recortado a
    // 4 m alrededor del tubo. Agua azul, aire negro, fondo arena.
    const std::vector<ApicFluid::ParticleState>& shot = r.atBest.empty() ? ps : r.atBest;
    if (!shot.empty()) {
        const Occupancy o = occupancy(shot, c);
        const int cx = r.best.lengthM > 0.0 ? (int)(r.best.xM / c.dx) : o.nx - 200;
        const int i0 = std::clamp(cx - 80, 0, o.nx - 160), wI = 160, S = 4;
        const int W = wI * S, Hh = o.ny * S;
        std::vector<unsigned char> img((size_t)W * Hh * 3, 0);
        for (int y = 0; y < Hh; ++y)
            for (int x = 0; x < W; ++x) {
                const int i = i0 + x / S, j = o.ny - 1 - y / S;
                unsigned char* px = &img[((size_t)y * W + x) * 3];
                if ((j + 0.5f) * c.dx < c.bed[(size_t)i]) { px[0] = 194; px[1] = 170; px[2] = 120; }
                else if (o.wet(i, j, 8)) { px[0] = 40; px[1] = 110; px[2] = 200; }
                else if (o.wet(i, j, 1)) { px[0] = 200; px[1] = 225; px[2] = 245; }   // espuma: pocas partículas
            }
        const char* dir = std::getenv("HARUKA_SHOT_DIR");
        const std::string path = std::string(dir ? dir : "build/crashlogs") + "/" +
                                 ((g_dev->backend() == Backend::Vulkan) ? "vk_" : "gl_") + "rollo_" + shotTag + ".png";
        if (Haruka::IO::writePNG(path, W, Hh, 3, img.data())) std::printf("    imagen: %s (x %.2f..%.2f m)\n", path.c_str(), i0 * c.dx, (i0 + wI) * c.dx);
    }
    return r;
}
} // namespace

// ── ESPUMA FALSA EN AGUA QUE NO ROMPE (17-11, Andoni: "sin capturas, analítico") ────────────────────────────────────────
// En el juego (31.0899,126.0716, viento 2,5 m/s, ola de fuera rms 0,02-0,19 m) la franja pinta ESPUMA (aireación ≥ 0,3 en la
// superficie, donde `ocean_shade` empieza a dibujarla) en 10-140 columnas de 2828, con aireación de hasta 0,96, sin que nada
// rompa: las "manchas claras en línea". Lo esperado, acotado: la franja del juego (celdas de 0,12 m, 1,5 m de agua, la
// aireación del agua, siembra quieta 4 s sin espuma, atada al mar en toda su zona) con una ola de Airy que NO rompe
// (H/h ≤ 0,13) no tiene NI UNA columna de espuma visible. Además, para saber QUÉ la hace, se repite apagando cada término.
/// Columnas cuya superficie dibujada lleva aireación ≥ `thr` (el nodo de agua más alto y el de encima, como la malla).
int countVisibleFoam(const std::vector<float>& field, glm::ivec3 d, float thr, float* aerMax) {
    const float* aer = field.data() + (size_t)d.x * d.y * d.z;
    int n = 0;
    for (int k = 0; k < d.z; ++k) for (int i = 0; i < d.x; ++i) {
        int top = -1;
        for (int j = d.y - 1; j >= 0; --j) if (field[((size_t)k * d.y + j) * d.x + i] >= 0.5f) { top = j; break; }
        if (top < 0) continue;
        const size_t q = ((size_t)k * d.y + top) * d.x + i;
        const float a = std::max(aer[q], top + 1 < d.y ? aer[q + d.x] : 0.0f);
        if (aerMax) *aerMax = std::max(*aerMax, a);
        if (a >= thr) ++n;
    }
    return n;
}
/// Las partículas que `apic_fluid.comp` cuenta como ROCIADA (celda de aire, < 1/4 de su agua, ninguna vecina de agua): sus
/// velocidades (m/s), para ver qué separa una gota de una rompiente del ruido de una superficie que se mueve.
void looseSpeeds(ApicFluid& f, const ApicFluid::Config& c, std::vector<float>& out) {
    std::vector<ApicFluid::ParticleState> ps; std::vector<float> faces; std::vector<uint32_t> types;
    if (!f.readParticles(ps) || !f.readGrid(faces, types)) return;
    std::vector<int> cnt((size_t)c.nx * c.ny * c.nz, 0);
    auto cell = [&](int i, int j, int k) { return ((size_t)k * c.ny + j) * c.nx + i; };
    auto idx = [&](const glm::vec3& x, int& i, int& j, int& k) {
        i = (int)std::floor(x.x / c.dx); j = (int)std::floor(x.y / c.dx); k = (int)std::floor(x.z / c.dx);
        return i >= 0 && i < c.nx && j >= 0 && j < c.ny && k >= 0 && k < c.nz; };
    for (const auto& p : ps) { int i, j, k; if (idx(p.x, i, j, k)) ++cnt[cell(i, j, k)]; }
    for (const auto& p : ps) {
        int i, j, k;
        if (!idx(p.x, i, j, k) || types[cell(i, j, k)] != 0u || cnt[cell(i, j, k)] >= 0.25 * c.perCell) continue;
        bool wetNb = false;
        for (int q = 0; q < 6 && !wetNb; ++q) {
            int a = i, b = j, e = k; (q < 2 ? a : q < 4 ? b : e) += (q & 1) ? -1 : 1;
            if (b < 0 || b >= c.ny) continue;
            if (c.periodicZ) e = (e + c.nz) % c.nz; else if (e < 0 || e >= c.nz) continue;
            if (a < 0 || a >= c.nx) continue;
            wetNb = types[cell(a, b, e)] == 1u;
        }
        if (!wetNb) out.push_back(glm::length(p.v));
    }
}
void printSpeeds(const char* name, std::vector<float> v) {
    if (v.empty()) { std::printf("      %s: ninguna gota suelta\n", name); return; }
    std::sort(v.begin(), v.end());
    auto q = [&](double f) { return v[std::min(v.size() - 1, (size_t)(f * v.size()))]; };
    std::printf("      %s: %zu gotas sueltas · |v| min %.2f · p10 %.2f · p50 %.2f · p90 %.2f · p99 %.2f · max %.2f m/s\n", name, v.size(), v.front(), q(0.1), q(0.5), q(0.9), q(0.99), v.back());
}
struct CalmFoamRun { int foamMax = 0; double foamMean = 0.0; float aerMax = 0.0f; int reads = 0; std::vector<float> loose;
                     int bubblesMax = 0, dryMax = 0, failedReads = 0; };
/// `narrow`: la franja que el juego coloca tras el arranque, orientada con el oleaje (`[Liquido] franja colocada: 37.0 m x 1.0 m,
/// 308 x 21 x 8 celdas`, lecho de 0,23 a 0,89 m); si no, la primera (12 m x 3,4 m, lecho de 0,36 a 0,65 m).
/// `gameFeed`: el agua de fuera entra COMO EN EL JUEGO (`LiquidPatch::sampleSea`): muestreada cada 1 m (8 celdas) e interpolada,
/// sin velocidad vertical. Si no, analítica en cada celda con su w = ∂η/∂t.
CalmFoamRun runCalmFoam(double a, double T, float spray, float gain, bool resample, bool narrow = false, bool gameFeed = false) {
    using Haruka::World::Water::WaterMaterial;
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.12f; c.nx = narrow ? 308 : 101; c.ny = 21; c.nz = narrow ? 8 : 28;   // la franja del juego en ese sitio
    c.dt = std::min(1.0f / 60.0f, 0.5f * c.dx / 3.0f);
    c.pressureIters = 40;
    c.aerationShear = WaterMaterial::kAerationShear; c.aerationGain = gain;
    c.aerationSpray = spray; c.aerationLife = WaterMaterial::kAerationLife; c.aerationSprayV = WaterMaterial::kAerationSprayV;
    c.resample = resample;
    const double h = 1.5, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T;
    c.fillLevel = (float)h;
    // EL LECHO DEL JUEGO en ese sitio (`[Liquido] franja ... lecho de 0,36 a 0,65 m sobre el fondo`): rampa hacia tierra.
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = narrow ? 0.23f + 0.66f * (i + 0.5f) / c.nx : 0.36f + 0.29f * (i + 0.5f) / c.nx;
    c.zoneRelaxRate = (float)(kStripZoneRelaxPerPeriod / T);
    double k = om * om / g;
    for (int it = 0; it < 60; ++it) k = om * om / (g * std::tanh(k * h));
    const double cg = 0.5 * om / k * (1.0 + 2.0 * k * h / std::sinh(2.0 * k * h)), ramp = 2.0 * T;
    const double uSurf = a * om / std::tanh(k * h);
    auto env = [&](double x, double t) { const double tt = t - x / cg; return tt <= 0.0 ? 0.0 : std::min(1.0, tt / ramp); };
    CalmFoamRun r;
    ApicFluid f;
    if (!f.init(g_dev, c)) return r;
    f.setInflowColumns((float)(c.nx * c.dx * 0.15));         // `kInflowBand` de la franja
    std::vector<float> eta((size_t)c.nx * c.nz, (float)h), surf, field;
    std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
    ApicFluid::LevelLoop levelLoop;
    const int perSample = std::max(1, (int)std::lround(0.05 / c.dt));
    static const double s_tEnd = std::getenv("APIC_FOAM_T") ? std::atof(std::getenv("APIC_FOAM_T")) : 60.0;
    int tick = 0;
    std::vector<double> prof; int profN = 0;
    for (double t = 0.0; t < s_tEnd; t += perSample * c.dt) {
        f.setAerationActive(t > WaterMaterial::kAerationSettleS);
        const int stride = gameFeed ? std::max(1, (int)std::lround(1.0 / c.dx)) : 1;
        for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < c.nx; ++i) {
            // Los nodos de muestreo (cada `stride`, el último en nx-1) y la mezcla lineal entre ellos, como `sampleSea`.
            const int i0 = std::min((i / stride) * stride, c.nx - 1), i1 = std::min(i0 + stride, c.nx - 1);
            const double u = i1 > i0 ? double(i - i0) / double(i1 - i0) : 0.0;
            auto at = [&](int ii) { const double x = (ii + 0.5) * c.dx, e = env(x, t), ph = om * t - k * x;
                                    return glm::dvec3(h + e * a * std::sin(ph), e * uSurf * std::sin(ph), e * a * om * std::cos(ph)); };
            const glm::dvec3 q = gameFeed ? glm::mix(at(i0), at(i1), u) : at(i);
            const size_t cc = (size_t)kz * c.nx + i;
            eta[cc] = (float)q.x;
            static const bool s_noVy = std::getenv("APIC_FOAM_NOVY") != nullptr;   // depuración: sin la vertical
            vel[cc] = glm::vec3((float)q.y, gameFeed || s_noVy ? 0.0f : (float)q.z, 0.0f);
            // `APIC_FOAM_RETURN=1`: con la CONTRACORRIENTE que devuelve el transporte de Stokes (playa cerrada: flujo medio 0):
            // −⟨η·u⟩/h = −a·uSurf/(2h), en toda la columna, con la misma envolvente.
            static const bool s_ret = std::getenv("APIC_FOAM_RETURN") != nullptr;
            if (s_ret) { const double e = env((i + 0.5) * c.dx, t); vel[cc].x -= (float)(e * e * a * uSurf / (2.0 * h)); }
        }
        f.updateInflowColumns(eta, vel);
        advance(f, perSample);
        if (!f.readSurface(surf)) continue;
        double m = 0.0; int mn = 0;
        for (size_t q = 0; q < surf.size() && q < eta.size(); ++q) { m += surf[q] - eta[q]; ++mn; }
        levelLoop.drive(f, m / std::max(mn, 1), perSample * c.dt);
        // `APIC_FOAM_LEVEL=1`: el nivel medio (superficie − reposo, sin la ola: media de los últimos 20 s) por tramos de x.
        if (std::getenv("APIC_FOAM_LEVEL") && t > s_tEnd - 20.0) {
            if (prof.empty()) prof.assign(8, 0.0);
            for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < c.nx; ++i) prof[(size_t)i * 8 / c.nx] += surf[(size_t)kz * c.nx + i] - h;
            ++profN;
        }
        if (std::getenv("APIC_FOAM_WHEN") && (tick + 1) % 100 == 0) {
            ApicFluid::MassCounters mc; f.readMassCounters(mc);
            std::printf("        t %4.1f s · nivel %+.1f mm · masa %+.3f mm/s · borde +%lld -%lld · remuestreo +%lld -%lld · permisos de quitar %lld\n",
                        t, 1e3 * levelLoop.errSmooth, 1e3 * levelLoop.massRate, (long long)mc.edgeIn, (long long)mc.edgeOut,
                        (long long)mc.resampleAdd, (long long)mc.resampleRemove, (long long)mc.budget);
        }
        if (++tick % 10 == 0 && f.readField(field, true)) {
            // Una lectura VACÍA (ni un nodo con agua en un tanque lleno) era `readField` copiando con `Device::copyBuffer`, que en
            // Vulkan sale antes que el `buildField` del mismo frame (17-11, arreglado): se cuenta y el test la prohíbe.
            { const glm::ivec3 d0 = f.fieldDims(); size_t wet = 0;
              for (size_t q = 0; q < (size_t)d0.x * d0.y * d0.z; ++q) wet += field[q] >= 0.5f;
              if (wet == 0) { ++r.failedReads; continue; } }
            const int n = countVisibleFoam(field, f.fieldDims(), 0.3f, &r.aerMax);
            r.foamMax = std::max(r.foamMax, n); r.foamMean += n; ++r.reads;
            // `APIC_FOAM_WHEN=1`: cuándo y dónde sale la espuma (columnas i con aireación ≥ 0,3 en la cima) y cómo va el lazo.
            if (n > 0 && std::getenv("APIC_FOAM_WHEN")) {
                const glm::ivec3 d0 = f.fieldDims(); const float* aer = field.data() + (size_t)d0.x * d0.y * d0.z;
                int iMin = d0.x, iMax = -1, jTop = -1;
                for (int kk = 0; kk < d0.z; ++kk) for (int ii = 0; ii < d0.x; ++ii) {
                    int top = -1;
                    for (int jj = d0.y - 1; jj >= 0; --jj) if (field[((size_t)kk * d0.y + jj) * d0.x + ii] >= 0.5f) { top = jj; break; }
                    if (top < 0) continue;
                    const size_t q = ((size_t)kk * d0.y + top) * d0.x + ii;
                    if (std::max(aer[q], top + 1 < d0.y ? aer[q + d0.x] : 0.0f) >= 0.3f) { iMin = std::min(iMin, ii); iMax = std::max(iMax, ii); jTop = std::max(jTop, top); }
                }
                ApicFluid::MassCounters mc; f.readMassCounters(mc);
                std::printf("        espuma t %.1f s: %d columnas · x %.2f-%.2f m (de %.1f) · cima j %d · nivel %+.1f mm · masa %+.3f mm/s · remuestreo +%lld -%lld\n",
                            t, n, iMin * c.dx, iMax * c.dx, c.nx * c.dx, jTop, 1e3 * levelLoop.errSmooth, 1e3 * levelLoop.massRate,
                            (long long)mc.resampleAdd, (long long)mc.resampleRemove);
            }
            const glm::ivec3 d = f.fieldDims();
            // Como el contador del juego (`LiquidPatch::probeCurl`, `HARUKA_LIQUID_BUBBLES`): sin los nodos del lecho ni el primero sobre él.
            int dry = 0, bub = 0;
            for (int k = 0; k < d.z; ++k) for (int i = 0; i < d.x; ++i) {
                const float bed = std::max(c.bed[(size_t)k * c.nx + std::min(i, c.nx - 1)], c.bed[(size_t)k * c.nx + std::max(i - 1, 0)]);
                const int jBed = (int)std::ceil(bed / c.dx) + 1;
                auto wet = [&](int j) { return field[((size_t)k * d.y + j) * d.x + i] >= 0.5f; };
                int top = -1;
                for (int j = d.y - 1; j >= 0; --j) if (wet(j)) { top = j; break; }
                if (top < jBed) { ++dry; continue; }
                for (int j = std::max(jBed, 1); j + 2 <= top; ++j) if (!wet(j)) {
                    ++bub;
                    if (std::getenv("APIC_FOAM_WHERE") && bub <= 4)
                        std::printf("        burbuja t %.1f s: i %d j %d k %d · lecho j %d (%.2f m) · cima j %d · campo %.2f\n", t, i, j, k, jBed, bed, top,
                                    field[((size_t)k * d.y + j) * d.x + i]);
                }
            }
            r.bubblesMax = std::max(r.bubblesMax, bub);
            r.dryMax = std::max(r.dryMax, dry);
            if (tick % 40 == 0) looseSpeeds(f, c, r.loose);
        }
    }
    if (r.reads) r.foamMean /= r.reads;
    // `APIC_FOAM_LEVEL=1`: el nivel medio (franja − de fuera, filtrado) y el agua total al final: ¿la ola casi rompe porque hay
    // más agua que con el remuestreo de serie (que la pierde)?
    if (std::getenv("APIC_FOAM_LEVEL")) {
        std::vector<ApicFluid::ParticleState> ps; double m = 0.0;
        if (f.readParticles(ps)) for (const auto& q : ps) m += q.m;
        std::printf("      nivel: error filtrado %+.4f m · agua total %.0f (de %d partículas) · ganancia %.4f\n",
                    levelLoop.errSmooth, m, (int)ps.size(), f.config().densityGain);
        std::printf("      nivel medio por tramos de x (mm, últimos 20 s):");
        for (int q = 0; q < (int)prof.size(); ++q) std::printf(" %+.1f", 1e3 * prof[q] / std::max(profN, 1) / (c.nz * c.nx / 8.0));
        std::printf("\n");
    }
    return r;
}

void testApicFluidCalmFoam() {
    BEGIN("liquido APIC: la franja del juego con una ola que NO rompe no pinta espuma (ni una columna con aireacion >= 0,3)");
    using Haruka::World::Water::WaterMaterial;
    const float S = WaterMaterial::kAerationSpray, G = WaterMaterial::kAerationGain;
    // `repeats` > 1: caso MARGINAL (20-11: el mar de fondo de 20 cm llega a 0,6 m de fondo con H 0,4 m, al borde de romper; un
    // cambio pequeño de la entrada hace espuma en cualquiera de los dos remuestreos). Se corre N veces (las ejecuciones ya varían:
    // atómicos) y se pide lo ESTADÍSTICO: espuma, burbujas o secas en como mucho 1 de cada 5, y la MEDIANA de la aireación máxima
    // con margen. `APIC_FOAM_REPEATS` cambia N.
    struct Case { const char* name; double a, T; float spray, gain; bool resample; bool checked; bool narrow = false; bool gameFeed = false; int repeats = 1; };
    const Case cases[] = {
        { "calma (a 0)",                    0.00, 3.0, S,    G,    true,  true  },
        { "ola de 3 cm, T 3 s",             0.03, 3.0, S,    G,    true,  true  },
        { "ola de 10 cm, T 4 s (H/h 0,13)", 0.10, 4.0, S,    G,    true,  true  },
        { "mar de fondo 20 cm, T 6,8 s",    0.20, 6.8, S,    G,    true,  true  },
        // A wave that does NOT break in this band: 12 cm (~70% of Weggel's limit at this depth).
        { "37x1 m, mar de fondo 12 cm",     0.12, 6.8, S,    G,    true,  true,  true, false, 5 },
        { "37x1 m, ola de 10 cm, T 4 s",    0.10, 4.0, S,    G,    true,  true,  true },
        { "37x1 m, 20 cm, entrada del juego", 0.20, 6.8, S,  G,    true,  true,  true, true, 5 },
        { "37x1 m, 10 cm, entrada del juego", 0.10, 4.0, S,  G,    true,  true,  true, true },
        { "  10 cm sin rociada",            0.10, 4.0, 0.0f, G,    true,  false },
        { "  10 cm sin desgarro",           0.10, 4.0, S,    0.0f, true,  false },
        { "  10 cm sin remuestreo",         0.10, 4.0, S,    G,    false, false },
    };
    // `APIC_FOAM_CASE=<texto>`: solo los casos cuyo nombre lo contiene (y sin la rompiente; `rompiente`: solo ella).
    static const char* s_case = std::getenv("APIC_FOAM_CASE");
    for (const Case& cs : cases) {
        if (s_case && !std::strstr(cs.name, s_case)) continue;
        static const int s_rep = std::getenv("APIC_FOAM_REPEATS") ? std::max(1, std::atoi(std::getenv("APIC_FOAM_REPEATS"))) : 0;
        const int reps = cs.repeats > 1 && s_rep > 0 ? s_rep : cs.repeats;
        if (reps > 1) {
            int foamRuns = 0, bubbleRuns = 0, dryRuns = 0, failed = 0;
            std::vector<float> aers;
            for (int rep = 0; rep < reps; ++rep) {
                const auto t0 = std::chrono::steady_clock::now();
                const CalmFoamRun r = runCalmFoam(cs.a, cs.T, cs.spray, cs.gain, cs.resample, cs.narrow, cs.gameFeed);
                const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                std::printf("    %-32s · %d/%d · espuma visible max %4d media %6.1f · aireacion max %.2f · burbujas max %d · secas max %d · %d lecturas (%d vacias) · %.0f s\n",
                            cs.name, rep + 1, reps, r.foamMax, r.foamMean, r.aerMax, r.bubblesMax, r.dryMax, r.reads, r.failedReads, secs);
                foamRuns += r.reads > 0 && r.foamMax > 0; bubbleRuns += r.bubblesMax > 0; dryRuns += r.dryMax > 0;
                failed += r.failedReads + (r.reads == 0);
                aers.push_back(r.aerMax);
            }
            std::sort(aers.begin(), aers.end());
            const float median = aers[aers.size() / 2];
            const int allowed = reps / 5;
            std::printf("    %-32s · %d ejecuciones: con espuma %d · con burbujas %d · con secas %d · aireacion max mediana %.2f (de %.2f a %.2f)\n",
                        cs.name, reps, foamRuns, bubbleRuns, dryRuns, median, aers.front(), aers.back());
            CHECK(failed == 0, (std::string("ninguna lectura del campo vacia: ") + cs.name).c_str());
            CHECK(foamRuns <= allowed, (std::string("sin espuma en agua que no rompe (como mucho 1 de cada 5): ") + cs.name).c_str());
            CHECK(bubbleRuns <= allowed, (std::string("sin burbujas dibujadas (como mucho 1 de cada 5): ") + cs.name).c_str());
            CHECK(dryRuns == 0, (std::string("sin columnas secas: ") + cs.name).c_str());
            CHECK(median <= 0.15f, (std::string("aireacion con margen (mediana <= 0,15, se pinta desde 0,3): ") + cs.name).c_str());
            continue;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const CalmFoamRun r = runCalmFoam(cs.a, cs.T, cs.spray, cs.gain, cs.resample, cs.narrow, cs.gameFeed);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("    %-32s · espuma visible max %4d media %6.1f columnas de %d · aireacion max %.2f · burbujas max %d · secas max %d · %d lecturas (%d vacias) · %.0f s\n",
                    cs.name, r.foamMax, r.foamMean, cs.narrow ? 308 * 8 : 101 * 28, r.aerMax, r.bubblesMax, r.dryMax, r.reads, r.failedReads, secs);
        printSpeeds(cs.name, r.loose);
        if (cs.checked) CHECK(r.reads > 0 && r.foamMax == 0, (std::string("sin espuma en agua que no rompe: ") + cs.name).c_str());
        // WITH MARGIN: not grazing the 0.3 paint threshold (0.25-0.35 was flaky).
        CHECK(r.failedReads == 0, (std::string("ninguna lectura del campo vacia: ") + cs.name).c_str());
        if (cs.checked) CHECK(r.reads > 0 && r.bubblesMax == 0, (std::string("sin burbujas dibujadas: ") + cs.name).c_str());
        if (cs.checked) CHECK(r.reads > 0 && r.dryMax == 0, (std::string("sin columnas secas: ") + cs.name).c_str());
        if (cs.checked) CHECK(r.reads > 0 && r.aerMax <= 0.15f, (std::string("aireacion con margen (<= 0,15, se pinta desde 0,3): ") + cs.name).c_str());
    }
    if (s_case && std::strcmp(s_case, "rompiente") != 0) return;   // (`APIC_FOAM_CASE=rompiente`: solo ella)
    // Y LO CONTRARIO: donde SÍ rompe (la solitaria del banco del rollo, H/h 0,4 en la playa 1:15, a la escala de la franja:
    // celdas de 0,12 m), la espuma sale, y sale DESPUÉS del vuelco, no antes.
    const double lam = 0.12 / 0.025;
    const RolloRun br = runRollo(0.4, 7.0, "espuma", lam, 0.0, true);
    std::printf("    rompiente (solitaria H/h 0,4, celdas 0,12 m) · primer vuelco en x %.1f m t %.1f s · espuma visible max %d antes · %d despues · %.0f s\n",
                br.firstX, br.firstT, br.foamBefore, br.foamAfter, br.secs);
    printSpeeds("rompiente, tras el vuelco", br.looseAfter);
    std::printf("    rompiente, burbujas dibujadas ANTES del vuelco: banda de entrada %d · interior %d · extremo %d\n", br.bubBand, br.bubInner, br.bubEnd);
    CHECK(br.bubBand == 0, "la ola entra por la banda sin burbujas");
    CHECK(br.bubInner == 0, "antes de romper, sin burbujas dentro");
    CHECK(br.firstX > 0.0, "la solitaria rompe");
    CHECK(br.foamAfter > 0, "donde rompe hay espuma");
    CHECK(br.foamBefore == 0, "antes de romper no hay espuma");
}


void testApicFluidRollo() {
    BEGIN("liquido APIC: olas ANALITICAS de 0,5 m, 5 m y 20 m que entran por el borde rompen en TUBO donde dice la teoria; la pequena no");
    // Three scales: the same 1:15 beach with the wave at 0.4 of the depth, Froude-scaled: depth 1.25 /
    // 12.5 / 50 m. Theory scales the same; the liquid must too.
    const double Hrel = 0.4, s = 1.0 / 15.0;
    struct Caso { double H; const char* tag; };
    for (const Caso& k : { Caso{ 0.5, "0p5m" }, Caso{ 5.0, "5m" }, Caso{ 20.0, "20m" } }) {
        const double lam = k.H / (Hrel * 0.5), h = 0.5 * lam, beachX0 = 2.5 * lam, shoreX = beachX0 + h / s;
        const double S0 = 1.521 * s / std::sqrt(Hrel), idx = 0.841 * std::exp(6.421 * S0);   // Grilli et al. 1997
        const double hb = std::pow(k.H * std::pow(h, 0.25) / idx, 0.8), xb = beachX0 + (h - hb) / s;
        std::printf("    == ola de %.1f m (fondo %.2f m, celda %.3f m) ==\n", k.H, h, 0.025 * lam);
        std::printf("    ANALITICO (Grilli 1997): rompe con H/h %.2f, en x %.1f m (fondo %.2f m) · S0 %.2f -> %s · orilla en x %.1f m\n",
                    idx, xb, hb, S0, (S0 > 0.025 && S0 < 0.3) ? "VOLUTA" : (S0 >= 0.3 ? "oscilante" : "decreciente"), shoreX);
        const RolloRun r = runRollo(Hrel, 7.0, k.tag, lam);
        std::printf("    RHI: primer vuelco en x %.1f m (t %.1f s; teoria %.1f, %+.1f %% de la playa) · tubo %.2f m de largo, %.2f m de alto, en x %.1f m · %.1f s de GPU\n",
                    r.firstX, r.firstT, xb, 100.0 * (r.firstX - xb) / (shoreX - beachX0), r.best.lengthM, r.best.gapM, r.best.xM, r.secs);
        for (size_t q = 0; q < r.stX.size(); ++q) {
            const double x = r.stX[q], hx = x > beachX0 ? h - (x - beachX0) * s : h;
            const double green = std::min(k.H * std::pow(h / std::max(hx, 1e-3 * lam), 0.25), idx * hx);
            std::printf("      x %6.1f m (fondo %6.2f m): cresta %6.2f m · Green hasta Grilli %6.2f m (%+.0f %%)\n",
                        x, hx, r.stH[q], green, 100.0 * (r.stH[q] / green - 1.0));
        }
        CHECK(r.lost == 0, "nada se escapa ni se vuelve NaN");
        CHECK(r.best.lengthM >= 0.075 * lam, "hay TUBO: agua sobre un bolsillo de aire en >= 3 columnas seguidas");
        CHECK(r.firstX > 0.0 && std::abs(r.firstX - xb) < 0.1 * (shoreX - beachX0), "el primer vuelco sale donde dice la teoria (10 % de la playa)");
        CHECK(r.best.xM >= r.firstX && r.best.xM <= shoreX + 0.02 * (shoreX - beachX0), "y el tubo cae despues, en la orilla como mucho");
    }
    // CON LA ZONA ATADA (16-11, la franja del juego): la de 0,5 m, alimentada en TODA su zona por la solitaria sin asomerar
    // (lo que da un nivel grueso). Si la relajación de zona no la deja libre al empinarse, no hay tubo.
    {
        const double lam = 0.5 / (Hrel * 0.5), h = 0.5 * lam, beachX0 = 2.5 * lam, shoreX = beachX0 + h / s;
        const double S0 = 1.521 * s / std::sqrt(Hrel), idx = 0.841 * std::exp(6.421 * S0);
        const double hb = std::pow(0.5 * std::pow(h, 0.25) / idx, 0.8), xb = beachX0 + (h - hb) / s;
        const RolloRun r = runRollo(Hrel, 7.0, "0p5m_zona", lam, kStripZoneRelaxPerPeriod);
        std::printf("    CON LA ZONA ATADA (%.0f por periodo): primer vuelco en x %.1f m (teoria %.1f, %+.1f %% de la playa) · tubo %.2f m de largo, %.2f m de alto, en x %.1f m · %.1f s de GPU\n",
                    kStripZoneRelaxPerPeriod, r.firstX, xb, 100.0 * (r.firstX - xb) / (shoreX - beachX0), r.best.lengthM, r.best.gapM, r.best.xM, r.secs);
        CHECK(r.lost == 0, "zona atada: nada se escapa ni se vuelve NaN");
        CHECK(r.best.lengthM >= 0.075 * lam, "zona atada: SIGUE habiendo tubo (la rotura es suya)");
        CHECK(r.firstX > 0.0 && std::abs(r.firstX - xb) < 0.1 * (shoreX - beachX0), "zona atada: el primer vuelco sale donde dice la teoria (10 % de la playa)");
    }
    // Contraprueba (a la escala de laboratorio): una ola pequeña no hace tubo.
    const RolloRun small = runRollo(0.1, 7.0, "pequena");
    std::printf("    contraprueba H/h 0,10: S0 %.2f · tubo %.3f m · %.1f s de GPU\n", 1.521 * s / std::sqrt(0.1), small.best.lengthM, small.secs);
    CHECK(small.lost == 0, "contraprueba: nada se escapa");
    CHECK(small.best.lengthM < 0.075, "contraprueba: la ola pequena NO hace tubo");
}

// ── 3D DE VERDAD: una playa con un CANAL ─────────────────────────────────────────────────────────
// Un metro de través (40 celdas): el fondo ondula de través, banco en los bordes y canal en medio
// (±7 cm). Un canal estrecho NO sirve: la ola (~3 m) lo rodea y el frente sigue recto — medido.
// Lo que solo sale en 3D: la misma ola rompe ANTES (más mar adentro) sobre los bancos que en el
// canal, porque allí el fondo es más alto. Ninguna parte del solver sabe que hay un canal.
namespace {
void waitGpu() {
    FenceHandle f{};
    if (Context* c = g_dev->beginFrame()) { c->memoryBarrier(); f = c->signalFence(); g_dev->endFrame(); }
    if (Context* c2 = g_dev->beginFrame()) { if (valid(f)) { c2->waitFence(f, 10000000000ull); c2->deleteFence(f); } g_dev->endFrame(); }
}
} // namespace

void testApicFluidChannel() {
    BEGIN("liquido APIC 3D: con bancos y canal de traves la ola rompe antes en los bancos que en el canal");
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.025f; c.nx = 460; c.ny = 40; c.nz = 40;          // 11,5 m × 1 m × 1 m
    c.dt = 0.004f;
    c.fillLevel = 0.5f;
    if (const char* e = std::getenv("APIC_IT")) c.pressureIters = std::atoi(e);
    const float zc = 0.5f;
    // Fondo ondulado de través: banco en z = 0 (y 1, periódico), canal en z = 0,5. ±0,07 m.
    auto channel = [&](float z) { return 0.07f * (1.0f - std::cos(6.2831853f * z)) - 0.07f; };
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        const float x = (i + 0.5f) * c.dx, z = (k + 0.5f) * c.dx;
        const float slope = x > 1.5f ? (x - 1.5f) / 15.0f : 0.0f;
        c.bed[(size_t)k * c.nx + i] = std::max(0.0f, slope - (x > 1.5f ? channel(z) * std::min(1.0f, (x - 1.5f) / 3.0f) : 0.0f));
    }
    c.wallStroke = 0.73f; c.wallT0 = 1.2f; c.wallTau = 0.35f;
    ApicFluid f;
    const bool ok = f.init(g_dev, c);
    CHECK(ok, "solver 3D creado");
    if (!ok) return;

    // Coste por paso, sin lecturas por medio.
    waitGpu();
    const auto t0 = std::chrono::steady_clock::now();
    advance(f, 100);
    waitGpu();
    const double msStep = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 100.0;

    // Hasta el tramo de rompiente sin leer; luego cada 0,05 s, por bandas de través.
    advance(f, (int)std::lround(3.0 / c.dt) - 100);
    // `edge`: la banda da la vuelta por el borde periódico (z < z1 o z > 1 − z1).
    struct Band { const char* name; bool edge; float z0, z1; double firstX = -1.0, firstT = -1.0, best = 0.0; };
    Band bands[2] = { { "bancos", true, 0.0f, 0.1f }, { "canal", false, 0.4f, 0.6f } };
    std::vector<ApicFluid::ParticleState> ps;
    int lost = 0;
    for (int s = 0; s < 50; ++s) {
        advance(f, (int)std::lround(0.05 / c.dt));
        if (!f.readParticles(ps)) break;
        // `APIC_DUMP=<carpeta>`: vista CENITAL (x, z) de la cota de la superficie, en PGM.
        if (const char* d = std::getenv("APIC_DUMP")) {
            std::vector<float> top((size_t)c.nx * c.nz, 0.0f);
            for (const auto& p : ps) {
                const int i = (int)(p.x.x / c.dx), k = (int)(p.x.z / c.dx);
                if (i >= 0 && i < c.nx && k >= 0 && k < c.nz) top[(size_t)k * c.nx + i] = std::max(top[(size_t)k * c.nx + i], p.x.y);
            }
            char path[512]; std::snprintf(path, sizeof path, "%s/apic3d_%03d.pgm", d, s);
            if (FILE* fp = std::fopen(path, "wb")) {
                std::fprintf(fp, "P5 %d %d 255\n", c.nx, c.nz);
                for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                    const float h = top[(size_t)k * c.nx + i] - c.bed[(size_t)k * c.nx + i];
                    std::fputc((int)std::clamp(h / 0.5f * 255.0f, 0.0f, 255.0f), fp);
                }
                std::fclose(fp);
            }
        }
        for (Band& b : bands) {
            const int nzBand = (int)std::lround((b.z1 - b.z0) / c.dx);
            std::vector<ApicFluid::ParticleState> sel;
            for (const auto& p : ps) {
                const float z = p.x.z;
                const bool in = b.edge ? (z < b.z1 || z > 1.0f - b.z1) : (z >= b.z0 && z < b.z1);
                if (in) sel.push_back(p);
            }
            ApicFluid::Config cb = c;   // perfil 2D de la banda: lecho de su columna central
            cb.bed.assign((size_t)c.nx, 0.0f);
            const int kc = b.edge ? 0 : (int)(zc / c.dx);
            for (int i = 0; i < c.nx; ++i) cb.bed[(size_t)i] = c.bed[(size_t)kc * c.nx + i];
            const int bandCells = b.edge ? 2 * nzBand : nzBand;
            const Pocket p = findPocket(occupancy(sel, cb), cb, std::max(4, bandCells * 2));
            b.best = std::max(b.best, p.lengthM);
            if (std::getenv("APIC_TRACE")) std::printf("      t %.2f %-6s n %zu bolsillo %.3f en x %.2f\n", f.simTime(), b.name, sel.size(), p.lengthM, p.xM);
            if (b.firstX < 0.0 && p.lengthM >= 0.075) { b.firstX = p.xM; b.firstT = f.simTime(); }
        }
    }
    for (const auto& p : ps) if (!std::isfinite(p.x.x) || p.x.y < -0.01f) ++lost;
    std::printf("    %d partículas · %.2f ms por paso (%dx%dx%d celdas, %d iteraciones de presión)\n",
                f.particleCount(), msStep, c.nx, c.ny, c.nz, c.pressureIters);
    for (const Band& b : bands)
        std::printf("    %-6s: primer tubo en x = %.2f m, t = %.2f s · tubo mayor %.3f m\n", b.name, b.firstX, b.firstT, b.best);
    CHECK(lost == 0, "nada se escapa ni se vuelve NaN");
    CHECK(bands[0].firstX > 0.0 && bands[1].firstX > 0.0, "hay tubo en los bancos y en el canal");
    CHECK(bands[0].firstX > 0.0 && bands[1].firstX > bands[0].firstX + 0.1,
          "en el canal (más hondo) rompe más cerca de la orilla que en los bancos: el 3D sale de la física");
}

// ── LA SUPERFICIE PARA DIBUJAR (Renderer/IsoSurface + assets/shaders/iso_surface.comp) ───────────
// El líquido se dibuja con la malla que sale de SU campo de densidad, no con una ola calculada aparte.
// Agua quieta a 0,6 m sobre un fondo con rampa: la malla tiene que estar a esa cota, mirar arriba,
// no tener cara pegada al lecho (el campo se prolonga bajo él) y con triángulos hacia FUERA.
#include "Haruka/Renderer/IsoSurface.h"

void testApicFluidSurface() {
    BEGIN("liquido APIC: la superficie dibujable sale del campo del propio liquido, a su cota");
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.05f; c.nx = 40; c.ny = 24; c.nz = 4; c.dt = 0.005f;
    c.fillLevel = 0.6f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i)
        c.bed[(size_t)k * c.nx + i] = i > 25 ? (i - 25) * c.dx * 0.5f : 0.0f;
    ApicFluid f;
    Haruka::Renderer::IsoSurface iso;
    const bool ok = f.init(g_dev, c) && iso.init(g_dev, 300000);
    CHECK(ok, "solver y extractor creados");
    if (!ok) return;
    advance(f, 40);
    Haruka::Renderer::IsoSurface::Grid g;
    g.nodes = f.fieldDims(); g.periodicZ = true; g.cell = c.dx; g.iso = 0.5f;
    if (Context* ctx = g_dev->beginFrame()) { f.buildField(ctx); iso.extract(ctx, f.field(), g); g_dev->endFrame(); }
    std::vector<Haruka::Renderer::IsoSurface::Vertex> v;
    uint32_t n = 0;
    iso.readBack(v, n);
    int up = 0, upOff = 0, down = 0, outward = 0, tris = 0;
    double worst = 0.0;
    for (uint32_t t = 0; t + 2 < n; t += 3) {
        const glm::vec3 a(v[t].p), b(v[t + 1].p), cc(v[t + 2].p);
        const glm::vec3 nn = glm::normalize(glm::vec3(v[t].n) + glm::vec3(v[t + 1].n) + glm::vec3(v[t + 2].n));
        const glm::vec3 fn = glm::cross(b - a, cc - a);
        ++tris; if (glm::dot(fn, nn) > 0.0f) ++outward;
        else if (std::getenv("APIC_TRACE")) std::printf("      mal: a (%.3f %.3f %.3f) b (%.3f %.3f %.3f) c (%.3f %.3f %.3f) n (%.2f %.2f %.2f)\n", a.x, a.y, a.z, b.x, b.y, b.z, cc.x, cc.y, cc.z, nn.x, nn.y, nn.z);
    }
    for (uint32_t i = 0; i < n; ++i) {
        const glm::vec3 p(v[i].p), nn(v[i].n);
        const bool interior = p.x > 3 * c.dx && p.x < (c.nx - 3) * c.dx;
        if (!interior) continue;
        if (nn.y > 0.8f) { ++up; const double e = std::abs(p.y - c.fillLevel); worst = std::max(worst, e); if (e > 0.5 * c.dx) ++upOff; }
        if (nn.y < -0.5f && p.y < c.fillLevel - 2 * c.dx) ++down;
    }
    std::printf("    %u vértices (%d triángulos) · %d mirando arriba, peor cota %.4f m (%d a más de media celda) · %d caras bajo el agua mirando abajo · %d/%d triángulos hacia fuera\n",
                n, tris, up, worst, upOff, down, outward, tris);
    CHECK(n > 0 && n < 300000, "hay malla y cabe");
    CHECK(up > 0 && upOff == 0, "la superficie está a la cota del agua (±media celda)");
    CHECK(down == 0, "no hay cara pegada al lecho");
    // 98 %: los que fallan son de las esquinas del tanque (paredes en x y fondo), medido 98,6 %.
    CHECK(outward >= tris * 98 / 100, "los triángulos miran hacia fuera (el lado de la normal)");
}

// ── Y SE DIBUJA COMO AGUA ────────────────────────────────────────────────────────────────────────
// La malla del líquido con `iso_mesh.vert` + `water_surface.frag` (la luz del mar): un tanque de
// 2×2 m visto desde arriba llena el cuadro de agua: su color (sin mezcla) es azul y no negro, y con
// la mezcla (60 cm de agua a plomo dejan ver el fondo: opacidad ~0,1, la física del material) tiñe el
// fondo hacia el azul. Contraprueba: el mismo frame sin el dibujo queda del color de limpieza.
#include "Haruka/Core/Camera.h"
#include <glm/gtc/matrix_transform.hpp>

void testApicFluidDraw() {
    BEGIN("liquido APIC: su superficie se dibuja con el material agua (GL y Vulkan)");
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.05f; c.nx = 40; c.ny = 20; c.nz = 40; c.dt = 0.005f;
    c.fillLevel = 0.6f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    ApicFluid f;
    Haruka::Renderer::IsoSurface iso;
    bool ok = f.init(g_dev, c) && iso.init(g_dev, 600000);
    const std::string base = Haruka::Renderer::Shader::baseDir();
    const std::string vs = base + "shaders/iso_mesh.vert", fs = base + "shaders/water_surface.frag";
    PipelineDesc pd; pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
    PipelineHandle pipeOpaque = g_dev->createPipeline(pd);
    pd.blend.enable = true;
    PipelineHandle pipe = g_dev->createPipeline(pd);
    ok = ok && valid(pipe) && valid(pipeOpaque);
    CHECK(ok, "solver, extractor y pipeline del agua creados");
    if (!ok) { if (valid(pipe)) g_dev->destroy(pipe); if (valid(pipeOpaque)) g_dev->destroy(pipeOpaque); return; }
    advance(f, 20);

    const int cw = 256, ch = 256;
    const glm::vec3 cam(1.0f, 2.0f, 1.0f);           // 1,4 m sobre el agua, en el centro, mirando abajo
    const double R = 6371000.0;
    setTestSkyLight(glm::dvec3(0.0, -(R + cam.y), 0.0), R, glm::normalize(glm::dvec3(0.3, 0.9, 0.2)));
    const glm::mat4 proj = Haruka::Core::Camera(Haruka::Tools::WorldPos(0.0, 0.0, 0.0)).getProjectionMatrix((float)cw / (float)ch);
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0, -1, 0), glm::vec3(0, 0, 1));
    Haruka::Renderer::IsoSurface::DrawUBO du;
    du.viewProj = proj * view;
    du.originEye = glm::vec4(-cam, 0.0f);
    du.misc = glm::vec4(0.6f, 0, 0, 0);
    BufferHandle ubo = g_dev->createBuffer(BufferUsage::Uniform, sizeof(du), &du, BufferMemory::Static);
    Haruka::Renderer::IsoSurface::Grid g;
    g.nodes = f.fieldDims(); g.periodicZ = true; g.cell = c.dx; g.iso = 0.5f;

    auto frame = [&](PipelineHandle drawIt, std::vector<uint8_t>& px) {
        const bool isVk = (g_dev->backend() == Backend::Vulkan);
        px.assign((size_t)cw * ch * 4, 0);
        if (Context* ctx = g_dev->beginFrame()) {
            f.buildField(ctx);
            iso.extract(ctx, f.field(), g);
            ClearValues cv; cv.color[0] = 0.8f; cv.color[1] = 0.1f; cv.color[2] = 0.1f; cv.color[3] = 1.0f; cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            Haruka::Renderer::IsoSurface::Binding sea[3]; Haruka::World::Water::WaterMaterial::seaBindings({}, {}, {}, sea);   // sin mar abierto
            if (valid(drawIt)) iso.draw(ctx, drawIt, ubo, {}, {}, {}, sea, 3);
            ctx->endRenderPass();
            if (!isVk) g_dev->readPixels(0, 0, cw, ch, Format::RGBA8, px.data());
            g_dev->endFrame();
            pumpWindowEvents();
            if (isVk) g_dev->readPixels(0, 0, cw, ch, Format::RGBA8, px.data());
        }
    };
    auto mean = [&](const std::vector<uint8_t>& px, int ch0) {
        double a = 0.0; int n = 0;
        for (int y = ch / 2 - 40; y < ch / 2 + 40; ++y) for (int x = cw / 2 - 40; x < cw / 2 + 40; ++x) { a += px[((size_t)y * cw + x) * 4 + ch0]; ++n; }
        return a / n;
    };
    std::vector<uint8_t> opaque, on, off;
    frame(pipeOpaque, opaque);
    frame(pipe, on);
    frame(PipelineHandle{}, off);
    const double r1 = mean(opaque, 0), g1 = mean(opaque, 1), b1 = mean(opaque, 2);
    const double rb = mean(on, 0), bb = mean(on, 2);
    const double r0 = mean(off, 0), b0 = mean(off, 2);
    std::printf("    color del agua rgb (%.0f %.0f %.0f) · mezclada sobre el fondo rojo rg-b (%.0f · %.0f) · sin dibujo (%.0f · %.0f)\n",
                r1, g1, b1, rb, bb, r0, b0);
    recordShot("apic_water_top", cw, ch, opaque);
    CHECK(b1 > r1 + 10.0, "el color del agua es azul (más azul que rojo)");
    CHECK(r1 + g1 + b1 > 30.0, "y no negro: le llega la luz del frame");
    CHECK(bb > b0 + 2.0 && rb < r0 - 2.0, "mezclada, tiñe el fondo hacia el azul");
    CHECK(r0 > 150.0 && b0 < 60.0, "contraprueba: sin el dibujo queda el fondo rojo");
    resetTestSkyLight();
    g_dev->destroy(ubo); g_dev->destroy(pipe); g_dev->destroy(pipeOpaque);
}

// ── UN CUERPO QUE CRUZA EL AGUA (esfera sólida móvil, paredes en z, esponja) ─────────────────────
// Lo que un jugador o una piedra le hacen al agua sale del mismo solver: una esfera de 0,3 m que
// avanza a 1,5 m/s semihundida levanta agua DELANTE (proa) y la mueve, y no queda agua dentro de
// ella. Contraprueba: el mismo tanque (paredes y esponja, sin través periódico) sin esfera, quieto.
void testApicFluidBody() {
    BEGIN("liquido APIC: una esfera que cruza el agua la empuja (proa) y no la atraviesa; sin ella, quieta");
    auto run = [&](bool withSphere, double& vmax, double& bow, int& inside) {
        ApicFluid::Config c;
        c.dx = 0.05f; c.nx = 60; c.ny = 20; c.nz = 30; c.dt = 0.005f;   // 3 × 1 × 1,5 m
        c.fillLevel = 0.5f; c.periodicZ = false;
        c.spongeWidth = 0.3f; c.spongeRate = 4.0f;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        ApicFluid f;
        if (!f.init(g_dev, c)) return false;
        const float r = 0.3f, speed = 1.5f;
        glm::vec3 center(0.6f, 0.5f, 0.75f);
        std::vector<ApicFluid::ParticleState> ps;
        vmax = 0.0; bow = 0.0; inside = 0;
        for (int s = 0; s < 120; ++s) {                       // 0,6 s
            std::vector<ApicFluid::Sphere> sp;
            if (withSphere) sp.push_back({ center, r, glm::vec3(speed, 0.0f, 0.0f) });
            f.setForcing(glm::vec2(0.0f), sp);
            if (Context* ctx = g_dev->beginFrame()) { f.step(ctx, 1); g_dev->endFrame(); pumpWindowEvents(); }
            center.x += speed * c.dt;
        }
        f.readParticles(ps);
        // La cota del agua justo DELANTE de la esfera (de 1 a 2 radios), en el plano central.
        double top = 0.0;
        for (const auto& p : ps) {
            vmax = std::max(vmax, (double)glm::length(p.v));
            if (withSphere && glm::distance(p.x, center) < r - 0.5f * c.dx) ++inside;
            const float ahead = p.x.x - center.x;
            if (ahead > r && ahead < 2.0f * r && std::abs(p.x.z - center.z) < 0.1f) top = std::max(top, (double)p.x.y);
        }
        bow = top - c.fillLevel;
        return true;
    };
    double v1, bow1, v0, bow0; int in1, in0;
    const bool ok = run(true, v1, bow1, in1) && run(false, v0, bow0, in0);
    CHECK(ok, "solver creado (paredes en z, esponja, esferas)");
    if (!ok) return;
    std::printf("    con esfera: |v| max %.2f m/s · proa %.3f m sobre el nivel · %d partículas dentro · sin esfera: |v| max %.3f, proa %.3f m\n",
                v1, bow1, in1, v0, bow0);
    CHECK(v1 > 0.5, "la esfera mueve el agua (más de 0,5 m/s)");
    CHECK(bow1 > 0.05, "levanta agua DELANTE (proa > 5 cm)");
    CHECK(in1 == 0, "no queda agua dentro de la esfera");
    CHECK(v0 < 0.1 && std::abs(bow0) < 0.05, "contraprueba: sin esfera, con paredes y esponja, el agua sigue quieta");
}

// ── EL CASCO EN EL LÍQUIDO (05-12): el agua lo ve como sólido y el cuerpo nota su presión ───────────────────────────────────────────────
// Una caja de 2 × 1 m (x, z) y 0,8 m de alto, el fondo a 0,3 m bajo el agua, en un tanque de 6 × 3 m con 1 m de agua (dx 0,1 m). La fuerza
// es la del juego: −p·n·A sumado en su piel (`RigidBody::hullPanels`) con la presión leída de la rejilla (`sampleLiquidPressure`).
//   · QUIETA: el empuje = ρ·g·(volumen bajo la superficie de verdad, la de lejos) (Arquímedes, ±5 %), sin agua dentro.
//   · AVANZANDO a 1,5 m/s (Froude de eslora 0,34): resistencia (la presión empuja hacia atrás), la ola de proa levanta el agua delante
//     y deja ESTELA detrás — lo que la lancha no hacía en el juego.
//   · Contraprueba: el mismo tanque sin casco sigue quieto.
void testApicFluidHullPressure() {
    BEGIN("liquido APIC: un CASCO dentro (mapa 2,5D, sólido rígido) — Arquímedes por la presión, ola de proa, estela y resistencia");
    using namespace Haruka::Physics;
    const float L = 2.0f, B = 1.0f, H = 0.8f, T = 0.3f, U = 1.5f;
    std::vector<RigidBody::CompoundBox> boxes(1);
    boxes[0].center = glm::dvec3(0.0, 0.5 * H, 0.0); boxes[0].halfExtents = glm::dvec3(0.5 * L, 0.5 * H, 0.5 * B);
    std::vector<RigidBody::HullPanel> panels;
    const auto segs = buildHullSegments(boxes, 0.05, nullptr, &panels);
    const Fluid::HullSolidMap map = Fluid::buildHullSolidMap(segs);
    CHECK(!map.empty() && !panels.empty(), "mapa del casco y su piel");
    std::printf("    mapa %dx%d de %.3f m · %zu paneles\n", map.nx, map.nz, map.cell, panels.size());

    struct Out { double Fy = 0, Fx = 0, etaFar = 0, bow = 0, wake = 0, vmax = 0; int inside = 0; bool ok = false; };
    auto run = [&](bool hull, float speed, float secs) {
        Out o;
        ApicFluid::Config c;
        c.dx = 0.1f; c.nx = 60; c.ny = 20; c.nz = 30; c.dt = 0.01f;
        c.fillLevel = 1.0f; c.periodicZ = false;
        c.spongeWidth = 0.4f; c.spongeRate = 4.0f;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        ApicFluid f;
        if (!f.init(g_dev, c)) return o;
        glm::vec3 pos(1.8f, c.fillLevel - T, 1.5f);
        const int steps = (int)std::lround(secs / c.dt);
        for (int s = 0; s < steps; ++s) {
            std::vector<ApicFluid::HullSolid> hs;
            if (hull) {
                ApicFluid::HullSolid h;
                h.position = pos; h.velocity = glm::vec3(speed, 0.0f, 0.0f);
                h.mapOrigin = map.origin; h.cell = map.cell; h.nx = map.nx; h.nz = map.nz; h.map = &map.texels;
                hs.push_back(h);
            }
            f.setForcing(glm::vec2(0.0f), {}, hs);
            if (Context* ctx = g_dev->beginFrame()) { f.step(ctx, 1); g_dev->endFrame(); pumpWindowEvents(); }
            pos.x += speed * c.dt;
        }
        std::vector<float> pa; std::vector<uint32_t> ty; std::vector<float> eta;
        if (!f.readPressure(pa, &ty) || !f.readSurface(eta)) return o;
        Fluid::PressureGrid g; g.nx = c.nx; g.ny = c.ny; g.nz = c.nz; g.dx = c.dx; g.pa = pa.data(); g.types = ty.data();
        glm::dvec3 F(0.0);
        int unresolved = 0;
        for (const auto& pn : panels) {
            const double p = Fluid::sampleLiquidPressure(g, glm::dvec3(pos) + glm::dvec3(pn.center), glm::dvec3(pn.normal));
            if (!std::isfinite(p)) { ++unresolved; continue; }
            F += -glm::dvec3(pn.normal) * (p * pn.area);
        }
        o.Fy = F.y; o.Fx = F.x;
        auto etaAt = [&](float x, float z) { const int i = std::clamp((int)(x / c.dx), 0, c.nx - 1), k = std::clamp((int)(z / c.dx), 0, c.nz - 1); return (double)eta[(size_t)k * c.nx + i]; };
        // Lejos: a 0,6 m de la pared de enfrente, fuera de la esponja y de la estela.
        o.etaFar = 0.5 * (etaAt(0.5f * c.nx * c.dx, 0.6f) + etaAt(0.5f * c.nx * c.dx, c.nz * c.dx - 0.6f));
        o.bow = etaAt(pos.x + 0.5f * L + 0.15f, pos.z) - o.etaFar;
        double w = 0.0; int nw = 0;
        for (float x = pos.x - 0.5f * L - 1.0f; x < pos.x - 0.5f * L - 0.1f; x += c.dx) { w += std::abs(etaAt(x, pos.z) - o.etaFar); ++nw; }
        o.wake = nw ? w / nw : 0.0;
        std::vector<ApicFluid::ParticleState> ps;
        f.readParticles(ps);
        for (const auto& p : ps) {
            o.vmax = std::max(o.vmax, (double)glm::length(p.v));
            const glm::vec3 l = p.x - pos;
            if (hull && std::abs(l.x) < 0.5f * L - c.dx && std::abs(l.z) < 0.5f * B - c.dx && l.y > c.dx && l.y < H - c.dx) ++o.inside;
        }
        if (unresolved) std::printf("      %d paneles sin presión (fuera de la rejilla)\n", unresolved);
        o.ok = true;
        return o;
    };
    const Out still = run(true, 0.0f, 2.0f);
    const Out move = run(true, U, 1.5f);
    const Out none = run(false, 0.0f, 1.0f);
    CHECK(still.ok && move.ok && none.ok, "solver con casco");
    if (!still.ok || !move.ok || !none.ok) return;
    const double sub = still.etaFar - (1.0 - T);   // lo hundido bajo la superficie de verdad (el casco levanta el tanque)
    const double arch = 1025.0 * 9.81 * L * B * sub;
    std::printf("    quieta: empuje %.0f N · Arquímedes %.0f N (%.3f m bajo la superficie %.3f) · %+.1f %% · Fx %.0f N · %d partículas dentro\n",
                still.Fy, arch, sub, still.etaFar, 100.0 * (still.Fy - arch) / arch, still.Fx, still.inside);
    std::printf("    a %.1f m/s: empuje %.0f N · resistencia de presión %.0f N · proa %+.3f m · estela %.3f m · |v| max %.2f · %d dentro\n",
                U, move.Fy, -move.Fx, move.bow, move.wake, move.vmax, move.inside);
    std::printf("    sin casco: |v| max %.3f m/s\n", none.vmax);
    CHECK(std::abs(still.Fy - arch) < 0.05 * arch, "quieta: el empuje por presión es Arquímedes (±5 %)");
    CHECK(std::abs(still.Fx) < 0.05 * arch, "quieta: sin fuerza de lado");
    CHECK(still.inside == 0 && move.inside == 0, "no queda agua dentro del casco");
    CHECK(move.Fx < -0.01 * arch, "avanzando: la presión FRENA (resistencia > 1 % del peso)");
    CHECK(move.bow > 0.02, "avanzando: ola de proa (> 2 cm)");
    CHECK(move.wake > still.wake + 0.01, "avanzando: deja ESTELA detrás (> 1 cm más que quieta)");
    CHECK(none.vmax < 0.1, "contraprueba: sin casco el tanque sigue quieto");
}

// ── UN CUERPO DEL TAMAÑO DEL JUGADOR EN LA FRANJA DEL JUEGO (19-11, punto 5: "el personaje no deforma el agua fina") ──────────
// En el juego la franja (`LiquidPatch`) es periódica de través y de 1-2 m de ancho; un cuerpo es un cuerpo en CADA copia, y uno de
// ~1 m la tapona (15-11: "una lámina vertical a todo lo largo"), así que hoy se EXCLUYE (diámetro > ancho/3) y el jugador no
// deforma el agua. Lo esperado, acotado frente a una REFERENCIA (el mismo cuerpo en un tanque ancho, 7,2 × 7,2 m, sin copias, con
// la celda del juego): la franja del juego da la misma proa y la misma estela (±50 % / ×2), sin subir agua de más (lámina) ni
// dejarla dentro del cuerpo. Esfera r 0,4 m medio hundida a 1,4 m/s hacia tierra, 1 m de agua, 2 s. `APIC_BODY_NZ` = celdas de
// través de la franja (de serie 9 = 1,08 m, la del juego a 5 ms).
void testApicFluidBodyInStrip() {
    BEGIN("liquido APIC: el jugador deforma el agua fina como en agua ancha (el parche del cuerpo; la franja estrecha no)");
    struct Res { double bow = 0, wake = 0, rise = 0, vmax = 0; int inside = 0; bool ok = false; };
    static const int s_nz = std::getenv("APIC_BODY_NZ") ? std::atoi(std::getenv("APIC_BODY_NZ")) : 9;
    // mode 0: referencia (tanque ancho con esponja) · 1: la franja del juego (periódica de través) · 2: EL PARCHE DEL CUERPO (las
    // mismas ~48 000 celdas que la franja, 55 × 55 = 6,6 × 6,6 m, NO periódico, con el mar entrando por los cuatro bordes).
    auto run = [&](int mode) {
        Res r;
        ApicFluid::Config c;
        c.dx = 0.12f; c.ny = 16;                                          // 1,9 m de alto
        c.nx = mode == 2 ? 55 : 60; c.nz = mode == 0 ? 60 : mode == 1 ? s_nz : 55;
        c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
        c.periodicZ = mode == 1;                                          // la franja: periódica de través, como en el juego
        if (mode != 2) { c.spongeWidth = 0.6f; c.spongeRate = 4.0f; }
        const float depth = 1.0f;
        c.fillLevel = depth;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        ApicFluid f;
        if (!f.init(g_dev, c)) return r;
        if (mode == 2) {   // el mar por los cuatro bordes (quieto: la cota del reposo, sin velocidad), como lo alimenta la franja
            f.setInflowColumns((float)(c.nx * c.dx * 0.15));
            f.updateInflowColumns(std::vector<float>((size_t)c.nx * c.nz, depth), std::vector<glm::vec3>((size_t)c.nx * c.nz, glm::vec3(0.0f)));
        }
        f.settle(120);
        const float rad = 0.4f, speed = 1.4f;
        glm::vec3 center(mode == 2 ? 1.9f : 1.6f, depth, 0.5f * c.nz * c.dx);
        const int steps = (int)std::lround(2.0 / c.dt);
        for (int s = 0; s < steps; ++s) {
            std::vector<ApicFluid::Sphere> sp{ { center, rad, glm::vec3(speed, 0.0f, 0.0f) } };
            f.setForcing(glm::vec2(0.0f), sp);
            if (Context* ctx = g_dev->beginFrame()) { f.step(ctx, 1); g_dev->endFrame(); if ((s & 15) == 0) pumpWindowEvents(); }
            center.x += speed * c.dt;
        }
        std::vector<float> surf;
        std::vector<ApicFluid::ParticleState> ps;
        if (!f.readSurface(surf) || !f.readParticles(ps)) return r;
        // De través, solo la franja de ±0,5 m alrededor del cuerpo (en la franja estrecha, toda).
        double w2 = 0.0; int wn = 0;
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            const double x = (i + 0.5) * c.dx, z = (k + 0.5) * c.dx, e = surf[(size_t)k * c.nx + i] - depth;
            if (x < 0.6 || x > c.nx * c.dx - 0.6) continue;
            const double dxc = x - center.x, dz = std::abs(z - center.z);
            if (glm::length(glm::dvec2(dxc, dz)) < rad) continue;   // dentro del cuerpo: no es superficie del agua
            r.rise = std::max(r.rise, e);
            if (dz > 0.5) continue;
            if (dxc > rad && dxc < 2.0 * rad) r.bow = std::max(r.bow, e);
            if (dxc < -rad && dxc > -3.0) { w2 += e * e; ++wn; }
        }
        r.wake = wn ? std::sqrt(w2 / wn) : 0.0;
        for (const auto& p : ps) {
            r.vmax = std::max(r.vmax, (double)glm::length(p.v));
            if (glm::distance(p.x, center) < rad - 0.5f * c.dx) ++r.inside;
        }
        r.ok = true;
        return r;
    };
    const Res ref = run(0), strip = run(1), own = run(2);
    CHECK(ref.ok && strip.ok && own.ok, "los tres tanques creados y leidos");
    if (!ref.ok || !strip.ok || !own.ok) return;
    auto print = [](const char* what, const Res& r) {
        std::printf("    %-34s proa %+.3f m · estela rms %.3f m · lo mas alto %+.3f m · |v| max %.2f m/s · %d particulas dentro del cuerpo\n",
                    what, r.bow, r.wake, r.rise, r.vmax, r.inside);
    };
    print("referencia (tanque ancho 7,2 m):", ref);
    char lbl[64]; std::snprintf(lbl, sizeof lbl, "franja del juego (%.2f m, periodica):", s_nz * 0.12);
    print(lbl, strip);
    print("parche del cuerpo (6,6 m, abierto):", own);
    CHECK(ref.bow > 0.03, "referencia: el cuerpo levanta proa (> 3 cm)");
    // CONTRAPRUEBA: la franja estrecha y periódica NO casa (estela ×2,7-3,4, el agua que pasa a presión por el hueco), y por eso
    // `LiquidPatch` se reforma en el parche del cuerpo (`kBodyLeaveS`). Con 2 m o más casaría en física, pero se dibuja repetida.
    CHECK(strip.wake > 2.0 * ref.wake, "contraprueba: en la franja estrecha periodica la estela NO es la de agua ancha (por eso se reforma)");
    CHECK(strip.inside == 0 && ref.inside == 0 && own.inside == 0, "no queda agua dentro del cuerpo");
    CHECK(own.bow >= 0.5 * ref.bow && own.bow <= 1.5 * ref.bow, "parche del cuerpo: la misma proa que en agua ancha (+-50 %)");
    CHECK(own.wake >= 0.5 * ref.wake && own.wake <= 2.0 * ref.wake, "parche del cuerpo: la misma estela que en agua ancha (x2)");
    CHECK(own.rise <= 1.5 * ref.rise + 0.02, "parche del cuerpo: sin agua de mas hacia arriba");
}

// ── EL BORDE DEL AGUA FINA LLEGA HASTA SU BORDE (19-11, Andoni: "las dos finas tienen hueco") ──────────────────────────────────
// La zona propia del agua fina (`setWaterOwner`) QUITA el agua gruesa en todo su rectángulo (`terrain_node_water.frag`, discard),
// y lo que se dibuja es el iso 0,5 del campo de densidad. Si junto a un borde abierto la densidad no llega a 0,5 (las B-splines
// solo tienen partículas de un lado; el emisor del borde solo rellena por debajo de 2/3), la superficie fina se acaba o se hunde
// ANTES del borde, y ahí no hay ni agua fina ni gruesa: un HUECO. Lo esperado: en reposo, alimentada por el mar quieto, la
// superficie del campo en cada nodo del borde está a menos de una celda de la cota del reposo. La franja (periódica de través:
// bordes en x) y el parche del cuerpo (abierto: bordes en x y z), con la celda, el lecho y la zona del juego.
void testApicFluidEdgeCover() {
    BEGIN("liquido APIC: el agua fina llega hasta su borde (sin hueco entre la fina y la gruesa)");
    using Haruka::World::Water::WaterMaterial;
    for (int mode = 0; mode < 2; ++mode) {
        ApicFluid::Config c;
        c.dx = 0.12f; c.ny = 21;
        c.nx = mode == 0 ? 120 : 53; c.nz = mode == 0 ? 9 : 53;
        c.periodicZ = mode == 0;
        c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
        const double rest = 1.52, kPi = 3.141592653589793;
        c.zoneRelaxRate = (float)(kStripZoneRelaxPerPeriod / std::sqrt(2.0 * kPi * 70.0 / 9.81));
        c.fillLevel = (float)rest;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / 308.0f;
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "liquido creado"); return; }
        f.setInflowColumns((float)(c.nx * c.dx * 0.15));
        const std::vector<float> eta((size_t)c.nx * c.nz, (float)rest);
        const std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
        for (int s = 0; s < 6; ++s) { f.updateInflowColumns(eta, vel); advance(f, 30); }   // 3 s
        std::vector<float> fld;
        f.readField(fld); f.readField(fld);   // (Vulkan: la primera lectura de cada líquido llega vacía)
        const glm::ivec3 d = f.fieldDims();
        if (fld.size() < (size_t)d.x * d.y * d.z) { CHECK(false, "campo leido"); return; }
        // La cota de la superficie en el nodo (i, k): el iso 0,5 entre el nodo de agua más alto y el de encima.
        auto surfAt = [&](int i, int k) {
            auto F = [&](int j) { return fld[((size_t)k * d.y + j) * d.x + i]; };
            for (int j = d.y - 2; j >= 0; --j)
                if (F(j) >= 0.5f) return (j + (F(j) - 0.5f) / std::max(F(j) - F(j + 1), 1e-6f)) * (double)c.dx;
            return -1.0;   // sin agua en esa columna
        };
        // Por anillo: 0 = el nodo del borde, 1, 2, 3 = hacia dentro; y el interior.
        double worst[4] = { 1e9, 1e9, 1e9, 1e9 }, sum[4] = {}, inner = 0.0; int n[4] = {}, ni = 0, holes = 0;
        for (int k = 0; k < d.z; ++k) for (int i = 0; i < d.x; ++i) {
            int ring = std::min(i, d.x - 1 - i);
            if (mode == 1) ring = std::min(ring, std::min(k, d.z - 1 - k));
            const double h = surfAt(i, k) - rest;
            if (ring < 4) { worst[ring] = std::min(worst[ring], h); sum[ring] += h; ++n[ring]; if (h < -c.dx) ++holes; }
            else { inner += h; ++ni; }
        }
        std::printf("    %s: superficie respecto al reposo (m) · borde peor %+.3f media %+.3f · 1 nodo dentro %+.3f / %+.3f · 2 %+.3f / %+.3f · 3 %+.3f / %+.3f · interior media %+.3f · nodos de borde hundidos > 1 celda: %d de %d\n",
                    mode == 0 ? "franja (periodica, 14 x 1,1 m)" : "parche del cuerpo (6,4 x 6,4 m, abierto)",
                    worst[0], sum[0] / std::max(n[0], 1), worst[1], sum[1] / std::max(n[1], 1), worst[2], sum[2] / std::max(n[2], 1),
                    worst[3], sum[3] / std::max(n[3], 1), inner / std::max(ni, 1), holes, n[0] + n[1] + n[2] + n[3]);
        CHECK(holes == 0, mode == 0 ? "franja: la superficie llega a su borde (ningun nodo de borde hundido mas de una celda)"
                                    : "parche del cuerpo: la superficie llega a sus cuatro bordes");
    }
}

// ── EL BORDE DIBUJADO LLEGA A LA ALTURA DE FUERA (19-11, Andoni: "tira en el borde" entre la fina y la gruesa) ─────────────────
// `iso_mesh.vert` funde los últimos metros de la superficie con lo de fuera. Con una cota FIJA (el reposo) quedaba un escalón del
// tamaño de la ola de fuera en todo el perímetro, y por él se veía el fondo. Con la rejilla del borde (`DrawUBO::edgeField`),
// a la altura de fuera. Medido dibujando: agua a 0,5 m en 4 × 4 m, borde suave de 1 m, "fuera" a 0,8 m junto al borde cercano, vista
// desde arriba: las FILAS de pantalla que ocupa el agua en la columna central van del borde de enfrente (0,5 m) al cercano a 0,8 m
// (con la rejilla) o a 0,5 m (sin ella, contraprueba), ±4 px (independiente de hacia dónde crecen las filas en cada backend).
void testApicFluidEdgeDraw() {
    BEGIN("liquido APIC: el borde dibujado se funde con la altura de FUERA (sin escalon entre la fina y la gruesa)");
    ApicFluid::Config c;
    c.dx = 0.1f; c.nx = 40; c.ny = 20; c.nz = 40; c.dt = 0.005f;   // 4 × 2 × 4 m, cerrado
    c.fillLevel = 0.5f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    ApicFluid f;
    Haruka::Renderer::IsoSurface iso;
    bool ok = f.init(g_dev, c) && iso.init(g_dev, 600000);
    const std::string base = Haruka::Renderer::Shader::baseDir();
    const std::string vs = base + "shaders/iso_mesh.vert", fs = base + "shaders/water_surface.frag";
    PipelineDesc pd; pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
    PipelineHandle pipe = g_dev->createPipeline(pd);
    const float H = 0.8f;
    // La rejilla de fuera: 5 × 5 nodos de 1 m sobre los 4 × 4 m; a H solo en el borde CERCANO (z = 0), en el resto el reposo: así el
    // borde de enfrente no se mueve y el cercano baja en pantalla todo el escalón (con los dos subiendo, se mueven a la par).
    std::vector<float> heights(5 * 5, 0.5f);
    for (int i = 0; i < 5; ++i) heights[i] = H;
    BufferHandle hbuf = g_dev->createBuffer(BufferUsage::Storage, heights.size() * 4, heights.data(), BufferMemory::Static);
    ok = ok && valid(pipe) && valid(hbuf);
    CHECK(ok, "solver, extractor, pipeline y rejilla del borde creados");
    if (!ok) { if (valid(pipe)) g_dev->destroy(pipe); if (valid(hbuf)) g_dev->destroy(hbuf); return; }
    advance(f, 20);
    const int cw = 256, ch = 256;
    const glm::vec3 eye(2.0f, 4.0f, -3.0f), target(2.0f, 0.5f, 2.0f);
    const double R = 6371000.0;
    setTestSkyLight(glm::dvec3(0.0, -(R + eye.y), 0.0), R, glm::normalize(glm::dvec3(0.3, 0.9, 0.2)));
    const glm::mat4 proj = Haruka::Core::Camera(Haruka::Tools::WorldPos(0.0, 0.0, 0.0)).getProjectionMatrix((float)cw / (float)ch);
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), target - eye, glm::vec3(0, 1, 0));
    Haruka::Renderer::IsoSurface::Grid g;
    g.nodes = f.fieldDims(); g.periodicZ = false; g.cell = c.dx; g.iso = 0.5f; g.openSides = true;
    auto rowOf = [&](glm::vec3 p) { const glm::vec4 q = proj * view * glm::vec4(p - eye, 1.0f); return (q.y / q.w * 0.5f + 0.5f) * ch; };
    auto rowsFor = [&](float hNear) { return std::abs(rowOf({ 2.0f, hNear, 0.0f }) - rowOf({ 2.0f, 0.5f, 4.0f })); };
    auto measure = [&](bool withField) {
        Haruka::Renderer::IsoSurface::DrawUBO du;
        du.viewProj = proj * view;
        du.originEye = glm::vec4(-eye, 0.0f);
        du.misc = glm::vec4(0.5f, 0, 0, 0);
        du.edge = glm::vec4(1.0f, 0.5f, 0, 0);
        du.edgeRect = glm::vec4(0.0f, 4.0f, 0.0f, 4.0f);
        if (withField) { du.edgeField = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f); du.edgeDims = glm::vec4(5, 5, 0, 0); }
        BufferHandle ubo = g_dev->createBuffer(BufferUsage::Uniform, sizeof(du), &du, BufferMemory::Static);
        const bool isVk = (g_dev->backend() == Backend::Vulkan);
        std::vector<uint8_t> px((size_t)cw * ch * 4, 0);
        if (Context* ctx = g_dev->beginFrame()) {
            f.buildField(ctx);
            iso.extract(ctx, f.field(), g);
            ClearValues cv; cv.color[0] = 0.8f; cv.color[1] = 0.1f; cv.color[2] = 0.1f; cv.color[3] = 1.0f; cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            Haruka::Renderer::IsoSurface::Binding sea[3]; Haruka::World::Water::WaterMaterial::seaBindings({}, {}, {}, sea);   // sin mar abierto
            iso.draw(ctx, pipe, ubo, withField ? hbuf : BufferHandle{}, {}, {}, sea, 3);
            ctx->endRenderPass();
            if (!isVk) g_dev->readPixels(0, 0, cw, ch, Format::RGBA8, px.data());
            g_dev->endFrame();
            pumpWindowEvents();
            if (isVk) g_dev->readPixels(0, 0, cw, ch, Format::RGBA8, px.data());
        }
        g_dev->destroy(ubo);
        int lo = ch, hi = -1;
        for (int y = 0; y < ch; ++y) {
            const uint8_t* q = &px[((size_t)y * cw + cw / 2) * 4];
            const bool water = std::abs(q[0] - 204) > 30 || std::abs(q[1] - 26) > 30 || std::abs(q[2] - 26) > 30;
            if (water) { lo = std::min(lo, y); hi = std::max(hi, y); }
        }
        return hi >= lo ? (double)(hi - lo + 1) : 0.0;
    };
    measure(false);   // (la primera extracción/lectura de calentamiento)
    const double rowsRest = measure(false), rowsField = measure(true);
    std::printf("    filas de agua en la columna central: sin rejilla %.0f (bordes a 0,5 m: %.1f) · con la rejilla de fuera a %.1f m en el borde cercano %.0f (esperado %.1f)\n",
                rowsRest, rowsFor(0.5f), H, rowsField, rowsFor(H));
    CHECK(std::abs(rowsRest - rowsFor(0.5f)) <= 4.0, "contraprueba: sin rejilla, el borde se funde con la cota fija (0,5 m)");
    CHECK(std::abs(rowsField - rowsFor(H)) <= 4.0, "con la rejilla, el borde dibujado llega a la altura de fuera (0,8 m)");
    resetTestSkyLight();
    g_dev->destroy(pipe); g_dev->destroy(hbuf);
}

// ── THE DRAWN WATER COVERS WHERE THERE IS WATER, AT ITS HEIGHT ─────────────────────────────────
// Tests what is DRAWN, not the read data: an integrated level of 64 m cells over deep sea, a tidal flat
// (−1.6 m) and rising land, seen from above with the material in HEIGHT mode (`water_surface.frag`,
// `uMisc.y` = 2). In calm: (1) water drawn on EVERY pixel whose bottom is below rest; (2) every water
// pixel at rest height (±0.3 m). Notes: docs/history/2026-11-28-apic-fluid-test-notes.md
void testLiquidDrawnCoverage() {
    BEGIN("liquido: lo DIBUJADO cubre donde hay agua y a su cota (nivel integrado grueso sobre costa con llanura de marea)");
    ApicFluid::Config c;
    c.nx = 24; c.ny = 8; c.nz = 24; c.dx = 64.0f; c.dt = 0.5f;
    c.pressureIters = 4; c.pressureMgCycles = 3;
    c.integratedOnly = true;
    const float rest = 300.0f;   // la cota de reposo, local
    auto bedAt = [&](float x) {   // mar hondo · llanura de marea a −1,6 m · tierra que sube (5 %)
        if (x < 500.0f) return rest - 20.0f;
        if (x < 1000.0f) return rest - 1.6f;
        return rest - 1.6f + (x - 1000.0f) * 0.05f;
    };
    c.bed.assign((size_t)c.nx * c.nz, 0.0f); c.bedMin.assign(c.bed.size(), 0.0f); c.fill.assign(c.bed.size(), rest);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        const float x = (i + 0.5f) * c.dx;
        c.bed[(size_t)k * c.nx + i] = bedAt(x);
        float lo = 1e30f;   // el más bajo de la celda (3 muestras, como `LiquidLevels::makeLevel`)
        for (int q = 0; q < 3; ++q) lo = std::min(lo, bedAt((i + (q + 0.5f) / 3.0f) * c.dx));
        c.bedMin[(size_t)k * c.nx + i] = lo;
        c.fill[(size_t)k * c.nx + i] = std::max(rest, bedAt(x));
    }
    ApicFluid f;
    Haruka::Renderer::IsoSurface iso;
    bool ok = f.init(g_dev, c) && iso.init(g_dev, (uint32_t)(c.nx * c.nz * 12 / 3 * 3));
    const std::string base = Haruka::Renderer::Shader::baseDir();
    const std::string vs = base + "shaders/iso_mesh.vert", fs = base + "shaders/water_surface.frag";
    PipelineDesc pd; pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str(); pd.cull = CullMode::None;
    PipelineHandle pipe = g_dev->createPipeline(pd);
    ok = ok && valid(pipe);
    CHECK(ok, "nivel, extractor y pipeline creados");
    if (!ok) { if (valid(pipe)) g_dev->destroy(pipe); return; }
    for (int s = 0; s < 40; ++s) { if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); } }   // calma: que la forma (`P_FORM`: la cota del dibujo y la máscara) y su orilla (de columna en columna) se asienten
    if (std::getenv("LDC_WHERE")) {   // (diagnóstico: lo que deja el solver en una fila, de mar a tierra)
        std::vector<float> sf;
        if (f.readSurface(sf, ApicFluid::kSurfParts)) {
            const int N = c.nx * c.nz, k = c.nz / 2;
            for (int i = 12; i < c.nx; ++i) {
                const int q = k * c.nx + i;
                std::printf("        col %2d x %5.0f · lecho %+6.2f (min %+6.2f) · cota %+7.2f · dibujo %+8.2f · mascara %.0f · prof %.2f\n", i, (i + 0.5f) * c.dx,
                            c.bed[q] - rest, c.bedMin[q] - rest, sf[q] - rest, sf[ApicFluid::kPartDrawEta * N + q] - rest, sf[ApicFluid::kPartDrawMask * N + q],
                            sf[ApicFluid::kPartDepth * N + q]);
            }
        }
    }
    const int cw = 256, ch = 256;   // (el framebuffer de los tests)
    const float side = c.nx * c.dx;
    const glm::vec3 eye(0.5f * side, rest + 1400.0f, 0.5f * side);
    const double R = 6371000.0;
    setTestSkyLight(glm::dvec3(0.0, -(R + 1400.0), 0.0), R, glm::normalize(glm::dvec3(0.3, 0.9, 0.2)));
    const glm::mat4 proj = Haruka::Core::Camera(Haruka::Tools::WorldPos(0.0, 0.0, 0.0)).getProjectionMatrix(1.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::mat4 inv = glm::inverse(proj * view);
    Haruka::Renderer::IsoSurface::Grid g;
    g.nodes = f.fieldDims(); g.periodicZ = false; g.cell = c.dx; g.iso = 0.5f; g.openSides = true; g.openBottom = true;
    Haruka::Renderer::IsoSurface::DrawUBO du;
    du.viewProj = proj * view;
    du.originEye = glm::vec4(-eye, 0.0f);
    du.misc = glm::vec4(10.0f, 2.0f, 0.0f, rest);   // modo COTA respecto al reposo
    du.level = glm::vec4((float)c.nx, (float)c.nz, c.dx, 1.0f);
    BufferHandle ubo = g_dev->createBuffer(BufferUsage::Uniform, sizeof(du), &du, BufferMemory::Static);
    const bool isVk = (g_dev->backend() == Backend::Vulkan);
    std::vector<uint8_t> px((size_t)cw * ch * 4, 0);
    for (int pass = 0; pass < 2; ++pass) {   // (la primera, de calentamiento: extracción y lectura)
        if (Context* ctx = g_dev->beginFrame()) {
            f.buildField(ctx);
            iso.extract(ctx, f.field(), g);
            ClearValues cv; cv.color[0] = 0.0f; cv.color[1] = 0.0f; cv.color[2] = 1.0f; cv.color[3] = 1.0f; cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            Haruka::Renderer::IsoSurface::Binding sea[3]; Haruka::World::Water::WaterMaterial::seaBindings({}, {}, {}, sea);
            iso.draw(ctx, pipe, ubo, {}, {}, f.surface(), sea, 3);
            ctx->endRenderPass();
            if (!isVk) g_dev->readPixels(0, 0, cw, ch, Format::RGBA8, px.data());
            g_dev->endFrame();
            pumpWindowEvents();
            if (isVk) g_dev->readPixels(0, 0, cw, ch, Format::RGBA8, px.data());
        }
    }
    // Cada píxel: dónde cae en el plano del reposo (el rayo desde el ojo), su fondo, y lo dibujado.
    int wetPx = 0, wetDrawn = 0, drawn = 0, sunk = 0, off = 0; double worst = 0.0;
    for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) {
        const glm::vec4 a = inv * glm::vec4((x + 0.5f) / cw * 2.0f - 1.0f, (y + 0.5f) / ch * 2.0f - 1.0f, 0.5f, 1.0f);
        const glm::vec3 d = glm::normalize(glm::vec3(a) / a.w);
        if (d.y >= -1e-4f) continue;
        const float t = (rest - eye.y) / d.y;
        const glm::vec3 p = eye + d * t;
        if (p.x < 2.0f * c.dx || p.x > side - 2.0f * c.dx || p.z < 2.0f * c.dx || p.z > side - 2.0f * c.dx) continue;   // sin el borde
        const uint8_t* q = &px[((size_t)y * cw + x) * 4];
        const bool isWater = q[1] > 128 && q[2] < 128;
        const double dy = (q[0] / 255.0 - 0.5) * 4.0;
        const bool wet = bedAt(p.x) < rest - 0.5f;
        if (wet) { ++wetPx; if (isWater) ++wetDrawn; }
        if (isWater) {
            ++drawn;
            if (q[0] == 0) ++sunk;                                   // 2 m o más bajo el reposo
            if (std::abs(dy) > 0.3) {
                ++off;
                static const bool s_where = std::getenv("LDC_WHERE") != nullptr;   // (diagnóstico: dónde)
                static int s_n = 0;
                if (s_where && (s_n++ % 997) == 0) std::printf("        fuera: x %.0f z %.0f · fondo %+.2f · cota dibujada %+.2f\n", p.x, p.z, bedAt(p.x) - rest, dy);
            }
            worst = std::max(worst, std::abs(dy));
        }
    }
    std::printf("    pixeles con fondo bajo el reposo %d, con agua dibujada %d (%.1f %%) · agua dibujada %d: hundidos %d, fuera de +-0,3 m %d (el peor %.2f m)\n",
                wetPx, wetDrawn, wetPx ? 100.0 * wetDrawn / wetPx : 0.0, drawn, sunk, off, worst);
    CHECK(wetPx > 1000, "(la vista cubre mar, llanura de marea y tierra)");
    CHECK(wetDrawn >= wetPx * 0.995, "agua dibujada en todo lo que tiene el fondo bajo el reposo");
    CHECK(sunk == 0, "ningun pixel de agua hundido (2 m o mas bajo la cota)");
    CHECK(off <= drawn / 200, "el agua dibujada a la cota del reposo (+-0,3 m)");
    resetTestSkyLight();
    g_dev->destroy(ubo); g_dev->destroy(pipe);
}

// ── EL REMUESTREO NO CREA NI DESTRUYE AGUA (19-11, punto 8: partículas con volumen que se parten y se juntan) ─────────────────
// Tanque CERRADO (paredes en x, periódico en z, sin borde abierto: no entra ni sale nada) con la franja del juego y una ola de
// partida que se mueve. Lo único que cambia el agua total es el REMUESTREO (`P_EMIT` añade donde se estira, `P_THIN` quita donde se
// apiña). Lo esperado: el agua total (hoy, partículas vivas; con masa por partícula, su suma) igual al principio y al final (±0,2 %)
// y sin burbujas falsas. Hoy falla: quitar donde se apiña quita agua COMPRIMIDA (ver `ApicFluidGameLevel`). `APIC_MASS_T` (s, 60).
void testApicFluidMassConserved() {
    BEGIN("liquido APIC: el remuestreo no crea ni destruye agua (tanque cerrado con olas)");
    // 0: el de serie (contraprueba: pierde agua) · 1: el que parte y junta (`Config::resampleConserve`).
    // `APIC_MASS_ONLY=0|1`: solo ese modo (depuración).
    static const int s_only = std::getenv("APIC_MASS_ONLY") ? std::atoi(std::getenv("APIC_MASS_ONLY")) : -1;
    for (int conserve = 0; conserve < 2; ++conserve) {
        if (s_only >= 0 && conserve != s_only) continue;
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = 120; c.ny = 21; c.nz = 8;
        c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
        c.resampleConserve = conserve == 1;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        c.fill.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.fill[(size_t)k * c.nx + i] = 1.52f + 0.2f * std::sin(0.15f * i);
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
        static const double s_t = std::getenv("APIC_MASS_T") ? std::atof(std::getenv("APIC_MASS_T")) : 60.0;
        std::vector<ApicFluid::ParticleState> ps;
        double mMin = 1e9, mMax = 0.0; size_t count = 0;
        auto total = [&]() {
            if (!f.readParticles(ps)) return -1.0;
            double m = 0.0; mMin = 1e9; mMax = 0.0;
            for (const auto& q : ps) { m += q.m; mMin = std::min(mMin, (double)q.m); mMax = std::max(mMax, (double)q.m); }
            count = ps.size();
            return m;
        };
        advance(f, 1);
        const double m0 = total();
        const size_t n0 = count;
        ApicFluid::MassCounters mc0; f.readMassCounters(mc0);
        double lo = m0, hi = m0;
        const int perRead = (int)std::lround(10.0 / c.dt);
        // CON el lazo del nivel, como en el juego (objetivo: el nivel medio del principio): en el modo que conserva, lo que crea el
        // remuestreo al tapar huecos lo devuelve él (`LevelLoop::drive`). El de serie, SIN lazo: la contraprueba es el remuestreo a
        // pelo (con el lazo, su presupuesto de quitar lo deja en −0,18 %: el lazo tapa la pérdida, no la quita).
        ApicFluid::LevelLoop loop;
        std::vector<float> surf;
        double level0 = 0.0; bool haveLevel0 = false;
        const int perLoop = 3;
        for (double t = 0.0; t < s_t; t += perRead * c.dt) {
            for (int s2 = 0; s2 < perRead; s2 += perLoop) {
                advance(f, perLoop);
                if (!f.readSurface(surf) || surf.empty()) continue;
                double mean = 0.0; for (float v : surf) mean += v; mean /= surf.size();
                if (!haveLevel0) { level0 = mean; haveLevel0 = true; }
                if (conserve) loop.drive(f, mean - level0, perLoop * c.dt);
            }
            const double m = total();
            lo = std::min(lo, m); hi = std::max(hi, m);
            // Cada 10 s: el agua, el error del nivel (filtrado), el mando de masa y lo que el remuestreo hizo.
            ApicFluid::MassCounters mc; f.readMassCounters(mc);
            // La COMPRESIÓN: masa media en las celdas hondas (agua con sus 6 vecinas de agua) / la de siembra (8).
            double deepMass = 0.0; int deepCells = 0;
            {
                std::vector<float> fc; std::vector<uint32_t> ty;
                if (f.readGrid(fc, ty)) {
                    std::vector<float> cm(ty.size(), 0.0f);
                    for (const auto& q : ps) {
                        const int i = std::clamp((int)std::floor(q.x.x / c.dx), 0, c.nx - 1), j = std::clamp((int)std::floor(q.x.y / c.dx), 0, c.ny - 1);
                        const int k = (((int)std::floor(q.x.z / c.dx)) % c.nz + c.nz) % c.nz;
                        cm[(size_t)(k * c.ny + j) * c.nx + i] += q.m;
                    }
                    auto at = [&](int i, int j, int k) -> uint32_t {
                        if (i < 0 || i >= c.nx || j < 0 || j >= c.ny) return 2u;
                        k = (k % c.nz + c.nz) % c.nz; return ty[(size_t)(k * c.ny + j) * c.nx + i];
                    };
                    for (int k = 0; k < c.nz; ++k) for (int j = 0; j < c.ny; ++j) for (int i = 0; i < c.nx; ++i) {
                        if (at(i, j, k) != 1u || at(i - 1, j, k) != 1u || at(i + 1, j, k) != 1u || at(i, j - 1, k) != 1u ||
                            at(i, j + 1, k) != 1u || at(i, j, k - 1) != 1u || at(i, j, k + 1) != 1u) continue;
                        deepMass += cm[(size_t)(k * c.ny + j) * c.nx + i]; ++deepCells;
                    }
                }
            }
            std::printf("      t %4.0f s · agua %+.2f %% · compresion %+.2f %% · gain %.4f · nivel %+.1f mm · masa %+.3f mm/s · partidas/creadas %lld · quitadas/juntadas %lld · permisos de quitar %lld\n",
                        t + perRead * c.dt, 100.0 * (m / m0 - 1.0), deepCells ? 100.0 * (deepMass / deepCells / 8.0 - 1.0) : 0.0,
                        f.config().densityGain, 1e3 * loop.errSmooth, 1e3 * loop.massRate,
                        (long long)(mc.resampleAdd - mc0.resampleAdd), (long long)(mc.resampleRemove - mc0.resampleRemove), (long long)mc.budget);
        }
        const double m1 = total();
        ApicFluid::MassCounters mc1; f.readMassCounters(mc1);
        std::vector<float> faces, field; std::vector<uint32_t> types;
        const int bubbles = f.readGrid(faces, types) ? countFalseBubbles(types, c) : -1;
        f.readField(field); f.readField(field);
        const int drawn = countDrawnBubbles(field, f.fieldDims());
        std::printf("    %s: agua %.1f -> %.1f (%+.2f %%) · entre %.1f y %.1f · particulas %zu -> %zu · masa por particula %.2f-%.2f · "
                    "%s +%lld -%lld en %.0f s · burbujas falsas %d (dibujadas %d)\n",
                    conserve ? "parte y junta" : "de serie (quita y anade)", m0, m1, 100.0 * (m1 / m0 - 1.0), lo, hi, n0, count, mMin, mMax,
                    conserve ? "partidas/juntadas" : "anadidas/quitadas", (long long)(mc1.resampleAdd - mc0.resampleAdd),
                    (long long)(mc1.resampleRemove - mc0.resampleRemove), s_t, bubbles, drawn);
        if (conserve) {
            CHECK(m0 > 0 && std::abs(m1 / m0 - 1.0) <= 0.005, "partiendo y juntando (y el lazo del nivel), el agua total no cambia (+-0,5 %)");
            CHECK(bubbles == 0 && drawn == 0, "y sin burbujas falsas (ni en la rejilla ni en el dibujo)");
        } else {
            CHECK(m0 > 0 && m1 / m0 - 1.0 < -0.01, "contraprueba: el remuestreo de serie pierde agua (> 1 %)");
        }
    }
}

// ── LA REJILLA DE CELDAS ALTAS SE VE IGUAL QUE LA UNIFORME (20-11, paso 1 del agua fina en todas partes) ───────────────────
// Mar HONDO (16 m, periódico, celdas de 12 cm) con una ola de 8 m y H 0,5 m que parte de la superficie desplazada. Con
// `Config::tallCellBand` (banda fina alrededor de la superficie + una celda alta hasta el lecho) tiene que salir LO MISMO que con
// la rejilla uniforme — "igual o mejor que ahora" (Andoni) — y mucho más barato: (1) la η de una estación en 60 s (rms de la
// diferencia ≤ 5 % de la de la ola), (2) el campo DIBUJADO a los 10 s (nodos que cambian de lado del umbral 0,5 ≤ 1 % de los de
// la superficie), (3) la energía de la altura a 60 s (±5 %), (4) sin burbujas, (5) coste ≤ 30 % del uniforme.
// `APIC_TALL_BAND` (celdas de la banda, 16), `APIC_TALL_T` (s, 60).
namespace {
struct TallRun { int shifted = 0; std::vector<double> eta, level; std::vector<float> field; glm::ivec3 fd{0}; double var0 = 0.0, var60 = 0.0, ms = 0.0; int bubbles = -1; bool ok = false; };
/// `layerCells` > 0: la CELDA ALTA COLAPSADA (fase 1b) — la rejilla 3D solo cubre los 7,2 m de arriba (60 filas) y debajo, por
/// columna, una celda alta de `layerCells` celdas (lecho negativo). El dibujo se compara desplazado esas filas.
TallRun runTallTank(int band, double seconds, int layerCells = 0, int nzOver = 0) {
    TallRun r;
    ApicFluid::Config c;
    c.periodicX = c.periodicZ = true;
    static const int s_nz = std::getenv("APIC_TALL_NZ") ? std::atoi(std::getenv("APIC_TALL_NZ")) : 4;   // A/B: un tanque más ancho (coste)
    c.dx = 0.12f; c.nx = 67; c.nz = nzOver > 0 ? nzOver : s_nz; c.ny = layerCells > 0 ? 146 - layerCells : 146;   // 8,04 m × 0,48 m; 16 m de agua + 1,5 m de aire
    c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
    c.tallCellBand = band;
    static const double s_A = std::getenv("APIC_TALL_A") ? std::atof(std::getenv("APIC_TALL_A")) : 0.25;   // depuración: 0 = en calma
    const double off = layerCells * c.dx, depth = 16.0 - off, A = s_A, L = c.nx * c.dx, kPi = 3.141592653589793;
    c.bed.assign((size_t)c.nx * c.nz, (float)-off);
    c.fill.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i)
        c.fill[(size_t)k * c.nx + i] = (float)(depth + A * std::cos(2.0 * kPi * (i + 0.5) * c.dx / L));
    ApicFluid f;
    if (!f.init(g_dev, c)) return r;
    std::vector<float> surf;
    const int per = 15;   // 0,25 s
    double msSum = 0.0; int msN = 0;
    for (double t = 0.0; t < seconds; t += per * c.dt) {
        for (int s1 = 0; s1 < per; ++s1) {   // un paso por frame: los tiempos de GPU (`gpuScopes`) son del último frame
            Context* x = g_dev->beginFrame();
            if (!x) break;
            f.step(x, 1);
            g_dev->endFrame();
            if ((s1 & 15) == 0) pumpWindowEvents();
            if (t < 1.0) continue;   // sin el arranque
            for (const auto& sc : g_dev->gpuScopes()) if (sc.name.rfind("apic", 0) == 0) msSum += sc.ms;
            ++msN;
        }
        if (!f.readSurface(surf) || surf.empty()) continue;
        double e = 0.0; for (int k = 0; k < c.nz; ++k) e += surf[(size_t)k * c.nx + 0];   // el VIENTRE (x = 0; en L/4 hay un nodo)
        // Menos el NIVEL MEDIO de esta corrida en ese instante: la ola (forma y fase), sin cuánto se hunde el agua por compresión — eso
        // va aparte (la uniforme se hunde MÁS: −3,8 cm a 20 s contra −2,3; contado dentro de la ola castigaba verse mejor).
        double lvl = 0.0; for (float v : surf) lvl += v; lvl /= surf.size();
        r.eta.push_back(e / c.nz - lvl);
        r.level.push_back(lvl + f.baseY() - depth);   // en el MUNDO: la rejilla puede haberse movido
        // EL FONDO SE MUEVE (20-11, "todo tiene que ser móvil"): con la capa, la rejilla sube 6 filas a los 20 s y baja 6 a los 40 s
        // en mitad de la ola; todo lo que el test pide vale también así. `APIC_TALL_NOSHIFT=1` lo quita.
        static const bool s_noShift = std::getenv("APIC_TALL_NOSHIFT") != nullptr;
        const double tn = t + per * c.dt;
        if (layerCells > 0 && !s_noShift && seconds > 25.0) {
            if (std::abs(tn - 20.0) < 0.5 * per * c.dt) r.shifted += f.shiftGrid(6) ? 1 : 0;
            if (std::abs(tn - 40.0) < 0.5 * per * c.dt) r.shifted += f.shiftGrid(-6) ? 1 : 0;
        }
        static const bool s_diag = std::getenv("APIC_TALL_DIAG") != nullptr;
        if (s_diag && r.eta.size() % 8 == 1) {
            std::vector<ApicFluid::ParticleState> ps; f.readParticles(ps);
            ApicFluid::MassCounters mc; f.readMassCounters(mc);
            double mn = 1e9, mx = -1e9, mean = 0.0; for (float v : surf) { mn = std::min(mn, (double)v); mx = std::max(mx, (double)v); mean += v; }
            mean /= surf.size();
            double var = 0.0; for (float v : surf) var += (v - mean) * (v - mean); var /= surf.size();
            std::vector<float> all12; f.readSurface(all12, 12);
            const size_t NC = (size_t)c.nx * c.nz;
            double uMax = 0.0, vMax = 0.0, gDev = 0.0;
            if (layerCells > 0 && all12.size() >= 12 * NC) {
                const double gHydro = c.gravity * c.dt * c.dx;   // pb − pt por fila, hidrostático
                for (size_t q = 0; q < NC; ++q) {
                    for (int pp = 6; pp < 10; ++pp) uMax = std::max(uMax, (double)std::abs(all12[pp * NC + q]));
                    for (int pp = 10; pp < 12; ++pp) vMax = std::max(vMax, (double)std::abs(all12[pp * NC + q]));
                    gDev = std::max(gDev, std::abs((all12[5 * NC + q] - all12[4 * NC + q]) / (layerCells - 1) - gHydro) / gHydro);
                }
            }
            std::printf("      [nivel] t %5.1f s · medio %+.4f m · energia (var) %.5f m2%s\n", t + per * c.dt, mean - depth, var,
                        layerCells > 0 ? (" · capa: |u| max " + std::to_string(uMax) + " m/s · |v interior| max " + std::to_string(vMax)
                                          + " m/s · gradiente vs hidrostatico " + std::to_string(100.0 * gDev) + " %").c_str() : "");
            std::vector<float> all; f.readSurface(all, 4);
            const size_t N = (size_t)c.nx * c.nz;
            std::printf("      [banda %d] t %5.1f s · vivas %zu · remuestreo +%lld -%lld · superficie %.2f..%.2f m · columna 0: suelo %.0f (%.2f m) lenta %.2f m\n",
                        band, t + per * c.dt, ps.size(), (long long)mc.resampleAdd, (long long)mc.resampleRemove, mn, mx,
                        all.size() >= 4 * N ? all[2 * N] : -1.0f, all.size() >= 4 * N ? all[2 * N] * c.dx : -1.0f, all.size() >= 4 * N ? all[3 * N] : -1.0f);
        }
        if (std::abs(t + per * c.dt - 10.0) < 0.5 * per * c.dt && f.readField(r.field) && f.readField(r.field)) r.fd = f.fieldDims();
        {   // LA ENVOLVENTE de la energía de la altura: la ola es ESTACIONARIA y su varianza va de máxima (desplazada) a ~0 (plana, todo
            // movimiento) dos veces por periodo — en un instante no dice nada (20-11: salían 0,03-5,0 en corridas parecidas). Máximo en los
            // primeros 5 s y en los últimos 5 s (más de dos periodos, T ≈ 2,3 s).
            double m = 0.0; for (float v : surf) m += v; m /= surf.size();
            double v2 = 0.0; for (float v : surf) v2 += (v - m) * (v - m);
            const double tn = t + per * c.dt;
            if (tn <= 5.0) r.var0 = std::max(r.var0, v2 / surf.size());
            if (tn >= seconds - 5.0) r.var60 = std::max(r.var60, v2 / surf.size());
        }
    }
    std::vector<float> faces; std::vector<uint32_t> types;
    r.bubbles = f.readGrid(faces, types) ? countFalseBubbles(types, c) : -1;
    r.ms = msN ? msSum / msN : 0.0;
    r.ok = !r.eta.empty();
    return r;
}
}
void testApicFluidTallCell() {
    BEGIN("liquido APIC: la rejilla de celdas altas se ve IGUAL que la uniforme en mar hondo, y cuesta mucho menos");
    // Band of 24 cells (16 makes the energy vary run to run).
    static const int s_band = std::getenv("APIC_TALL_BAND") ? std::atoi(std::getenv("APIC_TALL_BAND")) : 24;
    static const double s_t = std::getenv("APIC_TALL_T") ? std::atof(std::getenv("APIC_TALL_T")) : 60.0;
    // Dos uniformes: entre ellas, lo que ya cambia de una corrida a otra (no son deterministas: atómicos del remuestreo). Las
    // celdas altas no pueden cambiar el dibujo MÁS que eso (+ un margen).
    // `APIC_TALL_LAYER` (celdas, 85): la celda alta COLAPSADA debajo de una rejilla de 60 filas (fase 1b); 0 = la banda dentro de la
    // rejilla entera (fase 1a, `APIC_TALL_BAND`).
    static const int s_layer = std::getenv("APIC_TALL_LAYER") ? std::atoi(std::getenv("APIC_TALL_LAYER")) : 85;
    const TallRun u = runTallTank(0, s_t), u2 = runTallTank(0, s_t),
                  b = s_layer > 0 ? runTallTank(s_band, s_t, s_layer) : runTallTank(s_band, s_t);   // la capa Y la banda (partículas solo arriba)
    const int off = s_layer > 0 ? s_layer : 0;   // filas de nodos que la rejilla de la capa no tiene abajo
    CHECK(u.ok && b.ok, "las dos corridas dan superficie");
    if (!u.ok || !b.ok) return;
    const size_t n = std::min(u.eta.size(), b.eta.size());
    // La misma ola en los primeros 20 s (~9 periodos): después la uniforme se APAGA antes (amortiguación numérica en lo hondo,
    // medido 20-11: a 60 s le queda 1/3 de la energía de las celdas altas) y la diferencia castigaría que se vea MEJOR.
    const size_t nCmp = std::min(n, (size_t)(20.0 / 0.25));
    // EL RUIDO entre dos corridas iguales (uniforme contra uniforme): no son deterministas (atómicos) y una ola estacionaria de 60 s
    // amplifica cualquier diferencia de fase. Lo que se pide a las celdas altas es no apartarse MÁS que eso (+ un margen).
    double dUU = 0.0;
    for (size_t q = 0; q < std::min(nCmp, u2.eta.size()); ++q) dUU += (u.eta[q] - u2.eta[q]) * (u.eta[q] - u2.eta[q]);
    double d2 = 0.0, r2 = 0.0;
    for (size_t q = 0; q < nCmp; ++q) { d2 += (u.eta[q] - b.eta[q]) * (u.eta[q] - b.eta[q]); r2 += u.eta[q] * u.eta[q]; }
    const double rmsRel = std::sqrt(d2 / std::max(r2, 1e-12)), rmsUU = std::sqrt(dUU / std::max(r2, 1e-12));
    const double eUU = u.var60 > 0.0 ? u2.var60 / u.var60 : 0.0;
    int surfNodes = 0, flips = 0, flipsUU = 0;
    if (!u.field.empty() && !b.field.empty() && u.field.size() == u2.field.size() && b.fd.y == u.fd.y - off) {
        const glm::ivec3 d = u.fd, db = b.fd;
        for (int k = 0; k < d.z; ++k) for (int j = std::max(1, off + 1); j + 1 < d.y; ++j) for (int i = 0; i < d.x; ++i) {
            const size_t q = ((size_t)k * d.y + j) * d.x + i, qb = ((size_t)k * db.y + (j - off)) * db.x + i;
            const bool nearSurf = (u.field[q] >= 0.5f) != (u.field[q + d.x] >= 0.5f) || (u.field[q] >= 0.5f) != (u.field[q - d.x] >= 0.5f);
            if (!nearSurf) continue;
            ++surfNodes;
            flips += (u.field[q] >= 0.5f) != (b.field[qb] >= 0.5f);
            flipsUU += (u.field[q] >= 0.5f) != (u2.field[q] >= 0.5f);
        }
    }
    const double eRatio = u.var60 > 0.0 ? b.var60 / u.var60 : 0.0, eKeep = b.var0 > 0.0 ? b.var60 / b.var0 : 0.0;
    // EL COSTE, en un tanque ANCHO (64 celdas en z, 3 s): en el estrecho manda el coste fijo de los ~150 dispatches por paso (medido
    // 20-11: 45-71 % en el estrecho, 17 % en el ancho) y el reparto del trabajo no se ve.
    const TallRun cu = runTallTank(0, 3.0, 0, 64), cb = s_layer > 0 ? runTallTank(s_band, 3.0, s_layer, 64) : runTallTank(s_band, 3.0, 0, 64);
    // EL PERIODO contra AIRY (la referencia de verdad: la uniforme tampoco es exacta con 16 m y pocas iteraciones): onda estacionaria
    // lineal, ω² = g·k·tanh(k·h). Por los cruces por cero ascendentes de la estación (interpolados), con la media de los primeros 20 s.
    auto period = [](const std::vector<double>& e, double dtS, double tMax) {
        double m = 0.0; size_t n0 = std::min(e.size(), (size_t)(tMax / dtS)); for (size_t q = 0; q < n0; ++q) m += e[q]; m /= std::max(n0, (size_t)1);
        std::vector<double> ups;
        for (size_t q = 1; q < n0; ++q) if (e[q - 1] - m < 0.0 && e[q] - m >= 0.0) ups.push_back((q - 1 + (m - e[q - 1]) / (e[q] - e[q - 1])) * dtS);
        return ups.size() >= 2 ? (ups.back() - ups.front()) / (ups.size() - 1) : 0.0;
    };
    const double kW = 2.0 * 3.141592653589793 / (67 * 0.12), TAiry = 2.0 * 3.141592653589793 / std::sqrt(9.81 * kW * std::tanh(kW * 16.0));
    const double Tu = period(u.eta, 0.25, 20.0), Tb = period(b.eta, 0.25, 20.0);
    const double lvU = u.level.empty() ? 0.0 : u.level.back(), lvB = b.level.empty() ? 0.0 : b.level.back();
    if (s_layer > 0 && s_t > 25.0) {
        std::printf("    FONDO MOVIL: la rejilla se movio %d veces (+6 filas a 20 s, -6 a 40 s)\n", b.shifted);
        CHECK(std::getenv("APIC_TALL_NOSHIFT") || b.shifted == 2, "el fondo de la rejilla se mueve (sube y baja) en mitad de la ola");
    }
    std::printf("    NIVEL MEDIO al final: uniforme %+.3f m · celdas altas %+.3f m (lo que se hunde por compresion)\n", lvU, lvB);
    CHECK(std::abs(lvB) <= std::abs(lvU) + 0.01, "el nivel medio no se va mas que con la uniforme (+1 cm)");
    std::printf("    PERIODO (20 s): Airy %.3f s · uniforme %.3f (%+.1f %%) · celdas altas %.3f (%+.1f %%)\n", TAiry, Tu, 100.0 * (Tu / TAiry - 1.0),
                Tb, 100.0 * (Tb / TAiry - 1.0));
    for (size_t q = 0; q < n; q += 20) std::printf("      t %5.1f s · eta uniforme %+.3f · celdas altas %+.3f m\n", (q + 1) * 0.25, u.eta[q], b.eta[q]);
    std::printf("    ruido entre dos uniformes: ola rms %.1f %% · energia %.3f\n", 100.0 * rmsUU, eUU);
    std::printf("    uniforme: %.2f ms/paso · celdas altas (%s %d, banda %d): %.2f ms/paso (%.0f %%) · eta en la estacion: rms de la diferencia %.1f %% "
                "· dibujo a 10 s: %d de %d nodos de superficie cambian (%.2f %%; entre dos uniformes %d) · energia (envolvente) a %.0f s %.3f del uniforme (%.3f de la suya inicial) · burbujas %d / %d\n",
                u.ms, s_layer > 0 ? "capa colapsada de" : "banda", s_layer > 0 ? s_layer : s_band, s_band, b.ms, u.ms > 0.0 ? 100.0 * b.ms / u.ms : 0.0, 100.0 * rmsRel, flips, surfNodes,
                surfNodes ? 100.0 * flips / surfNodes : 0.0, flipsUU, s_t, eRatio, eKeep, u.bubbles, b.bubbles);
    CHECK(rmsRel <= std::max(0.05, 1.5 * rmsUU), "la misma ola en la estacion en los primeros 20 s (rms <= max(5 %, 1,5 x el ruido entre uniformes))");
    CHECK(Tb > 0.0 && std::abs(Tb / TAiry - 1.0) <= std::max(std::abs(Tu / TAiry - 1.0), 0.01) + 0.005,
          "el PERIODO no se aparta de Airy mas que el de la uniforme (o del 1 %) — igual o mejor");
    // El ruido sale de UN par de uniformes y él mismo varía (4-16 nodos de 536 en corridas iguales): x2 + 2 % de margen.
    CHECK(surfNodes > 0 && flips <= 2 * flipsUU + surfNodes / 50, "el mismo DIBUJO: no cambia mas nodos de superficie que dos uniformes entre si (x2 + 2 %)");
    // IGUAL O MEJOR (Andoni): la uniforme pierde energía de la ola por amortiguación numérica (el solver amortigua más que el agua
    // real, ver `ApicFluidSeaTile`); las celdas altas no pueden perder MÁS, ni crearla de la nada.
    CHECK(eRatio >= std::min(0.95, 0.95 * std::min(eUU, 1.0 / std::max(eUU, 1e-9))), "la ola no pierde mas energia que con la rejilla uniforme (>= 0,95, o lo que ya varia entre uniformes)");
    CHECK(eKeep <= 1.02, "y no la crea de la nada (<= 1,02 de su energia inicial)");
    CHECK(b.bubbles == 0, "sin burbujas falsas");
    std::printf("    COSTE en el tanque ancho (67 x 64 columnas): uniforme %.2f ms/paso · celdas altas %.2f (%.0f %%)\n", cu.ms, cb.ms,
                cu.ms > 0.0 ? 100.0 * cb.ms / cu.ms : 0.0);
    CHECK(cu.ms > 0.0 && cb.ms <= 0.30 * cu.ms, "y cuesta <= 30 % del uniforme en un tanque ancho (16 m de agua: la banda es ~1/8 de la columna)");
}

// ── LA FRANJA DEL JUEGO CON CELDAS ALTAS (20-11, `LiquidPatch` con `HARUKA_LIQUID_TALL=1`) ──────────────────────────────────────
// Como la coloca el juego: celdas de 0,12 m, 37 m × 0,96 m (periódica de través), rejilla de 4,8 m sobre el reposo; el lecho de
// VERDAD (23 m de hondo en el extremo de mar, subiendo hasta la playa) con la celda alta debajo, banda de partículas y el fondo de
// la rejilla siguiendo a ~λ/2 (`followSurface` cada segundo, lo que hace `LiquidPatch`). Entra un mar de fondo de 20 cm, T 6,8 s.
// Contra lo de hoy (fondo FALSO a la altura de la rejilla): sin burbujas, el nivel no se va, menos partículas, la ola llega.
namespace {
struct StripRun { double levelDrift = 0.0, waveNear = 0.0, ms = 0.0; size_t particles = 0; int bubbles = 0, shifts = 0; bool ok = false; };
StripRun runTallStrip(bool tall, double seconds) {
    StripRun r;
    ApicFluid::Config c;
    c.periodicZ = true; c.dx = 0.12f; c.nx = 308; c.nz = 8; c.ny = 40;
    c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
    const double rest = 3.3, a = 0.2, T = 6.8, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T, deep = 23.3;
    if (tall) c.tallCellBand = 24;
    c.fillLevel = (float)rest;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        const double x = (i + 0.5) * c.dx, depth = deep * (1.0 - x / (c.nx * c.dx)) - 0.4;   // a la playa (algo de orilla seca)
        const double b = rest - depth;
        c.bed[(size_t)k * c.nx + i] = (float)std::clamp(b, tall ? -1e9 : 0.0, c.ny * (double)c.dx);
    }
    double kk = om * om / g; for (int it = 0; it < 60; ++it) kk = om * om / (g * std::tanh(kk * deep));
    const double lambda = 2.0 * kPi / kk;
    ApicFluid f;
    if (!f.init(g_dev, c)) return r;
    const float bandW = (float)(c.nx * c.dx * 0.15);
    f.setInflowColumns(bandW);
    std::vector<float> eta((size_t)c.nx * c.nz, (float)rest), surf;
    std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
    const int per = 3;
    double l0 = 0.0, l1 = 0.0; int n0 = 0, n1 = 0; double msSum = 0.0; int msN = 0;
    double nearMax = -1e9, nearMin = 1e9;
    ApicFluid::LevelLoop loop;
    for (double t = 0.0; t < seconds; t += per * c.dt) {
        const double base = f.baseY();   // el mar de fuera, en y LOCAL de la rejilla (se mueve)
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            const double x = (i + 0.5) * c.dx, ramp = std::min(1.0, t / (2.0 * T)), ph = om * t - kk * x;
            const size_t q = (size_t)k * c.nx + i;
            eta[q] = (float)(rest - base + ramp * a * std::sin(ph));
            vel[q] = glm::vec3((float)(ramp * a * om / std::tanh(kk * deep) * std::sin(ph)), 0.0f, 0.0f);
        }
        f.updateInflowColumns(eta, vel);
        for (int s1 = 0; s1 < per; ++s1) {
            Context* x = g_dev->beginFrame(); if (!x) break;
            f.step(x, 1); g_dev->endFrame();
            if (t > 2.0) { for (const auto& sc : g_dev->gpuScopes()) if (sc.name.rfind("apic", 0) == 0) msSum += sc.ms; ++msN; }
        }
        pumpWindowEvents();
        if (!f.readSurface(surf) || surf.empty()) continue;
        double m = 0.0; int mn = 0;
        for (int k = 0; k < c.nz; ++k) for (int i = (int)(0.2 * c.nx); i < (int)(0.5 * c.nx); ++i) { m += surf[(size_t)k * c.nx + i] + f.baseY() - rest; ++mn; }
        m /= std::max(mn, 1);
        loop.drive(f, m, per * c.dt);
        if (t > 15.0 && t < 25.0) { l0 += m; ++n0; }
        if (t > seconds - 10.0) { l1 += m; ++n1; }
        if (t > seconds - 2.0 * T) {   // la ola cerca de la orilla (x ≈ 30 m)
            double e = 0.0; for (int k = 0; k < c.nz; ++k) e += surf[(size_t)k * c.nx + (int)(30.0 / c.dx)]; e /= c.nz;
            nearMax = std::max(nearMax, e); nearMin = std::min(nearMin, e);
        }
        // EL FONDO MÓVIL, como `LiquidPatch`: ~λ/2 bajo la superficie media de fuera, cada segundo.
        if (tall && std::fmod(t, 1.0) < per * c.dt) {
            const double need = std::clamp(0.5 * lambda, (24 * 2 / 3 + 4) * (double)c.dx, c.ny * c.dx - 1.5);
            if (f.followSurface(rest - f.baseY(), need, 4) != 0) ++r.shifts;
        }
    }
    std::vector<float> faces; std::vector<uint32_t> types;
    r.bubbles = f.readGrid(faces, types) ? countFalseBubbles(types, c) : -1;
    std::vector<ApicFluid::ParticleState> ps; f.readParticles(ps); r.particles = ps.size();
    r.levelDrift = (n0 && n1) ? l1 / n1 - l0 / n0 : 0.0;
    r.waveNear = nearMax - nearMin;
    r.ms = msN ? msSum / msN : 0.0;
    r.ok = n0 > 0 && n1 > 0;
    return r;
}
}
void testApicFluidTallStrip() {
    BEGIN("liquido APIC: la franja del juego con celdas altas (lecho de verdad, banda, fondo movil) frente al fondo falso de hoy");
    static const double s_t = std::getenv("APIC_STRIP_T") ? std::atof(std::getenv("APIC_STRIP_T")) : 90.0;
    const StripRun u = runTallStrip(false, s_t), b = runTallStrip(true, s_t);
    std::printf("    fondo falso: %.2f ms/paso · %zu particulas · deriva del nivel %+.3f m · ola cerca de la orilla %.2f m · burbujas %d\n",
                u.ms, u.particles, u.levelDrift, u.waveNear, u.bubbles);
    std::printf("    celdas altas: %.2f ms/paso · %zu particulas · deriva del nivel %+.3f m · ola cerca de la orilla %.2f m · burbujas %d · el fondo se movio %d veces\n",
                b.ms, b.particles, b.levelDrift, b.waveNear, b.bubbles, b.shifts);
    CHECK(u.ok && b.ok, "las dos franjas corren");
    CHECK(b.bubbles == 0, "sin burbujas falsas");
    CHECK(std::abs(b.levelDrift) <= std::max(0.02, std::abs(u.levelDrift) + 0.01), "el nivel no se va (+-2 cm, o no mas que con el fondo falso)");
    CHECK(b.waveNear >= 0.7 * u.waveNear, "la ola llega a la orilla (al menos el 70 % de la de hoy)");
    CHECK(b.particles < u.particles, "con menos particulas");
    CHECK(b.shifts >= 1, "el fondo de la rejilla se mueve (sigue a la ola)");
}

// ── LOS NIVELES ANIDADOS: UN FINO DENTRO DE UN GRUESO (20-11, paso 2 del agua fina en todas partes) ─────────────────────────
// Una PLAYA de 37 m (lecho 0,23 → reposo + 0,30 m: la línea de agua en x ≈ 30 m; la banda de entrada del extremo de tierra queda
// SECA, así que solo fuerza el de mar), ola de 10 cm T 4 s por el extremo de mar (5,5 m, analítica), periódica de través y ANCHA
// (`APIC_NEST_NZ`, de serie 48 celdas finas = 5,8 m: en una franja de 1 m manda el coste fijo de los dispatches, no el trabajo).
// REFERENCIA: todo a 0,12 m (dt 1/60), DOS veces (la segunda da el RUIDO entre corridas iguales). ANIDADO: un GRUESO de 0,24 m
// (dt 1/30) y dentro un FINO de 0,12 m de x 12,5 a 30,7 m (con la orilla y la rotura dentro), 2 pasos por cada uno del grueso,
// alimentado en la GPU (`ApicFluid::feedFrom`, sus columnas de entrada, en sus dos extremos).
// Los tres con el remuestreo que CONSERVA y el nivel en lazo cerrado como el juego (`LevelLoop::drive`): en el modo de serie el lazo
// solo sabe subir el nivel, y el fino (dos bordes, poca área) se llenaba +2 cm (medido 20-11).
// Lo que fija: (1) el feed entrega el grueso tal cual (contra la CPU); (2) en 5 estaciones mojadas del interior del parche, la cota
// (sin su media) del fino se parece a la referencia MÁS que la del grueso solo, y (3) se aparta de ella como mucho el doble del
// ruido entre dos referencias (mín. 10 %): "igual o mejor que ahora"; (4) el nivel medio, a ±1 cm del de la referencia; (5) sin
// burbujas; (6) el par cuesta menos que todo fino.
// Diagnóstico: `APIC_NEST_T` (s), `APIC_NEST_NZ`, `APIC_NEST_BAND` (m, banda del fino), `APIC_NEST_LEVEL=0` (sin lazo),
// `APIC_NEST_CSV=<ruta>` (las series de las estaciones).
namespace {
struct NestSeries { std::vector<std::vector<double>> eta; double ms = 0.0; int bubbles = -1; bool ok = false; };
}
void testApicFluidNested() {
    BEGIN("liquido APIC: niveles anidados — un fino (0,12 m) dentro de un grueso (0,24 m), alimentado en la GPU y con su propio paso");
    static const double s_t = std::getenv("APIC_NEST_T") ? std::atof(std::getenv("APIC_NEST_T")) : 60.0;
    static const int s_nz = std::getenv("APIC_NEST_NZ") ? std::max(2, std::atoi(std::getenv("APIC_NEST_NZ")) & ~1) : 48;
    static const float s_band = std::getenv("APIC_NEST_BAND") ? (float)std::atof(std::getenv("APIC_NEST_BAND")) : 0.5f;   // 20-11: 1,5 m → 21,8 % con fuente perfecta, 0,5 m → 9,9 %
    static const bool s_level = !(std::getenv("APIC_NEST_LEVEL") && std::getenv("APIC_NEST_LEVEL")[0] == '0');
    static const char* s_csv = std::getenv("APIC_NEST_CSV");
    const double rest = 1.52, a = 0.10, T = 4.0, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T, Lx = 36.96;
    static const double s_x0 = std::getenv("APIC_NEST_X0") ? std::atof(std::getenv("APIC_NEST_X0")) : 12.48;   // dónde empieza el fino
    const double bed0 = 0.23, bed1 = rest + 0.30, seaBand = Lx * 0.15, x0 = s_x0, tSample = 20.0;
    auto bedAt = [&](double x) { return bed0 + (bed1 - bed0) * x / Lx; };
    double kk = om * om / g; for (int it = 0; it < 60; ++it) kk = om * om / (g * std::tanh(kk * (rest - bed0)));
    const double xs[] = { 15.0, 18.0, 21.0, 24.0, 27.0 };   // mojadas, dentro del parche y fuera de su banda
    const int nSt = (int)(sizeof(xs) / sizeof(xs[0]));
    auto makeCfg = [&](float dx, int nx, int ny, int nz, float dt, double xOff) {
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = dx; c.nx = nx; c.ny = ny; c.nz = nz; c.dt = dt; c.pressureIters = 4; c.pressureMgCycles = 3;
        c.fillLevel = (float)rest; c.resampleConserve = true;
        c.bed.assign((size_t)nx * nz, 0.0f);
        for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) c.bed[(size_t)k * nx + i] = (float)bedAt(xOff + (i + 0.5) * dx);
        return c;
    };
    // EL MAR, solo en su extremo (x < seaBand): la ola lineal con rampa de 2 periodos. Más allá, reposo (donde hay agua) o el lecho
    // (seco): la banda de tierra no fuerza nada.
    auto feedSea = [&](ApicFluid& f, const ApicFluid::Config& c, double t, std::vector<float>& eta, std::vector<glm::vec3>& vel) {
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            const double x = (i + 0.5) * c.dx, b = bedAt(x), ramp = std::min(1.0, t / (2.0 * T)), ph = om * t - kk * x;
            const size_t q = (size_t)k * c.nx + i;
            if (x < seaBand) {
                eta[q] = (float)(rest + ramp * a * std::sin(ph));
                vel[q] = glm::vec3((float)(ramp * a * om / std::tanh(kk * (rest - b)) * std::sin(ph)), 0.0f, 0.0f);
            } else { eta[q] = (float)std::max(rest, b); vel[q] = glm::vec3(0.0f); }
        }
        f.updateInflowColumns(eta, vel);
    };
    // La cota en la estación (media de través, − reposo).
    auto stationEta = [&](const std::vector<float>& sf, const ApicFluid::Config& c, double xOff, double x) {
        const int i = std::clamp((int)std::floor((x - xOff) / c.dx), 0, c.nx - 1);
        double e = 0.0; for (int k = 0; k < c.nz; ++k) e += sf[(size_t)k * c.nx + i];
        return e / c.nz - rest;
    };
    // El error de nivel del lazo: su media − la de su fuente, en sus columnas HONDAS del interior (sin bandas ni orilla, donde la
    // sobreelevación de la rotura es física). Fuente = el reposo (referencia, grueso) o lo que le da el grueso (fino).
    auto levelErr = [&](const std::vector<float>& own, const std::vector<float>* in, const ApicFluid::Config& c, double xOff, double band) {
        double so = 0.0, si = 0.0; int n = 0;
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            const double x = xOff + (i + 0.5) * c.dx;
            if ((i + 0.5) * c.dx < band || (c.nx - i - 0.5) * c.dx < band || bedAt(x) > rest - 0.3) continue;
            const size_t q = (size_t)k * c.nx + i;
            so += own[q]; si += in ? (*in)[q] : rest; ++n;
        }
        return n ? (so - si) / n : 0.0;
    };
    // La media de la superficie de un líquido en sus columnas HONDAS con x en [xa, xb] (m sobre el reposo).
    auto meanSpan = [&](const std::vector<float>& own, const ApicFluid::Config& c, double xOff, double xa, double xb) {
        double so = 0.0; int n = 0;
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            const double x = xOff + (i + 0.5) * c.dx;
            if (x < xa || x > xb || bedAt(x) > rest - 0.3) continue;
            so += own[(size_t)k * c.nx + i]; ++n;
        }
        return n ? so / n - rest : 0.0;
    };
    auto gpuMs = [&]() { double ms = 0.0; for (const auto& sc : g_dev->gpuScopes()) if (sc.name.rfind("apic", 0) == 0) ms += sc.ms; return ms; };
    std::vector<float> surf;

    // 1. LA REFERENCIA (dos veces): todo fino.
    auto runRef = [&]() {
        NestSeries r;
        ApicFluid::Config c = makeCfg(0.12f, 308, 21, s_nz, 1.0f / 60.0f, 0.0);
        ApicFluid f; if (!f.init(g_dev, c)) return r;
        f.setInflowColumns((float)seaBand);
        std::vector<float> eta((size_t)c.nx * c.nz); std::vector<glm::vec3> vel(eta.size());
        ApicFluid::LevelLoop loop;
        double ms = 0.0; int msN = 0;
        for (double t = 0.0; t < s_t; t += 2.0 / 60.0) {
            feedSea(f, c, t, eta, vel);
            if (s_level && f.readSurface(surf)) loop.drive(f, levelErr(surf, nullptr, c, 0.0, seaBand), 2.0 / 60.0);
            for (int s = 0; s < 2; ++s) {
                Context* x = g_dev->beginFrame(); if (!x) return r;
                f.step(x, 1); g_dev->endFrame();
                if (t > 2.0) { ms += gpuMs(); ++msN; }
            }
            if (t > tSample && f.readSurface(surf)) { std::vector<double> e; for (double xq : xs) e.push_back(stationEta(surf, c, 0.0, xq)); r.eta.push_back(e); }
            if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
        }
        r.ms = msN ? 2.0 * ms / msN : 0.0;   // por 1/30 s (2 pasos)
        std::vector<float> fv; std::vector<uint32_t> ty; r.bubbles = f.readGrid(fv, ty) ? countFalseBubbles(ty, c) : -1;
        r.ok = true;
        return r;
    };
    const NestSeries ref = runRef(), ref2 = runRef();
    CHECK(ref.ok && ref2.ok, "las dos referencias corren");

    // 2. ANIDADO.
    NestSeries coarseOnly, fine;
    {
        // `APIC_NEST_FEEDREF=1` (diagnóstico): el "grueso" es otra referencia de 0,12 m (2 pasos): separa lo que pone el BORDE del fino
        // de lo que le llega del grueso.
        static const bool s_feedRef = std::getenv("APIC_NEST_FEEDREF") != nullptr;
        ApicFluid::Config cc = s_feedRef ? makeCfg(0.12f, 308, 21, s_nz, 1.0f / 60.0f, 0.0) : makeCfg(0.24f, 154, 11, s_nz / 2, 1.0f / 30.0f, 0.0);
        // Dónde acaba el fino (`APIC_NEST_X1`): con la orilla y TODO el lavado dentro (la ola sube por la playa más allá de la línea de
        // agua de reposo, ~30 m; cortarlo en 30,7 m era una pared en el lavado: 30 % de error en x 27 m con fuente perfecta).
        static const double s_x1 = std::getenv("APIC_NEST_X1") ? std::atof(std::getenv("APIC_NEST_X1")) : Lx;
        ApicFluid::Config cf = makeCfg(0.12f, (int)std::lround((s_x1 - x0) / 0.12), 21, s_nz, 1.0f / 60.0f, x0);
        ApicFluid fc, ff;
        if (!fc.init(g_dev, cc) || !ff.init(g_dev, cf)) { CHECK(false, "grueso y fino creados"); return; }
        fc.setInflowColumns((float)seaBand);
        // CÓMO le llega el grueso al fino: `APIC_NEST_SRC=1` su campo 3D tal cual en la franja (`setInflow`, la fuente 3D: el mismo
        // camino que el azulejo de mar) · de serie, por columnas (`feedFrom` → `setInflowColumns`, una u por columna).
        static const bool s_src = std::getenv("APIC_NEST_SRC") && std::getenv("APIC_NEST_SRC")[0] == '1';
        if (s_src) { ApicFluid::Inflow in; in.width = s_band; in.offset = glm::vec2((float)x0, 0.0f); ff.setInflow(&fc, in); }
        else ff.setInflowColumns(s_band, true);   // sus dos bordes, del grueso (en la GPU)
        const double fx1 = x0 + cf.nx * cf.dx;
        std::vector<float> eta((size_t)cc.nx * cc.nz); std::vector<glm::vec3> vel(eta.size());
        ApicFluid::LevelLoop loopC, loopF;
        double ms = 0.0; int msN = 0;
        bool feedChecked = false;
        for (double t = 0.0; t < s_t; t += 2.0 / 60.0) {
            // EL FEED, A MITAD (t ≈ 10 s, ola llena): lo que dejó en las columnas del fino = el grueso interpolado en la CPU.
            if (!feedChecked && !s_src && t > 10.0) {
                feedChecked = true;
                std::vector<float> cs, cFaces, ie, iv; std::vector<uint32_t> ct;
                if (fc.readSurface(cs) && fc.readGrid(cFaces, ct) && ff.readInflowColumns(ie, iv)) {
                    const int nxU = cc.nx + 1;
                    auto surfC = [&](double x, double z) {
                        const double gx = x / cc.dx - 0.5, gz = z / cc.dx - 0.5;
                        const int i0 = (int)std::floor(gx), k0 = (int)std::floor(gz);
                        double r = 0.0;
                        for (int q = 0; q < 4; ++q) {
                            const int i = std::clamp(i0 + (q & 1), 0, cc.nx - 1), k = ((k0 + (q >> 1)) % cc.nz + cc.nz) % cc.nz;
                            r += ((q & 1) ? gx - i0 : 1.0 - (gx - i0)) * ((q >> 1) ? gz - k0 : 1.0 - (gz - k0)) * cs[(size_t)k * cc.nx + i];
                        }
                        return r;
                    };
                    auto uC = [&](double x, double y, double z) {   // caras u: (i, j+0,5, k+0,5)·dx
                        const double gx = x / cc.dx, gy = y / cc.dx - 0.5, gz = z / cc.dx - 0.5;
                        const int i0 = (int)std::floor(gx), j0 = (int)std::floor(gy), k0 = (int)std::floor(gz);
                        double r = 0.0;
                        for (int q = 0; q < 8; ++q) {
                            const int i = std::clamp(i0 + (q & 1), 0, nxU - 1), j = std::clamp(j0 + ((q >> 1) & 1), 0, cc.ny - 1);
                            const int k = ((k0 + (q >> 2)) % cc.nz + cc.nz) % cc.nz;
                            const double w = ((q & 1) ? gx - i0 : 1.0 - (gx - i0)) * (((q >> 1) & 1) ? gy - j0 : 1.0 - (gy - j0))
                                           * ((q >> 2) ? gz - k0 : 1.0 - (gz - k0));
                            r += w * cFaces[(size_t)(k * cc.ny + j) * nxU + i];
                        }
                        return r;
                    };
                    double eWorst = 0.0, uWorst = 0.0, uMax = 0.0;
                    for (int k = 0; k < cf.nz; ++k) for (int i = 0; i < cf.nx; ++i) {
                        const double x = x0 + (i + 0.5) * cf.dx, z = (k + 0.5) * cf.dx, e = surfC(x, z);
                        const size_t c = (size_t)k * cf.nx + i;
                        eWorst = std::max(eWorst, std::abs(ie[c] - e));
                        // La u MEDIA de la columna (8 muestras del lecho a la superficie), como `fluid_nest_feed.comp`.
                        const double b = bedAt(x);
                        double u = 0.0; for (int q = 0; q < 8; ++q) u += uC(x, b + (q + 0.5) / 8.0 * std::max(e - b, 0.0), z) / 8.0;
                        uWorst = std::max(uWorst, std::abs(iv[3 * c] - u)); uMax = std::max(uMax, std::abs(u));
                    }
                    std::printf("    el feed a t %.1f s: |cota − grueso| max %.2e m · |u − grueso| max %.2e m/s (|u| max %.3f)\n", t, eWorst, uWorst, uMax);
                    CHECK(eWorst < 1e-4 && uWorst < 1e-3 + 1e-3 * uMax, "el feed entrega al fino la cota y la velocidad del grueso (contra la CPU)");
                } else CHECK(false, "lecturas del feed");
            }
            feedSea(fc, cc, t, eta, vel);
            if (s_level) {
                if (fc.readSurface(surf)) loopC.drive(fc, levelErr(surf, nullptr, cc, 0.0, seaBand), 2.0 / 60.0);
                std::vector<float> cs;
                if (fc.readSurface(cs) && ff.readSurface(surf))
                    loopF.drive(ff, meanSpan(surf, cf, x0, x0 + s_band, fx1 - s_band) - meanSpan(cs, cc, 0.0, x0 + s_band, fx1 - s_band), 2.0 / 60.0);
            }
            Context* x = g_dev->beginFrame(); if (!x) break;
            fc.step(x, s_feedRef ? 2 : 1);                           // el grueso: un paso (dt 1/30)
            if (!s_src) ff.feedFrom(x, fc, glm::vec3((float)x0, 0.0f, 0.0f));   // su estado, a los bordes del fino
            ff.step(x, 2);                                           // el fino: dos (dt 1/60)
            g_dev->endFrame();
            if (t > 2.0) { ms += gpuMs(); ++msN; }
            if (t > tSample) {
                std::vector<double> ec, ef;
                if (fc.readSurface(surf)) for (double xq : xs) ec.push_back(stationEta(surf, cc, 0.0, xq));
                if (ff.readSurface(surf)) for (double xq : xs) ef.push_back(stationEta(surf, cf, x0, xq));
                if ((int)ec.size() == nSt && (int)ef.size() == nSt) { coarseOnly.eta.push_back(ec); fine.eta.push_back(ef); }
            }
            if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
        }
        fine.ms = msN ? ms / msN : 0.0;
        std::vector<float> fv; std::vector<uint32_t> ty; fine.bubbles = ff.readGrid(fv, ty) ? countFalseBubbles(ty, cf) : -1;
        coarseOnly.ok = fine.ok = !fine.eta.empty();
    }

    // 3. LAS CIFRAS. rms de la diferencia SIN la media de cada uno (lo que se ve: la ola), sumada en las estaciones, relativa a la
    // ola de la referencia; el nivel, aparte (media en las estaciones y en el tiempo).
    auto mean = [&](const NestSeries& s, int st) { double m = 0.0; for (const auto& r : s.eta) m += r[(size_t)st]; return s.eta.empty() ? 0.0 : m / s.eta.size(); };
    auto rmsRel = [&](const NestSeries& s) {
        double d2 = 0.0, r2 = 0.0;
        for (int st = 0; st < nSt; ++st) {
            const double ms = mean(s, st), mr = mean(ref, st);
            const size_t n = std::min(s.eta.size(), ref.eta.size());
            for (size_t q = 0; q < n; ++q) {
                const double d = (s.eta[q][(size_t)st] - ms) - (ref.eta[q][(size_t)st] - mr), r = ref.eta[q][(size_t)st] - mr;
                d2 += d * d; r2 += r * r;
            }
        }
        return std::sqrt(d2 / std::max(r2, 1e-12));
    };
    auto level = [&](const NestSeries& s) { double m = 0.0; for (int st = 0; st < nSt; ++st) m += mean(s, st); return m / nSt; };
    const double noise = rmsRel(ref2), rC = rmsRel(coarseOnly), rF = rmsRel(fine);
    std::printf("    %d estaciones (x 15-27 m), %.0f-%.0f s: rms de la ola frente a la referencia · ruido (2.ª referencia) %.1f %% · grueso solo %.1f %% · fino anidado %.1f %%\n",
                nSt, tSample, s_t, 100.0 * noise, 100.0 * rC, 100.0 * rF);
    std::printf("    nivel medio (m sobre el reposo): referencia %+.4f · 2.ª %+.4f · grueso %+.4f · fino %+.4f\n", level(ref), level(ref2), level(coarseOnly), level(fine));
    std::printf("    coste por 1/30 s (nz %d): referencia %.2f ms · grueso + fino anidado %.2f ms (%.0f %%) · burbujas: referencia %d, fino %d\n",
                s_nz, ref.ms, fine.ms, ref.ms > 0.0 ? 100.0 * fine.ms / ref.ms : 0.0, ref.bubbles, fine.bubbles);
    if (s_csv) if (FILE* fo = std::fopen(s_csv, "w")) {
        std::fprintf(fo, "q");
        for (const char* w : { "ref", "ref2", "coarse", "fine" }) for (double xq : xs) std::fprintf(fo, ",%s_%.1f", w, xq);
        std::fprintf(fo, "\n");
        const size_t n = std::min({ ref.eta.size(), ref2.eta.size(), fine.eta.size() });
        for (size_t q = 0; q < n; ++q) {
            std::fprintf(fo, "%zu", q);
            for (const NestSeries* s : std::initializer_list<const NestSeries*>{ &ref, &ref2, &coarseOnly, &fine }) for (int st = 0; st < nSt; ++st) std::fprintf(fo, ",%.5f", s->eta[q][(size_t)st]);
            std::fprintf(fo, "\n");
        }
        std::fclose(fo);
    }
    CHECK(fine.ok && rF < rC, "dentro del parche, el fino da la ola de la referencia MEJOR que el grueso solo");
    CHECK(rF <= std::max(2.0 * noise, 0.10), "y se aparta de ella como mucho el doble del ruido entre dos referencias (min. 10 %)");
    CHECK(std::abs(level(fine) - level(ref)) <= 0.01, "el nivel medio del fino, a +-1 cm del de la referencia");
    CHECK(fine.bubbles == 0, "sin burbujas en el fino");
    CHECK(fine.ms > 0.0 && fine.ms < ref.ms, "el par cuesta menos que todo fino");
}

// ── EL AZULEJO DE MAR ABIERTO: calma, giro y semejanza de Froude ────────────────────────────────
// Mar hondo, periódico en x y z. Lo que se comprueba es lo que permite COMPARTIR un azulejo para todo
// el mar abierto:
//   1. CALMA: sin olas de partida, tras miles de pasos sigue en calma (ni la presión ni la corrección
//      de volumen meten energía);
//   2. GIRO: el mismo mar de partida girado 90° da la misma altura;
//   3. FROUDE: el mismo mar con el espacio ×4, el tiempo ×2 y las alturas ×4 da alturas ×4;
//   4. y cuánta altura conserva la ola (cifra vigilada: el solver amortigua más que el agua real).
// ⚠️ Antes este test pedía que el oleaje SALIERA DEL VIENTO dentro del azulejo, y "salía" — era un
// artefacto de la superficie de primer orden. Con la superficie sub-celda (fluido fantasma) el viento
// a escala resuelta no levanta mar en 17 minutos, que es lo físico: en el mar real el viento alimenta
// olas de centímetros que la rejilla no tiene, y la energía pasa a las largas. Eso lo hace el NIVEL DE
// ENERGÍA, que le dará al azulejo su oleaje (ver TODO, "UN solo líquido").
namespace {
struct TileStats {
    double hs0 = 0.0, hsEarly = 0.0, hs = 0.0; int lost = 0; bool ok = false;
    /// La energía por m² cada 100 pasos (desde el 100): de la ALTURA (½ρg⟨η'²⟩) y del MOVIMIENTO (½ρ⟨v²⟩ de las partículas).
    std::vector<int> step; std::vector<double> pe, ke; double e0 = 0.0;
};
TileStats runTile(float lengthScale, bool rotate, bool flat, int steps) {
    TileStats r;
    const float g = 9.81f, speedRef = 2.0f;
    const float Lref = speedRef * speedRef / g * lengthScale;     // escala de longitud (U²/g)
    const float Tref = speedRef / g * std::sqrt(lengthScale);      // y de tiempo (U/g), Froude
    ApicFluid::Config c;
    c.periodicX = c.periodicZ = true;
    c.nx = c.nz = 48; c.ny = 16;
    c.dx = 0.5f * Lref;
    c.dt = 0.25f * Tref;
    const float depth = 8 * c.dx;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    c.fill.assign((size_t)c.nx * c.nz, depth);
    if (!flat) {
        // Un mar de partida: cuatro ondas en distintas direcciones (número de onda en vueltas por azulejo).
        struct Mode { int mx, mz; float amp, phase; };
        const Mode modes4[] = { { 2, 1, 1.0f, 0.3f }, { 3, -2, 0.7f, 1.1f }, { 1, 3, 0.5f, 2.0f }, { 4, 0, 0.4f, 0.7f } };
        const Mode modes1[] = { { 2, 0, 1.0f, 0.0f }, { 0, 0, 0.0f, 0.0f }, { 0, 0, 0.0f, 0.0f }, { 0, 0, 0.0f, 0.0f } };
        // `APIC_LINEAR`: una sola onda PEQUEÑA (pendiente ~0,05): lo que pierda es pérdida numérica.
        const bool lin = std::getenv("APIC_LINEAR") != nullptr;
        const Mode* modes = lin ? modes1 : modes4;
        const float A = (lin ? 0.06f : 0.25f) * Lref, L = c.nx * c.dx;
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            // Girado 90°: la columna (i, k) toma lo de (k, n−1−i).
            const int si = rotate ? k : i, sk = rotate ? c.nx - 1 - i : k;
            const float x = (si + 0.5f) * c.dx, z = (sk + 0.5f) * c.dx;
            float e = 0.0f;
            for (int q = 0; q < 4; ++q) { const Mode& m = modes[q]; e += A * m.amp * std::cos(6.2831853f * (m.mx * x + m.mz * z) / L + m.phase); }
            c.fill[(size_t)k * c.nx + i] = depth + e;
        }
    }
    if (const char* e = std::getenv("APIC_DG")) c.densityGain = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_DP")) c.densityPos = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_TH")) c.surfaceThetaMin = (float)std::atof(e);
    ApicFluid f;
    if (!f.init(g_dev, c)) return r;
    if (flat) f.settle(400);   // la calma, asentada (el reparto de la siembra se reacomoda)
    auto hs = [&](const std::vector<float>& e) {
        double m = 0.0; for (float v : e) m += v; m /= std::max<size_t>(1, e.size());
        double s2 = 0.0; for (float v : e) s2 += (v - m) * (v - m);
        return 4.0 * std::sqrt(s2 / std::max<size_t>(1, e.size()));
    };
    std::vector<float> e;
    advance(f, 1);
    f.readSurface(e); r.hs0 = hs(e);
    // Cada 100 pasos, la energía de la ALTURA (½ρg⟨η'²⟩) y la del MOVIMIENTO (½ρ⟨v²⟩ de las partículas, cada una dx³/perCell
    // de agua), por m² de mar. Una ola de verdad las tiene parecidas; un RELIEVE CONGELADO (partículas apiñadas que dibujan un
    // bulto que no se mueve), altura sin movimiento. `APIC_TILE_ENERGY=1` imprime la serie.
    static const bool s_energy = std::getenv("APIC_TILE_ENERGY") != nullptr;
    auto energy = [&](int step) {
        std::vector<float> ee; std::vector<ApicFluid::ParticleState> pp;
        if (!f.readSurface(ee) || !f.readParticles(pp)) return;
        double m = 0.0; for (float v : ee) m += v; m /= std::max<size_t>(1, ee.size());
        double s2 = 0.0; for (float v : ee) s2 += (v - m) * (v - m); s2 /= std::max<size_t>(1, ee.size());
        const double area = (double)c.nx * c.dx * c.nz * c.dx, vol = (double)c.dx * c.dx * c.dx / c.perCell;
        double ke = 0.0; size_t alive = 0;
        for (const auto& q : pp) if (std::isfinite(q.v.x)) { ke += 0.5 * 1000.0 * vol * glm::dot(q.v, q.v); ++alive; }
        const double pe = 0.5 * 1000.0 * c.gravity * s2;
        if (step == 1) r.e0 = pe + ke / area;
        else { r.step.push_back(step); r.pe.push_back(pe); r.ke.push_back(ke / area); }
        if (s_energy) std::printf("      paso %5d · Hs %.4f m · energia altura %.3f J/m2 · movimiento %.3f J/m2 (%.2f x la de altura) · %zu particulas\n",
                    step, 4.0 * std::sqrt(s2), pe, ke / area, ke / area / std::max(pe, 1e-12), alive);
    };
    energy(1);
    advance(f, 99);
    f.readSurface(e); r.hsEarly = hs(e);   // aún casi determinista (ver la nota de Froude)
    energy(100);
    for (int st = 100; st < steps; st += 100) { advance(f, std::min(100, steps - st)); energy(std::min(st + 100, steps)); }
    f.readSurface(e); r.hs = hs(e);
    std::vector<ApicFluid::ParticleState> ps;
    f.readParticles(ps);
    for (const auto& p : ps) if (!std::isfinite(p.x.x) || !std::isfinite(p.x.y)) ++r.lost;
    r.ok = true;
    return r;
}
} // namespace

void testApicFluidSeaTile() {
    BEGIN("liquido APIC: el azulejo de mar abierto (calma, giro, Froude, cuánto dura la ola)");
    const int steps = std::getenv("APIC_STEPS") ? std::atoi(std::getenv("APIC_STEPS")) : 2000;   // ~100 s de mar a escala 1
    const TileStats a = runTile(1.0f, false, false, steps);
    const TileStats b = runTile(1.0f, true, false, steps);
    const TileStats c = runTile(4.0f, false, false, steps);
    const TileStats d = runTile(1.0f, false, true, steps);
    CHECK(a.ok && b.ok && c.ok && d.ok, "los cuatro azulejos corren");
    std::printf("    mar de partida: Hs %.4f -> %.4f m (conserva %.0f %%) · a los 100 pasos %.4f · girado 90: %.4f (100 pasos) -> %.4f m\n",
                a.hs0, a.hs, 100.0 * a.hs / a.hs0, a.hsEarly, b.hsEarly, b.hs);
    std::printf("    espacio x4, tiempo x2: Hs %.4f -> %.4f m = %.2f x (Froude: 4) · calma: %.5f m\n", c.hs0, c.hs, c.hs / std::max(1e-9, a.hs), d.hs);
    CHECK(a.lost + b.lost + c.lost + d.lost == 0, "nada se vuelve NaN");
    CHECK(d.hs < 0.003, "CALMA: sin olas de partida sigue en calma (Hs < 3 mm)");
    CHECK(std::abs(b.hsEarly / a.hsEarly - 1.0) < 0.05, "GIRO: el mismo mar girado 90 da la misma altura a los 100 pasos (±5 %)");
    // FROUDE, exacto, en `ApicFluidFroudeDebug`. Aquí, tras 2000 pasos de un mar que ROMPE, las dos escalas
    // son realizaciones distintas de un sistema caótico (medido: idénticas a 1e-4 celdas hasta el paso 100,
    // 0,77 celdas en el 300) y la Hs de una realización varía mucho: solo se imprime.
    // ⚠️ Measure ENERGY, not height: with crowded particles height can regrow from nothing. What is required:
    for (const TileStats* t : { &a, &c }) {
        const char* name = t == &a ? "mar de partida" : "espacio x4";
        double eMin = 1e300, worst = 0.0, sKe = 0.0, sPe = 0.0; int worstStep = 0;
        for (size_t q = 0; q < t->step.size(); ++q) {
            const double e = t->pe[q] + t->ke[q];
            if (eMin < 1e300) { const double over = (e - 0.005 * t->e0) / eMin; if (over > worst) { worst = over; worstStep = t->step[q]; } }
            eMin = std::min(eMin, e);
            if (e > 0.05 * t->e0) { sKe += t->ke[q]; sPe += t->pe[q]; }
        }
        const double ratio = sKe / std::max(sPe, 1e-12);
        const double eEnd = t->step.empty() ? 0.0 : t->pe.back() + t->ke.back();
        std::printf("    %s: energia %.3g J/m2 al soltarlo · le queda %.1f %% a los 500 pasos y %.2f %% al final (cifra vigilada: el solver amortigua) · "
                    "lo mas que REBROTA sobre su minimo previo %.2f x (paso %d) · movimiento/altura %.2f\n",
                    name, t->e0, t->step.size() > 4 ? 100.0 * (t->pe[4] + t->ke[4]) / t->e0 : 0.0, 100.0 * eEnd / t->e0, worst, worstStep, ratio);
        CHECK(!t->step.empty() && worst <= 1.1, "sin energia de la nada: sin forzado nunca rebrota sobre su minimo previo (1,1 x + 0,5 % de la inicial)");
        CHECK(ratio >= 0.3 && ratio <= 3.0, "es OLA: movimiento y altura del mismo orden (0,3-3 x), no un relieve que no se mueve");
    }
}

// ── EL AGUA DE FUERA ENTRA POR EL BORDE (zona de relajación hacia otro líquido) ─────────────────
// La FUENTE es un azulejo periódico con una ola estacionaria de partida (condición inicial: después
// evoluciona libre). El PARCHE empieza en calma, con paredes en x, y solo recibe la velocidad de la
// fuente en una franja de 2 m junto a sus bordes. Por dentro tiene que reproducir el agua de la fuente
// (correlación y amplitud), porque es el mismo agua con la misma física. Contraprueba: sin fuente, quieto.
void testApicFluidInflow() {
    BEGIN("liquido APIC: un parche recibe el agua de otro por su borde y por dentro es la misma");
    const float dx = 0.2f, depth = 1.6f, amp = 0.08f;
    ApicFluid::Config ct;
    ct.periodicX = ct.periodicZ = true;
    ct.nx = 48; ct.nz = 4; ct.ny = 16; ct.dx = dx; ct.dt = 0.02f;
    ct.bed.assign((size_t)ct.nx * ct.nz, 0.0f);
    ct.fill.assign((size_t)ct.nx * ct.nz, 0.0f);
    const float L = ct.nx * dx;
    for (int k = 0; k < ct.nz; ++k) for (int i = 0; i < ct.nx; ++i)
        ct.fill[(size_t)k * ct.nx + i] = depth + amp * std::cos(6.2831853f * (i + 0.5f) * dx / L);
    if (const char* e = std::getenv("APIC_DG")) ct.densityGain = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_DB")) ct.densityBand = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_DP")) ct.densityPos = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_IT")) ct.pressureIters = std::atoi(e);
    if (const char* e = std::getenv("APIC_DT")) ct.dt = (float)std::atof(e);
    if (std::getenv("APIC_TILE_WALLS")) ct.periodicX = false;   // depuración: la misma ola en una caja
    ApicFluid::Config cp = ct;
    cp.periodicX = false;                       // el parche: paredes en x, la franja junto a ellas
    cp.fill.clear(); cp.fillLevel = depth;
    auto run = [&](bool withInflow, double& corr, double& ratio, double& stdPatch) {
        ApicFluid tile, patch;
        if (!tile.init(g_dev, ct) || !patch.init(g_dev, cp)) return false;
        patch.settle(400);                          // en calma de verdad (la fuente no: perdería su ola)
        if (withInflow) {
            ApicFluid::Inflow in; in.width = 2.0f;
            patch.setInflow(&tile, in);
        }
        std::vector<float> et, ep, et0, ep0;
        tile.readSurface(et0); patch.readSurface(ep0);
        // Se guardan las series y se compara lo que OSCILA (cada columna menos su media en el tiempo):
        // el parche puede tener un relieve quieto de centímetros (la franja y la entrada de agua lo
        // dejan) y eso no es el oleaje que entra, que es lo que se mide aquí.
        std::vector<std::vector<double>> serT, serP;
        for (int s = 0; s < 200; ++s) {             // 40 s, ~13 periodos
            for (int q = 0; q < 10; ++q)
                if (Context* c = g_dev->beginFrame()) { tile.step(c, 1); patch.step(c, 1); g_dev->endFrame(); }
            pumpWindowEvents();
            // 20 s of transient: the patch started calm and the source with its wave; that difference is an ERROR
            // wave inside the patch that only dies crossing the bands.
            if (s < 100 && !std::getenv("APIC_TRACE")) continue;
            tile.readSurface(et); patch.readSurface(ep);
            // Respecto al nivel MEDIO de cada uno en este instante. ⚠️ El solver aún pierde volumen
            // despacio (el agua se comprime: ~5 cm de nivel en 40 s a 1,6 m de fondo, medido aquí), y
            // eso es un desplazamiento común que no es lo que se compara. Ver TODO: deriva de volumen.
            auto demean = [&](std::vector<float>& e, const std::vector<float>* base) {
                double m = 0.0;
                for (int i = 0; i < ct.nx; ++i) { if (base) e[(size_t)i] -= (*base)[(size_t)i]; m += e[(size_t)i]; }
                m /= ct.nx;
                for (int i = 0; i < ct.nx; ++i) e[(size_t)i] = (float)(e[(size_t)i] - m + depth);
            };
            if (withInflow && std::getenv("APIC_MASS") && s % 5 == 0) {
                double mt = 0, mp = 0;
                for (int i = 0; i < ct.nx; ++i) { mt += et[(size_t)i]; mp += ep[(size_t)i]; }
                std::vector<ApicFluid::ParticleState> pp; patch.readParticles(pp);
                std::printf("      t %5.1f nivel medio: fuente %.4f parche %.4f · vivas parche %zu · centro f %+.4f p %+.4f\n",
                            (s + 1) * 10 * ct.dt, mt / ct.nx, mp / ct.nx, pp.size(), et[24] - mt / ct.nx, ep[24] - mp / ct.nx);
            }
            demean(et, nullptr);
            demean(ep, &ep0);
            if (withInflow && std::getenv("APIC_TOPTRACE") && s < 40) {
                std::vector<ApicFluid::ParticleState> tp;
                tile.readParticles(tp);
                float top = 0.0f, topEdge = 0.0f;
                for (const auto& q : tp) {
                    const int ci = (int)(q.x.x / dx);
                    if (ci == 24) top = std::max(top, q.x.y);
                    if (ci == 3) topEdge = std::max(topEdge, q.x.y);
                }
                std::printf("      top t %4.1f  centro: masa %+.4f · partícula más alta %+.4f · i=3 más alta %+.4f\n",
                            (s + 1) * 10 * ct.dt, et[24] - depth, top - depth, topEdge - depth);
            }
            if (withInflow && std::getenv("APIC_TRACE") && s < 50)
                std::printf("      t %5.1f  i=24: fuente %+.4f parche %+.4f · i=18: fuente %+.4f parche %+.4f · i=30: %+.4f %+.4f\n",
                            (s + 1) * 10 * ct.dt, et[24] - depth, ep[24] - depth, et[18] - depth, ep[18] - depth, et[30] - depth, ep[30] - depth);
            std::vector<double> rt, rp;
            for (int i = 14; i < 34; ++i) {          // el interior, lejos de la franja (10 celdas = 2 m)
                rt.push_back(et[(size_t)i] - depth); rp.push_back(ep[(size_t)i] - depth);
            }
            serT.push_back(rt); serP.push_back(rp);
        }
        double sxy = 0, sxx = 0, syy = 0; int n = 0;
        if (!serT.empty()) {
            const size_t cols = serT[0].size();
            for (size_t c = 0; c < cols; ++c) {
                double mt = 0, mp = 0;
                for (size_t t = 0; t < serT.size(); ++t) { mt += serT[t][c]; mp += serP[t][c]; }
                mt /= serT.size(); mp /= serP.size();
                for (size_t t = 0; t < serT.size(); ++t) {
                    const double a = serT[t][c] - mt, b = serP[t][c] - mp;
                    sxy += a * b; sxx += a * a; syy += b * b; ++n;
                }
            }
        }
        corr = sxy / std::sqrt(std::max(1e-30, sxx * syy));
        ratio = std::sqrt(syy / std::max(1e-30, sxx));
        stdPatch = std::sqrt(syy / std::max(1, n));
        return true;
    };
    double c1, r1, s1, c0, r0, s0;
    const bool ok = run(true, c1, r1, s1) && run(false, c0, r0, s0);
    CHECK(ok, "fuente y parche creados");
    if (!ok) return;
    std::printf("    con fuente: correlación %.2f · amplitud %.2f de la de la fuente · sin fuente: amplitud %.2f (σ %.4f m)\n", c1, r1, r0, s0);
    CHECK(c1 > 0.8, "por dentro el parche ES el agua de la fuente (correlación > 0,8)");
    CHECK(r1 > 0.7 && r1 < 1.3, "con su amplitud (±30 %)");
    CHECK(r0 < 0.2, "contraprueba: sin fuente, el parche se queda en calma");
}

// ================================================================================================
// BANCO DE VERIFICACIÓN NUMÉRICA del solver, contra referencias EXACTAS (no contra lo que "se ve bien")
//
//   · OLA ESTACIONARIA LINEAL: periodo frente a la dispersión de Airy (ω² = g·k·tanh(k·h)) y la altura
//     que se pierde por periodo (el agua real, casi nada).
//   · CALMA: velocidad residual, deriva del NIVEL MEDIO (el volumen) y relieve, en 2000 pasos.
//   · DIVERGENCIA tras la presión: lo que el solver deja sin hacer incompresible, relativo a U/dx.
// Las cifras se imprimen siempre; los CHECK son las cotas que tiene que cumplir un solver sano.
// ================================================================================================
namespace {
struct DivStats { double rms = 0.0, max = 0.0; int cells = 0; };
DivStats divergence(ApicFluid& f) {
    DivStats r;
    std::vector<float> fc; std::vector<uint32_t> ty;
    if (!f.readGrid(fc, ty)) return r;
    const auto& c = f.config();
    const int nx = c.nx, ny = c.ny, nz = c.nz;
    const int nxU = nx + (c.periodicX ? 0 : 1), nzW = nz + (c.periodicZ ? 0 : 1);
    const size_t nU = (size_t)nxU * ny * nz, nV = (size_t)nx * (ny + 1) * nz;
    auto u = [&](int i, int j, int k) { if (c.periodicX) i = (i + nx) % nx; return fc[((size_t)k * ny + j) * nxU + i]; };
    auto v = [&](int i, int j, int k) { return fc[nU + ((size_t)k * (ny + 1) + j) * nx + i]; };
    auto w = [&](int i, int j, int k) { if (c.periodicZ) k = (k + nz) % nz; return fc[nU + nV + ((size_t)k * ny + j) * nx + i]; };
    (void)nzW;
    double s2 = 0.0;
    for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        if (ty[((size_t)k * ny + j) * nx + i] != 1u) continue;
        const double d = (u(i + 1, j, k) - u(i, j, k) + v(i, j + 1, k) - v(i, j, k) + w(i, j, k + 1) - w(i, j, k)) / c.dx;
        s2 += d * d; r.max = std::max(r.max, std::abs(d)); ++r.cells;
    }
    r.rms = r.cells ? std::sqrt(s2 / r.cells) : 0.0;
    return r;
}
ApicFluid::Config verifyTank(float amp) {
    ApicFluid::Config c;
    c.periodicX = c.periodicZ = true;
    c.nx = 48; c.nz = 4; c.ny = 16; c.dx = 0.2f; c.dt = 0.02f;
    const float depth = 1.6f, L = c.nx * c.dx;
    if (const char* e = std::getenv("APIC_IT")) c.pressureIters = std::atoi(e);
    if (const char* e = std::getenv("APIC_TH")) c.surfaceThetaMin = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_DT")) c.dt = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_FLIP")) c.flip = (float)std::atof(e);
    if (const char* e = std::getenv("APIC_PPC")) c.perCell = std::atoi(e);
    if (const char* e = std::getenv("APIC_DX")) { const float s = (float)std::atof(e); c.dx *= s; c.nx = (int)std::lround(c.nx / s); c.ny = (int)std::lround(c.ny / s); }
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    c.fill.assign((size_t)c.nx * c.nz, depth);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i)
        c.fill[(size_t)k * c.nx + i] = depth + amp * std::cos(6.2831853f * (i + 0.5f) * c.dx / L);
    return c;
}
} // namespace

void testApicFluidVerify() {
    BEGIN("liquido APIC — BANCO: ola lineal (periodo y amortiguación), calma (volumen) y divergencia");
    // ── 1. OLA ESTACIONARIA LINEAL ──
    // k·a = 0,02: lineal, y de 0,15 celdas de alto — un caso EXTREMO para un método de partículas; el
    // oleaje que importa en el juego ocupa varias celdas. `APIC_AMP` para medir otras alturas.
    const float amp = std::getenv("APIC_AMP") ? (float)std::atof(std::getenv("APIC_AMP")) : 0.03f;
    ApicFluid::Config c = verifyTank(amp);
    ApicFluid f;
    const bool ok = f.init(g_dev, c);
    CHECK(ok, "solver creado");
    if (!ok) return;
    const double k = 6.2831853 / (c.nx * c.dx), h = 1.6;
    const double Tth = 6.2831853 / std::sqrt(9.81 * k * std::tanh(k * h));
    std::vector<float> e;
    // La AMPLITUD DEL MODO: la superficie proyectada sobre cos(k·x) (limpia; una columna sola tiene el
    // ruido de la superficie y daba cruces por cero de más).
    std::vector<double> t, z;
    const int samples = (int)std::lround(20.0 * Tth / c.dt);   // 20 periodos
    DivStats dv;
    for (int s = 0; s < samples; ++s) {
        if (Context* ctx = g_dev->beginFrame()) { f.step(ctx, 1); g_dev->endFrame(); }
        if (s % 4 != 0) continue;
        pumpWindowEvents();
        f.readSurface(e);
        double proj = 0.0;
        for (int kk = 0; kk < c.nz; ++kk) for (int i = 0; i < c.nx; ++i)
            proj += e[(size_t)kk * c.nx + i] * std::cos(k * (i + 0.5) * c.dx);
        t.push_back((s + 1) * c.dt); z.push_back(2.0 * proj / (c.nx * c.nz));
        if (s / 4 == samples / 8) dv = divergence(f);
    }
    // Periodo: cruces por cero hacia arriba. Amortiguación: el máximo de cada periodo.
    std::vector<double> up, peaks;
    for (size_t i = 1; i < z.size(); ++i) if (z[i - 1] < 0.0 && z[i] >= 0.0 && (up.empty() || t[i] - up.back() > 0.5 * Tth))
        up.push_back(t[i - 1] + (t[i] - t[i - 1]) * (-z[i - 1]) / (z[i] - z[i - 1]));
    for (size_t p = 0; p + 1 < up.size(); ++p) {
        double mx = 0.0;
        for (size_t i = 0; i < t.size(); ++i) if (t[i] >= up[p] && t[i] < up[p + 1]) mx = std::max(mx, std::abs(z[i]));
        peaks.push_back(mx);
    }
    const double Tm = up.size() > 1 ? (up.back() - up.front()) / (up.size() - 1) : 0.0;
    const double lossPerPeriod = peaks.size() > 2 ? 1.0 - std::pow(peaks.back() / peaks.front(), 1.0 / (peaks.size() - 1)) : 1.0;
    const double Uorb = 3.1416 * 2.0 * amp / Tth / std::tanh(k * h);   // velocidad orbital en la superficie
    std::printf("    ola lineal: periodo %.3f s (Airy %.3f s, %+.1f %%) · pierde %.2f %% de altura por periodo (%zu periodos) · amplitud %.4f -> %.4f m\n",
                Tm, Tth, 100.0 * (Tm / Tth - 1.0), 100.0 * lossPerPeriod, peaks.size(), peaks.empty() ? 0.0 : peaks.front(), peaks.empty() ? 0.0 : peaks.back());
    std::printf("    divergencia tras la presión: rms %.4f /s · max %.4f /s en %d celdas líquidas (U/dx de la ola = %.3f /s: rms = %.2f %%)\n",
                dv.rms, dv.max, dv.cells, Uorb / c.dx, 100.0 * dv.rms / (Uorb / c.dx));
    CHECK(Tm > 0.0 && std::abs(Tm / Tth - 1.0) < 0.05, "PERIODO de la ola lineal dentro del 5 % de Airy");
    CHECK(lossPerPeriod < 0.01, "la ola lineal pierde menos del 1 % de altura por periodo");
    CHECK(dv.rms < 0.01 * Uorb / c.dx, "la presión deja divergencia < 1 % de U/dx");

    // ── 2. CALMA ──
    ApicFluid::Config cc = verifyTank(0.0f);
    ApicFluid g;
    if (!g.init(g_dev, cc)) return;
    g.settle(400);
    std::vector<float> e0, e1;
    g.readSurface(e0);
    advance(g, 2000);
    g.readSurface(e1);
    std::vector<ApicFluid::ParticleState> ps;
    g.readParticles(ps);
    double vmax = 0.0; for (const auto& p : ps) vmax = std::max(vmax, (double)glm::length(p.v));
    // Contraste del relieve: la partícula más alta de cada columna (sin superficie de distancia por medio).
    std::vector<float> topP((size_t)cc.nx * cc.nz, 0.0f);
    for (const auto& p : ps) {
        const int i = (int)(p.x.x / cc.dx), kk = (int)(p.x.z / cc.dx);
        if (i >= 0 && i < cc.nx && kk >= 0 && kk < cc.nz) topP[(size_t)kk * cc.nx + i] = std::max(topP[(size_t)kk * cc.nx + i], p.x.y);
    }
    double tm = 0; for (float x : topP) tm += x; tm /= topP.size();
    double ts2 = 0; for (float x : topP) ts2 += (x - tm) * (x - tm);
    const double reliefTop = 4.0 * std::sqrt(ts2 / topP.size());
    double m0 = 0, m1 = 0; for (size_t i = 0; i < e0.size(); ++i) { m0 += e0[i]; m1 += e1[i]; }
    m0 /= e0.size(); m1 /= e1.size();
    double s2 = 0; for (float x : e1) s2 += (x - m1) * (x - m1);
    const double relief = 4.0 * std::sqrt(s2 / e1.size());
    const DivStats dc = divergence(g);
    std::printf("    calma (2000 pasos, 40 s): |v| max %.4f m/s · nivel medio %+.4f m (%.2f %% del fondo) · relieve Hs %.4f m (por la partícula más alta: %.4f) · divergencia rms %.4f /s en %d celdas\n",
                vmax, m1 - m0, 100.0 * (m1 - m0) / 1.6, relief, reliefTop, dc.rms, dc.cells);
    CHECK(vmax < 0.02, "CALMA: nada se mueve más de 2 cm/s");
    CHECK(std::abs(m1 - m0) < 0.005 * 1.6, "VOLUMEN: el nivel medio no se mueve más del 0,5 % del fondo");
    CHECK(relief < 0.005, "CALMA: la superficie queda plana (Hs < 5 mm)");
}

// ── DEPURACIÓN DE LA SEMEJANZA DE FROUDE ─────────────────────────────────────────────────────────
// El mismo azulejo a escala 1 y a escala 4 (espacio ×4, tiempo ×2): en unidades de CELDA las partículas
// tienen que estar en el mismo sitio paso a paso. Donde se separen está la constante que no escala.
void testApicFluidFroudeDebug() {
    BEGIN("liquido APIC: FROUDE EXACTO — escala 1 contra escala 4, partícula a partícula");
    auto make = [](float scale) {
        const float g = 9.81f, U = 2.0f, Lref = U * U / g * scale, Tref = U / g * std::sqrt(scale);
        ApicFluid::Config c;
        c.periodicX = c.periodicZ = true; c.nx = c.nz = 48; c.ny = 16;
        // Sin REMUESTREO: aquí se comparan las partículas por ÍNDICE entre las dos escalas, y las que se añaden toman huecos
        // libres en orden atómico (no fijo). Lo que se mide es que el ESQUEMA escale exacto; el escalado con remuestreo lo
        // vigila `ApicFluidSeaTile` (las cifras de energía de "espacio x4" contra las de escala 1).
        c.resample = false;
        c.dx = 0.5f * Lref; c.dt = 0.25f * Tref;
        const float depth = 8 * c.dx, L = c.nx * c.dx, A = 0.25f * Lref;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        c.fill.assign((size_t)c.nx * c.nz, depth);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i)
            c.fill[(size_t)k * c.nx + i] = depth + A * std::cos(6.2831853f * (2 * (i + 0.5f) * c.dx + (k + 0.5f) * c.dx) / L);
        return c;
    };
    ApicFluid a, b;
    const ApicFluid::Config ca = make(1.0f), cb = make(4.0f);
    if (!a.init(g_dev, ca) || !b.init(g_dev, cb)) { CHECK(false, "solvers creados"); return; }
    int done = 0;
    double at100 = 1e9;
    for (int target : { 0, 1, 2, 5, 10, 30, 100, 300 }) {
        if (target > done) {
            for (int s = done; s < target; ++s)
                if (Context* c = g_dev->beginFrame()) { a.step(c, 1); b.step(c, 1); g_dev->endFrame(); }
            done = target;
        }
        std::vector<ApicFluid::ParticleState> pa, pb;
        a.readParticles(pa); b.readParticles(pb);
        double dmax = 0.0, dvmax = 0.0; size_t n = std::min(pa.size(), pb.size());
        for (size_t i = 0; i < n; ++i) {
            dmax = std::max(dmax, (double)glm::length(pa[i].x / ca.dx - pb[i].x / cb.dx));
            dvmax = std::max(dvmax, (double)glm::length(pa[i].v - pb[i].v * 0.5f));   // velocidad ×2 a escala 4
        }
        std::printf("    paso %3d: posición max %.6f celdas · velocidad max %.6f m/s (escala 1) · %zu / %zu partículas\n",
                    target, dmax, dvmax, pa.size(), pb.size());
        if (target == 100) at100 = dmax;
    }
    // Medido 19-10: 0,00017 celdas a los 100 pasos; a los 300, 0,77 — el redondeo del float crece como en
    // todo sistema CAÓTICO (estas olas rompen): a partir de ahí son dos realizaciones del mismo mar.
    CHECK(at100 < 0.01, "FROUDE: con el espacio x4 y el tiempo x2, las partículas están en el MISMO sitio (en celdas) a los 100 pasos");
}


// ── LA SOLITARIA ARTIFICIAL DEL JUEGO ¿ROMPE DE VERDAD? (17-11, `liquido ola 0.3/0.5/0.8`) ─────────────────────────────────
// En el juego, la franja de 37 × 1 m (lecho de 0,23 a 0,89 m sobre su fondo, reposo a 1,52: 1,29 m de agua en el extremo de
// mar, 0,63 en el de tierra, pendiente 1:56) dio un pico de burbujas, espuma y columnas secas SOLO con la de 0,8 m. Lo esperado
// por Grilli (1997, solitaria en pendiente; `breaker-bench`): S0 = 1,521·s/√(H0/h0); rompe donde H/h llega a 0,841·e^(6,421·S0).
// Con el asomeramiento de Green (H ∝ h^-1/4) hasta 0,63 m: 0,8 m rompe (H/h ~1,5 > 1,05), 0,3 m no (0,57 < 1,21).
// Aquí, la misma franja (8 de través, periódica) y la MISMA solitaria que mete `LiquidPatch` (Boussinesq por el extremo de mar).
void testApicFluidGameSolitary() {
    BEGIN("liquido APIC: la solitaria artificial del juego rompe donde dice Grilli (0,8 m si, 0,3 m no)");
    struct Case { double H; bool breaks; };
    for (const Case cs : { Case{ 0.3, false }, Case{ 0.5, false }, Case{ 0.8, true } }) {
        ApicFluid::Config c;
        c.periodicZ = true;
        c.dx = 0.12f; c.nx = 308; c.ny = 21; c.nz = 8;
        c.dt = std::min(1.0f / 60.0f, 0.5f * c.dx / 3.0f);
        c.pressureIters = 40;
        const double rest = 1.52;
        c.fillLevel = (float)rest;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
        const float band = (float)(c.nx * c.dx * 0.15);
        f.setInflowColumns(band);
        std::vector<float> eta((size_t)c.nx * c.nz, (float)rest);
        std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
        const double h = rest - c.bed[0], H = cs.H, g = 9.81;
        const double kap = std::sqrt(3.0 * H / (4.0 * h * h * h)), cel = std::sqrt(g * (h + H)), x0 = -4.0 / kap;
        const double s = 0.66 / (c.nx * c.dx), S0 = 1.521 * s / std::sqrt(H / h);
        const int reach = (int)std::ceil(band / c.dx) + 8;
        std::vector<ApicFluid::ParticleState> ps;
        double firstX = -1.0, firstT = -1.0;
        const double tEnd = (c.nx * c.dx) / std::sqrt(g * 0.6) + 6.0;   // hasta llegar a tierra (a la celeridad somera) y algo más
        const int perRead = (int)std::lround(0.1 / c.dt);
        int tick = 0;
        for (double t = 0.0; t < tEnd; t += c.dt * 2) {
            for (int q = 0; q < c.nx; ++q) {
                double e = 0.0, u = 0.0, w = 0.0;
                if (q < reach) {
                    const double x = (q + 0.5) * c.dx, xi = kap * (x - x0 - cel * t);
                    const double sech = 1.0 / std::cosh(xi);
                    e = H * sech * sech; u = cel * e / (h + e); w = 2.0 * kap * cel * e * std::tanh(xi);
                }
                for (int k = 0; k < c.nz; ++k) { const size_t cc = (size_t)k * c.nx + q; eta[cc] = (float)(rest + e); vel[cc] = glm::vec3((float)u, (float)w, 0.0f); }
            }
            f.updateInflowColumns(eta, vel);
            advance(f, 2);
            if ((tick += 2) < perRead) continue;
            tick = 0;
            if (!f.readParticles(ps)) break;
            const Pocket p = findPocket(occupancy(ps, c), c, 8);
            if (firstX < 0.0 && p.lengthM > 0.0) { firstX = p.xM; firstT = t; }
        }
        const double dAt = firstX >= 0.0 ? rest - (0.23 + 0.66 * firstX / (c.nx * c.dx)) : 0.0;
        std::printf("    H %.1f m (H/h %.2f, S0 %.3f, Grilli: rompe con H/h %.2f) · %s",
                    H, H / h, S0, 0.841 * std::exp(6.421 * S0), firstX >= 0.0 ? "VUELCA" : "no vuelca");
        if (firstX >= 0.0) std::printf(" en x %.1f m (agua %.2f m) a t %.1f s", firstX, dAt, firstT);
        std::printf("\n");
        CHECK((firstX >= 0.0) == cs.breaks, cs.breaks ? "la de 0,8 m rompe (Grilli)" : "la pequena no rompe en la franja (Grilli)");
    }
}


// ── THE GAME BAND'S LEVEL OVER TIME ───────────────────────────────────────────────────────────
// The game's band (308×21×17 cells of 0.12 m, bed 0.23→0.89 m, rest 1.52; MGPCG 3 + GS 4 pressure,
// aeration, tied zone, resampling), fed over its WHOLE zone every step as `LiquidPatch::prepare` does,
// with its level loop measured the same way. Cases: STILL water · AIRY sea (4 waves of 4-14 m, ±30°,
// rms 2.5 cm, with velocity) · LIKE THE GAME (same height WITHOUT horizontal velocity). Expected: mean
// level within ±2 cm of outside the whole time and the loop not saturated. `APIC_LEVEL_T` (s, 240).
// Notes: docs/history/2026-11-28-apic-fluid-test-notes.md
void testApicFluidGameLevel() {
    BEGIN("liquido APIC: la franja del juego no se hunde con el tiempo (nivel medio +-2 cm, lazo sin saturar)");
    using Haruka::World::Water::WaterMaterial;
    static const double s_tEnd = std::getenv("APIC_LEVEL_T") ? std::atof(std::getenv("APIC_LEVEL_T")) : 240.0;
    static const char* s_only = std::getenv("APIC_LEVEL_CASE");   // "0", "1" o "2": solo ese caso
    const char* names[3] = { "agua quieta", "mar de Airy (con su velocidad)", "como el juego (cota sin velocidad horizontal)" };
    for (int cs = 0; cs < 3; ++cs) {
        if (s_only && std::atoi(s_only) != cs) continue;
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = 308; c.ny = 21; c.nz = 17;
        c.dt = std::min(1.0f / 60.0f, 0.5f * c.dx / 3.0f);
        c.pressureIters = 4; c.pressureMgCycles = 3;   // los de `LiquidPatch` (kPressureIt, kPressureMg)
        c.aerationShear = WaterMaterial::kAerationShear; c.aerationGain = WaterMaterial::kAerationGain;
        c.aerationSpray = WaterMaterial::kAerationSpray; c.aerationLife = WaterMaterial::kAerationLife;
        c.aerationSprayV = WaterMaterial::kAerationSprayV;
        const double rest = 1.52, g = 9.81, kPi = 3.141592653589793, lambdaP = 70.0;   // ola de pico del juego ahí (69-73 m)
        c.zoneRelaxRate = (float)(kStripZoneRelaxPerPeriod / std::sqrt(2.0 * kPi * lambdaP / g));
        c.fillLevel = (float)rest;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        const int inBand = std::max(2, (int)std::ceil(c.nx * c.dx * 0.15 / c.dx));
        // El mar: 4 olas de Airy a la profundidad de cada columna (cota y velocidad de superficie).
        struct W { double lam, dir, amp; };
        const double amp = cs == 0 ? 0.0 : 0.025 / std::sqrt(2.0);   // rms total 2,5 cm (4 olas: a·√(4/2))
        const W waves[4] = { { 4.0, 0.0, amp }, { 6.0, 0.44, amp }, { 9.0, -0.52, amp }, { 14.0, 0.26, amp } };
        auto sea = [&](double x, double z, double depth, double t, double& e, glm::vec3& v) {
            e = 0.0; v = glm::vec3(0.0f);
            for (const W& w : waves) {
                if (w.amp <= 0.0) continue;
                const double k = 2.0 * kPi / w.lam, om = std::sqrt(g * k * std::tanh(k * depth));
                const double kx = k * std::cos(w.dir), kz = k * std::sin(w.dir), ph = kx * x + kz * z - om * t;
                const double uS = w.amp * om / std::tanh(k * depth);
                e += w.amp * std::cos(ph);
                v += glm::vec3((float)(uS * std::cos(ph) * std::cos(w.dir)), (float)(w.amp * om * std::sin(ph)), (float)(uS * std::cos(ph) * std::sin(w.dir)));
            }
            if (cs == 2) { v.x = 0.0f; v.z = 0.0f; }   // como el juego: la escalera da cota, no velocidad
        };
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "franja creada"); return; }
        f.setInflowColumns((float)(c.nx * c.dx * 0.15));
        std::vector<float> eta((size_t)c.nx * c.nz, (float)rest);
        std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
        ApicFluid::LevelLoop loop;
        if (const char* e = std::getenv("APIC_GAIN_MAX")) loop.gainMax = (float)std::atof(e);   // A/B del tope de la ganancia
        std::vector<float> surf;
        std::vector<ApicFluid::ParticleState> ps;
        const int perSample = 3;   // el lazo, cada 3 pasos (0,05 s); el juego, cada frame con la lectura de antes
        ApicFluid::MassCounters mPrev;
        double worstErr = 0.0, satS = 0.0, satMax = 0.0, lastPrint = -1e9;
        std::printf("    %s:\n", names[cs]);
        for (double t = 0.0; t < s_tEnd; t += perSample * c.dt) {
            for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                const size_t cc = (size_t)k * c.nx + i;
                double e; glm::vec3 v;
                sea((i + 0.5) * c.dx, (k + 0.5) * c.dx, rest - c.bed[cc], t, e, v);
                eta[cc] = (float)(rest + e); vel[cc] = v;
            }
            f.updateInflowColumns(eta, vel);
            f.setAerationActive(t > WaterMaterial::kAerationSettleS);
            advance(f, perSample);
            if (!f.readSurface(surf) || surf.size() != eta.size()) continue;
            double sIn = 0.0, sSea = 0.0; int nIn = 0, nSea = 0;
            for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                const size_t cc = (size_t)k * c.nx + i;
                if (i < inBand) { if (eta[cc] > c.bed[cc]) { sSea += eta[cc]; ++nSea; } }
                else if (i < c.nx - inBand && surf[cc] > c.bed[cc]) { sIn += surf[cc]; ++nIn; }
            }
            if (!nIn || !nSea) continue;
            const double err = sIn / nIn - sSea / nSea, tNow = t + perSample * c.dt;
            const float gain = loop.drive(f, err, perSample * c.dt);
            const bool sat = gain >= loop.gainMax * 0.999f;
            satS = sat ? satS + perSample * c.dt : 0.0; satMax = std::max(satMax, satS);
            if (tNow > 20.0) worstErr = std::max(worstErr, std::abs(err));
            if (tNow - lastPrint >= 10.0) {
                lastPrint = tNow;
                size_t live = 0;
                if (((int)std::lround(tNow) % 30) < 10 && f.readParticles(ps)) live = ps.size();
                std::printf("      t %5.0f s · error del nivel %+.4f m · ganancia %.4f%s · masa %+.2f mm/s", tNow, err, gain, sat ? " (SATURADA)" : "", 1e3 * loop.massRate);
                if (live) std::printf(" · particulas %zu", live);
                // LA MASA POR FUENTE en estos 10 s (`readMassCounters`): qué mete y qué quita cada una.
                ApicFluid::MassCounters mc;
                if (f.readMassCounters(mc)) {
                    const long long in = mc.edgeIn - mPrev.edgeIn, out = mc.edgeOut - mPrev.edgeOut;
                    const long long add = mc.resampleAdd - mPrev.resampleAdd, rem = mc.resampleRemove - mPrev.resampleRemove;
                    std::printf(" · masa: borde +%lld -%lld · remuestreo +%lld -%lld · neto %+lld", in, out, add, rem, in - out + add - rem);
                    mPrev = mc;
                }
                std::printf("\n");
            }
        }
        std::printf("    %s: peor error tras 20 s %.4f m · saturado como mucho %.1f s seguidos\n", names[cs], worstErr, satMax);
        CHECK(worstErr <= 0.02, (std::string(names[cs]) + ": el nivel medio no se va (+-2 cm del de fuera)").c_str());
        CHECK(satMax <= 10.0, (std::string(names[cs]) + ": el lazo del nivel no se queda saturado (<= 10 s)").c_str());
    }
}

// ── EL COSTE DE LA FRANJA, POR FASES (17-11, punto 5: agua fina más barata/ancha) ─────────────────────────────────────────
// La franja del juego (un paso por frame, dt 1/60), con los tiempos de GPU de cada fase (`HARUKA_GPU_SCOPE` de `ApicFluid`):
// dónde se va el ms, y cuánto cambia con las iteraciones de presión y el remuestreo. Solo mide (sin CHECK de tiempo: depende
// de la máquina); `APIC_COST_STEPS` pasos medidos tras 60 de calentar.
void testApicFluidCost() {
    BEGIN("liquido APIC: coste de la franja del juego por fases (ms de GPU por paso)");
    struct Case { const char* name; int nx, nz, iters; bool resample; };
    const Case cases[] = {
        { "37x1 m (308x21x8), 40 it",  308, 8, 40, true }, { "12x3,4 m (101x21x28), 40 it", 101, 28, 40, true },
        { "37x1 m, 20 it",             308, 8, 20, true }, { "37x1 m, sin remuestreo",      308, 8, 40, false },
        // ¿MÁS ANCHA? Si el coste es de lanzar pases (no de celdas), 4× y 16× de ancho cuestan mucho menos que 4× y 16×.
        { "37x3,8 m (308x21x32), 40 it", 308, 32, 40, true }, { "37x15 m (308x21x128), 40 it", 308, 128, 40, true },
    };
    static const int s_steps = std::getenv("APIC_COST_STEPS") ? std::atoi(std::getenv("APIC_COST_STEPS")) : 240;
    for (const Case& cs : cases) {
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = cs.nx; c.ny = 21; c.nz = cs.nz;
        c.dt = 1.0f / 60.0f; c.pressureIters = cs.iters; c.resample = cs.resample; c.fillLevel = 1.52f;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        c.aerationShear = 10.0f; c.aerationGain = 3.0f; c.aerationSpray = 6.0f; c.aerationSprayV = 1.0f;
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
        std::map<std::string, double> ms, passMs; int n = 0;
        for (int s = 0; s < 60 + s_steps; ++s) {
            Context* x = g_dev->beginFrame();
            if (!x) break;
            f.step(x, 1); f.buildField(x);   // lo que hace la franja cada frame (más la malla, aparte)
            g_dev->endFrame();
            if ((s & 15) == 0) pumpWindowEvents();
            if (s < 60) continue;
            for (const auto& sc : g_dev->gpuScopes()) if (sc.name.rfind("apic", 0) == 0) ms[sc.name] += sc.ms; else if (sc.name.rfind("pase.", 0) == 0) passMs[sc.name] += sc.ms;
            ++n;
        }
        const double cells = (double)c.nx * c.ny * c.nz;
        double tot = 0.0;
        for (auto& kv : ms) tot += kv.second / std::max(n, 1);
        std::printf("    %-28s · %.0f celdas, %d particulas · %.2f ms/paso (%.0f ns/celda):", cs.name, cells, f.particleCount(), tot, 1e6 * tot / cells);
        for (auto& kv : ms) std::printf(" %s %.2f", kv.first.c_str(), kv.second / std::max(n, 1));
        std::printf("\n");
        if (!passMs.empty()) {   // `APIC_PASS_SCOPES=1`: pase a pase, de más a menos
            std::vector<std::pair<double, std::string>> v;
            for (auto& kv : passMs) v.push_back({ kv.second / std::max(n, 1), kv.first });
            std::sort(v.rbegin(), v.rend());
            std::printf("      por pase:");
            for (auto& e : v) std::printf(" %s %.3f", e.second.c_str() + 5, e.first);
            std::printf("\n");
        }
    }
    CHECK(true, "medido");
}

// ── EL RESIDUO DE LA PRESIÓN (18-11, punto 1: agua fina más barata) ─────────────────────────────────────────────────────────
// Cuánto deja sin quitar el Gauss-Seidel rojo-negro según las iteraciones, en FRACCIÓN DE VOLUMEN POR PASO (la divergencia que
// le queda a la velocidad · dt; `ApicFluid::readPressureResidual`): la franja del juego con la solitaria de 0,8 m que rompe
// (lo más exigente que hace el juego) y el azulejo de mar de partida (el que con 20 it arrancaba con +13 % de energía). Solo
// mide, para decidir las iteraciones en lazo cerrado con números; `APIC_RESID_ITERS="10,20,40,80"` cambia el barrido.
void testApicFluidPressureResidual() {
    BEGIN("liquido APIC: residuo de la presion segun iteraciones (fraccion de volumen por paso) y el lazo cerrado");
    // Casos: iteraciones FIJAS (> 0), V-ciclos de MULTIGRID (1000 + n, + 100·g = después g de Gauss-Seidel) o el LAZO CERRADO con una tolerancia en fracción de
    // volumen por segundo (< 0: −tol).
    std::vector<double> runs = { 20, 40, 80, 1001, 1002, 1003 };
    if (const char* e = std::getenv("APIC_RESID_RUNS")) {
        runs.clear();
        for (const char* p = e; *p;) { runs.push_back(std::atof(p)); while (*p && *p != ',') ++p; if (*p) ++p; }
    }
    struct Acc { double worst = 0, sumWorst = 0, sumMean = 0, rhs = 0, sumIt = 0; int n = 0, itMin = 1 << 30, itMax = 0;
                 void add(const ApicFluid::PressureResidual& r, int it) {
                     worst = std::max(worst, (double)r.worst); sumWorst += r.worst; sumMean += r.mean; rhs = std::max(rhs, (double)r.rhsWorst);
                     sumIt += it; itMin = std::min(itMin, it); itMax = std::max(itMax, it); ++n; } };
    auto label = [](double run) { char b[48]; if (run >= 1000) std::snprintf(b, sizeof b, "MG %d+GS %d", ((int)run - 1000) % 100, ((int)run - 1000) / 100); else if (run > 0) std::snprintf(b, sizeof b, "%3d it", (int)run); else std::snprintf(b, sizeof b, "lazo %.0e/s", -run); return std::string(b); };
    auto print = [&](const char* what, double run, const Acc& a, double ms) {
        std::printf("    %-22s %-13s · it %.0f (%d-%d) · peor %.2e (medio de los peores %.2e) · medio %.2e · lado derecho peor %.2e · %.2f ms/paso\n",
                    what, label(run).c_str(), a.sumIt / std::max(a.n, 1), a.n ? a.itMin : 0, a.itMax, a.worst, a.sumWorst / std::max(a.n, 1),
                    a.sumMean / std::max(a.n, 1), a.rhs, ms);
    };
    auto setRun = [](ApicFluid::Config& c, double run) {
        c.measureResidual = true;
        if (const char* e = std::getenv("APIC_SOR")) c.sor = (float)std::atof(e);   // ω del Gauss-Seidel (A/B)
        if (run >= 1000) { c.pressureMgCycles = ((int)run - 1000) % 100; c.pressureIters = ((int)run - 1000) / 100; }   // 1000 + n + 100·g: n V-ciclos y g de Gauss-Seidel
        else if (run > 0) c.pressureIters = (int)run;
        else { c.pressureIters = 40; c.pressureTolPerS = (float)-run; }
    };
    auto gpuMs = [](double& acc) { for (const auto& sc : g_dev->gpuScopes()) if (sc.name.rfind("apic", 0) == 0) acc += sc.ms; };
    static const bool s_series = std::getenv("APIC_RESID_SERIES") != nullptr;
    bool allOk = true;
    // 1) LA FRANJA DEL JUEGO con la solitaria de 0,8 m (como `ApicFluidGameSolitary`).
    for (double run : runs) {
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = 308; c.ny = 21; c.nz = 8;
        c.dt = std::min(1.0f / 60.0f, 0.5f * c.dx / 3.0f);
        setRun(c, run);
        const double rest = 1.52;
        c.fillLevel = (float)rest;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        c.aerationShear = 10.0f; c.aerationGain = 3.0f; c.aerationSpray = 6.0f; c.aerationSprayV = 1.0f;
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
        const float band = (float)(c.nx * c.dx * 0.15);
        f.setInflowColumns(band);
        std::vector<float> eta((size_t)c.nx * c.nz, (float)rest);
        std::vector<glm::vec3> vel((size_t)c.nx * c.nz, glm::vec3(0.0f));
        const double h = rest - c.bed[0], H = 0.8, g = 9.81;
        const double kap = std::sqrt(3.0 * H / (4.0 * h * h * h)), cel = std::sqrt(g * (h + H)), x0 = -4.0 / kap;
        const int reach = (int)std::ceil(band / c.dx) + 8;
        const double tEnd = (c.nx * c.dx) / std::sqrt(g * 0.6) + 6.0;
        Acc calm, wave; double ms = 0.0; int nMs = 0;
        for (double t = 0.0; t < tEnd; t += c.dt * 6) {
            for (int q = 0; q < c.nx; ++q) {
                double e = 0.0, u = 0.0, w = 0.0;
                if (q < reach) {
                    const double x = (q + 0.5) * c.dx, xi = kap * (x - x0 - cel * t);
                    const double sech = 1.0 / std::cosh(xi);
                    e = H * sech * sech; u = cel * e / (h + e); w = 2.0 * kap * cel * e * std::tanh(xi);
                }
                for (int k = 0; k < c.nz; ++k) { const size_t cc = (size_t)k * c.nx + q; eta[cc] = (float)(rest + e); vel[cc] = glm::vec3((float)u, (float)w, 0.0f); }
            }
            f.updateInflowColumns(eta, vel);
            int itSum = 0;
            for (int s = 0; s < 6; ++s) {
                Context* x = g_dev->beginFrame();
                if (!x) break;
                itSum += f.pressureIterations();
                f.step(x, 1);
                g_dev->endFrame();
                if (t > 1.0) { gpuMs(ms); ++nMs; }
            }
            pumpWindowEvents();
            ApicFluid::PressureResidual r;
            if (!f.readPressureResidual(r)) { allOk = false; break; }
            if (s_series) {
                // Dónde está la peor, y qué la rodea (tipos: . aire · ~ agua · # sólido), para entender qué celdas no convergen.
                const int wc = r.worstCell, wi = wc % c.nx, wj = (wc / c.nx) % c.ny, wk = wc / (c.nx * c.ny);
                std::printf("      t %5.2f s · %d it · peor %.2e en (%d,%d,%d) · medio %.2e · lado derecho %.2e · %u celdas", t, itSum / 6, r.worst, wi, wj, wk, r.mean, r.rhsWorst, r.cells);
                std::vector<float> fc; std::vector<uint32_t> ty;
                if (r.worst > 1e-3f && f.readGrid(fc, ty)) {
                    auto tch = [&](int i, int j, int k) -> char {
                        if (j < 0 || i < 0 || i >= c.nx) return '#';
                        if (j >= c.ny) return '.';
                        k = (k % c.nz + c.nz) % c.nz;
                        const uint32_t t = ty[((size_t)k * c.ny + j) * c.nx + i];
                        return t == 1 ? '~' : t == 2 ? '#' : '.';
                    };
                    std::printf(" · alrededor (x de %d a %d, y de arriba abajo, en z %d):", wi - 3, wi + 3, wk);
                    for (int j = wj + 2; j >= wj - 2; --j) { std::printf(" |"); for (int i = wi - 3; i <= wi + 3; ++i) std::printf("%c", (i == wi && j == wj) ? '@' : tch(i, j, wk)); }
                    std::printf(" | z-1 %c z+1 %c", tch(wi, wj, wk - 1), tch(wi, wj, wk + 1));
                }
                std::printf("\n");
            }
            if (t < 1.0) continue;                       // la siembra se asienta
            (t < 0.5 * tEnd ? calm : wave).add(r, itSum / 6);   // la ola entrando y llegando / rompiendo en la playa
        }
        print("franja, ola llegando", run, calm, ms / std::max(nMs, 1));
        print("franja, ola rompiendo", run, wave, ms / std::max(nMs, 1));
    }
    // 2) EL AZULEJO de mar de partida (como `runTile(1, ...)`), 600 pasos.
    for (double run : runs) {
        const float g = 9.81f, Lref = 4.0f / g, Tref = 2.0f / g;
        ApicFluid::Config c;
        c.periodicX = c.periodicZ = true;
        c.nx = c.nz = 48; c.ny = 16; c.dx = 0.5f * Lref; c.dt = 0.25f * Tref;
        setRun(c, run);
        const float depth = 8 * c.dx, A = 0.25f * Lref, L = c.nx * c.dx;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        c.fill.assign((size_t)c.nx * c.nz, depth);
        struct Mode { int mx, mz; float amp, phase; };
        const Mode modes[] = { { 2, 1, 1.0f, 0.3f }, { 3, -2, 0.7f, 1.1f }, { 1, 3, 0.5f, 2.0f }, { 4, 0, 0.4f, 0.7f } };
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
            const float x = (i + 0.5f) * c.dx, z = (k + 0.5f) * c.dx;
            float e = 0.0f;
            for (const Mode& m : modes) e += A * m.amp * std::cos(6.2831853f * (m.mx * x + m.mz * z) / L + m.phase);
            c.fill[(size_t)k * c.nx + i] = depth + e;
        }
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "azulejo creado"); return; }
        Acc a; double ms = 0.0; int nMs = 0;
        for (int s = 0; s < 600; s += 6) {
            int itSum = 0;
            for (int q = 0; q < 6; ++q) {
                Context* x = g_dev->beginFrame();
                if (!x) break;
                itSum += f.pressureIterations();
                f.step(x, 1);
                g_dev->endFrame();
                gpuMs(ms); ++nMs;
            }
            pumpWindowEvents();
            ApicFluid::PressureResidual r;
            if (!f.readPressureResidual(r)) { allOk = false; break; }
            a.add(r, itSum / 6);
        }
        print("azulejo de partida", run, a, ms / std::max(nMs, 1));
    }
    CHECK(allOk, "residuo leido en todos los pasos");
}

// ── PER-CELL SORTING NEITHER CREATES NOR LOSES PARTICLES ───────────────────────────────────────
// `Config::sortEvery` reordena las partículas y rehace la pila de huecos libres. Con borde abierto (el emisor mete y la salida
// quita) y remuestreo, lo mismo con orden en CADA paso que sin él: cuántas vivas, ninguna DUPLICADA (misma posición exacta).
void testApicFluidSortIntegrity() {
    BEGIN("liquido APIC: ordenar las particulas por celda no crea, duplica ni pierde agua");
    bool freeOk = true;
    auto run = [&freeOk](int sortEvery, size_t& alive, size_t& dups, double& meanY) {
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = 120; c.ny = 21; c.nz = 8;
        c.dt = 1.0f / 60.0f; c.fillLevel = 1.52f; c.sortEvery = sortEvery;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        ApicFluid f;
        if (!f.init(g_dev, c)) return false;
        const float band = (float)(c.nx * c.dx * 0.15);
        f.setInflowColumns(band);
        std::vector<float> eta((size_t)c.nx * c.nz);
        std::vector<glm::vec3> vel((size_t)c.nx * c.nz);
        for (int s = 0; s < 600; s += 2) {   // una ola que entra y sale por el borde: el emisor trabaja
            const double t = s * c.dt;
            for (int q = 0; q < c.nx; ++q) for (int k = 0; k < c.nz; ++k) {
                const double e = 0.15 * std::sin(2.0 * 3.14159265 * (t / 3.0 - q * c.dx / 6.0));
                eta[(size_t)k * c.nx + q] = (float)(1.52 + e);
                vel[(size_t)k * c.nx + q] = glm::vec3((float)(e * 2.0), 0.0f, 0.0f);
            }
            f.updateInflowColumns(eta, vel);
            advance(f, 2);
        }
        std::vector<ApicFluid::ParticleState> ps;
        if (!f.readParticles(ps)) return false;
        alive = ps.size();
        // LA PILA DE LIBRES debe tener EXACTAMENTE los huecos muertos: ni vivos (el emisor pisaría agua) ni repetidos.
        int top = 0; std::vector<int32_t> fl;
        if (f.readFreeList(top, fl)) {
            const size_t dead = (size_t)f.particleCount() - alive;
            std::vector<int32_t> sorted = fl; std::sort(sorted.begin(), sorted.end());
            const size_t rep = sorted.size() - (size_t)(std::unique(sorted.begin(), sorted.end()) - sorted.begin());
            std::printf("      orden cada %d: %zu vivas · %zu muertas · pila %d (%zu repetidas)\n", sortEvery, alive, dead, top, rep);
            freeOk = freeOk && (size_t)top == dead && rep == 0;
        }
        std::vector<std::array<float, 3>> xs; xs.reserve(ps.size());
        double sy = 0.0;
        for (const auto& p : ps) { xs.push_back({ p.x.x, p.x.y, p.x.z }); sy += p.x.y; }
        meanY = ps.empty() ? 0.0 : sy / ps.size();
        std::sort(xs.begin(), xs.end());
        dups = 0;
        for (size_t q = 1; q < xs.size(); ++q) if (xs[q] == xs[q - 1]) ++dups;
        return true;
    };
    size_t a0 = 0, d0 = 0, a1 = 0, d1 = 0; double y0 = 0, y1 = 0;
    CHECK(run(0, a0, d0, y0) && run(1, a1, d1, y1), "los dos tanques corren");
    std::printf("    sin ordenar: %zu vivas, %zu duplicadas, altura media %.4f m · ordenando cada paso: %zu vivas, %zu duplicadas, %.4f m (%+.2f %%)\n",
                a0, d0, y0, a1, d1, y1, 100.0 * ((double)a1 / std::max<size_t>(a0, 1) - 1.0));
    CHECK(d1 == 0, "ordenando: ninguna particula duplicada");
    CHECK(freeOk, "la pila de huecos libres = exactamente los muertos (con y sin ordenar)");
    CHECK(std::abs((double)a1 / std::max<size_t>(a0, 1) - 1.0) < 0.02, "ordenando: las mismas vivas (±2 %)");
}

// ── SHARED-MEMORY P2G IS EXACT ─────────────────────────────────────────────────────────────────
// Por grupo, en memoria compartida, o con atomicAdd global (`APIC_P2G_GLOBAL=1`): enteros en punto fijo, así que tras 120 pasos
// las partículas tienen que ser LAS MISMAS bit a bit. Tanque cerrado y sin remuestreo (lo único no determinista es qué hueco
// toma una partícula nueva); el orden dentro de una celda tras ordenar sí varía, así que se compara el conjunto ordenado.
void testApicFluidP2GExact() {
    BEGIN("liquido APIC: el P2G en memoria compartida da lo mismo, bit a bit, que el global");
    // And both per-step splats (`P_SPLAT`, `P_SDF_SPLAT`, `APIC_SPLAT_GLOBAL`) switch together.
    auto run = [](bool global, std::vector<std::array<float, 6>>& out) {
        if (global) { setenv("APIC_P2G_GLOBAL", "1", 1); setenv("APIC_SPLAT_GLOBAL", "1", 1); } else { unsetenv("APIC_P2G_GLOBAL"); unsetenv("APIC_SPLAT_GLOBAL"); }
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = 120; c.ny = 21; c.nz = 8;
        c.dt = 1.0f / 60.0f; c.fillLevel = 1.52f; c.resample = false;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        c.fill.assign((size_t)c.nx * c.nz, 0.0f);   // una ola de partida: que haya movimiento
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.fill[(size_t)k * c.nx + i] = 1.52f + 0.2f * std::sin(0.15f * i);
        ApicFluid f;
        const bool ok = f.init(g_dev, c);
        unsetenv("APIC_P2G_GLOBAL"); unsetenv("APIC_SPLAT_GLOBAL");
        if (!ok) return false;
        static const int s_steps = std::getenv("APIC_P2G_STEPS") ? std::atoi(std::getenv("APIC_P2G_STEPS")) : 120;
        advance(f, s_steps);
        std::vector<ApicFluid::ParticleState> ps;
        if (!f.readParticles(ps)) return false;
        out.clear();
        for (const auto& p : ps) out.push_back({ p.x.x, p.x.y, p.x.z, p.v.x, p.v.y, p.v.z });
        std::sort(out.begin(), out.end());
        return true;
    };
    std::vector<std::array<float, 6>> a, b;
    // `APIC_P2G_SELF=1`: global contra global (¿es determinista el caso?).
    const bool self = std::getenv("APIC_P2G_SELF") != nullptr;
    CHECK(run(self, a) && run(true, b), "los dos tanques corren");
    // `APIC_P2G_DUMP=<fichero>`: las partículas de la primera ejecución, ordenadas, en binario (comparar dos versiones del shader).
    if (const char* d = std::getenv("APIC_P2G_DUMP")) if (FILE* fp = std::fopen(d, "wb")) { std::fwrite(a.data(), sizeof(a[0]), a.size(), fp); std::fclose(fp); }
    size_t diff = 0; double dx = 0.0, dv = 0.0;
    for (size_t q = 0; q < std::min(a.size(), b.size()); ++q) {
        if (a[q] != b[q]) ++diff;
        for (int k = 0; k < 3; ++k) { dx = std::max(dx, (double)std::abs(a[q][k] - b[q][k])); dv = std::max(dv, (double)std::abs(a[q][3 + k] - b[q][3 + k])); }
    }
    std::printf("    %zu partículas (memoria compartida) frente a %zu (global) · %zu distintas · mayor diferencia: posición %.2e m, velocidad %.2e m/s\n",
                a.size(), b.size(), diff, dx, dv);
    CHECK(a.size() == b.size() && diff == 0, "las mismas partículas, bit a bit");
}

// ================================================================================================================================
// EL AGUA FINA EN TODAS PARTES (20-11, Andoni opción b: niveles de más de 2 m hasta el horizonte). Escritos el 20-11 SIN CORRERLOS
// (Andoni: "no corras los test ni una vez, solo compila y después mira"): las cifras de los CHECK son lo que tiene que salir.
// ================================================================================================================================
#include "Haruka/Physics/Fluid/LiquidLevels.h"
using Haruka::Physics::Fluid::LiquidLevels;

namespace {
/// La cota media de través de la columna `i` (m, y local), o NaN.
double columnMean(const std::vector<float>& s, int nx, int nz, int i) {
    if (s.empty() || i < 0 || i >= nx) return std::nan("");
    double e = 0.0; for (int k = 0; k < nz; ++k) e += s[(size_t)k * nx + i];
    return e / nz;
}
} // namespace

// ── PUNTOS 1 Y 3: UN NIVEL GRUESO LLEVA EL MAR DE FONDO ─────────────────────────────────────────────────────────────────────────
// Lo más arriesgado del plan (si un APIC de 2-8 m no lleva bien el oleaje, la opción b no vale y se vuelve a la a). Un tanque
// periódico de UNA longitud de onda (λ = 40 celdas: el doble de lo que pide la regla λ/20), agua honda (h = λ/2) con CELDAS ALTAS
// (la rejilla solo cubre el aire y ~λ/4 bajo el reposo; debajo, la celda alta), y una ola estacionaria lineal (ka 0,08) soltada.
// Celdas de 2 m (λ 80 m, T ≈ 7,2 s) y de 8 m (λ 320 m, T ≈ 14,3 s), con el paso que da `LiquidLevels::allowedDt`. Lo que fija:
//   1. el PERIODO es el de Airy (±3 %);
//   2. la AMPLITUD se conserva (envolvente al final ≥ 70 % de la del principio: el oleaje cruza cientos de km);
//   3. el NIVEL no se va (±5 % de la amplitud) y no hay burbujas falsas.
void testApicFluidCoarseSwell() {
    BEGIN("liquido APIC: niveles gruesos (2 m y 8 m, celdas altas) llevan el mar de fondo — periodo de Airy, amplitud y nivel");
    const double g = 9.81, kPi = 3.141592653589793;
    struct Case { double dx, secs; };
    static const bool s_only2 = std::getenv("SWELL_ONLY2") != nullptr;   // diagnóstico: solo la de 2 m
    for (const Case cs : { Case{ 2.0, 120.0 }, Case{ 8.0, 240.0 } }) {
        if (s_only2 && cs.dx > 2.0) continue;
        // Agua honda (h = λ) y la rejilla hasta λ/2 bajo el reposo (la regla medida 20-11: con menos, la ola se aparta; con λ/4 el
        // periodo salía +4 %); debajo, la celda alta.
        static const int s_cells = std::getenv("SWELL_CELLS") ? std::atoi(std::getenv("SWELL_CELLS")) : 40;   // diagnóstico: celdas por λ
        const double dxRun = cs.dx * 40.0 / s_cells;
        static const double s_amp = std::getenv("SWELL_AMP") ? std::atof(std::getenv("SWELL_AMP")) : 1.0;   // diagnóstico
        static const double s_h = std::getenv("SWELL_H") ? std::atof(std::getenv("SWELL_H")) : 1.0;   // diagnóstico: calado (en λ)
        const double lambda = 40.0 * cs.dx, k = 2.0 * kPi / lambda, h = s_h * lambda, a = s_amp * lambda / 80.0;
        const double Tairy = 2.0 * kPi / std::sqrt(g * k * std::tanh(k * h));
        ApicFluid::Config c;
        c.nx = s_cells; c.nz = 4; c.periodicX = true; c.periodicZ = true; c.dx = (float)dxRun;
        static const double s_grid = std::getenv("SWELL_GRID") ? std::atof(std::getenv("SWELL_GRID")) : 0.5;   // diagnóstico (en λ)
        const double headroom = 2.0 * a + 2.0 * dxRun, gridDepth = s_grid * lambda;
        c.ny = (int)std::ceil((headroom + gridDepth) / dxRun);
        const double y0 = -gridDepth;                       // y local 0 = reposo − gridDepth
        const double rest = -y0;                            // el reposo en y local
        static const double s_dtScale = std::getenv("SWELL_DT") ? std::atof(std::getenv("SWELL_DT")) : 1.0;   // diagnóstico
        c.dt = (float)(LiquidLevels::allowedDt(dxRun, g, 3.0) * s_dtScale);
        c.pressureIters = 4; c.pressureMgCycles = 3;
        static const bool s_tall = !(std::getenv("SWELL_TALL") && std::getenv("SWELL_TALL")[0] == '0');   // diagnóstico: uniforme
        c.tallCellBand = s_tall ? std::min(c.ny - 4, 12) : 0;
        c.resampleConserve = true;   // como cada nivel de `LiquidLevels`
        static const bool s_resid = std::getenv("SWELL_RESID") != nullptr;   // diagnóstico: el residuo de la presión cada 100 pasos
        c.measureResidual = s_resid;
        if (const char* e = std::getenv("SWELL_FLIP")) c.flip = (float)std::atof(e);   // diagnóstico
        if (const char* e = std::getenv("SWELL_THMIN")) c.surfaceThetaMin = (float)std::atof(e);   // diagnóstico
        c.bed.assign((size_t)c.nx * c.nz, (float)(-(h - gridDepth)));   // el lecho de verdad, BAJO la rejilla (celda alta)
        c.fill.assign((size_t)c.nx * c.nz, 0.0f);
        for (int kk = 0; kk < c.nz; ++kk) for (int i = 0; i < c.nx; ++i)
            c.fill[(size_t)kk * c.nx + i] = (float)(rest + a * std::cos(k * (i + 0.5) * dxRun));
        c.fillLevel = (float)rest;
        // `SWELL_PROG=1` (diagnóstico): una ola PROGRESIVA (hacia +x) en vez de la estacionaria: la cota igual y la velocidad lineal.
        if (std::getenv("SWELL_PROG")) {
            const double om = 2.0 * kPi / Tairy, yBed = rest - h;
            c.seedVelocity = [=](const glm::vec3& p) {
                const double z = std::min((double)p.y, rest) - yBed, den = std::sinh(k * h), ph = k * p.x;
                return glm::vec3((float)(a * om * std::cosh(k * z) / den * std::cos(ph)), (float)(a * om * std::sinh(k * z) / den * std::sin(ph)), 0.0f);
            };
        }
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "nivel grueso creado"); continue; }
        // EL NIVEL EN LAZO CERRADO, como en `LiquidLevels` (un líquido de partículas se comprime despacio; el lazo lo lleva).
        ApicFluid::LevelLoop loop;
        std::vector<double> eta, tt;
        std::vector<double> modes[3];
        std::vector<float> surf;
        const int steps = (int)std::ceil(cs.secs / c.dt);
        auto totalMass = [&]() { std::vector<ApicFluid::ParticleState> ps; double m = 0.0; if (f.readParticles(ps)) for (const auto& q : ps) m += q.m; return m; };
        const double mass0 = totalMass();
        // `SWELL_HIST=1` (diagnóstico): partículas por franja de dx/4 en altura (y local), al principio y cada 1/4 del tiempo.
        auto hist = [&](const char* tag) {
            std::vector<ApicFluid::ParticleState> ps;
            if (!f.readParticles(ps)) return;
            const int nb = (int)std::ceil(c.ny * 4.0);
            std::vector<double> hb((size_t)nb, 0.0);
            double mt = 0.0, mlo = 0.0, mhi = 0.0;
            for (const auto& q : ps) { const int b = (int)std::floor(q.x.y / (0.25 * dxRun)); mt += q.m; if (b < 0) mlo += q.m; if (b >= nb) mhi += q.m; if (b >= 0 && b < nb) hb[(size_t)b] += q.m; }
            ApicFluid::MassCounters mcH; f.readMassCounters(mcH);
            std::printf("      %s: masa %.0f + credito %.1f · quitado sin credito %.1f · sembrado %.1f · remuestreo +%lld -%lld (bajo la rejilla %.0f, encima %.0f, %zu particulas)\n", tag, mt, mcH.tallCredit, mcH.tallLost, mcH.tallSeeded, (long long)mcH.resampleAdd, (long long)mcH.resampleRemove, mlo, mhi, ps.size());
            std::printf("      %s por celda desde la fila 0 (x100 = llena):", tag);
            for (int j = 0; j < c.ny; ++j) std::printf(" %.0f", 100.0 * (hb[(size_t)4 * j] + hb[(size_t)4 * j + 1] + hb[(size_t)4 * j + 2] + hb[(size_t)4 * j + 3]) / (4.0 * (double)c.nx * c.nz * c.perCell / 4.0));
            std::printf("\n");
            const double per = (double)c.nx * c.nz * c.perCell / 4.0;   // lo de una franja llena
            const int b0 = std::max(0, (int)std::floor(rest / (0.25 * dxRun)) - 20);
            std::printf("      %s (franjas de dx/4 desde la celda %.2f, el reposo en la franja 20; x100 = llena):", tag, b0 * 0.25);
            for (int b = b0; b < std::min(nb, b0 + 28); ++b) std::printf(" %.0f", 100.0 * hb[(size_t)b] / per);
            std::printf("\n");
        };
        static const bool s_hist = std::getenv("SWELL_HIST") != nullptr;
        if (s_hist) hist("inicio");
        for (int s = 0; s < steps; ++s) {
            if (s_hist && s > 0 && s % (steps / 4) == 0) hist("paso");
            if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); }
            if (f.readSurface(surf)) {
                eta.push_back(columnMean(surf, c.nx, c.nz, 0) - rest); tt.push_back((s + 1) * (double)c.dt);
                if (std::getenv("SWELL_TRACE")) {   // diagnóstico: |modo de Fourier| 1..3 de la superficie entera
                    for (int m = 1; m <= 3; ++m) {
                        double re = 0.0, im = 0.0;
                        for (int i = 0; i < c.nx; ++i) { const double e = columnMean(surf, c.nx, c.nz, i) - rest, ph = 2.0 * kPi * m * i / c.nx; re += e * std::cos(ph); im += e * std::sin(ph); }
                        modes[(size_t)m - 1].push_back(2.0 * std::hypot(re, im) / c.nx);
                    }
                }
                double m = 0.0; for (float e : surf) m += e; m /= (double)surf.size();
                static const bool s_loop = !(std::getenv("SWELL_LOOP") && std::getenv("SWELL_LOOP")[0] == '0');   // diagnóstico
                if (s_loop) loop.drive(f, m - rest, c.dt);
            }
            if (s % 30 == 0) pumpWindowEvents();
            if (s_resid && s % 100 == 50) {
                ApicFluid::PressureResidual r;
                if (f.readPressureResidual(r)) std::printf("      paso %d: residuo peor %.2e medio %.2e (antes %.2e) en %u celdas\n", s, r.worst, r.mean, r.rhsWorst, r.cells);
            }
        }
        // Periodo: cruces hacia arriba de (η − su media).
        double mean = 0.0; for (double e : eta) mean += e; mean /= std::max<size_t>(eta.size(), 1);
        std::vector<double> ups;
        for (size_t q = 1; q < eta.size(); ++q)
            if (eta[q - 1] - mean < 0.0 && eta[q] - mean >= 0.0) {
                const double fr = (mean - eta[q - 1]) / (eta[q] - eta[q - 1]);
                ups.push_back(tt[q - 1] + fr * (tt[q] - tt[q - 1]));
            }
        const double T = ups.size() >= 2 ? (ups.back() - ups.front()) / (ups.size() - 1) : 0.0;
        // Envolvente: lo más alto en los primeros y los últimos 2 periodos.
        double e0 = 0.0, e1 = 0.0, m1 = 0.0; int n1 = 0;
        for (size_t q = 0; q < eta.size(); ++q) {
            if (tt[q] < 2.0 * Tairy) e0 = std::max(e0, std::abs(eta[q] - mean));
            if (tt[q] > cs.secs - 2.0 * Tairy) { e1 = std::max(e1, std::abs(eta[q] - mean)); m1 += eta[q]; ++n1; }
        }
        m1 = n1 ? m1 / n1 : 0.0;
        if (std::getenv("SWELL_TRACE")) {   // diagnóstico: la amplitud (pico de |η − media local|) en cada periodo de Airy
            std::printf("      por periodo:");
            for (double t0 = 0.0; t0 + Tairy <= cs.secs; t0 += Tairy) {
                double lo = 1e9, hi = -1e9;
                for (size_t q = 0; q < eta.size(); ++q) if (tt[q] >= t0 && tt[q] < t0 + Tairy) { lo = std::min(lo, eta[q]); hi = std::max(hi, eta[q]); }
                std::printf(" %.0f", 100.0 * 0.5 * (hi - lo) / a);
            }
            std::printf("\n");
            for (int m = 0; m < 3 && !modes[m].empty(); ++m) {
                std::printf("      modo %d (pico/periodo):", m + 1);
                for (double t0 = 0.0; t0 + Tairy <= cs.secs; t0 += Tairy) {
                    double hi = 0.0;
                    for (size_t q = 0; q < modes[m].size() && q < tt.size(); ++q) if (tt[q] >= t0 && tt[q] < t0 + Tairy) hi = std::max(hi, modes[m][q]);
                    std::printf(" %.0f", 100.0 * hi / a);
                }
                std::printf("\n");
            }
        }
        std::vector<float> fv; std::vector<uint32_t> ty;
        const int bub = f.readGrid(fv, ty) ? countFalseBubbles(ty, c) : -1;
        ApicFluid::MassCounters mc; f.readMassCounters(mc);
        std::printf("    masa de las particulas: %.0f -> %.0f (%+.2f %%) · borde +%lld -%lld · remuestreo +%lld -%lld\n", mass0, totalMass(),
                    100.0 * (totalMass() / std::max(mass0, 1.0) - 1.0), (long long)mc.edgeIn, (long long)mc.edgeOut, (long long)mc.resampleAdd, (long long)mc.resampleRemove);
        std::printf("    celda %.0f m (λ %.0f m, %d x %d celdas, celda alta debajo, dt %.3f s): periodo %.3f s (Airy %.3f, %+.1f %%) · envolvente %.0f %% · nivel %+.3f m (a %.2f m) · burbujas %d\n",
                    cs.dx, lambda, c.nx, c.ny, c.dt, T, Tairy, 100.0 * (T / Tairy - 1.0), 100.0 * e1 / std::max(e0, 1e-9), m1, a, bub);
        CHECK(T > 0.0 && std::abs(T / Tairy - 1.0) <= 0.03, "el periodo es el de Airy (3 %)");
        CHECK(e1 >= 0.7 * e0, "la amplitud se conserva (envolvente al final >= 70 %)");
        CHECK(std::abs(m1) <= 0.05 * a, "el nivel no se va (5 % de la amplitud)");
        CHECK(bub == 0, "sin burbujas falsas");
    }
}

// ── LAS PARTÍCULAS NO SE QUEDAN DENTRO DEL LECHO (22-11, punto 5 de `wave-decay-3d`) ───────────────────────────────────────────────────
// Una celda es SÓLIDA si su centro queda bajo el lecho (`P_MARK`); `P_G2P` solo sube la partícula hasta el lecho (bed + ε), así que con
// el lecho por ENCIMA de media celda la partícula se queda dentro de la celda sólida: sus caras son de sólido (velocidad 0) y no se
// mueve. Agua QUIETA sobre una rampa suave que corta las celdas a todas las fracciones (0 → 2 celdas en 16 m), 10 s. Lo que fija:
//   1. ninguna partícula viva en una celda SÓLIDA (≤ 0,1 %: las del paso en curso);
//   2. el agua sigue quieta (velocidad de partícula ≤ 5 cm/s en el 99 %) y su nivel no se va (±1 cm).
void testApicFluidSolidTrap() {
    BEGIN("liquido APIC: sobre un lecho que corta las celdas, ninguna particula se queda dentro de una celda solida");
    for (int run = 0; run < 2; ++run) {
    const bool slosh = run == 1;   // la segunda: un seiche de 15 cm (el agua se mueve sobre el lecho)
    ApicFluid::Config c;
    c.nx = 64; c.ny = 16; c.nz = 4; c.dx = 0.25f; c.periodicZ = true;
    c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
    c.fillLevel = 2.0f; c.resampleConserve = true;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.1f + 0.5f * (i + 0.5f) / c.nx;
    if (slosh) {
        c.fill.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.fill[(size_t)k * c.nx + i] = 2.0f + 0.15f * std::cos(3.14159265f * (i + 0.5f) / c.nx);
    }
    ApicFluid f;
    if (!f.init(g_dev, c)) { CHECK(false, "cuenca creada"); return; }
    ApicFluid::LevelLoop loop;
    std::vector<float> surf;
    double level0 = 0.0;
    auto countTrapped = [&](int& trapped, int& live, double& v99) {
        std::vector<ApicFluid::ParticleState> ps; std::vector<float> fv; std::vector<uint32_t> ty;
        trapped = live = 0; v99 = 0.0;
        if (!f.readParticles(ps) || !f.readGrid(fv, ty)) return;
        std::vector<float> sp;
        for (const auto& q : ps) {
            if (q.m <= 0.0f) continue;
            ++live; sp.push_back(glm::length(q.v));
            const int i = std::clamp((int)std::floor(q.x.x / c.dx), 0, c.nx - 1), j = std::clamp((int)std::floor(q.x.y / c.dx), 0, c.ny - 1);
            const int k = std::clamp((int)std::floor(q.x.z / c.dx), 0, c.nz - 1);
            if (ty[((size_t)k * c.ny + j) * c.nx + i] == 2u) ++trapped;
        }
        if (!sp.empty()) { std::sort(sp.begin(), sp.end()); v99 = sp[(size_t)(0.99 * (sp.size() - 1))]; }
    };
    int tr0 = 0, lv0 = 0, trMax = 0; double v0 = 0.0;
    for (int s = 0; s < 600; ++s) {
        if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); }
        if (f.readSurface(surf)) {
            double m = 0.0; for (float e : surf) m += e; m /= (double)surf.size();
            if (s == 30) level0 = m;
            loop.drive(f, m - c.fillLevel, c.dt);
        }
        if (s == 30) countTrapped(tr0, lv0, v0);
        if (slosh && s % 60 == 45) { int t, l; double v; countTrapped(t, l, v); trMax = std::max(trMax, t); }
        if (s % 60 == 0) pumpWindowEvents();
    }
    int tr, lv; double v99;
    countTrapped(tr, lv, v99);
    trMax = std::max(trMax, tr);
    double m = 0.0; if (f.readSurface(surf)) { for (float e : surf) m += e; m /= (double)surf.size(); }
    std::printf("    %s: a 0,5 s %d de %d particulas en celdas solidas · a 10 s %d de %d (peor %d), velocidad p99 %.3f m/s, nivel %+.1f mm (desde 0,5 s)\n",
                slosh ? "seiche de 15 cm" : "quieta", tr0, lv0, tr, lv, trMax, v99, 1000.0 * (m - level0));
    CHECK(lv > 0 && trMax <= lv / 1000, slosh ? "seiche: ninguna particula dentro de una celda solida (<= 0,1 %)" : "quieta: ninguna particula dentro de una celda solida (<= 0,1 %)");
    if (!slosh) CHECK(v99 <= 0.05, "quieta: el agua sigue quieta (p99 de la velocidad <= 5 cm/s)");
    CHECK(std::abs(m - level0) <= 0.01, slosh ? "seiche: el nivel no se va (+-1 cm)" : "quieta: el nivel no se va (+-1 cm)");
    }
}

// ── PUNTO 12: LA MAREA SALE DEL PROPIO LÍQUIDO ──────────────────────────────────────────────────────────────────────────────────
// Una cuenca cerrada (paredes en x) con una aceleración de cuerpo horizontal uniforme (`ApicFluid::setBodyAccel`, lo que pone
// `tideAccelAt`): en equilibrio la superficie se inclina a/g, subiendo hacia donde empuja. La cuenca oscila (seiche, ~7 s): se mide la
// pendiente MEDIA de los últimos 30 s (ajuste lineal de la cota de cada columna, sin las 2 junto a cada pared). ±15 %.
void testApicFluidTideTilt() {
    BEGIN("liquido APIC: la marea como aceleracion de cuerpo inclina el agua a/g (sube hacia donde empuja)");
    ApicFluid::Config c;
    c.nx = 64; c.ny = 16; c.nz = 4; c.dx = 0.25f; c.periodicZ = true;
    c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
    c.fillLevel = 2.0f; c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    ApicFluid f;
    if (!f.init(g_dev, c)) { CHECK(false, "cuenca creada"); return; }
    const float aTide = 0.05f;   // exagerada (la de verdad, ~1e-6 m/s²): la inclinación tiene que medirse en 16 m
    f.setBodyAccel(glm::vec3(aTide, 0.0f, 0.0f));
    std::vector<float> surf;
    double slopeSum = 0.0; int slopeN = 0;
    for (int s = 0; s < 60 * 60; ++s) {
        if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); }
        if (s >= 30 * 60 && s % 6 == 0 && f.readSurface(surf)) {
            double sx = 0, sy = 0, sxx = 0, sxy = 0; int n = 0;
            for (int i = 2; i < c.nx - 2; ++i) {
                const double x = (i + 0.5) * c.dx, y = columnMean(surf, c.nx, c.nz, i);
                sx += x; sy += y; sxx += x * x; sxy += x * y; ++n;
            }
            slopeSum += (n * sxy - sx * sy) / (n * sxx - sx * sx); ++slopeN;
        }
        if (s % 60 == 0) pumpWindowEvents();
    }
    const double slope = slopeN ? slopeSum / slopeN : 0.0, want = aTide / c.gravity;
    std::printf("    pendiente media %.5f (a/g %.5f, %+.0f %%)\n", slope, want, 100.0 * (slope / want - 1.0));
    CHECK(slope > 0.0, "sube hacia donde empuja");
    CHECK(std::abs(slope / want - 1.0) <= 0.15, "la pendiente de equilibrio es a/g (15 %)");
}

// ── PUNTO 14: DOS CORRIDAS IGUALES DAN LO MISMO ─────────────────────────────────────────────────────────────────────────────────
// La franja del juego (37×1 m, lecho en rampa) con una ola que entra por su borde de mar (columnas) y el remuestreo que conserva
// (partir, juntar, el borde que mete y saca: todo lo que reparte huecos): 600 pasos DOS veces con lo mismo. Fijado 20-11 tras quitar
// los hashes por ÍNDICE (`posKey`); quedan cupos repartidos por carrera atómica (permisos del remuestreo, lo que una celda da a su
// vecina) — si esto falla, son ellos. Lo que fija: la superficie BIT A BIT, el número de partículas y los contadores de masa.
void testApicFluidDeterministic() {
    BEGIN("liquido APIC: determinista — la misma franja con ola dos veces da la misma superficie bit a bit");
    auto run = [&](std::vector<float>& surf, ApicFluid::MassCounters& mc) {
        ApicFluid::Config c;
        c.nx = 308; c.ny = 21; c.nz = 8; c.dx = 0.12f; c.periodicZ = true; c.dt = 1.0f / 60.0f;
        c.pressureIters = 4; c.pressureMgCycles = 3; c.fillLevel = 1.52f;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = 0.23f + 0.66f * (i + 0.5f) / c.nx;
        ApicFluid f;
        if (!f.init(g_dev, c)) return false;
        f.setInflowColumns(0.5f);
        std::vector<float> eta((size_t)c.nx * c.nz); std::vector<glm::vec3> vel(eta.size());
        for (int s = 0; s < 600; ++s) {
            const double t = s * (double)c.dt, om = 2.0 * 3.141592653589793 / 4.0;
            for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                const double x = (i + 0.5) * c.dx, ph = om * t - 0.4 * x, ramp = std::min(1.0, t / 8.0);
                eta[(size_t)k * c.nx + i] = (float)(1.52 + ramp * 0.1 * std::sin(ph));
                vel[(size_t)k * c.nx + i] = glm::vec3((float)(ramp * 0.3 * std::sin(ph)), 0.0f, 0.0f);
            }
            f.updateInflowColumns(eta, vel);
            if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); }
            if (s % 60 == 0) pumpWindowEvents();
        }
        return f.readSurface(surf) && f.readMassCounters(mc);
    };
    std::vector<float> s1, s2; ApicFluid::MassCounters m1, m2;
    const bool ok = run(s1, m1) && run(s2, m2);
    size_t diff = 0; double worst = 0.0;
    for (size_t q = 0; q < std::min(s1.size(), s2.size()); ++q)
        if (std::memcmp(&s1[q], &s2[q], sizeof(float)) != 0) { ++diff; worst = std::max(worst, (double)std::abs(s1[q] - s2[q])); }
    std::printf("    superficie: %zu de %zu columnas distintas (la peor %.2e m) · masa: borde +%lld/+%lld −%lld/−%lld · remuestreo +%lld/+%lld −%lld/−%lld\n",
                diff, s1.size(), worst, (long long)m1.edgeIn, (long long)m2.edgeIn, (long long)m1.edgeOut, (long long)m2.edgeOut,
                (long long)m1.resampleAdd, (long long)m2.resampleAdd, (long long)m1.resampleRemove, (long long)m2.resampleRemove);
    CHECK(ok, "las dos corridas acaban");
    CHECK(ok && s1.size() == s2.size() && diff == 0, "la misma superficie, bit a bit");
    CHECK(ok && m1.edgeIn == m2.edgeIn && m1.edgeOut == m2.edgeOut && m1.resampleAdd == m2.resampleAdd && m1.resampleRemove == m2.resampleRemove,
          "los mismos contadores de masa");
}

// ── PUNTOS 4 A 7 Y 18: TRES NIVELES ANIDADOS CON EL MAR POR EL BORDE DE LA RAÍZ ─────────────────────────────────────────────────
// La playa de `ApicFluidNested` (lecho de 0,23 m a reposo + 0,30 m en 38,4 m, ola de 10 cm T 4 s por el extremo de mar) como
// `LiquidLevels`: RAÍZ de 0,48 m (38,4 × 11,5 m) alimentada por COLUMNAS (el camino del estado del mar en el juego), un nivel de
// 0,24 m dentro y otro de 0,12 m dentro de éste, con el subciclado, la banda estrecha (4 celdas), el retorno y los lazos de nivel.
// REFERENCIA: todo a 0,12 m (periódica de través: la ola es 2D). CONTRAPRUEBA: la raíz sola. Lo que fija:
//   1. en 5 estaciones del nivel más fino (x 15-27 m, en medio de través), la ola (sin su media) se parece a la referencia MÁS que
//      la de la raíz sola;
//   2. el nivel medio del fino a ±1 cm del de la referencia;
//   3. UN SOLO DUEÑO: la raíz, en el interior del fino, lleva la ola del fino (rms de la diferencia ≤ 25 % de la ola);
//   4. sin burbujas en el fino; cada hijo da 2 pasos por cada uno de su padre (el subciclado).
namespace {
struct LvSetup {
    /// La playa de `ApicFluidNested` escalada por Froude ×`scale` (largos ×s, tiempos ×√s): con s = 3, la raíz de 0,48 m RESUELVE la ola
    /// (a/dx 0,63; h/6 en las estaciones ≥ 0,48), que es lo que pide el criterio (`LiquidLevels::neededDx`). Con s = 1 no (a/dx 0,2).
    double scale = 1.0;
    double rest, a, T, Lx, Lz = 11.52, bed0, bed1, band = 1.92;
    explicit LvSetup(double s = 1.0) : scale(s), rest(1.52 * s), a(0.10 * s), T(4.0 * std::sqrt(s)), Lx(38.4 * s), bed0(0.23 * s), bed1(1.82 * s) {}
    double bedAt(double x) const { return bed0 + (bed1 - bed0) * x / Lx; }
    double headroom() const { return 0.5 + 3.0 * a; }
};
// ×scale. `LV_DEEP=1` (diagnóstico): en lo HONDO (x 10-21 ×scale), donde la raíz resuelve la ola, en vez de en la subida a la orilla.
const double kLvStationsShore[] = { 15.0, 18.0, 21.0, 24.0, 27.0 };
const double kLvStationsDeep[] = { 10.0, 12.0, 15.0, 18.0, 21.0 };
const double* const kLvStations = (std::getenv("LV_DEEP") && std::getenv("LV_DEEP")[0] == '1') ? kLvStationsDeep : kLvStationsShore;
LiquidLevels::Config lvConfig(const LvSetup& s) {
    LiquidLevels::Config c;
    c.dxRoot = 0.48; c.nxRoot = (int)std::lround(s.Lx / 0.48); c.nzRoot = 24; c.maxLevels = 3;
    c.restY = s.rest; c.headroomM = std::max(1.0, s.headroom()); c.depthM = std::max(1.6, s.rest - s.bed0 + 0.1);
    c.bandCells = 4; c.tallBand = 0; c.maxNy = 64;
    c.base.pressureIters = 4; c.base.pressureMgCycles = 3;
    c.bedY = [s](double x, double) { return s.bedAt(x); };
    c.rootOriginSea = glm::dvec2(0.0);
    return c;
}
/// El mar por el borde de la raíz: la ola lineal en la banda del extremo de mar; el reposo (o seco) en el resto.
void lvFeed(LiquidLevels& lv, const LvSetup& s, double t) {
    const LiquidLevels::View v = lv.view(0);
    const auto& c = v.sim->config();
    const double om = 2.0 * 3.141592653589793 / s.T;
    double kk = om * om / 9.81; for (int it = 0; it < 60; ++it) kk = om * om / (9.81 * std::tanh(kk * (s.rest - s.bed0)));
    std::vector<float> eta((size_t)c.nx * c.nz); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        const double x = (i + 0.5) * v.dx, ph = om * t - kk * x, ramp = std::min(1.0, t / (2.0 * s.T));
        const size_t q = (size_t)k * c.nx + i;
        if (x < s.band + v.dx) {
            eta[q] = (float)(s.rest + ramp * s.a * std::sin(ph) - v.y0);
            vel[q] = glm::vec3((float)(ramp * s.a * om / std::tanh(kk * (s.rest - s.bedAt(x))) * std::sin(ph)), 0.0f, 0.0f);
        } else eta[q] = (float)(std::max(s.rest, s.bedAt(x)) - v.y0);
    }
    lv.setRootColumns(eta, vel, s.rest);
}
/// La disposición de tres niveles, alineada (×scale en x; de través, la misma).
std::vector<std::vector<LiquidLevels::Rect>> lvLayout3(double sc) {
    return { { LiquidLevels::Rect{ 0.0, 0.0, 38.4 * sc, 11.52 } },
             { LiquidLevels::Rect{ 6.72 * sc, 2.88, 35.04 * sc, 8.64 } },
             { LiquidLevels::Rect{ 8.16 * sc, 4.08, 33.6 * sc, 7.44 } } };
}
} // namespace

void testLiquidLevels3() {
    BEGIN("liquido APIC: tres niveles anidados (0,48 / 0,24 / 0,12 m) con el mar por el borde de la raiz — frente a todo fino");
    static const double s_t = std::getenv("LV_T") ? std::atof(std::getenv("LV_T")) : 75.0;
    static const double s_scale = std::getenv("LV_SCALE") ? std::atof(std::getenv("LV_SCALE")) : 3.0;
    const LvSetup S(s_scale);
    const int nSt = 5;
    const double tSample = 30.0, dtFrame = 1.0 / 30.0;
    // 1. LA REFERENCIA (dos veces: la segunda da el RUIDO): todo a 0,12 m, periódica de través (la ola es 2D).
    auto runRef = [&](std::vector<std::vector<double>>& ref, double& refLevel) {
        ApicFluid::Config c;
        c.nx = (int)std::lround(S.Lx / 0.12); c.ny = (int)std::ceil((S.rest + S.headroom()) / 0.12); c.nz = 8;
        c.dx = 0.12f; c.periodicZ = true; c.dt = 1.0f / 60.0f;
        c.pressureIters = 4; c.pressureMgCycles = 3; c.fillLevel = (float)S.rest; c.resampleConserve = true;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = (float)S.bedAt((i + 0.5) * c.dx);
        ApicFluid f;
        if (!f.init(g_dev, c)) return false;
        f.setInflowColumns((float)S.band);
        ApicFluid::LevelLoop loop;
        std::vector<float> eta((size_t)c.nx * c.nz), surf; std::vector<glm::vec3> vel(eta.size());
        const double om = 2.0 * 3.141592653589793 / S.T;
        double kk = om * om / 9.81; for (int it = 0; it < 60; ++it) kk = om * om / (9.81 * std::tanh(kk * (S.rest - S.bed0)));
        int nl = 0; refLevel = 0.0;
        for (double t = 0.0; t < s_t; t += dtFrame) {
            for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                const double x = (i + 0.5) * c.dx, ph = om * t - kk * x, ramp = std::min(1.0, t / (2.0 * S.T));
                const size_t q = (size_t)k * c.nx + i;
                if (x < S.band + c.dx) { eta[q] = (float)(S.rest + ramp * S.a * std::sin(ph));
                    vel[q] = glm::vec3((float)(ramp * S.a * om / std::tanh(kk * (S.rest - S.bedAt(x))) * std::sin(ph)), 0.0f, 0.0f); }
                else { eta[q] = (float)std::max(S.rest, S.bedAt(x)); vel[q] = glm::vec3(0.0f); }
            }
            f.updateInflowColumns(eta, vel);
            if (f.readSurface(surf)) {
                double so = 0.0; int n = 0;
                for (int i = (int)(0.1 * c.nx); i < (int)(0.6 * c.nx); ++i) { so += columnMean(surf, c.nx, c.nz, i); ++n; }
                loop.drive(f, so / n - S.rest, dtFrame);
                if (t > tSample) {
                    std::vector<double> r; for (int st = 0; st < 5; ++st) { const double xs = kLvStations[st]; r.push_back(columnMean(surf, c.nx, c.nz, (int)(xs * S.scale / c.dx)) - S.rest); }
                    ref.push_back(r);
                    for (double e : r) refLevel += e; nl += nSt;
                }
            }
            if (Context* x = g_dev->beginFrame()) { f.step(x, 2); g_dev->endFrame(); }
            if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
        }
        refLevel = nl ? refLevel / nl : 0.0;
        return true;
    };
    std::vector<std::vector<double>> ref, ref2;
    double refLevel = 0.0, refLevel2 = 0.0;
    if (!runRef(ref, refLevel) || !runRef(ref2, refLevel2)) { CHECK(false, "referencias creadas"); return; }
    // 2. LOS NIVELES (con la disposición de tres) y la RAÍZ SOLA.
    auto runLevels = [&](bool three, std::vector<std::vector<double>>& out, std::vector<std::vector<double>>& rootAt, double& level,
                         int& bubbles, int& ratioOk, double& ms) {
        LiquidLevels lv;
        if (!lv.init(g_dev, lvConfig(S))) return false;
        if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, three ? lvLayout3(S.scale) : std::vector<std::vector<LiquidLevels::Rect>>{}); g_dev->endFrame(); }
        const int fine = lv.levelCount() - 1;
        const LiquidLevels::View vf = lv.view(fine);
        ratioOk = 1;
        for (int i = 1; i < lv.levelCount(); ++i)
            if (std::abs(lv.view(i).sim->config().dt * 2.0f - lv.view(lv.view(i).parent).sim->config().dt) > 1e-6f) ratioOk = 0;
        double sumL = 0.0; int nL = 0; double msSum = 0.0; int msN = 0;
        std::vector<float> sf, sr;
        for (double t = 0.0; t < s_t; t += dtFrame) {
            lvFeed(lv, S, t);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
            if (t > 2.0) { msSum += lv.lastMs(); ++msN; }
            if (t > tSample && lv.readSurfaceNow(fine, sf)) {
                const auto& c = vf.sim->config();
                const int kMid = c.nz / 2;
                std::vector<double> r;
                for (int st = 0; st < 5; ++st) { const double xs0 = kLvStations[st];
                    const double xs = xs0 * S.scale;
                    const int i = std::clamp((int)((xs - vf.originSea.x) / vf.dx), 0, c.nx - 1);
                    double e = 0.0; for (int k = kMid - 1; k <= kMid + 1; ++k) e += sf[(size_t)k * c.nx + i];
                    r.push_back(e / 3.0 + vf.y0 - S.rest);
                }
                out.push_back(r);
                for (double e : r) { sumL += e; ++nL; }
                if (three && lv.readSurfaceNow(0, sr)) {   // la raíz en las mismas estaciones (un solo dueño)
                    const LiquidLevels::View v0 = lv.view(0);
                    const auto& c0 = v0.sim->config();
                    std::vector<double> q;
                    for (int st = 0; st < 5; ++st) { const double xs0 = kLvStations[st];
                        const int i0 = (int)(xs0 * S.scale / v0.dx), k0 = (int)(0.5 * S.Lz / v0.dx);
                        q.push_back(sr[(size_t)k0 * c0.nx + i0] + v0.y0 - S.rest);
                    }
                    rootAt.push_back(q);
                }
            }
            if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
        }
        level = nL ? sumL / nL : 0.0;
        ms = msN ? msSum / msN : 0.0;
        std::vector<float> fv; std::vector<uint32_t> ty;
        bubbles = lv.level(fine)->readGrid(fv, ty) ? countFalseBubbles(ty, vf.sim->config()) : -1;
        return true;
    };
    std::vector<std::vector<double>> fine3, root3, rootOnly, dummy;
    double lvl3 = 0, lvl1 = 0, ms3 = 0, ms1 = 0; int bub3 = -1, bub1 = -1, ratio3 = 0, ratio1 = 0;
    const bool ok3 = runLevels(true, fine3, root3, lvl3, bub3, ratio3, ms3);
    const bool ok1 = runLevels(false, rootOnly, dummy, lvl1, bub1, ratio1, ms1);
    // rms de la ola (sin la media de cada uno) de `s` frente a `r`, sumada en las estaciones, relativa a la de `r`.
    auto rmsRel = [&](const std::vector<std::vector<double>>& sv, const std::vector<std::vector<double>>& rv) {
        double d2 = 0.0, r2 = 0.0;
        const size_t n = std::min(sv.size(), rv.size());
        for (int st = 0; st < nSt; ++st) {
            double ms = 0.0, mr = 0.0;
            for (size_t q = 0; q < n; ++q) { ms += sv[q][(size_t)st]; mr += rv[q][(size_t)st]; }
            ms /= std::max<size_t>(n, 1); mr /= std::max<size_t>(n, 1);
            for (size_t q = 0; q < n; ++q) {
                const double d = (sv[q][(size_t)st] - ms) - (rv[q][(size_t)st] - mr), r = rv[q][(size_t)st] - mr;
                d2 += d * d; r2 += r * r;
            }
        }
        return std::sqrt(d2 / std::max(r2, 1e-12));
    };
    const double noise = rmsRel(ref2, ref), r3 = rmsRel(fine3, ref), r1 = rmsRel(rootOnly, ref), own = rmsRel(root3, fine3);
    std::printf("    playa x%.0f (ola %.2f m, T %.1f s, %.0f m): ruido %.1f %% · raiz sola %.1f %% · tres niveles %.1f %% · nivel: referencia %+.4f (2.a %+.4f), tres %+.4f, raiz %+.4f m\n",
                S.scale, S.a, S.T, S.Lx, 100.0 * noise, 100.0 * r1, 100.0 * r3, refLevel, refLevel2, lvl3, lvl1);
    std::printf("    un solo dueño (raiz frente al fino en su interior, sin media) %.0f %% · burbujas en el fino %d · subciclado x2 %s · GPU %.2f ms (raiz sola %.2f)\n",
                100.0 * own, bub3, ratio3 ? "si" : "NO", ms3, ms1);
    CHECK(ok3 && ok1, "los niveles corren");
    CHECK(ok3 && r3 <= r1 + noise, "en el nivel mas fino la ola se parece a la referencia al menos como la raiz sola");
    CHECK(ok3 && r3 <= std::max(2.0 * noise, 0.15), "y se aparta de la referencia como mucho el doble del ruido (min. 15 %)");
    CHECK(ok3 && std::abs(lvl3 - refLevel) <= 0.01 * S.scale, "el nivel medio del fino a +-1 cm (x escala) del de la referencia");
    CHECK(ok3 && own <= 0.25, "un solo dueño: la raiz lleva la ola del fino en su interior (25 %)");
    CHECK(ok3 && bub3 == 0, "sin burbujas en el fino");
    CHECK(ok3 && ratio3 == 1, "cada hijo da 2 pasos por cada uno de su padre");
}

// ── PUNTO 8: UN PARCHE QUE SE MUEVE NO PIERDE EL AGUA QUE LLEVA ─────────────────────────────────────────────────────────────────
// La misma raíz con UN hijo (0,24 m). A los 12 s, con la ola entera, el hijo se mueve 2,88 m (`setLayout` con su rectángulo corrido):
// el nuevo nace SEMBRADO de la raíz (su cota en las partículas, su velocidad con `relaxTo`). Lo que fija:
//   1. al nacer, su superficie es la de la raíz en el mismo sitio (rms de la diferencia ≤ máx(2 cm, 30 % de la ola));
//   2. a los 5 s sigue sin burbujas y con el nivel de la raíz (±1 cm).
void testLiquidLevelsMove() {
    BEGIN("liquido APIC: un parche que se mueve nace con el agua de su padre (cota y velocidad), sin burbujas");
    const LvSetup S(1.0);
    LiquidLevels lv;
    if (!lv.init(g_dev, lvConfig(S))) { CHECK(false, "niveles creados"); return; }
    auto layout = [&](double shift) {
        return std::vector<std::vector<LiquidLevels::Rect>>{ { LiquidLevels::Rect{ 0.0, 0.0, 38.4, 11.52 } },
                                                             { LiquidLevels::Rect{ 6.72 + shift, 2.88, 26.88 + shift, 8.64 } } };
    };
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout(0.0)); g_dev->endFrame(); }
    const double dtFrame = 1.0 / 30.0;
    double t = 0.0;
    for (; t < 12.0; t += dtFrame) {
        lvFeed(lv, S, t);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
        if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
    }
    auto compare = [&](double& rms, double& wave, double& meanDiff) {
        std::vector<float> sc, sr;
        rms = wave = meanDiff = 0.0;
        if (lv.levelCount() < 2 || !lv.readSurfaceNow(1, sc) || !lv.readSurfaceNow(0, sr)) return false;
        const LiquidLevels::View vc = lv.view(1), v0 = lv.view(0);
        const auto& cc = vc.sim->config(); const auto& c0 = v0.sim->config();
        double d2 = 0.0, w2 = 0.0, dm = 0.0; int n = 0;
        for (int k = 6; k < cc.nz - 6; ++k) for (int i = 6; i < cc.nx - 6; ++i) {
            const double xs = vc.originSea.x + (i + 0.5) * vc.dx, zs = vc.originSea.y + (k + 0.5) * vc.dx;
            if (S.bedAt(xs) > S.rest - 0.1) continue;   // la orilla, fuera
            const int i0 = std::clamp((int)(xs / v0.dx), 0, c0.nx - 1), k0 = std::clamp((int)(zs / v0.dx), 0, c0.nz - 1);
            const double ec = sc[(size_t)k * cc.nx + i] + vc.y0, e0 = sr[(size_t)k0 * c0.nx + i0] + v0.y0;
            d2 += (ec - e0) * (ec - e0); w2 += (e0 - S.rest) * (e0 - S.rest); dm += ec - e0; ++n;
        }
        if (!n) return false;
        rms = std::sqrt(d2 / n); wave = std::sqrt(w2 / n); meanDiff = dm / n;
        return true;
    };
    std::vector<float> s0; lv.readSurfaceNow(0, s0);   // que la siembra lea la raíz de AHORA
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout(2.88)); g_dev->endFrame(); }
    lvFeed(lv, S, t);
    if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
    t += dtFrame;
    double rms0 = 0, wave0 = 0, md0 = 0;
    const bool c0ok = compare(rms0, wave0, md0);
    static const bool s_trace = std::getenv("MOVE_TRACE") != nullptr;   // diagnóstico: cómo evoluciona tras nacer
    double nextTrace = t + 0.25;
    for (double t1 = t + 5.0; t < t1; t += dtFrame) {
        if (s_trace && t >= nextTrace && t < t1 - 3.0) {
            double r = 0, w = 0, m = 0; compare(r, w, m);
            std::printf("      +%.2f s: rms %.3f m (ola %.3f) nivel %+.4f m\n", t - (t1 - 5.0), r, w, m);
            nextTrace += 0.25;
        }
        lvFeed(lv, S, t);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
        if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
    }
    double rms1 = 0, wave1 = 0, md1 = 0;
    const bool c1ok = compare(rms1, wave1, md1);
    std::vector<float> fv; std::vector<uint32_t> ty;
    const int bub = lv.levelCount() > 1 && lv.level(1)->readGrid(fv, ty) ? countFalseBubbles(ty, lv.view(1).sim->config()) : -1;
    std::printf("    al nacer movido: rms frente a la raiz %.3f m (ola %.3f m) · a los 5 s: rms %.3f m, nivel %+.4f m · burbujas %d\n",
                rms0, wave0, rms1, md1, bub);
    CHECK(c0ok && rms0 <= std::max(0.02, 0.3 * wave0), "al nacer movido, su superficie es la de su padre");
    CHECK(c1ok && std::abs(md1) <= 0.01, "a los 5 s, con el nivel de su padre (1 cm)");
    CHECK(bub == 0, "sin burbujas");
}

// ── LA GENERACIÓN DE LA OLA EN EL BORDE (20-11, tras `LiquidLevels3`: la raíz de 0,48 m se apartaba un 89 % de la referencia fina
// INCLUSO donde resolvía la ola, porque las dos generaban olas distintas con la misma banda). Banco limpio: fondo PLANO (4,56 m), ola
// lineal PROGRESIVA analítica (a 0,3 m, T 6,9 s) forzada por las columnas en los DOS extremos (el de salida, coherente con la que sale:
// no refleja), y en las estaciones de en medio la componente a ω de la cota (ajuste a cos + sen, de 30 a 60 s) frente a la analítica:
// AMPLITUD y FASE. Celdas de 0,48 / 0,24 / 0,12 m. Lo que fija: con cualquier celda que resuelva la ola, la amplitud a ±10 % y la fase a
// ±15° de la analítica. Diagnóstico: `WM_BAND` (m; de serie 4 celdas), `WM_DX` (solo esa celda).
void testApicFluidWaveMaker() {
    BEGIN("liquido APIC: el borde GENERA la ola que le dan (fondo plano, ola progresiva analitica) con celdas de 0,48 / 0,24 / 0,12 m");
    const double h = 4.56, a = 0.3, T = 6.93, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T;
    double k = om * om / g; for (int it = 0; it < 60; ++it) k = om * om / (g * std::tanh(k * h));
    // THE 2λ BAND: a 4-cell one RADIATES what does not match the analytic solution (standing R ≈ 0.3); 2λ
    // absorbs it. Tank: both bands and 60 m between them. `WM_L` (m) and `WM_BAND` (m) to measure others.
    const double lambdaW = 2.0 * kPi / k;
    static const double s_L = std::getenv("WM_L") ? std::atof(std::getenv("WM_L")) : -1.0;
    static const double s_band = std::getenv("WM_BAND") ? std::atof(std::getenv("WM_BAND")) : -1.0;
    static const double s_dx = std::getenv("WM_DX") ? std::atof(std::getenv("WM_DX")) : -1.0;
    for (double dx : { 0.48, 0.24, 0.12 }) {
        if (s_dx > 0.0 && std::abs(dx - s_dx) > 1e-6) continue;
        ApicFluid::Config c;
        const double bandW = s_band > 0.0 ? s_band : 2.0 * lambdaW;
        const double L = s_L > 0.0 ? s_L : 2.0 * bandW + 60.0;
        c.nx = (int)std::lround(L / dx); c.ny = (int)std::ceil((h + 4.0 * a + 0.5) / dx); c.nz = std::max(4, (int)std::lround(0.96 / dx));
        c.dx = (float)dx; c.periodicZ = true; c.dt = (float)std::min(1.0 / 60.0, LiquidLevels::allowedDt(dx, g, 3.0));
        c.pressureIters = 4; c.pressureMgCycles = 3; c.fillLevel = (float)h; c.resampleConserve = true;
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); continue; }
        const double band = bandW;
        // Las estaciones, fuera de la banda de entrada (a 10, 20, 30 y 40 m de ella; con banda estrecha, en 40-70 m como siempre).
        const double st0 = std::max(30.0, band);
        const double stations[] = { st0 + 10.0, st0 + 20.0, st0 + 30.0, st0 + 40.0 };
        f.setInflowColumns((float)band);
        ApicFluid::LevelLoop loop;
        std::vector<float> eta((size_t)c.nx * c.nz), surf; std::vector<glm::vec3> vel(eta.size());
        // Ajuste por estación: Σ η·cos(ωt), Σ η·sin(ωt), y lo mismo de la analítica.
        double sc[4] = {}, ss[4] = {}, n = 0; double t = 0.0;
        // La horizontal que va a las columnas: la MEDIA de la columna (caudal / h = aω/(kh)), porque las columnas la ponen igual en toda
        // la vertical. Con la de SUPERFICIE (aω/tanh kh, lo que se pasaba) el borde metía kh/tanh(kh) de más (×1,16 con kh 0,69): la ola
        // salía ~15 % más alta y rebotaba (estacionaria con R ≈ 0,35 a todas las celdas, 20-11). `WM_USURF=1`: la de antes (A/B).
        static const bool s_usurf = std::getenv("WM_USURF") != nullptr;
        const double uAmp = s_usurf ? a * om / std::tanh(k * h) : a * om / (k * h);
        while (t < 60.0) {
            const double ramp = std::min(1.0, t / (2.0 * T));
            for (int kk = 0; kk < c.nz; ++kk) for (int i = 0; i < c.nx; ++i) {
                const double x = (i + 0.5) * dx, ph = om * t - k * x;
                eta[(size_t)kk * c.nx + i] = (float)(h + ramp * a * std::sin(ph));
                // (u media de la columna, VERTICAL EN LA SUPERFICIE = ∂η/∂t, w): con la vertical a 0 la banda frenaba lo que levanta la ola.
                vel[(size_t)kk * c.nx + i] = glm::vec3((float)(ramp * uAmp * std::sin(ph)), (float)(ramp * a * om * std::cos(ph)), 0.0f);
            }
            f.updateInflowColumns(eta, vel);
            if (f.readSurface(surf)) {
                double m = 0.0; for (float e : surf) m += e; m /= (double)surf.size();
                loop.drive(f, m - h, c.dt);
                if (t > 30.0) {
                    for (int st = 0; st < 4; ++st) {
                        const double e = columnMean(surf, c.nx, c.nz, (int)(stations[st] / dx)) - h;
                        sc[st] += e * std::cos(om * t); ss[st] += e * std::sin(om * t);
                    }
                    n += 1.0;
                }
            }
            if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); }
            t += c.dt;
            if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
        }
        double worstA = 0.0, worstP = 0.0;
        std::printf("    celda %.2f m (banda %.2f m = %.0f celdas, dt %.4f s):", dx, band, band / dx, c.dt);
        for (int st = 0; st < 4; ++st) {
            // η = A·sin(ωt − kx + φ) → componentes: η·cos ωt → (A/2)·sin(φ − kx), η·sin ωt → (A/2)·cos(φ − kx).
            const double A = 2.0 * std::hypot(sc[st], ss[st]) / std::max(n, 1.0);
            const double ph = std::atan2(sc[st], ss[st]) + k * stations[st];   // φ medido (0 = la analítica)
            const double phDeg = std::remainder(ph, 2.0 * kPi) * 180.0 / kPi;
            worstA = std::max(worstA, std::abs(A / a - 1.0)); worstP = std::max(worstP, std::abs(phDeg));
            std::printf(" x%.0f %.0f%%/%+.0f°", stations[st], 100.0 * A / a, phDeg);
        }
        std::printf("\n");
        CHECK(worstA <= 0.10, "la amplitud generada, a +-10 % de la analitica");
        CHECK(worstP <= 15.0, "y su fase, a +-15 grados");
    }
}

// ── EL COSTE DE LOS NIVELES (21-11, Andoni: "hay que reducir el 150 ms a 5 ms max") ───────────────────────────────────────────
// La disposición de `LiquidLevels3` (playa ×3: raíz 0,48 m de 115 × 11,5 m, 0,24 m dentro, 0,12 m de 76 × 3,4 m dentro de éste), con
// la ola entrando, 12 s de mar (8 para entrar y 4 medidos). Frame del juego (1/60 s). Lo que imprime: ms de GPU por frame y por NIVEL
// (tramos `liquido.L*`), celdas de cada uno y pasos por frame. Lo que fija: el total ≤ 5 ms por frame (el presupuesto del agua en High).
// Diagnóstico: `LVC_TALL=<banda>` (celdas altas en los niveles; de serie, lo que diga `lvConfig`), `LVC_T` (s).
void testLiquidLevelsCost() {
    BEGIN("liquido APIC: coste de tres niveles anidados por frame del juego (1/60 s) — presupuesto 5 ms");
    static const double s_t = std::getenv("LVC_T") ? std::atof(std::getenv("LVC_T")) : 12.0;
    const LvSetup S(3.0);
    LiquidLevels::Config cfg = lvConfig(S);
    if (const char* e = std::getenv("LVC_TALL")) cfg.tallBand = std::atoi(e);
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, lvLayout3(S.scale)); g_dev->endFrame(); }
    // `LVC_FRAME` (s, diagnóstico): otro frame (p. ej. el paso de la raíz, para que todos los frames tengan trabajo).
    static const double s_frame = std::getenv("LVC_FRAME") ? std::atof(std::getenv("LVC_FRAME")) : 1.0 / 60.0;
    const double dtFrame = s_frame;
    double msLevel[8] = {}, msTotal = 0.0, msMax = 0.0; int frames = 0;
    std::map<std::string, double> passMs;
    uint64_t lastScopeFrame = g_dev->gpuScopesFrame();
    for (double t = 0.0; t < s_t; t += dtFrame) {
        lvFeed(lv, S, t);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
        if (t > s_t - 4.0) {
            const char* names[8] = { "liquido.L0", "liquido.L1", "liquido.L2", "liquido.L3", "liquido.L4", "liquido.L5", "liquido.L6", "liquido.L7" };
            // Cada frame MEDIDO una sola vez (`gpuScopesFrame`): los pasos van a ráfagas y la lista se queda en los frames vacíos.
            if (g_dev->gpuScopesFrame() != lastScopeFrame) {
                lastScopeFrame = g_dev->gpuScopesFrame();
                double fr = 0.0;
                for (const auto& sc : g_dev->gpuScopes())
                    for (int l = 0; l < 8; ++l) if (sc.name == names[l]) { msLevel[l] += sc.ms; fr += sc.ms; }
                msTotal += fr; msMax = std::max(msMax, fr);
                for (const auto& sc : g_dev->gpuScopes()) passMs[sc.name] += sc.ms;   // (con `APIC_PASS_SCOPES=1`, cada pase)
            }
            ++frames;
        }
        if (((int)(t * 60.0)) % 60 == 0) pumpWindowEvents();
    }
    const double total = frames ? msTotal / frames : 0.0;
    {   // los tramos (por FASE `apic.*` de serie; con `APIC_PASS_SCOPES=1` por pase, pero ⚠️ con 3 niveles desbordan las 256 marcas)
        std::vector<std::pair<double, std::string>> v;
        for (const auto& kv : passMs) v.push_back({ kv.second / std::max(frames, 1), kv.first });
        std::sort(v.rbegin(), v.rend());
        std::printf("    tramos por frame:");
        for (size_t q = 0; q < std::min<size_t>(v.size(), 18); ++q) std::printf(" %s %.2f ·", v[q].second.c_str(), v[q].first);
        std::printf("\n");
    }
    std::printf("    total %.2f ms por frame (1/60 s), el peor frame %.2f ms · ", total, msMax);
    for (int i = 0; i < lv.levelCount(); ++i) {
        const LiquidLevels::View v = lv.view(i);
        const auto& c = v.sim->config();
        const double stepsPerFrame = dtFrame / c.dt;
        std::printf("nivel %d (%.2f m, %d x %d x %d = %ld celdas, %.2f pasos/frame, banda alta %d): %.2f ms · ", v.depth, v.dx, c.nx, c.ny, c.nz,
                    (long)c.nx * c.ny * c.nz, stepsPerFrame, c.tallCellBand, frames ? msLevel[v.depth] / frames : 0.0);
    }
    std::printf("\n");
    for (int i = 0; i < lv.levelCount(); ++i) {   // partículas vivas frente a huecos (lo que recorren los pases por partícula)
        std::vector<ApicFluid::ParticleState> ps;
        if (lv.level(i)->readParticles(ps)) {
            size_t alive = 0; for (const auto& q : ps) if (q.m > 0.0f) ++alive;
            std::printf("    nivel %d: %zu particulas vivas de %d huecos (%.0f %%)\n", i, alive, lv.level(i)->particleCount(),
                        100.0 * alive / std::max(1, lv.level(i)->particleCount()));
        }
    }
    CHECK(total > 0.0, "se midio");
    CHECK(total <= 5.0, "tres niveles en 5 ms por frame (media)");
    CHECK(msMax <= 7.5, "y sin picos: el peor frame <= 1,5 x el presupuesto");
}

// ── THE BUDGET DECIDES THE LAYOUT (5 ms max) ───────────────────────────────────────────────────
// The ×3 beach with what physics asks (12 cm at the surf: x 70-95 m; 24 cm on the run-up: x 40-95 m)
// and the budget loop: each second `LiquidLevels::plan` with `cellBudget`. 16 s, last 6 measured: mean
// ≤ 5 ms, worst frame ≤ 7.5 ms, and a fine level exists.
// EACH LEVEL'S HANDLES AFTER A LAYOUT CHANGE: one stays, one goes, one is born SMALLER (recycles ids),
// several rounds — a reused level must not have its buffers destroyed with the old one. Notes: docs/history/2026-11-28-apic-fluid-test-notes.md
void testLiquidLevelsRelayout() {
    BEGIN("liquido APIC: cambiar la disposicion de los niveles no comparte ni pierde los buffers de lectura de ninguno");
    const LvSetup S(1.0);
    LiquidLevels lv;
    if (!lv.init(g_dev, lvConfig(S))) { CHECK(false, "niveles creados"); return; }
    using R = LiquidLevels::Rect;
    const R root{ 0.0, 0.0, 38.4, 11.52 }, keep{ 2.88, 2.88, 12.48, 8.64 }, gone{ 19.2, 2.88, 28.8, 8.64 }, born{ 15.36, 3.84, 19.2, 7.68 };
    const std::vector<std::vector<R>> A{ { root }, { keep, gone } }, B{ { root }, { keep, born } };
    const double dtFrame = 1.0 / 30.0;
    double t = 0.0;
    auto run = [&](double secs) {
        for (const double t1 = t + secs; t < t1; t += dtFrame) {
            lvFeed(lv, S, t);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
            if (((int)(t * 30.0)) % 30 == 0) pumpWindowEvents();
        }
    };
    auto findLevel = [&](const R& r) {
        for (int i = 1; i < lv.levelCount(); ++i) {
            const R q = lv.view(i).rect;
            if (std::abs(q.x0 - r.x0) < 1e-3 && std::abs(q.z0 - r.z0) < 1e-3) return i;
        }
        return -1;
    };
    bool distinct = true, kept = true, sizes = true, finite = true, counts = true, alive = true;
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, A); g_dev->endFrame(); }
    run(1.0);
    for (int cycle = 0; cycle < 6; ++cycle) {
        const int ik = findLevel(keep);
        const auto before = lv.readbackIds();
        const std::pair<uint32_t, uint32_t> keepIds = ik >= 0 ? before[(size_t)ik] : std::pair<uint32_t, uint32_t>{ 0, 0 };
        const auto& L = (cycle % 2 == 0) ? B : A;
        if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, L); g_dev->endFrame(); }
        run(1.0);
        if (lv.levelCount() != 3) counts = false;
        const auto ids = lv.readbackIds();
        std::vector<uint32_t> all;
        for (const auto& p : ids) { if (p.first) all.push_back(p.first); if (p.second) all.push_back(p.second); }
        // Vivos: un buffer de lectura destruido deja su hueco sin mapear (aunque nadie haya reciclado aún el id).
        for (uint32_t id : all) { BufferHandle h; h.id = id; if (!g_dev->mappedData(h)) alive = false; }
        std::sort(all.begin(), all.end());
        if (std::adjacent_find(all.begin(), all.end()) != all.end() || all.size() != 2 * ids.size()) distinct = false;
        const int ik2 = findLevel(keep);
        if (ik < 0 || ik2 < 0 || ids[(size_t)ik2] != keepIds) kept = false;
        for (int i = 0; i < lv.levelCount(); ++i) {
            const LiquidLevels::View v = lv.view(i);
            const auto& c = v.sim->config();
            if (!v.surface || v.surface->size() != (size_t)c.nx * c.nz) { sizes = false; continue; }
            for (float e : *v.surface) if (!std::isfinite(e) || std::abs(e + v.y0 - S.rest) > 2.0) { finite = false; break; }
        }
        std::printf("    vuelta %d: %d niveles, ids lectura:", cycle, lv.levelCount());
        for (const auto& p : ids) std::printf(" (%u,%u)", p.first, p.second);
        std::printf("\n");
    }
    CHECK(counts, "cada disposicion queda con la raiz y sus dos parches");
    CHECK(distinct, "ningun buffer de lectura compartido entre dos niveles");
    CHECK(kept, "el parche que sigue conserva sus buffers de lectura");
    CHECK(alive, "y siguen VIVOS (mapeados): nadie los destruyo al cambiar la disposicion");
    CHECK(sizes, "cada superficie leida tiene el tamano de su nivel");
    CHECK(finite, "y valores sanos (cota dentro de 2 m del reposo)");
}

void testLiquidLevelsBudget() {
    BEGIN("liquido APIC: el presupuesto decide la disposicion de los niveles — 5 ms por frame, sin picos, con nivel fino en la rompiente");
    const LvSetup S(3.0);
    LiquidLevels lv;
    if (!lv.init(g_dev, lvConfig(S))) { CHECK(false, "niveles creados"); return; }
    const double dtFrame = 1.0 / 60.0, Lx = S.Lx, zc = 0.5 * S.Lz;
    std::vector<LiquidLevels::Need> needs;
    for (double x = 72.0; x <= 93.0; x += 6.0) needs.push_back({ glm::dvec2(x, zc), 3.0, 0.12, 3 });   // la rompiente
    for (double x = 42.0; x <= 93.0; x += 12.0) needs.push_back({ glm::dvec2(x, zc), 4.0, 0.24, 1 });  // la subida
    const LiquidLevels::Rect root{ 0.0, 0.0, Lx, S.Lz };
    double msTotal = 0.0, msMax = 0.0; int frames = 0; uint64_t lastScope = g_dev->gpuScopesFrame();
    double lastPlan = -1e9; long cellsFine = 0;
    for (double t = 0.0; t < 16.0; t += dtFrame) {
        if (t - lastPlan >= 1.0) {
            const auto rects = LiquidLevels::plan(needs, root, 0.48, 3, 4, 32, lv.cellBudget(dtFrame));
            static const bool s_trace = std::getenv("LVB_TRACE") != nullptr;   // diagnóstico: lo que pide el plan frente al presupuesto
            if (s_trace) {
                const auto full = LiquidLevels::plan(needs, root, 0.48, 3, 4, 32, 1L << 50);   // sin presupuesto: lo que pediría
                auto cellsOf = [](const std::vector<std::vector<LiquidLevels::Rect>>& rs) {
                    long c = 0;
                    for (size_t L = 0; L < rs.size(); ++L) for (const auto& r : rs[L]) {
                        const double d = 0.48 / std::pow(2.0, (double)L);
                        c += std::lround(r.w() / d) * std::lround(r.h() / d) * 32L * (1L << L);
                    }
                    return c;
                };
                std::printf("      t %.0f s: presupuesto %ld celdas-paso (escala %.2f) · plan %ld en %zu niveles · sin presupuesto %ld en %zu niveles\n", t,
                            lv.cellBudget(dtFrame), lv.budgetScale(), cellsOf(rects), rects.size(), cellsOf(full), full.size());
            }
            if (Context* x = g_dev->beginFrame()) { lv.replan(x, needs, dtFrame); g_dev->endFrame(); }
            lastPlan = t;
        }
        lvFeed(lv, S, t);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, dtFrame); g_dev->endFrame(); }
        if (t > 10.0) {
            if (g_dev->gpuScopesFrame() != lastScope) {
                lastScope = g_dev->gpuScopesFrame();
                double fr = 0.0;
                for (const auto& sc : g_dev->gpuScopes()) if (sc.name.rfind("liquido.L", 0) == 0) fr += sc.ms;
                msTotal += fr; msMax = std::max(msMax, fr);
                static const bool s_trace2 = std::getenv("LVB_TRACE") != nullptr;
                if (s_trace2 && fr > 7.5) {
                    std::printf("      pico t %.3f s: %.2f ms ·", t, fr);
                    for (const auto& sc : g_dev->gpuScopes()) if (sc.ms > 0.3) std::printf(" %s %.2f", sc.name.c_str(), sc.ms);
                    std::printf("\n");
                }
            }
            ++frames;
        }
        if (((int)(t * 60.0)) % 60 == 0) pumpWindowEvents();
    }
    std::printf("    media %.2f ms por frame, el peor %.2f ms · escala del presupuesto %.2f · niveles %d:", frames ? msTotal / frames : 0.0, msMax,
                lv.budgetScale(), lv.levelCount());
    for (int i = 0; i < lv.levelCount(); ++i) {
        const LiquidLevels::View v = lv.view(i);
        const auto& c = v.sim->config();
        if (v.depth == 2) cellsFine += (long)c.nx * c.nz;
        std::printf(" [%d: %.2f m, %.1f x %.1f m]", v.depth, v.dx, v.rect.w(), v.rect.h());
    }
    std::printf("\n");
    // Con un 3 % de ruido de medida (21-11, aceptado por el usuario: 5,02-5,06 de media y 7,49-7,52 el peor con histéresis).
    CHECK(frames > 0 && msTotal / frames <= 5.0 * 1.03, "la media, dentro de 5 ms por frame (+3 % de ruido)");
    CHECK(msMax <= 7.5 * 1.03, "y sin picos (el peor frame <= 7,5 ms, +3 % de ruido)");
    CHECK(cellsFine > 0, "con nivel fino (12 cm) en la rompiente");
}

// ── LA FORMA INTEGRADA (21-11; opción C de Andoni: un nivel es entero 3D o entero integrado, `ApicFluid::Config::integratedOnly`) ──
// (La mezcla por columna dentro de un nivel se probó y se quitó: la frontera 3D ↔ integrada no aguantó. Sus tests se fueron con ella.)
namespace {
/// El agua de un nivel integrado (m³): h · dx² por columna; y sus columnas integradas.
struct IntVolume { double vol = 0.0; int colsInt = 0; };
IntVolume intVolume(ApicFluid& f) {
    IntVolume r;
    const auto& c = f.config();
    const int N = c.nx * c.nz;
    std::vector<float> s;
    if (!f.readSurface(s, ApicFluid::kSurfParts)) return r;
    for (int q = 0; q < N; ++q) {
        if (s[(size_t)ApicFluid::kPartForm * N + q] <= 0.5f) continue;
        ++r.colsInt;
        r.vol += std::max((double)s[(size_t)q] - (double)c.bed[(size_t)q], 0.0) * c.dx * c.dx;
    }
    return r;
}
void stepFrames(ApicFluid& f, int steps) {
    for (int s = 0; s < steps; ++s) {
        if (Context* x = g_dev->beginFrame()) { f.step(x, 1); g_dev->endFrame(); }
        if (s % 60 == 0) pumpWindowEvents();
    }
}
} // namespace

// EL MAR SOMERO CON CELDAS DE 120 m (lo que el juego no pintaba, 21-11: 13,4 m de agua en celdas de 122,88 m = 0,1 celda, sin superficie, el
// jugador se hundía). Cuenca cerrada de 3,84 km, nivel integrado, con una joroba gaussiana de 0,5 m: la cota leída es la del agua (no el
// lecho), el campo dibujado cruza 0,5 en la cota (±¼ de celda, antes de que el dibujo la ajuste), el agua se conserva y la joroba llega a
// 1,2 km a √(g·h) (±20 %).
void testApicFluidFormsShallowCoarse() {
    BEGIN("liquido integrado: mar de 13,4 m con celdas de 120 m — se ve, se nada y la ola va a sqrt(g h)");
    ApicFluid::Config c;
    c.nx = 32; c.ny = 8; c.nz = 32; c.dx = 120.0f; c.dt = 1.0f;
    c.pressureIters = 4; c.pressureMgCycles = 3;
    const float bed = 100.0f, rest = 113.4f, A = 0.5f, sigma = 300.0f;
    c.bed.assign((size_t)c.nx * c.nz, bed);
    c.fill.assign(c.bed.size(), rest);
    const float cx = 0.5f * c.nx * c.dx, cz = 0.5f * c.nz * c.dx;
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
        const float x = (i + 0.5f) * c.dx - cx, z = (k + 0.5f) * c.dx - cz;
        c.fill[(size_t)k * c.nx + i] = rest + A * std::exp(-(x * x + z * z) / (2.0f * sigma * sigma));
    }
    c.integratedOnly = true;
    ApicFluid f;
    const bool made = f.init(g_dev, c);
    CHECK(made, "creado aunque ninguna columna tenga una celda de agua");
    if (!made) return;
    const IntVolume v0 = intVolume(f);
    std::vector<float> surf;
    f.readSurface(surf);
    const int ic = c.nx / 2, kc = c.nz / 2;
    const float eta0 = surf.empty() ? 0.0f : surf[(size_t)kc * c.nx + ic];
    std::vector<float> field;
    f.readField(field);
    const glm::ivec3 fd = f.fieldDims();
    double isoY = -1.0;
    for (int j = 0; j + 1 < fd.y && !field.empty(); ++j) {
        const float a0 = field[((size_t)kc * fd.y + j) * fd.x + ic], a1 = field[((size_t)kc * fd.y + j + 1) * fd.x + ic];
        if (a0 >= 0.5f && a1 < 0.5f) { isoY = (j + (a0 - 0.5f) / (a0 - a1)) * c.dx; break; }
    }
    std::printf("    %d columnas integradas de %d · cota del centro %.3f m (el agua %.3f, el lecho %.1f) · el campo cruza 0,5 a %.1f m\n",
                v0.colsInt, c.nx * c.nz, eta0, c.fill[(size_t)kc * c.nx + ic], bed, isoY);
    CHECK(v0.colsInt == c.nx * c.nz, "todas integradas");
    CHECK(std::abs(eta0 - c.fill[(size_t)kc * c.nx + ic]) < 0.01f, "la cota leida es la del agua (lo que se nada), no el lecho");
    CHECK(isoY > 0.0 && std::abs(isoY - rest) <= 0.25 * c.dx, "hay superficie dibujada, en la cota (+-1/4 de celda)");
    const double cw = std::sqrt(9.81 * (rest - bed)), r = 1200.0;
    const int is = ic + (int)std::lround(r / c.dx);
    double best = -1e9, tBest = 0.0;
    for (int s = 1; s <= 200; ++s) {
        stepFrames(f, 1);
        if (f.readSurface(surf)) {
            const double e = surf[(size_t)kc * c.nx + is] - rest;
            if (e > best) { best = e; tBest = s * (double)c.dt; }
        }
    }
    const IntVolume v1 = intVolume(f);
    std::printf("    máximo en x+%.0f m a los %.0f s (r/sqrt(gh) = %.0f s), %.3f m · agua %.6e -> %.6e m3\n", r, tBest, r / cw, best, v0.vol, v1.vol);
    CHECK(std::abs(tBest / (r / cw) - 1.0) <= 0.2, "la joroba llega a sqrt(g h) (20 %)");
    CHECK(std::abs(v1.vol / v0.vol - 1.0) <= 1e-4, "el agua se conserva (1e-4)");
}

// THE INTEGRATED FORM IS STABLE with deep water for the cell: periodic 12 × 12 m tile, 2 m depth in 0.25 m
// cells (h = 8 cells), integrated level with ±3 cm noise per column and a current: the maximum deviation
// does not grow in 20 s and water is conserved.
void testApicFluidFormsIntegratedStable() {
    BEGIN("liquido integrado: estable (h = 8 celdas, ruido de 3 cm, corriente, 20 s) y conserva el agua");
    ApicFluid::Config c;
    c.nx = 48; c.ny = 12; c.nz = 48; c.dx = 0.25f; c.periodicX = true; c.periodicZ = true; c.dt = 1.0f / 60.0f;
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    c.fill.assign(c.bed.size(), 2.0f);
    uint32_t h = 777u;
    for (float& f : c.fill) { h = h * 1664525u + 1013904223u; f += 0.03f * ((float)(h >> 8) / 8388608.0f - 1.0f); }
    c.integratedOnly = true;
    ApicFluid f;
    if (!f.init(g_dev, c)) { CHECK(false, "azulejo creado"); return; }
    f.setBodyAccel(glm::vec3(0.3f, 0.0f, 0.0f));
    auto dev = [&](double& mean) {
        std::vector<float> s; if (!f.readSurface(s)) return -1.0;
        mean = 0.0; for (float e : s) mean += e; mean /= (double)s.size();
        double m = 0.0; for (float e : s) m = std::max(m, std::abs((double)e - mean)); return m;
    };
    double mean0 = 0.0; const double d0 = dev(mean0);
    double worst = d0, mean = 0.0, dEnd = 0.0;
    for (int sec = 1; sec <= 20; ++sec) {
        stepFrames(f, 60);
        if (sec == 1) f.setBodyAccel(glm::vec3(0.0f));
        dEnd = dev(mean); worst = std::max(worst, dEnd);
        if (sec % 5 == 0) std::printf("    t %2d s: desviación máx %.4f m, media %.5f m\n", sec, dEnd, mean);
    }
    std::printf("    al principio %.4f m (media %.5f) · peor %.4f · al final %.4f\n", d0, mean0, worst, dEnd);
    CHECK(worst <= 1.5 * d0 && std::isfinite(worst), "la desviación no crece (<= 1,5 x la inicial)");
    CHECK(std::abs(mean - mean0) < 1e-3, "el agua se conserva (media +-1 mm)");
}

// THE INTEGRATED FORM'S WAVE, ALONE: a periodic tank of ONE wavelength (λ 16 m, 0.5 m cells = 32 per λ),
// flat bottom, linear STANDING wave (a = 1% of h) at kh 0.5, 1 and 2. Expected: Airy's period
// (ω² = g·k·tanh kh; one-layer non-hydrostatic — Stelling and Zijlema 2003 — gives it to ±3% up to kh ~1
// and ±8% at kh 2) and amplitude after 8 periods ≥ 90%. A/B `APIC_INT_NH=0`: hydrostatic.
void testApicFluidIntegratedStanding() {
    BEGIN("liquido integrado: onda estacionaria en tanque periodico (kh 0,5 / 1 / 2) — periodo de Airy y sin perder amplitud");
    // Diagnóstico (22-11, lo que tiene la raíz de `LiquidLevelsSlope` y no este tanque): `LVIS_LAM` λ (m), `LVIS_DX` celda, `LVIS_DT` paso,
    // `LVIS_A` amplitud (fracción de h), `LVIS_KH` un solo kh.
    auto envD = [](const char* n, double d) { const char* e = std::getenv(n); return e ? std::atof(e) : d; };
    const double lam = envD("LVIS_LAM", 16.0), g = 9.81, kPi = 3.141592653589793, k = 2.0 * kPi / lam;
    const double khOnly = envD("LVIS_KH", 0.0);
    std::vector<double> khs = khOnly > 0.0 ? std::vector<double>{ khOnly } : std::vector<double>{ 0.5, 1.0, 2.0 };
    for (double kh : khs) {
        const double h = kh / k, a = envD("LVIS_A", 0.01) * h, om = std::sqrt(g * k * std::tanh(kh)), T = 2.0 * kPi / om;
        ApicFluid::Config c;
        c.dx = (float)envD("LVIS_DX", 0.5); c.nx = (int)std::lround(lam / c.dx); c.nz = 4; c.ny = 8; c.periodicX = true; c.periodicZ = true;
        c.dt = (float)envD("LVIS_DT", std::min(1.0 / 60.0, 0.4 * c.dx / std::sqrt(g * h)));
        c.bed.assign((size_t)c.nx * c.nz, 0.0f);
        c.fill.assign(c.bed.size(), 0.0f);
        for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < c.nx; ++i) c.fill[(size_t)kz * c.nx + i] = (float)(h + a * std::cos(k * (i + 0.5) * c.dx));
        c.integratedOnly = true;
        ApicFluid f;
        if (!f.init(g_dev, c)) { CHECK(false, "tanque creado"); return; }
        const int steps = (int)std::ceil(8.0 * T / c.dt);
        std::vector<double> e0; e0.reserve((size_t)steps);
        std::vector<float> s;
        for (int st = 0; st < steps; ++st) {
            stepFrames(f, 1);
            if (!f.readSurface(s)) { CHECK(false, "superficie leída"); return; }
            e0.push_back((double)s[0] - h);   // la columna 0 (vientre en x = dx/2)
        }
        // Periodo por los cruces de subida; amplitud: el máximo de |η| en el primer y en el último periodo.
        std::vector<double> ups;
        for (size_t q = 1; q < e0.size(); ++q) if (e0[q - 1] < 0.0 && e0[q] >= 0.0) ups.push_back((double)q - e0[q] / (e0[q] - e0[q - 1]));
        const double Tm = ups.size() >= 2 ? (ups.back() - ups.front()) / (ups.size() - 1) * c.dt : 0.0;
        const int per = (int)std::lround(T / c.dt);
        double aFirst = 0.0, aLast = 0.0;
        for (int q = 0; q < per && q < (int)e0.size(); ++q) aFirst = std::max(aFirst, std::abs(e0[(size_t)q]));
        for (int q = std::max(0, (int)e0.size() - per); q < (int)e0.size(); ++q) aLast = std::max(aLast, std::abs(e0[(size_t)q]));
        const double keep = aLast / std::max(aFirst, 1e-9), perStep = std::pow(keep, 1.0 / 7.0);
        std::printf("    kh %.1f (h %.2f m, dt %.4f s): periodo %.3f s (Airy %.3f, %+.1f %%) · amplitud %.4f -> %.4f m tras 8 periodos (%.0f %%, %.1f %% por periodo)\n",
                    kh, h, c.dt, Tm, T, 100.0 * (Tm / T - 1.0), aFirst, aLast, 100.0 * keep, 100.0 * (1.0 - perStep));
        CHECK(std::abs(Tm / T - 1.0) <= (kh <= 1.0 ? 0.03 : 0.08), (std::string("kh ") + std::to_string(kh).substr(0, 3) + ": el periodo de Airy").c_str());
        CHECK(keep >= 0.90, (std::string("kh ") + std::to_string(kh).substr(0, 3) + ": la amplitud tras 8 periodos >= 90 %").c_str());
    }
}

// ── LA OPCIÓN C (21-11, Andoni): UN NIVEL ES ENTERO 3D O ENTERO INTEGRADO ───────────────────────────────────────────────────────────
// Canal de fondo plano (2 m) con la raíz ENTERA INTEGRADA (celdas de 1 m: 2 celdas de fondo, el 3D no la resolvería) y un hijo 3D de 0,25 m
// en medio (25 m). La ola lineal (a 10 cm, T 4 s, λ ≈ 16,5 m = 16 celdas de la raíz) entra por el borde de la raíz (estado del mar, banda de
// 2λ), cruza al hijo 3D (alimentado por las caras de la raíz, que llevan el perfil de la columna) y sigue por la raíz (con el retorno del
// hijo en el solape). Estaciones en el hijo y detrás de él: amplitud ±15 % y fase ±25° de la analítica; el nivel medio de los dos ±1 cm.
void testLiquidLevelsIntegratedRoot() {
    BEGIN("liquido opcion C: raiz integrada + hijo 3D — la ola entra, cruza el 3D y sigue (amplitud 15 %, fase 25 grados)");
    // a 10 cm = 0,4 celdas del hijo (con 5 cm, 0,2 celdas, el 3D perdía su 17 %: la ola sub-celda, no la frontera; el criterio no pondría ahí
    // un hijo 3D). Sigue lineal (ka 0,04).
    static const double s_a = std::getenv("LVIR_A") ? std::atof(std::getenv("LVIR_A")) : 0.10;   // diagnóstico: otra amplitud (0 = calma)
    const double h = 2.0, a = s_a, T = 4.0, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T;
    double k = om * om / g; for (int it = 0; it < 60; ++it) k = om * om / (g * std::tanh(k * h));
    const double lam = 2.0 * kPi / k, band = std::ceil(2.0 * lam), L = 2.0 * band + 60.0, Lz = 8.0;
    LiquidLevels::Config cfg;
    cfg.dxRoot = 1.0; cfg.nxRoot = (int)L; cfg.nzRoot = (int)Lz; cfg.maxLevels = 3;
    cfg.restY = h; cfg.headroomM = 1.0; cfg.depthM = h + 0.5; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 64;
    cfg.rootBandM = band;
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    cfg.bedY = [](double, double) { return 0.0; };
    cfg.integratedRoot = true;
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    const double cx0 = band + 5.0, cx1 = band + 30.0;   // el hijo 3D
    std::vector<std::vector<LiquidLevels::Rect>> layout(2);
    layout[0] = { lv.view(0).rect };
    layout[1] = { LiquidLevels::Rect{ cx0, 1.0, cx1, Lz - 1.0 } };
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
    CHECK(lv.levelCount() == 2, "raíz y un hijo");
    if (lv.levelCount() != 2) return;
    CHECK(lv.view(0).integrated && !lv.view(1).integrated, "la raíz integrada, el hijo 3D");
    const double uAmp = a * om / (k * h);
    const double stChild[2] = { cx0 + 8.0, cx0 + 17.0 }, stAfter[2] = { cx1 + 8.0, cx1 + 16.0 };
    double sc[4] = {}, ss[4] = {}, n = 0.0, meanRoot = 0.0, meanChild = 0.0; int nm = 0;
    const double frame = 1.0 / 60.0;
    double t = 0.0; int f = 0;
    while (t < 50.0) {
        const LiquidLevels::View v = lv.view(0);
        const auto& c = v.sim->config();
        std::vector<float> eta((size_t)c.nx * c.nz); std::vector<glm::vec3> vel(eta.size());
        const double ramp = std::min(1.0, t / (2.0 * T));
        for (int kk = 0; kk < c.nz; ++kk) for (int i = 0; i < c.nx; ++i) {
            const double x = (i + 0.5) * v.dx, ph = om * t - k * x;
            eta[(size_t)kk * c.nx + i] = (float)(h + ramp * a * std::sin(ph) - v.y0);
            vel[(size_t)kk * c.nx + i] = glm::vec3((float)(ramp * uAmp * std::sin(ph)), (float)(ramp * a * om * std::cos(ph)), 0.0f);
        }
        lv.setRootColumns(eta, vel, h);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, frame); g_dev->endFrame(); }
        t += frame; ++f;
        if (f % 60 == 0) pumpWindowEvents();
        if (std::getenv("LVIR_TRACE") && f % 300 == 0) {   // diagnóstico: el nivel medio del hijo con el tiempo
            std::vector<float> sC; if (lv.readSurfaceNow(1, sC)) { double m = 0; for (float x : sC) m += x; std::printf("    [t %4.1f s] hijo %+.1f mm\n", t, 1000.0 * (m / sC.size() + lv.view(1).y0 - h)); }
        }
        if (t > 25.0 && f % 6 == 0) {
            std::vector<float> sR, sC;
            if (!lv.readSurfaceNow(0, sR) || !lv.readSurfaceNow(1, sC)) continue;
            const LiquidLevels::View vr = lv.view(0), vc = lv.view(1);
            const auto& cr = vr.sim->config(); const auto& cc = vc.sim->config();
            auto rootAt = [&](double xs) { return columnMean(sR, cr.nx, cr.nz, (int)((xs - vr.originSea.x) / vr.dx)) + vr.y0 - h; };
            auto childAt = [&](double xs) { return columnMean(sC, cc.nx, cc.nz, (int)((xs - vc.originSea.x) / vc.dx)) + vc.y0 - h; };
            const double e[4] = { childAt(stChild[0]), childAt(stChild[1]), rootAt(stAfter[0]), rootAt(stAfter[1]) };
            const double xs[4] = { stChild[0], stChild[1], stAfter[0], stAfter[1] };
            for (int q = 0; q < 4; ++q) { sc[q] += e[q] * std::cos(om * t); ss[q] += e[q] * std::sin(om * t); (void)xs; }
            n += 1.0;
            double sr = 0.0; for (float x : sR) sr += x; meanRoot += sr / sR.size() + vr.y0 - h;
            double s2 = 0.0; for (float x : sC) s2 += x; meanChild += s2 / sC.size() + vc.y0 - h; ++nm;
        }
    }
    const double xsAll[4] = { stChild[0], stChild[1], stAfter[0], stAfter[1] };
    double worstA = 0.0, worstP = 0.0;
    std::printf("   ");
    for (int q = 0; q < 4; ++q) {
        const double A = 2.0 * std::hypot(sc[q], ss[q]) / std::max(n, 1.0);
        const double ph = std::remainder(std::atan2(sc[q], ss[q]) + k * xsAll[q], 2.0 * kPi) * 180.0 / kPi;
        worstA = std::max(worstA, std::abs(A / a - 1.0)); worstP = std::max(worstP, std::abs(ph));
        std::printf(" x%.0f%s %.0f%%/%+.0f°", xsAll[q], q < 2 ? "(3D)" : "(int)", 100.0 * A / a, ph);
    }
    meanRoot /= std::max(nm, 1); meanChild /= std::max(nm, 1);
    std::printf(" · nivel medio raíz %+.1f mm, hijo %+.1f mm · %.2f ms/frame\n", 1000.0 * meanRoot, 1000.0 * meanChild, lv.lastMs());
    CHECK(worstA <= 0.15, "la amplitud en el hijo 3D y detras, a +-15 % de la analitica");
    CHECK(worstP <= 25.0, "y la fase, a +-25 grados");
    CHECK(std::abs(meanRoot) <= 0.01 && std::abs(meanChild) <= 0.01, "el nivel medio de los dos, a +-1 cm");
}

// LAS OLAS DEL MAR ENTRAN COMO FÍSICA POR EL BORDE DE UN HIJO (21-11, Andoni: "olas y rollos iguales o mejores en funcionamiento"): raíz
// integrada de 8 m en calma (una ola de 40 m no la resuelve: λ < 8 celdas), hijo de 2 m (sí: su octava es [16, 64) m). La ola llega solo por
// `setSeaWaves` (la lista del estado del mar, ejes del mar) y la física del hijo la lleva: dentro, la amplitud y la fase de la teoría lineal.
// Dos veces: hijo integrado y hijo 3D (`LVSW_FORM`: 0 los dos, 1 solo integrado, 2 solo 3D).
static void seaWavesEnterOnce(bool child3D) {
    // El 3D como junto al ojo en el juego: hijo 3D de 1 m (10 celdas en el calado) bajo un padre 3D de 2 m; con 20 celdas por λ su octava es
    // [20, 40) m: una ola de 30 m. El integrado: hijo de 4 m bajo raíz de 8 m, octava [32, 64) m con 8 por λ: una de 40 m.
    static const double s_a = std::getenv("LVSW_A") ? std::atof(std::getenv("LVSW_A")) : 0.3;   // diagnóstico: otra amplitud (0 = calma)
    const double h = 10.0, a = s_a, lam = child3D ? 30.0 : 40.0, g = 9.81, kPi = 3.141592653589793;
    const double k = 2.0 * kPi / lam, om = std::sqrt(g * k * std::tanh(k * h));
    LiquidLevels::Config cfg;
    // `LVSW_W` (diagnóstico): ancho del hijo en z (m, 32 de serie): ¿las bandas de los costados se comen la ola?
    static const double s_w = std::getenv("LVSW_W") ? std::atof(std::getenv("LVSW_W")) : 32.0;
    cfg.dxRoot = child3D ? 2.0 : 8.0; cfg.nxRoot = child3D ? 90 : 40; cfg.nzRoot = child3D ? (int)std::ceil((s_w + 16.0) / 2.0) : (int)std::ceil((s_w + 64.0) / 8.0);
    cfg.maxLevels = 2;
    cfg.restY = 0.0; cfg.headroomM = 2.0; cfg.depthM = h + 1.0; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 64;
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    // diagnóstico: otra presión (`LVSW_PI` iteraciones, `LVSW_MG` ciclos) o FLIP (`LVSW_FLIP`)
    if (const char* e = std::getenv("LVSW_PI")) cfg.base.pressureIters = std::atoi(e);
    if (const char* e = std::getenv("LVSW_MG")) cfg.base.pressureMgCycles = std::atoi(e);
    if (const char* e = std::getenv("LVSW_FLIP")) cfg.base.flip = (float)std::atof(e);
    if (const char* e = std::getenv("LVSW_BAND")) cfg.bandCells = std::atoi(e);   // diagnóstico: ancho de la banda del hijo (celdas)
    cfg.bedY = [h](double, double) { return -h; };
    cfg.integratedRoot = !child3D; cfg.integratedShallow = !child3D;
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    const LiquidLevels::Rect rr = lv.view(0).rect;
    const double cl = child3D ? 100.0 : 160.0;
    const double cx0 = rr.x0 + (child3D ? 40.0 : 80.0), cx1 = cx0 + cl, cz0 = rr.z0 + (child3D ? 8.0 : 24.0), cz1 = cz0 + s_w;
    std::vector<std::vector<LiquidLevels::Rect>> layout(2);
    layout[0] = { rr };
    layout[1] = { LiquidLevels::Rect{ cx0, cz0, cx1, cz1 } };
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
    if (lv.levelCount() != 2) { CHECK(false, "raíz y un hijo"); return; }
    std::printf("    hijo %s, dx %.2f m\n", lv.view(1).integrated ? "INTEGRADO" : "3D", lv.view(1).dx);
    // La ola, hacia +x, con su k a este calado (la fase); amplitud de aguas hondas: la de aquí es a·Ks.
    const double kh = k * h, cg = 0.5 * (om / k) * (1.0 + 2.0 * kh / std::sinh(2.0 * kh)), Ks = std::sqrt((0.5 * g / om) / cg);
    std::vector<glm::vec4> packed = { glm::vec4((float)k, 0.0f, (float)om, (float)a), glm::vec4(0.0f, (float)lam, 0.0f, 0.0f) };
    const double frame = 1.0 / 60.0, T = 2.0 * kPi / om;
    const double st[3] = { cx0 + 0.3 * cl, cx0 + 0.5 * cl, cx0 + 0.7 * cl };   // dentro, lejos de la banda (4 celdas)
    double sc[3] = {}, ss[3] = {}, n = 0.0, mean = 0.0; int nm = 0;
    // `LVSW_PROFILE=1` (diagnóstico): la amplitud cada 5 m a lo largo del hijo (¿onda estacionaria — reflexión — o amortiguamiento?).
    static const bool s_prof = std::getenv("LVSW_PROFILE") != nullptr;
    const int np = (int)(cl / 5.0) - 1;
    std::vector<double> pc((size_t)std::max(np, 0), 0.0), ps((size_t)std::max(np, 0), 0.0), pm((size_t)std::max(np, 0), 0.0);
    std::vector<double> parentProf((size_t)((cl + 40.0) / 5.0) + 1, 0.0); int parentN = 0;
    std::vector<double> uChild((size_t)std::max(np, 0), 0.0), uParent(parentProf.size(), 0.0); int uN = 0;
    // u media (x) a media profundidad de una línea en z de un nivel, en x de mar `xs` (0 si fuera)
    auto uMid = [&](int L, const std::vector<float>& fv, double xs) {
        const LiquidLevels::View vv = lv.view(L); const auto& cc = vv.sim->config();
        const int nxU = cc.nx + (cc.periodicX ? 0 : 1);
        const int i = (int)std::lround((xs - vv.originSea.x) / vv.dx), k = std::clamp((int)((0.5 * (cz0 + cz1) - vv.originSea.y) / vv.dx), 0, cc.nz - 1);
        const int j = std::clamp((int)((-0.5 * h - vv.y0) / vv.dx), 0, cc.ny - 1);
        if (i < 0 || i >= nxU) return 0.0;
        return (double)fv[((size_t)k * cc.ny + j) * nxU + i];
    };
    // THE MEASUREMENT WINDOW STARTS ONCE THE FRONT HAS CROSSED THE CHILD: the wave is born at the border with
    // its ramp (2T) and the front travels at group velocity. Measured over 20 s (≥ 4 T) from when the front
    // passes the far tip + 2T. `LVSW_T` (diagnostics): run end (s), measuring its second half.
    const double tFront = 2.0 * T + cl / cg + 2.0 * T;
    static const double s_tEnv = std::getenv("LVSW_T") ? std::atof(std::getenv("LVSW_T")) : -1.0;
    const double s_tEnd = s_tEnv > 0.0 ? s_tEnv : tFront + std::max(20.0, 4.0 * T);
    const double tMeas = s_tEnv > 0.0 ? 0.5 * s_tEnv : tFront;
    double t = 0.0; int f = 0;
    while (t < s_tEnd) {
        const LiquidLevels::View v = lv.view(0);
        const auto& c = v.sim->config();
        std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
        lv.setRootColumns(eta, vel, 0.0);
        const double ramp = std::min(1.0, t / (2.0 * T));
        std::vector<glm::vec4> pk = packed; pk[0].w = (float)(a * ramp);
        lv.setSeaWaves(pk, 1, t, g);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, frame); g_dev->endFrame(); }
        t += frame; ++f;
        if (f % 60 == 0) pumpWindowEvents();
        static const bool s_mass = std::getenv("LVSW_MASS") != nullptr;   // diagnóstico: masa del hijo y su borde cada 5 s (entre frames)
        if (s_mass && f % 300 == 1) {
            std::vector<ApicFluid::ParticleState> ps; double mt = 0.0;
            const auto& c1 = lv.view(1).sim->config();
            std::vector<double> rows((size_t)c1.ny, 0.0), band((size_t)c1.ny, 0.0); std::vector<double> byEdge(8, 0.0);
            if (lv.level(1)->readParticles(ps)) for (const auto& q : ps) if (q.m > 0.0f) {
                mt += q.m;
                const int i = (int)(q.x.x / c1.dx), k = (int)(q.x.z / c1.dx), j = (int)std::floor(q.x.y / c1.dx);
                if (j < 0 || j >= c1.ny) continue;
                const bool inner = i >= 6 && i < c1.nx - 6 && k >= 6 && k < c1.nz - 6;
                (inner ? rows : band)[(size_t)j] += q.m;
                const int dEdge = std::min(std::min(i, c1.nx - 1 - i), std::min(k, c1.nz - 1 - k));
                if (dEdge >= 0 && dEdge < 8 && j >= 1 && j <= 8) byEdge[(size_t)dEdge] += q.m;
            }
            std::printf("        llenado por distancia al borde (celdas 0..7, filas 1-8):");
            for (int d = 0; d < 8; ++d) {
                const double cells = 8.0 * (2.0 * (c1.nx - 2 * d) + 2.0 * (c1.nz - 2 * d) - 4.0);
                std::printf(" %d:%.0f", d, 100.0 * byEdge[(size_t)d] / (cells * c1.perCell));
            }
            std::printf("\n");
            const double nIn = (double)(c1.nx - 12) * (c1.nz - 12), nBand = (double)c1.nx * c1.nz - nIn;
            std::printf("        filas (x100 = llena) dentro / banda, desde la 0:");
            for (int j = 0; j < c1.ny; ++j) if (rows[(size_t)j] > 0 || band[(size_t)j] > 0) std::printf(" %d:%.0f/%.0f", j, 100.0 * rows[(size_t)j] / (nIn * c1.perCell), 100.0 * band[(size_t)j] / (nBand * c1.perCell));
            std::printf("\n");
            ApicFluid::MassCounters mc; lv.level(1)->readMassCounters(mc);
            std::vector<float> sC; double m = 0.0;
            if (lv.readSurfaceNow(1, sC)) { const LiquidLevels::View vc = lv.view(1); for (float e : sC) m += e; m = m / std::max<size_t>(sC.size(), 1) + vc.y0; }
            std::printf("      [t %5.1f s] hijo: masa %.0f · borde +%lld -%lld · remuestreo +%lld -%lld · cota media %+.4f m\n", t, mt,
                        (long long)mc.edgeIn, (long long)mc.edgeOut, (long long)mc.resampleAdd, (long long)mc.resampleRemove, m);
        }
        if (t > tMeas && f % 4 == 0) {
            std::vector<float> sC;
            if (!lv.readSurfaceNow(1, sC)) continue;
            const LiquidLevels::View vc = lv.view(1); const auto& cc = vc.sim->config();
            // THE TIME OF WHAT IS READ: the child's state time (its simulated time), not the test clock (the child
            // lags up to one root step).
            const double ts = vc.sim->simTime();
            for (int q = 0; q < 3; ++q) {
                const double e = columnMean(sC, cc.nx, cc.nz, (int)((st[q] - vc.originSea.x) / vc.dx)) + vc.y0;
                sc[q] += e * std::cos(om * ts); ss[q] += e * std::sin(om * ts);
            }
            if (s_prof) for (int q = 0; q < np; ++q) {
                const double e = columnMean(sC, cc.nx, cc.nz, (int)((cx0 + 5.0 * (q + 1) - vc.originSea.x) / vc.dx)) + vc.y0;
                pc[(size_t)q] += e * std::cos(om * ts); ps[(size_t)q] += e * std::sin(om * ts); pm[(size_t)q] += e;
            }
            n += 1.0;
            double m = 0.0; for (float x : sC) m += x; mean += m / sC.size() + vc.y0; ++nm;
            if (s_prof && f % 16 == 0) {   // la u media a media profundidad, hijo y padre
                std::vector<float> fc, fp; std::vector<uint32_t> tc, tp;
                if (lv.level(1)->readGrid(fc, tc) && lv.level(0)->readGrid(fp, tp)) {
                    for (int q = 0; q < np; ++q) uChild[(size_t)q] += uMid(1, fc, cx0 + 5.0 * (q + 1));
                    for (int q = 0; q < (int)uParent.size(); ++q) uParent[(size_t)q] += uMid(0, fp, cx0 - 20.0 + 5.0 * q);
                    ++uN;
                }
            }
            if (s_prof) {   // la cota media del PADRE por x en la línea central del hijo (desde 20 m antes hasta 20 m después)
                std::vector<float> sP;
                if (lv.readSurfaceNow(0, sP)) {
                    const LiquidLevels::View vp = lv.view(0); const auto& cp = vp.sim->config();
                    const int k = std::clamp((int)((0.5 * (cz0 + cz1) - vp.originSea.y) / vp.dx), 0, cp.nz - 1);
                    for (int q = 0; q < (int)parentProf.size(); ++q) {
                        const int i = std::clamp((int)((cx0 - 20.0 + 5.0 * q - vp.originSea.x) / vp.dx), 0, cp.nx - 1);
                        parentProf[(size_t)q] += sP[(size_t)k * cp.nx + i] + vp.y0;
                    }
                    ++parentN;
                }
            }
        }
    }
    double worstA = 0.0, worstP = 0.0;
    std::printf("   ");
    for (int q = 0; q < 3; ++q) {
        // η = A cos(kx − ωt + φ) = A cos(ωt − kx): con las sumas de cos(ωt) y sin(ωt), fase de (ωt − kx).
        const double A = 2.0 * std::hypot(sc[q], ss[q]) / std::max(n, 1.0);
        const double ph = std::remainder(std::atan2(ss[q], sc[q]) - k * st[q], 2.0 * kPi) * 180.0 / kPi;
        worstA = std::max(worstA, std::abs(A / (a * Ks) - 1.0)); worstP = std::max(worstP, std::abs(ph));
        std::printf(" x+%.0f %.0f%%/%+.0f°", st[q] - cx0, 100.0 * A / (a * Ks), ph);
    }
    if (s_prof) {
        std::printf("\n    perfil (cada 5 m):");
        for (int q = 0; q < np; ++q) std::printf(" %.0f", 100.0 * 2.0 * std::hypot(pc[(size_t)q], ps[(size_t)q]) / std::max(n, 1.0) / (a * Ks));
        std::printf("\n    padre, nivel medio (mm, cada 5 m desde x−20):");
        for (double v : parentProf) std::printf(" %+.0f", 1000.0 * v / std::max(parentN, 1));
        std::printf("\n    padre, u media a media profundidad (mm/s, cada 5 m desde x−20):");
        for (double v : uParent) std::printf(" %+.0f", 1000.0 * v / std::max(uN, 1));
        std::printf("\n    hijo, u media a media profundidad (mm/s, cada 5 m):");
        for (double v : uChild) std::printf(" %+.0f", 1000.0 * v / std::max(uN, 1));
        std::printf("\n    nivel medio (mm, cada 5 m):");
        for (int q = 0; q < np; ++q) std::printf(" %+.0f", 1000.0 * pm[(size_t)q] / std::max(n, 1.0));
        {   // y el del PADRE alrededor (su superficie justo fuera del hijo, al oeste, este, sur y norte)
            std::vector<float> sP;
            if (lv.readSurfaceNow(0, sP)) {
                const LiquidLevels::View vp = lv.view(0); const auto& cp = vp.sim->config();
                auto at = [&](double x, double z) { const int i = std::clamp((int)((x - vp.originSea.x) / vp.dx), 0, cp.nx - 1), k = std::clamp((int)((z - vp.originSea.y) / vp.dx), 0, cp.nz - 1); return 1000.0 * (sP[(size_t)k * cp.nx + i] + vp.y0); };
                const double zm = 0.5 * (cz0 + cz1), xm = 0.5 * (cx0 + cx1);
                std::printf(" · padre (mm, al final): O %+.0f E %+.0f S %+.0f N %+.0f, dentro %+.0f", at(cx0 - 3.0, zm), at(cx1 + 3.0, zm), at(xm, cz0 - 3.0), at(xm, cz1 + 3.0), at(xm, zm));
            }
        }
        std::printf("\n   ");
    }
    mean /= std::max(nm, 1);
    std::printf(" · reloj %.2f s, raíz %.2f s, hijo %.2f s (dt %.4f / %.4f)", t, lv.view(0).sim->simTime(), lv.view(1).sim->simTime(),
                lv.view(0).sim->config().dt, lv.view(1).sim->config().dt);
    std::printf(" · nivel medio del hijo %+.1f mm · %.2f ms/frame\n", 1000.0 * mean, lv.lastMs());
    CHECK(worstA <= 0.20, child3D ? "hijo 3D: la amplitud dentro, a +-20 % de la lineal" : "hijo integrado: la amplitud dentro, a +-20 % de la lineal");
    CHECK(worstP <= 30.0, child3D ? "hijo 3D: y la fase, a +-30 grados" : "hijo integrado: y la fase, a +-30 grados");
    CHECK(std::abs(mean) <= 0.02, child3D ? "hijo 3D: el nivel medio, a +-2 cm" : "hijo integrado: el nivel medio, a +-2 cm");
}
void testLiquidLevelsSeaWaves() {
    BEGIN("liquido: las olas del estado del mar entran como FISICA por el borde de un hijo (a 0,3 m, calado 10 m; integrado 40 m, 3D 30 m)");
    static const int s_form = std::getenv("LVSW_FORM") ? std::atoi(std::getenv("LVSW_FORM")) : 0;
    if (s_form != 2) seaWavesEnterOnce(false);
    if (s_form != 1) seaWavesEnterOnce(true);
}

// EN PENDIENTE, POR EL CAMINO DEL JUEGO (22-11, punto 6 de `wave-decay-3d`): la ola del estado del mar entra por el borde de un hijo 3D
// (1 m bajo raíz 3D de 2 m, como `LiquidLevelsSeaWaves`), pasa 40 m de fondo plano (10 m) y sube una playa 1:15 hasta la orilla. La física
// del hijo la asomera y la rompe; nadie le dice dónde. Como en el juego (`neededDx`: la rotura pide la celda más fina), niveles más finos
// sobre la rompiente: nieto de 0,5 m y bisnieto de 0,25 m (con solo 0,5 m la ola moría a 2 m de fondo, 4 celdas, sin llegar a romper).
// Lo que fija, con la altura H(x) = máx − mín de la cota (media de través) en los últimos 25 s:
//   1. el ASOMERAMIENTO lineal (H = 2a·Ks(h), ±25 %), con H media en tramos de fondo de 8, 6 y 4 ± 1 m (30 m de x cada uno, más que media
//      λ: la reflexión de la orilla hace nodos de onda estacionaria que un punto suelto confunde con pérdida — −25 % siempre a 4 m);
//   2. ROMPE donde dice Weggel (1972) para olas periódicas en pendiente (γb = b − a·Hb/gT²): la rotura es donde EMPIEZA a disipar —
//      desde ahí hasta la orilla H (media de 2,5 m de x) se queda por debajo del 80 % del asomeramiento lineal; a ±10 % del largo de la
//      playa de donde dice Weggel (el criterio de `ApicFluidRollo`);
//   3. la superficie siempre finita, y el nivel medio sobre el fondo plano a ±3 cm.
void testLiquidLevelsSlope() {
    BEGIN("liquido: la ola del estado del mar se asomera y ROMPE en una playa 1:15 dentro de un hijo 3D (camino del juego)");
    const double h0 = 10.0, slope = 1.0 / 15.0, a = 0.5, lam = 30.0, g = 9.81, kPi = 3.141592653589793;
    const double xs0 = 80.0, shore = xs0 + h0 / slope;   // en coordenadas del mar (la raíz empieza en 0)
    LiquidLevels::Config cfg;
    // `LVSL_L3=1` (diagnóstico): sin el bisnieto de 0,25 m (la rompiente con 0,5 m).
    static const bool s_l4 = std::getenv("LVSL_L3") == nullptr;
    cfg.dxRoot = 2.0; cfg.nxRoot = 120; cfg.nzRoot = 28; cfg.maxLevels = s_l4 ? 4 : 3;
    cfg.restY = 0.0; cfg.headroomM = 2.0; cfg.depthM = h0 + 1.0; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 64;
    if (std::getenv("LVSL_BAND")) cfg.bandCells = std::atoi(std::getenv("LVSL_BAND"));   // (diagnóstico 27-11: la banda de entrada de los hijos)
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    cfg.bedY = [=](double x, double) { return std::min(-h0 + std::max(x - xs0, 0.0) * slope, 2.0); };
    cfg.integratedRoot = false; cfg.integratedShallow = false;
    if (std::getenv("LVSL_VMAX")) cfg.vmax = std::atof(std::getenv("LVSL_VMAX"));   // (diagnostics: the fine levels' step)
    // `LVSL_INT=1`: the SAME beach with all levels INTEGRATED — does it shoal and break (dissipate near
    // Weggel, `intBreakNu` in the shader) or sharpen into spikes?
    static const bool s_int = std::getenv("LVSL_INT") != nullptr;
    // (La banda de la raíz, ~2λ como en `IntegratedRoot` y en el juego: con la de 4 celdas — 8 m, λ/4 — la entrada reflejaba la mayor parte.)
    static const double s_rootBand = std::getenv("LVSL_ROOTBAND") ? std::atof(std::getenv("LVSL_ROOTBAND")) : 2.0 * lam;
    // ⚠️ La banda de la forma integrada va en los CUATRO bordes (distancia al más cercano): con la raíz de 56 m de través y la banda de 60 m TODA la
    // raíz era banda (atada a sus columnas: la ola donde se le daba, plana donde no) y la del borde derecho caía en la playa. Con `LVSL_INT`, la
    // raíz más ancha (200 m, los hijos a ≥ 80 m de los bordes en z) y más larga (320 m: su banda derecha, en tierra seca).
    if (s_int) { cfg.integratedRoot = true; cfg.forceIntegrated = true; cfg.rootBandM = s_rootBand; cfg.nxRoot = 160; cfg.nzRoot = 100; }
    cfg.rootOriginSea = glm::dvec2(0.0, s_int ? -76.0 : 0.0);
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    // El hijo de 1 m, 32 m de través (con 16 m las bandas de los costados — 4 celdas, hacia un padre sin esta ola — dejaban 8 m de
    // interior y se comían la ola: −25 % en 30 m). Y como en el juego, la rompiente pide su celda: un nieto de 0,5 m sobre ella.
    const double cx0 = 40.0, cx1 = 236.0, cz0 = 12.0, cz1 = 44.0, gx0 = 168.0, gx1 = 232.0, gz0 = 16.0, gz1 = 40.0;
    const double fx0 = 196.0, fx1 = 228.0, fz0 = 22.0, fz1 = 34.0;
    // `LVSL_ROOTONLY=1` (diagnóstico, con `LVSL_INT`): SOLO la raíz — ¿la ola se pierde en la raíz o en los hijos (su banda, el retorno)? Imprime
    // el perfil de H de la raíz y sale.
    static const bool s_rootOnly = s_int && std::getenv("LVSL_ROOTONLY") != nullptr;
    if (s_rootOnly) {
        const double kk = 2.0 * kPi / lam, omR = std::sqrt(g * kk * std::tanh(kk * h0)), TR = 2.0 * kPi / omR, uAmp = a * omR / (kk * h0);
        std::vector<double> rHi, rLo;
        for (double t = 0.0; t < 90.0; t += 1.0 / 60.0) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            const double ramp = std::min(1.0, t / (2.0 * TR));
            for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < c.nx; ++i) {
                const double xsea = v.originSea.x + (i + 0.5) * v.dx;
                if (xsea >= xs0) continue;
                const double ph = omR * t - kk * xsea;
                eta[(size_t)kz * c.nx + i] = (float)(ramp * a * std::sin(ph) - v.y0);
                vel[(size_t)kz * c.nx + i] = glm::vec3((float)(ramp * uAmp * std::sin(ph)), (float)(ramp * a * omR * std::cos(ph)), 0.0f);
            }
            lv.setRootColumns(eta, vel, 0.0);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, 1.0 / 60.0); g_dev->endFrame(); }
            if (t > 65.0) {
                std::vector<float> s0;
                if (lv.readSurfaceNow(0, s0)) {
                    if (rHi.empty()) { rHi.assign((size_t)c.nx, -1e9); rLo.assign((size_t)c.nx, 1e9); }
                    for (int i = 0; i < c.nx; ++i) { const double e = s0[(size_t)(c.nz / 2) * c.nx + i] + v.y0; rHi[(size_t)i] = std::max(rHi[(size_t)i], e); rLo[(size_t)i] = std::min(rLo[(size_t)i], e); }
                }
            }
        }
        const LiquidLevels::View v0 = lv.view(0);
        std::printf("    SOLO RAÍZ (dx %.2f m), H por x:", v0.dx);
        for (double xs = 4.0; xs < shore; xs += 10.0) { const int i = (int)((xs - v0.originSea.x) / v0.dx); if (i >= 0 && i < (int)rHi.size()) std::printf(" x%.0f %.2f", xs, rHi[(size_t)i] - rLo[(size_t)i]); }
        std::printf("\n");
        return;
    }
    std::vector<std::vector<LiquidLevels::Rect>> layout(s_l4 ? 4 : 3);
    layout[0] = { lv.view(0).rect };
    layout[1] = { LiquidLevels::Rect{ cx0, cz0, cx1, cz1 } };
    layout[2] = { LiquidLevels::Rect{ gx0, gz0, gx1, gz1 } };
    if (s_l4) layout[3] = { LiquidLevels::Rect{ fx0, fz0, fx1, fz1 } };
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
    const int finestL = s_l4 ? 3 : 2;
    if (lv.levelCount() != finestL + 1 || (!s_int && (lv.view(1).integrated || lv.view(2).integrated))) { CHECK(false, "raíz, hijo 3D y nieto 3D"); return; }
    std::printf("    hijo dx %.2f m, nieto dx %.2f m (x %.0f-%.0f)\n", lv.view(1).dx, lv.view(2).dx, gx0, gx1);
    const double om = std::sqrt(g * (2.0 * kPi / lam) * std::tanh(2.0 * kPi / lam * h0)), T = 2.0 * kPi / om;
    auto Ks = [&](double h) {   // asomeramiento lineal desde aguas hondas, con la k de ese fondo
        double k = om * om / g; for (int it = 0; it < 50; ++it) k = om * om / (g * std::tanh(k * h));
        const double kh = k * h, cg = 0.5 * (om / k) * (1.0 + 2.0 * kh / std::sinh(2.0 * kh));
        return std::sqrt((0.5 * g / om) / cg);
    };
    // Weggel (1972): γb = b − aW·Hb/(g·T²), aW = 43,8·(1 − e^(−19m)), b = 1,56/(1 + e^(−19,5m)); Hb = 2a·Ks(hb) = γb·hb.
    const double aW = 43.8 * (1.0 - std::exp(-19.0 * slope)), bW = 1.56 / (1.0 + std::exp(-19.5 * slope));
    double hb = 2.0;
    for (int it = 0; it < 60; ++it) { const double Hb = 2.0 * a * Ks(hb), gam = bW - aW * Hb / (g * T * T); hb = 0.5 * hb + 0.5 * Hb / gam; }
    const double xb = xs0 + (h0 - hb) / slope;
    std::printf("    ola %.0f m (T %.2f s), H en hondo %.2f m · Weggel: rompe a %.2f m de fondo (H %.2f m), x %.1f m · orilla x %.1f m\n",
                lam, T, 2.0 * a, hb, 2.0 * a * Ks(hb), xb, shore);
    const double k = 2.0 * kPi / lam;
    std::vector<glm::vec4> packed = { glm::vec4((float)k, 0.0f, (float)om, (float)a), glm::vec4(0.0f, (float)lam, 0.0f, 0.0f) };
    const double frame = 1.0 / 60.0, tEnd = 90.0, tMeas = tEnd - 25.0;
    // H por x cada 0,5 m (en coordenadas del mar), del nivel más fino que lo tiene lejos de su banda.
    const double xr0 = cx0, dxr = 0.5; const int cnx = (int)((cx1 - cx0) / dxr);
    std::vector<double> hi((size_t)cnx, -1e9), lo((size_t)cnx, 1e9);
    const double band = (cfg.bandCells + 1) * 0.5;   // la banda del nieto (m)
    double mean = 0.0; int nm = 0; bool finite = true;
    std::vector<std::vector<double>> lvHi, lvLo;   // (`LVSL_ROOTPROF`, por nivel)
    double t = 0.0; int f = 0;
    while (t < tEnd) {
        const LiquidLevels::View v = lv.view(0);
        const auto& c = v.sim->config();
        std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
        if (s_int) {   // todo integrado: la ola (λ > el corte de los hijos) es de la RAÍZ — entra por sus columnas, en lo hondo (como `IntegratedRoot`)
            const double ramp = std::min(1.0, t / (2.0 * T)), kk = 2.0 * kPi / lam, uAmp = a * om / (kk * h0);
            for (int kz = 0; kz < c.nz; ++kz) for (int i = 0; i < c.nx; ++i) {
                const double xsea = v.originSea.x + (i + 0.5) * v.dx;
                if (xsea >= xs0) continue;
                const double ph = om * t - kk * xsea;
                eta[(size_t)kz * c.nx + i] = (float)(ramp * a * std::sin(ph) - v.y0);
                vel[(size_t)kz * c.nx + i] = glm::vec3((float)(ramp * uAmp * std::sin(ph)), (float)(ramp * a * om * std::cos(ph)), 0.0f);
            }
        }
        lv.setRootColumns(eta, vel, 0.0);
        std::vector<glm::vec4> pk = packed; pk[0].w = (float)(a * std::min(1.0, t / (2.0 * T)));
        lv.setSeaWaves(pk, 1, t, g);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, frame); g_dev->endFrame(); }
        t += frame; ++f;
        if (f % 60 == 0) pumpWindowEvents();
        // (`LVSL_ROOTPROF`, 26-11) Lo que se SALE, desde los 5 s: |η| > 1,5 m en cualquier columna mojada de un nivel, las primeras 40 veces.
        if (std::getenv("LVSL_ROOTPROF") && t > 5.0 && f % 3 == 0) {
            for (int L = 0; L < lv.levelCount(); ++L) {
                std::vector<float> s0;
                if (!lv.readSurfaceNow(L, s0)) continue;
                const LiquidLevels::View vL = lv.view(L); const auto& cL = vL.sim->config();
                // (Y lo que se sale: |η| > 1,5 m en cualquier columna del nivel, las primeras 40 veces — cuándo, dónde, cuánto.)
                static int s_wild = 0;
                for (int kq = 0; kq < cL.nz && s_wild < 40; ++kq) for (int i = 0; i < cL.nx && s_wild < 40; ++i) {
                    const double e = s0[(size_t)kq * cL.nx + i] + vL.y0;
                    const double xw = vL.originSea.x + (i + 0.5) * vL.dx, zw = vL.originSea.y + (kq + 0.5) * vL.dx;
                    if (cfg.bedY(xw, zw) > -0.3) continue;   // (seca o casi: su "cota" es el lecho)
                    if (std::abs(e) > 1.5) { std::printf("      [salvaje] t %.2f L%d x %.2f z %.2f eta %+.2f\n", t, L, xw, zw, e); ++s_wild; kq = cL.nz; break; }
                }
            }
        }
        if (t > tMeas && f % 3 == 0) {
            // `LVSL_ROOTPROF=1` (diagnóstico, 22-11): H por x EN LA RAÍZ (su fila central): ¿la ola se pierde en la raíz o al pasar a los hijos?
            static const bool s_rootProf = std::getenv("LVSL_ROOTPROF") != nullptr;
            // (26-11: CADA nivel por separado, en la fila de z del mar 28 — el centro del hijo —, también bajo sus hijos: ¿qué nivel hace el pico?)
            if (s_rootProf) {
                if (lvHi.empty()) { lvHi.resize((size_t)lv.levelCount()); lvLo.resize((size_t)lv.levelCount()); }
                for (int L = 0; L < lv.levelCount(); ++L) {
                    std::vector<float> s0;
                    if (!lv.readSurfaceNow(L, s0)) continue;
                    const LiquidLevels::View vL = lv.view(L); const auto& cL = vL.sim->config();
                    if (lvHi[(size_t)L].empty()) { lvHi[(size_t)L].assign((size_t)cL.nx, -1e9); lvLo[(size_t)L].assign((size_t)cL.nx, 1e9); }
                    const int kc = std::clamp((int)((28.0 - vL.originSea.y) / vL.dx), 0, cL.nz - 1);
                    for (int i = 0; i < cL.nx; ++i) {
                        const double e = s0[(size_t)kc * cL.nx + i] + vL.y0;
                        lvHi[(size_t)L][(size_t)i] = std::max(lvHi[(size_t)L][(size_t)i], e); lvLo[(size_t)L][(size_t)i] = std::min(lvLo[(size_t)L][(size_t)i], e);
                    }
                }
            }
            std::vector<float> s1, s2, s3;
            if (!lv.readSurfaceNow(1, s1) || !lv.readSurfaceNow(2, s2) || (s_l4 && !lv.readSurfaceNow(3, s3))) continue;
            const LiquidLevels::View v1 = lv.view(1), v2 = lv.view(2), v3 = lv.view(finestL);
            for (int q = 0; q < cnx; ++q) {
                const double xsea = xr0 + (q + 0.5) * dxr;
                const bool fine = xsea > gx0 + band && xsea < gx1 - band;
                const bool finer = s_l4 && xsea > fx0 + 0.5 * band && xsea < fx1 - 0.5 * band;
                const LiquidLevels::View& vv = finer ? v3 : fine ? v2 : v1; const auto& cc = vv.sim->config();
                const auto& sv = finer ? s3 : fine ? s2 : s1;
                const int i = (int)((xsea - vv.originSea.x) / vv.dx);
                if (i < 0 || i >= cc.nx) continue;
                const double e = columnMean(sv, cc.nx, cc.nz, i) + vv.y0;
                if (!std::isfinite(e)) { finite = false; continue; }
                hi[(size_t)q] = std::max(hi[(size_t)q], e); lo[(size_t)q] = std::min(lo[(size_t)q], e);
                if (xsea > cx0 + 8.0 && xsea < xs0) { mean += e; ++nm; }
            }
        }
    }
    auto Hat = [&](double depth) {
        const double xsea = xs0 + (h0 - depth) / slope;
        const int i = std::clamp((int)((xsea - xr0) / dxr), 0, cnx - 1);
        return hi[(size_t)i] - lo[(size_t)i];
    };
    // H media en un tramo de fondo [d0, d1] (y la lineal media en el mismo).
    auto Hband = [&](double d0, double d1, double& want) {
        double sH = 0.0, sW = 0.0; int n = 0;
        for (int i = 0; i < cnx; ++i) {
            const double xsea = xr0 + (i + 0.5) * dxr, depth = -cfg.bedY(xsea, 0.0);
            if (xsea < xs0 || depth < d0 || depth > d1) continue;
            sH += hi[(size_t)i] - lo[(size_t)i]; sW += 2.0 * a * Ks(depth); ++n;
        }
        want = n ? sW / n : 0.0;
        return n ? sH / n : 0.0;
    };
    if (!lvHi.empty()) {
        for (int L = 0; L < (int)lvHi.size(); ++L) {
            if (lvHi[(size_t)L].empty()) continue;
            const LiquidLevels::View vL = lv.view(L);
            std::printf("    L%d (dx %.2f m, x %.0f-%.0f), H por x:", L, vL.dx, vL.rect.x0, vL.rect.x1);
            const double step = L == 0 ? 10.0 : std::max(2.0, 4.0 * vL.dx);
            for (double xs = std::max(4.0, vL.rect.x0 + 0.5 * vL.dx); xs < std::min(shore, vL.rect.x1); xs += step) {
                const int i = (int)((xs - vL.originSea.x) / vL.dx);
                if (i >= 0 && i < (int)lvHi[(size_t)L].size()) std::printf(" x%.0f %.2f", xs, lvHi[(size_t)L][(size_t)i] - lvLo[(size_t)L][(size_t)i]);
            }
            std::printf("\n");
        }
        std::printf("    HIJOS, H por x:");
        for (double xs = cx0 + 4.0; xs < shore; xs += 10.0) {
            const int q = std::clamp((int)((xs - xr0) / dxr), 0, cnx - 1);
            std::printf(" x%.0f %.2f", xs, hi[(size_t)q] - lo[(size_t)q]);
        }
        std::printf("\n");
    }
    double worstShoal = 0.0;
    std::printf("   ");
    for (double d : { 8.0, 6.0, 4.0 }) {
        double want = 0.0; const double H = Hband(d - 1.0, d + 1.0, want);
        worstShoal = std::max(worstShoal, std::abs(H / std::max(want, 1e-6) - 1.0));
        std::printf(" fondo %.0f+-1 m: H %.2f (lineal %.2f, %+.0f %%)", d, H, want, 100.0 * (H / std::max(want, 1e-6) - 1.0));
    }
    std::printf("\n   ");
    for (double d : { 4.0, 3.0, 2.0, 1.5, 1.0, 0.5 }) std::printf(" fondo %.1f m: H %.2f (lineal %.2f)", d, Hat(d), 2.0 * a * Ks(d));
    // DONDE ROMPE: desde la orilla (0,3 m de fondo) hacia el mar, mientras H media (5 columnas, 2,5 m) siga bajo el 80 % de la lineal; el
    // último punto que lo cumple es donde empieza a disipar.
    double hBreak = -1.0, xBreak = -1.0;
    for (int i = cnx - 3; i >= 2; --i) {
        const double xsea = xr0 + (i + 0.5) * dxr, depth = -cfg.bedY(xsea, 0.0);
        if (depth < 0.3) continue;
        if (xsea < xs0) break;
        double Hm = 0.0; for (int q = -2; q <= 2; ++q) Hm += hi[(size_t)(i + q)] - lo[(size_t)(i + q)];
        if (Hm / 5.0 >= 0.8 * 2.0 * a * Ks(depth)) break;
        hBreak = depth; xBreak = xsea;
    }
    mean = nm ? mean / nm : 0.0;
    std::printf("\n    empieza a disipar en x %.1f m, fondo %.2f m (Weggel: x %.1f m, fondo %.2f m; %+.1f %% de la playa) · nivel medio en lo plano %+.1f mm · %.2f ms/frame\n",
                xBreak, hBreak, xb, hb, 100.0 * (xBreak - xb) / (shore - xs0), 1000.0 * mean, lv.lastMs());
    std::printf("    reloj %.2f s, tiempo simulado por nivel:", t);
    for (int L = 0; L < lv.levelCount(); ++L) std::printf(" L%d %.2f s (dt %.4f)", L, lv.view(L).sim->simTime(), lv.view(L).sim->config().dt);
    std::printf("\n");
    // (diagnóstico) LOS CONTADORES DE MASA de cada nivel, acumulados: ¿por dónde se va o entra el agua?
    for (int L = 0; L < lv.levelCount(); ++L) {
        ApicFluid::MassCounters mc;
        if (lv.level(L) && lv.level(L)->readMassCounters(mc))
            std::printf("    L%d masa: borde +%lld/-%lld · remuestreo +%lld/-%lld · partículas %d\n", L, (long long)mc.edgeIn, (long long)mc.edgeOut,
                        (long long)mc.resampleAdd, (long long)mc.resampleRemove, lv.level(L)->particleCount());
    }
    std::printf("    perfil H cada 10 m (x desde %.0f):", cx0);
    for (double x = cx0 + 5.0; x < cx1; x += 10.0) { const int i = std::clamp((int)((x - xr0) / dxr), 0, cnx - 1); std::printf(" %.2f", hi[(size_t)i] - lo[(size_t)i]); }
    std::printf("\n");
    CHECK(finite, "la superficie siempre finita");
    CHECK(worstShoal <= 0.25, "el asomeramiento lineal a 8, 6 y 4 m de fondo (H media del tramo, +-25 %)");
    CHECK(xBreak > 0.0 && std::abs(xBreak - xb) < 0.1 * (shore - xs0), "rompe donde dice Weggel (empieza a disipar a +-10 % de la playa)");
    CHECK(std::abs(mean) <= 0.03, "el nivel medio sobre lo plano, a +-3 cm");
}

// THE COAST IS NOT CUT: integrated 16 m root (coarse, as in the game) and 8, 4 and 2 m levels over the
// shore; 1:10 bed with the shore 2 m before a root cell centre. At 20 s every finest-level column with
// its bed > 15 cm below rest has at least HALF its depth of water.
// ── RAIN ON LAND CONSERVES WATER ──────────────────────────────────────────────────────────────
// Rain (`LiquidLevels::setSources`) falls on columns above rest. A CLOSED BASIN on land, 60 s of 1 mm/s
// rain: total water vs rain · area · time. Notes: docs/history/2026-11-28-apic-fluid-test-notes.md
void testLiquidRainConserved() {
    BEGIN("liquido: la lluvia en tierra conserva el agua (cuenca cerrada, raiz sola y con un hijo; lisa y con relieve)");
    const double rain = 1.0e-3, T = 60.0;
    // 0 root alone · 1 root + child · 2 root alone over RELIEF · 3 root + child with relief · 4 the same with
    // the child REBUILT every 5 s · 5 the same with the root step SPREAD over many frames (the new layout
    // applied inside `step`) · 6/7 a SLOPE with hollows: root alone and root + child (≤ root alone).
    double slopeAlone = 0.0;
    for (int nested = 0; nested < 8; ++nested) {
        const bool slope = nested >= 6;
        const bool rough = nested >= 2;
        const bool child = nested == 1 || (nested >= 3 && nested != 6);
        const bool relayout = nested >= 4;
        static const char* kName[8] = { "raiz sola", "raiz + hijo", "raiz sola con relieve", "raiz + hijo con relieve", "raiz + hijo rehecho con relieve",
                                        "raiz + hijo rehecho a mitad de paso", "raiz sola en ladera", "raiz + hijo en ladera" };
        LiquidLevels::Config cfg;
        static const double s_dx = std::getenv("LRC_DX") ? std::atof(std::getenv("LRC_DX")) : 8.0;   // (diagnóstico: la celda de la raíz)
        // (diagnóstico, 27-11) A LA ESCALA DEL JUEGO: `LRC_SCALE` = cuánto más grande en horizontal (celdas, cuenco, relieve, hijo) y
        // `LRC_RELIEF` = cuánto más alto el relieve y el cuenco (en el juego: celdas de 245-491 m y desniveles de decenas de metros).
        static const double S = std::getenv("LRC_SCALE") ? std::atof(std::getenv("LRC_SCALE")) : 1.0;
        static const double H = std::getenv("LRC_RELIEF") ? std::atof(std::getenv("LRC_RELIEF")) : 1.0;
        cfg.dxRoot = s_dx * S; cfg.nxRoot = (int)std::lround(256.0 / s_dx); cfg.nzRoot = cfg.nxRoot; cfg.maxLevels = 2;
        cfg.restY = 0.0; cfg.headroomM = 2.0; cfg.depthM = 4.0; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 32;
        cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
        const double c0 = 128.0;
        cfg.bedY = [=](double xw, double zw) {
            const double x = xw / S, z = zw / S, r2 = (x - c0) * (x - c0) + (z - c0) * (z - c0);
            // (el 5: relieve MÁS CORTO que dos celdas de la raíz, como el terreno de verdad bajo celdas de cientos de metros: dentro de una
            // celda gruesa hay hoyas y lomas — la cota gruesa interpolada queda muy por encima del lecho fino de las hoyas)
            const double wl = nested >= 5 ? 2.5 : 9.0, wl2 = nested >= 5 ? 3.1 : 11.0;
            if (slope) return 5.0 + H * (0.05 * x + 3.0 * (1.0 + std::sin(x / wl) * std::sin(z / wl2)));
            return 5.0 + H * (0.001 * r2 + (rough ? 12.0 * (1.0 + std::sin(x / wl) * std::sin(z / wl2)) : 0.0));
        };
        cfg.integratedRoot = true; cfg.integratedShallow = true; cfg.forceIntegrated = true;
        cfg.rootOriginSea = glm::dvec2(0.0, 0.0);

        LiquidLevels lv;
        if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
        auto layoutChild = [&](double off) {
            std::vector<std::vector<LiquidLevels::Rect>> layout(2);
            layout[0] = { lv.view(0).rect };
            // (el 5 cambia también de TAMAÑO: un nivel del mismo tamaño se reaprovecha con lo que sabía; en el juego nacen nuevos)
            const double grow = (nested == 5 && off > 0.0) ? 16.0 : 0.0;
            layout[1] = { LiquidLevels::Rect{ S * (64.0 + off - grow), S * (64.0 - grow), S * (192.0 + off + grow), S * (192.0 + grow) } };
            if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
        };
        if (child) layoutChild(0.0);
        // (el 5, CON RETRASO — frames más largos que el paso de raíz, como el juego a 20-30 fps con el líquido detrás —: la cuota de
        // recuperación hace muchos pasos en una llamada y el nivel nuevo nace y siembra en ella, antes del bucle que le daría su reposo)
        const double dtF = nested == 5 ? 0.3 : 1.0 / 60.0;
        int relayouts = 0;
        for (double t = 0.0; t < T; t += dtF) {
            if (relayout && t >= 5.0 * (relayouts + 1)) { ++relayouts; layoutChild((relayouts & 1) ? 16.0 : 0.0); }
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, 0.0);
            lv.setSources((float)rain, 0.0f, {});
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
        }
        // El agua de la raíz (con un hijo, lo suyo le llega por el retorno), sin su banda: allí manda el borde.
        std::vector<float> sR;
        if (!lv.readSurfaceNow(0, sR)) { CHECK(false, "superficie leida"); return; }
        const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
        const int b = (int)std::ceil(cfg.bandCells) + 1;
        double vol = 0.0, area = 0.0, hMax = 0.0;
        for (int k = b; k < c.nz - b; ++k) for (int i = b; i < c.nx - b; ++i) {
            const size_t q = (size_t)k * c.nx + i;
            const double h = std::max((double)sR[q] - (double)c.bed[q], 0.0);
            vol += h * v.dx * v.dx; area += v.dx * v.dx; hMax = std::max(hMax, h);
        }
        if (child && lv.levelCount() > 1) {   // (diagnóstico) el agua del hijo frente a la lluvia sobre él
            std::vector<float> sC;
            if (lv.readSurfaceNow(1, sC)) {
                const LiquidLevels::View vc = lv.view(1); const auto& cc = vc.sim->config();
                double vC = 0.0, vBand = 0.0;
                for (size_t q = 0; q < sC.size() && q < cc.bed.size(); ++q) {
                    const double hq = std::max((double)sC[q] - (double)cc.bed[q], 0.0) * vc.dx * vc.dx;
                    const int ii = (int)(q % cc.nx), kk = (int)(q / cc.nx);
                    const int dE = std::min(std::min(ii, cc.nx - 1 - ii), std::min(kk, cc.nz - 1 - kk));
                    vC += hq; if (dE < cfg.bandCells) vBand += hq;
                }
                std::printf("    (hijo: en su banda %.0f m3, dentro %.0f m3)\n", vBand, vC - vBand);
                // El hijo tampoco crea: como mucho, la lluvia de toda la cuenca (lo que baja de fuera le entra por la banda).
                const double allRoot = rain * T * (lv.view(0).sim->config().nx * lv.view(0).dx) * (lv.view(0).sim->config().nz * lv.view(0).dx);
                CHECK(vC <= 1.05 * allRoot, (std::string("el hijo no crea agua (como mucho la lluvia de toda la cuenca): ") + kName[nested]).c_str());
                std::printf("    (hijo %.0f m: agua %.0f m3 · lluvia sobre el %.0f m3 · tiempo simulado raiz %.2f s, hijo %.2f s, dt %.4f / %.4f)\n", vc.dx, vC,
                            rain * T * cc.nx * cc.nz * vc.dx * vc.dx, lv.view(0).sim->simTime(), vc.sim->simTime(), lv.view(0).sim->config().dt, cc.dt);
            }
        }
        // El cuenco escurre hacia dentro: lo que llueve en la banda acaba en el interior. Arriba, la lluvia de TODA la raíz; abajo, la del interior.
        const double all = rain * T * (c.nx * v.dx) * (c.nz * v.dx), inner = rain * T * area;
        std::printf("    %s: agua %.0f m3 en el interior · lluvia en toda la raiz %.0f m3 (%.0f %%), en el interior %.0f m3 · lamina max %.2f m\n",
                    kName[nested], vol, all, 100.0 * vol / all, inner, hMax);
        CHECK(vol <= 1.05 * all, (std::string("no se crea agua (como mucho la lluvia de toda la raiz): ") + kName[nested]).c_str());
        if (!rough) CHECK(vol >= 0.80 * inner, (std::string("la lluvia se queda en la cuenca: ") + kName[nested]).c_str());
        if (nested == 6) slopeAlone = vol;
        if (nested == 7) {
            std::printf("    ladera: raiz + hijo %.0f m3 frente a raiz sola %.0f m3 (%.0f %%)\n", vol, slopeAlone, 100.0 * vol / std::max(slopeAlone, 1.0));
            CHECK(vol <= 1.10 * slopeAlone, "en ladera, el hijo no anade agua a la raiz (raiz + hijo <= 1,1 x raiz sola)");
        }
    }
}

// CLIMATE PER PLACE: rain falls UNDER THE CLOUD (a map by cells) and the GROUND ABSORBS. Flat land (bed
// 5 m above rest), only the integrated 8 m root, 60 s. (1) West half under cloud, east without: sheet
// = rain·T in the west, nothing east. (2) Rain everywhere and soil absorbing: the sheet matches the soil
// equation (capacity `kSoilMax` 0.15 m, drainage 0.1 of conductivity when full); frozen (conductivity 0),
// all the rain.
void testLiquidRainWeatherMap() {
    BEGIN("liquido: la lluvia cae bajo la nube (mapa del clima), el suelo traga (infiltracion) y la nieve cuaja y funde");
    const double rain = 1.0e-3, T = 60.0, dxR = 8.0, side = 256.0;
    // (`map2`, si lo hay: el mapa desde `tSwitch` — la nieve: primero nieva con frío, luego hace calor)
    auto run = [&](const std::vector<glm::vec4>& map, int n, std::vector<float>& sOut, std::vector<float>& bedOut, int& nxOut,
                   const std::vector<glm::vec4>* map2 = nullptr, double tSwitch = 1e30, std::vector<float>* atSwitch = nullptr) {
        LiquidLevels::Config cfg;
        cfg.dxRoot = dxR; cfg.nxRoot = (int)(side / dxR); cfg.nzRoot = cfg.nxRoot; cfg.maxLevels = 1;
        cfg.restY = 0.0; cfg.headroomM = 2.0; cfg.depthM = 4.0; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 32;
        cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
        cfg.bedY = [](double, double) { return 5.0; };
        cfg.integratedRoot = true; cfg.integratedShallow = true; cfg.forceIntegrated = true;
        cfg.rootOriginSea = glm::dvec2(0.0, 0.0);
        LiquidLevels lv;
        if (!lv.init(g_dev, cfg)) return false;
        const double dtF = 1.0 / 60.0;
        for (double t = 0.0; t < T; t += dtF) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, 0.0);
            lv.setSources(0.0f, 0.0f, {});
            if (atSwitch && t < tSwitch && t + dtF >= tSwitch) {
                lv.readSurfaceNow(0, *atSwitch);
                for (auto& e : *atSwitch) e += (float)lv.view(0).y0;
            }
            lv.setWeatherMap(map2 && t >= tSwitch ? *map2 : map, n, glm::dvec2(0.0), side / n);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
        }
        if (!lv.readSurfaceNow(0, sOut)) return false;
        const auto& c = lv.view(0).sim->config();
        bedOut = c.bed; nxOut = c.nx;
        for (auto& e : sOut) e += (float)lv.view(0).y0;
        for (auto& b : bedOut) b += (float)lv.view(0).y0;
        return true;
    };
    // La lámina media en las columnas con x en [x0, x1) y lejos del borde z (la banda del borde manda allí).
    auto sheet = [&](const std::vector<float>& sR, const std::vector<float>& bed, int nx, double x0, double x1) {
        double sum = 0.0; int cnt = 0;
        for (int k = 6; k < nx - 6; ++k) for (int i = 0; i < nx; ++i) {
            const double x = (i + 0.5) * dxR;
            if (x < x0 || x >= x1) continue;
            const size_t q = (size_t)k * nx + i;
            sum += std::max((double)sR[q] - (double)bed[q], 0.0); ++cnt;
        }
        return cnt ? sum / cnt : 0.0;
    };
    const double want = rain * T;
    {   // (1) media nube
        std::vector<glm::vec4> map = { glm::vec4((float)rain, 0, 0, 15), glm::vec4(0, 0, 0, 15), glm::vec4((float)rain, 0, 0, 15), glm::vec4(0, 0, 0, 15) };
        std::vector<float> sR, bed; int nx = 0;
        if (!run(map, 2, sR, bed, nx)) { CHECK(false, "niveles creados y leidos"); return; }
        const double west = sheet(sR, bed, nx, 48.0, 64.0), east = sheet(sR, bed, nx, 192.0, 208.0);
        std::printf("    media nube: lamina bajo la nube (oeste) %.4f m · fuera (este) %.4f m · lluvia·T %.4f m\n", west, east, want);
        CHECK(std::abs(west - want) <= 0.15 * want, "bajo la nube, la lamina = lluvia * tiempo (+-15 %)");
        CHECK(east <= 0.05 * want, "fuera de la nube no llueve (< 5 % de la lluvia)");
    }
    {   // (2) suelo que traga la mitad de la lluvia; y helado
        const double ks = 0.5 * rain, Wmax = 0.15, drain = 0.1;
        double W = 0.0, h = 0.0;   // la misma ecuación, con el paso de la raíz no importa: dt pequeño
        for (double t = 0.0; t < T; t += 0.01) {
            h += rain * 0.01;
            const double inf = std::min(h, 0.01 * ks * std::max(1.0 - W / Wmax, 0.0));
            h -= inf; W += inf; W = std::max(W - 0.01 * drain * ks * W / Wmax, 0.0);
        }
        std::vector<glm::vec4> map(4, glm::vec4((float)rain, 0, (float)ks, 15));
        std::vector<float> sR, bed; int nx = 0;
        if (!run(map, 2, sR, bed, nx)) { CHECK(false, "niveles creados y leidos"); return; }
        const double got = sheet(sR, bed, nx, 48.0, 208.0);
        std::vector<glm::vec4> frozen(4, glm::vec4((float)rain, 0, 0.0f, -5));
        std::vector<float> sF, bedF; int nxF = 0;
        if (!run(frozen, 2, sF, bedF, nxF)) { CHECK(false, "niveles creados y leidos"); return; }
        const double gotF = sheet(sF, bedF, nxF, 48.0, 208.0);
        std::printf("    suelo que traga %.1e m/s: lamina %.4f m (la ecuacion %.4f m, en el suelo %.4f m) · helado %.4f m (lluvia·T %.4f m)\n",
                    ks, got, h, W, gotF, want);
        CHECK(std::abs(got - h) <= 0.15 * h + 1e-3, "con suelo, la lamina = la de la ecuacion del suelo (+-15 %)");
        CHECK(got < 0.8 * gotF, "el suelo traga: menos lamina que helado");
        CHECK(std::abs(gotF - want) <= 0.15 * want, "helado no traga: la lamina = lluvia * tiempo (+-15 %)");
    }
    {   // (3) LA NIEVE: 30 s nevando 1 mm/s de agua a −5 °C (cuaja: sin lámina), luego 30 s a +20 °C sin nevar (funde por grados-día)
        const double snow = 1.0e-3, tS = 30.0, Tw = 20.0, kMelt = 0.005 / 86400.0 * 36.0;
        std::vector<glm::vec4> cold(4, glm::vec4(0, (float)snow, 0, -5)), warm(4, glm::vec4(0, 0, 0, (float)Tw));
        std::vector<float> sR, bed, sMid; int nx = 0;
        if (!run(cold, 2, sR, bed, nx, &warm, tS, &sMid)) { CHECK(false, "niveles creados y leidos"); return; }
        const double during = sMid.empty() ? 1e9 : sheet(sMid, bed, nx, 48.0, 208.0), after = sheet(sR, bed, nx, 48.0, 208.0);
        const double wantMelt = std::min(snow * tS, kMelt * Tw * (T - tS));
        std::printf("    nieve: lamina nevando %.5f m (cuajada %.3f m de agua) · tras %.0f s a %+.0f C %.5f m (fusion esperada %.5f m)\n",
                    during, snow * tS, T - tS, Tw, after, wantMelt);
        CHECK(during <= 0.05 * snow * tS, "nevando con frio no hay lamina de agua (la nieve cuaja)");
        CHECK(std::abs(after - wantMelt) <= 0.2 * wantMelt, "con calor la nieve funde por grados-dia (+-20 %)");
    }
}

// THE TORNADO, IN THE AIR AND ON THE WATER. (A) Air: `WeatherSystem::vortexWindAt` is a Rankine vortex.
// (B) Water: integrated 8 m root over a 10 m sea, 50 m/s vortex with a 40 m core, 90 s: water RISES in
// the core by the inverse barometer (ρ_air·v²/(ρ_water·g) = 0.31 m, ±35%), SPINS with the vortex, and
// far away stays at its level.
#include "Haruka/World/WeatherSystem.h"
void testLiquidTornado() {
    BEGIN("tornado: el viento del aire es un Rankine y el agua sube y gira bajo el (tromba)");
    {   // (A) el aire
        using WS = Haruka::World::WeatherSystem;
        WS::Vortex v;
        v.dir = glm::dvec3(0, 1, 0); v.coreRadiusM = 60.0; v.windMS = 50.0f; v.spin = 1.0f; v.topM = 1500.0f;
        const double R = 6.371e6;
        auto at = [&](double r, float alt) {   // el punto a r metros del eje, hacia +x del polo
            const double a = r / R;
            return WS::vortexWindAt(v, glm::dvec3(std::sin(a), std::cos(a), 0.0), R, alt);
        };
        auto tang = [&](double r, float alt) { return std::abs(at(r, alt).z); };   // en +x desde el polo, el tangencial va en z
        const double vc = tang(60.0, 100.0), v2 = tang(120.0, 100.0), v0 = tang(0.5, 100.0), vin = tang(30.0, 100.0);
        const glm::dvec3 w60 = at(60.0, 10.0);
        const double radial = w60.x;   // + = hacia fuera (+x)
        const double up0 = at(0.5, 300.0).y, above = glm::length(at(60.0, 1600.0));
        std::printf("    aire: tangencial en el nucleo %.1f m/s (del vortice %.0f) · a 2 nucleos %.1f · a medio nucleo %.1f · en el eje %.2f · radial a ras %.1f m/s · sube en el eje %.1f m/s · sobre el techo %.2f m/s\n",
                    vc, (double)v.windMS, v2, vin, v0, radial, up0, above);
        CHECK(std::abs(vc - v.windMS) <= 0.05 * v.windMS, "aire: el tangencial maximo es el del vortice en el radio del nucleo (+-5 %)");
        CHECK(std::abs(v2 - 0.5 * v.windMS) <= 0.06 * v.windMS, "aire: a dos nucleos, la mitad (1/r)");
        CHECK(std::abs(vin - 0.5 * v.windMS) <= 0.06 * v.windMS, "aire: dentro del nucleo, solido rigido (a medio nucleo, la mitad)");
        CHECK(v0 < 1.0, "aire: en el eje no hay viento horizontal");
        CHECK(radial < -1.0, "aire: a ras de suelo entra hacia el eje");
        CHECK(up0 > 0.5 * v.windMS, "aire: en el nucleo sube");
        CHECK(above < 1e-6, "aire: sobre el techo de la nube no hay vortice");
    }
    {   // (B) el agua
        LiquidLevels::Config cfg;
        cfg.dxRoot = 8.0; cfg.nxRoot = 64; cfg.nzRoot = 64; cfg.maxLevels = 1;
        cfg.restY = 0.0; cfg.headroomM = 2.0; cfg.depthM = 10.0; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 32;
        cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
        cfg.bedY = [](double, double) { return -10.0; };
        cfg.integratedRoot = true; cfg.integratedShallow = true; cfg.forceIntegrated = true;
        cfg.rootOriginSea = glm::dvec2(0.0, 0.0);
        LiquidLevels lv;
        if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
        const double c0 = 256.0, rc = 40.0, vm = 50.0, T = 90.0, dtF = 1.0 / 60.0;
        const std::vector<glm::vec4> vort = { glm::vec4((float)c0, (float)c0, (float)rc, (float)vm) };   // + = de +x hacia −z
        for (double t = 0.0; t < T; t += dtF) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, 0.0);
            lv.setVortices(vort, 14.0f);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
            if (((int)(t / dtF)) % 120 == 0) pumpWindowEvents();
        }
        std::vector<float> sR;
        if (!lv.readSurfaceNow(0, sR)) { CHECK(false, "superficie leida"); return; }
        const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
        auto ringMean = [&](double r0, double r1) {
            double s = 0.0; int n = 0;
            for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                const double r = std::hypot((i + 0.5) * v.dx - c0, (k + 0.5) * v.dx - c0);
                if (r < r0 || r >= r1) continue;
                s += sR[(size_t)k * c.nx + i] + v.y0; ++n;
            }
            return n ? s / n : 0.0;
        };
        const double center = ringMean(0.0, 12.0), far = ringMean(180.0, 220.0), rise = center - far;
        const double want = 1.2 * vm * vm / (1000.0 * 9.81);   // Δp del eje (−ρ_aire·v²) en metros de agua
        // El giro: el tangencial medio de la superficie a r = 1-3 núcleos, con el signo del shader (+ = de +x hacia −z).
        double circ = 0.0; int nc = 0;
        if (v.velocity && v.velocity->size() >= (size_t)2 * c.nx * c.nz)
            for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) {
                const double dxp = (i + 0.5) * v.dx - c0, dzp = (k + 0.5) * v.dx - c0, r = std::hypot(dxp, dzp);
                if (r < rc || r > 3.0 * rc) continue;
                const size_t q = (size_t)k * c.nx + i;
                const double ux = (*v.velocity)[2 * q], uz = (*v.velocity)[2 * q + 1];
                circ += (ux * (dzp / r) - uz * (dxp / r)); ++nc;   // proyección sobre (r̂z, −r̂x)
            }
        circ = nc ? circ / nc : 0.0;
        std::printf("    agua: cota en el eje %+.3f m, a 200 m %+.3f m · sube %.3f m (barometro inverso %.3f m) · giro medio a 1-3 nucleos %+.3f m/s (+ = el del vortice)\n",
                    center, far, rise, want, circ);
        CHECK(std::abs(rise - want) <= 0.35 * want, "agua: sube en el nucleo lo del barometro inverso (+-35 %)");
        CHECK(circ > 0.005, "agua: gira en el sentido del vortice");
        CHECK(std::abs(far) <= 0.05, "agua: lejos se queda en su nivel (+-5 cm)");
    }
}

// DEEP SEA: the root as `LiquidSea` places it offshore (54 × 54 integrated columns of 245.76 m over
// 5 059 m depth, tall cells, sea at rest at the border): 60 s and its mean level stays at rest.
// `tide` (el caso del juego, `LiquidDeepRootGame`): raíz de 7,68 m y `depthM` 37 (~λ/2) — el hijo sale 3D con celdas altas — y al final la
// marea que desplaza las rejillas. (`LDR_DX`/`LDR_DEPTHM` cambian el de serie, para diagnosticar.)
// ── EL CASCO POR EL CAMINO DEL JUEGO (05-12): `LiquidLevels` con raíz integrada y un hijo 3D, el casco en el marco del mar ───────────────
// Lo que hace `LiquidSea`: el casco (12 × 6 m, 6 m de alto, quilla 3 m bajo el reposo) en coordenadas del mar con la celda que lo resuelve;
// los niveles lo llevan como sólido SOLO donde la celda llega (el hijo 3D de 1 m, no la raíz integrada de 2 m), leen su presión con la
// superficie (sin parar el frame) y la piel la integra con las coordenadas de cada nivel (y0, origen). Quieto: Arquímedes (±5 %).
void testLiquidLevelsHull() {
    BEGIN("niveles de liquido: un CASCO en el hijo 3D (no en la raíz integrada), su presión leída sin parar el frame = Arquímedes");
    using namespace Haruka::Physics;
    const double L = 12.0, B = 6.0, H = 6.0, T = 3.0;
    std::vector<RigidBody::CompoundBox> boxes(1);
    boxes[0].center = glm::dvec3(0.0, 0.5 * H, 0.0); boxes[0].halfExtents = glm::dvec3(0.5 * L, 0.5 * H, 0.5 * B);
    std::vector<RigidBody::HullPanel> panels;
    const auto segs = buildHullSegments(boxes, 0.25, nullptr, &panels);
    const Fluid::HullSolidMap map = Fluid::buildHullSolidMap(segs);
    LiquidLevels::Config cfg;
    const double dxR = 2.0;
    cfg.dxRoot = dxR; cfg.nxRoot = 48; cfg.nzRoot = 48; cfg.maxLevels = 2;
    cfg.restY = 0.0; cfg.headroomM = 3.0; cfg.depthM = 20.0; cfg.bandCells = 4; cfg.tallBand = 24; cfg.maxNy = 64;
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    cfg.bedY = [](double, double) { return -20.0; };
    cfg.integratedRoot = true; cfg.integratedShallow = true;
    cfg.rootBandM = 0.25 * 48 * dxR;
    cfg.rootOriginSea = glm::dvec2(-0.5 * 48 * dxR, -0.5 * 48 * dxR);
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    {
        std::vector<std::vector<LiquidLevels::Rect>> layout(2);
        layout[0] = { lv.view(0).rect };
        layout[1] = { LiquidLevels::Rect{ -16.0, -16.0, 16.0, 16.0 } };
        if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
    }
    LiquidLevels::HullSea h;
    h.solid.position = glm::vec3(0.0f, (float)-T, 0.0f);
    h.solid.mapOrigin = map.origin; h.solid.cell = map.cell; h.solid.nx = map.nx; h.solid.nz = map.nz; h.solid.map = &map.texels;
    h.resolveDx = std::min(0.5 * T, 0.25 * B);
    h.footMin = glm::dvec2(-0.5 * L, -0.5 * B); h.footMax = glm::dvec2(0.5 * L, 0.5 * B);
    const double dtF = 1.0 / 60.0;
    static const int s_secs = std::getenv("LLH_T") ? std::atoi(std::getenv("LLH_T")) : 20;   // (diagnóstico: segundos)
    for (int f = 0; f < 60 * s_secs; ++f) {
        const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
        std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
        lv.setRootColumns(eta, vel, 0.0);
        static const bool s_noHull = std::getenv("LLH_NOHULL") != nullptr;   // (diagnóstico: sin casco)
        lv.setForcing(glm::vec2(0.0f), {}, s_noHull ? std::vector<LiquidLevels::HullSea>{} : std::vector<LiquidLevels::HullSea>{ h });
        if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
        if (f % 120 == 0) pumpWindowEvents();
    }
    CHECK(lv.levelCount() == 2, "raíz + hijo");
    if (lv.levelCount() != 2) return;
    const LiquidLevels::View root = lv.view(0), child = lv.view(1);
    std::printf("    raíz %.2f m %s · hijo %.2f m %s · cascos: raíz %zu, hijo %zu · presión leída: raíz %zu, hijo %zu celdas\n",
                root.dx, root.integrated ? "integrada" : "3D", child.dx, child.integrated ? "integrado" : "3D",
                root.hulls->size(), child.hulls->size(), root.pressure->size(), child.pressure->size());
    if (std::getenv("LLH_DIAG")) {   // (diagnóstico) la cota del hijo bajo el casco y fuera, y la de la raíz
        double hi = 0, ho = 0; int ni = 0, no = 0;
        for (int k = 0; k < child.sim->config().nz; ++k) for (int i = 0; i < child.sim->config().nx; ++i) {
            const double xs = child.originSea.x + (i + 0.5) * child.dx, zs = child.originSea.y + (k + 0.5) * child.dx;
            const double e = (*child.surface)[(size_t)k * child.sim->config().nx + i] + child.y0;
            if (std::abs(xs) < 0.5 * L - 1 && std::abs(zs) < 0.5 * B - 1) { hi += e; ++ni; } else { ho += e; ++no; }
        }
        const auto& rc = root.sim->config(); double rs = 0; int rn = 0;
        for (size_t q = 0; q < root.surface->size(); ++q) { rs += (*root.surface)[q] + root.y0; ++rn; (void)rc; }
        std::printf("      [diag] hijo bajo el casco %+.3f m (%d) · hijo fuera %+.3f m (%d) · raíz media %+.3f m · y0 hijo %.2f\n",
                    ni ? hi / ni : 0.0, ni, no ? ho / no : 0.0, no, rn ? rs / rn : 0.0, child.y0);
    }
    CHECK(root.hulls->empty() && child.hulls->size() == 1, "el casco va solo al nivel que lo resuelve (el hijo 3D de 1 m)");
    CHECK(!child.pressure->empty(), "su presión llega a la CPU con la superficie");
    if (child.pressure->empty()) return;
    const auto& cc = child.sim->config();
    Fluid::PressureGrid g; g.nx = cc.nx; g.ny = cc.ny; g.nz = cc.nz; g.dx = (float)child.dx;
    g.pa = child.pressure->data(); g.types = child.cellTypes->data();
    glm::dvec3 F(0.0); int bad = 0;
    for (const auto& pn : panels) {
        const glm::dvec3 ps = glm::dvec3(h.solid.position) + glm::dvec3(pn.center);   // marco del mar (sin giro)
        const glm::dvec3 q(ps.x - child.originSea.x, ps.y - child.y0, ps.z - child.originSea.y);
        const double p = Fluid::sampleLiquidPressure(g, q, glm::dvec3(pn.normal));
        if (!std::isfinite(p)) { ++bad; continue; }
        F += -glm::dvec3(pn.normal) * (p * pn.area);
    }
    // La superficie de verdad: la del hijo lejos del casco (a más de 4 m de su planta).
    double es = 0.0; int en = 0;
    for (int k = 0; k < cc.nz; ++k) for (int i = 0; i < cc.nx; ++i) {
        const double xs = child.originSea.x + (i + 0.5) * child.dx, zs = child.originSea.y + (k + 0.5) * child.dx;
        if (std::abs(xs) < 0.5 * L + 4.0 && std::abs(zs) < 0.5 * B + 4.0) continue;
        if (std::abs(xs) > 12.0 || std::abs(zs) > 12.0) continue;
        es += (*child.surface)[(size_t)k * cc.nx + i] + child.y0; ++en;
    }
    const double eta = en ? es / en : 0.0, sub = eta + T, arch = 1025.0 * 9.81 * L * B * sub;
    std::printf("    empuje %.0f kN · Arquímedes %.0f kN (%.2f m bajo la superficie %+.3f) · %+.1f %% · lateral %.1f kN · %d caras sin presión\n",
                F.y * 1e-3, arch * 1e-3, sub, eta, 100.0 * (F.y - arch) / arch, std::hypot(F.x, F.z) * 1e-3, bad);
    // 05-12: sin la cota BAJO LA TAPA (la carga de presión del agua bajo el casco, `P_ETA`), las columnas del casco leían la quilla, el lazo
    // de nivel veía un agujero y metía agua: +0,33 m alrededor del casco.
    double under = 0.0; int nu = 0;
    for (int k = 0; k < cc.nz; ++k) for (int i = 0; i < cc.nx; ++i) {
        const double xs = child.originSea.x + (i + 0.5) * child.dx, zs = child.originSea.y + (k + 0.5) * child.dx;
        if (std::abs(xs) < 0.5 * L - 1 && std::abs(zs) < 0.5 * B - 1) { under += (*child.surface)[(size_t)k * cc.nx + i] + child.y0; ++nu; }
    }
    under = nu ? under / nu : 0.0;
    std::printf("    cota alrededor %+.3f m · bajo el casco (la de su presión) %+.3f m\n", eta, under);
    CHECK(std::abs(eta) < 0.03, "el agua alrededor del casco sigue al nivel de su padre (±3 cm)");
    CHECK(std::abs(under - eta) < 0.05, "bajo el casco la cota es la de su presión: la de alrededor (±5 cm)");
    CHECK(bad == 0, "todas las caras tienen presión");
    CHECK(std::abs(F.y - arch) < 0.05 * arch, "quieto: el empuje por la presión del juego es Arquímedes (±5 %)");
    CHECK(std::hypot(F.x, F.z) < 0.03 * arch, "sin fuerza de lado");
}

// ── LO QUE CUESTA DE VERDAD LA CELDA DEL CASCO (06-12, medida): ¿cabe un hijo de 0,48 m bajo 1,92 m a 46 m de fondo? ───────────────
// El plan del juego (`liquid_levels_plan_hull_dump`) cree que la cadena 0,96 + 0,48 m alrededor de la lancha cuesta 1,1-2,5 veces el plan
// entero, pero nunca ha medido niveles tan finos: su peso por celda es extrapolado. Aquí la disposición del juego (raíz integrada 7,68 m,
// 3,84 m en 92 m, 1,92 m en 46 m) sin y con 0,96 m (36 m) + 0,48 m (25 m) y un casco de lancha (10 × 3 m, calado 0,4 m), y los ms de GPU
// por frame de cada profundidad (tramos `liquido.L<d>`, sumados una vez por frame medido). Solo mide (sin comprobación de ms): `LLC_T` s.
void testLiquidLevelsHullCost() {
    BEGIN("niveles de liquido: lo que cuesta en la GPU la celda que resuelve un casco de lancha (0,96 + 0,48 m bajo 1,92 m)");
    using namespace Haruka::Physics;
    const double Lh = 10.0, Bh = 3.0, Hh = 1.5, T = 0.4;
    std::vector<RigidBody::CompoundBox> boxes(1);
    boxes[0].center = glm::dvec3(0.0, 0.5 * Hh, 0.0); boxes[0].halfExtents = glm::dvec3(0.5 * Lh, 0.5 * Hh, 0.5 * Bh);
    const auto segs = buildHullSegments(boxes, 0.1, nullptr, nullptr);
    const Fluid::HullSolidMap map = Fluid::buildHullSolidMap(segs);
    static const int s_secs = std::getenv("LLC_T") ? std::atoi(std::getenv("LLC_T")) : 12;
    double res[2][LiquidLevels::kMaxDepths]{}; int stepsPerFrame[2][LiquidLevels::kMaxDepths]{};
    double frameMs[2]{};
    for (int variant = 0; variant < 2; ++variant) {
        LiquidLevels::Config cfg;
        const double dxR = 7.68;
        cfg.dxRoot = dxR; cfg.nxRoot = 48; cfg.nzRoot = 48; cfg.maxLevels = 5;
        cfg.restY = 0.0; cfg.headroomM = 3.0; cfg.depthM = 46.0; cfg.bandCells = 4; cfg.tallBand = 24; cfg.maxNy = 64;
        cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;   // la presión del juego (`LiquidSea`)
        cfg.bedY = [](double, double) { return -46.0; };
        cfg.integratedRoot = true; cfg.integratedShallow = true;
        cfg.rootBandM = 0.25 * 48 * dxR;
        cfg.rootOriginSea = glm::dvec2(-0.5 * 48 * dxR, -0.5 * 48 * dxR);
        LiquidLevels lv;
        if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
        std::vector<std::vector<LiquidLevels::Rect>> layout(variant ? 5 : 3);
        layout[0] = { lv.view(0).rect };
        layout[1] = { LiquidLevels::Rect{ -46.08, -46.08, 46.08, 46.08 } };
        layout[2] = { LiquidLevels::Rect{ -23.04, -23.04, 23.04, 23.04 } };
        if (variant) {
            layout[3] = { LiquidLevels::Rect{ -18.24, -18.24, 18.24, 18.24 } };
            layout[4] = { LiquidLevels::Rect{ -12.48, -12.48, 12.48, 12.48 } };
        }
        if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
        LiquidLevels::HullSea h;
        h.solid.position = glm::vec3(0.0f, (float)-T, 0.0f);
        h.solid.mapOrigin = map.origin; h.solid.cell = map.cell; h.solid.nx = map.nx; h.solid.nz = map.nz; h.solid.map = &map.texels;
        h.resolveDx = 0.5;
        h.footMin = glm::dvec2(-0.5 * Lh, -0.5 * Bh); h.footMax = glm::dvec2(0.5 * Lh, 0.5 * Bh);
        const double dtF = 1.0 / 60.0;
        uint64_t lastId = 0; int measured = 0, withScopes = 0;
        double acc[LiquidLevels::kMaxDepths]{}; int cnt[LiquidLevels::kMaxDepths]{}; double all = 0.0;
        std::map<std::string, double> passes;
        for (int f = 0; f < 60 * s_secs; ++f) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, 0.0);
            lv.setForcing(glm::vec2(0.0f), {}, { h });
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
            if (f % 120 == 0) pumpWindowEvents();
            if (f < 60 * 4) continue;   // los 4 primeros s: arranque (cebado, lectura)
            const uint64_t id = g_dev->gpuScopesFrame();
            ++measured;
            if (id == 0 || id == lastId) continue;
            lastId = id; ++withScopes;
            int cur = -1;   // los tramos internos (`apic.*`, `pase.*`) van detrás del de su nivel en la lista
            for (const auto& sc : g_dev->gpuScopes()) {
                bool lvl = false;
                for (int d = 0; d < LiquidLevels::kMaxDepths; ++d)
                    if (sc.name == std::string("liquido.L") + std::to_string(d)) { acc[d] += sc.ms; ++cnt[d]; all += sc.ms; cur = d; lvl = true; }
                if (!lvl && cur == 4) passes[sc.name] += sc.ms;
            }
        }
        // ms por frame = lo de los tramos (cada frame medido, una vez) / frames corridos. Si la GPU no devolvió algún frame, se queda corto:
        // por eso se imprime cuántos frames trajeron tramos.
        const int framesRead = std::max(1, measured);
        for (int d = 0; d < 5; ++d) { res[variant][d] = acc[d] / framesRead; stepsPerFrame[variant][d] = cnt[d]; }
        frameMs[variant] = all / framesRead;
        std::printf("    %s: %.3f ms de GPU por frame (%d frames)\n", variant ? "con 0,96 + 0,48 m" : "hasta 1,92 m (el juego)", frameMs[variant], framesRead);
        std::printf("      (%d de esos frames trajeron tramos de la GPU)\n", withScopes);
        for (int d = 0; d < (variant ? 5 : 3); ++d) {
            const LiquidLevels::View w = lv.view(d);
            const auto& c = w.sim->config();
            std::printf("      L%d %.2f m %s %dx%dx%d: %.3f ms/frame · %d pasos medidos (%.2f por frame) · %.3f ms por paso\n", d, w.dx,
                        w.integrated ? "int" : "3D", c.nx, c.ny, c.nz, res[variant][d], cnt[d], (double)cnt[d] / framesRead,
                        cnt[d] ? acc[d] / cnt[d] : 0.0);
        }
        if (variant) {
            std::vector<std::pair<double, std::string>> top;
            for (const auto& kv : passes) top.push_back({ kv.second, kv.first });
            std::sort(top.rbegin(), top.rend());
            std::printf("      L4 por tramo (ms por paso, tramos tras el de L4):");
            for (size_t q = 0; q < top.size() && q < 14; ++q) std::printf(" %s %.2f ·", top[q].second.c_str(), top[q].first / std::max(cnt[4], 1));
            std::printf("\n");
            const LiquidLevels::View fine = lv.view(4);
            std::printf("      el casco va a %zu nivel(es); en el de 0,48 m: %s\n", (size_t)0 + (lv.view(3).hulls ? lv.view(3).hulls->size() : 0)
                        + (fine.hulls ? fine.hulls->size() : 0), fine.hulls && !fine.hulls->empty() ? "sí" : "NO");
        }
    }
    std::printf("    la cadena 0,96 + 0,48 m añade %.3f ms por frame (presupuesto High 7,5)\n", frameMs[1] - frameMs[0]);
    CHECK(frameMs[1] > 0.0, "se midió");
}

static void liquidDeepRootCase(const char* title, double dxR, double depthM, bool tide) {
    BEGIN(title);
    LiquidLevels::Config cfg;
    const double s_dxR = dxR;
    cfg.dxRoot = s_dxR; cfg.nxRoot = 54; cfg.nzRoot = 54; cfg.maxLevels = 2;
    if (tide) cfg.followHystRows = 0;   // la rejilla sigue a la superficie fila a fila: la marea de abajo la desplaza (el caso que se prueba)
    const double s_depthM = depthM;
    cfg.restY = 0.0; cfg.headroomM = 3.0; cfg.depthM = s_depthM; cfg.bandCells = 4; cfg.tallBand = 24; cfg.maxNy = 64;
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    static const double s_bed = std::getenv("LDR_BED") ? std::atof(std::getenv("LDR_BED")) : -5059.0;   // (diagnóstico)
    cfg.bedY = [](double, double) { return s_bed; };
    cfg.integratedRoot = true; cfg.integratedShallow = true;
    cfg.rootBandM = std::min(2.0 * 50.0, 0.25 * 54 * s_dxR);
    cfg.rootOriginSea = glm::dvec2(-0.5 * 54 * s_dxR, -0.5 * 54 * s_dxR);
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    const double dtF = 1.0 / 60.0;
    auto mean = [&](double& lo, double& hi) {
        std::vector<float> sR;
        if (!lv.readSurfaceNow(0, sR)) return 1e9;
        const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
        double s = 0.0; int n = 0; lo = 1e9; hi = -1e9;
        for (int k = 6; k < c.nz - 6; ++k) for (int i = 6; i < c.nx - 6; ++i) {
            const double e = sR[(size_t)k * c.nx + i] + v.y0; s += e; ++n; lo = std::min(lo, e); hi = std::max(hi, e);
        }
        return s / n;
    };
    for (int sec = 0; sec <= 60; ++sec) {
        for (int f = 0; f < 60 && sec < 60; ++f) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            // (diagnóstico: `LDR_BAND` = la cota de fuera, como la marea del juego; `LDR_TIDE` = la aceleración de marea m/s² en x)
            static const double s_band = std::getenv("LDR_BAND") ? std::atof(std::getenv("LDR_BAND")) : 0.0;
            static const double s_tide = std::getenv("LDR_TIDE") ? std::atof(std::getenv("LDR_TIDE")) : 0.0;
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(s_band - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, s_band);
            if (s_tide != 0.0) lv.setBodyAccel(glm::vec3((float)s_tide, 0.0f, 0.0f));
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
        }
        pumpWindowEvents();
        if (sec % 10 == 0) {
            double lo, hi; const double m = mean(lo, hi);
            std::printf("    t %2d s: nivel medio %+.3f m (min %+.3f, max %+.3f) · y0 %.1f · dt %.3f · simulado %.1f s\n", sec, m, lo, hi, lv.view(0).y0, lv.view(0).sim->config().dt, lv.view(0).sim->simTime());
        }
    }
    // AND A 3D CHILD over that depth (the plan makes them 3D offshore): it must have WATER.
    {
        std::vector<std::vector<LiquidLevels::Rect>> layout(2);
        layout[0] = { lv.view(0).rect };
        const double cx = 0.0, half = 4 * s_dxR;
        layout[1] = { LiquidLevels::Rect{ cx - half, cx - half, cx + half, cx + half } };
        if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
        static const int s_childS = std::getenv("LDR_CHILD_T") ? std::atoi(std::getenv("LDR_CHILD_T")) : 20;   // (diagnóstico: s del hijo)
        double swumWorst = 0.0; int swumWorstF = -1, swumWorstL = -1;
        for (int f = 0; f < 60 * s_childS; ++f) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, 0.0);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
            if (f % 120 == 0) pumpWindowEvents();
            // LA COTA QUE SE NADA (la del dibujo + `y0`, la de `LiquidSea::publishOwner` y la consola `ola`) EN CADA FRAME, en cada nivel: en calma,
            // cerca del reposo. 05-12: al moverse la rejilla (`followSurface`) quedaba la de la y local de antes con el `y0` nuevo — filas enteras
            // (+24 m en el juego al nacer un 3D).
            for (int li = 0; li < lv.levelCount(); ++li) {
                const LiquidLevels::View vd = lv.view(li);
                if (!vd.sim || !vd.drawSurface || vd.drawSurface->size() != vd.sim->config().bed.size()) continue;
                const auto& bd = vd.sim->config().bed;
                for (size_t q = 0; q < bd.size(); ++q)
                    if ((*vd.drawSurface)[q] > bd[q] + 0.01f) {
                        const double e = (double)(*vd.drawSurface)[q] + vd.y0;
                        if (std::abs(e) > std::abs(swumWorst)) { swumWorst = e; swumWorstF = f; swumWorstL = li; }
                    }
            }
            static const bool s_trace = std::getenv("LDR_TRACE") != nullptr;
            if (s_trace && f % 60 == 0 && lv.levelCount() > 1) {   // (diagnóstico) la cota media del hijo en el tiempo
                std::vector<float> sT;
                const LiquidLevels::View vt = lv.view(1);
                if (lv.readSurfaceNow(1, sT)) {
                    double sm = 0.0, si = 0.0; int nm = 0, ni = 0;
                    const auto& ct = vt.sim->config();
                    for (int k = 0; k < ct.nz; ++k) for (int i = 0; i < ct.nx; ++i) {
                        const size_t q = (size_t)k * ct.nx + i;
                        if (sT[q] <= ct.bed[q] + 0.05f) continue;
                        sm += sT[q] + vt.y0; ++nm;
                        if (i >= 5 && k >= 5 && i < ct.nx - 5 && k < ct.nz - 5) { si += sT[q] + vt.y0; ++ni; }   // el interior (lo que mide el lazo)
                    }
                    std::printf("    hijo t %4.1f s: cota media %+.4f m (%d mojadas) · interior %+.4f m\n", f * dtF, nm ? sm / nm : 0.0, nm, ni ? si / ni : 0.0);
                    // (diagnóstico) LOS CONTADORES DE MASA del hijo, acumulados (partículas; las de las celdas altas en masa)
                    ApicFluid::MassCounters mc;
                    if (const_cast<ApicFluid*>(vt.sim)->readMassCounters(mc))
                        std::printf("      masa: borde +%lld/-%lld · remuestreo +%lld/-%lld · celda alta crédito %.0f perdido %.0f sembrado %.0f\n",
                                    (long long)mc.edgeIn, (long long)mc.edgeOut, (long long)mc.resampleAdd, (long long)mc.resampleRemove,
                                    mc.tallCredit, mc.tallLost, mc.tallSeeded);
                    // (diagnóstico, `LDR_RHO=1`) LA DENSIDAD QUE VE LA COMPRESIÓN (`nodeRho`, el campo de `readField`) por fila de nodos: media en
                    // los nodos del interior (a 3+ del borde) y en los del borde (a 0-1), y el máximo del interior.
                    static const bool s_rho = std::getenv("LDR_RHO") != nullptr;
                    std::vector<float> fld;
                    if (s_rho && (f == 60 || f == 180 || f == 720) && const_cast<ApicFluid*>(vt.sim)->readField(fld)) {
                        const glm::ivec3 fd = vt.sim->fieldDims();
                        std::printf("      densidad por fila (j: interior media/max · borde media), reposo en la fila %.1f:\n", (0.0 - vt.y0) / ct.dx);
                        for (int j = fd.y - 1; j >= 0; --j) {
                            double sI = 0.0, mI = 0.0, sE = 0.0; int nI = 0, nE = 0;
                            for (int k = 0; k < fd.z; ++k) for (int i = 0; i < fd.x; ++i) {
                                const float r = fld[(size_t)i + (size_t)fd.x * ((size_t)j + (size_t)fd.y * k)];
                                const int dEdge = std::min(std::min(i, fd.x - 1 - i), std::min(k, fd.z - 1 - k));
                                if (dEdge >= 3) { sI += r; mI = std::max(mI, (double)r); ++nI; }
                                else if (dEdge <= 1) { sE += r; ++nE; }
                            }
                            std::printf("        j %2d: %.3f / %.3f · %.3f\n", j, nI ? sI / nI : 0.0, mI, nE ? sE / nE : 0.0);
                        }
                    }
                }
            }
        }
        if (lv.levelCount() > 1) {
            std::vector<float> sC;
            const LiquidLevels::View vc = lv.view(1); const auto& cc = vc.sim->config();
            int wet = 0, n = 0; double sum = 0.0;
            if (lv.readSurfaceNow(1, sC))
                for (size_t q = 0; q < sC.size(); ++q) { ++n; if (sC[q] > cc.bed[q] + 0.05f) { ++wet; sum += sC[q] + vc.y0; } }
            std::printf("    hijo %s de %.2f m (ny %d, banda alta %d, y0 %.1f): %d de %d columnas mojadas · cota media %+.3f m\n",
                        vc.integrated ? "integrado" : "3D", vc.dx, cc.ny, cc.tallCellBand, vc.y0, wet, n, wet ? sum / wet : 0.0);
            CHECK(wet > 0.9 * n, "el hijo en alta mar tiene agua (no nace seco)");
            CHECK(wet && std::abs(sum / wet) < 0.3, "y a su nivel (+-0,3 m)");
        } else CHECK(false, "hijo creado");
        std::printf("    la cota que se nada, la peor en todos los frames: %+.3f m (nivel %d, frame %d)\n", swumWorst, swumWorstL, swumWorstF);
        CHECK(std::abs(swumWorst) < 1.0, "la cota que se nada (la del dibujo) nunca se aparta 1 m del reposo");
    }
    double lo, hi; const double m = mean(lo, hi);
    static const double s_bandC = std::getenv("LDR_BAND") ? std::atof(std::getenv("LDR_BAND")) : 0.0;
    CHECK(std::abs(m - s_bandC) < 0.05, "el nivel medio se queda en el de fuera (5 cm)");
    CHECK(hi - lo < 0.5, "y plano (menos de 0,5 m entre el mas alto y el mas bajo)");
    if (tide) {
        // Y CON LA REJILLA MOVIÉNDOSE (05-12, el +24 m de `ola` al nacer un 3D en el juego, y "muchos vértices"): el mar de fuera baja 20 m
        // (20 s de bajada y 40 de espera; debajo hay sitio, la celda alta) y los niveles lo siguen desplazando su rejilla (`followSurface`,
        // de 5+ filas a la vez). En cada frame y nivel: la cota del dibujo (la que se nada, `LiquidSea::publishOwner`) frente a la física
        // del MISMO nivel (mismo `y0`), a menos de 1 m; y nunca una del dibujo sin la física detrás (lo que quedaba al desplazarse: la de
        // la y local de antes con el `y0` nuevo — filas enteras).
        double drawWorst = 0.0; int drawWorstF = -1, drawWorstL = -1, shifts = 0, staleFrames = 0;
        double y0Prev[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        for (int f = 0; f < 60 * 60; ++f) {
            const double outside = -20.0 * std::min(f / (60.0 * 20.0), 1.0);
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(outside - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, outside);
            // Y NACE UN HIJO NUEVO con el mar ya abajo: su rejilla sale respecto al reposo (`restY`), filas por encima del agua — se tiene que
            // desplazar justo al nacer (como en el juego, donde el mar local no es el reposo).
            if (f == 60 * 45) {
                std::vector<std::vector<LiquidLevels::Rect>> lay(2);
                lay[0] = { lv.view(0).rect };
                const double half = 4 * s_dxR, cx2 = 2 * s_dxR;
                lay[1] = { LiquidLevels::Rect{ cx2 - half, cx2 - half, cx2 + half, cx2 + half } };
                if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, lay); g_dev->endFrame(); }
                for (double& y : y0Prev) y = 0.0;
            }
            if (Context* x = g_dev->beginFrame()) { lv.step(x, dtF); g_dev->endFrame(); }
            if (f % 120 == 0) pumpWindowEvents();
            for (int li = 0; li < lv.levelCount() && li < 8; ++li) {
                const LiquidLevels::View vd = lv.view(li);
                if (!vd.sim) continue;
                if (f > 0 && y0Prev[li] != 0.0 && vd.y0 != y0Prev[li]) ++shifts;
                y0Prev[li] = vd.y0;
                const auto& bd = vd.sim->config().bed;
                const bool hasDraw = vd.drawSurface && vd.drawSurface->size() == bd.size();
                const bool hasPhys = vd.surface && vd.surface->size() == bd.size();
                if (hasDraw && !hasPhys) { ++staleFrames; continue; }
                if (!hasDraw || !hasPhys) continue;
                double sd = 0.0, sp = 0.0; int n = 0;
                for (size_t q = 0; q < bd.size(); ++q)
                    if ((*vd.surface)[q] > bd[q] + 0.01f && (*vd.drawSurface)[q] > bd[q] + 0.01f) { sd += (*vd.drawSurface)[q]; sp += (*vd.surface)[q]; ++n; }
                if (!n) continue;
                const double e = (sd - sp) / n;
                if (std::abs(e) > std::abs(drawWorst)) { drawWorst = e; drawWorstF = f; drawWorstL = li; }
            }
        }
        std::printf("    marea de -20 m: %d desplazamientos de rejilla · dibujo frente a física (media por nivel), la peor: %+.3f m (nivel %d, frame %d) · "
                    "%d frames con dibujo sin física\n", shifts, drawWorst, drawWorstL, drawWorstF, staleFrames);
        CHECK(shifts > 0, "con la marea, las rejillas se desplazan (el caso se prueba)");
        CHECK(std::abs(drawWorst) < 1.0 && staleFrames == 0, "y la cota que se nada va con la física de su nivel (nunca filas enteras, nunca la de antes del desplazamiento)");
    }
}
void testLiquidDeepRoot() {
    liquidDeepRootCase("liquido: raiz integrada en mar profundo (5 km) se queda en su nivel",
                       std::getenv("LDR_DX") ? std::atof(std::getenv("LDR_DX")) : 245.76, std::getenv("LDR_DEPTHM") ? std::atof(std::getenv("LDR_DEPTHM")) : 200.0, false);
}
// EL CASO DEL JUEGO (05-12): el hijo 3D de 3,84 m con celdas altas sobre 5 km — la cúpula al nacer (el emisor del borde en las celdas solo
// rejilla) y la cota que se nada al desplazarse la rejilla (el +24 m de `ola`, los picos de vértices).
void testLiquidDeepRootGame() {
    liquidDeepRootCase("liquido: hijo 3D con celdas altas en mar profundo (raiz 7,68 m) — nace a su nivel y la cota que se nada sigue a la rejilla", 7.68, 37.0, true);
}

void testLiquidLevelsCoastWet() {
    BEGIN("liquido: la costa bajo el nivel del mar tiene agua en los niveles finos (no se corta por la celda gruesa)");
    const double dxR = 16.0, xs = 8.0 + 16.0 * 6 - 2.0;   // la orilla, 2 m antes del centro de la celda 6 de la raíz (x 104)
    LiquidLevels::Config cfg;
    cfg.dxRoot = dxR; cfg.nxRoot = 16; cfg.nzRoot = 8; cfg.maxLevels = 4;
    cfg.restY = 0.0; cfg.headroomM = 2.0; cfg.depthM = 12.0; cfg.bandCells = 4; cfg.tallBand = 0; cfg.maxNy = 48;
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    cfg.bedY = [=](double x, double) { return std::clamp((x - xs) / 10.0, -10.0, 3.0); };
    cfg.integratedRoot = true; cfg.integratedShallow = true;
    cfg.rootOriginSea = glm::dvec2(0.0, 0.0);
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    // La raíz da unos pasos sola (en el juego los finos nacen cuando la raíz ya tiene su cota: de ella se siembran).
    const double frame = 1.0 / 60.0;
    auto stepFrames = [&](int n) {
        for (int f = 0; f < n; ++f) {
            const LiquidLevels::View v = lv.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            lv.setRootColumns(eta, vel, 0.0);
            if (Context* x = g_dev->beginFrame()) { lv.step(x, frame); g_dev->endFrame(); }
            if (f % 60 == 0) pumpWindowEvents();
        }
    };
    stepFrames(120);
    std::vector<std::vector<LiquidLevels::Rect>> layout(4);
    layout[0] = { lv.view(0).rect };
    layout[1] = { LiquidLevels::Rect{ 32.0, 16.0, 224.0, 112.0 } };
    layout[2] = { LiquidLevels::Rect{ 64.0, 32.0, 192.0, 96.0 } };
    layout[3] = { LiquidLevels::Rect{ 80.0, 40.0, 128.0, 88.0 } };
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
    if (lv.levelCount() != 4) { CHECK(false, "cuatro niveles"); return; }
    for (int L = 0; L < 4; ++L) std::printf("    nivel %d: celda %.0f m, %s\n", L, lv.view(L).dx, lv.view(L).integrated ? "integrado" : "3D");
    stepFrames(20 * 60);
    int wet = 0, dry = 0; double worst = 1e9, worstX = 0.0;
    for (int L = 1; L < 4; ++L) {
        std::vector<float> sC;
        if (!lv.readSurfaceNow(L, sC)) { CHECK(false, "superficie leída"); return; }
        const LiquidLevels::View v = lv.view(L); const auto& c = v.sim->config();
        const int k = c.nz / 2;
        std::printf("    nivel %d, fila central, calado de agua / calado bajo el reposo (m) desde x %.0f:", L, v.originSea.x);
        for (int i = 0; i < c.nx; ++i) {
            const double x = v.originSea.x + (i + 0.5) * v.dx, bed = cfg.bedY(x, 0.0);
            if (bed > 0.3 || bed < -3.0) continue;
            const double surf = sC[(size_t)k * c.nx + i] + v.y0, h = std::max(surf - bed, 0.0), want = -bed;
            std::printf(" %.0f:%.2f/%.2f", x, h, std::max(want, 0.0));
            if (L == 3 && want > 0.15) {
                if (h >= 0.5 * want) ++wet; else ++dry;
                if (h / want < worst) { worst = h / want; worstX = x; }
            }
        }
        std::printf("\n");
    }
    std::printf("    nivel más fino: %d columnas bajo el mar con agua, %d SECAS · la peor %.0f %% en x %.0f (orilla en x %.0f)\n", wet, dry, 100.0 * worst, worstX, xs);
    CHECK(wet > 0 && dry == 0, "ninguna columna bajo el nivel del mar seca en el nivel más fino");
    // PARTE 2 — LA ORILLA DENTRO DE LA CELDA (lo que se vio en el juego: borde recto con una pared y arena SECA bajo el nivel del mar). Solo
    // la raíz integrada de 16 m, con un lecho = pendiente 1:40 + un rizado de arena de 16 m (±0,8 m) que deja el CENTRO de cada columna alto:
    // columnas "secas" por su centro con la mayor parte de la celda bajo el mar. Lo que fija: donde la tendencia del lecho está > 0,3 m bajo el
    // reposo, la cota que se DIBUJA y se nada (`View::drawSurface`) es la del mar (±5 cm), no "nada".
    {
        const double xs2 = 150.0, kPi = 3.141592653589793;
        LiquidLevels::Config c2 = cfg;
        c2.maxLevels = 1; c2.nxRoot = 16; c2.nzRoot = 8;
        auto trend = [=](double x) { return (x - xs2) / 40.0; };
        c2.bedY = [=](double x, double) { return std::clamp(trend(x) + 0.8 * std::cos(2.0 * kPi * (x - 8.0) / 16.0), -10.0, 3.0); };
        LiquidLevels l2;
        if (!l2.init(g_dev, c2)) { CHECK(false, "raíz sola creada"); return; }
        for (int f = 0; f < 600; ++f) {
            const LiquidLevels::View v = l2.view(0); const auto& c = v.sim->config();
            std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
            l2.setRootColumns(eta, vel, 0.0);
            if (Context* x = g_dev->beginFrame()) { l2.step(x, frame); g_dev->endFrame(); }
            if (f % 60 == 0) pumpWindowEvents();
        }
        const LiquidLevels::View v = l2.view(0); const auto& c = v.sim->config();
        int good = 0, bad = 0;
        std::printf("    raíz sola, fila central: x (tendencia del lecho, lecho en el centro) -> cota dibujada (m):");
        if (!v.drawSurface || v.drawSurface->size() < (size_t)c.nx * c.nz) { CHECK(false, "cota del dibujo leída"); return; }
        const int k = c.nz / 2;
        for (int i = 0; i < c.nx; ++i) {
            const double x = v.originSea.x + (i + 0.5) * v.dx, d = (*v.drawSurface)[(size_t)k * c.nx + i] + v.y0;
            std::printf(" %.0f(%+.1f,%+.1f)->%+.2f", x, trend(x), c2.bedY(x, 0.0), d);
            if (trend(x) < -0.3 && trend(x) > -3.0) { if (std::abs(d) <= 0.05) ++good; else ++bad; }
        }
        std::printf("\n    columnas con la celda mayormente bajo el mar: %d con la cota del mar, %d SIN agua dibujada\n", good, bad);
        CHECK(good > 0 && bad == 0, "la orilla dentro de la celda: cota del mar donde la celda está mayormente bajo él");
    }
}

// LA OPCIÓN C CON LOS NÚMEROS DEL JUEGO (21-11, en el juego los niveles 3D bajo uno integrado no pintaban agua y el jugador se hundía):
// padre integrado de 7,68 m, hijo 3D de 3,84 m con CELDAS ALTAS (banda 24, fondo móvil), mar de 13,3 m en calma, `depthM` 36,5 y 3 m de aire
// (lo que pone `LiquidSea` con λ 73 m). A los 10 s el hijo tiene agua en todas sus columnas y su cota media es la del reposo (±5 cm).
void testLiquidLevelsIntegratedGameLike() {
    BEGIN("liquido opcion C, numeros del juego: hijo 3D (3,84 m, celdas altas) bajo un padre integrado (7,68 m) tiene agua y su cota");
    LiquidLevels::Config cfg;
    // `LVG_ROOT_DX` (diagnóstico): otra celda de raíz (con 30,72 el hijo de 15,36 sale INTEGRADO por fondo: 13,3 m < 3 celdas).
    static const double s_dxr = std::getenv("LVG_ROOT_DX") ? std::atof(std::getenv("LVG_ROOT_DX")) : 7.68;
    cfg.dxRoot = s_dxr; cfg.nxRoot = 24; cfg.nzRoot = 24; cfg.maxLevels = 2;
    cfg.restY = 0.0; cfg.headroomM = 3.0; cfg.depthM = 36.5; cfg.bandCells = 4; cfg.tallBand = 24; cfg.maxNy = 64;
    cfg.base.pressureIters = 4; cfg.base.pressureMgCycles = 3;
    cfg.bedY = [](double, double) { return -13.3; };
    cfg.integratedRoot = true; cfg.integratedShallow = true;
    cfg.rootOriginSea = glm::dvec2(-12.0 * s_dxr, -12.0 * s_dxr);
    static const bool s_resid = std::getenv("LVG_RESID") != nullptr;   // diagnóstico: el residuo de la presión del hijo cada 2 s
    cfg.base.measureResidual = s_resid;
    if (const char* e = std::getenv("LVG_PI")) cfg.base.pressureIters = std::atoi(e);      // diagnóstico: más vueltas de presión
    if (const char* e = std::getenv("LVG_MG")) cfg.base.pressureMgCycles = std::atoi(e);
    LiquidLevels lv;
    if (!lv.init(g_dev, cfg)) { CHECK(false, "niveles creados"); return; }
    std::vector<std::vector<LiquidLevels::Rect>> layout(2);
    layout[0] = { lv.view(0).rect };
    layout[1] = { LiquidLevels::Rect{ -6.0 * s_dxr, -6.0 * s_dxr, 6.0 * s_dxr, 6.0 * s_dxr } };
    if (Context* x = g_dev->beginFrame()) { lv.setLayout(x, layout); g_dev->endFrame(); }
    CHECK(lv.levelCount() == 2 && lv.view(0).integrated, "raíz integrada y un hijo");
    if (lv.levelCount() == 2) std::printf("    el hijo: %s\n", lv.view(1).integrated ? "INTEGRADO" : "3D");
    if (lv.levelCount() != 2) return;
    const double frame = 1.0 / 60.0;
    for (int f = 0; f < 600; ++f) {
        const LiquidLevels::View v = lv.view(0);
        const auto& c = v.sim->config();
        std::vector<float> eta((size_t)c.nx * c.nz, (float)(0.0 - v.y0)); std::vector<glm::vec3> vel(eta.size(), glm::vec3(0.0f));
        lv.setRootColumns(eta, vel, 0.0);
        if (Context* x = g_dev->beginFrame()) { lv.step(x, frame); g_dev->endFrame(); }
        if (f % 60 == 0) pumpWindowEvents();
        static const bool s_birth = std::getenv("LVG_BIRTH") != nullptr;   // diagnóstico: la masa del hijo cada 10 frames los 2 primeros s
        if (s_birth && f < 120 && f % 10 == 0) {
            std::vector<float> sC; ApicFluid::MassCounters mc; lv.level(1)->readMassCounters(mc);
            double m = 0.0; const LiquidLevels::View vc = lv.view(1);
            if (lv.readSurfaceNow(1, sC)) { for (float e : sC) m += e; m = m / std::max<size_t>(sC.size(), 1) + vc.y0; }
            std::printf("      [f %3d] hijo: pasos %.2f s · y0 %.2f · cota media %+.3f · borde +%lld -%lld · sin credito %.0f\n", f, vc.sim->simTime(), vc.y0, m,
                        (long long)mc.edgeIn, (long long)mc.edgeOut, mc.tallLost);
            {   // las partículas por fila (x100 = llena) en el interior del hijo, y la cota leída en el mismo interior
                const auto& cc = vc.sim->config();
                std::vector<ApicFluid::ParticleState> ps; std::vector<double> rows((size_t)cc.ny * 4, 0.0); int cols = 0;
                if (lv.level(1)->readParticles(ps)) for (const auto& q : ps) {
                    if (q.m <= 0.0f) continue;
                    const int i = (int)(q.x.x / cc.dx), k = (int)(q.x.z / cc.dx), b = (int)std::floor(q.x.y / (0.25 * cc.dx));
                    if (i < 5 || i >= cc.nx - 5 || k < 5 || k >= cc.nz - 5 || b < 0 || b >= (int)rows.size()) continue;
                    rows[(size_t)b] += q.m;
                }
                cols = (cc.nx - 10) * (cc.nz - 10);
                double eIn = 0.0; int nIn = 0;
                for (int k = 5; k < cc.nz - 5; ++k) for (int i = 5; i < cc.nx - 5; ++i) if ((size_t)(k * cc.nx + i) < sC.size()) { eIn += sC[(size_t)k * cc.nx + i]; ++nIn; }
                std::printf("        fila central, cota por columna:");
                for (int i = 0; i < cc.nx; ++i) std::printf(" %+.2f", sC.size() > (size_t)(cc.nz / 2 * cc.nx + i) ? sC[(size_t)(cc.nz / 2) * cc.nx + i] + vc.y0 : 0.0);
                std::printf("\n");
                std::printf("        interior: cota %+.3f · por cuarto de celda desde la fila 0 (x100 = lleno):", nIn ? eIn / nIn + vc.y0 : 0.0);
                for (size_t b = 0; b < rows.size(); ++b) std::printf(" %.0f", 100.0 * rows[b] / (cols * cc.perCell / 4.0));
                std::printf("\n");
            }
        }
        if (f % 120 == 0) {
            std::vector<float> sC;
            if (lv.readSurfaceNow(1, sC)) {
                const LiquidLevels::View vc = lv.view(1); const auto& cc = vc.sim->config();
                double m = 0.0; int dry = 0;
                for (size_t q = 0; q < sC.size(); ++q) { m += sC[q]; if (sC[q] < cc.bed[q] + 0.1f) ++dry; }
                // Y el campo del DIBUJO en el centro del hijo: dónde cruza 0,5 (en y común).
                std::vector<float> fld; double iso = 1e9; int multi = 0, cols = 0;
                if (lv.level(1)->readField(fld)) {
                    const glm::ivec3 fd = lv.level(1)->fieldDims(); const int ic = fd.x / 2, kc = fd.z / 2;
                    for (int j = 0; j + 1 < fd.y; ++j) { const float a0 = fld[((size_t)kc * fd.y + j) * fd.x + ic], a1 = fld[((size_t)kc * fd.y + j + 1) * fd.x + ic];
                        if (a0 >= 0.5f && a1 < 0.5f) { iso = (j + (a0 - 0.5f) / (a0 - a1)) * cc.dx + vc.y0; break; } }
                    // ¿SUPERFICIES INTERNAS? columnas de nodos con más de un cruce de 0,5 en vertical (la de arriba es la de verdad).
                    for (int k = 1; k + 1 < fd.z; ++k) for (int i = 1; i + 1 < fd.x; ++i) {
                        int cross = 0;
                        for (int j = 0; j + 1 < fd.y; ++j) { const bool u0 = fld[((size_t)k * fd.y + j) * fd.x + i] >= 0.5f, u1 = fld[((size_t)k * fd.y + j + 1) * fd.x + i] >= 0.5f; if (u0 != u1) ++cross; }
                        ++cols; if (cross > 1) ++multi;
                    }
                    if (multi > 0) for (int j = 0; j < fd.y; ++j) std::printf("      [campo] j %2d (y %+.2f m): %.3f\n", j, j * cc.dx + vc.y0, fld[((size_t)kc * fd.y + j) * fd.x + ic]);
                }
                std::printf("    columnas de nodos con superficie interna: %d de %d\n", multi, cols);
                std::printf("    [t %4.1f s] hijo: cota media %+.3f m · columnas sin agua %d de %zu · y0 %.2f · ny %d · lecho local %.2f · partículas %d · el campo cruza 0,5 a %+.2f m\n",
                            f * frame, m / sC.size() + vc.y0, dry, sC.size(), vc.y0, cc.ny, cc.bed[0], vc.sim->particleCount(), iso);
                {   // LA MASA DEL HIJO (22-11): partículas + crédito de las celdas altas, y por dónde entra/sale (entre frames: fuera del paso)
                    std::vector<ApicFluid::ParticleState> ps; double mt = 0.0; int live = 0;
                    if (lv.level(1)->readParticles(ps)) for (const auto& q : ps) if (q.m > 0.0f) { mt += q.m; ++live; }
                    ApicFluid::MassCounters mc; lv.level(1)->readMassCounters(mc);
                    std::vector<float> sP; double mp = 0.0, mpe = 0.0; int np0 = 0;
                    if (lv.readSurfaceNow(0, sP)) {
                        const LiquidLevels::View vp = lv.view(0); const auto& cp = vp.sim->config();
                        for (float e : sP) mp += e; mp = mp / std::max<size_t>(sP.size(), 1) + vp.y0;
                        // y el padre JUSTO en el borde del hijo (las columnas del padre que tocan su rectángulo)
                        for (int k = 0; k < cp.nz; ++k) for (int i = 0; i < cp.nx; ++i) {
                            const double xsP = vp.originSea.x + (i + 0.5) * vp.dx, zsP = vp.originSea.y + (k + 0.5) * vp.dx;
                            const bool in = xsP > vc.rect.x0 - vp.dx && xsP < vc.rect.x1 + vp.dx && zsP > vc.rect.z0 - vp.dx && zsP < vc.rect.z1 + vp.dx;
                            const bool inner = xsP > vc.rect.x0 + vp.dx && xsP < vc.rect.x1 - vp.dx && zsP > vc.rect.z0 + vp.dx && zsP < vc.rect.z1 - vp.dx;
                            if (in && !inner) { mpe += sP[(size_t)k * cp.nx + i] + vp.y0; ++np0; }
                        }
                        mpe = np0 ? mpe / np0 : 0.0;
                    }
                    std::printf("      padre: cota media %+.3f m · en el borde del hijo %+.3f m (%d columnas)\n", mp, mpe, np0);
                    if (s_resid) {
                        ApicFluid::PressureResidual r;
                        if (lv.level(1)->readPressureResidual(r))
                            std::printf("      presión del hijo: residuo peor %.2e medio %.2e (lado derecho peor %.2e) en %u celdas · la peor en (i %d, j %d, k %d) de %dx%dx%d\n",
                                        r.worst, r.mean, r.rhsWorst, r.cells, r.worstCell % cc.nx, (r.worstCell / cc.nx) % cc.ny, r.worstCell / (cc.nx * cc.ny), cc.nx, cc.ny, cc.nz);
                    }
                    std::printf("      masa %.0f (%d vivas) + credito %.1f · borde +%lld -%lld · remuestreo +%lld -%lld · sin credito %.1f · sembrado %.1f\n",
                                mt, live, mc.tallCredit, (long long)mc.edgeIn, (long long)mc.edgeOut, (long long)mc.resampleAdd, (long long)mc.resampleRemove,
                                mc.tallLost, mc.tallSeeded);
                }
            }
        }
    }
    std::vector<float> sC;
    const bool ok = lv.readSurfaceNow(1, sC);
    const LiquidLevels::View vc = lv.view(1); const auto& cc = vc.sim->config();
    double m = 0.0; int dry = 0;
    for (size_t q = 0; ok && q < sC.size(); ++q) { m += sC[q]; if (sC[q] < cc.bed[q] + 0.1f) ++dry; }
    m = ok && !sC.empty() ? m / sC.size() + vc.y0 : 1e9;
    std::printf("    a los 10 s: cota media del hijo %+.3f m · columnas sin agua %d\n", m, dry);
    CHECK(ok && dry == 0, "el hijo 3D tiene agua en todas sus columnas");
    CHECK(std::abs(m) <= 0.05, "y su cota media es la del reposo (+-5 cm)");
}
