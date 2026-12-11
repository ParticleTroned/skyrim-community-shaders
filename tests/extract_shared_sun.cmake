file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/State.cpp" source)
extract_between("${source}" "\t\tdata.DirLightDirection = { 0.0f" "\t\tdata.CameraData ="
    "shared_sun_under_test.h")
