include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/State.h" _header)
extract_between("${_header}"
    "/** @brief Whether an annotation consumer is active;"
    "void SetAdapterDescription" "perf_event_api_under_test.h")
extract_between("${_header}"
    "enum PerfConsumer : uint8_t"
    "SkyShader::ContextCache" "perf_event_private_under_test.h")
file(READ "${PROJECT_ROOT}/src/State.cpp" _source)
extract_between("${_source}"
    "namespace\n{\n\tstruct DrawEventScope" "namespace\n{\n\tstatic constexpr std::array<std::string_view, 0>"
    "perf_event_scopes_under_test.h")
extract_between("${_source}"
    "namespace\n{\n\t// Annotation labels are ASCII." "void State::SetAdapterDescription"
    "perf_event_methods_under_test.h")
