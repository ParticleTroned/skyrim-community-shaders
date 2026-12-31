if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Utils/ComIdentity.h" source)
extract_between("${source}" "namespace Util" "" "neural_capability_identity_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/DeviceCapabilities.h" source)
extract_between("${source}" "namespace NeuralRendering" "" "neural_device_capabilities_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/Renderer.cpp" source)
extract_between("${source}" "\t\tdeviceCapabilities_.SetDevice(a_args.device);"
    "\n#ifdef DEVBENCH_BRIDGE_ENABLED\n\t\tApplyCompactLayoutLocked"
    "neural_capability_validation_under_test.h")
