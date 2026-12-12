add_controller_test(
    terrain_tessellation_cache_test
    TerrainTessellationCache
    tests/terrain_tessellation_cache_test.cpp
)
set(_terrain_tessellation_cache_dir
    "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-tessellation-cache"
)
add_custom_command(
    OUTPUT
        "${_terrain_tessellation_cache_dir}/terrain_tessellation_cache_under_test.h"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_terrain_tessellation_cache_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_cache.cmake"
    DEPENDS
        src/Features/TerrainTessellation/TerrainTessellationCache.h
        src/Features/TerrainTessellation/TerrainTessellationCache.cpp
        tests/extract_terrain_tessellation_cache.cmake
    VERBATIM
)
target_sources(
    terrain_tessellation_cache_test
    PRIVATE
        "${_terrain_tessellation_cache_dir}/terrain_tessellation_cache_under_test.h"
)
target_include_directories(
    terrain_tessellation_cache_test
    PRIVATE "${_terrain_tessellation_cache_dir}"
)
if(MSVC)
    target_compile_options(
        terrain_tessellation_cache_test
        PRIVATE "$<$<CONFIG:Release>:/fp:fast>"
    )
endif()
set_tests_properties(TerrainTessellationCache PROPERTIES TIMEOUT 30)
