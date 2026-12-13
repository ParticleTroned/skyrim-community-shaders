if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/DetailMaps.cpp" source)
extract_between("${source}" "\tstd::string ToLower(" "\n}\n\nvoid DetailMaps::RestoreDefaultSettings()"
    "detail_maps_content_helpers_under_test.h")
extract_between("${source}" "void DetailMaps::LoadRules()" "void DetailMaps::Reload()"
    "detail_maps_rules_under_test.h")
extract_between("${source}" "int32_t DetailMaps::MatchRule(" "int32_t DetailMaps::FindRule("
    "detail_maps_matching_under_test.h")
extract_between("${source}" "void DetailMaps::SetPerformanceCostMeasurementEnabled(" "DetailMaps::ContentStatus DetailMaps::GetContentStatus()"
    "detail_maps_toggle_under_test.h")
extract_between("${source}" "void DetailMaps::SynchronizeContent()" "void DetailMaps::LoadSets()"
    "detail_maps_sync_under_test.h")
extract_between("${source}" "void DetailMaps::Reload()" "int32_t DetailMaps::MatchRule"
    "detail_maps_reload_under_test.h")
extract_between("${source}" "DetailMaps::PassState::PassState" "void DetailMaps::EndPass()"
    "detail_maps_bindings_under_test.h")
extract_between("${source}" "json DetailMaps::GetControlSchemas()" "json DetailMaps::Control("
    "detail_maps_schema_under_test.h")
extract_between("${source}" "json DetailMaps::Control(" "\n#endif"
    "detail_maps_control_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/DetailMaps.h" declaration)
extract_between("${declaration}" "\tstruct PassState" "\n\tstruct ContentStatus"
    "detail_maps_bindings_decl_under_test.h")
