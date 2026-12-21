# ================================================================================================
# HarukaGame.cmake — what ANY game built on the engine needs to run and ship, on Linux and Windows.
#
#   include(${ENGINE_ROOT}/cmake/HarukaGame.cmake)
#   haruka_game_runtime(<exe target>)                       # its DLLs next to it (Windows)
#   haruka_game_plugin(<plugin target>)                     # its .lib/.pdb do not clash with the exe's (Windows)
#   haruka_game_link_dir(<target> <source dir> <link path>) # dev: assets without copying
#   haruka_game_installer(TARGET <exe> NAME "My Game" VERSION 1.0 [VENDOR ..] [ICON file.ico]
#                         [DESCRIPTION ..] [LICENSE file])  # `cpack` -> .exe installer / .tar.gz
#   haruka_install_shared_dependencies(<dest>)              # SDL3, OpenAL: next to the installed engine
#
# Why here and not in each game: a game is data + scripts on the same runtime, and how that runtime
# finds its libraries is the engine's business (Survival, the editor's project templates, any other).
# ================================================================================================
include_guard(GLOBAL)

# ── The executable's shared libraries next to it ────────────────────────────────────────────────
# Linux finds libHarukaEngine.so through RPATH. Windows has no RPATH: a DLL is looked for next to the
# .exe (or in PATH), and the engine DLL is built in another directory. TARGET_RUNTIME_DLLS lists the
# DLLs of the targets it links: the engine and the shared libraries cmake/HarukaDependencies.cmake builds
# (SDL3, OpenAL); everything else is static inside the engine.
function(haruka_game_runtime TARGET)
    if(WIN32)
        add_custom_command(TARGET ${TARGET} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:${TARGET}> $<TARGET_FILE_DIR:${TARGET}>
            COMMAND_EXPAND_LISTS
            COMMENT "DLLs -> ${TARGET}'s directory")
    endif()
endfunction()

# ── The plugin and the executable may share their name ────────────────────────────────────────────
# The editor loads lib<Name>.so / <Name>.dll and the player runs <name> / <name>.exe. On Windows both also leave a
# .lib, .exp and .pdb named after them, in the same directories and without telling capitals apart: the second one
# linked overwrites the first's (or fails with the file in use). The plugin's get a name of their own; the DLL keeps its.
function(haruka_game_plugin TARGET)
    if(WIN32)
        get_target_property(_name ${TARGET} OUTPUT_NAME)
        if(NOT _name)
            set(_name ${TARGET})
        endif()
        set_target_properties(${TARGET} PROPERTIES
            PREFIX              ""
            ARCHIVE_OUTPUT_NAME "${_name}-plugin"
            PDB_NAME            "${_name}-plugin")
    endif()
endfunction()

# ── The engine's shared libraries (SDL3, OpenAL) in an install ─────────────────────────────────────
# cmake/HarukaDependencies.cmake builds them from source, so they are not on the user's system: they go next to
# the installed engine (RUNTIME = Windows DLL, LIBRARY = Linux .so with its soname links). The engine and the
# executable find them there ($ORIGIN RPATH on Linux, the exe's folder on Windows).
function(haruka_install_shared_dependencies DEST)
    get_property(_shared GLOBAL PROPERTY HARUKA_DEPS_SHARED_TARGETS)
    if(_shared)
        install(TARGETS ${_shared} RUNTIME DESTINATION "${DEST}" LIBRARY DESTINATION "${DEST}")
    endif()
endfunction()

# ── A directory visible at another path, without copying (dev builds) ───────────────────────────
# A symlink on Linux. On Windows a symlink needs admin rights or developer mode; a directory JUNCTION
# (mklink /J) does not, and behaves the same for reading assets.
function(haruka_game_link_dir TARGET SRC LINK)
    file(TO_NATIVE_PATH "${SRC}" _src_native)
    file(TO_NATIVE_PATH "${LINK}" _link_native)
    if(CMAKE_HOST_WIN32)
        add_custom_command(TARGET ${TARGET} POST_BUILD
            COMMAND cmd /c if exist "${_link_native}" rmdir "${_link_native}"
            COMMAND cmd /c mklink /J "${_link_native}" "${_src_native}" >nul
            VERBATIM)
    else()
        add_custom_command(TARGET ${TARGET} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f "${LINK}"
            COMMAND ${CMAKE_COMMAND} -E create_symlink "${SRC}" "${LINK}"
            VERBATIM)
    endif()
endfunction()

# ── The installer ────────────────────────────────────────────────────────────────────────────────
# Windows: an NSIS .exe (Start-menu and desktop shortcuts, uninstaller in "Apps", the MSVC runtime
# included). Linux: a .tar.gz of the same tree. The install rules (what goes where) are the game's;
# this only sets the package. Build with `cmake --build build --config Release` then
# `cpack --config build/CPackConfig.cmake -C Release` (needs NSIS on Windows: nsis.sourceforge.io).
function(haruka_game_installer)
    cmake_parse_arguments(G "" "TARGET;NAME;VERSION;VENDOR;ICON;DESCRIPTION;LICENSE;CONTACT" "" ${ARGN})
    if(NOT G_TARGET OR NOT G_NAME)
        message(FATAL_ERROR "haruka_game_installer: TARGET and NAME are required")
    endif()
    if(NOT G_VERSION)
        set(G_VERSION "${PROJECT_VERSION}")
    endif()
    if(NOT G_VENDOR)
        set(G_VENDOR "${G_NAME}")
    endif()
    get_target_property(_exe_name ${G_TARGET} OUTPUT_NAME)
    if(NOT _exe_name)
        set(_exe_name ${G_TARGET})
    endif()

    if(WIN32)
        # vcruntime140.dll & co. next to the game: the player does not need the VC++ redistributable.
        set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ".")
        include(InstallRequiredSystemLibraries)
        if(MINGW)   # the same for GCC's: shared, because exceptions and std types cross from one DLL to another
            foreach(_dll libstdc++-6 libgcc_s_seh-1 libwinpthread-1)
                find_file(HARUKA_RT_${_dll} ${_dll}.dll PATHS /bin /lib REQUIRED)   # inside CMAKE_FIND_ROOT_PATH
                install(FILES "${HARUKA_RT_${_dll}}" DESTINATION .)
            endforeach()
        endif()
    endif()

    set(CPACK_PACKAGE_NAME "${G_NAME}" PARENT_SCOPE)
    set(CPACK_PACKAGE_VENDOR "${G_VENDOR}" PARENT_SCOPE)
    set(CPACK_PACKAGE_VERSION "${G_VERSION}" PARENT_SCOPE)
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "${G_NAME}" PARENT_SCOPE)
    if(G_DESCRIPTION)
        set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${G_DESCRIPTION}" PARENT_SCOPE)
    endif()
    if(G_LICENSE)
        set(CPACK_RESOURCE_FILE_LICENSE "${G_LICENSE}" PARENT_SCOPE)
    endif()
    if(G_CONTACT)
        set(CPACK_PACKAGE_CONTACT "${G_CONTACT}" PARENT_SCOPE)
    endif()
    if(WIN32)
        set(CPACK_GENERATOR "NSIS" PARENT_SCOPE)
        set(CPACK_NSIS_PACKAGE_NAME "${G_NAME}" PARENT_SCOPE)
        set(CPACK_NSIS_DISPLAY_NAME "${G_NAME}" PARENT_SCOPE)
        set(CPACK_NSIS_EXECUTABLES_DIRECTORY "." PARENT_SCOPE)          # the .exe is at the install root
        set(CPACK_PACKAGE_EXECUTABLES "${_exe_name};${G_NAME}" PARENT_SCOPE)   # Start-menu shortcut
        set(CPACK_CREATE_DESKTOP_LINKS "${_exe_name}" PARENT_SCOPE)
        set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON PARENT_SCOPE)
        set(CPACK_NSIS_INSTALLED_ICON_NAME "${_exe_name}.exe" PARENT_SCOPE)
        set(CPACK_NSIS_MANIFEST_DPI_AWARE ON PARENT_SCOPE)
        if(G_ICON)
            set(CPACK_NSIS_MUI_ICON "${G_ICON}" PARENT_SCOPE)
            set(CPACK_NSIS_MUI_UNIICON "${G_ICON}" PARENT_SCOPE)
        endif()
        set(CPACK_PACKAGE_FILE_NAME "${G_NAME}-${G_VERSION}-setup" PARENT_SCOPE)
    else()
        set(CPACK_GENERATOR "TGZ" PARENT_SCOPE)
        set(CPACK_PACKAGE_FILE_NAME "${G_NAME}-${G_VERSION}-${CMAKE_SYSTEM_PROCESSOR}" PARENT_SCOPE)
    endif()
endfunction()
