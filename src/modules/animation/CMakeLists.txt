rephoge_add_module(animation
    SOURCES Animation.cpp Skinning.cpp
    PLUGIN animation_plugin.cpp
    TESTS AnimationTests.cpp SkinningTests.cpp
    SHADERS shaders/skinning.comp
            shaders/skinning_draw.vert shaders/skinning_draw.frag)
