rephoge_add_module(physicsx
    SOURCES Constraints.cpp Cloth.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../physics/RigidBody.cpp
    PLUGIN physicsx_plugin.cpp
    TESTS PhysicsxTests.cpp PhysicsxRuntimeTests.cpp RenderBridgeTests.cpp PhysicsShowcaseTests.cpp)

if(BUILD_TESTING)
    target_link_libraries(PhysicsxRuntimeTests PRIVATE rephoge_host_core)
    target_compile_definitions(PhysicsxRuntimeTests PRIVATE
        PHYSICSX_PLUGIN="$<TARGET_FILE:rephoge_physicsx>")
    add_dependencies(PhysicsxRuntimeTests rephoge_physicsx)
endif()
