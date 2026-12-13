# Game: construction, inventory, characters, ports — the game-side systems the engine offers.
#
# HarukaConstruction: the core of the construction system, GL-free and OUTSIDE the physics. Construction is not physics:
# it is deterministic VALIDATION of placement (OBB SAT + terrain via IWorldProvider), in its OWN PIC library so the client
# predicts and the DGS validates with the SAME code. It does not hang from HarukaPhysics.
add_library(HarukaConstruction STATIC)
target_include_directories(HarukaConstruction PUBLIC "${HARUKA_SRC_DIR}")
target_link_libraries(HarukaConstruction PUBLIC glm::glm)
set_target_properties(HarukaConstruction PROPERTIES POSITION_INDEPENDENT_CODE ON)  # for the DGS .so
haruka_static_part_sources(HarukaConstruction Construction/Construction.cpp)

haruka_glob_sources(_src EXCLUDE "/Game/Construction/Construction\\.cpp$")
target_sources(HarukaEngine PRIVATE ${_src})
