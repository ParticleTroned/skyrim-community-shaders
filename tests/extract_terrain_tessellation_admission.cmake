if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellation.cpp" _source)
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellationControls.cpp" _controls)
file(READ "${PROJECT_ROOT}/src/Api/FeatureDevBenchBridge.cpp" _bridge)
extract_between(
    "${_bridge}" "spec[\"inputSchema\"][\"properties\"][\"action\"][\"enum\"].push_back(\"terrain_tessellation\");"
    "spec[\"inputSchema\"][\"properties\"][\"action\"][\"enum\"].push_back(\"skin\");" "terrain_tessellation_schema_under_test.h"
)
extract_between(
    "${_source}" "void TerrainTessellation::Fail("
    "\nvoid TerrainTessellation::ResetTemporalHistory()" "terrain_tessellation_failure_under_test.h"
)
extract_between(
    "${_source}" "TerrainTessellation::RecoveryStatus TerrainTessellation::GetRecoveryStatus() const"
    "\nvoid TerrainTessellation::Reset()" "terrain_tessellation_recovery_under_test.h"
)
extract_between(
    "${_controls}" "json TerrainTessellation::Control("
    "\n#endif" "terrain_tessellation_control_under_test.h"
)
extract_between(
    "${_source}" "\tstruct alignas(16) DrawConstants"
    "\n\tstd::string_view ResourceFailure(" "terrain_tessellation_frame_helpers_under_test.h"
)
extract_between(
    "${_source}" "struct TerrainTessellation::Runtime"
    "\nstruct TerrainTessellation::Hooks" "terrain_tessellation_runtime_under_test.h"
)
extract_between(
    "${_source}" "void TerrainTessellation::ResetTemporalHistory() noexcept"
    "\nvoid TerrainTessellation::SetupResources()" "terrain_tessellation_history_under_test.h"
)
extract_between(
    "${_source}" "void TerrainTessellation::Reset()"
    "\nvoid TerrainTessellation::CaptureLand(" "terrain_tessellation_reset_under_test.h"
)
extract_between(
    "${_source}" "void TerrainTessellation::BeginPass("
    "\nbool TerrainTessellation::Draw(" "terrain_tessellation_admission_under_test.h"
)
extract_between(
    "${_source}" "bool TerrainTessellation::IsPerformanceCostMeasurementReady() const"
    "\n#ifdef DEVBENCH_BRIDGE_ENABLED" "terrain_tessellation_readiness_under_test.h"
)
