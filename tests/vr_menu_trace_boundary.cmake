set(_menu_trace_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-menu-trace")
set(_menu_trace_headers
    "${_menu_trace_dir}/vr_menu_trace_bridge_scope_under_test.h"
    "${_menu_trace_dir}/vr_menu_trace_writer_under_test.h"
    "${_menu_trace_dir}/vr_menu_trace_begin_under_test.h"
    "${_menu_trace_dir}/vr_menu_trace_end_under_test.h"
    "${_menu_trace_dir}/vr_menu_trace_forensic_under_test.h"
)
add_custom_command(
    OUTPUT ${_menu_trace_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_menu_trace_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_vr_menu_trace.cmake"
    DEPENDS
        src/Features/Upscaling/VRMenuTrace.cpp
        src/Features/Upscaling/Detail/VRMenuTrace.h
        tests/extract_vr_menu_trace.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
add_custom_target(vr_menu_trace_boundary_headers DEPENDS ${_menu_trace_headers})
foreach(_mode IN ITEMS release bridge forensic)
    set(_target "vr_menu_trace_boundary_${_mode}_test")
    add_controller_test(${_target} "VRMenuTraceBoundary_${_mode}"
        tests/vr_menu_trace_boundary_test.cpp)
    add_dependencies(${_target} vr_menu_trace_boundary_headers)
    target_include_directories(${_target} PRIVATE "${_menu_trace_dir}")
    if(NOT _mode STREQUAL "release")
        target_compile_definitions(${_target} PRIVATE DEVBENCH_BRIDGE_ENABLED)
    endif()
    if(_mode STREQUAL "forensic")
        target_compile_definitions(${_target} PRIVATE CSX_TEST_MENU_TRACE_FORENSICS)
    endif()
endforeach()
