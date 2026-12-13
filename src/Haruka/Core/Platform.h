#pragma once
/**
 * @file Platform.h
 * @brief The few things the OS does differently (Linux / Windows), in one place.
 *
 * Header-only and without state on purpose: the engine, the editor (which does not link the engine)
 * and the games include it alike, and nothing here can end up duplicated across modules.
 * Include it only from .cpp files, AFTER the other includes: on Windows it pulls in <windows.h>.
 */

#include "Haruka/Core/Export.h"   // HARUKA_EXPORT_C

#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <psapi.h>
// <windows.h> defines short names as macros that collide with ordinary identifiers (a camera's
// `near`/`far`, a log level, a material's "TRANSPARENT"...). Nothing here uses them as macros.
#  undef near
#  undef far
#  undef ERROR
#  undef TRANSPARENT
#  undef OPAQUE
#  undef DELETE
#  undef RGB
#  undef CreateWindow
#  undef LoadImage
#  undef DrawText
#  undef GetObject
#  undef CreateFont
#  undef interface
#else
#  include <dlfcn.h>
#  include <pthread.h>
#  include <unistd.h>
#  include <fstream>
#endif

// ── Compiler hints (no-ops where the compiler has no equivalent) ─────────────────────────────────
#if defined(_MSC_VER)
#  define HARUKA_FORCE_INLINE __forceinline
#  define HARUKA_PREFETCH(p) ((void)0)
#elif defined(__GNUC__)
#  define HARUKA_FORCE_INLINE inline __attribute__((always_inline))
#  define HARUKA_PREFETCH(p) __builtin_prefetch((p), 0, 3)
#else
#  define HARUKA_FORCE_INLINE inline
#  define HARUKA_PREFETCH(p) ((void)0)
#endif
// GCC-only per-function vectorizer switch (clang and MSVC ignore it or reject the attribute).
#if defined(__GNUC__) && !defined(__clang__)
#  define HARUKA_GCC_VECTORIZE __attribute__((optimize("tree-vectorize", "vect-cost-model=dynamic")))
#else
#  define HARUKA_GCC_VECTORIZE
#endif

namespace Haruka::Platform {

/// Name of the calling thread as debuggers/profilers show it (Linux keeps 15 characters).
inline void setCurrentThreadName(const std::string& name) {
#if defined(_WIN32)
    std::wstring w(name.begin(), name.end());
    SetThreadDescription(GetCurrentThread(), w.c_str());
#else
    pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
#endif
}

/// Thread-safe local time.
inline std::tm localTime(std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

/// Sets an environment variable only if it is not set already (setenv(..., 0)).
inline void setEnvDefault(const char* name, const char* value) {
#if defined(_WIN32)
    size_t len = 0;
    if (getenv_s(&len, nullptr, 0, name) == 0 && len > 0) return;
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
}

/// Full path of the running executable (empty if unknown).
inline std::filesystem::path executablePath() {
#if defined(_WIN32)
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
    if (n == 0 || n >= buf.size()) return {};
    buf.resize(n);
    return std::filesystem::path(buf);
#else
    std::error_code ec;
    std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : p;
#endif
}

/// Resident memory of this process in bytes (0 if unknown).
inline std::size_t processResidentBytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return (std::size_t)pmc.WorkingSetSize;
    return 0;
#else
    std::ifstream f("/proc/self/status");
    std::string key;
    while (f >> key) {
        if (key == "VmRSS:") { std::size_t kb = 0; f >> kb; return kb * 1024; }
        f.ignore(4096, '\n');
    }
    return 0;
#endif
}

/// File name of a shared library built from target `base`: libbase.so / base.dll.
inline std::string sharedLibraryFileName(const std::string& base) {
#if defined(_WIN32)
    return base + ".dll";
#else
    return "lib" + base + ".so";
#endif
}
/// Extension of shared libraries / plugins on this OS, with the dot.
inline const char* sharedLibraryExtension() {
#if defined(_WIN32)
    return ".dll";
#else
    return ".so";
#endif
}

/// dlopen / LoadLibrary. Opaque handle; nullptr on failure (see lastError()).
inline void* openLibrary(const std::string& path, bool lazy = false) {
#if defined(_WIN32)
    (void)lazy;
    // Its dependencies are looked for next to IT (a backend in backends/), next to the executable (the
    // engine DLL, SDL3...) and in System32. An absolute path is required by DLL_LOAD_DIR.
    const std::filesystem::path abs = std::filesystem::absolute(std::filesystem::path(path));
    return (void*)LoadLibraryExW(abs.wstring().c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#else
    return dlopen(path.c_str(), (lazy ? RTLD_LAZY : RTLD_NOW) | RTLD_LOCAL);
#endif
}
inline void* librarySymbol(void* lib, const char* name) {
    if (!lib) return nullptr;
#if defined(_WIN32)
    return (void*)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}
inline void closeLibrary(void* lib) {
    if (!lib) return;
#if defined(_WIN32)
    FreeLibrary((HMODULE)lib);
#else
    dlclose(lib);
#endif
}
/// Why the last openLibrary/librarySymbol failed.
inline std::string lastLibraryError() {
#if defined(_WIN32)
    const DWORD code = GetLastError();
    char* msg = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, (LPSTR)&msg, 0, nullptr);
    std::string s = msg ? msg : ("error " + std::to_string(code));
    if (msg) LocalFree(msg);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
#else
    const char* e = dlerror();
    return e ? e : "unknown error";
#endif
}

} // namespace Haruka::Platform
