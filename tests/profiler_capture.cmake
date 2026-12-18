add_controller_test(
    profiler_capture_test
    ProfilerCapture
    tests/profiler_capture_test.cpp
)
target_sources(profiler_capture_test PRIVATE src/Profiler.cpp src/RenderTargetStats.cpp)
target_link_libraries(profiler_capture_test PRIVATE spdlog::spdlog nlohmann_json::nlohmann_json)
set(_gpu_pass_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/gpu-pass-test")
set(_gpu_pass_test_headers
    "${_gpu_pass_test_dir}/gpu_pass_under_test.h"
    "${_gpu_pass_test_dir}/terrain_gpu_scope_under_test.h"
    "${_gpu_pass_test_dir}/terrain_cpu_scope_under_test.h"
)
add_custom_command(
    OUTPUT ${_gpu_pass_test_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_gpu_pass_test_dir}" -P "${PROJECT_SOURCE_DIR}/tests/extract_gpu_pass.cmake"
    DEPENDS src/GpuPass.cpp src/Features/TerrainTessellation.cpp tests/extract_gpu_pass.cmake tests/extract_source_region.cmake
    VERBATIM
)
target_sources(profiler_capture_test PRIVATE ${_gpu_pass_test_headers})
# Exercise production instrumentation without importing Tracy's client definitions.
target_include_directories(profiler_capture_test PRIVATE "${_gpu_pass_test_dir}"
    "$<TARGET_PROPERTY:Tracy::TracyClient,INTERFACE_INCLUDE_DIRECTORIES>")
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
target_sources(profiler_recording_test PRIVATE src/Diagnostics/ProfilerRecording.cpp src/Diagnostics/ProfilerJournalWriter.cpp src/Diagnostics/ProfilerReport.cpp src/Diagnostics/ProfilerReportHtml.cpp)

add_controller_test(profiler_journal_writer_test ProfilerJournalWriter tests/profiler_journal_writer_test.cpp)
target_sources(profiler_journal_writer_test PRIVATE src/Diagnostics/ProfilerJournalWriter.cpp src/Diagnostics/ProfilerReport.cpp src/Diagnostics/ProfilerReportHtml.cpp)
target_link_libraries(profiler_journal_writer_test PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(profiler_recording_test PRIVATE nlohmann_json::nlohmann_json)
target_include_directories(profiler_recording_test BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/profiler_stubs")
set_tests_properties(ProfilerRecording PROPERTIES TIMEOUT 15)

add_controller_test(profiler_report_test ProfilerReport tests/profiler_report_test.cpp)
target_sources(profiler_report_test PRIVATE src/Diagnostics/ProfilerReport.cpp src/Diagnostics/ProfilerReportHtml.cpp)
target_link_libraries(profiler_report_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(initial_batches_detail_test InitialBatchesDetail tests/initial_batches_detail_test.cpp)
target_link_libraries(initial_batches_detail_test PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(initial_batches_detail_test PRIVATE NOMINMAX)
set(_initial_batch_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/initial-batch-shader")
add_custom_command(
    OUTPUT "${_initial_batch_shader_dir}/initial_batch_shader_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_initial_batch_shader_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_initial_batch_shader.cmake"
    DEPENDS src/Diagnostics/InitialBatchesShaderRuntime.cpp tests/extract_initial_batch_shader.cmake tests/extract_source_region.cmake
    VERBATIM
)
target_sources(initial_batches_detail_test PRIVATE tests/initial_batch_shader_test.cpp "${_initial_batch_shader_dir}/initial_batch_shader_under_test.h")
target_include_directories(initial_batches_detail_test PRIVATE "${_initial_batch_shader_dir}")

add_controller_test(skylighting_setup_detail_test SkylightingSetupDetail tests/skylighting_setup_detail_test.cpp)
target_link_libraries(skylighting_setup_detail_test PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(skylighting_setup_detail_test PRIVATE NOMINMAX)
set(_skylighting_setup_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/skylighting-setup")
set(_skylighting_setup_header "${_skylighting_setup_dir}/skylighting_setup_property_under_test.h")
set(_skylighting_setup_runtime "${_skylighting_setup_dir}/skylighting_setup_runtime_under_test.h")
add_custom_command(
    OUTPUT "${_skylighting_setup_header}" "${_skylighting_setup_runtime}"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_skylighting_setup_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_skylighting_setup.cmake"
    DEPENDS src/Features/Skylighting.cpp src/Diagnostics/SkylightingSetupDetailRuntime.cpp tests/extract_skylighting_setup.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
target_sources(skylighting_setup_detail_test PRIVATE
    tests/skylighting_setup_geometry_test.cpp tests/skylighting_setup_runtime_test.cpp
    "${_skylighting_setup_header}" "${_skylighting_setup_runtime}")
target_include_directories(skylighting_setup_detail_test PRIVATE "${_skylighting_setup_dir}")

add_controller_test(runtime_detail_test RuntimeDetail tests/runtime_detail_test.cpp)
target_link_libraries(runtime_detail_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(profiler_stack_correlation_test ProfilerStackCorrelation tests/profiler_stack_correlation_test.cpp)
target_link_libraries(profiler_stack_correlation_test PRIVATE nlohmann_json::nlohmann_json)

if(WIN32)
    add_controller_test(profiler_stack_events_test ProfilerStackEvents tests/profiler_stack_events_test.cpp)
    target_link_libraries(profiler_stack_events_test PRIVATE nlohmann_json::nlohmann_json advapi32)
endif()
