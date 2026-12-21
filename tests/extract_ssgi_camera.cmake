include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/ScreenSpaceGI.cpp" _source)
extract_between(
    "${_source}"
    "\t\tfor (int eyeIndex = 0; eyeIndex < (1 + isVR); ++eyeIndex)"
    "\n\t\tdata.TexDim = res;"
    "camera_upload_under_test.h"
)
