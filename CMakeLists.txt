cmake_minimum_required(VERSION 3.18)
project(Game3DBase)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Link-time optimization is opt-in: it can improve cross-translation-unit
# inlining in Release builds without imposing non-portable CPU instructions.
option(REPHOGE_ENABLE_LTO "Enable link-time optimization for Release builds" OFF)
if(REPHOGE_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(
        RESULT REPHOGE_IPO_SUPPORTED
        OUTPUT REPHOGE_IPO_ERROR
        LANGUAGES CXX
    )
    if(REPHOGE_IPO_SUPPORTED)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
        message(STATUS "RePhoGE: Release LTO/IPO enabled")
    else()
        message(FATAL_ERROR
            "REPHOGE_ENABLE_LTO was requested, but IPO is unsupported: ${REPHOGE_IPO_ERROR}")
    endif()
endif()

configure_file(config/gravity.cfg config/gravity.cfg COPYONLY)

# Ajusta ruta si usas vcpkg o libs propias
find_package(glfw3 REQUIRED)
find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)
find_program(GLSLC_EXECUTABLE glslc REQUIRED)
option(REPHOGE_ENABLE_VULKAN_VALIDATION
    "Enable VK_LAYER_KHRONOS_validation and debug-utils reporting" OFF)

set(SHADER_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(SHADER_OUTPUTS)
foreach(SHADER
    render.vert render_instanced.vert render.frag render_single.frag fullscreen.vert taau.frag fxaa.vert fxaa.frag
    widget.vert widget.frag
    irradiance_cube.comp prefilter_env.comp brdf_lut.comp gpu_cull.comp)
    set(SHADER_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders/${SHADER}")
    set(SHADER_BINARY "${SHADER_OUTPUT_DIR}/${SHADER}.spv")
    add_custom_command(
        OUTPUT "${SHADER_BINARY}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUTPUT_DIR}"
        COMMAND "${GLSLC_EXECUTABLE}" -O "${SHADER_SOURCE}" -o "${SHADER_BINARY}"
        DEPENDS "${SHADER_SOURCE}"
        VERBATIM
    )
    list(APPEND SHADER_OUTPUTS "${SHADER_BINARY}")
endforeach()
add_custom_target(GameShaders DEPENDS ${SHADER_OUTPUTS})

add_executable(Game3DBase
    src/main.cpp
    src/scenes/Scene.h src/scenes/Scene.cpp
    src/physics/Vec3.h
    src/physics/Material.h
    src/physics/RigidBody.h src/physics/RigidBody.cpp
    src/physics/Collision.h
    src/physics/PhysicsEngine.cpp src/physics/PhysicsEngine.h
    src/physics/GravityField.cpp src/physics/GravityField.h src/physics/FrictionVolume.h
    src/Systems/Chemistry.h src/Systems/Chemistry.cpp
    src/Systems/TFFSELSystem.h src/Systems/TFFSELSystem.cpp
    src/Systems/PortalSystem.h src/Systems/PortalSystem.cpp
    src/render/VirtualGeometry.h src/render/VirtualGeometry.cpp
    src/math/Quat.h
    src/core/Reflection.h
    src/core/JsonValue.h
    src/core/LocalEditorBridge.h src/core/LocalEditorBridge.cpp
    src/core/EntityRegistry.h
    src/core/IGameLayer.h
    src/core/InputSystem.h src/core/InputSystem.cpp
    src/core/ErrorReporter.h src/core/ErrorReporter.cpp
    src/lighting/Light.h src/lighting/SkyLight.h src/lighting/Fog.h src/lighting/Environment.h
    src/world/world.h
    src/Systems/GravityConfig.h src/Systems/GravityConfig.cpp
    src/core/Engine.h src/core/Engine.cpp
    src/render/VulkanRenderer.h src/render/VulkanRenderer.cpp
    src/render/VulkanParticleExecutor.h src/render/VulkanParticleExecutor.cpp
    src/render/VulkanSkinningExecutor.h src/render/VulkanSkinningExecutor.cpp
    src/render/VulkanTaauPass.h src/render/VulkanTaauPass.cpp
    src/render/VulkanPostFxExecutor.h src/render/VulkanPostFxExecutor.cpp
    src/render/VulkanResourceCatalog.h src/render/VulkanResourceCatalog.cpp
    src/render/VulkanRendererTypes.h
    src/render/GpuInstanceTable.h src/render/GpuInstanceTable.cpp
    src/render/GpuInstanceBatcher.h src/render/GpuInstanceBatcher.cpp
    src/render/RenderMeshTemplateCache.h
    src/render/VulkanRendererOverlay.h src/render/VulkanRendererOverlay.cpp
    src/render/VulkanRendererMath.h src/render/VulkanRendererMath.cpp
    src/render/VulkanRendererGeometry.h src/render/VulkanRendererGeometry.cpp
    src/render/RenderExecutionPolicy.h
    src/render/RenderGraph.h src/render/RenderGraph.cpp
    src/render/RenderResourceManager.h src/render/MaterialCache.h
    src/render/DynamicVirtualGeometry.h
    src/runtime/RuntimeSystems.h
    src/physics/SpatialCollisionWorld.h
    src/ui/WidgetRuntime.h src/ui/WidgetRuntime.cpp
    src/ui/BridgeWidgetBackend.h src/ui/BridgeWidgetBackend.cpp
    src/physics/CollisionQueries.h
)

add_dependencies(Game3DBase GameShaders)
target_link_libraries(Game3DBase PRIVATE glfw Vulkan::Vulkan Threads::Threads)
if(WIN32)
    target_link_libraries(Game3DBase PRIVATE user32 shell32 ws2_32)
endif()
if(MINGW)
    target_link_options(Game3DBase PRIVATE -static-libgcc -static-libstdc++)
endif()
add_custom_command(TARGET Game3DBase POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Game3DBase>/config"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/config/gravity.cfg"
        "$<TARGET_FILE_DIR:Game3DBase>/config/gravity.cfg"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/config/input.cfg"
        "$<TARGET_FILE_DIR:Game3DBase>/config/input.cfg"
    VERBATIM
)
add_custom_command(TARGET Game3DBase POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/Project/Content/Materials"
        "$<TARGET_FILE_DIR:Game3DBase>/Project/Content/Materials"
    VERBATIM
)
target_compile_definitions(Game3DBase PRIVATE
    TFFSEL_SHADER_DIR="${SHADER_OUTPUT_DIR}"
    PARTICLE_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders/particles"
    SKINNING_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders/animation"
    TFFSEL_GRAVITY_CONFIG="${CMAKE_CURRENT_BINARY_DIR}/config/gravity.cfg"
    REPHOGE_PROJECT_CONTENT_DIR="${CMAKE_CURRENT_BINARY_DIR}/Project/Content"
)
target_include_directories(Game3DBase PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Systems
    ${CMAKE_CURRENT_SOURCE_DIR}/src/physics
)
if(WIN32)
    add_custom_command(TARGET Game3DBase POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:glfw>"
            "$<TARGET_FILE_DIR:Game3DBase>"
        VERBATIM
    )
endif()
if(MINGW)
    get_filename_component(MINGW_RUNTIME_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
    add_custom_command(TARGET Game3DBase POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_RUNTIME_DIR}/libwinpthread-1.dll"
            "$<TARGET_FILE_DIR:Game3DBase>"
        VERBATIM
    )
endif()

include(CTest)

# Módulos hot-reload (nav, shadergraph, postproceso, física extendida, ...).
# Se compilan como bibliotecas dinámicas aparte: cambiar un módulo no recompila el motor.
option(REPHOGE_BUILD_MODULES "Compilar src/modules" ON)
if(REPHOGE_BUILD_MODULES)
    include(cmake/RePhoGEModules.cmake)
    add_subdirectory(src/modules)
    target_link_libraries(Game3DBase PRIVATE rephoge_host_core rephoge_scripting_core)   # ModuleHost + ScriptRuntime
    target_compile_definitions(Game3DBase PRIVATE
        REPHOGE_BUILD_MODULES=1
        REPHOGE_MODULE_DIR="${CMAKE_BINARY_DIR}/modules"
    )
    if(TARGET particles_shaders)
        add_dependencies(GameShaders particles_shaders)
    endif()
else()
    include(cmake/RePhoGEModules.cmake)
    rephoge_add_module(fluids SOURCES src/modules/fluids/Fluids.cpp)
    rephoge_add_module(acoustics
        SOURCES src/modules/acoustics/Acoustics.cpp)
    rephoge_add_module(postprocess
        SOURCES src/modules/postprocess/PostProcess.cpp
        SHADERS src/modules/postprocess/shaders/fullscreen.vert
                src/modules/postprocess/shaders/crop_taau.frag
                src/modules/postprocess/shaders/bloom_prefilter.frag
                src/modules/postprocess/shaders/bloom_down.frag
                src/modules/postprocess/shaders/bloom_up.frag
                src/modules/postprocess/shaders/composite.frag
                src/modules/postprocess/shaders/ssao.frag
                src/modules/postprocess/shaders/dof.frag
    )
    rephoge_add_module(animation
        SOURCES src/modules/animation/Animation.cpp
                src/modules/animation/Skinning.cpp
        SHADERS src/modules/animation/shaders/skinning.comp
                src/modules/animation/shaders/skinning_draw.vert
                src/modules/animation/shaders/skinning_draw.frag
    )
    rephoge_add_module(scripting SOURCES src/modules/scripting/VisualScript.cpp)
    target_link_libraries(Game3DBase PRIVATE rephoge_scripting_core)
endif()
target_link_libraries(Game3DBase PRIVATE rephoge_animation_core)
target_link_libraries(Game3DBase PRIVATE rephoge_fluids_core rephoge_acoustics_core)
# physicsx: Scene usa PhysicsShowcase (tela/coche/fractura); Cloth.cpp y Constraints.cpp van en el core.
target_link_libraries(Game3DBase PRIVATE rephoge_physicsx_core)
if(TARGET animation_shaders)
    add_dependencies(GameShaders animation_shaders)
endif()
add_dependencies(GameShaders postprocess_shaders)
if(NOT TARGET particles_shaders)
    set(PARTICLE_SHADER_OUTPUTS)
    foreach(SHADER
        particles_emit.comp particles_update.comp
        particles_draw.vert particles_draw.frag)
        set(SHADER_SOURCE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/modules/particles/shaders/${SHADER}")
        set(SHADER_BINARY
            "${CMAKE_CURRENT_BINARY_DIR}/shaders/particles/${SHADER}.spv")
        add_custom_command(
            OUTPUT "${SHADER_BINARY}"
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${CMAKE_CURRENT_BINARY_DIR}/shaders/particles"
            COMMAND "${GLSLC_EXECUTABLE}" -O "${SHADER_SOURCE}" -o "${SHADER_BINARY}"
            DEPENDS "${SHADER_SOURCE}"
            VERBATIM
        )
        list(APPEND PARTICLE_SHADER_OUTPUTS "${SHADER_BINARY}")
    endforeach()
    add_custom_target(particles_shaders DEPENDS ${PARTICLE_SHADER_OUTPUTS})
endif()
target_link_libraries(Game3DBase PRIVATE rephoge_postprocess_core)
if(REPHOGE_ENABLE_VULKAN_VALIDATION)
    target_compile_definitions(Game3DBase PRIVATE REPHOGE_ENABLE_VULKAN_VALIDATION=1)
endif()

add_custom_target(ValidateShaders)
add_dependencies(ValidateShaders GameShaders postprocess_shaders particles_shaders)
get_property(REPHOGE_SHADER_TARGETS GLOBAL PROPERTY REPHOGE_SHADER_TARGETS)
foreach(SHADER_TARGET IN LISTS REPHOGE_SHADER_TARGETS)
    if(TARGET ${SHADER_TARGET})
        add_dependencies(ValidateShaders ${SHADER_TARGET})
    endif()
endforeach()

if(BUILD_TESTING)
    add_executable(SpatialCollisionWorldTests tests/SpatialCollisionWorldTests.cpp)
    target_include_directories(SpatialCollisionWorldTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME SpatialCollisionWorldTests COMMAND SpatialCollisionWorldTests)

    add_executable(GpuInstanceTableTests
        tests/GpuInstanceTableTests.cpp
        src/render/GpuInstanceTable.cpp
        src/Systems/PortalSystem.cpp
    )
    target_include_directories(GpuInstanceTableTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME GpuInstanceTableTests COMMAND GpuInstanceTableTests)

    add_executable(GpuInstanceBatcherTests
        tests/GpuInstanceBatcherTests.cpp
        src/render/GpuInstanceBatcher.cpp
        src/Systems/PortalSystem.cpp
    )
    target_include_directories(GpuInstanceBatcherTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME GpuInstanceBatcherTests COMMAND GpuInstanceBatcherTests)

    add_executable(RenderMeshTemplateCacheTests tests/RenderMeshTemplateCacheTests.cpp)
    target_include_directories(RenderMeshTemplateCacheTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME RenderMeshTemplateCacheTests COMMAND RenderMeshTemplateCacheTests)

    add_executable(GpuInstanceTransformsTests tests/GpuInstanceTransformsTests.cpp)
    target_include_directories(GpuInstanceTransformsTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME GpuInstanceTransformsTests COMMAND GpuInstanceTransformsTests)

    add_executable(DynamicVirtualGeometryTests
        tests/DynamicVirtualGeometryTests.cpp
        src/render/VirtualGeometry.cpp
    )
    target_include_directories(DynamicVirtualGeometryTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(DynamicVirtualGeometryTests PRIVATE Threads::Threads)
    add_test(NAME DynamicVirtualGeometryTests COMMAND DynamicVirtualGeometryTests)

    add_executable(LocalEditorBridgeTests
        tests/LocalEditorBridgeTests.cpp
        src/core/LocalEditorBridge.cpp
    )
    target_include_directories(LocalEditorBridgeTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    if(WIN32)
        target_link_libraries(LocalEditorBridgeTests PRIVATE ws2_32)
    endif()
    add_test(NAME LocalEditorBridgeTests COMMAND LocalEditorBridgeTests)

    add_executable(RuntimeSystemsTests tests/RuntimeSystemsTests.cpp)
    target_include_directories(RuntimeSystemsTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME RuntimeSystemsTests COMMAND RuntimeSystemsTests)
    add_executable(EntityRegistryTests tests/EntityRegistryTests.cpp)
    target_include_directories(EntityRegistryTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME EntityRegistryTests COMMAND EntityRegistryTests)
    add_executable(CollisionQueriesTests tests/CollisionQueriesTests.cpp)
    target_include_directories(CollisionQueriesTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME CollisionQueriesTests COMMAND CollisionQueriesTests)
    add_executable(WidgetDocumentTests tests/WidgetDocumentTests.cpp src/ui/WidgetRuntime.cpp)
    target_include_directories(WidgetDocumentTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME WidgetDocumentTests COMMAND WidgetDocumentTests)
    add_executable(PortalSystemTests
        tests/PortalSystemTests.cpp
        src/Systems/PortalSystem.cpp
    )
    target_include_directories(PortalSystemTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME PortalSystemTests COMMAND PortalSystemTests)

    add_executable(PortalRenderBudgetTests tests/PortalRenderBudgetTests.cpp)
    target_include_directories(PortalRenderBudgetTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME PortalRenderBudgetTests COMMAND PortalRenderBudgetTests)

    add_executable(PortalViewTreeTests tests/PortalViewTreeTests.cpp src/Systems/PortalSystem.cpp)
    target_include_directories(PortalViewTreeTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME PortalViewTreeTests COMMAND PortalViewTreeTests)

    add_executable(QuatTests
        tests/QuatTests.cpp
        src/physics/RigidBody.cpp
    )
    target_include_directories(QuatTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME QuatTests COMMAND QuatTests)

    add_executable(LightingTests tests/LightingTests.cpp)
    target_include_directories(LightingTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(LightingTests PRIVATE
        DREAMCORE_WORLD_PATH="${CMAKE_CURRENT_SOURCE_DIR}/Project/Content/Demo/DREAMCORE.world"
    )
    add_test(NAME LightingTests COMMAND LightingTests)

    add_executable(InteractionLocomotionTests tests/InteractionLocomotionTests.cpp)
    target_include_directories(InteractionLocomotionTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME InteractionLocomotionTests COMMAND InteractionLocomotionTests)

    add_executable(WorldEditorTests
        tests/WorldEditorTests.cpp
        src/editor/EditorSession.cpp
        src/editor/EditorOverlay.cpp
    )
    target_include_directories(WorldEditorTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    # El test carga el mapa demo desde la carpeta del ejecutable: no depender de que Game3DBase se haya compilado.
    add_custom_command(TARGET WorldEditorTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:WorldEditorTests>/Project/Content/Demo"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Project/Content/Demo/DREAMCORE.world"
            "$<TARGET_FILE_DIR:WorldEditorTests>/Project/Content/Demo/DREAMCORE.world"
        VERBATIM
    )
    add_test(NAME WorldEditorTests COMMAND WorldEditorTests)

    add_executable(ErrorReporterTests
        tests/ErrorReporterTests.cpp
        src/core/ErrorReporter.cpp
    )
    target_include_directories(ErrorReporterTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    if(WIN32)
        target_link_libraries(ErrorReporterTests PRIVATE user32 shell32)
    endif()
    add_test(NAME ErrorReporterTests COMMAND ErrorReporterTests)

    add_executable(VirtualGeometryTests
        tests/VirtualGeometryTests.cpp
        src/render/VirtualGeometry.cpp
    )
    target_include_directories(VirtualGeometryTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    find_package(Threads REQUIRED)
    target_link_libraries(VirtualGeometryTests PRIVATE Threads::Threads)
    add_test(NAME VirtualGeometryTests COMMAND VirtualGeometryTests)

    add_executable(MapMovementTests tests/MapMovementTests.cpp)
    target_include_directories(MapMovementTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME MapMovementTests COMMAND MapMovementTests)

    add_executable(ParallaxMathTests tests/ParallaxMathTests.cpp)
    target_include_directories(ParallaxMathTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME ParallaxMathTests COMMAND ParallaxMathTests)

    add_executable(CameraMathTests tests/CameraMathTests.cpp)
    target_include_directories(CameraMathTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME CameraMathTests COMMAND CameraMathTests)

    add_executable(TFFSELSystemTests
        tests/TFFSELSystemTests.cpp
        src/Systems/TFFSELSystem.cpp
    )
    target_include_directories(TFFSELSystemTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Systems
    )
    add_test(NAME TFFSELSystemTests COMMAND TFFSELSystemTests)

    add_executable(PhysicsEngineTests
        tests/PhysicsEngineTests.cpp
        src/physics/RigidBody.cpp
        src/physics/PhysicsEngine.cpp
        src/physics/GravityField.cpp
        src/Systems/PortalSystem.cpp
    )
    target_include_directories(PhysicsEngineTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/physics
    )
    add_test(NAME PhysicsEngineTests COMMAND PhysicsEngineTests)
    add_executable(FluidsTests tests/FluidsTests.cpp)
    target_include_directories(FluidsTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(FluidsTests PRIVATE rephoge_fluids_core)
    add_test(NAME FluidsTests COMMAND FluidsTests)

    add_executable(GravityFieldTests
        tests/GravityFieldTests.cpp
        src/physics/GravityField.cpp
        src/Systems/PortalSystem.cpp
    )
    target_include_directories(GravityFieldTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME GravityFieldTests COMMAND GravityFieldTests)


    add_executable(RenderGraphTests
        tests/RenderGraphTests.cpp
        src/render/RenderGraph.cpp
    )
    target_include_directories(RenderGraphTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME RenderGraphTests COMMAND RenderGraphTests)

    add_executable(VulkanRenderGraphSyncTests
        tests/VulkanRenderGraphSyncTests.cpp
        src/render/RenderGraph.cpp
    )
    target_include_directories(VulkanRenderGraphSyncTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(VulkanRenderGraphSyncTests PRIVATE Vulkan::Vulkan)
    add_test(NAME VulkanRenderGraphSyncTests COMMAND VulkanRenderGraphSyncTests)

    add_executable(RenderExecutionPolicyTests tests/RenderExecutionPolicyTests.cpp)
    target_include_directories(RenderExecutionPolicyTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME RenderExecutionPolicyTests COMMAND RenderExecutionPolicyTests)

    add_executable(AdaptiveRenderQualityTests tests/AdaptiveRenderQualityTests.cpp)
    target_include_directories(AdaptiveRenderQualityTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME AdaptiveRenderQualityTests COMMAND AdaptiveRenderQualityTests)

    add_executable(RenderResourceTests tests/RenderResourceTests.cpp)
    target_include_directories(RenderResourceTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(RenderResourceTests PRIVATE Threads::Threads)
    add_test(NAME RenderResourceTests COMMAND RenderResourceTests)

    add_executable(VulkanResourceCatalogTests
        tests/VulkanResourceCatalogTests.cpp
        src/render/VulkanResourceCatalog.cpp
    )
    target_include_directories(VulkanResourceCatalogTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(VulkanResourceCatalogTests PRIVATE
        Vulkan::Vulkan
        Threads::Threads
    )
    add_test(NAME VulkanResourceCatalogTests COMMAND VulkanResourceCatalogTests)

    add_executable(WorkerPoolTests tests/WorkerPoolTests.cpp)
    target_include_directories(WorkerPoolTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(WorkerPoolTests PRIVATE Threads::Threads)
    add_test(NAME WorkerPoolTests COMMAND WorkerPoolTests)

    add_executable(GravityConfigTests
        tests/GravityConfigTests.cpp
        src/Systems/GravityConfig.cpp
    )
    target_include_directories(GravityConfigTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME GravityConfigTests COMMAND GravityConfigTests)

    add_executable(SceneControlsTests
        tests/SceneControlsTests.cpp
        src/scenes/Scene.cpp
        src/core/InputSystem.cpp
        src/physics/RigidBody.cpp
        src/physics/PhysicsEngine.cpp
        src/physics/GravityField.cpp
        src/Systems/Chemistry.cpp
        src/Systems/TFFSELSystem.cpp
        src/Systems/PortalSystem.cpp
        src/Systems/GravityConfig.cpp
    )
    target_include_directories(SceneControlsTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Systems
        ${CMAKE_CURRENT_SOURCE_DIR}/src/physics
    )
    target_link_libraries(SceneControlsTests PRIVATE glfw)
    target_link_libraries(SceneControlsTests PRIVATE rephoge_animation_core)
    target_link_libraries(SceneControlsTests PRIVATE rephoge_physicsx_core)
    target_link_libraries(SceneControlsTests PRIVATE rephoge_fluids_core rephoge_acoustics_core)
    target_compile_definitions(SceneControlsTests PRIVATE
        TFFSEL_GRAVITY_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/config/gravity.cfg"
        REPHOGE_PROJECT_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Project/Content"
    )
    add_test(NAME SceneControlsTests COMMAND SceneControlsTests)

    # Scene snapshot and versioned moving-prop API coverage. This deliberately
    # links the real Scene implementation rather than a test-only mock.
    add_executable(RenderSnapshotTests
        tests/RenderSnapshotTests.cpp
        src/scenes/Scene.cpp
        src/core/InputSystem.cpp
        src/physics/RigidBody.cpp
        src/physics/PhysicsEngine.cpp
        src/physics/GravityField.cpp
        src/Systems/Chemistry.cpp
        src/Systems/TFFSELSystem.cpp
        src/Systems/PortalSystem.cpp
        src/Systems/GravityConfig.cpp
    )
    target_include_directories(RenderSnapshotTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Systems
        ${CMAKE_CURRENT_SOURCE_DIR}/src/physics
    )
    target_link_libraries(RenderSnapshotTests PRIVATE glfw)
    target_link_libraries(RenderSnapshotTests PRIVATE rephoge_animation_core)
    target_link_libraries(RenderSnapshotTests PRIVATE rephoge_physicsx_core)
    target_link_libraries(RenderSnapshotTests PRIVATE rephoge_fluids_core rephoge_acoustics_core)
    target_compile_definitions(RenderSnapshotTests PRIVATE
        TFFSEL_GRAVITY_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/config/gravity.cfg"
        REPHOGE_PROJECT_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Project/Content"
    )
    add_test(NAME RenderSnapshotTests COMMAND RenderSnapshotTests)

    add_executable(ShadowVisibilityTests tests/ShadowVisibilityTests.cpp)
    target_include_directories(ShadowVisibilityTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME ShadowVisibilityTests COMMAND ShadowVisibilityTests)
endif()

# [GAME-HOOK G-07] Optional external game project. The game directory defines its own
# targets and may reuse Game3DBase's sources/definitions (see OrbRush/CMakeLists.txt).
# Project game code is registered before add_subdirectory so child CMakeLists can call it.
function(rephoge_add_game_layer)
    cmake_parse_arguments(RPG "" "FACTORY" "SOURCES" ${ARGN})
    if(NOT RPG_FACTORY OR NOT RPG_SOURCES)
        message(FATAL_ERROR "rephoge_add_game_layer requires FACTORY and SOURCES")
    endif()
    target_sources(Game3DBase PRIVATE ${RPG_SOURCES})
    target_compile_definitions(Game3DBase PRIVATE REPHOGE_GAME_LAYER_FACTORY=${RPG_FACTORY})
endfunction()
set(REPHOGE_GAME_DIR "" CACHE PATH "Optional external game project directory")
if(REPHOGE_GAME_DIR)
    add_subdirectory("${REPHOGE_GAME_DIR}" game)
endif()
