if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling.h" header)
extract_between("${header}"
    "enum class VRRenderScaleRequestQueueDisposition"
    "struct VRRenderScaleRelatchSignature"
    "upscaling_transition_types.h")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling.cpp" source)
extract_between("${source}"
    "Upscaling::UpscalingTransitionApplyResult Upscaling::ApplyCSMenuUpscalingTransition("
    "void Upscaling::SetVRUpscalingTransitionProfile("
    "upscaling_transition_under_test.h")
extract_between("${source}"
    "void Upscaling::ApplyPendingVRUpscalingTransition()"
    "void Upscaling::FillMenuCameraMotionVectors()"
    "upscaling_pending_transition_under_test.h")
extract_between("${source}"
    "auto shouldSkipNoOpRelatch = [&]() {"
    "static bool loggedRelatchVendorDefer"
    "upscaling_relatch_noop_under_test.h")
