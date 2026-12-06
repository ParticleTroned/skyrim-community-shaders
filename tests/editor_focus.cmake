add_controller_test(cloud_preview_cache_test CloudPreviewCache tests/cloud_preview_cache_test.cpp)
add_controller_test(editor_widget_views_test EditorWidgetViews tests/editor_widget_views_test.cpp)
add_controller_test(editor_focus_test EditorFocus tests/editor_focus_test.cpp)
set(_editor_focus_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/editor-focus")
set(_editor_focus_headers
    "${_editor_focus_dir}/editor_widget_focus.h"
    "${_editor_focus_dir}/editor_view_focus.h"
    "${_editor_focus_dir}/editor_widget_draw.h"
    "${_editor_focus_dir}/editor_focus_dispatch.h"
    "${_editor_focus_dir}/editor_undo_dispatch.h"
)
add_custom_command(
    OUTPUT ${_editor_focus_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_editor_focus_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_editor_focus.cmake"
    DEPENDS src/CSEditor/WeatherUtils.cpp src/CSEditor/WeatherUtils.h
        src/CSEditor/EditorWindow.cpp src/CSEditor/Widget.cpp tests/extract_editor_focus.cmake tests/extract_source_region.cmake
    VERBATIM
)
target_sources(editor_focus_test PRIVATE ${_editor_focus_headers})
target_include_directories(editor_focus_test PRIVATE "${_editor_focus_dir}")
target_link_libraries(editor_focus_test PRIVATE imgui::imgui)
