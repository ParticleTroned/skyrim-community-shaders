include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Api/FeatureSettingsMutation.h" source)
extract_between("${source}" "inline nlohmann::json RunFeatureControl(" "\n}\n#endif"
    "feature_control_under_test.h")
