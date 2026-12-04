#include "Common/TestCommon.h"
#include "Haruka/Settings/GameSettings.h"

using namespace Haruka::Settings;

static const char* kResLabels[] = { "16k", "8k", "4k", "hd" };

static int qualityStartIndex(TerrainQuality q) {
    switch (q) {
        case TerrainQuality::Ultra:  return 0;
        case TerrainQuality::High:   return 1;
        case TerrainQuality::Medium: return 2;
        default:
        case TerrainQuality::Low:    return 3;
    }
}

void test_terrain_quality_mapping() {
    beginTest("terrain_quality_mapping");

    CHECK(qualityStartIndex(TerrainQuality::Low)    == 3, "Low → hd");
    CHECK(qualityStartIndex(TerrainQuality::Medium) == 2, "Medium → 4k");
    CHECK(qualityStartIndex(TerrainQuality::High)   == 1, "High → 8k");
    CHECK(qualityStartIndex(TerrainQuality::Ultra)  == 0, "Ultra → 16k");

    CHECK(std::string(kResLabels[qualityStartIndex(TerrainQuality::Low)])    == "hd",  "Low label");
    CHECK(std::string(kResLabels[qualityStartIndex(TerrainQuality::Medium)]) == "4k",  "Medium label");
    CHECK(std::string(kResLabels[qualityStartIndex(TerrainQuality::High)])   == "8k",  "High label");
    CHECK(std::string(kResLabels[qualityStartIndex(TerrainQuality::Ultra)])  == "16k", "Ultra label");

    // ⚠️ THE DEFAULT IS `Medium`, ON PURPOSE: 4k with mipmaps fits (~716 MB albedo + normal after layer
    // dedup), and it is the only quality whose assets SHIP with the game (8k and 16k are optional packs; see
    // `GameSettings.h`).
    GraphicsSettings defaults;
    CHECK(defaults.terrainQuality == TerrainQuality::Medium,
          "el defecto es Medium (4k): la unica calidad cuyos assets vienen con el juego");
    // Y el preset de portátil SI baja a Low, que es donde vive lo "conservador".
    GraphicsSettings low; applyLowPreset(low);
    CHECK(low.terrainQuality == TerrainQuality::Low, "el preset Low si baja la calidad de terreno");
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).
HARUKA_REGISTER_TESTS(
    { "terrain_quality_mapping", test_terrain_quality_mapping });
