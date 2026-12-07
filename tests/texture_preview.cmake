set(_texture_preview_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/texture-preview")
set(_texture_preview_headers "${_texture_preview_dir}/texture_preview_state.h" "${_texture_preview_dir}/texture_preview_control.h")
add_custom_command(
    OUTPUT ${_texture_preview_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_texture_preview_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_texture_preview.cmake"
    DEPENDS src/Utils/TexturePreview.cpp tests/extract_texture_preview.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(texture_preview_test TexturePreview tests/texture_preview_test.cpp)
target_sources(texture_preview_test PRIVATE ${_texture_preview_headers})
target_include_directories(texture_preview_test PRIVATE "${_texture_preview_dir}")
target_link_libraries(texture_preview_test PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(texture_preview_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
set_tests_properties(TexturePreview PROPERTIES TIMEOUT 30)
