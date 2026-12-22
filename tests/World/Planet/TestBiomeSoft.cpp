// ================================================================================================
// EL CLASIFICADOR DE BIOMAS SUAVE (Planet::softBiomeWeight, gemelo lib/biome_soft.glsl)
//
//  · Suma 1 sobre todos los biomas, en cualquier punto.
//  · Lejos de los umbrales coincide con `classifyBiome` (el de siempre): 1 en su bioma, 0 en el resto.
//  · Es continuo: cruzar una frontera de bioma no da un salto.
//  · Con la capa de hierba de Survival (`when` por biomas), la frontera pradera → desierto se desvanece, no se corta.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>
#include <random>

#include "Haruka/World/Planet/Biomes.h"
#include "Haruka/World/Props/PropLayer.h"

using namespace Haruka::World::Planet;

namespace {
constexpr uint32_t kAll = (1u << (int)Biome::COUNT) - 1u;

/// ¿Está el punto a más de `k` anchuras de cualquier umbral que pueda decidir su bioma?
bool farFromCuts(const BiomeSample& s, float k) {
    const BiomeFeather f;
    auto far = [k](float x, float c, float w) { return std::fabs(x - c) > k * w; };
    const float tc[] = { -12, 0, 5, 11, 15, 18 }, hc[] = { 0.25f, 0.32f, 0.42f, 0.75f }, ec[] = { 0, 6 }, ehc[] = { -4000, 2000, 3000 };
    for (float c : tc)  if (!far(s.tempC, c, f.tempC)) return false;
    for (float c : hc)  if (!far(s.humidity, c, f.humidity)) return false;
    if (!far(s.elevM, 0, f.seaM) || !far(s.elevM, 6, f.beachM)) return false;
    for (float c : ehc) if (!far(s.elevM, c, f.highM)) return false;
    return far(s.slopeRad, 0.55f, f.slopeRad) && far(s.slopeRad, 0.25f, f.slopeRad);
}
} // namespace

void test_biome_soft_matches_hard() {
    beginTest("biome_soft_matches_hard");
    std::mt19937 rng(2212);
    std::uniform_real_distribution<float> T(-30, 40), H(0, 1), E(-5000, 5000), S(0, 0.9f);
    int checked = 0, mismatched = 0; float worstSum = 0.0f;
    for (int i = 0; i < 200000; ++i) {
        BiomeSample s{ T(rng), H(rng), (i & 3) ? E(rng) * 0.02f : E(rng), S(rng) };   // muchas cotas bajas (playa)
        worstSum = std::max(worstSum, std::fabs(softBiomeWeight(s, kAll) - 1.0f));
        if (!farFromCuts(s, 1.01f)) continue;
        ++checked;
        const Biome hard = classifyBiome(s);
        const float mine = softBiomeWeight(s, 1u << (int)hard), rest = softBiomeWeight(s, kAll & ~(1u << (int)hard));
        if (mine != 1.0f || rest != 0.0f) ++mismatched;
    }
    std::printf("    %d puntos lejos de los umbrales · %d distintos del duro · |suma − 1| ≤ %.2e\n", checked, mismatched, worstSum);
    CHECK(worstSum < 1e-5f, "los pesos suman 1 en cualquier punto");
    CHECK(checked > 20000 && mismatched == 0, "a más de una anchura de los umbrales, es exactamente classifyBiome");
}

void test_biome_soft_continuous() {
    beginTest("biome_soft_continuous");
    // Recorre temperatura y humedad de punta a punta a pasos finos: con todos los biomas a la vez, ninguno salta.
    float worst = 0.0f;
    for (int b = 0; b < (int)Biome::COUNT; ++b) {
        const uint32_t m = 1u << b;
        for (float h : { 0.1f, 0.3f, 0.5f, 0.8f }) {
            float prev = -1.0f;
            for (float t = -20.0f; t <= 35.0f; t += 0.01f) {
                const float w = softBiomeWeight(BiomeSample{ t, h, 300.0f, 0.1f }, m);
                if (prev >= 0.0f) worst = std::max(worst, std::fabs(w - prev));
                prev = w;
            }
        }
        for (float t : { -5.0f, 8.0f, 14.0f, 25.0f }) {
            float prev = -1.0f;
            for (float h = 0.0f; h <= 1.0f; h += 0.0002f) {
                const float w = softBiomeWeight(BiomeSample{ t, h, 300.0f, 0.1f }, m);
                if (prev >= 0.0f) worst = std::max(worst, std::fabs(w - prev));
                prev = w;
            }
        }
    }
    // Un smoothstep de anchura 2f tiene pendiente máxima 1,5 / (2f): 0,01 °C / 1 °C y 0,0002 / 0,02 dan ≤ 0,0075.
    std::printf("    mayor salto de un bioma por paso fino: %.4f\n", worst);
    CHECK(worst < 0.02f, "cruzar una frontera de bioma no da un salto");
}

void test_biome_soft_grass_layer() {
    beginTest("biome_soft_grass_layer");
    // La capa de hierba de la escena de Survival, tal cual se escribe.
    Haruka::World::Props::PropLayer L;
    L.when = "biome == pradera || biome == sabana || biome == matorral || biome == mediterraneo || biome == bosque || biome == taiga";
    bool exact = false;
    const uint32_t m = L.biomeMask(&exact);
    CHECK(exact && (m >> (int)Biome::Grassland & 1u) && !(m >> (int)Biome::Desert & 1u), "el when se vuelve máscara de biomas");
    // Matorral (12 °C, seco) → desierto (al pasar de 15 °C con humedad 0,2): el duro corta, el suave baja.
    float prevHard = -1.0f, prevSoft = -1.0f, jumpHard = 0.0f, jumpSoft = 0.0f;
    for (float t = 12.0f; t <= 18.0f; t += 0.005f) {
        const BiomeSample s{ t, 0.2f, 400.0f, 0.05f };
        const float hard = (m >> (int)classifyBiome(s) & 1u) ? 1.0f : 0.0f, soft = softBiomeWeight(s, m);
        if (prevHard >= 0.0f) { jumpHard = std::max(jumpHard, std::fabs(hard - prevHard)); jumpSoft = std::max(jumpSoft, std::fabs(soft - prevSoft)); }
        prevHard = hard; prevSoft = soft;
    }
    std::printf("    matorral → desierto: salto del duro %.2f · del suave %.4f\n", jumpHard, jumpSoft);
    CHECK(jumpHard == 1.0f && jumpSoft < 0.01f, "la hierba se desvanece en la frontera en vez de cortarse");
}

HARUKA_REGISTER_TESTS(
    { "biome_soft_matches_hard", test_biome_soft_matches_hard },
    { "biome_soft_continuous", test_biome_soft_continuous },
    { "biome_soft_grass_layer", test_biome_soft_grass_layer },
);
