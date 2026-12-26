add_controller_test(texture_streaming_policy_test TextureStreamingPolicy tests/texture_streaming_policy_test.cpp)
add_controller_test(texture_streaming_work_test TextureStreamingWork tests/texture_streaming_work_test.cpp)
target_compile_definitions(texture_streaming_policy_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(texture_streaming_policy_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(shadow_culling_bounds_test ShadowCullingBounds tests/shadow_culling_bounds_test.cpp)
target_link_libraries(shadow_culling_bounds_test PRIVATE nlohmann_json::nlohmann_json)
if(MSVC)
    target_compile_options(shadow_culling_bounds_test PRIVATE "$<$<CONFIG:Release>:/fp:fast>")
endif()

set(_shadow_culling_draw_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shadow-culling-draw")
set(_shadow_culling_draw_headers
    "${_shadow_culling_draw_dir}/shadow_culling_state.h"
    "${_shadow_culling_draw_dir}/shadow_culling_caster.h"
    "${_shadow_culling_draw_dir}/shadow_culling_collection.h"
    "${_shadow_culling_draw_dir}/shadow_culling_draw.h"
    "${_shadow_culling_draw_dir}/shadow_culling_history.h"
    "${_shadow_culling_draw_dir}/shadow_culling_capture.h"
    "${_shadow_culling_draw_dir}/shadow_culling_update.h"
    "${_shadow_culling_draw_dir}/flame_holder_under_test.h")
add_custom_command(OUTPUT ${_shadow_culling_draw_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_shadow_culling_draw_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_shadow_culling_draw.cmake"
    DEPENDS src/Features/LightLimitFix/ShadowCulling.cpp src/Features/LightLimitFix/FlameHolderShadow.cpp tests/extract_source_region.cmake
        tests/extract_shadow_culling_draw.cmake VERBATIM)
add_custom_target(shadow_culling_draw_sources DEPENDS ${_shadow_culling_draw_headers})
foreach(_shadow_draw_variant IN ITEMS plain devbench)
    add_controller_test(shadow_culling_draw_${_shadow_draw_variant}_test ShadowCullingDraw_${_shadow_draw_variant} tests/shadow_culling_draw_test.cpp)
    add_dependencies(shadow_culling_draw_${_shadow_draw_variant}_test shadow_culling_draw_sources)
    target_include_directories(shadow_culling_draw_${_shadow_draw_variant}_test PRIVATE "${_shadow_culling_draw_dir}")
    target_link_libraries(shadow_culling_draw_${_shadow_draw_variant}_test PRIVATE nlohmann_json::nlohmann_json)
    if(MSVC)
        target_compile_options(shadow_culling_draw_${_shadow_draw_variant}_test PRIVATE "$<$<CONFIG:Release>:/fp:fast>")
    endif()
endforeach()
target_compile_definitions(shadow_culling_draw_devbench_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
add_controller_test(flame_holder_shadow_test FlameHolderShadow tests/flame_holder_shadow_test.cpp)
add_dependencies(flame_holder_shadow_test shadow_culling_draw_sources)
target_include_directories(flame_holder_shadow_test PRIVATE "${_shadow_culling_draw_dir}")
target_compile_definitions(flame_holder_shadow_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(flame_holder_shadow_test PRIVATE "$<$<CONFIG:Release>:/fp:fast>")
endif()
add_controller_test(shadow_culling_caster_test ShadowCullingCaster tests/shadow_culling_caster_test.cpp)
add_dependencies(shadow_culling_caster_test shadow_culling_draw_sources)
target_include_directories(shadow_culling_caster_test PRIVATE "${_shadow_culling_draw_dir}")
add_controller_test(shadow_culling_lifetime_test ShadowCullingLifetime tests/shadow_culling_lifetime_test.cpp)
add_dependencies(shadow_culling_lifetime_test shadow_culling_draw_sources)
target_include_directories(shadow_culling_lifetime_test PRIVATE "${_shadow_culling_draw_dir}" "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/include")
target_link_libraries(shadow_culling_lifetime_test PRIVATE nlohmann_json::nlohmann_json)
set_tests_properties(ShadowCullingLifetime PROPERTIES TIMEOUT 30)

set(_streaming_maintenance_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-maintenance")
set(_streaming_tick_header "${_streaming_maintenance_dir}/streaming_tick_under_test.h")
set(_streaming_select_header "${_streaming_maintenance_dir}/streaming_select_under_test.h")
set(_streaming_transaction_header "${_streaming_maintenance_dir}/streaming_transaction_under_test.h")
set(_streaming_retirement_policy_header "${_streaming_maintenance_dir}/streaming_retirement_policy_under_test.h")
add_custom_command(OUTPUT "${_streaming_tick_header}" "${_streaming_select_header}" "${_streaming_transaction_header}" "${_streaming_retirement_policy_header}"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_streaming_maintenance_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_texture_streaming_maintenance.cmake"
    DEPENDS src/Features/TextureStreaming.cpp tests/extract_source_region.cmake
        tests/extract_texture_streaming_maintenance.cmake VERBATIM)
add_controller_test(texture_streaming_maintenance_test TextureStreamingMaintenance tests/texture_streaming_maintenance_test.cpp)
target_sources(texture_streaming_maintenance_test PRIVATE "${_streaming_tick_header}")
target_include_directories(texture_streaming_maintenance_test PRIVATE "${_streaming_maintenance_dir}")
add_controller_test(texture_streaming_selection_test TextureStreamingSelection tests/texture_streaming_selection_test.cpp)
target_sources(texture_streaming_selection_test PRIVATE "${_streaming_select_header}" "${_streaming_retirement_policy_header}")
target_include_directories(texture_streaming_selection_test PRIVATE "${_streaming_maintenance_dir}")
target_link_libraries(texture_streaming_selection_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(texture_streaming_transaction_test TextureStreamingTransaction tests/texture_streaming_transaction_test.cpp)
add_controller_test(texture_streaming_transaction_debug_test TextureStreamingTransactionDebug tests/texture_streaming_transaction_test.cpp)
target_compile_definitions(texture_streaming_transaction_debug_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
foreach(_streaming_transaction_test IN ITEMS texture_streaming_transaction_test texture_streaming_transaction_debug_test)
    target_sources(${_streaming_transaction_test} PRIVATE "${_streaming_transaction_header}")
    target_include_directories(${_streaming_transaction_test} PRIVATE "${_streaming_maintenance_dir}")
endforeach()

add_d3d_shader_test(texture_streaming_tracy_test TextureStreamingTracy tests/texture_streaming_tracy_test.cpp)
target_sources(texture_streaming_tracy_test PRIVATE src/Features/TextureStreaming/TextureData.cpp)
target_compile_definitions(texture_streaming_tracy_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(texture_streaming_tracy_test PRIVATE Microsoft::DirectXTex)
block()
    set(TRACY_SUPPORT ON)
    csx_configure_tracy(texture_streaming_tracy_test)
endblock()

set(_streaming_traversal_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-traversal")
set(_streaming_traversal_headers)
foreach(_header children pointer array preview_roots)
    list(APPEND _streaming_traversal_headers "${_streaming_traversal_dir}/streaming_${_header}_under_test.h")
endforeach()
add_custom_command(OUTPUT ${_streaming_traversal_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_streaming_traversal_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_texture_streaming_traversal.cmake"
    DEPENDS src/Features/TextureStreaming.cpp src/Features/TextureStreaming/Preview.cpp src/Utils/Game.h
        extern/CommonLibSSE-NG/include/RE/N/NiTArray.h
        tests/extract_source_region.cmake tests/extract_texture_streaming_traversal.cmake
    VERBATIM)
add_controller_test(texture_streaming_traversal_test TextureStreamingTraversal tests/texture_streaming_traversal_test.cpp)
target_sources(texture_streaming_traversal_test PRIVATE ${_streaming_traversal_headers})
target_include_directories(texture_streaming_traversal_test PRIVATE "${_streaming_traversal_dir}")

add_d3d_shader_test(texture_streaming_gpu_test TextureStreamingWARP tests/texture_streaming_gpu_test.cpp)
target_sources(texture_streaming_gpu_test PRIVATE
    src/Features/TextureStreaming/TextureData.cpp
    src/Utils/GpuMemoryBudget.cpp)
target_compile_definitions(texture_streaming_gpu_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(texture_streaming_gpu_test PRIVATE Microsoft::DirectXTex dxgi)

set(_streaming_gate_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-gate")
set(_streaming_gate_headers
    "${_streaming_gate_dir}/texture_streaming_gate_under_test.h"
    "${_streaming_gate_dir}/texture_streaming_states_under_test.h")
add_custom_command(OUTPUT ${_streaming_gate_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_streaming_gate_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_texture_streaming_gate.cmake"
    DEPENDS src/Features/Upscaling.cpp src/Features/Upscaling/VRRenderScaleTransitions.cpp src/Features/Upscaling.h
        tests/extract_source_region.cmake tests/extract_texture_streaming_gate.cmake
    VERBATIM)
add_controller_test(texture_streaming_gate_test TextureStreamingGate tests/texture_streaming_gate_test.cpp)
target_sources(texture_streaming_gate_test PRIVATE ${_streaming_gate_headers})
target_include_directories(texture_streaming_gate_test PRIVATE "${_streaming_gate_dir}")

set(_streaming_categories_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-categories")
set(_streaming_categories_headers)
foreach(_header actor native_bounds material demand record_demand settings ui flags features sections mode geometry_types startup conflict landscape_lookup invalidation pbr_feature)
    list(APPEND _streaming_categories_headers "${_streaming_categories_dir}/streaming_${_header}_under_test.h")
endforeach()
add_custom_command(OUTPUT ${_streaming_categories_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_streaming_categories_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_texture_streaming_categories.cmake"
    DEPENDS src/Utils/GeometryBounds.cpp src/Features/TextureStreaming.cpp src/Features/TextureStreaming/GeometryDemand.cpp
        src/TruePBR/BSLightingShaderMaterialPBRLandscape.cpp src/TruePBR/BSLightingShaderMaterialPBR.cpp
        src/Menu/SettingsPage.h extern/CommonLibSSE-NG/include/RE/B/BSShaderMaterial.h
        extern/CommonLibSSE-NG/include/RE/B/BSShaderProperty.h
        extern/CommonLibSSE-NG/include/RE/B/BSGeometry.h
        tests/extract_source_region.cmake tests/extract_texture_streaming_categories.cmake
    VERBATIM)
add_controller_test(texture_streaming_actor_test TextureStreamingActor tests/texture_streaming_actor_test.cpp)
target_sources(texture_streaming_actor_test PRIVATE ${_streaming_categories_headers})
target_include_directories(texture_streaming_actor_test PRIVATE "${_streaming_categories_dir}")
target_link_libraries(texture_streaming_actor_test PRIVATE nlohmann_json::nlohmann_json)
if(MSVC)
    target_compile_options(texture_streaming_actor_test PRIVATE "$<$<CONFIG:Release>:/fp:fast>")
endif()

add_controller_test(texture_streaming_categories_test TextureStreamingCategories tests/texture_streaming_categories_test.cpp)
target_sources(texture_streaming_categories_test PRIVATE ${_streaming_categories_headers})
target_include_directories(texture_streaming_categories_test PRIVATE "${_streaming_categories_dir}"
    "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/include")
target_link_libraries(texture_streaming_categories_test PRIVATE nlohmann_json::nlohmann_json Microsoft::DirectXTex)
add_controller_test(texture_streaming_categories_debug_test TextureStreamingCategoriesDebug tests/texture_streaming_categories_test.cpp)
target_sources(texture_streaming_categories_debug_test PRIVATE ${_streaming_categories_headers})
target_include_directories(texture_streaming_categories_debug_test PRIVATE "${_streaming_categories_dir}"
    "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/include")
target_link_libraries(texture_streaming_categories_debug_test PRIVATE nlohmann_json::nlohmann_json Microsoft::DirectXTex)
target_compile_definitions(texture_streaming_categories_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_definitions(texture_streaming_categories_debug_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN DEVBENCH_BRIDGE_ENABLED)
if(MSVC)
    foreach(_streaming_demand_test IN ITEMS texture_streaming_policy_test texture_streaming_categories_test texture_streaming_categories_debug_test)
        target_compile_options(${_streaming_demand_test} PRIVATE "$<$<CONFIG:Release>:/fp:fast>")
    endforeach()
endif()

set(_streaming_publication_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-publication")
set(_streaming_publication_headers
    "${_streaming_publication_dir}/streaming_bindings_under_test.h"
    "${_streaming_publication_dir}/streaming_publication_under_test.h"
    "${_streaming_publication_dir}/streaming_reader_under_test.h"
    "${_streaming_publication_dir}/streaming_path_under_test.h"
    "${_streaming_publication_dir}/streaming_observation_under_test.h"
    "${_streaming_publication_dir}/streaming_preview_protection_under_test.h"
    "${_streaming_publication_dir}/streaming_defer_under_test.h")
add_custom_command(OUTPUT ${_streaming_publication_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_streaming_publication_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_texture_streaming_publication.cmake"
    DEPENDS src/Features/TextureStreaming.cpp tests/extract_source_region.cmake
        tests/extract_texture_streaming_publication.cmake
    VERBATIM)
target_sources(texture_streaming_gpu_test PRIVATE tests/texture_streaming_publication_checks.h tests/texture_streaming_reader_checks.h tests/texture_streaming_inventory_checks.h ${_streaming_publication_headers})
target_include_directories(texture_streaming_gpu_test PRIVATE "${_streaming_publication_dir}")

add_d3d_shader_test(texture_streaming_gpu_debug_test TextureStreamingWARPDebug tests/texture_streaming_gpu_test.cpp)
target_sources(texture_streaming_gpu_debug_test PRIVATE
    src/Features/TextureStreaming/TextureData.cpp
    src/Utils/GpuMemoryBudget.cpp
    tests/texture_streaming_publication_checks.h
    tests/texture_streaming_reader_checks.h tests/texture_streaming_inventory_checks.h
    ${_streaming_publication_headers})
target_include_directories(texture_streaming_gpu_debug_test PRIVATE "${_streaming_publication_dir}")
target_compile_definitions(texture_streaming_gpu_debug_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN DEVBENCH_BRIDGE_ENABLED)
target_link_libraries(texture_streaming_gpu_debug_test PRIVATE Microsoft::DirectXTex dxgi)

set(_streaming_load_header "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-load/streaming_load_under_test.h")
add_custom_command(OUTPUT "${_streaming_load_header}"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_HEADER=${_streaming_load_header}" -P "${PROJECT_SOURCE_DIR}/tests/extract_texture_streaming_load.cmake"
    DEPENDS src/Features/TextureStreaming/LoadHooks.cpp src/Features/TextureStreaming.cpp tests/extract_texture_streaming_load.cmake
    VERBATIM)
add_d3d_shader_test(texture_streaming_load_test TextureStreamingRememberedLoads tests/texture_streaming_load_test.cpp)
target_sources(texture_streaming_load_test PRIVATE "${_streaming_load_header}" src/Features/TextureStreaming/TextureData.cpp)
target_include_directories(texture_streaming_load_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/streaming-load")
target_compile_definitions(texture_streaming_load_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(texture_streaming_load_test PRIVATE nlohmann_json::nlohmann_json Microsoft::DirectXTex)
target_link_libraries(texture_streaming_gpu_test PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(texture_streaming_gpu_debug_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(texture_streaming_pressure_test TextureStreamingPressure tests/texture_streaming_pressure_test.cpp)
target_compile_definitions(texture_streaming_pressure_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN DEVBENCH_BRIDGE_ENABLED)
target_link_libraries(texture_streaming_pressure_test PRIVATE nlohmann_json::nlohmann_json)

add_controller_test(sps_followups_policy_test SPSFollowupsPolicy tests/sps_followups_policy_test.cpp)
target_link_libraries(sps_followups_policy_test PRIVATE nlohmann_json::nlohmann_json)

set(_shadow_startup_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shadow-startup")
set(_shadow_startup_header "${_shadow_startup_dir}/shadow_startup_under_test.h")
set(_shadow_eligibility_header "${_shadow_startup_dir}/shadow_eligibility_under_test.h")
set(_shadow_controls_header "${_shadow_startup_dir}/shadow_controls_under_test.h")
add_custom_command(OUTPUT "${_shadow_startup_header}" "${_shadow_eligibility_header}" "${_shadow_controls_header}"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_shadow_startup_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_sps_followups.cmake"
    DEPENDS src/Features/LightLimitFix/ShadowCulling.cpp src/Features/LightLimitFix.h tests/extract_source_region.cmake
        tests/extract_sps_followups.cmake
    VERBATIM)
target_sources(sps_followups_policy_test PRIVATE "${_shadow_startup_header}" "${_shadow_eligibility_header}" "${_shadow_controls_header}")
target_include_directories(sps_followups_policy_test PRIVATE "${_shadow_startup_dir}")
