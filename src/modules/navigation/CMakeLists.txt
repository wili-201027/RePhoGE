rephoge_add_module(navigation
    SOURCES NavMesh.cpp NavAgent.cpp
    PLUGIN  navigation_plugin.cpp
    TESTS   NavigationTests.cpp)
if(MSVC)
    target_compile_options(rephoge_navigation_core PRIVATE /W4)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rephoge_navigation_core PRIVATE -Wall -Wextra)
endif()
