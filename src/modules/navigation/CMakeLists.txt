rephoge_add_module(navigation
    SOURCES NavMesh.cpp NavAgent.cpp
    PLUGIN  navigation_plugin.cpp
    TESTS   NavigationTests.cpp)
if(NOT MSVC)
    target_compile_options(rephoge_navigation_core PRIVATE -Wall -Wextra)
endif()
