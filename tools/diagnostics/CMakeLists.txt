cmake_minimum_required(VERSION 3.25)
project(ProfilerStackCorrelation LANGUAGES CXX)
find_package(nlohmann_json CONFIG REQUIRED)
get_filename_component(CSX_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_executable(profiler-stack-correlation profiler-stack-correlation.cpp
    "${CSX_ROOT}/src/Diagnostics/ProfilerReport.cpp"
    "${CSX_ROOT}/src/Diagnostics/ProfilerReportHtml.cpp")
target_compile_features(profiler-stack-correlation PRIVATE cxx_std_23)
target_include_directories(profiler-stack-correlation PRIVATE "${CSX_ROOT}/src")
target_compile_options(profiler-stack-correlation PRIVATE /utf-8 /W4 /WX)
target_link_libraries(profiler-stack-correlation PRIVATE nlohmann_json::nlohmann_json advapi32)
