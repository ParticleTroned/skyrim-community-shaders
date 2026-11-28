include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/LightLimitFix.h" _header)
extract_between("${_header}" "\tstruct PositionOpt"
    "\n\teastl::vector<LightData> lightScratch" strict_light_types.h)
extract_between("${_header}" "\tstruct alignas(16) StrictLightDataCB"
    "\n\tstruct CachedParticleLight" strict_light_payload.h)
file(READ "${PROJECT_ROOT}/src/Features/LightLimitFix.cpp" _source)
extract_between("${_source}" "void LightLimitFix::BSLightingShader_SetupGeometry_After("
    "\nvoid LightLimitFix::SetLightPosition(" strict_light_upload.h)
# Exercise lifecycle invalidation before unrelated resource allocation.
extract_between("${_source}" "void LightLimitFix::SetupResources()"
    "\tclusteredLightsAvailable = false;" strict_light_reset.h)
file(APPEND "${OUTPUT_DIRECTORY}/strict_light_reset.h" "}\n")
