add_controller_test(
    terrain_tessellation_admission_test
    TerrainTessellationAdmission
    tests/terrain_tessellation_admission_test.cpp
)
target_link_libraries(terrain_tessellation_admission_test PRIVATE nlohmann_json::nlohmann_json)
set(_terrain_tessellation_admission_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-tessellation-admission")
set(_terrain_tessellation_admission_headers)
foreach(_region frame_helpers runtime failure recovery control schema history reset admission readiness)
    list(APPEND _terrain_tessellation_admission_headers
        "${_terrain_tessellation_admission_dir}/terrain_tessellation_${_region}_under_test.h"
    )
endforeach()
add_custom_command(
    OUTPUT ${_terrain_tessellation_admission_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_terrain_tessellation_admission_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_admission.cmake"
    DEPENDS
        src/Features/TerrainTessellation.cpp
        src/Features/TerrainTessellationControls.cpp
        src/Api/FeatureDevBenchBridge.cpp
        tests/extract_terrain_tessellation_admission.cmake
        tests/extract_source_region.cmake
    VERBATIM
)
target_sources(terrain_tessellation_admission_test PRIVATE ${_terrain_tessellation_admission_headers})
target_include_directories(terrain_tessellation_admission_test PRIVATE "${_terrain_tessellation_admission_dir}")
set_tests_properties(TerrainTessellationAdmission PROPERTIES TIMEOUT 30)
add_controller_test(
    terrain_tessellation_admission_debug_test
    TerrainTessellationAdmissionDebug
    tests/terrain_tessellation_admission_test.cpp
)
target_link_libraries(terrain_tessellation_admission_debug_test PRIVATE nlohmann_json::nlohmann_json)
target_sources(terrain_tessellation_admission_debug_test PRIVATE ${_terrain_tessellation_admission_headers})
target_include_directories(terrain_tessellation_admission_debug_test PRIVATE "${_terrain_tessellation_admission_dir}")
target_compile_definitions(terrain_tessellation_admission_debug_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
set_tests_properties(TerrainTessellationAdmissionDebug PROPERTIES TIMEOUT 30)
add_controller_test(
    terrain_tessellation_borders_test
    TerrainTessellationBorders
    tests/terrain_tessellation_borders_test.cpp
)
set(_terrain_borders_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-tessellation-borders")
set(_terrain_borders_header "${_terrain_borders_dir}/terrain_tessellation_borders_under_test.h")
add_custom_command(
    OUTPUT "${_terrain_borders_header}"
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_terrain_borders_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_borders.cmake"
    DEPENDS
        src/Features/TerrainTessellation/TerrainTessellationBorders.h
        src/Features/TerrainTessellation/TerrainTessellationBorders.cpp
        tests/extract_terrain_tessellation_borders.cmake
    VERBATIM
)
target_sources(terrain_tessellation_borders_test PRIVATE "${_terrain_borders_header}")
target_include_directories(terrain_tessellation_borders_test PRIVATE "${_terrain_borders_dir}")
set_tests_properties(TerrainTessellationBorders PROPERTIES TIMEOUT 30)
