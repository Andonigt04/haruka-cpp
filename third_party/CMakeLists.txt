# The vendored third-party code the engine builds (the header-only ones —json, glm, stb— are found by
# cmake/HarukaDependencies.cmake). Added after src/Haruka: Jolt links into HarukaPhysics, defined there.

# glad and ImGui: compiled into the engine.
set(GLAD_SOURCE "${THIRD_PARTY_DIR}/glad/src/glad.c")

set(IMGUI_SOURCES
    ${THIRD_PARTY_DIR}/imgui/imgui.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_draw.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_tables.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_widgets.cpp
    ${THIRD_PARTY_DIR}/imgui/imgui_demo.cpp
    ${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_sdl3.cpp
    ${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_opengl3.cpp
)
find_package(Vulkan QUIET)
if(Vulkan_INCLUDE_DIR)   # optional, like the engine's Vulkan backend: without its headers there is neither
    list(APPEND IMGUI_SOURCES ${THIRD_PARTY_DIR}/imgui/backends/imgui_impl_vulkan.cpp)
endif()

target_sources(HarukaEngine PRIVATE ${GLAD_SOURCE} ${IMGUI_SOURCES})

# --- Jolt Physics (PRUEBA de integración): motor de rígidos maduro (SAT, apilado estable,
# determinista, GL-free). Submódulo git en third_party/JoltPhysics. Solo se compila si el módulo
# PHYSICS está ACTIVO y el submódulo está presente → con la física apagada, Jolt NO existe. ---
if(HARUKA_MOD_PHYSICS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/JoltPhysics/Build/CMakeLists.txt")
    set(DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)                 # física en marco LOCAL (floats bastan)
    set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
    set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)               # no pisar los flags del proyecto padre
    set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)     # build más rápido
    set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
    set(CROSS_PLATFORM_DETERMINISTIC OFF CACHE BOOL "" FORCE)     # ON cuando toque el DGS
    set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)              # que -Werror de Jolt no rompa el build
    set(USE_ASSERTS OFF CACHE BOOL "" FORCE)
    # Apagar el compute GPU/CPU de Jolt (simulación de pelo): compila shaders HLSL→SPV y necesita glslc
    # de Vulkan, que aquí no está. El núcleo de rígidos NO lo necesita.
    set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
    set(JPH_USE_VK   OFF CACHE BOOL "" FORCE)
    set(JPH_USE_MTL  OFF CACHE BOOL "" FORCE)
    set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
    add_subdirectory(JoltPhysics/Build "${CMAKE_BINARY_DIR}/jolt" EXCLUDE_FROM_ALL)
    # HarukaEngine es SHARED → todo lo que enlaza debe ser PIC. Jolt no lo pone por defecto.
    set_target_properties(Jolt PROPERTIES POSITION_INDEPENDENT_CODE ON)
    # Optimizar Jolt para TAMAÑO (-Os) y sin símbolos de depuración → objetos/lib mucho más pequeños en
    # el build (Jolt es grande). No afecta a la corrección; sí acelera y adelgaza.
    if(MSVC)
        target_compile_options(Jolt PRIVATE /O1)
    else()
        target_compile_options(Jolt PRIVATE -Os -g0)
    endif()

    # Fase 1: HarukaPhysics ENVUELVE a Jolt (PIMPL) → el juego nunca ve Jolt. PRIVATE = encapsulado;
    # las include-dirs llegan a PhysicsEngine.cpp y los símbolos se enlazan en el consumidor final.
    # HARUKA_HAS_JOLT activa el camino Jolt en PhysicsEngine.cpp (si no, cae al solver a mano).
    target_link_libraries(HarukaPhysics PRIVATE Jolt)
    target_compile_definitions(HarukaPhysics PRIVATE HARUKA_HAS_JOLT)
    if(WIN32)   # the physics sources are compiled into the engine DLL there (see above)
        target_link_libraries(HarukaEngine PRIVATE Jolt)
        get_property(_physics_sources GLOBAL PROPERTY HARUKA_HARUKAPHYSICS_SOURCES)
        # Source properties belong to the folder that CREATES the target: HarukaEngine is the root's.
        set_source_files_properties(${_physics_sources} DIRECTORY "${PROJECT_SOURCE_DIR}"
                                    PROPERTIES COMPILE_DEFINITIONS HARUKA_HAS_JOLT)
    endif()
endif()
