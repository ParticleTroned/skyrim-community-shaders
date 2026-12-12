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
target_sources(profiler_recording_test PRIVATE src/Diagnostics/ProfilerRecording.cpp)
target_link_libraries(profiler_recording_test PRIVATE nlohmann_json::nlohmann_json)
target_include_directories(profiler_recording_test BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/profiler_stubs")
set_tests_properties(ProfilerRecording PROPERTIES TIMEOUT 15)


# Exercise the DevBench-only RenderMap profiler bridge without changing the
# production/non-DevBench profiler test configuration.
add_controller_test(
    profiler_capture_devbench_test
    ProfilerCaptureDevBench
    tests/profiler_capture_test.cpp
)
target_sources(profiler_capture_devbench_test PRIVATE src/Profiler.cpp src/RenderTargetStats.cpp)
target_link_libraries(profiler_capture_devbench_test PRIVATE spdlog::spdlog)
target_include_directories(
    profiler_capture_devbench_test
    BEFORE
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/profiler_stubs"
)
target_compile_definitions(profiler_capture_devbench_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
