set(_vr_menu_presentation_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-menu-presentation")
set(_vr_menu_presentation_headers)
foreach(_part IN ITEMS scale path route native_scale matrix_conversion native_relative native_placement native_hit projection defaults effective offsets layout_lock fixed_helpers fixed_update world_admission poses fixed_poll desktop_helpers desktop_management texture_render presented_surface copy_cache copy_formats copy_submit resource_key packet resource_key_type fallback indicator_shader context)
    list(APPEND _vr_menu_presentation_headers
        "${_vr_menu_presentation_dir}/vr_menu_${_part}_under_test.h")
endforeach()
add_custom_command(
    OUTPUT ${_vr_menu_presentation_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_vr_menu_presentation_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_vr_menu_presentation.cmake"
    DEPENDS
        src/Features/VR.h src/Features/VR.cpp src/Features/VR/OverlayDrag.cpp
        src/Utils/VRUtils.h src/Utils/VRUtils.cpp
        src/Features/VR/InSceneOverlay.cpp src/Features/VR/WandPointing.cpp src/Features/Upscaling/VRPresentationProof.cpp src/Features/Upscaling/VRRenderScaleTransitions.cpp src/Features/Upscaling.h
        tests/extract_source_region.cmake tests/extract_vr_menu_presentation.cmake
    VERBATIM
)
add_custom_target(vr_menu_presentation_sources DEPENDS ${_vr_menu_presentation_headers})
add_d3d_shader_test(vr_menu_context_test VRMenuContext tests/vr_menu_context_test.cpp)
add_dependencies(vr_menu_context_test vr_menu_presentation_sources)
target_include_directories(vr_menu_context_test PRIVATE "${_vr_menu_presentation_dir}")

add_d3d_shader_test(vr_overlay_uav_test VROverlayUAV tests/vr_overlay_uav_test.cpp)
add_dependencies(vr_overlay_uav_test vr_menu_presentation_sources)
target_include_directories(vr_overlay_uav_test PRIVATE "${_vr_menu_presentation_dir}")

add_controller_test(vr_menu_presentation_test VRMenuPresentation tests/vr_menu_presentation_test.cpp)
add_dependencies(vr_menu_presentation_test vr_menu_presentation_sources)
target_include_directories(vr_menu_presentation_test PRIVATE
    "${_vr_menu_presentation_dir}"
    "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers")
target_link_libraries(vr_menu_presentation_test PRIVATE Microsoft::DirectXTK)
if(MSVC)
    target_compile_options(vr_menu_presentation_test PRIVATE /fp:fast)
endif()

add_controller_test(vr_menu_native_placement_test VRMenuNativePlacement tests/vr_menu_native_placement_test.cpp)
add_dependencies(vr_menu_native_placement_test vr_menu_presentation_sources)
target_include_directories(vr_menu_native_placement_test PRIVATE
    "${_vr_menu_presentation_dir}"
    "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers")
target_link_libraries(vr_menu_native_placement_test PRIVATE Microsoft::DirectXTK)

add_controller_test(vr_menu_presented_surface_test VRMenuPresentedSurface tests/vr_menu_presented_surface_test.cpp)
add_dependencies(vr_menu_presented_surface_test vr_menu_presentation_sources)
target_include_directories(
    vr_menu_presented_surface_test
    PRIVATE
        "${_vr_menu_presentation_dir}"
        "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
)

add_controller_test(vr_menu_submit_state_test VRMenuSubmitState tests/vr_menu_submit_state_test.cpp)
add_dependencies(vr_menu_submit_state_test vr_menu_presentation_sources)
target_include_directories(
    vr_menu_submit_state_test
    PRIVATE "${_vr_menu_presentation_dir}"
)

add_d3d_shader_test(vr_menu_submit_copy_test VRMenuSubmitCopy tests/vr_menu_submit_copy_test.cpp)
add_dependencies(vr_menu_submit_copy_test vr_menu_presentation_sources)
target_include_directories(
    vr_menu_submit_copy_test
    PRIVATE
        "${_vr_menu_presentation_dir}"
        "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
)

add_d3d_shader_test(vr_menu_texture_test VRMenuTexture tests/vr_menu_texture_test.cpp)
add_dependencies(vr_menu_texture_test vr_menu_presentation_sources)
target_include_directories(vr_menu_texture_test PRIVATE "${_vr_menu_presentation_dir}")
target_link_libraries(vr_menu_texture_test PRIVATE imgui::imgui)

add_controller_test(vr_menu_desktop_window_test VRMenuDesktopWindow tests/vr_menu_desktop_window_test.cpp)
add_dependencies(vr_menu_desktop_window_test vr_menu_presentation_sources)
target_include_directories(vr_menu_desktop_window_test PRIVATE "${_vr_menu_presentation_dir}")

foreach(_variant IN ITEMS production devbench)
    add_d3d_shader_test(vr_menu_fallback_${_variant}_test VRMenuFallback_${_variant} tests/vr_menu_fallback_test.cpp)
    add_dependencies(
        vr_menu_fallback_${_variant}_test
        vr_menu_presentation_sources
    )
    target_sources(
        vr_menu_fallback_${_variant}_test
        PRIVATE ${_stable_menu_test_headers}
    )
    target_include_directories(
        vr_menu_fallback_${_variant}_test
        PRIVATE
            "${_stable_menu_test_dir}"
            "${_vr_menu_presentation_dir}"
            "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
    )
endforeach()
target_compile_definitions(
    vr_menu_fallback_devbench_test
    PRIVATE DEVBENCH_BRIDGE_ENABLED=1
)
