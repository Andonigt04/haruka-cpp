# ================================================================================================
# The engine's sources, by folder: each module (src/Haruka/<Module>/CMakeLists.txt) adds its own .cpp to the engine
# (`HarukaEngine`, one shared library) or to the GL-free libraries the server shares (HarukaPhysics, HarukaConstruction,
# haruka_simbase, haruka_rules). These helpers are what every module folder uses.
# ================================================================================================

# haruka_glob_sources(<out-var> [EXCLUDE <regex>...]): the .cpp of the calling folder and every folder below it
# (re-globbed when one is added or removed), minus those matching any EXCLUDE regex (matched on the absolute path).
function(haruka_glob_sources out)
    cmake_parse_arguments(A "" "" "EXCLUDE" ${ARGN})
    file(GLOB_RECURSE _src CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
    foreach(_re ${A_EXCLUDE})
        list(FILTER _src EXCLUDE REGEX "${_re}")
    endforeach()
    set(${out} ${_src} PARENT_SCOPE)
endfunction()

# haruka_static_part_sources(<target> <files...>): files (relative to the calling folder) into one of the engine's GL-free
# static libraries (HarukaPhysics, HarukaConstruction), remembered in the global property HARUKA_<TARGET>_SOURCES:
# on Windows they are compiled INTO the engine DLL too (see the root CMakeLists: a DLL exports only its own objects).
function(haruka_static_part_sources target)
    set(_abs "")
    foreach(_f ${ARGN})
        get_filename_component(_a "${_f}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        list(APPEND _abs "${_a}")
    endforeach()
    target_sources(${target} PRIVATE ${_abs})
    string(TOUPPER "${target}" _T)
    set_property(GLOBAL APPEND PROPERTY HARUKA_${_T}_SOURCES ${_abs})
endfunction()
