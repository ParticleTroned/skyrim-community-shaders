if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()

include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling.h" header)
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/VRSubmitSource.cpp" source)
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/VRSubmit.cpp" submit)

extract_between("${header}" "\tclass SubmitSource" "\tinline static thread_local"
    vr_submit_source_owner.h)
extract_between("${header}" "\tclass PairedSubmit" "\tstd::array<SubmitStageFoveatedCenterState, 2>"
    vr_paired_submit_owner.h)
extract_between("${submit}" "\tstruct VRSubmitSourceRegion" "\tuint32_t GetD3DBoxWidth("
    vr_submit_source_region.h)
extract_between("${source}" "void Upscaling::SubmitSource::InvalidateLocked()" "void Upscaling::InvalidateSubmitTemporalSnapshot()"
    vr_submit_source_lifetime.h)
extract_between("${source}" "bool Upscaling::SubmitSource::Capture(" "void Upscaling::CaptureSubmitTemporalSnapshot()"
    vr_submit_source_capture.h)
extract_between("${submit}" "struct Upscaling::PairedSubmit::Publication" "bool Upscaling::SubmitVRUpscaledFrame("
    vr_paired_submit_publication.h)
extract_between("${submit}" "bool Upscaling::PairedSubmit::Begin(" "void Upscaling::ResetSubmitStageState("
    vr_paired_submit_lifetime.h)
