set(_vr_menu_clear_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-menu-clear")
set(_vr_menu_clear_headers
    "${_vr_menu_clear_dir}/vr_menu_background_clear_under_test.h"
    "${_vr_menu_clear_dir}/vr_menu_background_clear_install.h"
)
add_custom_command(
    OUTPUT ${_vr_menu_clear_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_vr_menu_clear_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_vr_menu_background_clear.cmake"
    DEPENDS
        src/Hooks.cpp tests/extract_vr_menu_background_clear.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(
    vr_menu_background_clear_test VRMenuBackgroundClear
    tests/vr_menu_background_clear_test.cpp
)
target_sources(vr_menu_background_clear_test PRIVATE ${_vr_menu_clear_headers})
target_include_directories(vr_menu_background_clear_test PRIVATE "${_vr_menu_clear_dir}")
