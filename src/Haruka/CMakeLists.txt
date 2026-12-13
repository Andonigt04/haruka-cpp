# The engine's modules, one folder each: every folder adds its own sources (cmake/HarukaSources.cmake).
# ⚠️ ORDER where a folder adds to a library another one defines: Physics (HarukaPhysics) and Game (HarukaConstruction)
# before World (CubeSphere into HarukaPhysics; haruka_simbase links both), World before Network (haruka_rules links
# haruka_simbase).
foreach(_module Physics Game World Network Core Audio Cinematics Input IO Renderer RHI Settings Tools UI)
    add_subdirectory(${_module})
endforeach()
