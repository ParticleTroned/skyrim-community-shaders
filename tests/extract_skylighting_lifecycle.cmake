if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()

file(READ "${PROJECT_ROOT}/src/Features/Skylighting.cpp" _source)
file(READ "${PROJECT_ROOT}/src/Features/Skylighting.h" _header)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")

function(extract_between source start end output)
    string(FIND "${source}" "${start}" _start)
    if(_start EQUAL -1)
        message(FATAL_ERROR "Skylighting lifecycle test cannot find ${start}")
    endif()
    string(SUBSTRING "${source}" ${_start} -1 _remaining)
    string(FIND "${_remaining}" "${end}" _end)
    if(_end EQUAL -1)
        message(FATAL_ERROR "Skylighting lifecycle test cannot find ${end}")
    endif()
    string(SUBSTRING "${_remaining}" 0 ${_end} _extracted)
    set(${output} "${_extracted}" PARENT_SCOPE)
endfunction()

extract_between("${_header}" "struct Settings" "static_assert(sizeof(SkylightingCB)" _buffer)
extract_between("${_header}" "// cached variables" "/** @brief Queues a render-thread" _state)
extract_between("${_header}" "bool IsRuntimeActive() const" "bool HasCurrentShadowData() const" _active)
extract_between("${_header}" "std::optional<float> GetOcclusionCullBelowZ(const std::optional<float3>& worldEyePosition) const;" "/** @brief Schedule against the world eye" _cull_state)
file(
    WRITE "${OUTPUT_DIRECTORY}/skylighting_buffer_under_test.h"
    "${_buffer}\n${_state}\n${_active}\n${_cull_state}"
)

extract_between("${_source}" "constexpr float kOcclusionBelowGridMargin" "struct ProbeGridPreset" _cull_constant)
extract_between("${_source}" "uint ClampStableSliceCount(" "void ApplyOcclusionCornerFrustum(" _probe_policy)
extract_between("${_source}" "bool IsUpdateDue(" "void ApplyPlatformDefaults(" _cadence)
extract_between("${_source}" "void Skylighting::QueueResetSkylighting(" "void Skylighting::SetPerformanceCostMeasurementEnabled(" _lifecycle)
extract_between("${_source}" "void Skylighting::ClearShaderCache()" "void Skylighting::CompileComputeShaders()" _reload)
extract_between("${_source}" "float3 Skylighting::GetProbeCellSize()" "void Skylighting::PostPostLoad()" _probe_pass)
extract_between("${_source}" "void Skylighting::SetupResources()" "void Skylighting::SetupRenderTargetResources()" _resources)
extract_between("${_source}" "void Skylighting::ApplyProbeGridQuality()" "void Skylighting::QueueResetSkylighting(" _grid)
extract_between("${_source}" "const char* Skylighting::GetPerformanceCostMeasurementWaitText() const" "double Skylighting::GetPerformanceCostMeasurementSettleSeconds(" _wait)
extract_between("${_source}" "void Skylighting::SetupRenderTargetResources()" "bool Skylighting::HasCurrentShadowData() const" _target_policy)
extract_between("${_source}" "void Skylighting::PrepareReceiverCulling(" "template <bool detailed>" _receiver_preparation)
file(
    WRITE "${OUTPUT_DIRECTORY}/skylighting_lifecycle_under_test.h"
    "${_cull_constant}\n${_probe_policy}\n${_cadence}\n${_reload}\n${_lifecycle}\n${_probe_pass}\n${_resources}\n${_grid}\n${_wait}\n${_target_policy}\n${_receiver_preparation}\n"
)
