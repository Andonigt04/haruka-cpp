# Network: the DGS client side and the game's default rules.

# haruka_rules.so: the default rules module of the DGS (ABI dgs_game_module_v1), built APART and loaded with dlopen. It
# validates movement (speed/teleport + terrain) with the SAME code the client uses to predict. GL-FREE: only the ABI +
# the CPU terrain sampler (haruka_simbase) + HarukaPhysics. The engine does not link it.
#
# ⚠️ `Logger.cpp` GOES HERE, and it is not a build detail: without it the .so is left with `Haruka::diagLogs()` and
# `Haruka::log(...)` UNRESOLVED —used through `HARUKA_LOGI`/`HARUKA_LOGW`— and `dlopen` FAILS in any process that does not
# already have the engine loaded. That is: in a headless `validador_node`, the only place this module makes sense. The node
# does not crash; it says "sin modulo de reglas -> fallback generico" and carries on with its own rule, so **the game's
# anti-cheat was not applied in deployment** and nothing showed it.
#
# No test saw it: `tests/Network/TestDGS.cpp` dlopens from `haruka_tests`, which ALREADY links the engine, so the symbol
# came in through the back door. `dgs_live_terrain` found it, loading the module from the real node.
add_library(haruka_rules SHARED DefaultRules.cpp ZoneGround.cpp "${HARUKA_SRC_DIR}/Haruka/Core/Logger.cpp")
target_include_directories(haruka_rules PRIVATE
    "${HARUKA_SRC_DIR}" "${PROJECT_SOURCE_DIR}/external/dgs")
target_link_libraries(haruka_rules PRIVATE glm::glm nlohmann_json::nlohmann_json)
target_link_libraries(haruka_rules PRIVATE haruka_simbase HarukaPhysics)
# Only the ABI entry points are exported (`HARUKA_RULES_API` in DefaultRules.cpp); the rest —the static libs' too, Jolt
# included— stays inside the module: otherwise, with the engine in the same process, two Jolts got mixed.
set_target_properties(haruka_rules PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(NOT MSVC)
    target_link_options(haruka_rules PRIVATE "LINKER:--exclude-libs,ALL")
endif()

haruka_glob_sources(_src EXCLUDE "/Network/DefaultRules\\.cpp$")
target_sources(HarukaEngine PRIVATE ${_src})
