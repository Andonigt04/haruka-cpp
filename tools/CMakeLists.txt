# The engine's command-line tools.

# --- 6a. mapc: map compiler tool (.scene -> .hmap) ---
add_executable(mapc Mapc.cpp)
target_link_libraries(mapc PRIVATE HarukaEngine)
set_target_properties(mapc PROPERTIES
    BUILD_RPATH   "$ORIGIN"
    INSTALL_RPATH "$ORIGIN")

# --- 6b. haruka_debug_client: el --debug-client sin juego (el clúster DGS como cajas y puntos) ---
if(HARUKA_NETWORK)
    add_executable(haruka_debug_client DebugClient.cpp)
    target_link_libraries(haruka_debug_client PRIVATE HarukaEngine)
    set_target_properties(haruka_debug_client PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
endif()

if(HARUKA_BUILD_TESTS)
    # --- 6a-bis. bench_dgs_bandwidth: test de estrés de transferencia entre nodos DGS (sin .a, sin
    # sockets). Modela el límite BDP (min(enlace, ventana/RTT)) y estresa el PacketFramer real (bug 6)
    # con el volumen completo. Header-only → compila en CI; `--fast` para verificación rápida. ---
    add_executable(bench_dgs_bandwidth BenchDGSBandwidth.cpp)
    target_include_directories(bench_dgs_bandwidth PRIVATE "${PROJECT_SOURCE_DIR}/external/dgs")
endif()
