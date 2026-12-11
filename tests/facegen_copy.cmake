set(_facegen_copy_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/facegen-copy")
set(_facegen_copy_header "${_facegen_copy_dir}/facegen_copy_under_test.h")
add_custom_command(
    OUTPUT "${_facegen_copy_header}"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_facegen_copy_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_facegen_copy.cmake"
    DEPENDS
        src/Features/Upscaling/FaceGenCopy.cpp
        tests/extract_facegen_copy.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(facegen_copy_test FaceGenCopy tests/facegen_copy_test.cpp)
target_sources(facegen_copy_test PRIVATE "${_facegen_copy_header}")
target_include_directories(facegen_copy_test PRIVATE "${_facegen_copy_dir}")
target_compile_definitions(facegen_copy_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
