set(_terrain_blending_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-blending-cpu")
set(_terrain_blending_headers)
foreach(_header IN ITEMS helpers hooks reset upload payload storage depth_cache depth_binding depth_restore buffer buffer_naming)
    list(APPEND _terrain_blending_headers "${_terrain_blending_dir}/terrain_blending_${_header}.h")
endforeach()
add_custom_command(
    OUTPUT ${_terrain_blending_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_terrain_blending_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_terrain_blending_cpu.cmake"
    DEPENDS src/Features/TerrainBlending.cpp src/Features/TerrainBlending.h src/Buffer.h
        tests/extract_terrain_blending_cpu.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_custom_target(terrain_blending_cpu_headers DEPENDS ${_terrain_blending_headers})
foreach(_variant IN ITEMS plain devbench)
    set(_target terrain_blending_cpu_${_variant}_test)
    add_controller_test(${_target} TerrainBlendingCpu_${_variant} tests/terrain_blending_cpu_test.cpp)
    add_dependencies(${_target} terrain_blending_cpu_headers)
    target_include_directories(${_target} PRIVATE "${_terrain_blending_dir}")
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    if(_variant STREQUAL "devbench")
        target_compile_definitions(${_target} PRIVATE DEVBENCH_BRIDGE_ENABLED)
    endif()
endforeach()
