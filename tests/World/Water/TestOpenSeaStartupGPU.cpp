/**
 * @file TestOpenSeaStartupGPU.cpp
 * @brief EL ARRANQUE DEL MAR ABIERTO (17-11, Andoni: test antes de volver al juego). El mar abierto (`OpenSea`, HOS en la
 *        GPU) arranca en un trozo de 7 m y lo dobla hasta que le cabe el MAR DE FONDO (`PlanetSwell`); hasta entonces el
 *        arranque del agua no empieza y la franja 3D no se siembra (medido en el juego: ~21 s de dobleces de uno en uno).
 *        Con doblarlo de una (17-11) hubo un cuelgue de GPU (`ring gfx timeout`) 2,5 min después: revertido hasta tener esto.
 *
 * Lo esperado, acotado, en la costa del spawn (31,0899 / 126,0716) con el campo de alturas horneado del juego:
 *  1. la GPU no se cuelga (una fence por segundo, esperada con tope);
 *  2. el mar se pone al día y le llega el mar de fondo, y el trozo acaba cabiéndole (`kSwellHoldWaves` olas de pico);
 *  3. el estado no tiene más mar de fondo del que llega: Hs del estado ≤ 1,3 × lo que cabe en el trozo (en el juego: 1,67 frente a 0,78).
 * Imprime cuándo pasa cada cosa (s de mar), para medir el arranque.
 */
#include "RHI/Common/RHITestCommon.h"
#include "Haruka/Core/Modules.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef HARUKA_MOD_FLUIDS
#include "Haruka/World/Terrain/TerrainDetail.h"
#include "Haruka/World/Terrain/TerrainLOD.h"
#include "Haruka/World/Water/OpenSea.h"
#include "Haruka/World/WeatherSystem.h"

namespace {
std::string findBake(const std::string& suffix, bool partial) {
    for (const char* d : { "bakes", "../bakes", "../../bakes", "../Survival/build/bin/bakes", "../../Survival/build/bin/bakes",
                           "../../../Survival/build/bin/bakes" }) {
        std::error_code ec;
        if (!std::filesystem::is_directory(d, ec)) continue;
        for (const auto& f : std::filesystem::directory_iterator(d, ec)) {
            const std::string p = f.path().string();
            if (partial ? p.find(suffix) != std::string::npos : f.path().filename() == suffix) return p;
        }
    }
    return {};
}
}  // namespace

void testOpenSeaStartup() {
    BEGIN("mar abierto: arranca sin colgar la GPU, le cabe el mar de fondo y su estado no tiene de mas");
    namespace T = Haruka::World::Terrain;
    using Haruka::World::Water::OpenSea;
    const std::string hf = std::getenv("HARUKA_HFIELD") ? std::getenv("HARUKA_HFIELD") : findBake("_height.hfield", true);
    const std::string hos = findBake("hos_sea.bin", false);
    if (hf.empty() || hos.empty()) { std::printf("    (sin bakes del juego: campo de alturas y hos_sea.bin)\n"); return; }
    if (!std::getenv("HARUKA_HOS_STATE")) setenv("HARUKA_HOS_STATE", hos.c_str(), 1);
    std::ifstream in(hf, std::ios::binary);
    char magic[4]; int32_t ver = 0, hw = 0, hh = 0; float baseR = 0.0f;
    in.read(magic, 4); in.read((char*)&ver, 4); in.read((char*)&hw, 4); in.read((char*)&hh, 4); in.read((char*)&baseR, 4);
    std::vector<float> height((size_t)hw * hh);
    in.read((char*)height.data(), (std::streamsize)(height.size() * sizeof(float)));
    CHECK(in.good() && hw > 0 && baseR > 0.0f, "se lee el campo de alturas del juego");
    if (!in.good()) return;

    Haruka::World::WeatherSystem wx;
    wx.configure(0u);                                   // la semilla del planeta del juego (`main.scene`)
    const double kPi = 3.14159265358979323846, la = 31.0899 * kPi / 180.0, lo = 126.0716 * kPi / 180.0;
    const glm::dvec3 dir(std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo));
    const double R = baseR;
    OpenSea sea;
    OpenSea::Frame f;
    f.planetCenter = glm::dvec3(0.0); f.planetRadius = R; f.seaLevelM = 0.0; f.weather = &wx;
    f.cameraPos = dir * (R + 1.7);
    f.bed = [&](const glm::dvec3& d) { return (double)T::sampleHeightField(T::equirectUV(glm::vec3(glm::normalize(d))), hw, hh, height.data()); };
    f.dt = 1.0 / 60.0;
    // EN CALMA, como en el juego (31,09 / 126,07 a ~1 m/s: el trozo arranca en 7 m y se dobla 7-8 veces): la hora de menos
    // viento aquí en 3 días (cada 10 min). `OPENSEA_T0=<s>` para otra.
    double t0 = 3.0 * 86400.0, uMin = 1e9;
    if (const char* e = std::getenv("OPENSEA_T0")) t0 = std::atof(e);
    else for (double tt = 86400.0; tt < 4.0 * 86400.0; tt += 600.0) {
        wx.setTime(tt);
        const double u = glm::length(glm::dvec3(wx.windAt(dir)));
        if (u < uMin) { uMin = u; t0 = tt; }
    }
    wx.setTime(t0);
    std::printf("    arranque a t0 %.0f s (viento aqui %.2f m/s)\n", t0, glm::length(glm::dvec3(wx.windAt(dir))));
    static const double s_secs = std::getenv("OPENSEA_START_S") ? std::atof(std::getenv("OPENSEA_START_S")) : 120.0;
    const auto w0 = std::chrono::steady_clock::now();
    double tLive = -1.0, tSwell = -1.0, tFits = -1.0, worstStateRel = 0.0, lastL = 0.0;
    int doublings = 0, frames = 0;
    double e1 = 0.0, e2 = 0.0; int en = 0;   // LA OLA JUNTO A LA CÁMARA (el último minuto): lo que llega a la costa
    const glm::dvec3 ax = glm::normalize(glm::cross(dir, glm::dvec3(0, 1, 0))), az = glm::cross(dir, ax);
    bool hung = false;
    Haruka::RHI::FenceHandle fence{};
    for (double t = 0.0; t < s_secs && !hung; t += f.dt, ++frames) {
        Context* c = g_dev->beginFrame();
        if (!c) break;
        if (Haruka::RHI::valid(fence)) {   // la del segundo anterior: si no salta en 5 s, la GPU está colgada
            if (!c->waitFence(fence, 5000000000ull)) hung = true;
            c->deleteFence(fence); fence = {};
        }
        wx.setTime(t0 + t);
        f.ctx = c; f.time = t0 + t;
        sea.update(f);
        if (frames % 60 == 0) fence = c->signalFence();
        g_dev->endFrame();
        pumpWindowEvents();
        const double L = sea.bandLength(0);
        if (L > lastL * 1.5 && lastL > 0.0) ++doublings;
        lastL = L;
        if (tLive < 0.0 && sea.live()) tLive = t;
        const OpenSea::SwellInfo si = sea.swellInfo();
        if (tSwell < 0.0 && sea.swellReady() && si.hs > 0.05) tSwell = t;
        if (tFits < 0.0 && si.lp > 0.0 && L >= 6.0 * si.lp) tFits = t;
        if (tFits >= 0.0 && t > tFits + 10.0 && si.targetHs > 0.0) worstStateRel = std::max(worstStateRel, si.stateHs / si.targetHs);
        if (t > s_secs - 60.0 && frames % 30 == 0)
            for (int q = 0; q < 16; ++q) {
                const double a = q * 0.3926990817, r = 25.0 * (1 + q % 4);
                const double e = sea.elevationAt(f.cameraPos + (ax * std::cos(a) + az * std::sin(a)) * r, 1e4, 1e4);
                e1 += e; e2 += e * e; ++en;
            }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();
    const OpenSea::SwellInfo si = sea.swellInfo();
    std::printf("    %d frames (%.0f s de mar) en %.1f s · al dia t %.1f s · mar de fondo t %.1f s (Hs %.2f m, ola %.0f m) · le cabe t %.1f s"
                " (trozo %.0f m, %d dobleces) · estado/cabe max %.2f (ahora %.2f / %.2f m)\n",
                frames, frames * f.dt, wall, tLive, tSwell, si.hs, si.lp, tFits, sea.bandLength(0), doublings, worstStateRel, si.stateHs, si.targetHs);
    const double em = en ? e1 / en : 0.0, erms = en ? std::sqrt(std::max(e2 / en - em * em, 0.0)) : 0.0;
    std::printf("    la ola junto a la camara (ultimo minuto, 16 puntos a 25-100 m): rms %.3f m (Hs ~%.2f m) · trozo %.0f m\n", erms, 4.0 * erms, sea.bandLength(0));
    CHECK(!hung, "la GPU no se cuelga (fence por segundo, tope 5 s)");
    CHECK(tLive >= 0.0, "el mar se pone al dia");
    CHECK(tSwell >= 0.0, "le llega el mar de fondo");
    CHECK(tFits >= 0.0, "el trozo acaba cabiendole al mar de fondo");
    CHECK(tFits >= 0.0 && worstStateRel <= 1.3, "el estado no tiene mas mar de fondo del que cabe (<= 1,3 x)");
    sea.shutdown();
}
#else
void testOpenSeaStartup() { BEGIN("mar abierto: arranque"); std::printf("    (sin modulo FLUIDS)\n"); }
#endif
