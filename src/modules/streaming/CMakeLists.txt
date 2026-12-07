find_package(Threads REQUIRED)
rephoge_add_module(streaming
    SOURCES Streaming.cpp
    PLUGIN streaming_plugin.cpp
    TESTS StreamingTests.cpp
    LIBS Threads::Threads)
