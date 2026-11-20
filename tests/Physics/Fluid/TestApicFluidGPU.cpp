// ================================================================================================
// UN LIQUIDO 3D QUE NO SABE QUE ES UNA OLA (Physics/Fluid/ApicFluid + assets/shaders/apic_fluid.comp)
//
// Andoni, 2026-10-19: "los rollos deberian de ser generados por fisicas normal no porque sean olas".
// Se monta un TANQUE DE OLAS de laboratorio: agua quieta, una pala que empuja una vez y una playa en
// pendiente. En el solver no hay rompiente, ni rollo, ni espuma: si el tubo sale, sale de la física.
//
//   1. Quieto: sin pala, el agua se queda quieta (sin corrientes inventadas por la presión) y no
//      pierde ni gana volumen.
//   2. Rompiente: una ola solitaria grande (H/h ≈ 0,4) en una playa 1:15 rompe en VOLUTA (es lo que
//      se mide en tanques: parámetro de pendiente S0 = 1,521·s/√(H/h) ≈ 0,16, voluta entre 0,025 y
//      0,3). Se busca un BOLSILLO DE AIRE bajo un labio de agua: columnas con agua encima de aire.
//   3. Contraprueba: la misma playa con una ola pequeña (H/h ≈ 0,1, S0 ≈ 0,32) sube sin volcar:
//      cero bolsillos. Si el medidor viera tubos en ruido numérico, aquí lo diría.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Physics/Fluid/ApicFluid.h"
#include "Haruka/World/Water/LiquidPatch.h"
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
        for (int j = 1; j + 2 <= top; ++j) if (field[((size_t)k * d.y + j) * d.x + i] < 0.5f) ++n;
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
    // La tasa, como la pone la franja: `LiquidPatch::kZoneRelaxPerPeriod` por periodo de pico.
    static const float s_rate = std::getenv("APIC_ZONE_RELAX") ? (float)std::atof(std::getenv("APIC_ZONE_RELAX"))
                                                               : (float)(Haruka::World::Water::LiquidPatch::kZoneRelaxPerPeriod / T);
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

// ── EL ROLLO A LA CARTA: una ola ANALÍTICA que entra por el borde, y a ver si rompe ──────────────────
// Andoni (14-11): "un test artificial que hardcodea rollo de ola para ver la rompiente con analítico y con RHI". Lo
// artificial se queda AQUÍ: lo que se escribe a mano es la ola que LLEGA (una solitaria de Boussinesq, cota y velocidad,
// por la franja del borde con el mismo camino que usa el juego: `setInflowColumns` / `updateInflowColumns`). Lo que haga
// en la playa —si vuelca, dónde, cuánto tubo— es del líquido 3D, que no sabe qué es una ola.
//   · ANALÍTICO (CPU): la solitaria en PENDIENTE rompe con el índice medido de Grilli, Svendsen y Subramanya (1997),
//     Hb/hb = 0,841·e^(6,421·S0), S0 = 1,521·s/√(H/h) (voluta entre 0,025 y 0,3), con Green (H ∝ h^−¼) hasta ahí. ⚠️ No
//     McCowan (H/h 0,78): ese es el de FONDO PLANO, y con él este banco acusaba al líquido de romper "4,5 m tarde"
//     cuando la película mostraba una voluta de libro (14-11). El PRIMER vuelco del líquido tiene que salir en ese punto;
//     el tubo cae después, antes de la orilla.
//   · RHI: el líquido en la GPU, el medidor de tubo de siempre y LAS IMÁGENES de la rompiente (perfil de lado: agua,
//     aire y fondo; y la superficie dibujada con el material del agua) en `HARUKA_SHOT_DIR` (o build/crashlogs).
//   · Contraprueba: la misma entrada con una ola pequeña (H/h = 0,1) no hace tubo.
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
/// nivel grueso), como la franja del juego (`LiquidPatch::kZoneRelaxPerPeriod`): la rotura tiene que seguir siendo suya.
/// `aerated`: con la aireación del AGUA (`LiquidPatch::kWaterAeration*`) y su asiento, y cuenta la espuma visible.
RolloRun runRollo(double Hrel, double seconds, const char* shotTag, double lam = 1.0, double zonePerPeriod = 0.0, bool aerated = false) {
    RolloRun r;
    ApicFluid::Config c = beachTank(0.0f);
    c.wallStroke = 0.0f;
    if (aerated) {
        using Haruka::World::Water::LiquidPatch;
        c.aerationShear = LiquidPatch::kWaterAerationShear; c.aerationGain = LiquidPatch::kWaterAerationGain;
        c.aerationSpray = LiquidPatch::kWaterAerationSpray; c.aerationLife = LiquidPatch::kWaterAerationLife;
        c.aerationSprayV = LiquidPatch::kWaterAerationSprayV;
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
        if (aerated) f.setAerationActive(t > Haruka::World::Water::LiquidPatch::kAerationSettleS * T);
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
                    for (int j = std::max(jBed, 1); j + 2 <= top; ++j) if (!wet(j)) (i <= iBand ? nb : i >= d.x - 3 ? ne : ni)++;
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
    using Haruka::World::Water::LiquidPatch;
    ApicFluid::Config c;
    c.periodicZ = true;
    c.dx = 0.12f; c.nx = narrow ? 308 : 101; c.ny = 21; c.nz = narrow ? 8 : 28;   // la franja del juego en ese sitio
    c.dt = std::min(1.0f / 60.0f, 0.5f * c.dx / 3.0f);
    c.pressureIters = 40;
    c.aerationShear = LiquidPatch::kWaterAerationShear; c.aerationGain = gain;
    c.aerationSpray = spray; c.aerationLife = LiquidPatch::kWaterAerationLife; c.aerationSprayV = LiquidPatch::kWaterAerationSprayV;
    c.resample = resample;
    const double h = 1.5, g = 9.81, kPi = 3.141592653589793, om = 2.0 * kPi / T;
    c.fillLevel = (float)h;
    // EL LECHO DEL JUEGO en ese sitio (`[Liquido] franja ... lecho de 0,36 a 0,65 m sobre el fondo`): rampa hacia tierra.
    c.bed.assign((size_t)c.nx * c.nz, 0.0f);
    for (int k = 0; k < c.nz; ++k) for (int i = 0; i < c.nx; ++i) c.bed[(size_t)k * c.nx + i] = narrow ? 0.23f + 0.66f * (i + 0.5f) / c.nx : 0.36f + 0.29f * (i + 0.5f) / c.nx;
    c.zoneRelaxRate = (float)(LiquidPatch::kZoneRelaxPerPeriod / T);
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
        f.setAerationActive(t > LiquidPatch::kAerationSettleS);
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
    using Haruka::World::Water::LiquidPatch;
    const float S = LiquidPatch::kWaterAerationSpray, G = LiquidPatch::kWaterAerationGain;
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
        { "37x1 m, mar de fondo 20 cm",     0.20, 6.8, S,    G,    true,  true,  true, false, 5 },
        { "37x1 m, ola de 10 cm, T 4 s",    0.10, 4.0, S,    G,    true,  true,  true },
        { "37x1 m, 20 cm, entrada del juego", 0.20, 6.8, S,  G,    true,  true,  true, true, 5 },
        { "37x1 m, 10 cm, entrada del juego", 0.10, 4.0, S,  G,    true,  true,  true, true },
        { "  10 cm sin rociada",            0.10, 4.0, 0.0f, G,    true,  false },
        { "  10 cm sin desgarro",           0.10, 4.0, S,    0.0f, true,  false },
        { "  10 cm sin remuestreo",         0.10, 4.0, S,    G,    false, false },
    };
    // `APIC_FOAM_CASE=<texto>`: solo los casos cuyo nombre lo contiene (y sin la rompiente).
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
        // CON MARGEN (17-11): no rozando el umbral en que se pinta (0,3) — con 0,25-0,35 salía o no según la ejecución.
        CHECK(r.failedReads == 0, (std::string("ninguna lectura del campo vacia: ") + cs.name).c_str());
        if (cs.checked) CHECK(r.reads > 0 && r.bubblesMax == 0, (std::string("sin burbujas dibujadas: ") + cs.name).c_str());
        if (cs.checked) CHECK(r.reads > 0 && r.dryMax == 0, (std::string("sin columnas secas: ") + cs.name).c_str());
        if (cs.checked) CHECK(r.reads > 0 && r.aerMax <= 0.15f, (std::string("aireacion con margen (<= 0,15, se pinta desde 0,3): ") + cs.name).c_str());
    }
    if (s_case) return;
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
    // Andoni (14-11): "pon 3, uno de 0,5 m, otro de 5 y otro de 20 m". La misma playa 1:15 con la ola a 0,4 del fondo,
    // escalada por Froude: fondo 1,25 / 12,5 / 50 m. La teoría escala igual; el líquido tiene que hacerlo también.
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
        const RolloRun r = runRollo(Hrel, 7.0, "0p5m_zona", lam, Haruka::World::Water::LiquidPatch::kZoneRelaxPerPeriod);
        std::printf("    CON LA ZONA ATADA (%.0f por periodo): primer vuelco en x %.1f m (teoria %.1f, %+.1f %% de la playa) · tubo %.2f m de largo, %.2f m de alto, en x %.1f m · %.1f s de GPU\n",
                    Haruka::World::Water::LiquidPatch::kZoneRelaxPerPeriod, r.firstX, xb, 100.0 * (r.firstX - xb) / (shoreX - beachX0), r.best.lengthM, r.best.gapM, r.best.xM, r.secs);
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
            if (valid(drawIt)) iso.draw(ctx, drawIt, ubo);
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
    using Haruka::World::Water::LiquidPatch;
    for (int mode = 0; mode < 2; ++mode) {
        ApicFluid::Config c;
        c.dx = 0.12f; c.ny = 21;
        c.nx = mode == 0 ? 120 : 53; c.nz = mode == 0 ? 9 : 53;
        c.periodicZ = mode == 0;
        c.dt = 1.0f / 60.0f; c.pressureIters = 4; c.pressureMgCycles = 3;
        const double rest = 1.52, kPi = 3.141592653589793;
        c.zoneRelaxRate = (float)(LiquidPatch::kZoneRelaxPerPeriod / std::sqrt(2.0 * kPi * 70.0 / 9.81));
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
            iso.draw(ctx, pipe, ubo, withField ? hbuf : BufferHandle{});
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
    // ⚠️ 16-11: antes se pedía "la ola dura (conserva más del 20 % de su altura)", y pasaba por un ARTEFACTO: medido con la
    // energía, la ola moría hacia el paso 500 (0,3 J/m², de 47,6) y luego, sin nada que la empujara, la ALTURA volvía a crecer
    // hasta 20 J/m² casi sin movimiento (movimiento/altura 0,06): un relieve de partículas apiñadas, energía de la nada. Con el
    // remuestreo (`ApicFluid::Config::resample`) ese relieve no se forma y la Hs final era el 3 %. Lo que hay que exigir es esto:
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
            // 20 s de transitorio: el parche empezó en calma y la fuente con su ola, y esa diferencia es
            // una ola de ERROR dentro del parche que solo se apaga al cruzar las franjas (medido: a los
            // 3 s la correlación era 0,34 con la amplitud ya bien).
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


// ── EL NIVEL DE LA FRANJA DEL JUEGO EN EL TIEMPO (19-11) ────────────────────────────────────────────────────────────────────
// En el juego (`AUTOTEST_OLAS=0 tools/autotest_burbujas.py con`, 4/4 corridas) la franja casa con el mar ±0,005 m ~2 min y
// luego se HUNDE a −0,05/−0,06 m en ~20 s, con el lazo del nivel (`ApicFluid::LevelLoop`) clavado en `gainMax`; el agua de
// fuera, quieta. Aquí la MISMA franja (la ensanchada del juego: 308×21×17 celdas de 0,12 m, lecho 0,23→0,89 m, reposo 1,52,
// presión MGPCG 3 + GS 4, aireación del agua, zona atada, remuestreo), alimentada en TODA su zona cada paso como hace
// `LiquidPatch::prepare`, con su lazo del nivel medido igual (interior mojado frente a la banda de entrada del mar).
// Casos: agua QUIETA · mar de AIRY (4 olas de 4-14 m, ±30°, rms 2,5 cm, con su velocidad) · COMO EL JUEGO (la misma cota SIN
// velocidad horizontal: la escalera del mar abierto suma relieve sin velocidad; la vertical, de cómo cambia la cota).
// Lo esperado: el nivel medio dentro de ±2 cm del de fuera todo el rato y el lazo sin saturarse. `APIC_LEVEL_T` (s, 240).
void testApicFluidGameLevel() {
    BEGIN("liquido APIC: la franja del juego no se hunde con el tiempo (nivel medio +-2 cm, lazo sin saturar)");
    using Haruka::World::Water::LiquidPatch;
    static const double s_tEnd = std::getenv("APIC_LEVEL_T") ? std::atof(std::getenv("APIC_LEVEL_T")) : 240.0;
    static const char* s_only = std::getenv("APIC_LEVEL_CASE");   // "0", "1" o "2": solo ese caso
    const char* names[3] = { "agua quieta", "mar de Airy (con su velocidad)", "como el juego (cota sin velocidad horizontal)" };
    for (int cs = 0; cs < 3; ++cs) {
        if (s_only && std::atoi(s_only) != cs) continue;
        ApicFluid::Config c;
        c.periodicZ = true; c.dx = 0.12f; c.nx = 308; c.ny = 21; c.nz = 17;
        c.dt = std::min(1.0f / 60.0f, 0.5f * c.dx / 3.0f);
        c.pressureIters = 4; c.pressureMgCycles = 3;   // los de `LiquidPatch` (kPressureIt, kPressureMg)
        c.aerationShear = LiquidPatch::kWaterAerationShear; c.aerationGain = LiquidPatch::kWaterAerationGain;
        c.aerationSpray = LiquidPatch::kWaterAerationSpray; c.aerationLife = LiquidPatch::kWaterAerationLife;
        c.aerationSprayV = LiquidPatch::kWaterAerationSprayV;
        const double rest = 1.52, g = 9.81, kPi = 3.141592653589793, lambdaP = 70.0;   // ola de pico del juego ahí (69-73 m)
        c.zoneRelaxRate = (float)(LiquidPatch::kZoneRelaxPerPeriod / std::sqrt(2.0 * kPi * lambdaP / g));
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
            f.setAerationActive(t > LiquidPatch::kAerationSettleS);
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

// ── EL ORDEN POR CELDA NO CREA NI PIERDE PARTÍCULAS (18-11) ──────────────────────────────────────────────────────────────────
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

// ── EL P2G EN MEMORIA COMPARTIDA ES EXACTO (18-11) ───────────────────────────────────────────────────────────────────────────
// Por grupo, en memoria compartida, o con atomicAdd global (`APIC_P2G_GLOBAL=1`): enteros en punto fijo, así que tras 120 pasos
// las partículas tienen que ser LAS MISMAS bit a bit. Tanque cerrado y sin remuestreo (lo único no determinista es qué hueco
// toma una partícula nueva); el orden dentro de una celda tras ordenar sí varía, así que se compara el conjunto ordenado.
void testApicFluidP2GExact() {
    BEGIN("liquido APIC: el P2G en memoria compartida da lo mismo, bit a bit, que el global");
    // (19-11) Y los dos repartos de cada paso (`P_SPLAT`, `P_SDF_SPLAT`, `APIC_SPLAT_GLOBAL`): se cambian a la vez.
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
