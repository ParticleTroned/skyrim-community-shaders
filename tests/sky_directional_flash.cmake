set(_sky_flash_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/sky-directional-flash")
set(_sky_flash_headers)
foreach(_part capture reset caster lighting intensity)
    list(APPEND _sky_flash_headers "${_sky_flash_dir}/sky_flash_${_part}_under_test.h")
endforeach()
add_custom_command(
    OUTPUT ${_sky_flash_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_sky_flash_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_sky_directional_flash.cmake"
    DEPENDS src/Features/SkySync.cpp tests/extract_sky_directional_flash.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(sky_directional_flash_test SkyDirectionalFlash tests/sky_directional_flash_test.cpp)
target_sources(sky_directional_flash_test PRIVATE ${_sky_flash_headers})
target_include_directories(sky_directional_flash_test PRIVATE "${_sky_flash_dir}")
