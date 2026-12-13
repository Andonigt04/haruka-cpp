#pragma once
/**
 * @file Export.h
 * @brief HARUKA_API: engine data seen from other modules (game, editor backend) on Windows.
 *
 * On Linux a shared library shares its globals with whoever loads it, and this macro is empty. A Windows
 * DLL does not: the engine is built with WINDOWS_EXPORT_ALL_SYMBOLS (every FUNCTION is exported), but a
 * global VARIABLE read from the game needs `__declspec(dllimport)` there, or the game links to nothing
 * or to its own copy. So:
 *   - static data members / globals that code outside the engine reads (even through an inline accessor)
 *     are declared `HARUKA_API` and DEFINED in one engine .cpp (never `inline static`);
 *   - singletons are `get()` defined out of line in an engine .cpp, never `static T x;` inside an inline
 *     function in a header (each module would get its own instance).
 * HARUKA_ENGINE_BUILD is defined only while compiling the engine DLL (see CMakeLists.txt).
 */
#if defined(_WIN32)
#  if defined(HARUKA_ENGINE_BUILD)
#    define HARUKA_API __declspec(dllexport)
#  else
#    define HARUKA_API __declspec(dllimport)
#  endif
#else
#  define HARUKA_API
#endif

/// A C entry point another module finds by name (dlsym / GetProcAddress): a game's `getGameInterface`,
/// a rules module's ABI. A Windows DLL exports nothing unless told.
#if defined(_WIN32)
#  define HARUKA_EXPORT_C extern "C" __declspec(dllexport)
#else
#  define HARUKA_EXPORT_C extern "C" __attribute__((visibility("default")))
#endif
