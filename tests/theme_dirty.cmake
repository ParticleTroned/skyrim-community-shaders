set(_theme_dirty_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/theme-dirty")
set(_theme_dirty_header "${_theme_dirty_dir}/theme_dirty_under_test.h")
add_custom_command(
    OUTPUT "${_theme_dirty_header}"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_theme_dirty_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_theme_dirty.cmake"
    DEPENDS src/Menu.cpp tests/extract_theme_dirty.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(theme_dirty_test ThemeDirty tests/theme_dirty_test.cpp)
target_sources(theme_dirty_test PRIVATE "${_theme_dirty_header}")
target_include_directories(theme_dirty_test PRIVATE "${_theme_dirty_dir}")
target_link_libraries(theme_dirty_test PRIVATE nlohmann_json::nlohmann_json)
