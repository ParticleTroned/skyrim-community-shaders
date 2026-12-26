if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()

file(READ "${PROJECT_ROOT}/src/Features/Upscaling/Foveation/MaskVisualization.cpp" _source)
string(
    FIND "${_source}"
    "void Upscaling::EndFoveatedMaskVisualization("
    _start
)
if(_start EQUAL -1)
    message(FATAL_ERROR "FOV preview admission is missing")
endif()
string(SUBSTRING "${_source}" ${_start} -1 _tail)
string(FIND "${_tail}" "bool Upscaling::TryDrawMainFoveatedMaskVisualization(" _draw)
if(_draw LESS 0)
    message(FATAL_ERROR "FOV preview dispatch is missing")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(
    WRITE "${OUTPUT_DIRECTORY}/foveated_mask_visualization_under_test.h"
    "${_tail}"
)
