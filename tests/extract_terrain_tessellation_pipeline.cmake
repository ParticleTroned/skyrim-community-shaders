include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/TerrainTessellation/TerrainTessellationPipelines.cpp" _source)
extract_between("${_source}\nEND" "const TerrainTessellationPipelines::Pipeline*" "\nEND" terrain_pipeline_under_test.h)
