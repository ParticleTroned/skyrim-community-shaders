set(_neural_capability_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/neural-device-capabilities")
set(_neural_capability_headers
    "${_neural_capability_dir}/neural_capability_identity_under_test.h"
    "${_neural_capability_dir}/neural_device_capabilities_under_test.h"
    "${_neural_capability_dir}/neural_capability_validation_under_test.h")
add_custom_command(
    OUTPUT ${_neural_capability_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_capability_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_device_capabilities.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/DeviceCapabilities.h
        src/Features/Upscaling/NeuralRendering/Renderer.cpp src/Utils/ComIdentity.h
        tests/extract_neural_device_capabilities.cmake tests/extract_source_region.cmake
    VERBATIM)
add_controller_test(neural_device_capabilities_test NeuralDeviceCapabilities
    tests/neural_device_capabilities_test.cpp)
target_sources(neural_device_capabilities_test PRIVATE ${_neural_capability_headers})
target_include_directories(neural_device_capabilities_test PRIVATE "${_neural_capability_dir}")
