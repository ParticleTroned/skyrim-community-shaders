set(_strict_light_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/strict-light")
set(_strict_light_headers)
foreach(_header IN ITEMS types payload reset upload)
    list(APPEND _strict_light_headers "${_strict_light_dir}/strict_light_${_header}.h")
endforeach()
add_custom_command(
    OUTPUT ${_strict_light_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_strict_light_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_strict_light_upload.cmake"
    DEPENDS src/Features/LightLimitFix.cpp src/Features/LightLimitFix.h
        tests/extract_strict_light_upload.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(strict_light_upload_test StrictLightUpload tests/strict_light_upload_test.cpp)
target_sources(strict_light_upload_test PRIVATE ${_strict_light_headers})
target_include_directories(strict_light_upload_test PRIVATE "${_strict_light_dir}")
