include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/LightLimitFix.cpp" _source)
extract_between("${_source}" "void LightLimitFix::UpdateStructure()"
    "\nvoid LightLimitFix::Hooks::" cluster_structure_under_test.h)
extract_between("${_source}" "lightCount = std::min((uint)lightsData.size(), MAX_LIGHTS);"
    "\n\tlightCountDiagnostics.Collect(" cluster_upload_under_test.h)
file(READ "${OUTPUT_DIRECTORY}/cluster_upload_under_test.h" _count)
# Diagnostic collection has its own fixture; retain the actual upload and count limit here.
extract_between("${_source}" "\t{\n\t\tCS_PROFILE_CPU_SCOPE(\"LightLimitFix::UploadLightsCPU\");"
    "\n}\n\nvoid LightLimitFix::UpdateStructure()" cluster_upload_under_test.h)
file(READ "${OUTPUT_DIRECTORY}/cluster_upload_under_test.h" _upload)
file(WRITE "${OUTPUT_DIRECTORY}/cluster_upload_under_test.h" "${_count}\n${_upload}")
