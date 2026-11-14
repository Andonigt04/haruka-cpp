// ================================================================================================
// LA PRESIÓN NO HIDROSTÁTICA DE LAS COLUMNAS, RESUELTA EN LA GPU (Renderer/GpuSparseSolver +
// assets/shaders/sparse_bicgstab.comp, enchufado con `WaterColumns::setNhSolver`).
//
// Lo que fija: el mismo mar de olas cruzadas (el de `columns_nh_parallel`), una vez con la CPU y otra con
// la GPU, da la MISMA superficie dentro de la tolerancia del solve (no bit a bit: el orden de las sumas no
// es el mismo) y el mismo volumen; y cuánto cuesta cada uno.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/Core/Modules.h"
#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/Physics/Fluid/WaterColumns.h"
#include "Haruka/Renderer/GpuSparseSolver.h"
#include "Haruka/Renderer/GpuWaterColumns.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

#ifdef HARUKA_MOD_FLUIDS
namespace {
using Haruka::Physics::Fluid::WaterColumns;
constexpr double kR = 10000.0;
glm::dvec2 localXY(const glm::dvec3& d) { return { -d.z / d.x * kR, d.y / d.x * kR }; }
WaterColumns::TileKey tileKey(int face, int level, int x, int y) {
    WaterColumns::TileKey k; k.face = (uint8_t)face; k.level = (uint8_t)level; k.x = (uint32_t)x; k.y = (uint32_t)y;
    return k;
}
void makeSea(WaterColumns& w) {
    w.init(kR, [](const glm::dvec3&, double) { return -100.0; },
           [](const glm::dvec3& d) { const glm::dvec2 p = localXY(d); return 0.5 * std::sin(p.x / 300.0) * std::cos(p.y / 410.0); });
    // `COLUMNS_NH_BIG=1`: 256 teselas (262 144 celdas), el tamaño de lo que se calcula en el juego.
    const bool big = std::getenv("COLUMNS_NH_BIG") != nullptr;
    const int lv = big ? 4 : 3, nt = 1 << lv;
    for (int y = 0; y < nt; ++y) for (int x = 0; x < nt; ++x) w.addTile(tileKey(0, lv, x, y));
}
}

void testColumnsGpuSolve() {
    BEGIN("columnas: la presion no hidrostatica resuelta en la GPU da el mismo mar que en la CPU");
    Haruka::Renderer::GpuSparseSolver gpu;
    const bool ok = gpu.init(g_dev);
    CHECK(ok, "el solver de GPU se crea (sparse_bicgstab.comp)");
    if (!ok) return;
    WaterColumns a, b;
    makeSea(a); makeSea(b);
    int gpuCalls = 0, gpuIters = 0; double gpuMs = 0.0;
    b.setNhSolver([&](const WaterColumns::NhSystem& s, double* res) {
        const int it = gpu.solve(s.n, s.nnz, s.rowOff, s.rowCol, s.rowV, s.diag, s.rhs, s.x, s.tol, res);
        if (it >= 0) { ++gpuCalls; gpuIters += it; gpuMs += gpu.lastMs(); }
        return it;
    });
    double tA = 0.0, tB = 0.0; int itA = 0;
    for (int i = 0; i < 20; ++i) {
        auto t0 = std::chrono::steady_clock::now(); a.step(2.0); itA += a.lastNhIterations();
        auto t1 = std::chrono::steady_clock::now(); b.step(2.0);
        auto t2 = std::chrono::steady_clock::now();
        tA += std::chrono::duration<double, std::milli>(t1 - t0).count();
        tB += std::chrono::duration<double, std::milli>(t2 - t1).count();
        pumpWindowEvents();
    }
    double maxDiff = 0.0, maxAmp = 0.0;
    for (int i = 0; i < 4000; ++i) {
        const double x = -4800.0 + 9600.0 * (i % 80) / 79.0, y = -4800.0 + 9600.0 * (i / 80) / 49.0;
        const glm::dvec3 d = glm::normalize(glm::dvec3(kR, y, -x));
        const double sa = a.surfaceAt(d), sb = b.surfaceAt(d);
        if (!std::isfinite(sa) || !std::isfinite(sb)) continue;
        maxDiff = std::max(maxDiff, std::abs(sa - sb)); maxAmp = std::max(maxAmp, std::abs(sa));
    }
    const double dv = std::abs(a.totalVolume() - b.totalVolume()) / a.totalVolume();
    std::printf("    %d celdas · CPU %.1f ms/paso (%d vueltas) · GPU %.1f ms/paso (%d solves, %d vueltas, %.2f ms/solve de pared) · ola %.3f m · diferencia max %.2e m · volumen %.1e\n",
                a.cellCount(), tA / 20, itA, tB / 20, gpuCalls, gpuIters, gpuCalls ? gpuMs / gpuCalls : 0.0, maxAmp, maxDiff, dv);
    CHECK(gpuCalls > 0, "la GPU resolvio de verdad (no cayo a la CPU)");
    CHECK(maxDiff < 0.01 * std::max(maxAmp, 1e-3), "la misma superficie que la CPU (1 % de la ola)");
    CHECK(dv < 1e-12, "y el mismo volumen (la correccion conserva igual)");
}

void testColumnsGpuStep() {
    BEGIN("columnas: el paso hidrostatico entero en la GPU da el mismo agua que en la CPU (fase 2, M1)");
    Haruka::Renderer::GpuWaterColumns gpu;
    const bool ok = gpu.init(g_dev);
    CHECK(ok, "el paso de GPU se crea (water_columns.comp)");
    if (!ok) return;
    // Un cuenco de 20 m con el agua a 0 y un bulto vertido en un lado; una tesela PARTIDA (tuberías de
    // borde entre niveles). Hidrostático (M1): sin advección, viento ni presión no hidrostática.
    auto bowl = [](const glm::dvec3& d, double) { const glm::dvec2 p = localXY(d); return 2e-5 * glm::dot(p, p) - 20.0; };
    auto make = [&](WaterColumns& w) {
        w.init(kR, bowl, [](const glm::dvec3&) { return 0.0; });
        for (int y = 3; y <= 4; ++y) for (int x = 3; x <= 4; ++x) w.addTile(tileKey(0, 3, x, y));
        w.setNonHydrostatic(false); w.setAdvection(false);
        w.split(tileKey(0, 3, 3, 4));
    };
    WaterColumns a, b;
    make(a); make(b);
    b.setExtCflMargin(1.0);   // los mismos subpasos que la CPU: se compara la ARITMÉTICA
    // Lago en reposo: quieto también en la GPU.
    int extSteps = 0; double gpuMs = 0.0;
    b.setExternalStep([&](WaterColumns::ExternalStepView& v, double h, int k) {
        const bool r = gpu.step(v, h, k);
        if (r) { ++extSteps; gpuMs += gpu.lastMs(); }
        return r;
    });
    for (int i = 0; i < 20; ++i) { a.step(1.0); b.step(1.0); }
    const double still = b.maxSpeed();
    // El bulto.
    const glm::dvec3 drop = glm::normalize(glm::dvec3(kR, 300.0, 400.0));
    // ~2 m sobre una celda de ~900 m²: el CFL apenas cambia dentro del paso.
    a.addVolume(drop, 2e3); b.addVolume(drop, 2e3);
    const double v0a = a.totalVolume(), v0b = b.totalVolume();
    double tA = 0.0, tB = 0.0;
    auto diffNow = [&]() {
        double m = 0.0;
        for (int i = 0; i < 4000; ++i) {
            const double x = -1900.0 + 3800.0 * (i % 80) / 79.0, y = -1900.0 + 3800.0 * (i / 80) / 49.0;
            const glm::dvec3 d = glm::normalize(glm::dvec3(kR, y, -x));
            const double sa = a.surfaceAt(d), sb = b.surfaceAt(d);
            if (std::isfinite(sa) && std::isfinite(sb)) m = std::max(m, std::abs(sa - sb));
        }
        return m;
    };
    for (int i = 0; i < 300; ++i) {
        if (std::getenv("COLUMNS_GPU_DEBUG") && i < 6)
            std::printf("    [dbg] paso %d: diferencia %.3e m · subpasos CPU %d GPU %d · despiertas %d/%d\n", i, diffNow(), a.lastSubsteps(), b.lastSubsteps(), a.awakeTiles(), b.awakeTiles());
        auto t0 = std::chrono::steady_clock::now(); a.step(1.0);
        auto t1 = std::chrono::steady_clock::now(); b.step(1.0);
        auto t2 = std::chrono::steady_clock::now();
        tA += std::chrono::duration<double, std::milli>(t1 - t0).count();
        tB += std::chrono::duration<double, std::milli>(t2 - t1).count();
        if ((i & 15) == 0) pumpWindowEvents();
    }
    double maxDiff = 0.0, maxDev = 0.0;
    for (int i = 0; i < 4000; ++i) {
        const double x = -1900.0 + 3800.0 * (i % 80) / 79.0, y = -1900.0 + 3800.0 * (i / 80) / 49.0;
        const glm::dvec3 d = glm::normalize(glm::dvec3(kR, y, -x));
        const double sa = a.surfaceAt(d), sb = b.surfaceAt(d);
        if (!std::isfinite(sa) || !std::isfinite(sb)) continue;
        maxDiff = std::max(maxDiff, std::abs(sa - sb));
        maxDev = std::max(maxDev, std::abs(sa - a.surfaceAt(glm::dvec3(1, 0, 0))));
    }
    const double dvb = std::abs(b.totalVolume() - v0b) / v0b, dvab = std::abs(a.totalVolume() - b.totalVolume()) / v0a;
    std::printf("    en reposo |v| max %.2e m/s · tras el bulto: CPU %.2f ms/paso, GPU %.2f ms/paso (%d pasos fuera, %.2f ms de pared) · diferencia max %.2e m (relieve %.3f m) · volumen GPU %+.1e, CPU-GPU %.1e\n",
                still, tA / 300, tB / 300, extSteps, extSteps ? gpuMs / extSteps : 0.0, maxDiff, maxDev, dvb, dvab);
    CHECK(extSteps > 0, "los pasos se hicieron de verdad en la GPU");
    CHECK(still < 1e-9, "el lago en reposo sigue quieto en la GPU");
    CHECK(maxDiff < 1e-5 * std::max(maxDev, 1e-3) + 1e-6, "con los mismos subpasos, la misma superficie que la CPU (la friccion va en float)");
    CHECK(dvb < 1e-9, "y sin crear ni perder agua (redondeo de sumar en otro orden)");
    // EL DESPLOME (222 m en una celda): con el margen del CFL la GPU no se descontrola.
    {
        WaterColumns c, d;
        make(c); make(d);
        d.setExternalStep([&](WaterColumns::ExternalStepView& v, double h, int k) { return gpu.step(v, h, k); });
        c.addVolume(drop, 2e5); d.addVolume(drop, 2e5);
        const double v0 = d.totalVolume();
        for (int i = 0; i < 120; ++i) { c.step(1.0); d.step(1.0); if ((i & 15) == 0) pumpWindowEvents(); }
        double dmax = 0.0, rel = 0.0;
        for (int i = 0; i < 4000; ++i) {
            const double x = -1900.0 + 3800.0 * (i % 80) / 79.0, y = -1900.0 + 3800.0 * (i / 80) / 49.0;
            const glm::dvec3 q = glm::normalize(glm::dvec3(kR, y, -x));
            const double sc = c.surfaceAt(q), sd = d.surfaceAt(q);
            if (!std::isfinite(sc) || !std::isfinite(sd)) continue;
            dmax = std::max(dmax, std::abs(sc - sd)); rel = std::max(rel, std::abs(sc - c.surfaceAt(glm::dvec3(1, 0, 0))));
        }
        // Con el margen de subpasos por defecto (la CPU reajusta a mitad de paso, la GPU no): otra
        // trayectoria del mismo esquema, así que solo se pide que no se descontrole y conserve.
        std::printf("    desplome de 222 m: diferencia max %.3f m (relieve %.3f m) · |v| max CPU %.2f GPU %.2f m/s · volumen GPU %+.1e\n",
                    dmax, rel, c.maxSpeed(), d.maxSpeed(), (d.totalVolume() - v0) / v0);
        CHECK(std::isfinite(d.totalVolume()) && d.maxSpeed() < 10.0 * std::max(c.maxSpeed(), 1.0), "el desplome no se descontrola en la GPU");
        CHECK(std::abs(d.totalVolume() - v0) / v0 < 1e-9, "ni crea agua");
    }
    // M2: ADVECCIÓN Y AIRE (abrigo de Jeffreys + arrastre). 15 m/s: alimenta olas que caben en las celdas
    // de ~30 m y sobre 20 m de fondo (ver `windFeedsCell`). Sin ráfagas (phillips 0): la CPU las rehace a
    // mitad de paso y la GPU una vez por paso, y aquí se compara la aritmética.
    {
        WaterColumns c, d;
        auto makeWindy = [&](WaterColumns& w) {
            make(w);
            w.setAdvection(true);
            w.setWind([](const glm::dvec3&) { return glm::dvec3(0.0, 15.0, 0.0); }, Haruka::Physics::Fluid::AirOnWater::kShelter, 0.0, 1.0);
        };
        makeWindy(c); makeWindy(d);
        d.setExtCflMargin(1.0);
        int ext = 0;
        d.setExternalStep([&](WaterColumns::ExternalStepView& v, double h, int k) {
            CHECK(v.advect && v.wind, "el paso de fuera lleva advección y aire");
            const bool r = gpu.step(v, h, k); ext += r; return r;
        });
        c.addVolume(drop, 2e3); d.addVolume(drop, 2e3);
        const double v0 = d.totalVolume();
        for (int i = 0; i < 300; ++i) { c.step(1.0); d.step(1.0); if ((i & 15) == 0) pumpWindowEvents(); }
        double dmax = 0.0, rel = 0.0;
        for (int i = 0; i < 4000; ++i) {
            const double x = -1900.0 + 3800.0 * (i % 80) / 79.0, y = -1900.0 + 3800.0 * (i / 80) / 49.0;
            const glm::dvec3 q = glm::normalize(glm::dvec3(kR, y, -x));
            const double sc = c.surfaceAt(q), sd = d.surfaceAt(q);
            if (!std::isfinite(sc) || !std::isfinite(sd)) continue;
            dmax = std::max(dmax, std::abs(sc - sd)); rel = std::max(rel, std::abs(sc - c.surfaceAt(glm::dvec3(1, 0, 0))));
        }
        std::printf("    con advección y viento de 15 m/s: diferencia max %.2e m (relieve %.3f m) · |v| max CPU %.3f GPU %.3f m/s · %d pasos fuera · volumen GPU %+.1e\n",
                    dmax, rel, c.maxSpeed(), d.maxSpeed(), ext, (d.totalVolume() - v0) / v0);
        CHECK(ext > 0, "los pasos con advección y aire se hicieron en la GPU");
        // La advección y el aire van en float (como en la CPU) pero sumados en otro orden.
        CHECK(dmax < 1e-4 * std::max(rel, 1e-3) + 1e-6, "con advección y viento, la misma superficie que la CPU");
        CHECK(std::abs(d.totalVolume() - v0) / v0 < 1e-9, "y sin crear ni perder agua");
    }
    // M3: TODO EL PASO, CON LA PRESIÓN NO HIDROSTÁTICA (el cuenco tiene 20 m sobre celdas de ~30 m: sus
    // teselas la llevan). Más advección y viento. El MISMO SISTEMA, pero la GPU precondiciona con Gauss-Seidel por
    // tesela y la CPU con Jacobi (Andoni, 30-10: "solo en la GPU"): paran en sitios distintos dentro de la
    // tolerancia. Dos vueltas:
    //  · con la de siempre (1e-4·|b|): medido 6,9e-4 m sobre 0,19 m (0,36 %: el error de cada solve, acumulado en
    //    300 pasos); se pide < 1 % del relieve, y que la GPU haga MENOS vueltas (1215 → 794);
    //  · con 1e-10 en las dos: medido 1,3e-9 m → se pide 1e-6 del relieve. Esto es lo que dice que es el mismo
    //    sistema y que el precondicionador no cambia la solución (con Jacobi en las dos era 4e-8 GL / 8e-10 VK).
    // COLUMNS_GPU_DEBUG: paso a paso, con el tamaño y |b|² del sistema en las dos. COLUMNS_GPU_NH_ONLY: sin
    // advección ni viento. COLUMNS_GPU_DT: segundos por paso (< CFL = un subpaso por paso).
    for (const double nhTol : { 1e-4, 1e-10 }) {
        WaterColumns c, d;
        auto makeNh = [&](WaterColumns& w) {
            make(w);
            w.setNhTolerance(nhTol);
            w.setNonHydrostatic(true); w.setAdvection(!std::getenv("COLUMNS_GPU_NH_ONLY"));
            if (!std::getenv("COLUMNS_GPU_NH_ONLY"))
                w.setWind([](const glm::dvec3&) { return glm::dvec3(0.0, 15.0, 0.0); }, Haruka::Physics::Fluid::AirOnWater::kShelter, 0.0, 1.0);
        };
        makeNh(c); makeNh(d);
        d.setExtCflMargin(1.0);
        int cpuN = 0; double cpuB2 = 0.0;
        if (std::getenv("COLUMNS_GPU_DEBUG"))
            c.setNhSolver([&](const WaterColumns::NhSystem& sys, double*) {
                cpuN = sys.n; cpuB2 = 0.0;
                for (int k = 0; k < sys.n; ++k) cpuB2 += sys.rhs[k] * sys.rhs[k];
                return -1;   // que resuelva la CPU: solo se mira el sistema
            });
        int ext = 0, itC = 0, itG = 0, shortSteps = 0; double resG = 0.0, msG = 0.0;
        d.setExternalStep([&](WaterColumns::ExternalStepView& v, double h, int k) {
            const bool r = gpu.step(v, h, k);
            if (r) { ++ext; itG += v.nhIters; resG = std::max(resG, v.nhRes); msG += gpu.lastMs(); shortSteps += gpu.nhShort(); }
            return r;
        });
        c.addVolume(drop, 2e3); d.addVolume(drop, 2e3);
        const double v0 = d.totalVolume();
        double tC = 0.0;
        const double stepS = std::getenv("COLUMNS_GPU_DT") ? std::atof(std::getenv("COLUMNS_GPU_DT")) : 1.0;
        for (int i = 0; i < 300; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            c.step(stepS);
            tC += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            itC += c.lastNhIterations();
            d.step(stepS);
            if (std::getenv("COLUMNS_GPU_DEBUG") && i < 8) {
                double m = 0.0;
                for (int q = 0; q < 4000; ++q) {
                    const double x = -1900.0 + 3800.0 * (q % 80) / 79.0, y = -1900.0 + 3800.0 * (q / 80) / 49.0;
                    const glm::dvec3 dq = glm::normalize(glm::dvec3(kR, y, -x));
                    const double sc = c.surfaceAt(dq), sd = d.surfaceAt(dq);
                    if (std::isfinite(sc) && std::isfinite(sd)) m = std::max(m, std::abs(sc - sd));
                }
                std::printf("    [dbg nh] paso %d: diferencia %.3e m · vueltas CPU %d GPU %d · rompen CPU %d GPU %d · subpasos %d/%d · ultimo subpaso: incognitas CPU %d GPU %d, |b|^2 CPU %.6e GPU %.6e\n", i, m,
                            c.lastNhIterations(), d.lastNhIterations(), c.lastBreakingCells(), d.lastBreakingCells(), c.lastSubsteps(), d.lastSubsteps(),
                            cpuN, gpu.nhLastUnknowns(), cpuB2, gpu.nhLastB2());
            }
            if ((i & 15) == 0) pumpWindowEvents();
        }
        double dmax = 0.0, rel = 0.0;
        for (int i = 0; i < 4000; ++i) {
            const double x = -1900.0 + 3800.0 * (i % 80) / 79.0, y = -1900.0 + 3800.0 * (i / 80) / 49.0;
            const glm::dvec3 q = glm::normalize(glm::dvec3(kR, y, -x));
            const double sc = c.surfaceAt(q), sd = d.surfaceAt(q);
            if (!std::isfinite(sc) || !std::isfinite(sd)) continue;
            dmax = std::max(dmax, std::abs(sc - sd)); rel = std::max(rel, std::abs(sc - c.surfaceAt(glm::dvec3(1, 0, 0))));
        }
        std::printf("    no hidrostatico + advección + viento (tolerancia %.0e): diferencia max %.2e m (relieve %.3f m) · vueltas CPU %d GPU %d (presupuesto %d, %d pasos cortos) · peor |r|/|b| GPU %.1e · CPU %.2f ms/paso, GPU %.2f ms/paso · %d pasos fuera · volumen GPU %+.1e\n",
                    nhTol, dmax, rel, itC, itG, gpu.nhBudget(), shortSteps, resG, tC / 300, ext ? msG / ext : 0.0, ext, (d.totalVolume() - v0) / v0);
        CHECK(ext > 0, "los pasos no hidrostaticos se hicieron en la GPU");
        CHECK(itG > 0, "y la GPU resolvio la presion (no se la salto)");
        CHECK(shortSteps == 0, "sin subpasos que se queden cortos de vueltas");
        if (nhTol > 1e-6) {
            CHECK(dmax < 1e-2 * std::max(rel, 1e-3), "la misma superficie que la CPU dentro de la tolerancia del solve (1 % del relieve)");
            CHECK(itG < itC, "el precondicionador por tesela hace menos vueltas que Jacobi");
        } else {
            CHECK(dmax < 1e-6 * std::max(rel, 1e-3) + 1e-9, "con el solve apretado, la misma superficie que la CPU (mismo sistema)");
        }
        CHECK(std::abs(d.totalVolume() - v0) / v0 < 1e-9, "y sin crear ni perder agua");
    }
    // M4: ASÍNCRONO, COMO EN EL JUEGO (`PlanetWater` con HARUKA_WATER_GPU=1). Cada frame: se abre, se recoge
    // SIN esperar lo lanzado antes y, si está libre, se lanza el paso siguiente DENTRO del frame; se cierra.
    // Nadie espera a la GPU. Tras los mismos pasos, la misma agua que la CPU (el paso completo de M3).
    {
        WaterColumns c, d;
        auto makeNh = [&](WaterColumns& w) {
            make(w);
            w.setNonHydrostatic(true); w.setAdvection(true);
            w.setWind([](const glm::dvec3&) { return glm::dvec3(0.0, 15.0, 0.0); }, Haruka::Physics::Fluid::AirOnWater::kShelter, 0.0, 1.0);
        };
        makeNh(c); makeNh(d);
        d.setExtCflMargin(1.0);
        Haruka::Renderer::GpuWaterColumns ag;
        CHECK(ag.init(g_dev), "el paso asíncrono se crea");
        Haruka::RHI::Context* cur = nullptr;
        int launched = 0, collected = 0, failed = 0;
        double launchMs = 0.0, collectMs = 0.0;
        size_t firstUp = 0, restUp = 0;
        WaterColumns::AsyncStep as;
        as.launch = [&](WaterColumns::ExternalStepView& v, double h, int k) {
            const bool r = ag.launch(cur, v, h, k);
            if (r) { (launched == 0 ? firstUp : restUp) += ag.lastUploadBytes(); ++launched; launchMs += ag.launchMs(); }
            return r;
        };
        as.collect = [&](WaterColumns::ExternalStepView& v, bool wait) {
            switch (ag.collect(cur, v, wait)) {
                case Haruka::Renderer::GpuWaterColumns::Poll::Done: ++collected; collectMs += ag.collectMs(); return 1;
                case Haruka::Renderer::GpuWaterColumns::Poll::Pending: return wait ? (++failed, -1) : 0;
                default: ++failed; return -1;
            }
        };
        d.setAsyncStep(as);
        c.addVolume(drop, 2e3); d.addVolume(drop, 2e3);
        const double v0 = d.totalVolume();
        constexpr int kSteps = 300;
        for (int i = 0; i < kSteps; ++i) c.step(1.0);
        int frames = 0, stepped = 0, waitFrames = 0;
        while ((stepped < kSteps || d.stepInFlight()) && frames < 20 * kSteps) {
            cur = g_dev->beginFrame();
            if (!cur) break;
            if (d.stepInFlight() && !d.finishStep(false)) ++waitFrames;
            if (!d.stepInFlight() && stepped < kSteps) { d.step(1.0); ++stepped; }
            g_dev->endFrame();
            ++frames;
            if ((frames & 15) == 0) pumpWindowEvents();
        }
        double dmax = 0.0, rel = 0.0;
        for (int i = 0; i < 4000; ++i) {
            const double x = -1900.0 + 3800.0 * (i % 80) / 79.0, y = -1900.0 + 3800.0 * (i / 80) / 49.0;
            const glm::dvec3 q = glm::normalize(glm::dvec3(kR, y, -x));
            const double sc = c.surfaceAt(q), sd = d.surfaceAt(q);
            if (!std::isfinite(sc) || !std::isfinite(sd)) continue;
            dmax = std::max(dmax, std::abs(sc - sd)); rel = std::max(rel, std::abs(sc - c.surfaceAt(glm::dvec3(1, 0, 0))));
        }
        std::printf("    asincrono en el frame (M4): %d pasos en %d frames (%d frames con el paso aun en vuelo) · %d lanzados, %d recogidos, %d fallidos · "
                    "lanzar %.2f ms, recoger %.2f ms (CPU, de media) · subida: primera %.0f KB, luego %.1f KB/paso · diferencia max %.2e m (relieve %.3f m) · volumen GPU %+.1e\n",
                    stepped, frames, waitFrames, launched, collected, failed, launched ? launchMs / launched : 0.0,
                    collected ? collectMs / collected : 0.0, firstUp / 1024.0, launched > 1 ? restUp / 1024.0 / (launched - 1) : 0.0,
                    dmax, rel, (d.totalVolume() - v0) / v0);
        CHECK(stepped == kSteps && !d.stepInFlight(), "todos los pasos se dieron y se recogieron");
        CHECK(launched > 0 && collected == launched && failed == 0, "cada paso lanzado en la GPU se recogio sin esperar (ninguno cayo a la CPU)");
        CHECK(dmax < 1e-2 * std::max(rel, 1e-3), "asincrono, la misma superficie que la CPU (dentro de la tolerancia del solve, ver M3)");
        CHECK(launched > 1 && restUp / (launched - 1) < firstUp / 4, "tras el primer paso solo se sube lo que cambio (menos de 1/4)");
        CHECK(std::abs(d.totalVolume() - v0) / v0 < 1e-9, "y sin crear ni perder agua");
    }
}

// ================================================================================================
// LA CELDA FINA EN LA COSTA DE VERDAD (decisión A del rizo, 2026-11-12). ¿Qué ola le llega a la franja de
// `ApicFluid` (1-4 m de fondo) si las columnas llevan el mar con celdas de 4, 2 o 1 m, y cuánto cuesta en la
// GPU? Todo lo del juego menos el planeta:
//  · el LECHO es el medido en el juego en 31,0899 / 126,066 rumbo 90 (`HARUKA_WATER_TRANSECT`, log
//    `transect_shore_1105_2227`: de 0,94 m en la orilla a 17,7 m a 1,2 km), con playa seca detrás;
//  · el MAR entra por la regla de `OpenSea::relaxTarget`: peso smoothstep(2, 3, kp·h)·(1 − drawWeight(celda, λp)),
//    τ = 1/ωp, con el estado de un mar de viento de 15 m/s como el que sirvió el juego (sd ~0,17 m → Hs 0,68 m,
//    λp 36 m): JONSWAP γ 3,3, unidireccional hacia la orilla, fases fijas, cada componente con su k del fondo;
//  · el VIENTO de 15 m/s hacia la orilla también encima de las columnas, y el paso ASÍNCRONO de `PlanetWater`
//    (M4), a pasos de `kStepS` = 0,1 s, medido con los mismos scopes de GPU ("agua.columnas", ".nh").
// Es una MEDIDA (no hay umbral de coste todavía). `COLUMNS_FINE_T` = segundos de mar (300),
// `COLUMNS_FINE_LEVELS` = niveles de tesela a medir ("16,17,18": ~4,3 / 2,2 / 1,1 m), `COLUMNS_FINE_NORELAX=1` = sin
// el mar de fuera (la CPU del paso sin la relajación de prueba, que cuesta más que la de `OpenSea`),
// `COLUMNS_FINE_NOGUST=1` = sin ráfagas. El paso va repartido por el pool como en `PlanetWater`.
// Diagnóstico de dónde se pierde la ola: `COLUMNS_FINE_MONO=<λ m>` (una sola ola), `_NOFRICTION`, `_NOWIND`, `_NOADV`,
// `_NHTOL=<tol>`. Medido 12-11: la pierde la ADVECCIÓN (aguas arriba, primer orden: ν ≈ |u|·dx/2).
void testColumnsFineCoast() {
    BEGIN("columnas: celda fina en la costa real (ola que llega a 1-4 m de fondo y coste en GPU)");
    constexpr double R = 6371000.0, g = 9.81, kPi = 3.141592653589793;
    // El perfil medido (distancia mar adentro desde la orilla de la cámara, m → fondo, m).
    static const double prof[][2] = { { 0, 0.94 }, { 25, 1.46 }, { 50, 1.77 }, { 100, 2.74 }, { 150, 3.67 }, { 200, 4.53 },
                                      { 300, 5.42 }, { 400, 6.42 }, { 600, 9.23 }, { 800, 13.55 }, { 1200, 17.72 } };
    constexpr int nProf = (int)(sizeof(prof) / sizeof(prof[0]));
    auto depthOf = [](double s) {   // fondo (m, + hacia abajo); por fuera de lo medido sigue la pendiente del extremo
        int i = 0;
        if (s <= prof[0][0]) i = 0; else if (s >= prof[nProf - 1][0]) i = nProf - 2; else while (prof[i + 1][0] < s) ++i;
        const double t = (s - prof[i][0]) / (prof[i + 1][0] - prof[i][0]);
        return prof[i][1] + t * (prof[i + 1][1] - prof[i][1]);
    };
    const double beachM = 80.0, seaM = 1240.0, widthM = 140.0;   // playa seca detrás de la orilla · mar · ancho
    // EL MAR: JONSWAP de Hs y λp (los del juego a 15 m/s), de 0,8·fp a 3·fp (λ de 56 a 4 m).
    const double Hs = 0.68, lamP = 36.0, kP = 2.0 * kPi / lamP, omP = std::sqrt(g * kP), fP = omP / (2.0 * kPi);
    constexpr int kComp = 32;
    double amp[kComp], om[kComp], ph[kComp];
    {
        double S[kComp], sum = 0.0;
        const double f0 = 0.8 * fP, f1 = 3.0 * fP, df = (f1 - f0) / kComp;
        uint32_t seed = 12345u;
        for (int i = 0; i < kComp; ++i) {
            const double f = f0 + (i + 0.5) * df, sg = f <= fP ? 0.07 : 0.09;
            const double r = std::exp(-0.5 * std::pow((f - fP) / (sg * fP), 2.0));
            S[i] = std::pow(f, -5.0) * std::exp(-1.25 * std::pow(fP / f, 4.0)) * std::pow(3.3, r) * df;
            sum += S[i];
            om[i] = 2.0 * kPi * f;
            seed = seed * 1664525u + 1013904223u; ph[i] = 2.0 * kPi * (seed >> 8) / 16777216.0;
        }
        const double m0 = Hs * Hs / 16.0;
        for (int i = 0; i < kComp; ++i) amp[i] = std::sqrt(2.0 * m0 * S[i] / sum);
        // `COLUMNS_FINE_MONO=<λ m>`: diagnóstico, toda la energía en UNA ola de ese largo (en hondo).
        if (const char* e = std::getenv("COLUMNS_FINE_MONO")) {
            for (int i = 0; i < kComp; ++i) amp[i] = 0.0;
            amp[0] = std::sqrt(2.0 * m0); om[0] = std::sqrt(g * 2.0 * kPi / std::atof(e));
        }
    }
    auto kOf = [&](double w, double h) {   // dispersión lineal con fondo h (Newton)
        double k = w * w / g;
        for (int it = 0; it < 30; ++it) { const double th = std::tanh(k * h); const double f = g * k * th - w * w;
            const double df = g * th + g * k * h * (1.0 - th * th); k -= f / df; }
        return k;
    };
    // Fase de cada componente desde la orilla: θ(s) = ∫ k(h(s')) ds' (tabla a 1 m), y su celeridad ω/k.
    const int nS = (int)seaM + 2;
    std::vector<float> theta((size_t)nS * kComp), cel((size_t)nS * kComp);
    for (int i = 0; i < kComp; ++i) {
        double th = 0.0;
        for (int s = 0; s < nS; ++s) {
            const double k = kOf(om[i], std::max(depthOf(s + 0.5), 0.05));
            theta[(size_t)s * kComp + i] = (float)th; cel[(size_t)s * kComp + i] = (float)(om[i] / k);
            th += k;
        }
    }
    auto smoothstep = [](double a, double b, double x) { const double t = std::clamp((x - a) / (b - a), 0.0, 1.0); return t * t * (3.0 - 2.0 * t); };

    std::vector<int> levels = { 16, 17, 18 };
    if (const char* e = std::getenv("COLUMNS_FINE_LEVELS")) {
        levels.clear();
        for (const char* p = e; *p;) { levels.push_back(std::atoi(p)); while (*p && *p != ',') ++p; if (*p) ++p; }
    }
    const double T = std::getenv("COLUMNS_FINE_T") ? std::atof(std::getenv("COLUMNS_FINE_T")) : 300.0;
    const double kStepS = 0.1, tMeas = std::max(0.0, T - 150.0);   // lo medido: los últimos 150 s (la ola tarda ~100 s en cruzar)
    constexpr int kProbes = 7;
    const double probeD[kProbes] = { 17.0, 14.0, 11.0, 8.0, 4.0, 2.0, 1.0 };   // fondos donde se mide (los 3 primeros: donde entra el mar)
    double probeS[kProbes];
    for (int p = 0; p < kProbes; ++p) { double s = 0.0; while (depthOf(s) < probeD[p]) s += 0.25; probeS[p] = s; }

    for (const int L : levels) {
        // Las teselas: x hacia mar adentro, centradas en FRONT.
        const glm::dvec3 a0 = WaterColumns::cellCenterDir(tileKey(0, L, 1 << (L - 1), 1 << (L - 1)), 0.0, 16.0);
        const glm::dvec3 a1 = WaterColumns::cellCenterDir(tileKey(0, L, 1 << (L - 1), 1 << (L - 1)), 32.0, 16.0);
        const double tileM = glm::length(a1 - a0) * R, cellM = tileM / 32.0;
        const int nx = (int)std::ceil((beachM + seaM) / tileM), ny = std::max(1, (int)std::lround(widthM / tileM));
        const int x0 = (1 << (L - 1)) - nx / 2, y0 = (1 << (L - 1)) - ny / 2;
        const glm::dvec3 c0 = WaterColumns::cellCenterDir(tileKey(0, L, x0, y0), 0.0, 0.5 * 32.0 * ny);
        const glm::dvec3 c1 = WaterColumns::cellCenterDir(tileKey(0, L, x0 + nx - 1, y0), 32.0, 0.5 * 32.0 * ny);
        const glm::dvec3 ex = glm::normalize(c1 - c0);
        auto sOf = [=](const glm::dvec3& d) { return glm::dot(d - c0, ex) * R - beachM; };   // mar adentro desde la orilla
        // La fila del centro, a `s` m de la orilla.
        const int midTile = ny / 2;
        const double midCj = (ny % 2) ? 16.0 : 0.5;
        auto at = [&](double s) {
            const double ci = (s + beachM) / cellM;
            const int t = std::clamp((int)(ci / 32.0), 0, nx - 1);
            return WaterColumns::cellCenterDir(tileKey(0, L, x0 + t, y0 + midTile), ci - 32.0 * t, midCj);
        };

        WaterColumns w;
        // Repartido por el pool, como `PlanetWater` (sin esto la CPU del paso sale ×hilos).
        w.setParallel([](size_t n, const std::function<void(size_t)>& fn) {
            Haruka::Core::Jobs::jobs().parallelFor(0, n, fn, Haruka::Core::Jobs::Priority::Frame);
        });
        w.init(R, [=](const glm::dvec3& d, double) { return -depthOf(sOf(d)); },
                  [=](const glm::dvec3& d) { return depthOf(sOf(d)) > 0.0 ? 0.0 : std::numeric_limits<double>::quiet_NaN(); });
        w.reserveTiles(nx * ny + 8);
        for (int y = 0; y < ny; ++y) for (int x = 0; x < nx; ++x) w.addTile(tileKey(0, L, x0 + x, y0 + y));
        w.setOpenSea(0.0, -200.0);
        if (std::getenv("COLUMNS_FINE_NOFRICTION")) w.setManning(0.0f);   // diagnóstico: ¿se la come el rozamiento?
        if (std::getenv("COLUMNS_FINE_NOADV")) w.setAdvection(false);      // diagnóstico: ¿la advección?
        if (const char* e = std::getenv("COLUMNS_FINE_NHTOL")) w.setNhTolerance(std::atof(e));   // diagnóstico: ¿el solve NH corto?   // como `PlanetWater` (kOpenSeaBelowM): aquí ninguna celda es depósito
        // `COLUMNS_FINE_NOGUST=1`: sin ráfagas (para separar su coste de CPU).
        if (!std::getenv("COLUMNS_FINE_NOWIND")) w.setWind([=](const glm::dvec3&) { return -15.0 * ex; }, Haruka::Physics::Fluid::AirOnWater::kShelter,
                  std::getenv("COLUMNS_FINE_NOGUST") ? 0.0 : Haruka::Physics::Fluid::AirOnWater::kPhillips);
        double relaxMs = 0.0;
        if (!std::getenv("COLUMNS_FINE_NORELAX")) w.setRelaxation([&](const WaterColumns::RelaxBatch& q) {
            const auto r0 = std::chrono::steady_clock::now();
            const double t = w.time();
            for (int i = 0; i < q.n; ++i) {
                const int c = q.cell[i];
                WaterColumns::RelaxTarget& r = q.out[i];
                const double h = q.depthM[c];
                r.w = smoothstep(2.0, 3.0, kP * h) * (1.0 - smoothstep(0.125, 0.25, q.cellM[c] / lamP));
                r.eta = 0.0; r.Q = glm::dvec3(0.0);
                if (r.w <= 0.0) continue;
                const double s = std::clamp(sOf(q.dir[c]), 0.0, (double)(nS - 1));
                const size_t row = (size_t)s * kComp;
                double eta = 0.0, qx = 0.0;
                for (int k = 0; k < kComp; ++k) {
                    const double e = amp[k] * std::cos(theta[row + k] + om[k] * t + ph[k]);
                    eta += e; qx += cel[row + k] * e;
                }
                r.eta = eta; r.Q = -ex * qx;   // hacia la orilla
            }
            relaxMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();
        }, 1.0 / omP);

        Haruka::Renderer::GpuWaterColumns ag;
        CHECK(ag.init(g_dev), "el paso asíncrono se crea");
        Haruka::RHI::Context* cur = nullptr;
        int launched = 0, collected = 0, failed = 0;
        double launchMs = 0.0, collectMs = 0.0;
        WaterColumns::AsyncStep as;
        as.launch = [&](WaterColumns::ExternalStepView& v, double h, int k) {
            HARUKA_GPU_SCOPE("agua.columnas");
            const bool r = ag.launch(cur, v, h, k);
            if (r) { ++launched; launchMs += ag.launchMs(); }
            return r;
        };
        as.collect = [&](WaterColumns::ExternalStepView& v, bool wait) {
            switch (ag.collect(cur, v, wait)) {
                case Haruka::Renderer::GpuWaterColumns::Poll::Done: ++collected; collectMs += ag.collectMs(); return 1;
                case Haruka::Renderer::GpuWaterColumns::Poll::Pending: return wait ? (++failed, -1) : 0;
                default: ++failed; return -1;
            }
        };
        w.setAsyncStep(as);
        const double v0 = w.totalVolume();

        // Lo medido en cada sonda: η (media, cuadrados, extremos), la velocidad hacia la orilla y la pendiente.
        struct Acc { double n = 0, se = 0, see = 0, su2 = 0, ss2 = 0, lo = 1e9, hi = -1e9; } acc[kProbes];
        double profRebuild = 0.0, profRelax = 0.0, profWake = 0.0, finishWall = 0.0, stepOnlyWall = 0.0, profSub = 0.0, profColl = 0.0;
        double gpuMs = 0.0, nhMs = 0.0, stepWallMs = 0.0; int gpuSteps = 0, maxBreak = 0, stepped = 0, frames = 0;
        const int nSteps = (int)std::lround(T / kStepS);
        while ((stepped < nSteps || w.stepInFlight()) && frames < 20 * nSteps) {
            cur = g_dev->beginFrame();
            if (!cur) break;
            const auto f0 = std::chrono::steady_clock::now();
            bool sample = false;
            if (w.stepInFlight() && w.finishStep(false)) sample = true;
            const auto f1 = std::chrono::steady_clock::now();
            finishWall += std::chrono::duration<double, std::milli>(f1 - f0).count();
            if (!w.stepInFlight() && stepped < nSteps) {
                w.step(kStepS); ++stepped;
                stepOnlyWall += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - f1).count();
                const auto& pf = w.lastProfile();
                profRebuild += pf.rebuildMs; profRelax += pf.relaxMs; profWake += pf.wakeMs + pf.sleepMs; profSub += pf.substepMs; profColl += pf.collectMs;
            }
            stepWallMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - f0).count();
            g_dev->endFrame();
            ++frames;
            for (const auto& sc : g_dev->gpuScopes()) {
                if (sc.name == "agua.columnas") { gpuMs += sc.ms; ++gpuSteps; }
                else if (sc.name == "agua.columnas.nh") nhMs += sc.ms;
            }
            if ((frames & 15) == 0) pumpWindowEvents();
            if (!sample || w.time() < tMeas) continue;
            maxBreak = std::max(maxBreak, w.lastBreakingCells());
            for (int p = 0; p < kProbes; ++p) {
                const double e = w.surfaceAt(at(probeS[p]));
                if (!std::isfinite(e)) continue;
                const double u = -glm::dot(w.velocityAt(at(probeS[p])), ex);
                const double sl = (w.surfaceAt(at(probeS[p] - cellM)) - w.surfaceAt(at(probeS[p] + cellM))) / (2.0 * cellM);
                Acc& A = acc[p];
                A.n += 1; A.se += e; A.see += e * e; A.su2 += u * u; A.ss2 += std::isfinite(sl) ? sl * sl : 0.0;
                A.lo = std::min(A.lo, e); A.hi = std::max(A.hi, e);
            }
        }
        const double areaKm2 = nx * ny * tileM * tileM * 1e-6;
        const double gpuPerStep = gpuSteps ? gpuMs / gpuSteps : 0.0, nhPerStep = gpuSteps ? nhMs / gpuSteps : 0.0;
        // Por frame a 60 fps: un paso cada kStepS.
        const double perFrame = gpuPerStep * (1.0 / 60.0) / kStepS;
        std::printf("    celda %.2f m (nivel %d) · %d x %d teselas, %d celdas, %.3f km2 · GPU %.2f ms/paso (no hidrostatico %.2f) = %.2f ms/frame a 60 fps"
                    " · %.1f ns/celda · %d pasos en %d frames, %d fallidos · volumen %+.1e\n",
                    cellM, L, nx, ny, w.cellCount(), areaKm2, gpuPerStep, nhPerStep, perFrame, 1e6 * gpuPerStep / std::max(1, w.cellCount()),
                    stepped, frames, failed, (w.totalVolume() - v0) / v0);
        const double sN = std::max(1, stepped);
        std::printf("      CPU por paso %.2f ms de pared (recogida %.2f · step %.2f; con la relajacion de prueba, que es mas cara que la del juego: medir con COLUMNS_FINE_NORELAX=1): lanzar %.2f · recoger %.2f · enlaces %.2f · relajar %.2f · despertar/dormir %.2f · llamada de lanzar %.2f · activas %.2f\n",
                    stepWallMs / sN, finishWall / sN, stepOnlyWall / sN, launched ? launchMs / launched : 0.0, collected ? collectMs / collected : 0.0,
                    profRebuild / sN, profRelax / sN, profWake / sN, profSub / sN, profColl / sN);
        for (int p = 0; p < kProbes; ++p) {
            const Acc& A = acc[p];
            if (A.n < 2) { std::printf("      fondo %.0f m (a %.0f m): sin datos\n", probeD[p], probeS[p]); continue; }
            const double mean = A.se / A.n, sd = std::sqrt(std::max(0.0, A.see / A.n - mean * mean));
            std::printf("      fondo %.0f m (a %4.0f m de la orilla): Hs %.3f m · cresta-valle max %.3f m · |u| rms %.3f m/s · pendiente rms %.4f\n",
                        probeD[p], probeS[p], 4.0 * sd, A.hi - A.lo, std::sqrt(A.su2 / A.n), std::sqrt(A.ss2 / A.n));
        }
        std::printf("      columnas rompiendo (max) %d · relajacion de prueba (CPU sumada de todos los hilos) %.2f ms/paso\n",
                    maxBreak, stepped ? relaxMs / stepped : 0.0);
        CHECK(launched > 0 && failed == 0, "los pasos se dieron en la GPU, sin caer a la CPU");
        CHECK(std::isfinite(w.totalVolume()), "el mar no revienta");
        CHECK(acc[kProbes - 1].n > 1 && acc[kProbes - 1].see / acc[kProbes - 1].n > 0.0, "la ola llega a 1 m de fondo");
    }
}
#else
void testColumnsFineCoast() { BEGIN("columnas: celda fina en la costa (sin modulo FLUIDS)"); }
void testColumnsGpuSolve() { BEGIN("columnas: solve en GPU (sin modulo FLUIDS)"); }
void testColumnsGpuStep() { BEGIN("columnas: paso en GPU (sin modulo FLUIDS)"); }
#endif
