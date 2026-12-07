# Shaders en target opcional (postprocess_shaders, EXCLUDE_FROM_ALL).
rephoge_add_module(postprocess
    SOURCES PostProcess.cpp
    PLUGIN postprocess_plugin.cpp
    TESTS PostProcessTests.cpp
    SHADERS shaders/fullscreen.vert shaders/crop_taau.frag shaders/bloom_prefilter.frag shaders/bloom_down.frag
            shaders/bloom_up.frag shaders/composite.frag shaders/ssao.frag shaders/dof.frag)
