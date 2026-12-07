find_package(Threads REQUIRED)
rephoge_add_module(streaming
    SOURCES Streaming.cpp
    PLUGIN streaming_plugin.cpp
    TESTS StreamingTests.cpp
    LIBS rephoge_navigation_core Threads::Threads)

if(BUILD_TESTING)
    target_sources(StreamingTests PRIVATE
        ${CMAKE_SOURCE_DIR}/src/Systems/PortalSystem.cpp)
endif()
