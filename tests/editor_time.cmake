add_controller_test(editor_time_test EditorTime tests/editor_time_test.cpp)
set(_editor_time_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/editor-time")
set(_editor_time_headers
    "${_editor_time_dir}/editor_time_actions.h"
    "${_editor_time_dir}/editor_time_menu.h"
    "${_editor_time_dir}/editor_time_close.h"
)
add_custom_command(
    OUTPUT ${_editor_time_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_editor_time_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_editor_time.cmake"
    DEPENDS src/CSEditor/EditorWindow.cpp tests/extract_editor_time.cmake tests/extract_source_region.cmake
    VERBATIM
)
target_sources(editor_time_test PRIVATE ${_editor_time_headers})
target_include_directories(editor_time_test PRIVATE "${_editor_time_dir}")
