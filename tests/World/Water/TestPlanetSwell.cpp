// ================================================================================================
// EL OLEAJE DEL PLANETA EN EL JUEGO (`World/Water/PlanetSwell`), con el planeta y el clima DE VERDAD:
// el océano sale del campo de alturas que hornea el juego (`<bakes>/<clave>_height.hfield`, el mismo
// `m_heightCPU` del que sale el lecho de las columnas) y el viento de `WeatherSystem` con la semilla del
// planeta del juego.
//
// At the spawn coast (31.08 N / 126.06) the local wind is ~1 m/s (the zonal wind crosses zero at 30°),
// so the sea is flat without swell. Measured here, on the path the game uses:
//   · cuánto cuesta ARRANCAR (días de oleaje del planeta) y mantenerlo (un paso de `stepS`);
//   · que el océano del planeta tiene un oleaje de planeta: Hs media del océano (Tierra ~2,5 m, con su viento
//     de ~7 m/s; aquí 5,8 m/s, así que algo menos) y en las franjas de poniente más que en las de calma;
//   · que A ESA COSTA LLEGA MAR DE FONDO aunque allí no sople: Hs y periodo de pico, y el viento local.
// Sin el campo horneado (otra máquina, CI) se salta: `HARUKA_HFIELD=<ruta>` para darlo.
// ================================================================================================
#include "Common/TestCommon.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Core/Modules.h"
#include "Haruka/World/Terrain/TerrainDetail.h"
#include "Haruka/World/Terrain/TerrainLOD.h"
#include "Haruka/World/Water/PlanetSwell.h"
#include "Haruka/World/WeatherSystem.h"

#ifdef HARUKA_MOD_FLUIDS
namespace {
constexpr double kPi = 3.14159265358979323846;

Haruka::Core::Jobs::JobSystem& pool() {
    static Haruka::Core::Jobs::JobSystem js(std::max(1u, std::thread::hardware_concurrency() - 1));
    return js;
}

std::string findHfield() {
    if (const char* e = std::getenv("HARUKA_HFIELD")) return e;
    for (const char* d : { "bakes", "../bakes", "../../bakes", "../Survival/build/bin/bakes", "../../Survival/build/bin/bakes",
                           "../../../Survival/build/bin/bakes" }) {
        std::error_code ec;
        if (!std::filesystem::is_directory(d, ec)) continue;
        for (const auto& f : std::filesystem::directory_iterator(d, ec))
            if (f.path().string().find("_height.hfield") != std::string::npos) return f.path().string();
    }
    return {};
}

/// La dirección de un lat/lon del juego (la de `SURVIVAL_SPAWN`).
glm::dvec3 spawnDir(double latD, double lonD) {
    const double la = latD * kPi / 180.0, lo = lonD * kPi / 180.0;
    return glm::dvec3(std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo));
}
} // namespace

void test_planet_swell() {
    beginTest("planet_swell");
    namespace T = Haruka::World::Terrain;
    using Haruka::World::Water::PlanetSwell;
    const std::string path = findHfield();
    if (path.empty()) { std::printf("    (sin campo de alturas horneado: HARUKA_HFIELD=<ruta>)\n"); return; }
    std::ifstream f(path, std::ios::binary);
    char magic[4]; int32_t ver = 0, hw = 0, hh = 0; float baseR = 0.0f;
    f.read(magic, 4); f.read((char*)&ver, 4); f.read((char*)&hw, 4); f.read((char*)&hh, 4); f.read((char*)&baseR, 4);
    std::vector<float> height((size_t)hw * hh);
    f.read((char*)height.data(), (std::streamsize)(height.size() * sizeof(float)));
    CHECK(f.good() && hw > 0 && hh > 0, "se lee el campo de alturas del juego");
    if (!f.good()) return;

    // EL OCÉANO: el lecho del juego bajo el mar en la celda (9 muestras: una celda de 5° con media costa es MAR si
    // la mayoría lo es; la tierra absorbe lo que le llega).
    auto bed = [&](const glm::dvec3& d) { return T::sampleHeightField(glm::dvec3(d), hw, hh, height.data()); };
    const PlanetSwell::OceanFn ocean = PlanetSwell::oceanFromBed([&](const glm::dvec3& d) { return (double)bed(d); });   // la regla del juego

    PlanetSwell sw;
    PlanetSwell::Config c; c.radius = 6371000.0;   // un planeta como la Tierra
    sw.init(c, ocean);
    sw.setParallel([](size_t n, const std::function<void(size_t)>& fn) { pool().parallelFor(0, n, fn); });
    int oceanCells = 0;
    for (int j = 0; j < sw.model().nlat(); ++j)
        for (int i = 0; i < sw.model().nlon(); ++i) oceanCells += sw.model().isOcean(i, j) ? 1 : 0;

    Haruka::World::WeatherSystem wx;
    wx.configure(0u, 6371000.0);                         // la semilla del planeta del juego (`main.scene`)
    const double t0 = 3.0 * 86400.0;          // hora del mundo a la que se mira
    sw.setTime(t0 - c.spinUpS);
    const auto a = std::chrono::steady_clock::now();
    sw.advanceTo(t0, wx);
    const double spinS = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
    const auto b = std::chrono::steady_clock::now();
    sw.advanceTo(t0 + c.stepS, wx);
    const double stepMs = 1000.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() - b).count();
    std::printf("    malla %dx%d de %.0f° · %d celdas de mar · arranque %.1f dias en %.1f s · un paso de %.0f min en %.0f ms\n",
                sw.model().nlon(), sw.model().nlat(), c.cellDeg, oceanCells, c.spinUpS / 86400.0, spinS, c.stepS / 60.0, stepMs);

    // El oleaje del océano, por franjas de latitud.
    const auto& o = sw.model();
    double sum = 0.0; int n = 0;
    double band[9] = {}; int bandN[9] = {};
    for (int j = 0; j < o.nlat(); ++j)
        for (int i = 0; i < o.nlon(); ++i) {
            if (!o.isOcean(i, j)) continue;
            const auto st = o.waves().stats(o.cell(i, j));
            const glm::dvec3 d = o.cellDir(i, j);
            const int k = std::min(8, (int)(std::abs(std::asin(std::clamp(d.y, -1.0, 1.0))) * 180.0 / kPi / 10.0));
            sum += st.Hs; ++n; band[k] += st.Hs; ++bandN[k];
        }
    const double meanHs = n ? sum / n : 0.0;
    std::printf("    Hs media del oceano %.2f m (Tierra ~2,5 con ~7 m/s de viento)\n", meanHs);
    for (int k = 0; k < 8; ++k)
        if (bandN[k]) std::printf("      %2d-%2d°: Hs %.2f m (%d celdas)\n", 10 * k, 10 * k + 10, band[k] / bandN[k], bandN[k]);

    // LA COSTA DE ANDONI, y un mar de poniente para comparar.
    struct Sitio { const char* nombre; double lat, lon; };
    for (const Sitio& s : { Sitio{ "costa 31,08 / 126,06 (spawn)", 31.08, 126.06 }, Sitio{ "mar hondo 45 / 10", 45.0, 10.0 } }) {
        const glm::dvec3 d = spawnDir(s.lat, s.lon);
        wx.setTime(t0 + c.stepS);
        const glm::dvec3 U = wx.windAt(d);
        const auto st = sw.model().statsAt(d);
        std::printf("    %s: viento %.1f m/s · Hs %.2f m · periodo de pico %.1f s (ola de %.0f m) · va hacia %.0f° desde el este\n",
                    s.nombre, glm::length(U), st.Hs, st.fp > 0 ? 1.0 / st.fp : 0.0,
                    st.fp > 0 ? 9.81 / (2.0 * kPi * st.fp * st.fp) : 0.0, st.meanDir * 180.0 / kPi);
    }
    const auto costa = sw.model().statsAt(spawnDir(31.08, 126.06));
    CHECK(oceanCells > 200, "hay oceano en la malla");
    CHECK(meanHs > 0.8 && meanHs < 4.0, "Hs media del oceano de un planeta como la Tierra (0,8-4 m)");
    CHECK(costa.Hs > 0.2, "a la costa de las calmas le llega mar de fondo (Hs > 0,2 m)");
    CHECK(spinS < 120.0, "el arranque cabe en una carga de fondo (< 2 min)");
}
#else
void test_planet_swell() { beginTest("planet_swell"); std::printf("    (sin modulo FLUIDS)\n"); }
#endif

HARUKA_REGISTER_TESTS(
    { "planet_swell", test_planet_swell });
