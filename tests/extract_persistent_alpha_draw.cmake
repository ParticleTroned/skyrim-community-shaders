include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Hooks.cpp" source)
extract_between("${source}" "\tstatic std::uintptr_t ScanPersistentPassListDrawCall(" "\n\tstatic std::uintptr_t FindPersistentPassListDrawCall()" "persistent_alpha_draw_scan.h")
