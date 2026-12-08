include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/EngineFixes/ShadowCasterFlagFix.cpp" source)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
extract_between("${source}" "\tbool IsShadowMapPass(" "\n\tbool Decline(" "shadow_caster_flag_under_test.h")
