add_controller_test(
    profiler_capture_test
    ProfilerCapture
    tests/profiler_capture_test.cpp
)
target_sources(profiler_capture_test PRIVATE src/Profiler.cpp src/RenderTargetStats.cpp)
target_link_libraries(profiler_capture_test PRIVATE spdlog::spdlog)
target_include_directories(
    profiler_capture_test
    BEFORE
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/profiler_stubs"
)

add_controller_test(flat_frame_timing_test FlatFrameTiming tests/flat_frame_timing_test.cpp)
target_sources(flat_frame_timing_test PRIVATE src/Profiler.cpp src/RenderTargetStats.cpp)
target_link_libraries(flat_frame_timing_test PRIVATE spdlog::spdlog)
target_include_directories(
    flat_frame_timing_test
    BEFORE
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/profiler_stubs"
)

add_controller_test(profiler_recording_test ProfilerRecording tests/profiler_recording_test.cpp)
add_controller_test(grass_upload_detail_test GrassUploadDetail tests/grass_upload_detail_test.cpp)
target_link_libraries(grass_upload_detail_test PRIVATE nlohmann_json::nlohmann_json)
add_controller_test(profiler_recording_intent_test ProfilerRecordingIntent tests/profiler_recording_intent_test.cpp)
target_sources(profiler_recording_test PRIVATE src/Diagnostics/ProfilerRecording.cpp src/Diagnostics/ProfilerReport.cpp src/Diagnostics/ProfilerReportHtml.cpp)
target_link_libraries(profiler_recording_test PRIVATE nlohmann_json::nlohmann_json)
target_include_directories(profiler_recording_test BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/profiler_stubs")
set_tests_properties(ProfilerRecording PROPERTIES TIMEOUT 15)

add_controller_test(profiler_report_test ProfilerReport tests/profiler_report_test.cpp)
target_sources(profiler_report_test PRIVATE src/Diagnostics/ProfilerReport.cpp src/Diagnostics/ProfilerReportHtml.cpp)
target_link_libraries(profiler_report_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(initial_batches_detail_test InitialBatchesDetail tests/initial_batches_detail_test.cpp)
target_link_libraries(initial_batches_detail_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(runtime_detail_test RuntimeDetail tests/runtime_detail_test.cpp)
target_link_libraries(runtime_detail_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(profiler_stack_correlation_test ProfilerStackCorrelation tests/profiler_stack_correlation_test.cpp)
target_link_libraries(profiler_stack_correlation_test PRIVATE nlohmann_json::nlohmann_json)

if(WIN32)
    add_controller_test(profiler_stack_events_test ProfilerStackEvents tests/profiler_stack_events_test.cpp)
    target_link_libraries(profiler_stack_events_test PRIVATE nlohmann_json::nlohmann_json advapi32)
endif()
