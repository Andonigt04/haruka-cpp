cmake_minimum_required(VERSION 3.14)

# Nombre del juego. Al crear el proyecto desde el editor, el placeholder
# PROJECT_NAME_PLACEHOLDER se sustituye por el nombre real.
set(PROJECT_NAME "PROJECT_NAME_PLACEHOLDER" CACHE STRING "Game project name")

project(${PROJECT_NAME} VERSION 0.1.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# =====================================================================================
# --- DESCARGA Y COMPILACIÓN AUTOMÁTICA DEL MOTOR (haruka-cpp) ---
# Igual que el juego (Survival): motor LOCAL por defecto, REMOTO (GitHub) si no existe.
# Al crear el proyecto desde el editor, HARUKA_ENGINE_LOCAL_PLACEHOLDER se sustituye
# por la ruta del motor que usa el editor (compila sin descargar nada).
# Override manual:
#   Forzar remoto: cmake -B build -DHARUKA_ENGINE_LOCAL=""
#   Otra rama:     cmake -B build -DBRANCH_NAME=otra-rama
# =====================================================================================
include(FetchContent)

# Engine shader output dir consumed by haruka-cpp CMake. Va a bin/assets/shaders para
# que COINCIDA con donde el runtime los busca (AssetPaths::shaders() = "assets/shaders/").
set(SHADER_OUT_DIR "${CMAKE_BINARY_DIR}/bin/assets/shaders" CACHE PATH "Engine SPIR-V output directory")

set(BRANCH_NAME "main" CACHE STRING "Branch/tag del motor a descargar")

set(_default_engine_local "HARUKA_ENGINE_LOCAL_PLACEHOLDER")
# The marker in two pieces: the editor replaces EVERY whole occurrence, and a whole one here became
# "path STREQUAL path" (true) and emptied the local engine — a project then fetched the engine from
# GitHub whenever it was built without the editor passing -DHARUKA_ENGINE_LOCAL (export.bat/.sh).
string(CONCAT _engine_marker "HARUKA_ENGINE_LOCAL" "_PLACEHOLDER")
if(_default_engine_local STREQUAL _engine_marker OR
   NOT EXISTS "${_default_engine_local}/CMakeLists.txt")
    set(_default_engine_local "")
endif()
set(HARUKA_ENGINE_LOCAL "${_default_engine_local}" CACHE PATH "Ruta a un motor LOCAL (vacío = descargar de GitHub)")

if(HARUKA_ENGINE_LOCAL)
    get_filename_component(_eng_abs "${HARUKA_ENGINE_LOCAL}" ABSOLUTE)
    message(STATUS "HarukaEngine: LOCAL @ ${_eng_abs}")
    FetchContent_Declare(haruka_engine SOURCE_DIR "${_eng_abs}")
else()
    message(STATUS "HarukaEngine: REMOTO (GitHub @ ${BRANCH_NAME})")
    FetchContent_Declare(
        haruka_engine
        GIT_REPOSITORY https://github.com/Andonigt04/haruka-cpp.git
        GIT_TAG        ${BRANCH_NAME}
    )
endif()

# --- DGS network (optional) ---
# ⚠️ Se DECLARA ANTES de traerse el motor (mismo patrón que Survival): el motor lee su PROPIA
# opción HARUKA_NETWORK al configurarse y es quien resuelve el cliente DGS (checkout local `../dgs`
# o git con DGS_GIT_TAG). Declararla después de FetchContent_MakeAvailable haría que un juego de
# este template con red activada no tuviera el target `dgs_client`.
option(HARUKA_NETWORK "Enable DGS network client" OFF)

FetchContent_MakeAvailable(haruka_engine)
# The libraries are the ENGINE's (its cmake/HarukaDependencies.cmake downloads and builds them, the same on every OS).
if(HARUKA_NETWORK)
    haruka_dependencies(OPENSSL)
endif()

set(ENGINE_ROOT          "${haruka_engine_SOURCE_DIR}")
include("${ENGINE_ROOT}/cmake/HarukaGame.cmake")   # DLLs next to the exe, installer (Linux + Windows)
# Linka el TARGET del motor: hereda include-dirs (glm, imgui, glad, json, core/renderer)
# y compile-definitions PUBLIC (GLM_FORCE_DEPTH_ZERO_TO_ONE).
set(HarukaEngine_LIBRARY HarukaEngine)

function(target_apply_network TGT)
    if(HARUKA_NETWORK)
        target_compile_definitions(${TGT} PRIVATE HARUKA_NETWORK)
        # El cliente DGS lo resuelve el motor (checkout local `../dgs` o git con DGS_GIT_TAG; release
        # reproducible por tag). El include llega PUBLIC con HarukaEngine; aquí SOLO se enlaza el
        # target. Nada de `.a` hardcodeado: el precompilado vendido quedaba obsoleto.
        target_link_libraries(${TGT} PRIVATE dgs_client OpenSSL::SSL)
    endif()
endfunction()

file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS scripts/*.cpp)
if(NOT GAME_SOURCES)
    message(FATAL_ERROR "No source files in scripts/")
endif()

# --- Plugin .so (el editor lo carga vía getGameInterface) ---
# El editor busca lib<Nombre>.so (Linux) / <Nombre>.dll (Windows) en build/bin/.
add_library(${PROJECT_NAME}Lib SHARED ${GAME_SOURCES})
target_include_directories(${PROJECT_NAME}Lib PRIVATE scripts)
target_link_libraries(${PROJECT_NAME}Lib PRIVATE ${HarukaEngine_LIBRARY})
target_apply_network(${PROJECT_NAME}Lib)
# $<1:...>: no Release/ subdirectory with Visual Studio; on Windows the DLL is a RUNTIME artifact.
set_target_properties(${PROJECT_NAME}Lib PROPERTIES
    OUTPUT_NAME              "${PROJECT_NAME}"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin>"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin>")
haruka_game_plugin(${PROJECT_NAME}Lib)   # Windows: shares its name with the .exe

# --- Ejecutable standalone ---
add_executable(${PROJECT_NAME}Exe main.cpp ${GAME_SOURCES})
target_include_directories(${PROJECT_NAME}Exe PRIVATE scripts)
target_link_libraries(${PROJECT_NAME}Exe PRIVATE ${HarukaEngine_LIBRARY} SDL3::SDL3)
target_apply_network(${PROJECT_NAME}Exe)

set(BIN_DIR "${CMAKE_BINARY_DIR}/bin")
set_target_properties(${PROJECT_NAME}Exe PROPERTIES
    OUTPUT_NAME              "${PROJECT_NAME}"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${BIN_DIR}>"
    BUILD_RPATH              "${BIN_DIR}:${CMAKE_BINARY_DIR}"
    INSTALL_RPATH            "$ORIGIN")

# Copiar motor + shaders + scenes + assets a bin/ en cada build (layout dev == release).
haruka_game_runtime(${PROJECT_NAME}Exe)   # Windows: HarukaEngine.dll & co.
add_custom_command(TARGET ${PROJECT_NAME}Exe POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:HarukaEngine>" "${BIN_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${BIN_DIR}/assets/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${SHADER_OUT_DIR}" "${BIN_DIR}/assets/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/scenes" "${BIN_DIR}/scenes"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets" "${BIN_DIR}/assets"
    VERBATIM)

# --- Release layout ---
install(TARGETS ${PROJECT_NAME}Exe RUNTIME DESTINATION .)
install(FILES "$<TARGET_FILE:HarukaEngine>" DESTINATION .)
haruka_install_shared_dependencies(.)   # SDL3, OpenAL (built by the engine, not on the user's system)
if(WIN32)
    install(TARGETS ${PROJECT_NAME}Lib RUNTIME DESTINATION .)
    install(DIRECTORY "${BIN_DIR}/" DESTINATION . FILES_MATCHING PATTERN "*.dll"
            PATTERN "assets" EXCLUDE PATTERN "scenes" EXCLUDE)
endif()
install(DIRECTORY "${SHADER_OUT_DIR}/" DESTINATION assets/shaders OPTIONAL
    FILES_MATCHING
    PATTERN "*.spv"
    PATTERN "*.vert"
    PATTERN "*.frag"
    PATTERN "*.geom"
    PATTERN "*.comp")
install(DIRECTORY scenes DESTINATION .)
install(DIRECTORY assets DESTINATION .)

# --- Installer: `cpack -C Release` -> NSIS setup .exe on Windows, .tar.gz on Linux ---
haruka_game_installer(TARGET ${PROJECT_NAME}Exe NAME "${PROJECT_NAME}" VERSION "${PROJECT_VERSION}")
include(CPack)
