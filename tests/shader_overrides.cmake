set(_shader_override_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shader-overrides")
set(_shader_override_test_headers
    "${_shader_override_test_dir}/shader_override_loader_under_test.h"
    "${_shader_override_test_dir}/shader_override_compiler_under_test.h"
)
add_custom_command(
    OUTPUT ${_shader_override_test_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_shader_override_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_shader_overrides.cmake"
    DEPENDS
        src/ShaderTools/BSShaderHooks.cpp
        src/ShaderTools/ShaderCompiler.cpp
        tests/extract_shader_overrides.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(shader_overrides_test ShaderOverrides tests/shader_overrides_test.cpp)
target_sources(shader_overrides_test PRIVATE ${_shader_override_test_headers})
target_include_directories(shader_overrides_test PRIVATE "${_shader_override_test_dir}")
set_tests_properties(ShaderOverrides PROPERTIES TIMEOUT 30)
