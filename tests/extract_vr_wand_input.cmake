if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/VR/Input.cpp" _input)
file(READ "${PROJECT_ROOT}/src/Features/VR/WandPointing.cpp" _wand)
file(READ "${PROJECT_ROOT}/src/Features/VR/InSceneOverlay.cpp" _in_scene)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
extract_between(
    "${_input}"
    "void VR::ProcessControllerInputForWandPointingPath("
    "void VR::ProcessControllerInputForMouseNavigationPath("
    "vr_wand_cursor_ownership_under_test.h"
)
extract_between(
    "${_wand}"
    "void VR::UpdateCursorFromWandPointing("
    "bool VR::UpdateWandPoseOwnershipSignal("
    "vr_wand_selection_under_test.h"
)
extract_between("${_wand}" "\tstruct WandRayHistory" "\tbool IsIndividualController" "vr_wand_tracking_state_under_test.h")
extract_between("${_wand}" "\tbool TryGetControllerAimTransform(" "\tusing WandPoses" "vr_wand_aim_under_test.h")
extract_between("${_wand}" "\tvoid UpdateWandScreenPosition(" "\n}\n\nbool VR::ComputeWandIntersectionForOverlayType(" "vr_wand_tracking_under_test.h")
extract_between("${_wand}" "\tbool TryGetWandPoses(" "\tbool TryGetWandDeviceWorld(" "vr_wand_pose_sampling_under_test.h")
extract_between("${_in_scene}" "\tbool TryProjectWandBeam(" "\tconstexpr char kCaptureIndicatorCompositeCS[]" "vr_wand_projection_under_test.h")
extract_between("${_input}" "void VR::QueueWandMouseButton(" "void VR::ProcessOCUPointerInput(" "vr_wand_press_under_test.h")
extract_between("${_input}" "\tauto PopCurrentWandMouseEvent(" "\tbool UpdateMenuNavigationPathState(" "vr_wand_dispatch_under_test.h")
