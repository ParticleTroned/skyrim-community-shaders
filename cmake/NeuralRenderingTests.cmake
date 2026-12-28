add_controller_test(neural_combat_pause_test NeuralCombatPause tests/neural_combat_pause_test.cpp)
set(_neural_combat_pause_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/neural-combat-pause")
add_custom_command(
    OUTPUT "${_neural_combat_pause_dir}/neural_combat_pause_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_combat_pause_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_combat_pause.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/HostRouting.cpp tests/extract_neural_combat_pause.cmake
        tests/extract_source_region.cmake
    VERBATIM)
target_sources(neural_combat_pause_test PRIVATE "${_neural_combat_pause_dir}/neural_combat_pause_under_test.h")
target_include_directories(neural_combat_pause_test PRIVATE "${_neural_combat_pause_dir}")

add_controller_test(nr_model_resolution_policy_test NRModelResolutionPolicy tests/nr_model_resolution_policy_test.cpp)
add_controller_test(neural_face_detail_test NeuralFaceDetail tests/neural_face_detail_test.cpp)
set(_face_detail_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/neural-face-detail")
set(_face_detail_headers)
foreach(_part IN ITEMS camera observation state bound units_constants units)
    list(APPEND _face_detail_headers "${_face_detail_dir}/face_detail_${_part}_under_test.h")
endforeach()
add_custom_command(
    OUTPUT ${_face_detail_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_face_detail_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_face_detail.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/CharacterRendering.cpp
        src/Features/Upscaling/NeuralRendering/CharacterRendering.h src/Utils/Game.h
        tests/extract_neural_face_detail.cmake tests/extract_source_region.cmake
    VERBATIM)
target_sources(neural_face_detail_test PRIVATE ${_face_detail_headers})
target_include_directories(neural_face_detail_test PRIVATE "${_face_detail_dir}")
add_controller_test(nr_peripheral_compression_policy_test NRPeripheralCompressionPolicy tests/nr_peripheral_compression_policy_test.cpp)
add_controller_test(nr_peripheral_compression_policy_bridge_test NRPeripheralCompressionPolicyBridge tests/nr_peripheral_compression_policy_test.cpp)
target_compile_definitions(nr_peripheral_compression_policy_bridge_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
target_link_libraries(nr_peripheral_compression_policy_bridge_test PRIVATE nlohmann_json::nlohmann_json)
foreach(_bridge IN ITEMS on off)
    add_controller_test(nr_guided_reconstruction_${_bridge}_test NRGuidedReconstruction_${_bridge}
        tests/nr_guided_reconstruction_policy_test.cpp)
    target_link_libraries(nr_guided_reconstruction_${_bridge}_test PRIVATE nlohmann_json::nlohmann_json)
endforeach()
target_compile_definitions(nr_guided_reconstruction_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_controller_test(nr_packed_crop_policy_test NRPackedCropPolicy tests/nr_packed_crop_policy_test.cpp)
add_controller_test(nr_packed_crop_policy_production_test NRPackedCropPolicyProduction tests/nr_packed_crop_policy_test.cpp)
target_compile_definitions(nr_packed_crop_policy_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
target_link_libraries(nr_packed_crop_policy_test PRIVATE nlohmann_json::nlohmann_json)
add_controller_test(character_tile_crop_policy_test CharacterTileCropPolicy tests/character_tile_crop_policy_test.cpp)
set(_nr_accounting_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/nr-model-resolution")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
    "-DOUTPUT_DIRECTORY=${_nr_accounting_directory}" -P
    "${PROJECT_SOURCE_DIR}/tests/extract_nr_model_resolution_accounting.cmake"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/NeuralRendering/Renderer.cpp"
    "${PROJECT_SOURCE_DIR}/tests/extract_nr_model_resolution_accounting.cmake")
set(_nr_model_targets nr_model_resolution_shader_test nr_model_resolution_shader_bridge_test)
set(_nr_model_tests NRModelResolutionShadersWARP NRModelResolutionShadersWARPBridge)
foreach(_target _test IN ZIP_LISTS _nr_model_targets _nr_model_tests)
    add_d3d_shader_test(${_target} ${_test} tests/nr_model_resolution_shader_test.cpp)
    target_sources(${_target} PRIVATE src/Features/Upscaling/NeuralRendering/ModelResolution.cpp)
    add_dependencies(${_target} vr_depth_encode_test_headers)
    target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(${_target} PRIVATE nlohmann_json::nlohmann_json Microsoft::DirectXTex)
    target_include_directories(${_target} SYSTEM PRIVATE
        "$<TARGET_PROPERTY:Tracy::TracyClient,INTERFACE_INCLUDE_DIRECTORIES>")
    target_include_directories(${_target} PRIVATE "${_nr_accounting_directory}" "${_depth_encode_test_dir}")
endforeach()
target_compile_definitions(nr_model_resolution_shader_bridge_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_test(NAME NRReconstructionBridgeGate COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/nr_reconstruction_bridge_gate_test.py" --compiler "${CMAKE_CXX_COMPILER}")
set_tests_properties(NRReconstructionBridgeGate PROPERTIES LABELS "ControllerTests" TIMEOUT 30)
# WARP also compiles every permutation; the bridge adds diagnostic shader cases.
set_tests_properties(${_nr_model_tests} PROPERTIES TIMEOUT 300)
set(_neural_failure_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_failure_diagnostics")
set(_neural_failure_headers
    "${_neural_failure_dir}/neural_failure_diagnostics_under_test.h"
    "${_neural_failure_dir}/neural_failure_quarantine_under_test.h"
    "${_neural_failure_dir}/neural_failure_resource_key_under_test.h"
    "${_neural_failure_dir}/neural_failure_stage_under_test.h"
    "${_neural_failure_dir}/neural_failure_capture_under_test.h"
    "${_neural_failure_dir}/neural_memory_lifecycle_under_test.h"
    "${_neural_failure_dir}/neural_reconstruction_finish_under_test.h"
    "${_neural_failure_dir}/neural_stall_service_under_test.h")
add_custom_command(
    OUTPUT ${_neural_failure_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_failure_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_failure_diagnostics.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/Renderer.cpp
        src/Features/Upscaling/NeuralRendering/Renderer.h
        tests/extract_neural_failure_diagnostics.cmake tests/extract_source_region.cmake
    VERBATIM)
foreach(_bridge IN ITEMS on off)
    add_controller_test(neural_failure_diagnostics_${_bridge}_test NeuralFailureDiagnostics_${_bridge}
        tests/neural_failure_diagnostics_test.cpp)
    target_sources(neural_failure_diagnostics_${_bridge}_test PRIVATE ${_neural_failure_headers})
    target_include_directories(neural_failure_diagnostics_${_bridge}_test PRIVATE "${_neural_failure_dir}")
    target_compile_definitions(neural_failure_diagnostics_${_bridge}_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(neural_failure_diagnostics_${_bridge}_test PRIVATE spdlog::spdlog)
endforeach()
target_compile_definitions(neural_failure_diagnostics_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

add_controller_test(neural_stall_recovery_policy_test NeuralStallRecoveryPolicy tests/neural_stall_recovery_policy_test.cpp)
add_controller_test(neural_memory_recovery_test NeuralMemoryRecovery tests/neural_memory_recovery_test.cpp)
add_controller_test(neural_native_memory_test NeuralNativeMemory tests/neural_native_memory_test.cpp)
include(tests/neural_device_capabilities.cmake)
add_test(NAME NeuralNativeStartupContract COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_native_startup_contract_test.py")
set_tests_properties(NeuralNativeStartupContract PROPERTIES LABELS "ControllerTests" TIMEOUT 30)
set(_neural_memory_publication_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_memory_publication")
add_custom_command(
    OUTPUT "${_neural_memory_publication_dir}/neural_memory_publication_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_memory_publication_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_memory_publication.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/Renderer.cpp
        tests/extract_neural_memory_publication.cmake tests/extract_source_region.cmake
    VERBATIM)
target_sources(neural_memory_recovery_test PRIVATE
    "${_neural_memory_publication_dir}/neural_memory_publication_under_test.h")
target_include_directories(neural_memory_recovery_test PRIVATE "${_neural_memory_publication_dir}")
add_controller_test(neural_memory_retirement_test NeuralMemoryRetirement tests/neural_memory_retirement_test.cpp)
set(_neural_runtime_retirement_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_runtime_retirement")
add_custom_command(
    OUTPUT "${_neural_runtime_retirement_dir}/neural_runtime_retirement_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_runtime_retirement_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_runtime_retirement.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/Runtime.cpp
        tests/extract_neural_runtime_retirement.cmake tests/extract_source_region.cmake
    VERBATIM)
add_controller_test(neural_runtime_retirement_test NeuralRuntimeRetirement
    tests/neural_runtime_retirement_test.cpp)
target_sources(neural_runtime_retirement_test PRIVATE
    "${_neural_runtime_retirement_dir}/neural_runtime_retirement_under_test.h")
target_include_directories(neural_runtime_retirement_test PRIVATE "${_neural_runtime_retirement_dir}")
add_test(NAME NeuralMemoryRecoveryContract COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_memory_recovery_contract_test.py")
set_tests_properties(NeuralMemoryRecoveryContract PROPERTIES LABELS "ControllerTests" TIMEOUT 30)

include(NeuralRenderingCaptureTests)
foreach(_bridge IN ITEMS on off)
    add_controller_test(neural_production_policy_${_bridge}_test NeuralProductionPolicy_${_bridge}
        tests/neural_production_policy_test.cpp)
    target_link_libraries(neural_production_policy_${_bridge}_test PRIVATE nlohmann_json::nlohmann_json)
endforeach()
target_compile_definitions(neural_production_policy_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
foreach(_test IN ITEMS neural_compact_layout neural_execution_plan)
    add_controller_test(${_test}_test ${_test} tests/${_test}_test.cpp)
    target_compile_definitions(${_test}_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
    target_link_libraries(${_test}_test PRIVATE nlohmann_json::nlohmann_json)
endforeach()
csx_add_neural_rendering_capture_tests("${PROJECT_SOURCE_DIR}" add_controller_test)

foreach(_bridge IN ITEMS on off)
    add_controller_test(neural_source_transport_${_bridge}_test NeuralSourceTransport_${_bridge} tests/neural_source_transport_test.cpp)
    target_compile_definitions(neural_source_transport_${_bridge}_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(neural_source_transport_${_bridge}_test PRIVATE nlohmann_json::nlohmann_json)
endforeach()
target_compile_definitions(neural_source_transport_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

set(_neural_renderer_ownership_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_renderer_ownership")
add_custom_command(
    OUTPUT "${_neural_renderer_ownership_dir}/neural_renderer_ownership_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_renderer_ownership_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_renderer_ownership.cmake"
    DEPENDS src/Features/Upscaling/VRRenderScaleDevBenchBridge.cpp tests/extract_neural_renderer_ownership.cmake
    VERBATIM)
add_controller_test(neural_renderer_ownership_test NeuralRendererOwnership tests/neural_renderer_ownership_test.cpp)
target_sources(neural_renderer_ownership_test PRIVATE "${_neural_renderer_ownership_dir}/neural_renderer_ownership_under_test.h")
target_include_directories(neural_renderer_ownership_test PRIVATE "${_neural_renderer_ownership_dir}")
target_include_directories(neural_renderer_ownership_test SYSTEM PRIVATE
    "$<TARGET_PROPERTY:CommonLibSSE::CommonLibSSE,INTERFACE_INCLUDE_DIRECTORIES>")
target_compile_definitions(neural_renderer_ownership_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(neural_renderer_ownership_test PRIVATE nlohmann_json::nlohmann_json spdlog::spdlog)
set_tests_properties(NeuralRendererOwnership PROPERTIES TIMEOUT 10)

set(_neural_resource_key_test_dir
    "${CMAKE_CURRENT_BINARY_DIR}/neural_resource_key_test"
)
add_custom_command(
    OUTPUT
        "${_neural_resource_key_test_dir}/neural_resource_key_under_test.h"
        "${_neural_resource_key_test_dir}/neural_resource_key_types.h"
        "${_neural_resource_key_test_dir}/upscaling_history_fields.h"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_resource_key_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_resource_key.cmake"
    DEPENDS
        src/Features/Upscaling.h
        src/Features/Upscaling.cpp
        src/Features/Upscaling/Detail/Foveation.h
        src/Features/Upscaling/Detail/ResourceKey.h
        src/Features/Upscaling/FoveationHost.cpp
        src/Features/Upscaling/NeuralRendering/HostConfiguration.cpp
        src/Features/Upscaling/PeripheryTAA.cpp
        src/Features/Upscaling/ResourceChecks.cpp
        src/Features/Upscaling/VRRenderScalePolicy.cpp
        src/Features/Upscaling/VRRenderScaleTypes.h
        src/Features/Upscaling/VRRenderScaleProfiles.h
        src/Features/Upscaling/VRRenderScaleResourceTypes.h
        tests/extract_neural_resource_key.cmake
    VERBATIM
)
add_controller_test(neural_resource_key_test NeuralResourceKey tests/neural_resource_key_test.cpp)
target_sources(
    neural_resource_key_test
    PRIVATE
        "${_neural_resource_key_test_dir}/neural_resource_key_under_test.h"
        "${_neural_resource_key_test_dir}/neural_resource_key_types.h"
        "${_neural_resource_key_test_dir}/upscaling_history_fields.h"
)
target_include_directories(
    neural_resource_key_test
    PRIVATE "${_neural_resource_key_test_dir}"
)

foreach(_policy IN ITEMS
    neural_rendering_pipeline character_region character_actor
    character_mask_work world_load_transition)
    add_controller_test(
        ${_policy}_policy_test ${_policy}_policy
        tests/${_policy}_policy_test.cpp
    )
endforeach()

foreach(_test IN ITEMS character_focus character_crop character_settings geometry_bounds
    compute_subrect roi_descriptor native_evaluation_layout frame_telemetry_ring dlss_viewport_crop foveated_region_plan)
    add_controller_test(${_test}_test ${_test} tests/${_test}_test.cpp)
endforeach()
target_link_libraries(character_settings_test PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(character_settings_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

set(_character_material_test_dir "${CMAKE_CURRENT_BINARY_DIR}/character_material_test")
add_custom_command(
    OUTPUT "${_character_material_test_dir}/character_material_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_character_material_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_character_material.cmake"
    DEPENDS src/Utils/CharacterCategoryAuthoring.cpp tests/extract_character_material.cmake
    VERBATIM
)
add_controller_test(character_material_test character_material tests/character_material_test.cpp)
target_sources(character_material_test PRIVATE "${_character_material_test_dir}/character_material_under_test.h")
target_include_directories(character_material_test PRIVATE "${_character_material_test_dir}")

add_controller_test(neural_current_context_test NeuralCurrentContext tests/neural_current_context_test.cpp)
target_compile_definitions(neural_current_context_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_test(NAME NeuralCurrentContextBridgeGate COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_current_context_bridge_gate_test.py" --compiler "${CMAKE_CXX_COMPILER}")
set_tests_properties(NeuralCurrentContextBridgeGate PROPERTIES LABELS "ControllerTests" TIMEOUT 30)
add_test(NAME NeuralCurrentContextContract COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_current_context_contract_test.py")
set_tests_properties(NeuralCurrentContextContract PROPERTIES LABELS "ControllerTests" TIMEOUT 30)

set(_neural_compute_guard_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_compute_guard_test")
add_custom_command(
    OUTPUT "${_neural_compute_guard_test_dir}/d3d_resource_naming.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_compute_guard_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_d3d_resource_naming.cmake"
    DEPENDS src/Utils/D3D.cpp tests/extract_d3d_resource_naming.cmake
    VERBATIM
)
add_controller_test(neural_compute_state_guard_test NeuralComputeStateGuard
    tests/neural_compute_state_guard_test.cpp)
target_sources(neural_compute_state_guard_test PRIVATE
    "${_neural_compute_guard_test_dir}/d3d_resource_naming.h")
target_include_directories(neural_compute_state_guard_test PRIVATE "${_neural_compute_guard_test_dir}")
target_compile_definitions(neural_compute_state_guard_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(neural_compute_state_guard_test PRIVATE d3d11 d3dcompiler)
set_tests_properties(NeuralComputeStateGuard PROPERTIES TIMEOUT 30)

set(_foveated_geometry_test_dir
    "${CMAKE_CURRENT_BINARY_DIR}/foveated_geometry_test"
)
add_custom_command(
    OUTPUT "${_foveated_geometry_test_dir}/foveated_mask_geometry_under_test.h"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_foveated_geometry_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_foveated_mask_geometry.cmake"
    DEPENDS
        src/Features/Upscaling/Detail/Foveation.h
        src/Features/Upscaling/FoveationHost.cpp
        src/Features/Upscaling/NeuralRendering/HostRouting.cpp
        tests/extract_foveated_mask_geometry.cmake
    VERBATIM
)
add_controller_test(foveated_mask_geometry_test FoveatedMaskGeometry tests/foveated_mask_geometry_test.cpp)
target_sources(
    foveated_mask_geometry_test
    PRIVATE "${_foveated_geometry_test_dir}/foveated_mask_geometry_under_test.h"
)
target_include_directories(
    foveated_mask_geometry_test
    PRIVATE "${_foveated_geometry_test_dir}"
)
set(_neural_full_resolution_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_full_resolution_test")
add_custom_command(
    OUTPUT "${_neural_full_resolution_test_dir}/neural_full_resolution_preparation_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_full_resolution_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_full_resolution_preparation.cmake"
    DEPENDS src/Features/Upscaling.cpp src/Features/Upscaling/NeuralRendering/HostConfiguration.cpp src/Features/Upscaling/NeuralRendering/HostPasses.cpp src/Features/Upscaling/NeuralRendering/HostRouting.cpp tests/extract_neural_full_resolution_preparation.cmake
    VERBATIM
)
add_controller_test(neural_full_resolution_preparation_test NeuralFullResolutionPreparation
    tests/neural_full_resolution_preparation_test.cpp)
target_sources(neural_full_resolution_preparation_test PRIVATE
    "${_neural_full_resolution_test_dir}/neural_full_resolution_preparation_under_test.h")
target_include_directories(neural_full_resolution_preparation_test PRIVATE "${_neural_full_resolution_test_dir}")

add_controller_test(neural_main_depth_presentation_test NeuralMainDepthPresentation
    tests/neural_main_depth_presentation_test.cpp)
set(_neural_presentation_hook_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_presentation_hook_test")
add_custom_command(
    OUTPUT "${_neural_presentation_hook_test_dir}/neural_presentation_hook_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_presentation_hook_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_presentation_hook.cmake"
    DEPENDS src/Features/Upscaling.cpp tests/extract_neural_presentation_hook.cmake
    VERBATIM
)
add_controller_test(neural_presentation_hook_test NeuralPresentationHook tests/neural_presentation_hook_test.cpp)
target_sources(neural_presentation_hook_test PRIVATE
    "${_neural_presentation_hook_test_dir}/neural_presentation_hook_under_test.h")
target_include_directories(neural_presentation_hook_test PRIVATE "${_neural_presentation_hook_test_dir}")
add_test(NAME NeuralMainDepthPresentationContract COMMAND "${CMAKE_COMMAND}"
    "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
    "${PROJECT_SOURCE_DIR}/tests/neural_main_depth_presentation_contract_test.cmake")
set_tests_properties(NeuralMainDepthPresentationContract PROPERTIES LABELS "ControllerTests")

foreach(_test IN ITEMS character_mask character_mask_bounds)
    add_executable(${_test}_gpu_test EXCLUDE_FROM_ALL tests/${_test}_gpu_test.cpp)
    target_compile_features(${_test}_gpu_test PRIVATE cxx_std_23)
    target_include_directories(${_test}_gpu_test PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(${_test}_gpu_test PRIVATE d3d11 d3d12 d3dcompiler)
    add_test(NAME ${_test}_shaders COMMAND ${_test}_gpu_test "${PROJECT_SOURCE_DIR}/package/Shaders")
    set_tests_properties(${_test}_shaders PROPERTIES LABELS "ControllerTests" TIMEOUT 60)
endforeach()
add_dependencies(character_mask_gpu_test d3d_shader_test_headers)
target_include_directories(character_mask_gpu_test PRIVATE "${_d3d_shader_test_dir}")

foreach(_contract IN ITEMS neural_rendering_devbench neural_rendering_submit_pair neural_single_roi)
    add_test(NAME ${_contract}_contract COMMAND "${CMAKE_COMMAND}"
        "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
        "${PROJECT_SOURCE_DIR}/tests/${_contract}_contract_test.cmake")
    set_tests_properties(${_contract}_contract PROPERTIES LABELS "ControllerTests")
endforeach()

set(_neural_reduced_selection_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_reduced_selection_test")
add_custom_command(
    OUTPUT "${_neural_reduced_selection_test_dir}/neural_reduced_selection_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_reduced_selection_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_reduced_selection.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/HostPasses.cpp tests/extract_neural_reduced_selection.cmake
    VERBATIM
)
add_controller_test(neural_reduced_selection_test NeuralReducedSelection
    tests/neural_reduced_selection_test.cpp)
target_sources(neural_reduced_selection_test PRIVATE
    "${_neural_reduced_selection_test_dir}/neural_reduced_selection_under_test.h")
target_include_directories(neural_reduced_selection_test PRIVATE "${_neural_reduced_selection_test_dir}")

set(_neural_full_resolution_fov_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_full_resolution_fov_test")
add_custom_command(
    OUTPUT "${_neural_full_resolution_fov_test_dir}/neural_full_resolution_fov_under_test.h"
        "${_neural_full_resolution_fov_test_dir}/neural_full_resolution_fov_types.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_full_resolution_fov_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_full_resolution_fov.cmake"
    DEPENDS src/Features/Upscaling/Detail/Foveation.h src/Features/Upscaling/Foveation/Calibration.cpp src/Features/Upscaling/FoveationHost.cpp src/Features/Upscaling/FoveatedVendorDispatch.cpp src/Features/Upscaling/NeuralRendering/HostConfiguration.cpp src/Features/Upscaling/NeuralRendering/HostPasses.cpp src/Features/Upscaling.h tests/extract_neural_full_resolution_fov.cmake
    VERBATIM
)
add_controller_test(neural_full_resolution_fov_test NeuralFullResolutionFov
    tests/neural_full_resolution_fov_test.cpp)
target_sources(neural_full_resolution_fov_test PRIVATE
    "${_neural_full_resolution_fov_test_dir}/neural_full_resolution_fov_under_test.h"
    "${_neural_full_resolution_fov_test_dir}/neural_full_resolution_fov_types.h")
target_include_directories(neural_full_resolution_fov_test PRIVATE "${_neural_full_resolution_fov_test_dir}")

set(_neural_color_route_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_color_route_test")
add_custom_command(
    OUTPUT "${_neural_color_route_test_dir}/neural_color_route_latch_state.h"
        "${_neural_color_route_test_dir}/neural_color_route_latch_pipeline.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_color_route_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_color_route_latch.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/HostPasses.cpp src/Features/Upscaling/NeuralRendering/Renderer.cpp
        src/Features/Upscaling/NeuralRendering/ColorPipeline.cpp tests/extract_neural_color_route_latch.cmake
    VERBATIM
)
foreach(_suffix IN ITEMS "" "_bridge")
    add_controller_test(neural_color_route_latch${_suffix}_test NeuralColorRouteLatch${_suffix} tests/neural_color_route_latch_test.cpp)
    target_sources(neural_color_route_latch${_suffix}_test PRIVATE
        "${_neural_color_route_test_dir}/neural_color_route_latch_state.h"
        "${_neural_color_route_test_dir}/neural_color_route_latch_pipeline.h")
    target_include_directories(neural_color_route_latch${_suffix}_test PRIVATE "${_neural_color_route_test_dir}")
    target_link_libraries(neural_color_route_latch${_suffix}_test PRIVATE nlohmann_json::nlohmann_json)
    target_compile_definitions(neural_color_route_latch${_suffix}_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endforeach()
target_compile_definitions(neural_color_route_latch_bridge_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

add_controller_test(neural_execution_evidence_test NeuralExecutionEvidence tests/neural_execution_evidence_test.cpp)
target_compile_definitions(neural_execution_evidence_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_controller_test(neural_lifetime_diagnostics_test NeuralLifetimeDiagnostics tests/neural_lifetime_diagnostics_test.cpp)
target_link_libraries(neural_lifetime_diagnostics_test PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(neural_lifetime_diagnostics_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_test(NAME NeuralLifetimeBridgeGate COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_lifetime_bridge_gate_test.py" --compiler "${CMAKE_CXX_COMPILER}")
set_tests_properties(NeuralLifetimeBridgeGate PROPERTIES LABELS "ControllerTests" TIMEOUT 30)
set(_neural_execution_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_execution_test")
add_custom_command(
    OUTPUT "${_neural_execution_test_dir}/neural_execution_wait_scope.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_execution_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_execution_wait.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/D3D12Interop.cpp tests/extract_neural_execution_wait.cmake
    VERBATIM
)
target_sources(neural_execution_evidence_test PRIVATE "${_neural_execution_test_dir}/neural_execution_wait_scope.h")
target_include_directories(neural_execution_evidence_test PRIVATE "${_neural_execution_test_dir}")

add_controller_test(neural_character_evidence_test NeuralCharacterEvidence tests/neural_character_evidence_test.cpp)
target_link_libraries(neural_character_evidence_test PRIVATE nlohmann_json::nlohmann_json)

set(_neural_selection_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_selection_test")
set(_neural_selection_headers
    "${_neural_selection_test_dir}/neural_source_types_under_test.h"
    "${_neural_selection_test_dir}/neural_source_capture_under_test.h"
    "${_neural_selection_test_dir}/neural_source_admission_under_test.h"
    "${_neural_selection_test_dir}/neural_source_support_under_test.h"
    "${_neural_selection_test_dir}/neural_empty_preflight_under_test.h"
    "${_neural_selection_test_dir}/neural_full_compute_subrect_under_test.h"
    "${_neural_selection_test_dir}/neural_prepared_slot_under_test.h"
    "${_neural_selection_test_dir}/neural_empty_proof_under_test.h"
    "${_neural_selection_test_dir}/neural_disposition_under_test.h"
    "${_neural_selection_test_dir}/neural_eye_mask_under_test.h"
    "${_neural_selection_test_dir}/neural_empty_dispatch_under_test.h"
    "${_neural_selection_test_dir}/neural_stereo_output_targets_under_test.h"
    "${_neural_selection_test_dir}/neural_finalized_dispatch_under_test.h"
    "${_neural_selection_test_dir}/neural_final_ldr_plan_under_test.h"
    "${_neural_selection_test_dir}/neural_final_ldr_preparation_under_test.h"
    "${_neural_selection_test_dir}/neural_final_ldr_publication_under_test.h"
    "${_neural_selection_test_dir}/neural_preparation_evidence_under_test.h"
    "${_neural_selection_test_dir}/neural_prepared_result_under_test.h"
    "${_neural_selection_test_dir}/neural_prepared_selection_under_test.h")
add_custom_command(
    OUTPUT ${_neural_selection_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_selection_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_prepared_selection.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/CharacterRendering.cpp
        src/Features/Upscaling/NeuralRendering/HostPasses.cpp
        tests/extract_neural_prepared_selection.cmake
    VERBATIM)
add_custom_target(neural_prepared_selection_fixture DEPENDS ${_neural_selection_headers})
add_controller_test(neural_prepared_selection_test NeuralPreparedSelection tests/neural_prepared_selection_test.cpp)
add_controller_test(neural_prepared_selection_bridge_test NeuralPreparedSelectionBridge tests/neural_prepared_selection_test.cpp)
add_controller_test(neural_empty_dispatch_test NeuralEmptyDispatch tests/neural_empty_dispatch_test.cpp)
add_controller_test(neural_empty_preflight_test NeuralEmptyPreflight tests/neural_empty_preflight_test.cpp)
add_controller_test(neural_empty_preflight_bridge_test NeuralEmptyPreflight_bridge tests/neural_empty_preflight_test.cpp)
target_compile_definitions(neural_empty_preflight_bridge_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_controller_test(neural_source_transaction_test NeuralSourceTransaction tests/neural_source_transaction_test.cpp)
foreach(_target IN ITEMS neural_prepared_selection_test neural_prepared_selection_bridge_test neural_empty_dispatch_test neural_empty_preflight_test neural_empty_preflight_bridge_test neural_source_transaction_test)
    add_dependencies(${_target} neural_prepared_selection_fixture)
    target_sources(${_target} PRIVATE ${_neural_selection_headers})
    target_include_directories(${_target} PRIVATE "${_neural_selection_test_dir}")
    target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endforeach()
target_compile_definitions(neural_prepared_selection_bridge_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_test(NAME NeuralPreparedSelectionContract COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_prepared_selection_contract_test.py" --compiler "${CMAKE_CXX_COMPILER}")
set_tests_properties(NeuralPreparedSelectionContract PROPERTIES LABELS "ControllerTests" TIMEOUT 30)

add_controller_test(neural_replay_capture_test NeuralReplayCapture tests/neural_replay_capture_test.cpp)
target_sources(neural_replay_capture_test PRIVATE
    src/Features/Upscaling/NeuralRendering/ReplayCapture.cpp src/Utils/CryptoHash.cpp)
target_compile_definitions(neural_replay_capture_test PRIVATE DEVBENCH_BRIDGE_ENABLED NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(neural_replay_capture_test PRIVATE nlohmann_json::nlohmann_json d3d11 dxgi dxguid bcrypt)
set_tests_properties(NeuralReplayCapture PROPERTIES TIMEOUT 30)
set(_neural_replay_request_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_replay_request")
add_custom_command(
    OUTPUT "${_neural_replay_request_dir}/neural_replay_request_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_replay_request_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_replay_request.cmake"
    DEPENDS src/Features/Upscaling/VRRenderScaleDevBenchBridge.cpp tests/extract_neural_replay_request.cmake
    VERBATIM)
add_controller_test(neural_replay_request_test NeuralReplayRequest tests/neural_replay_request_test.cpp)
target_sources(neural_replay_request_test PRIVATE "${_neural_replay_request_dir}/neural_replay_request_under_test.h")
target_include_directories(neural_replay_request_test PRIVATE "${_neural_replay_request_dir}")
target_link_libraries(neural_replay_request_test PRIVATE nlohmann_json::nlohmann_json)

set(_neural_controls_test_dir "${CMAKE_CURRENT_BINARY_DIR}/neural_controls_test")
add_custom_command(
    OUTPUT "${_neural_controls_test_dir}/neural_rendering_controls_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_controls_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_rendering_controls.cmake"
    DEPENDS src/Features/Upscaling/Foveation/Calibration.cpp src/Features/Upscaling/Foveation/SettingsUI.cpp src/Features/Upscaling/NeuralRendering/HostConfiguration.cpp src/Features/Upscaling/PeripheryTAA.cpp src/Features/Upscaling/VRRenderScaleDevBenchBridge.cpp
        src/Features/Upscaling/Detail/Foveation.h src/Features/Upscaling/FoveationHost.cpp
        tests/extract_neural_rendering_controls.cmake
    VERBATIM)
add_controller_test(neural_rendering_controls_test NeuralRenderingControls tests/neural_rendering_controls_test.cpp)
target_include_directories(neural_rendering_controls_test PRIVATE "${_neural_controls_test_dir}")
target_link_libraries(neural_rendering_controls_test PRIVATE nlohmann_json::nlohmann_json)
target_sources(neural_rendering_controls_test PRIVATE "${_neural_controls_test_dir}/neural_rendering_controls_under_test.h")

set(_neural_context_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/neural-execution-context")
add_custom_command(
    OUTPUT "${_neural_context_directory}/neural_execution_context_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_context_directory}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_execution_context.cmake"
    DEPENDS src/Features/Upscaling/NeuralCapture.cpp tests/extract_neural_execution_context.cmake
        tests/extract_source_region.cmake
    VERBATIM)
foreach(_bridge IN ITEMS on off)
    add_controller_test(neural_execution_context_${_bridge}_test NeuralExecutionContext_${_bridge}
        tests/neural_execution_context_test.cpp)
    target_sources(neural_execution_context_${_bridge}_test PRIVATE
        "${_neural_context_directory}/neural_execution_context_under_test.h")
    target_include_directories(neural_execution_context_${_bridge}_test PRIVATE "${_neural_context_directory}")
endforeach()
target_compile_definitions(neural_execution_context_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

set(_nr_camera_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/nr-camera-upload")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
    "-DOUTPUT_DIRECTORY=${_nr_camera_directory}" -P
    "${PROJECT_SOURCE_DIR}/tests/extract_nr_camera_upload.cmake"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/src/Globals.cpp"
    "${PROJECT_SOURCE_DIR}/tests/extract_nr_camera_upload.cmake")
foreach(_bridge IN ITEMS on off)
    add_controller_test(nr_camera_upload_${_bridge}_test NRCameraUpload_${_bridge}
        tests/nr_camera_upload_gate_test.cpp)
    target_sources(nr_camera_upload_${_bridge}_test PRIVATE src/Utils/MappedBufferCopy.cpp)
    target_include_directories(nr_camera_upload_${_bridge}_test PRIVATE "${_nr_camera_directory}")
endforeach()
target_compile_definitions(nr_camera_upload_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_test(NAME NRDiagnosticsBridgeGate COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/nr_diagnostics_bridge_gate_test.py" --compiler "${CMAKE_CXX_COMPILER}")
set_tests_properties(NRDiagnosticsBridgeGate PROPERTIES LABELS "ControllerTests" TIMEOUT 30)


set(_deferred_mask_test_dir "${CMAKE_CURRENT_BINARY_DIR}/deferred_mask_test")
add_custom_command(
    OUTPUT "${_deferred_mask_test_dir}/deferred_mask_under_test.h"
        "${_deferred_mask_test_dir}/deferred_target_under_test.h"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_deferred_mask_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_deferred_mask.cmake"
    DEPENDS src/Deferred.cpp tests/extract_deferred_mask.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_d3d_shader_test(deferred_mask_test DeferredMaskWARP tests/deferred_mask_test.cpp)
target_sources(deferred_mask_test PRIVATE "${_deferred_mask_test_dir}/deferred_mask_under_test.h")
target_include_directories(deferred_mask_test PRIVATE "${_deferred_mask_test_dir}")

set(_neural_native_creation_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/neural-native-creation")
set(_neural_native_headers "${_neural_native_creation_dir}/neural_native_key_under_test.h"
    "${_neural_native_creation_dir}/neural_runtime_minimum_under_test.h"
    "${_neural_native_creation_dir}/neural_runtime_probe_under_test.h"
    "${_neural_native_creation_dir}/neural_provider_snapshot_under_test.h"
    "${_neural_native_creation_dir}/neural_native_creation_under_test.h"
    "${_neural_native_creation_dir}/neural_installed_metadata_under_test.h"
    "${_neural_native_creation_dir}/neural_runtime_tuning_under_test.h"
    "${_neural_native_creation_dir}/neural_runtime_logging_under_test.h"
    "${_neural_native_creation_dir}/neural_runtime_detail_under_test.h"
    "${_neural_native_creation_dir}/neural_runtime_reset_under_test.h"
    "${_neural_native_creation_dir}/neural_evaluation_success_detail_under_test.h"
    "${_neural_native_creation_dir}/neural_sdk_parameters_under_test.h"
    "${_neural_native_creation_dir}/neural_ngx_initialize_under_test.h"
    "${_neural_native_creation_dir}/neural_ngx_shutdown_under_test.h"
    "${_neural_native_creation_dir}/neural_ngx_statistics_under_test.h")
add_custom_command(OUTPUT ${_neural_native_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_neural_native_creation_dir}"
        "-DNR_SDK_INCLUDE_DIR=${NEURAL_RENDERING_SDK_INCLUDE_DIR}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_neural_native_creation.cmake"
    DEPENDS src/Features/Upscaling/NeuralRendering/Runtime.cpp
        src/Features/Upscaling/NeuralRendering/Runtime.h
        src/Features/Upscaling/NeuralRendering/Renderer.cpp
        "${NEURAL_RENDERING_SDK_INCLUDE_DIR}/nvsdk_ngx_defs_dlssnr.h"
        extern/Streamline-DX12/external/ngx-sdk/include/nvsdk_ngx_defs.h
        tests/extract_neural_native_creation.cmake tests/extract_source_region.cmake
    VERBATIM)
add_controller_test(neural_native_creation_test NeuralNativeCreation tests/neural_native_creation_test.cpp)
target_sources(neural_native_creation_test PRIVATE ${_neural_native_headers})
target_include_directories(neural_native_creation_test PRIVATE "${_neural_native_creation_dir}")
add_controller_test(neural_runtime_admission_test NeuralRuntimeAdmission tests/neural_runtime_admission_test.cpp)
target_sources(neural_runtime_admission_test PRIVATE ${_neural_native_headers})
target_include_directories(neural_runtime_admission_test PRIVATE
    "${_neural_native_creation_dir}" "${NEURAL_RENDERING_REFERENCE_INCLUDE_DIR}")
add_controller_test(neural_ngx_initialization_test NeuralNgxInitialization tests/neural_ngx_initialization_test.cpp)
target_sources(neural_ngx_initialization_test PRIVATE ${_neural_native_headers})
target_include_directories(neural_ngx_initialization_test PRIVATE "${_neural_native_creation_dir}")
foreach(_bridge IN ITEMS on off)
    add_controller_test(neural_provider_snapshot_${_bridge}_test NeuralProviderSnapshot_${_bridge}
        tests/neural_provider_snapshot_test.cpp)
    target_sources(neural_provider_snapshot_${_bridge}_test PRIVATE ${_neural_native_headers})
    target_include_directories(neural_provider_snapshot_${_bridge}_test PRIVATE "${_neural_native_creation_dir}")
endforeach()
target_compile_definitions(neural_provider_snapshot_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_library(neural_direct_provider_fixture SHARED tests/neural_direct_provider_fixture.cpp)
target_compile_definitions(neural_direct_provider_fixture PRIVATE NGX_SNIPPET_BUILD NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(neural_direct_provider_fixture PRIVATE NgxSdk)
add_library(neural_direct_provider_no_parameters_fixture SHARED tests/neural_direct_provider_fixture.cpp)
target_compile_definitions(neural_direct_provider_no_parameters_fixture PRIVATE NGX_SNIPPET_BUILD NOMINMAX WIN32_LEAN_AND_MEAN FIXTURE_WITHOUT_PARAMETERS)
target_link_libraries(neural_direct_provider_no_parameters_fixture PRIVATE NgxSdk)
add_executable(neural_direct_provider_test EXCLUDE_FROM_ALL tests/neural_direct_provider_test.cpp)
target_compile_features(neural_direct_provider_test PRIVATE cxx_std_23)
target_include_directories(neural_direct_provider_test PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_sources(neural_direct_provider_test PRIVATE tests/neural_direct_provider_contract_test.cpp
    src/Features/Upscaling/NeuralRendering/DirectProvider.cpp src/Utils/PathValidation.cpp)
target_compile_definitions(neural_direct_provider_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(neural_direct_provider_test PRIVATE NgxSdk wintrust version)
add_dependencies(neural_direct_provider_test neural_direct_provider_fixture neural_direct_provider_no_parameters_fixture)
add_test(NAME NeuralDirectProviderLifecycle COMMAND neural_direct_provider_test "$<TARGET_FILE:neural_direct_provider_fixture>" "$<TARGET_FILE:neural_direct_provider_no_parameters_fixture>")
set_tests_properties(NeuralDirectProviderLifecycle PROPERTIES LABELS "ControllerTests")
add_controller_test(crypto_hash_file_test CryptoHashFile tests/crypto_hash_file_test.cpp)
target_sources(crypto_hash_file_test PRIVATE src/Utils/CryptoHash.cpp)
target_compile_definitions(crypto_hash_file_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(crypto_hash_file_test PRIVATE bcrypt)
add_controller_test(neural_ngx_statistics_test NeuralNgxStatistics tests/neural_ngx_statistics_test.cpp)
target_sources(neural_ngx_statistics_test PRIVATE ${_neural_native_headers})
target_include_directories(neural_ngx_statistics_test PRIVATE "${_neural_native_creation_dir}")

add_test(NAME NeuralCachePrewarmWorkflow COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_cache_prewarm_workflow_test.py")
set_tests_properties(NeuralCachePrewarmWorkflow PROPERTIES LABELS "ControllerTests" TIMEOUT 30)

add_test(NAME NeuralCachePrewarmContract COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/neural_cache_prewarm_contract_test.py")
set_tests_properties(NeuralCachePrewarmContract PROPERTIES LABELS "ControllerTests" TIMEOUT 30)
