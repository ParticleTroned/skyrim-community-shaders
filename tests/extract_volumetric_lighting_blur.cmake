if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_FILE)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_FILE are required")
endif()
file(READ "${PROJECT_ROOT}/src/Features/VolumetricLighting.cpp" _source)
file(READ "${PROJECT_ROOT}/src/Features/VolumetricLighting.h" _header)
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
get_filename_component(OUTPUT_DIRECTORY "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
extract_between("${_header}" "struct ComputeShaderWrapper" "\n\tComputeShaderWrapper generateCS"
    "volumetric_wrappers_under_test.h")
extract_between("${_source}" "RE::BSImagespaceShader* VolumetricLighting::GetOrCreateShader("
    "void VolumetricLighting::SetDimensionsCB(" "volumetric_wrapper_factory_under_test.h")
set(_implementation "")
foreach(
    _function
    IN
    ITEMS GenerateShaderPermutations UpdateBlurDimensions SetGroupCountsHCS SetGroupCountsVCS
)
    string(FIND "${_source}" "void VolumetricLighting::${_function}(" _begin)
    if(_begin LESS 0)
        message(FATAL_ERROR "Missing production blur function: ${_function}")
    endif()
    string(SUBSTRING "${_source}" ${_begin} -1 _remaining)
    string(FIND "${_remaining}" "\n}\n" _end)
    if(_end LESS 0)
        message(
            FATAL_ERROR
            "Missing end of production blur function: ${_function}"
        )
    endif()
    math(EXPR _length "${_end} + 3")
    string(SUBSTRING "${_remaining}" 0 ${_length} _body)
    string(APPEND _implementation "${_body}\n")
endforeach()
get_filename_component(_output_directory "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${_output_directory}")
file(WRITE "${OUTPUT_FILE}" "${_implementation}")
