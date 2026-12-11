file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/CSEditor/WeatherUtils.cpp" source)
extract_between("${source}" "namespace WeatherUtils::TexturePath" "\nnamespace WeatherUtils\n"
    "weather_texture_path_under_test.h")
