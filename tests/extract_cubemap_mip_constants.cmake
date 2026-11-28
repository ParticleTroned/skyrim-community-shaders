include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/DynamicCubemaps.cpp" _source)
file(READ "${PROJECT_ROOT}/src/Features/DynamicCubemaps.h" _header)
extract_between("${_source}" "\ttemplate <class T>\n\tstd::unique_ptr<Buffer> CreateCubemapMipConstants"
    "\n\tconstexpr uint32_t kHighPriorityCubemapTaskBudget" cubemap_constants_helper.h)
extract_between("${_source}" "\tconstexpr uint32_t kHighPriorityCubemapTaskBudget"
    "\n\tconst Wetterness* GetActiveWetterness()" cubemap_cadence_constants.h)
extract_between("${_source}" "bool DynamicCubemaps::Irradiance("
    "\nvoid DynamicCubemaps::MarkCubemapRefreshHighPriority()" cubemap_stages.h)
extract_between("${_source}" "void DynamicCubemaps::MarkCubemapRefreshHighPriority()"
    "\nID3D11ShaderResourceView* DynamicCubemaps::GetPublishedCubemap(" cubemap_schedule.h)
extract_between("${_source}" "bool DynamicCubemaps::SetupCapturePublicationResources("
    "\nvoid DynamicCubemaps::SetupResources()" cubemap_resources.h)
extract_between("${_header}" "\tstatic constexpr uint32_t kPerformanceCubemapResolution"
    "\n\tconst std::string defaultDynamicCubeMapSavePath" cubemap_limits.h)
extract_between("${_header}" "\tstruct alignas(16) SpecularMapFilterSettingsCB"
    "\n\t// Reflection capture" cubemap_specular_members.h)
extract_between("${_header}" "\tstruct alignas(16) CaptureLightingState"
    "\n\tUtil::LazyShader<ID3D11ComputeShader> detectCaptureLightingCS" cubemap_lighting_members.h)
extract_between("${_header}" "\tbool realActiveReflections = false;"
    "\n\t// BC6H compression" cubemap_schedule_members.h)
extract_between("${_header}" "\tstruct alignas(16) BC6HEncodeCB"
    "\n\t// Editor window" cubemap_compression_members.h)
