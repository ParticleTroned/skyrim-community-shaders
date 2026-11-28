set(_particle_cpu_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/particle-light-cpu")
set(_particle_cpu_headers "${_particle_cpu_dir}/particle_cache_prune.h" "${_particle_cpu_dir}/particle_detection_read.h"
    "${_particle_cpu_dir}/particle_cache_lookup.h")
add_custom_command(
    OUTPUT ${_particle_cpu_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_particle_cpu_dir}" -P "${PROJECT_SOURCE_DIR}/tests/extract_particle_light_cpu.cmake"
    DEPENDS src/Features/LightLimitFix.cpp tests/extract_particle_light_cpu.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(particle_light_cpu_test ParticleLightCPU tests/particle_light_cpu_test.cpp)
set_tests_properties(ParticleLightCPU PROPERTIES TIMEOUT 60)
target_sources(particle_light_cpu_test PRIVATE ${_particle_cpu_headers})
target_include_directories(particle_light_cpu_test PRIVATE "${_particle_cpu_dir}")
target_link_libraries(particle_light_cpu_test PRIVATE EASTL)
