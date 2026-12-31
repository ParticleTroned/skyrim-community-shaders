cmake_minimum_required(VERSION 4.2)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/FidelityFX-Paths.cmake")

cmake_path(IS_ABSOLUTE TEST_ROOT absolute)
if(NOT absolute)
    message(FATAL_ERROR "An absolute TEST_ROOT is required")
endif()

# Exercise the SDK's sibling shader layout without compiling any permutations.
set(sdk "${TEST_ROOT}/test sdk")
set(pass_dir "${sdk}/src/backends/dx12/shaders/interpolation")
string(REPEAT p 70 pass)
file(MAKE_DIRECTORY "${pass_dir}")
file(TOUCH "${pass_dir}/${pass}.hlsl")

string(REPEAT 0 32 digest)
set(header "/src/backends/shaders/dx11/${pass}_wave64_16bit_${digest}.h")
set(boundary "${TEST_ROOT}/build path")
string(LENGTH "${boundary}${header}" length)
if(length LESS_EQUAL 259)
    math(EXPR remaining "259 - ${length}")
    string(REPEAT x ${remaining} padding)
    string(APPEND boundary "${padding}")
    csx_ffx_paths(source direct "${sdk}" "${boundary}")
    if(NOT direct STREQUAL boundary)
        message(FATAL_ERROR "A path that fits should not need a junction")
    endif()
endif()

set(first "${boundary}1")
set(second "${boundary}2")
csx_ffx_paths(source first_alias "${sdk}" "${first}")
csx_ffx_paths(source second_alias "${sdk}" "${second}")
# A warm configure must validate existing junctions without launching PowerShell.
set(CSX_PWSH "${TEST_ROOT}/unexpected-pwsh.exe")
csx_ffx_paths(source repeated "${sdk}" "${first}")
if(NOT first_alias STREQUAL repeated OR first_alias STREQUAL second_alias)
    message(FATAL_ERROR "FidelityFX paths must be stable and isolated per build")
endif()

foreach(path IN ITEMS
    "${source}/src/backends/dx11/../dx12/shaders/interpolation/${pass}.hlsl"
    "${first_alias}${header}" "${second_alias}${header}"
)
    string(LENGTH "${path}" length)
    if(length GREATER 259)
        message(FATAL_ERROR "FidelityFX shader path would exceed MAX_PATH: ${path}")
    endif()
endforeach()
file(MAKE_DIRECTORY "${first}/one" "${second}/two")
if(NOT IS_DIRECTORY "${first_alias}/one" OR NOT IS_DIRECTORY "${second_alias}/two")
    message(FATAL_ERROR "A FidelityFX junction resolved to the wrong build")
endif()
