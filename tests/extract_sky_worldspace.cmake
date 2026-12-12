if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/SkySync.cpp" source)
extract_between("${source}" "std::vector<std::string> SkySync::GetDisabledWorldspaces() const"
    "RE::TESWorldSpace* SkySync::GetCurrentWorldspace()" "sky_worldspace_list.h")
extract_between("${source}" "void SkySync::UpdateWorldspace()"
    "void SkySync::LoadSettings(" "sky_worldspace_update.h")
