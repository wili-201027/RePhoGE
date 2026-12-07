# ValidateShaders compila estos .comp aunque REPHOGE_BUILD_MODULES esté desactivado.
# Esto valida los shaders, pero no implica que el renderer los ejecute.
rephoge_add_module(particles
    SOURCES ParticleSystem.cpp
    PLUGIN particles_plugin.cpp
    TESTS ParticlesTests.cpp
    SHADERS shaders/particles_emit.comp shaders/particles_update.comp
            shaders/particles_draw.vert shaders/particles_draw.frag)
