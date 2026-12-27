set(_menu_lifetime_dir
    "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-menu-layer-lifetime"
)
set(_menu_lifetime_headers
    "${_menu_lifetime_dir}/vr_map_event_state_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_bridge_scope_under_test.h"
    "${_menu_lifetime_dir}/vr_map_context_under_test.h"
    "${_menu_lifetime_dir}/vr_non_loading_menu_context_under_test.h"
    "${_menu_lifetime_dir}/vr_map_initial_state_under_test.h"
    "${_menu_lifetime_dir}/vr_known_menu_context_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_frame_tail_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_presentation_tail_under_test.h"
    "${_menu_lifetime_dir}/vr_map_presentation_context_under_test.h"
    "${_menu_lifetime_dir}/vr_explicit_menu_context_under_test.h"
    "${_menu_lifetime_dir}/vr_neural_menu_requirement_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_capture_owner_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_transaction_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_desktop_admission_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_begin_frame_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_layer_lifetime_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_headset_readiness_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_headset_request_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_headset_attempt_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_foveation_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_original_fallback_under_test.h"
    "${_menu_lifetime_dir}/vr_menu_submit_admission_under_test.h"
)
add_custom_command(
    OUTPUT ${_menu_lifetime_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_menu_lifetime_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_vr_menu_layer_lifetime.cmake"
    DEPENDS
        src/Features/Upscaling/VRCompositor.cpp
        src/Features/Upscaling/VRMenuPresentation.cpp
        src/Features/Upscaling/VRPresentation.cpp
        src/Features/Upscaling/VRSubmit.cpp
        src/Features/Upscaling.h
        tests/extract_source_region.cmake
        tests/extract_vr_menu_layer_lifetime.cmake
    VERBATIM
)
add_controller_test(
    vr_menu_layer_lifetime_test
    VRMenuLayerLifetime
    tests/vr_menu_layer_lifetime_test.cpp
)
target_sources(vr_menu_layer_lifetime_test PRIVATE ${_menu_lifetime_headers}
    src/Features/Upscaling/VRLoadingState.cpp)
target_include_directories(
    vr_menu_layer_lifetime_test
    PRIVATE "${_menu_lifetime_dir}"
)
