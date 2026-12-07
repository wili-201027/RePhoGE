# Cada subcarpeta es un módulo independiente (ver docs/MODULES.md).
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/RePhoGEModules.cmake")

add_subdirectory(host)
add_subdirectory(sample)

# Los módulos opcionales se añaden solos si existen.
foreach(module navigation shadergraph postprocess physicsx particles fluids
               animation acoustics streaming scripting)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/${module}/CMakeLists.txt")
        add_subdirectory(${module})
    endif()
endforeach()
