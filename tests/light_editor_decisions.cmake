add_controller_test(
    light_editor_decisions_test
    LightEditorDecisions
    tests/light_editor_decisions_test.cpp
)
set(_light_editor_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/light-editor")
set(_light_editor_test_header "${_light_editor_test_dir}/light_editor_decisions_under_test.h")
add_custom_command(
    OUTPUT "${_light_editor_test_header}"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_light_editor_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_light_editor_decisions.cmake"
    DEPENDS
        src/CSEditor/LightEditor.cpp
        tests/extract_light_editor_decisions.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
target_sources(light_editor_decisions_test PRIVATE "${_light_editor_test_header}")
target_include_directories(light_editor_decisions_test PRIVATE "${_light_editor_test_dir}")
