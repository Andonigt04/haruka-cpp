# World: planets, terrain, water, weather, props and the view cull.

# The cube<->sphere map belongs to HarukaPhysics (the open sea and the server speak of directions on the same grid as
# the client): one copy, there.
haruka_static_part_sources(HarukaPhysics Terrain/CubeSphere.cpp)

# haruka_simbase: the CPU terrain sampler (no GL) the rules module needs to validate against the ground. The SAME sources
# the engine compiles (they stay in the engine too), here in a GL-free library the rules .so can link.
#
# ⚠️ `reference_surface.cpp` used to be here, on the argument that the server must evaluate THE SAME ground the client
# walks. Good argument, empty implementation: its `cornerM` returned 0.0, so what they shared was a zero. Removed; the
# problem it described is STILL OPEN —the DGS validates against sea level— and the real fix is the server reproducing the
# height bake, not a class returning constants.
# THE WEATHER (deterministic fronts) is here, not only in the engine, for the same reason: the server has to see THE SAME
# storm as the client to validate it. A pure function of (seed, time, direction): replicating it only takes sharing the clock.
# THE MATERIALS TABLE (docs/guides/MATERIALES.md) too: the ground field it drives is simulated by the dgs module as well.
add_library(haruka_simbase STATIC Planet/PlanetGeology.cpp WeatherSystem.cpp NoiseGenerator.cpp Materials/MaterialTable.cpp Materials/GroundField.cpp Materials/Fracture.cpp)
target_include_directories(haruka_simbase PUBLIC "${HARUKA_SRC_DIR}")
target_link_libraries(haruka_simbase PUBLIC glm::glm nlohmann_json::nlohmann_json)
target_link_libraries(haruka_simbase PUBLIC HarukaPhysics HarukaConstruction)
set_target_properties(haruka_simbase PROPERTIES POSITION_INDEPENDENT_CODE ON)

haruka_glob_sources(_src EXCLUDE "/World/Terrain/CubeSphere\\.cpp$")
target_sources(HarukaEngine PRIVATE ${_src})
