# Renderer: the passes, models, terrain, sky, water and everything drawn. Optional parts follow their module.
haruka_glob_sources(_src)
if(NOT HARUKA_MOD_SOFTBODY)
    list(FILTER _src EXCLUDE REGEX "/Renderer/SoftbodyRenderer\\.cpp$")
endif()
if(NOT HARUKA_MOD_PARTICLES)
    list(FILTER _src EXCLUDE REGEX "/Renderer/ParticleSystem\\.cpp$")
endif()
target_sources(HarukaEngine PRIVATE ${_src})
