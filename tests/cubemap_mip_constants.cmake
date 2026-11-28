set(_cubemap_constants_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/cubemap-constants")
set(_cubemap_constants_headers)
foreach(_header IN ITEMS constants_helper cadence_constants stages schedule resources limits
        specular_members lighting_members schedule_members compression_members)
    list(APPEND _cubemap_constants_headers "${_cubemap_constants_dir}/cubemap_${_header}.h")
endforeach()
add_custom_command(
    OUTPUT ${_cubemap_constants_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_cubemap_constants_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_cubemap_mip_constants.cmake"
    DEPENDS src/Features/DynamicCubemaps.cpp src/Features/DynamicCubemaps.h
        tests/extract_cubemap_mip_constants.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_d3d_shader_test(cubemap_mip_constants_test CubemapMipConstants tests/cubemap_mip_constants_test.cpp)
target_sources(cubemap_mip_constants_test PRIVATE ${_cubemap_constants_headers})
target_include_directories(cubemap_mip_constants_test PRIVATE "${_cubemap_constants_dir}")
target_compile_definitions(cubemap_mip_constants_test PRIVATE NOMINMAX)
