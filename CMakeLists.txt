cmake_minimum_required(VERSION 3.14)

if(DEFINED ENV{GITHUB_RUN_NUMBER})
    set(HARUKA_BUILD_NUMBER $ENV{GITHUB_RUN_NUMBER})
else()
    set(HARUKA_BUILD_NUMBER "local")
endif()

set(VERSION "1.0.0" CACHE STRING "Engine version (used as build/install subdirectory)")

project(HarukaEngine VERSION ${VERSION})


# --- version.h (ver cmake/HarukaVersion.cmake: va DESPUES de project() a proposito) ---
include(cmake/HarukaVersion.cmake)

set(OpenGL_GL_PREFERENCE GLVND)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Como se compila: tipo de build, HARUKA_BUILD_TESTS, -ffp-contract, HARUKA_ARCH, sanitizadores ---
include(cmake/HarukaBuildFlags.cmake)

set(THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# --- 1/2/3. The dependencies: downloaded and built here, the same on every OS (cmake/HarukaDependencies.cmake) ---
include(cmake/HarukaDependencies.cmake)
haruka_dependencies(SDL3 GLM JSON STB ZLIB ZSTD ASSIMP OPENAL GLSLANG MESHOPT)
find_package(OpenGL REQUIRED)   # the GPU driver's, on every OS

# --- 3b. Modulos (MODULES=1011...) -> HARUKA_MOD_* y src/Haruka/Core/Modules.h ---
include(cmake/HarukaModules.cmake)

# --- 4. The engine: ONE shared library; each module folder adds its own sources (src/Haruka/<Module>/CMakeLists.txt,
# helpers in cmake/HarukaSources.cmake). The GL-free libraries the server shares are declared where their sources live:
# HarukaPhysics (Physics/), HarukaConstruction (Game/), haruka_simbase (World/), haruka_rules (Network/).
# (src/main.cpp, the old runtime's `main()`, stays OUT of the library: a public `main` in a shared library is a collision
# waiting to happen —the game's own wins, but still—; no add_executable uses it.)
set(HARUKA_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")
include(cmake/HarukaSources.cmake)
add_library(HarukaEngine SHARED)   # sources: src/Haruka/<Module>/ and third_party/
add_subdirectory(src/Haruka)
add_subdirectory(third_party)   # glad/ImGui into the engine, and Jolt (after src/Haruka: it links HarukaPhysics)
# The terrain height path without fast-math (cmake/HarukaBuildFlags.cmake), in every folder that makes a target of it.
if(HARUKA_EXACT_MATH_SOURCES)
    set_source_files_properties(${HARUKA_EXACT_MATH_SOURCES}
        DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" "${HARUKA_SRC_DIR}/Haruka/Physics" "${HARUKA_SRC_DIR}/Haruka/World"
        PROPERTIES COMPILE_OPTIONS "${HARUKA_EXACT_MATH_OPTIONS}")
endif()


add_dependencies(HarukaEngine haruka_version)   # version.h fresco antes de compilar

# Every `#ifdef HARUKA_MOD_*` must see Modules.h, or its block compiles to nothing (see the script).
# Runs on every build: removing the include later fails the build, not the game.
add_custom_target(haruka_check_modules_include
    COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_modules_include.cmake
    COMMENT "Checking that HARUKA_MOD_* users include Modules.h")
add_dependencies(HarukaEngine haruka_check_modules_include)

target_include_directories(HarukaEngine PUBLIC
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${THIRD_PARTY_DIR}/glad/include"
    "${THIRD_PARTY_DIR}/imgui"
    "${THIRD_PARTY_DIR}/imgui/backends"
)

# C++26 va PUBLIC: las cabeceras del motor lo exigen (p. ej. `std::atomic<std::shared_ptr>` en
# Planet.h, que no existe antes de C++20). CMAKE_CXX_STANDARD solo fija ESTE proyecto; un consumidor
# con el suyo en 17 (el IDE `haruka`) incluía Planet.h en 17 y no compilaba.
target_compile_features(HarukaEngine PUBLIC cxx_std_26)

# MSVC: what the engine's HEADERS need from whoever includes them (the game, the editor backend), so it
# goes PUBLIC: UTF-8 sources (/utf-8: Spanish comments and strings), standard C++ (/permissive-,
# /Zc:__cplusplus, /Zc:preprocessor), no min/max macros, M_PI. The rest of the MSVC flags are in
# cmake/HarukaBuildFlags.cmake (they apply to the engine's own directory).
if(MSVC)
    target_compile_options(HarukaEngine PUBLIC /utf-8 /permissive- /Zc:__cplusplus /Zc:preprocessor /bigobj)
    target_compile_definitions(HarukaEngine PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
endif()


# REVERSED-Z: glm debe emitir profundidad en [0,1] (como D3D/Vulkan), no en [-1,1]. Va PUBLIC
# porque el juego también construye matrices con glm y TODAS deben usar la misma convención
# (el motor llama a glClipControl(GL_ZERO_TO_ONE) al crear el contexto).
target_compile_definitions(HarukaEngine PUBLIC GLM_FORCE_DEPTH_ZERO_TO_ONE)

# Installed, the engine finds its shared dependencies (SDL3, OpenAL: built here, not the system's) next to itself.
set_target_properties(HarukaEngine PROPERTIES INSTALL_RPATH "$ORIGIN")

# ⚠️ WINDOWS: a DLL exports only what is marked. WINDOWS_EXPORT_ALL_SYMBOLS exports every function
# of the engine's OWN objects — but not those of the static libs it links, so the game could not call
# PhysicsEngine/Construction. There the physics and construction sources go INTO the engine DLL.
# (Global DATA still needs dllimport on the consumer side: see Haruka/Core/Export.h, HARUKA_API.)
if(WIN32)
    set_target_properties(HarukaEngine PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    if(MINGW)   # that property is MSVC's; the same thing for MinGW: every symbol of our own objects
        target_link_options(HarukaEngine PRIVATE "LINKER:--export-all-symbols" "LINKER:--exclude-libs,ALL")
        # ⚠️ --exclude-libs,ALL hides what comes from ANY archive, and the Makefile generator hands MinGW the engine's own
        # objects packed in one (objects.a): the DLL went out with 2021 symbols and nothing linked. Build it with Ninja.
        if(CMAKE_GENERATOR MATCHES "Makefiles")
            message(FATAL_ERROR "MinGW: build with -G Ninja (the Makefile generator packs the engine's objects in an archive, and --exclude-libs hides them)")
        endif()
    endif()
    target_compile_definitions(HarukaEngine PRIVATE HARUKA_ENGINE_BUILD)
    # ImGui and glad are compiled INTO the engine DLL and the game / editor backend use them from there:
    # their globals (ImGui's GImGui context, glad's gl* function-pointer table) are DATA and need
    # dllexport here / dllimport in the consumer. Both libraries have the hook for it.
    target_compile_definitions(HarukaEngine
        PRIVATE   "IMGUI_API=__declspec(dllexport)" GLAD_GLAPI_EXPORT GLAD_GLAPI_EXPORT_BUILD
        INTERFACE "IMGUI_API=__declspec(dllimport)" GLAD_GLAPI_EXPORT)
    get_property(_physics_sources GLOBAL PROPERTY HARUKA_HARUKAPHYSICS_SOURCES)
    get_property(_construction_sources GLOBAL PROPERTY HARUKA_HARUKACONSTRUCTION_SOURCES)
    target_sources(HarukaEngine PRIVATE ${_physics_sources} ${_construction_sources})
    set(_haruka_engine_static_parts "")
else()
    set(_haruka_engine_static_parts HarukaPhysics HarukaConstruction)
endif()
target_link_libraries(HarukaEngine PUBLIC
    ${_haruka_engine_static_parts}
    SDL3::SDL3
    OpenGL::GL
    assimp::assimp
    OpenAL::OpenAL
    glm::glm
    nlohmann_json::nlohmann_json
    haruka::stb
    haruka::zstd     # save/asset compression (codec)
    meshoptimizer::meshoptimizer   # clusters of any mesh (Renderer/MeshClusters)
    ${CMAKE_DL_LIBS}
)
# Shaders compiled at run time, in-process (RHI/ShaderCompiler.cpp): nothing to install, no /tmp.
target_link_libraries(HarukaEngine PRIVATE glslang::glslang glslang::glslang-default-resource-limits)

# Vulkan (backend VK, OPCIONAL): el código se compila bajo `#if __has_include(<vulkan/vulkan.h>)`
# (HARUKA_RHI_HAS_VULKAN). Si hay SDK, hay que enlazar también el loader (libvulkan): la .so
# transparenta los símbolos vk* y los ejecutables fallarían al enlazar sin la librería.
find_package(Vulkan QUIET)
if(Vulkan_FOUND AND TARGET Vulkan::Vulkan)
    target_link_libraries(HarukaEngine PUBLIC Vulkan::Vulkan)
else()
    # Fedora: `vulkan` puede traer solo cabeceras → FindVulkan sin target de librería. Fallback a
    # libvulkan.so del loader (paquete `vulkan-loader`). Si tampoco está, el backend VK no se
    # enlaza y habría que instalarlo (los símbolos vk* de la .so quedarían undefined).
    find_library(VULKAN_LOADER_LIB NAMES vulkan)
    if(VULKAN_LOADER_LIB)
        target_link_libraries(HarukaEngine PUBLIC ${VULKAN_LOADER_LIB})
    endif()
endif()

# --- 5. GLSL -> SPIR-V (target HarukaShaders, del que depende HarukaEngine) ---
include(cmake/HarukaShaders.cmake)

# --- 6a. The command-line tools (mapc, the debug client, the DGS bandwidth bench): tools/CMakeLists.txt ---
add_subdirectory(tools)


# --- 6a-bis. Bancos de pruebas (solo con HARUKA_BUILD_TESTS; ver HarukaBuildFlags.cmake) ---
if(HARUKA_BUILD_TESTS)
    enable_testing()   # at the top: CTest gathers every folder's tests from the root
    add_subdirectory(tests)
endif()

# --- 6b. DGS Network Client (optional) ---
option(HARUKA_NETWORK "Enable DGS network client" OFF)
if(HARUKA_NETWORK)
    # ⚠️ El cliente se RESUELVE (checkout local o git), nunca desde un `.a` vendido: el precompilado en
    # external/dgs/sdk quedaba obsoleto en cuanto se tocaba network.cpp y el juego seguía mandando con
    # el código viejo sin que nadie lo notara — el síntoma real era "en cli todo bien, la zona nunca
    # recibe nada". Mismo patrón que HARUKA_ENGINE_LOCAL en el juego: checkout local si hay uno junto
    # al motor, si no git desde GitHub; el tag pinnea releases reproducibles.
    set(_default_dgs_local "")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../dgs/CMakeLists.txt")
        set(_default_dgs_local "${CMAKE_CURRENT_SOURCE_DIR}/../dgs")
    endif()
    set(HARUKA_DGS_LOCAL "${_default_dgs_local}" CACHE PATH "Checkout LOCAL de dgs (vacío = descargar de GitHub)")
    set(DGS_GIT_TAG "main" CACHE STRING "Tag/rama de dgs a usar cuando no hay checkout local")
    set(DGS_BUILD_NODES OFF CACHE BOOL "dgs: solo la lib del cliente (nunca nodos/tests) cuando lo trae el motor/juego" FORCE)
    set(DGS_BUILD_NODES OFF CACHE BOOL "" FORCE)
    include(FetchContent)
    if(HARUKA_DGS_LOCAL)
        get_filename_component(_dgs_abs "${HARUKA_DGS_LOCAL}" ABSOLUTE)
        message(STATUS "DGS client: LOCAL @ ${_dgs_abs}")
        FetchContent_Declare(dgs SOURCE_DIR "${_dgs_abs}")
    else()
        message(STATUS "DGS client: REMOTO (GitHub @ ${DGS_GIT_TAG})")
        FetchContent_Declare(
            dgs
            GIT_REPOSITORY https://github.com/Andonigt04/dgs.git
            GIT_TAG        ${DGS_GIT_TAG}
        )
    endif()
    haruka_dependencies(OPENSSL)   # before dgs: it takes ours instead of looking for the system's (Windows has none)
    FetchContent_MakeAvailable(dgs)

    target_compile_definitions(HarukaEngine PUBLIC HARUKA_NETWORK)
    # `"include/dgs/..."` se resuelve contra la RAÍZ del checkout de dgs (include/dgs/...), igual que
    # hace `include_directories(.)` en su propio CMake. PUBLIC para que el juego lo herede al linkar
    # el motor y el .so de reglas (dlopen) lo use.
    target_include_directories(HarukaEngine PUBLIC "${dgs_SOURCE_DIR}")
    target_link_libraries(HarukaEngine PRIVATE dgs_client)
    target_link_libraries(HarukaEngine PUBLIC OpenSSL::SSL)   # Application.h -> dgs/ticket.h includes its headers
    # El banco compila contra ESTE dgs, delante de la copia de `external/dgs` que le pone tests/CMakeLists.txt: es el
    # que habla la app, y la copia va por detrás en los tipos del cable (PKT_*, ACTION_*). Un test de red contra otro
    # dgs que el de la app probaría otra cosa. Aquí y no allí: los tests se configuran antes de traer el dgs.
    if(TARGET haruka_tests)
        target_include_directories(haruka_tests BEFORE PRIVATE "${dgs_SOURCE_DIR}")
    endif()
endif()

# --- 6. Install Rules ---
# Only install the engine's standalone layout when this project is top-level.
if(PROJECT_IS_TOP_LEVEL)
    include(GNUInstallDirs)

    install(TARGETS HarukaEngine
        LIBRARY DESTINATION "bin"
        RUNTIME DESTINATION "bin")

    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/"
        DESTINATION "lib64/haruka-cpp"
        FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "*.cpp")

    install(DIRECTORY "${SHADER_OUT_DIR}/"
        DESTINATION "bin/assets/shaders"
        FILES_MATCHING PATTERN "*.spv"
        PATTERN "tests" EXCLUDE)   # shaders del banco de pruebas (tests/Shaders/): no se instalan
endif()
