if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Hooks.cpp" _source)
extract_between(
    "${_source}" "\tstruct BSShaderAccumulator_FinishAccumulatingVRUI"
    "\n\tstruct BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights"
    "vr_menu_background_clear_under_test.h"
)
extract_between(
    "${_source}" "\t\tif (globals::game::isVR) {\n\t\t\tstl::write_vfunc<0x2A, BSShaderAccumulator_FinishAccumulatingVRUI>"
    "\n#ifdef DEVBENCH_BRIDGE_ENABLED" "vr_menu_background_clear_install.h"
)
