# Los .comp van a un target opcional (particles_shaders, EXCLUDE_FROM_ALL).
rephoge_add_module(particles
    SOURCES ParticleSystem.cpp
    PLUGIN particles_plugin.cpp
    TESTS ParticlesTests.cpp
    SHADERS shaders/particles_emit.comp shaders/particles_update.comp)
