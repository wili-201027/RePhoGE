# ---------------------------------------------------------------------------
# rephoge_add_module(<name>
#     SOURCES  <lógica del módulo, sin dependencias del motor gráfico>...
#     PLUGIN   <plugin.cpp>        # define el RpgeModuleDesc (opcional)
#     TESTS    <test.cpp>...       # un ejecutable CTest por archivo
#     LIBS     <libs extra>...
#     SHADERS  <archivos .vert/.frag/.comp>...   # target opcional <name>_shaders
# )
#
# Crea:
#   rephoge_<name>_core     biblioteca estática (reutilizable por el motor y los tests)
#   rephoge_<name>          MÓDULO dinámico cargable en caliente (si hay PLUGIN)
#   <test>                  tests (si BUILD_TESTING)
#   <name>_shaders          shaders SPIR-V (EXCLUDE_FROM_ALL: no rompen el build)
# ---------------------------------------------------------------------------
include(CMakeParseArguments)

# Los módulos se cargan desde una ubicación distinta a la aplicación (por ejemplo,
# build/modules). Desplegar junto al módulo las DLL del runtime MinGW/Clang que
# residen junto al compilador, para que LoadLibraryEx pueda resolverlas allí.
function(rephoge_stage_windows_runtime target)
    if(NOT (WIN32 AND MINGW))
        return()
    endif()

    get_filename_component(REPHOGE_TOOLCHAIN_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
    foreach(runtime_dll
        libc++.dll
        libc++abi.dll
        libunwind.dll
        libwinpthread-1.dll
        libgcc_s_seh-1.dll
        libgcc_s_dw2-1.dll
        libstdc++-6.dll
    )
        set(runtime_path "${REPHOGE_TOOLCHAIN_BIN}/${runtime_dll}")
        if(EXISTS "${runtime_path}")
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${runtime_path}" "$<TARGET_FILE_DIR:${target}>"
                COMMENT "Deploying ${runtime_dll} for ${target}"
                VERBATIM
            )
        endif()
    endforeach()
endfunction()

set(REPHOGE_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../src" CACHE INTERNAL "")

function(rephoge_add_module name)
    cmake_parse_arguments(M "" "PLUGIN" "SOURCES;TESTS;LIBS;SHADERS" ${ARGN})

    if(M_SOURCES)
        add_library(rephoge_${name}_core STATIC ${M_SOURCES})
        set_target_properties(rephoge_${name}_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_include_directories(rephoge_${name}_core PUBLIC "${REPHOGE_SOURCE_ROOT}")
        target_compile_features(rephoge_${name}_core PUBLIC cxx_std_17)
        if(M_LIBS)
            target_link_libraries(rephoge_${name}_core PUBLIC ${M_LIBS})
        endif()
    else()
        add_library(rephoge_${name}_core INTERFACE)
        target_include_directories(rephoge_${name}_core INTERFACE "${REPHOGE_SOURCE_ROOT}")
        target_compile_features(rephoge_${name}_core INTERFACE cxx_std_17)
        if(M_LIBS)
            target_link_libraries(rephoge_${name}_core INTERFACE ${M_LIBS})
        endif()
    endif()

    if(M_PLUGIN)
        add_library(rephoge_${name} MODULE ${M_PLUGIN})
        target_link_libraries(rephoge_${name} PRIVATE rephoge_${name}_core)
        set_target_properties(rephoge_${name} PROPERTIES
            PREFIX ""
            CXX_VISIBILITY_PRESET hidden
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/modules"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/modules")
        rephoge_stage_windows_runtime(rephoge_${name})
    endif()

    if(BUILD_TESTING AND M_TESTS)
        foreach(test_source ${M_TESTS})
            get_filename_component(test_name "${test_source}" NAME_WE)
            add_executable(${test_name} ${test_source})
            target_link_libraries(${test_name} PRIVATE rephoge_${name}_core)
            add_test(NAME ${test_name} COMMAND ${test_name})
        endforeach()
    endif()

    if(M_SHADERS)
        find_program(GLSLC_EXECUTABLE glslc)
        if(GLSLC_EXECUTABLE)
            set(spv_outputs)
            foreach(shader ${M_SHADERS})
                get_filename_component(shader_file "${shader}" NAME)
                set(spv "${CMAKE_BINARY_DIR}/shaders/${name}/${shader_file}.spv")
                add_custom_command(
                    OUTPUT "${spv}"
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/shaders/${name}"
                    COMMAND "${GLSLC_EXECUTABLE}" -O "${CMAKE_CURRENT_SOURCE_DIR}/${shader}" -o "${spv}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${shader}"
                    VERBATIM)
                list(APPEND spv_outputs "${spv}")
            endforeach()
            add_custom_target(${name}_shaders DEPENDS ${spv_outputs})
            set_property(GLOBAL APPEND PROPERTY REPHOGE_SHADER_TARGETS "${name}_shaders")
        endif()
    endif()
endfunction()
