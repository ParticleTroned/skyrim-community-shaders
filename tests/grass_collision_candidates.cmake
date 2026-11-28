set(_grass_candidates_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/grass-candidates")
set(_grass_candidates_headers)
foreach(_header IN ITEMS queue storage payload pointer scope constants)
    list(APPEND _grass_candidates_headers "${_grass_candidates_dir}/grass_candidates_${_header}.h")
endforeach()
add_custom_command(
    OUTPUT ${_grass_candidates_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_grass_candidates_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_grass_collision_candidates.cmake"
    DEPENDS src/Features/GrassCollision.cpp src/Features/GrassCollision.h
        extern/CommonLibSSE-NG/include/RE/N/NiSmartPointer.h
        extern/CommonLibSSE-NG/include/SKSE/Impl/PCH.h
        tests/extract_grass_collision_candidates.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_controller_test(grass_collision_candidates_test GrassCollisionCandidates tests/grass_collision_candidates_test.cpp)
target_sources(grass_collision_candidates_test PRIVATE ${_grass_candidates_headers})
target_include_directories(grass_collision_candidates_test PRIVATE "${_grass_candidates_dir}")
target_link_libraries(grass_collision_candidates_test PRIVATE EASTL unordered_dense::unordered_dense)
