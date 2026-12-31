cmake_minimum_required(VERSION 3.20)
project(NRColorTests LANGUAGES CXX)
enable_testing()
add_executable(nr_streamline_constants_test streamline_constants_test.cpp)
target_compile_features(nr_streamline_constants_test PRIVATE cxx_std_20)
target_include_directories(nr_streamline_constants_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../../src"
    "${CMAKE_CURRENT_LIST_DIR}/../../extern/Streamline-DX12/include")
add_test(NAME NRStreamlineConstants COMMAND nr_streamline_constants_test)
add_executable(nr_color_measurement_batch_test measurement_batch_test.cpp)
target_compile_features(nr_color_measurement_batch_test PRIVATE cxx_std_20)
target_include_directories(nr_color_measurement_batch_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
add_test(NAME NRColorMeasurementBatches COMMAND nr_color_measurement_batch_test)
add_executable(nr_color_policy_test policy_test.cpp)
target_compile_features(nr_color_policy_test PRIVATE cxx_std_20)
target_include_directories(nr_color_policy_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
add_test(NAME NRColorPolicy COMMAND nr_color_policy_test)
add_executable(nr_color_reference_test reference_policy_test.cpp)
target_compile_features(nr_color_reference_test PRIVATE cxx_std_20)
target_compile_definitions(nr_color_reference_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
target_include_directories(nr_color_reference_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
add_test(NAME NRColorReference COMMAND nr_color_reference_test)
add_executable(nr_exposure_policy_test exposure_policy_test.cpp)
target_compile_features(nr_exposure_policy_test PRIVATE cxx_std_20)
target_include_directories(nr_exposure_policy_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
add_test(NAME NRExposurePolicy COMMAND nr_exposure_policy_test)
add_executable(nr_exposure_lifecycle_test exposure_lifecycle_test.cpp)
target_compile_features(nr_exposure_lifecycle_test PRIVATE cxx_std_20)
target_include_directories(nr_exposure_lifecycle_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
add_test(NAME NRExposureLifecycle COMMAND nr_exposure_lifecycle_test)
add_executable(nr_adversarial_policy_test adversarial_policy_test.cpp)
target_compile_features(nr_adversarial_policy_test PRIVATE cxx_std_20)
target_include_directories(nr_adversarial_policy_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
add_test(NAME NRColorAdversarialPolicy COMMAND nr_adversarial_policy_test)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME NRExecutionEvidenceJoin
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/transaction_evidence_test.py")
    add_test(NAME NRHmdCaptureWorkflow
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_hmd_capture.py")
    add_test(NAME NRHmdImageAssessment
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_hmd_assess.py")
    add_test(NAME NRColorFeatureRegistration
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/feature_registration_test.py" "${CMAKE_COMMAND}")
    add_test(NAME NRColorAdversarialAssessment
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/adversarial_assessment_test.py")
    add_test(NAME NRColorRunnerWorkflow
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/runner_test.py")
    add_test(NAME NRColorAssetVerifierFixtures
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/asset_verifier_test.py")
    add_test(NAME NRColorSourceContracts
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/source_contract_test.py")
    add_test(NAME NRColorAssessmentContracts
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/assessment_test.py")
    add_test(NAME NRColorAssetInventory
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/nr-color/verify_assets.py")
endif()
if(WIN32)
    find_package(nlohmann_json CONFIG REQUIRED)
    get_filename_component(PROJECT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    set(OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    include("${CMAKE_CURRENT_LIST_DIR}/extract_settings.cmake")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${PROJECT_ROOT}/src/Features/NeuralRenderingFeature.cpp"
        "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/ColorPipeline.cpp")
    add_executable(nr_color_settings_test settings_test.cpp)
    target_compile_features(nr_color_settings_test PRIVATE cxx_std_20)
    target_compile_definitions(nr_color_settings_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN DEVBENCH_BRIDGE_ENABLED)
    target_include_directories(nr_color_settings_test PRIVATE "${PROJECT_ROOT}/src" "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(nr_color_settings_test PRIVATE nlohmann_json::nlohmann_json)
    add_test(NAME NRColorSettings COMMAND nr_color_settings_test)
	add_executable(nr_exposure_evidence_test exposure_evidence_test.cpp)
	target_compile_features(nr_exposure_evidence_test PRIVATE cxx_std_20)
	target_compile_definitions(nr_exposure_evidence_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
	target_include_directories(nr_exposure_evidence_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
	add_test(NAME NRExposureEvidence COMMAND nr_exposure_evidence_test)
	add_executable(nr_framebuffer_gpu_test framebuffer_gpu_test.cpp)
	include("${CMAKE_CURRENT_LIST_DIR}/../extract_d3d_resource_naming.cmake")
	include("${CMAKE_CURRENT_LIST_DIR}/../extract_neural_prepared_selection.cmake")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
		"${PROJECT_ROOT}/src/Utils/D3D.cpp"
		"${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/HostPasses.cpp"
		"${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/CharacterRendering.cpp")
	target_compile_features(nr_framebuffer_gpu_test PRIVATE cxx_std_20)
	target_compile_definitions(nr_framebuffer_gpu_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
	target_include_directories(nr_framebuffer_gpu_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src" "${CMAKE_CURRENT_BINARY_DIR}")
	target_link_libraries(nr_framebuffer_gpu_test PRIVATE d3d11 d3dcompiler)
	add_test(NAME NRFramebufferWARP COMMAND nr_framebuffer_gpu_test
		"${CMAKE_CURRENT_LIST_DIR}/../../features/Upscaling/Shaders/Upscaling/ClearHMDMaskCS.hlsl"
		"${CMAKE_CURRENT_LIST_DIR}/../../package/Shaders")
	set_tests_properties(NRFramebufferWARP PROPERTIES TIMEOUT 0)
    foreach(_test IN ITEMS shader_gpu exposure_shader_gpu)
        add_executable(nr_color_${_test}_test ${_test}_test.cpp)
        target_compile_features(nr_color_${_test}_test PRIVATE cxx_std_20)
        target_compile_definitions(nr_color_${_test}_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_include_directories(nr_color_${_test}_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../src")
        target_link_libraries(nr_color_${_test}_test PRIVATE d3d11 d3dcompiler)
        if(_test STREQUAL "shader_gpu")
            # Compile the production pipeline with only game shader loading and profiling substituted.
            file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/ColorPipeline.cpp" _pipeline)
            string(REPLACE "#include \"GpuPass.h\"" "#include \"pipeline_test_support.h\"" _pipeline "${_pipeline}")
            string(REPLACE "#include \"Utils/D3D.h\"" "" _pipeline "${_pipeline}")
            file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/color_pipeline_under_test.cpp" "${_pipeline}")
            target_sources(nr_color_${_test}_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/color_pipeline_under_test.cpp")
            target_include_directories(nr_color_${_test}_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_LIST_DIR}"
                "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering")
            target_link_libraries(nr_color_${_test}_test PRIVATE dxgi)
            set(_name NRColorShadersWARP)
        else()
            set(_name NRColorExposureWARP)
        endif()
        add_test(NAME ${_name} COMMAND nr_color_${_test}_test
            "${CMAKE_CURRENT_LIST_DIR}/../../features/Neural Rendering/Shaders/Upscaling/NeuralRendering")
        set_tests_properties(${_name} PROPERTIES TIMEOUT 0)
    endforeach()
endif()

# Exposure experiments are available only in bridge builds.
target_compile_definitions(nr_exposure_policy_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
