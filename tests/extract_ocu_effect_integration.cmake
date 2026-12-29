if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()

file(READ "${PROJECT_ROOT}/src/Features/ScreenSpaceGI.cpp" _ssgi)
file(READ "${PROJECT_ROOT}/src/ProfilerDevBenchBridge.cpp" _bridge)
file(READ "${PROJECT_ROOT}/src/Api/AcceptedDrawService.cpp" _draw_service)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")

include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")

extract_between(
    "${_ssgi}"
    "bool ScreenSpaceGI::CompileComputeShaders("
    "bool ScreenSpaceGI::ShadersOK()"
    "ocu_shader_batch_under_test.h"
)
string(FIND "${_ssgi}" "bool ScreenSpaceGI::RequiredShadersOK()" _readiness_start)
string(FIND "${_ssgi}" "void ScreenSpaceGI::UpdateSB(" _readiness_end)
if(_readiness_start EQUAL -1 OR _readiness_end LESS _readiness_start)
    message(FATAL_ERROR "SSGI shader readiness and prewarm methods were not found")
endif()
math(EXPR _readiness_length "${_readiness_end} - ${_readiness_start}")
string(SUBSTRING "${_ssgi}" ${_readiness_start} ${_readiness_length} _readiness)
file(APPEND "${OUTPUT_DIRECTORY}/ocu_shader_batch_under_test.h" "\n${_readiness}")
extract_between("${_ssgi}" "namespace ScreenSpaceGIDetail" "\nnamespace\n{" "ssgi_mask_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/ssgi_mask_under_test.h" _mask)
file(APPEND "${OUTPUT_DIRECTORY}/ocu_shader_batch_under_test.h" "\n${_mask}\nusing ScreenSpaceGIDetail::FoveatedMask;\n")
extract_between("${_ssgi}" "constexpr int kResolutionModeMin" "constexpr int kNumSlicesMin" "ssgi_resolution_limits.h")
file(READ "${OUTPUT_DIRECTORY}/ssgi_resolution_limits.h" _resolution_limits)
extract_between("${_ssgi}" "int ClampResolutionMode(" "int ClampResourceProfile(" "ssgi_resolution_mode.h")
file(READ "${OUTPUT_DIRECTORY}/ssgi_resolution_mode.h" _resolution_mode)
file(APPEND "${OUTPUT_DIRECTORY}/ocu_shader_batch_under_test.h" "\n${_resolution_limits}\n${_resolution_mode}\n")
extract_between("${_ssgi}" "bool ScreenSpaceGI::UseStereoReprojection(" "bool ScreenSpaceGI::ShadersOK(const FoveatedMask& a_mask)" "ssgi_stereo_route_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/ssgi_stereo_route_under_test.h" _stereo_route)
extract_between("${_ssgi}" "bool ScreenSpaceGI::ShadersOK(const FoveatedMask& a_mask, " "bool ScreenSpaceGI::RequiredShadersOK()" "ssgi_runtime_ready_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/ssgi_runtime_ready_under_test.h" _runtime_ready)
file(APPEND "${OUTPUT_DIRECTORY}/ocu_shader_batch_under_test.h" "\n${_stereo_route}\n${_runtime_ready}")
extract_between(
    "${_ssgi}"
    "void ScreenSpaceGI::SetOCUEffectFoveationEnabled("
    "void ScreenSpaceGI::DrawOCUEffectFoveationSettings()"
    "ocu_setting_under_test.h"
)
extract_between(
    "${_bridge}"
    "json BuildOCUEffectFoveationResult("
    "json BuildProfilerResult("
    "ocu_devbench_under_test.h"
)
extract_between(
    "${_draw_service}"
    "void PublishAcceptedDraw("
    "const API* GetAcceptedDrawAPI()"
    "accepted_draw_publish_under_test.h"
)

extract_between(
    "${_ssgi}"
    "	// Stateless masked AO resolves directly"
    "
	outputAoIdx = inputAoTexIdx;"
    "ssgi_masked_submit_under_test.h"
)
