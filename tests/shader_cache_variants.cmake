set(_shader_variants_dir
    "${CMAKE_CURRENT_BINARY_DIR}/generated/shader-cache-variants"
)
set(_shader_variants_headers)
foreach(
    _header
    IN
    ITEMS
        shader_category_flag.h
        shader_category_prewarm.h
        shader_category_configured.h
        shader_category_demand.h
        shader_pbr_lighting_flags.h
        shader_pbr_utility_flags.h
        shader_pbr_prewarm.h
        shader_lighting_lookup.h
        shader_grass_prewarm.h
        shader_grass_variants.h
        shader_runtime_prewarm.h
        shader_pbr_pixel_technique.h
        shader_prewarm_lookup_gate.h
        shader_prewarm_lookup_queue.h
        shader_background_mode.h
        shader_task_declarations.h
        shader_task_comparison.h
        shader_capture_declarations.h
        shader_capture_state.h
        shader_task_identity_under_test.h
        shader_queue_add_under_test.h
        shader_estimate_category.h
        shader_queue_generation.h
        shader_queue_clear_type.h
        shader_queue_release_slot.h
        shader_queue_dispatch.h
        shader_capture_tracking_under_test.h
        shader_eviction_under_test.h
        shader_capture_under_test.h
)
    list(APPEND _shader_variants_headers "${_shader_variants_dir}/${_header}")
endforeach()
add_custom_command(
    OUTPUT ${_shader_variants_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_shader_variants_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_shader_cache_variants.cmake"
    DEPENDS
        src/ShaderCache.h
        src/ShaderCache.cpp
        src/ShaderCacheSmartClear.cpp
        src/Features/Upscaling/NeuralRendering/HostPasses.cpp
        src/Features/Upscaling/NeuralRendering/HostRouting.cpp
        src/TruePBR.cpp
        src/State.cpp
        src/Features/GrassOptimizations.cpp
        tests/extract_shader_cache_variants.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
foreach(_variant IN ITEMS "" "_devbench")
    set(_target "shader_cache_variants${_variant}_test")
    set(_test "ShaderCacheVariants${_variant}")
    add_controller_test(${_target} ${_test} tests/shader_cache_variants_test.cpp)
    target_sources(${_target} PRIVATE ${_shader_variants_headers})
    target_include_directories(${_target} PRIVATE "${_shader_variants_dir}")
    target_link_libraries(${_target} PRIVATE unordered_dense::unordered_dense nlohmann_json::nlohmann_json)
    target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    set_tests_properties(${_test} PROPERTIES TIMEOUT 30)
endforeach()
target_compile_definitions(shader_cache_variants_devbench_test PRIVATE DEVBENCH_BRIDGE_ENABLED)

set(_category_fallback_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/category-fallback")
set(_category_fallback_headers)
foreach(_header IN ITEMS shader_support.h pixel_lookup.h category_flag.h pixel_binding.h begin_technique.h
    diagnostic_increment.h preparation_failure.h preparation_failure_type.h grass_material_admission.h
    lighting_flags.h utility_flags.h pixel_prewarm.h pbr_prewarm.h
    startup_pixel_lookup.h lighting_lookup.h effect_lookup.h effect_flags.h detail_prewarm.h
    compute_lookup.h compute_lookup_enum.h)
    list(APPEND _category_fallback_headers "${_category_fallback_dir}/${_header}")
endforeach()
add_custom_command(OUTPUT ${_category_fallback_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_category_fallback_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_shader_category_fallback.cmake"
    DEPENDS src/ShaderCache.cpp src/ShaderCache.h src/Hooks.cpp src/State.cpp src/TruePBR.cpp src/Features/DetailMaps.cpp
        src/Features/Upscaling/NeuralRendering/CharacterRendering.cpp
        src/Features/Upscaling/NeuralRendering/CharacterRendering.h
        tests/extract_shader_category_fallback.cmake tests/extract_source_region.cmake
    VERBATIM)
foreach(_bridge IN ITEMS off on)
    add_controller_test(shader_category_fallback_${_bridge}_test ShaderCategoryFallback_${_bridge}
        tests/shader_category_fallback_test.cpp)
    target_sources(shader_category_fallback_${_bridge}_test PRIVATE ${_category_fallback_headers})
    target_include_directories(shader_category_fallback_${_bridge}_test PRIVATE "${_category_fallback_dir}")
endforeach()
target_compile_definitions(shader_category_fallback_on_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
target_sources(shader_category_fallback_on_test PRIVATE src/RenderMap/Collector.cpp src/RenderMap/Runtime.cpp)
