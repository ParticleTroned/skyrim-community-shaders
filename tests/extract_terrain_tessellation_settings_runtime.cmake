if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellation.cpp" _source)
extract_between(
    "${_source}" "TerrainTessellation::Settings TerrainTessellation::GetSettings() const"
    "\nvoid TerrainTessellation::RestorePerformanceToggleState(" "terrain_tessellation_settings_runtime_under_test.h"
)
