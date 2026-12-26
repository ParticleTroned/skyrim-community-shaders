if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/VR/InSceneOverlay.cpp" _in_scene)
file(READ "${PROJECT_ROOT}/src/Features/VR.h" _header)
file(READ "${PROJECT_ROOT}/src/Features/VR.cpp" _vr)
file(READ "${PROJECT_ROOT}/src/Utils/VRUtils.h" _utils_header)
file(READ "${PROJECT_ROOT}/src/Utils/VRUtils.cpp" _utils)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
extract_between("${_in_scene}" "void VR::InitInSceneResources()" "\tD3D11_INPUT_ELEMENT_DESC polygonLayout" "vr_menu_context_under_test.h")
file(APPEND "${OUTPUT_DIRECTORY}/vr_menu_context_under_test.h" "\tinSceneResources = std::move(temp);\n\tinSceneResources.initialized = true;\n}\n")
extract_between("${_in_scene}" "\tconstexpr char kCaptureIndicatorCompositeCS[]" "\tstruct IVRCompositor_WaitGetPoses" "vr_menu_indicator_shader_under_test.h")
extract_between("${_in_scene}" "bool TryCreateMenuProjection(" "VR::OverlayType GetWandBeamOverlayType(" "vr_menu_projection_under_test.h")
extract_between("${_in_scene}" "\tbool MatchesSubmitCopyDesc(" "\tDXGI_FORMAT GetRenderTargetViewFormat(" "vr_menu_copy_cache_under_test.h")
extract_between("${_in_scene}" "\tDXGI_FORMAT GetRenderTargetViewFormat(" "\tbool EnsureMenuTextureSRV(" "vr_menu_copy_formats_under_test.h")
extract_between("${_in_scene}" "void VR::EnsureInSceneOverlaySubmitCopyResources()" "bool VR::InstallSubmitHook(" "vr_menu_copy_submit_under_test.h")
extract_between("${_in_scene}" "bool VR::TryGetPresentedMenuSurface(" "void VR::InvalidatePresentedMenuSurfaces(" "vr_menu_presented_surface_under_test.h")
extract_between("${_vr}" "\tvoid RenderOverlayDrawData(" "\tbool ShouldDrawCustomVRCursorDot(" "vr_menu_texture_render_under_test.h")
extract_between("${_header}"
    "static constexpr int kOverlayWidth"
    "static constexpr float kDefaultMenuScale"
    "vr_menu_scale_under_test.h")
extract_between("${_header}"
    "enum class MenuOverlayPath"
    "MenuOverlayPath menuOverlayPath"
    "vr_menu_path_under_test.h")
extract_between("${_vr}"
    "bool VR::ShouldUseInSceneOverlay() const"
    "bool VR::CanOpenMenuFromWorld() const"
    "vr_menu_route_under_test.h")
extract_between("${_vr}"
    "void ScaleOverlayTransform("
    "HWND GetGameWindowHandle()"
    "vr_menu_native_scale_under_test.h")
extract_between("${_utils_header}"
    "inline Matrix HmdMatrix34ToMatrix("
    "inline vr::HmdMatrix34_t Float3x4ToHmdMatrix34("
    "vr_menu_matrix_conversion_under_test.h")
extract_between("${_utils}"
    "vr::HmdMatrix34_t CreateControllerOverlayTransform("
    "//============================================================================="
    "vr_menu_native_relative_under_test.h")
extract_between("${_utils}" "bool GetControllerWorldMatrix(" "\n}" "vr_menu_poses_under_test.h")

extract_between("${_header}" "static constexpr float kDefaultMenuScale" "// Default controller overlay offset values" "vr_menu_defaults_under_test.h")
extract_between("${_vr}" "bool VR::CanOpenMenuFromWorld() const" "bool VR::IsOverlayVisible() const" "vr_menu_world_admission_under_test.h")
extract_between("${_vr}" "bool VR::UseFixedWorldMenuPositioning() const" "void VR::SetMenuDistance(" "vr_menu_effective_under_test.h")
extract_between("${_vr}" "Vector3 VR::GetEffectiveHMDMenuOffset() const" "void VR::SetMenuLayoutUnlocked(" "vr_menu_offsets_under_test.h")
extract_between("${_vr}" "void VR::SetMenuLayoutUnlocked(" "DirectX::XMFLOAT2 VR::GetNativeMenuTransformScale(" "vr_menu_layout_lock_under_test.h")
extract_between("${_vr}" "DirectX::XMFLOAT2 VR::GetNativeMenuTransformScale(" "// Add overlay management methods" "vr_menu_native_placement_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/VR/WandPointing.cpp" _wand)
extract_between("${_wand}" "bool TryGetOverlayWorldMatrix(" "bool TryComputeOverlayIntersection(" "vr_menu_native_hit_under_test.h")
extract_between("${_vr}" "\tconstexpr double kDesktopWindowStableCheckIntervalSecs" "\tconstexpr int kVRControllerBindingsVersion" "vr_menu_desktop_helpers_under_test.h")
extract_between("${_vr}" "void VR::UpdateMenuDesktopWindowManagement(" "void VR::SubmitCaptureIndicator(" "vr_menu_desktop_management_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/VR/OverlayDrag.cpp" _drag)
extract_between("${_drag}" "bool IsFiniteVector(" "bool TryApplyOffsetDelta(" "vr_menu_fixed_helpers_under_test.h")
extract_between("${_drag}" "bool MakeVerticalFacingTransform(" "\n}\n\nbool VR::GetGripPressed(" "vr_menu_fixed_facing_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/vr_menu_fixed_facing_under_test.h" _facing)
file(APPEND "${OUTPUT_DIRECTORY}/vr_menu_fixed_helpers_under_test.h" "${_facing}")
extract_between("${_drag}" "void VR::RequestFixedWorldMenuReanchor()" "void VR::UpdateFixedWorldPositioning()" "vr_menu_fixed_update_under_test.h")
extract_between("${_drag}" "void VR::UpdateFixedWorldPositioning()" "\n}" "vr_menu_fixed_poll_under_test.h")
file(APPEND "${OUTPUT_DIRECTORY}/vr_menu_fixed_poll_under_test.h" "\n}\n")

file(READ "${PROJECT_ROOT}/src/Features/Upscaling/VRRenderScaleTransitions.cpp" _upscaling)
file(READ "${PROJECT_ROOT}/src/Features/Upscaling.h" _upscaling_header)
extract_between("${_upscaling}" "bool HasMatchingVRStableResourceKey(" "bool HasExactVRRenderScaleStableStereoPresentation(" "vr_menu_resource_key_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/VRPresentationProof.cpp" _upscaling)
extract_between("${_upscaling}" "bool Upscaling::IsVRRenderScaleStablePresentationPacketCurrent(" "Upscaling::VRRenderScaleStereoPresentationPacket\nUpscaling::CaptureVRRenderScaleStereoPresentationPacket(" "vr_menu_packet_under_test.h")
extract_between("${_upscaling_header}" "struct VRRenderScaleResourceKey" "struct VRRenderScaleResourceCompatibility" "vr_menu_resource_key_type_under_test.h")
extract_between("${_in_scene}" "const bool suppressOriginalFallback =" "\n\t\t\t}\n\t\t\tif (postLoadReleaseToken == 0 &&" "vr_menu_fallback_under_test.h")
