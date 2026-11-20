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
