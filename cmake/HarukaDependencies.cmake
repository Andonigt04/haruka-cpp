# ================================================================================================
# THE dependencies: ONE place downloads and builds them, the same on Linux and Windows
# ================================================================================================
# The engine, the editor, the game and the template all come here (the editor and the game include this
# file from the engine they fetch): nothing is looked up on the system and there is no package manager.
# Every library is pinned below and built from its sources with FetchContent into the build folder's
# _deps/ (one download per build folder; `-DFETCHCONTENT_BASE_DIR=<folder>` shares them between builds).
#
#   haruka_dependencies(SDL3 GLM JSON STB ZLIB ZSTD ASSIMP OPENAL OPENSSL GLSLANG MESHOPT)
#
# makes the named ones available, each as the same target everywhere:
#   SDL3     SDL3::SDL3                 shared (one SDL for the engine, the editor and the game)
#   GLM      glm::glm                   header-only
#   JSON     nlohmann_json::nlohmann_json   header-only, third_party/json
#   STB      haruka::stb                header-only, third_party/stb
#   ZLIB     ZLIB::ZLIB                 static
#   ZSTD     haruka::zstd               static
#   ASSIMP   assimp::assimp             static, glTF/OBJ/FBX importers only
#   OPENAL   OpenAL::OpenAL             shared (LGPL: a shared library, never linked in)
#   OPENSSL  OpenSSL::SSL OpenSSL::Crypto   static; its build needs Perl with FindBin, IPC::Cmd and Time::Piece
#            (Windows: Strawberry Perl has them; Fedora: perl-FindBin perl-IPC-Cmd perl-Time-Piece)
#   MESHOPT  meshoptimizer::meshoptimizer   static: clusters (meshlets) and simplification of meshes
#   GLSLANG  the shader compiler: ${HARUKA_GLSLANG} (a path, for custom commands) + target glslang-standalone
#
# The SHARED ones (SDL3, OpenAL) ship next to the engine: `haruka_install_shared_dependencies(<dest>)`
# (cmake/HarukaGame.cmake) installs them; the global property HARUKA_DEPS_SHARED_TARGETS lists them.
#
# What is NOT here because it is the system's on every OS: OpenGL and the Vulkan loader (the GPU driver),
# and on Linux the window/audio system headers SDL and OpenAL build against (X11/Wayland, PipeWire/Pulse/ALSA).
include_guard(GLOBAL)
include(FetchContent)

set(HARUKA_DEPS_THIRD_PARTY "${CMAKE_CURRENT_LIST_DIR}/../third_party")

# The pinned versions (bump here, nowhere else).
set(HARUKA_DEP_SDL3_URL     "https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.22.tar.gz")
set(HARUKA_DEP_GLM_URL      "https://github.com/g-truc/glm/archive/refs/tags/1.0.1.tar.gz")
set(HARUKA_DEP_ZLIB_URL     "https://github.com/madler/zlib/archive/refs/tags/v1.3.2.tar.gz")
set(HARUKA_DEP_ZSTD_URL     "https://github.com/facebook/zstd/archive/refs/tags/v1.6.0.tar.gz")
set(HARUKA_DEP_ASSIMP_URL   "https://github.com/assimp/assimp/archive/refs/tags/v6.0.6.tar.gz")
set(HARUKA_DEP_OPENAL_URL   "https://github.com/kcat/openal-soft/archive/refs/tags/1.24.2.tar.gz")
set(HARUKA_DEP_OPENSSL_URL  "https://github.com/jimmy-park/openssl-cmake/archive/refs/tags/4.0.3.tar.gz")
set(HARUKA_DEP_MESHOPT_URL  "https://github.com/zeux/meshoptimizer/archive/refs/tags/v1.3.tar.gz")
set(HARUKA_DEP_GLSLANG_URL  "https://github.com/KhronosGroup/glslang/archive/refs/tags/16.6.0.tar.gz")

# A third-party build must not take our warnings-as-errors, sanitizers aside; and everything static that ends up
# inside the shared engine has to be position independent.
macro(_haruka_dep_scope)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(BUILD_TESTING OFF)
    set(CMAKE_COMPILE_WARNING_AS_ERROR OFF)
endmacro()

function(_haruka_dep_sdl3)
    if(TARGET SDL3::SDL3)
        return()
    endif()
    _haruka_dep_scope()
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3 URL "${HARUKA_DEP_SDL3_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(SDL3)
    set_property(GLOBAL APPEND PROPERTY HARUKA_DEPS_SHARED_TARGETS SDL3-shared)
endfunction()

function(_haruka_dep_glm)
    if(TARGET glm::glm)
        return()
    endif()
    _haruka_dep_scope()
    set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GLM_BUILD_LIBRARY OFF CACHE BOOL "" FORCE)   # header-only
    set(GLM_BUILD_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(glm URL "${HARUKA_DEP_GLM_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(glm)
endfunction()

function(_haruka_dep_json)
    if(TARGET nlohmann_json::nlohmann_json)
        return()
    endif()
    add_library(haruka_nlohmann_json INTERFACE)
    target_include_directories(haruka_nlohmann_json SYSTEM INTERFACE "${HARUKA_DEPS_THIRD_PARTY}/json/include")
    add_library(nlohmann_json::nlohmann_json ALIAS haruka_nlohmann_json)
endfunction()

function(_haruka_dep_stb)
    if(TARGET haruka::stb)
        return()
    endif()
    add_library(haruka_stb INTERFACE)
    target_include_directories(haruka_stb SYSTEM INTERFACE "${HARUKA_DEPS_THIRD_PARTY}/stb")
    add_library(haruka::stb ALIAS haruka_stb)
endfunction()

function(_haruka_dep_zlib)
    if(TARGET ZLIB::ZLIB)
        return()
    endif()
    _haruka_dep_scope()
    set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZLIB_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(ZLIB_INSTALL OFF CACHE BOOL "" FORCE)
    # OVERRIDE_FIND_PACKAGE: assimp (and anyone else) asking `find_package(ZLIB)` gets THIS zlib, never a second one.
    FetchContent_Declare(ZLIB URL "${HARUKA_DEP_ZLIB_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON OVERRIDE_FIND_PACKAGE)
    FetchContent_MakeAvailable(ZLIB)
    if(NOT TARGET ZLIB::ZLIB)
        add_library(ZLIB::ZLIB ALIAS zlibstatic)                 # zlib names ZLIB::ZLIB only its shared build
    endif()
    # The redirected `find_package(ZLIB)` only says FOUND; what FindZLIB users read (assimp links ${ZLIB_LIBRARIES})
    # comes from this extra file, which the redirect includes.
    file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/zlib-extra.cmake"
"set(ZLIB_LIBRARIES ZLIB::ZLIB)
set(ZLIB_LIBRARY ZLIB::ZLIB)
set(ZLIB_INCLUDE_DIR \"${zlib_SOURCE_DIR};${zlib_BINARY_DIR}\")
set(ZLIB_INCLUDE_DIRS \"${zlib_SOURCE_DIR};${zlib_BINARY_DIR}\")
")
endfunction()

function(_haruka_dep_zstd)
    if(TARGET haruka::zstd)
        return()
    endif()
    _haruka_dep_scope()
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZSTD_MULTITHREAD_SUPPORT ON CACHE BOOL "" FORCE)
    FetchContent_Declare(zstd URL "${HARUKA_DEP_ZSTD_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON SOURCE_SUBDIR haruka-added-below)
    FetchContent_MakeAvailable(zstd)
    # zstd has no option to turn its install rules off: added outside "all" they stay out of our packages (they put its
    # headers and zstdConfig.cmake in /usr, where the rpm clashed with the system's libzstd-devel).
    add_subdirectory("${zstd_SOURCE_DIR}/build/cmake" "${zstd_BINARY_DIR}" EXCLUDE_FROM_ALL)
    add_library(haruka_zstd INTERFACE)
    target_link_libraries(haruka_zstd INTERFACE libzstd_static)
    target_include_directories(haruka_zstd SYSTEM INTERFACE "${zstd_SOURCE_DIR}/lib")
    add_library(haruka::zstd ALIAS haruka_zstd)
endfunction()

function(_haruka_dep_assimp)
    if(TARGET assimp::assimp)
        return()
    endif()
    _haruka_dep_zlib()
    _haruka_dep_scope()
    set(BUILD_SHARED_LIBS OFF)
    set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)               # ours (above)
    set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)                 # we only read models
    set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_GLTF_IMPORTER ON CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_OBJ_IMPORTER ON CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_FBX_IMPORTER ON CACHE BOOL "" FORCE)
    FetchContent_Declare(assimp URL "${HARUKA_DEP_ASSIMP_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(assimp)
    if(NOT TARGET assimp::assimp)
        add_library(assimp::assimp ALIAS assimp)
    endif()
endfunction()

function(_haruka_dep_openal)
    if(TARGET OpenAL::OpenAL)
        return()
    endif()
    _haruka_dep_scope()
    set(LIBTYPE SHARED)                                          # openal-soft's own switch
    set(ALSOFT_UTILS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(ALSOFT_TESTS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_CONFIG OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_HRTF_DATA OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_AMBDEC_PRESETS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_UTILS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(openal URL "${HARUKA_DEP_OPENAL_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(openal)
    set_property(GLOBAL APPEND PROPERTY HARUKA_DEPS_SHARED_TARGETS OpenAL)
    if(NOT TARGET OpenAL::OpenAL)
        add_library(OpenAL::OpenAL ALIAS OpenAL)
    endif()
endfunction()

function(_haruka_dep_openssl)
    if(TARGET OpenSSL::SSL)
        return()
    endif()
    _haruka_dep_scope()
    set(OPENSSL_CONFIGURE_VERBOSE OFF CACHE BOOL "" FORCE)
    set(OPENSSL_TEST OFF CACHE BOOL "" FORCE)
    set(OPENSSL_INSTALL OFF CACHE BOOL "" FORCE)
    set(OPENSSL_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(openssl-cmake URL "${HARUKA_DEP_OPENSSL_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(openssl-cmake)
endfunction()

function(_haruka_dep_glslang)
    # Two uses: the LIBRARY, linked into the engine to compile shaders at run time (RHI/ShaderCompiler.cpp: a
    # shipped game has no glslangValidator nor /tmp), and the PROGRAM, for the shaders compiled at build time.
    if(TARGET glslang::glslang)
        return()
    endif()
    _haruka_dep_scope()
    set(BUILD_SHARED_LIBS OFF)
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)                    # no SPIRV-Tools: the same output as glslangValidator -G
    set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    if(CMAKE_CROSSCOMPILING)   # our program would be one of the other system: the one of a build for this machine
        set(HARUKA_HOST_GLSLANG "" CACHE FILEPATH "glslang of a build for this machine")
        if(NOT EXISTS "${HARUKA_HOST_GLSLANG}")
            message(FATAL_ERROR "Cross-compiling needs -DHARUKA_HOST_GLSLANG=<glslang of a build for this machine>")
        endif()
        set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)   # the library only, for the target system
    else()
        set(ENABLE_GLSLANG_BINARIES ON CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(glslang URL "${HARUKA_DEP_GLSLANG_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(glslang)
    if(CMAKE_CROSSCOMPILING)
        add_custom_target(glslang-standalone)
        set(HARUKA_GLSLANG "${HARUKA_HOST_GLSLANG}" CACHE INTERNAL "The shader compiler (glslangValidator)")
    else()
        set(HARUKA_GLSLANG "$<TARGET_FILE:glslang-standalone>" CACHE INTERNAL "The shader compiler (glslangValidator)")
    endif()
endfunction()

function(_haruka_dep_meshopt)
    if(TARGET meshoptimizer::meshoptimizer)
        return()
    endif()
    _haruka_dep_scope()
    set(BUILD_SHARED_LIBS OFF)
    set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(meshoptimizer URL "${HARUKA_DEP_MESHOPT_URL}" DOWNLOAD_EXTRACT_TIMESTAMP ON)
    FetchContent_MakeAvailable(meshoptimizer)
    if(NOT TARGET meshoptimizer::meshoptimizer)
        add_library(meshoptimizer::meshoptimizer ALIAS meshoptimizer)
    endif()
endfunction()

function(haruka_dependencies)
    foreach(_dep IN LISTS ARGN)
        string(TOLOWER "${_dep}" _d)
        if(NOT COMMAND _haruka_dep_${_d})
            message(FATAL_ERROR "haruka_dependencies: unknown dependency '${_dep}'")
        endif()
        cmake_language(CALL _haruka_dep_${_d})
    endforeach()
endfunction()
