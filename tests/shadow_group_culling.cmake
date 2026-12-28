set(_shadow_group_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shadow-group-culling")
set(_shadow_group_header "${_shadow_group_dir}/shadow_group_culling_under_test.h")
add_custom_command(
    OUTPUT "${_shadow_group_header}"
    COMMAND
        "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/extract_shadow_group_culling.py"
        --root "${PROJECT_SOURCE_DIR}" --output "${_shadow_group_dir}"
    DEPENDS
        "features/Screen-Space Shadows/Shaders/ScreenSpaceShadows/ShadowRayOwnership.hlsli"
        "features/Screen-Space Shadows/Shaders/ScreenSpaceShadows/bend_sss_gpu.hlsli"
        package/Shaders/Common/FoveatedMask.hlsli
        package/Shaders/Common/FoveatedReceiverSupport.hlsli
        tests/extract_shadow_group_culling.py
        tests/extract_adaptive_balance_toggle.py
    VERBATIM
)
add_controller_test(shadow_group_culling_test ShadowGroupCulling tests/shadow_group_culling_test.cpp)
target_sources(shadow_group_culling_test PRIVATE "${_shadow_group_header}")
target_include_directories(shadow_group_culling_test PRIVATE "${_shadow_group_dir}")
