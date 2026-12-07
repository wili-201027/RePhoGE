rephoge_add_module(acoustics
    SOURCES Acoustics.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../Systems/PortalSystem.cpp
    PLUGIN acoustics_plugin.cpp
    TESTS AcousticsTests.cpp)
