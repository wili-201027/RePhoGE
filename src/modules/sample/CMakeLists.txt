# Módulos de ejemplo + test del host (recarga en caliente con estado).
add_library(sample_module_a MODULE sample_module_a.cpp)
add_library(sample_module_b MODULE sample_module_b.cpp)
foreach(t sample_module_a sample_module_b)
    target_include_directories(${t} PRIVATE "${REPHOGE_SOURCE_ROOT}")
    set_target_properties(${t} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/modules/samples")
endforeach()

if(BUILD_TESTING)
    add_executable(ModuleHostTests ModuleHostTests.cpp)
    target_link_libraries(ModuleHostTests PRIVATE rephoge_host_core)
    target_compile_definitions(ModuleHostTests PRIVATE
        SAMPLE_MODULE_A="$<TARGET_FILE:sample_module_a>"
        SAMPLE_MODULE_B="$<TARGET_FILE:sample_module_b>")
    add_dependencies(ModuleHostTests sample_module_a sample_module_b)
    add_test(NAME ModuleHostTests COMMAND ModuleHostTests)
endif()
