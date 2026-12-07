rephoge_add_module(physicsx
    SOURCES Constraints.cpp Cloth.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../physics/RigidBody.cpp
    PLUGIN physicsx_plugin.cpp
    TESTS PhysicsxTests.cpp)
