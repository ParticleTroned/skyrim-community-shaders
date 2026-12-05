set(_perf_event_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/perf-events")
set(_perf_event_headers)
foreach(_part api private scopes methods)
    list(APPEND _perf_event_headers "${_perf_event_dir}/perf_event_${_part}_under_test.h")
endforeach()
add_custom_command(
    OUTPUT ${_perf_event_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_perf_event_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_perf_events.cmake"
    DEPENDS src/State.cpp src/State.h tests/extract_perf_events.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(perf_events_test PerfEvents tests/perf_events_test.cpp)
target_sources(perf_events_test PRIVATE ${_perf_event_headers})
target_include_directories(perf_events_test PRIVATE "${_perf_event_dir}")
