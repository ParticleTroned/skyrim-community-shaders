if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Menu/ProfilingRenderer.cpp" source)
extract_between("${source}"
    "static constexpr float kGraphHeadroomScale" "static constexpr auto kOpenVRTimingRetryDelay"
    "profiling_constants.h")
extract_between("${source}"
    "static bool IsPositiveFinite" "struct OpenVRGameTimingCache"
    "profiling_validity.h")
extract_between("${source}"
    "static int ScaleToUiInt" "void ProfilingRenderer::RenderTimingModeToggle"
    "profiling_helpers.h")
extract_between("${source}"
    "void ProfilingRenderer::RenderTimingModeToggle" "static const std::vector<Profiler::TimerResult>& DisplayTimingResults"
    "profiling_columns.h")
extract_between("${source}"
    "static const std::vector<Profiler::TimerResult>& DisplayTimingResults"
    "void ProfilingRenderer::RenderFeatureTimers" "profiling_views.h")
extract_between("${source}"
    "void ProfilingRenderer::RenderFeatureTimers"
    "ProfilingRenderer::PerformanceTimingSummary ProfilingRenderer::CaptureFrameTimingSummary"
    "profiling_controls.h")
file(READ "${PROJECT_ROOT}/src/Menu/PerformanceTuningRenderer.cpp" tuning)
extract_between("${source}"
    "static void NormalizeGameFrameTiming" "static int ScaleToUiInt"
    "profiling_normalize.h")
extract_between("${source}"
    "ProfilingRenderer::PerformanceTimingSummary ProfilingRenderer::CapturePerformanceTimingSummary"
    "nlohmann::json ProfilingRenderer::GetFrameTimingDefinitions" "profiling_summary.h")
extract_between("${tuning}" "void RenderMetricCounter"
    "void RenderTopPerformanceCounters" "profiling_counter.h")
extract_between("${tuning}" "void PerformanceTuningRenderer::RenderFeaturePerformanceCounters"
    "void PerformanceTuningRenderer::RenderMeasurementSuite" "profiling_header.h")
file(WRITE "${OUTPUT_DIRECTORY}/feature_profiling_under_test.h" "")
foreach(part IN ITEMS constants validity helpers columns views controls counter normalize summary header)
    file(READ "${OUTPUT_DIRECTORY}/profiling_${part}.h" section)
    file(APPEND "${OUTPUT_DIRECTORY}/feature_profiling_under_test.h" "${section}\n")
endforeach()
