if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellation.cpp" _source)
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellationControls.cpp" _controls)
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellation.h" _header)
file(READ "${PROJECT_ROOT}/src/Feature.h" _base)
string(REPLACE " override" "" _header "${_header}")
extract_between(
    "${_base}" "virtual json CapturePerformanceSettingsState() const"
    "virtual void DrawUnloadedUI();" "terrain_tessellation_performance_base_under_test.h"
)
extract_between(
    "${_header}" "bool SupportsPerformanceCostMeasurement() const"
    "void SetupResources()" "terrain_tessellation_performance_under_test.h"
)
string(REPLACE "\r\n" "\n" _controls "${_controls}")
extract_between(
    "${_source}" "TerrainTessellation::Settings TerrainTessellation::GetSettings() const"
    "\nvoid TerrainTessellation::Fail(" "terrain_tessellation_settings_runtime_under_test.h"
)
extract_between(
    "${_controls}" "void TerrainTessellation::DrawSettingsEnabledControl()"
    "\n#ifdef DEVBENCH_BRIDGE_ENABLED\njson TerrainTessellation::Control(" "terrain_tessellation_ui_under_test.h"
)
