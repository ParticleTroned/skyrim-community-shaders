include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/ShaderTools/BSShaderHooks.cpp" _loader)
string(FIND "${_loader}" "namespace BSShaderHooks" _start)
if(_start EQUAL -1)
    message(FATAL_ERROR "Cannot locate production override loader")
endif()
string(SUBSTRING "${_loader}" ${_start} -1 _body)
file(WRITE "${OUTPUT_DIRECTORY}/shader_override_loader_under_test.h" "${_body}")
file(READ "${PROJECT_ROOT}/src/ShaderTools/ShaderCompiler.cpp" _compiler)
extract_between(
    "${_compiler}" "namespace ShaderCompiler" "ID3D11PixelShader* CompileAndRegisterPixelShader"
    "shader_override_compiler_under_test.h"
)
file(APPEND "${OUTPUT_DIRECTORY}/shader_override_compiler_under_test.h" "\n}\n")
