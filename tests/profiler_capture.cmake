add_controller_test(frame_cadence_test FrameCadence tests/frame_cadence_test.cpp)
target_compile_definitions(frame_cadence_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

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
