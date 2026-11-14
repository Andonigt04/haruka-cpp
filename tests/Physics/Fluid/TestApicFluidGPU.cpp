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
#include "Haruka/IO/ImageWriter.h"
#include <cstring>
#include <string>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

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
namespace {
struct RolloRun { Pocket best; double bestT = 0.0; int lost = 0; double secs = 0.0; std::vector<ApicFluid::ParticleState> atBest;
                  std::vector<double> stX, stH;
                  double firstX = -1.0, firstT = -1.0; };   ///< el PRIMER vuelco (agua sobre aire en alguna columna)   ///< estaciones: x y la cresta más alta que pasó (m sobre el reposo)

/// `lam`: escala de FROUDE del tanque de laboratorio (h 0,5 m): longitudes ×λ, tiempos ×√λ. Un líquido sin constantes con
/// unidades escondidas rompe IGUAL a cualquier tamaño.
RolloRun runRollo(double Hrel, double seconds, const char* shotTag, double lam = 1.0) {
    RolloRun r;
    ApicFluid::Config c = beachTank(0.0f);
    c.wallStroke = 0.0f;
    const float L = (float)lam, T = (float)std::sqrt(lam);
    c.dx *= L; c.dt *= T; c.fillLevel *= L;
    for (auto& b : c.bed) b *= L;
    seconds *= T;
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
        for (int q = 0; q < keep; ++q) {
            const double x = (q + 0.5) * c.dx, xi = kap * (x - x0 - cel * t);
            const double sech = 1.0 / std::cosh(xi), e = H * sech * sech;
            const double u = cel * e / (h + e);                                   // Boussinesq: u = c·η/(h + η)
            const double w = 2.0 * kap * cel * e * std::tanh(xi);                 // ∂η/∂t en la superficie
            for (int k = 0; k < c.nz; ++k) {
                const size_t cc = (size_t)k * c.nx + q;
                eta[cc] = (float)(h + e); vel[cc] = glm::vec3((float)u, (float)w, 0.0f);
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
struct TileStats { double hs0 = 0.0, hsEarly = 0.0, hs = 0.0; int lost = 0; bool ok = false; };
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
    advance(f, 99);
    f.readSurface(e); r.hsEarly = hs(e);   // aún casi determinista (ver la nota de Froude)
    advance(f, steps - 99);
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
    CHECK(a.hs > 0.2 * a.hs0, "la ola dura (conserva más del 20 % de su altura; ver la cifra)");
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
