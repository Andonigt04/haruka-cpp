// ================================================================================================
// EL MULTIGRID DE REJILLA (Renderer/GpuGridMultigrid.h, `grid_multigrid.comp`), solo, en la GPU.
//
// Una ecuación de Poisson como la de la presión de un líquido: celdas "de agua" bajo una superficie IRREGULAR (cada columna
// con su altura), Dirichlet en la superficie a una fracción θ de celda (peso 1/θ, como el fluido fantasma), Neumann en el
// fondo y en las paredes, periódica de través. Lado derecho al azar. Desde x = 0, V-ciclo a V-ciclo, se mide en la CPU el
// residuo |b − A·x|∞ / |b|∞. Lo que fija:
//  1. converge: cada V-ciclo divide el residuo (factor medio < 0,5) y tras 10 queda por debajo de 1e-4;
//  2. y lo hace también en una franja larga y somera como la del juego (308×21×8), donde el Gauss-Seidel solo no llega.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"
#include "Haruka/Renderer/GpuGridMultigrid.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace Haruka::RHI;
using Haruka::Renderer::GpuGridMultigrid;

namespace {
struct Problem { int nx, ny, nz; std::vector<float> lv; };   // [x|b|d|wx|wy|wz]

Problem makeProblem(int nx, int ny, int nz, unsigned seed, double drops = 0.0) {
    Problem p{ nx, ny, nz, {} };
    const size_t n = (size_t)nx * ny * nz;
    p.lv.assign(6 * n, 0.0f);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u01(0.0f, 1.0f);
    std::vector<int> top((size_t)nx * nz);
    for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i)   // una superficie con olas: entre 1/3 y casi todo el alto
        top[(size_t)k * nx + i] = std::clamp((int)std::lround(ny * (0.65 + 0.25 * std::sin(0.11 * i + 0.7 * k) + 0.05 * u01(rng))), ny / 3, ny - 1);
    // GOTAS: celdas sueltas en el aire sobre la superficie (lo que deja una ola al romper), una fracción `drops` del aire.
    std::vector<char> drop((size_t)nx * ny * nz, 0);
    for (size_t c = 0; c < drop.size(); ++c) drop[c] = u01(rng) < drops;
    auto liquid = [&](int i, int j, int k) {
        if (i < 0 || i >= nx || j < 0 || j >= ny) return false;
        k = (k % nz + nz) % nz;
        return j < top[(size_t)k * nx + i] || drop[((size_t)k * ny + j) * nx + i] != 0;
    };
    auto cell = [&](int i, int j, int k) { return ((size_t)k * ny + j) * nx + i; };
    for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        if (!liquid(i, j, k)) continue;
        const size_t c = cell(i, j, k);
        float d = 0.0f;
        const int nb[6][3] = { { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 } };
        for (const auto& o : nb) {
            const int a = i + o[0], b = j + o[1], e = k + o[2];
            if (a < 0 || a >= nx || b < 0) continue;              // pared / fondo: Neumann
            if (liquid(a, b, e)) d += 1.0f;
            else d += 1.0f / (0.1f + 0.9f * u01(rng));           // superficie a θ ∈ [0,1; 1]
        }
        p.lv[2 * n + c] = d;
        p.lv[1 * n + c] = 2.0f * u01(rng) - 1.0f;
        p.lv[3 * n + c] = liquid(i + 1, j, k) ? 1.0f : 0.0f;
        p.lv[4 * n + c] = liquid(i, j + 1, k) ? 1.0f : 0.0f;
        p.lv[5 * n + c] = liquid(i, j, k + 1) ? 1.0f : 0.0f;
    }
    return p;
}

// |b − A·x|∞ / |b|∞, en double.
double relResidual(const Problem& p, const std::vector<float>& x) {
    const int nx = p.nx, ny = p.ny, nz = p.nz;
    const size_t n = (size_t)nx * ny * nz;
    auto cell = [&](int i, int j, int k) { return ((size_t)k * ny + j) * nx + i; };
    double worst = 0.0, bMax = 0.0;
    for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        const size_t c = cell(i, j, k);
        const double d = p.lv[2 * n + c];
        if (d <= 0.0) continue;
        double s = p.lv[n + c] - d * x[c];
        if (i + 1 < nx) s += p.lv[3 * n + c] * x[cell(i + 1, j, k)];
        if (i > 0) s += p.lv[3 * n + cell(i - 1, j, k)] * x[cell(i - 1, j, k)];
        if (j + 1 < ny) s += p.lv[4 * n + c] * x[cell(i, j + 1, k)];
        if (j > 0) s += p.lv[4 * n + cell(i, j - 1, k)] * x[cell(i, j - 1, k)];
        const int kp = (k + 1) % nz, km = (k + nz - 1) % nz;
        s += p.lv[5 * n + c] * x[cell(i, j, kp)];
        s += p.lv[5 * n + cell(i, j, km)] * x[cell(i, j, km)];
        worst = std::max(worst, std::abs(s));
        bMax = std::max(bMax, (double)std::abs(p.lv[n + c]));
    }
    return worst / std::max(bMax, 1e-30);
}
} // namespace

void testGridMultigrid() {
    BEGIN("multigrid de rejilla: Poisson con superficie libre (theta), Neumann y periodica, V-ciclo a V-ciclo");
    struct Case { const char* name; int nx, ny, nz; double drops; };
    for (const Case cs : { Case{ "64x24x8", 64, 24, 8, 0.0 }, Case{ "franja 308x21x8", 308, 21, 8, 0.0 },
                           Case{ "64x24x8 con gotas", 64, 24, 8, 0.08 }, Case{ "48x16x48 con gotas", 48, 16, 48, 0.08 } }) {
        const Problem p = makeProblem(cs.nx, cs.ny, cs.nz, 7u, cs.drops);
        GpuGridMultigrid::Config mc;
        mc.nx = cs.nx; mc.ny = cs.ny; mc.nz = cs.nz;
        mc.periodic[2] = true;
        if (const char* e = std::getenv("MG_ALPHA")) mc.prolongAlpha = (float)std::atof(e);
        if (const char* e = std::getenv("MG_NU")) mc.smoothPre = mc.smoothPost = std::atoi(e);
        if (const char* e = std::getenv("MG_TAIL")) mc.tailCells = std::atoi(e);
        GpuGridMultigrid mg;
        CHECK(mg.init(g_dev, mc), "multigrid creado");
        if (!mg.ready()) return;
        CHECK(mg.uploadLevel0(p.lv), "nivel 0 subido");
        std::vector<float> x;
        double r0 = 1.0, r = 1.0;
        std::printf("    %s (%d niveles, cola desde el %d): residuo", cs.name, mg.levels(), mg.tailStart());
        const int cycles = 10;
        static const bool s_pcg = std::getenv("MG_PCG") != nullptr;   // 1 vuelta de MGPCG por "ciclo" (re-arranca de x)
        for (int c = 0; c < cycles; ++c) {
            if (s_pcg && c > 0) mg.uploadLevel0(p.lv);   // cada medida desde x = 0, con c+1 vueltas
            if (Context* ctx = g_dev->beginFrame()) {
                if (c == 0 || s_pcg) mg.setup(ctx);
                if (s_pcg) mg.pcg(ctx, c + 1); else mg.vcycle(ctx);
                g_dev->endFrame();
            }
            if (!mg.readX(x)) { CHECK(false, "x leido"); return; }
            r = relResidual(p, x);
            if (c == 0) r0 = r;
            std::printf(" %.1e", r);
        }
        const double factor = std::pow(r / r0, 1.0 / (cycles - 1));
        std::printf(" · factor medio por ciclo %.3f\n", factor);
        CHECK(std::isfinite(r) && factor < 0.5, "cada V-ciclo divide el residuo (factor medio < 0,5)");
        CHECK(r < 1e-4, "tras 10 V-ciclos, residuo relativo < 1e-4");
    }
}

// ── EL MULTIGRID EN 2D (ny = 1), PERIÓDICO EN X Y Z (20-11): el de la corrección barotrópica de la celda alta (`ApicFluid`,
// `P_TALL` 4/5) — (Σm + 1)·δ − Σ m·δ_vecina = b, m = 85 (filas de la capa). Cada V-ciclo tiene que dividir el residuo.
void testGridMultigrid2D() {
    BEGIN("multigrid de rejilla: 2D (ny = 1), periodico en x y z, acoplamientos grandes (la capa de la celda alta)");
    const int nx = 67, ny = 1, nz = 4;
    const size_t n = (size_t)nx * nz;
    std::vector<float> lv(6 * n, 0.0f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float m = 85.0f;
    for (size_t c = 0; c < n; ++c) { lv[n + c] = u(rng); lv[2 * n + c] = 4.0f * m + 1.0f; lv[3 * n + c] = m; lv[5 * n + c] = m; }
    GpuGridMultigrid::Config mc; mc.nx = nx; mc.ny = ny; mc.nz = nz; mc.periodic[0] = true; mc.periodic[2] = true;
    // Sobrecorrección 1,3: con la de serie (1,8, la de la presión 3D, mucho Dirichlet por la superficie) este operador casi singular
    // (diagonal = Σw + 1) DIVERGE (×3 por ciclo, medido 20-11); 1,0 converge ×0,6, 1,3 ×0,35.
    mc.prolongAlpha = 1.3f;
    if (const char* e = std::getenv("MG2D_ALPHA")) mc.prolongAlpha = (float)std::atof(e);
    GpuGridMultigrid mg;
    CHECK(mg.init(g_dev, mc), "multigrid 2D creado");
    CHECK(mg.uploadLevel0(lv), "nivel 0 subido");
    auto resid = [&](const std::vector<float>& x) {
        double w = 0.0, bm = 0.0;
        for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) {
            const size_t c = (size_t)k * nx + i;
            const size_t xp = (size_t)k * nx + (i + 1) % nx, xm = (size_t)k * nx + (i + nx - 1) % nx;
            const size_t zp = (size_t)((k + 1) % nz) * nx + i, zm = (size_t)((k + nz - 1) % nz) * nx + i;
            const double s = lv[n + c] - lv[2 * n + c] * x[c] + m * (x[xp] + x[xm] + x[zp] + x[zm]);
            w = std::max(w, std::abs(s)); bm = std::max(bm, (double)std::abs(lv[n + c]));
        }
        return w / std::max(bm, 1e-12);
    };
    std::vector<float> x;
    double r0 = 1.0, r = 1.0;
    for (int c = 0; c < 8; ++c) {
        if (Context* ctx = g_dev->beginFrame()) { if (c == 0) mg.setup(ctx); mg.vcycle(ctx); g_dev->endFrame(); }
        if (!mg.readX(x)) { CHECK(false, "x leido"); return; }
        r = resid(x);
        if (c == 0) r0 = r;
        std::printf("    V-ciclo %d: residuo relativo %.3e%s\n", c + 1, r, std::isfinite(r) ? "" : " (NO FINITO)");
    }
    CHECK(std::isfinite(r) && r < 0.1 * r0, "8 V-ciclos bajan el residuo x10 (2D, periodico en x y z)");
}

// ── LOS BLOQUES DISPERSOS DE VERDAD (20-11 noche, punto 9): no LANZAR los grupos de 128 celdas sin sistema (lista por nivel + dispatch
// indirecto, `Config::sparse`). Un tanque con mucho AIRE encima (64×64×8, superficie a ~2/3: grupos enteros vacíos en todos los
// niveles) y gotas: con y sin bloques dispersos, en el MISMO proceso. Lo que fija: la MISMA solución bit a bit (dentro de un color
// cada celda es independiente: el orden de la lista no cambia nada), en V-ciclo y en MGPCG, y que converge.
void testGridMultigridSparse() {
    BEGIN("multigrid de rejilla: bloques dispersos (lista + dispatch indirecto) dan la MISMA solucion que sin ellos");
    const Problem p = makeProblem(64, 64, 8, 11u, 0.03);
    std::vector<float> xs[2][2];   // [sparse][pcg]
    for (int sp = 0; sp < 2; ++sp) for (int pc = 0; pc < 2; ++pc) {
        GpuGridMultigrid::Config mc;
        mc.nx = p.nx; mc.ny = p.ny; mc.nz = p.nz; mc.periodic[2] = true; mc.sparse = sp;
        GpuGridMultigrid mg;
        if (!mg.init(g_dev, mc)) { CHECK(false, "multigrid creado"); return; }
        mg.uploadLevel0(p.lv);
        if (Context* ctx = g_dev->beginFrame()) {
            mg.setup(ctx);
            if (pc) mg.pcg(ctx, 6); else for (int c = 0; c < 8; ++c) mg.vcycle(ctx);
            g_dev->endFrame();
        }
        if (!mg.readX(xs[sp][pc])) { CHECK(false, "x leido"); return; }
    }
    for (int pc = 0; pc < 2; ++pc) {
        size_t diff = 0;
        for (size_t q = 0; q < std::min(xs[0][pc].size(), xs[1][pc].size()); ++q)
            if (std::memcmp(&xs[0][pc][q], &xs[1][pc][q], sizeof(float)) != 0) ++diff;
        const double r0 = relResidual(p, xs[0][pc]), r1 = relResidual(p, xs[1][pc]);
        std::printf("    %s: residuo sin %.2e / con %.2e · %zu celdas distintas\n", pc ? "MGPCG 6" : "8 V-ciclos", r0, r1, diff);
        CHECK(xs[0][pc].size() == xs[1][pc].size() && diff == 0, pc ? "MGPCG: la misma solucion bit a bit" : "V-ciclo: la misma solucion bit a bit");
        CHECK(r1 < 1e-3, "y converge");
    }
}
