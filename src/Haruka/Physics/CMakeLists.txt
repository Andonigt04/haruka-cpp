# Physics: rigid bodies, the open sea and cloth.
#
# HarukaPhysics: the physics in its OWN library, WITHOUT GL. Reason: the DGS (authoritative server) validates movement
# with the SAME code as the client. It depends only on glm + IWorldProvider (WorldProvider.h); no renderer, SDL or assets.
# `Octree` is its broad-phase (GL-free, used only by the physics). The engine does NOT compile these sources: it links
# HarukaPhysics (on Windows they go into the engine DLL too: see the root CMakeLists).
add_library(HarukaPhysics STATIC)
target_include_directories(HarukaPhysics PUBLIC "${HARUKA_SRC_DIR}")
target_link_libraries(HarukaPhysics PUBLIC glm::glm)
set_target_properties(HarukaPhysics PROPERTIES POSITION_INDEPENDENT_CODE ON)  # for the DGS .so
haruka_static_part_sources(HarukaPhysics Octree.cpp)
if(HARUKA_MOD_PHYSICS)
    haruka_static_part_sources(HarukaPhysics PhysicsEngine.cpp)
endif()
# The OPEN SEA (HOS and its ladder) too: the server runs it. (The cube sphere it needs is World/Terrain's, added there.)
if(HARUKA_MOD_FLUIDS)
    haruka_static_part_sources(HarukaPhysics Fluid/HosOcean.cpp Fluid/FineSea.cpp Fluid/SeaLadder.cpp
                                             Fluid/SpectralWaves.cpp Fluid/SpectralOcean.cpp Fluid/SwellForcing.cpp)
endif()
# CLOTH (XPBD) is physics as well: same library, same environment (`Environment.h`) as the rigid bodies; the server can
# simulate it without GL.
if(HARUKA_MOD_SOFTBODY)
    haruka_static_part_sources(HarukaPhysics XPBD/XPBDSolver.cpp XPBD/Softbody.cpp)
endif()

# The rest of the physics folder: into the engine.
haruka_glob_sources(_src EXCLUDE
    "/Physics/Octree\\.cpp$" "/Physics/PhysicsEngine\\.cpp$" "/Physics/XPBD/.*\\.cpp$"
    "/Physics/Fluid/HosOcean\\.cpp$" "/Physics/Fluid/FineSea\\.cpp$" "/Physics/Fluid/SeaLadder\\.cpp$"
    "/Physics/Fluid/SpectralWaves\\.cpp$" "/Physics/Fluid/SpectralOcean\\.cpp$" "/Physics/Fluid/SwellForcing\\.cpp$")
if(NOT HARUKA_MOD_FLUIDS)
    list(FILTER _src EXCLUDE REGEX "/Physics/Fluid/.*\\.cpp$")
endif()
target_sources(HarukaEngine PRIVATE ${_src})
