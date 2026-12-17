include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/TerrainBlending.cpp" _source)
file(READ "${PROJECT_ROOT}/src/Features/TerrainBlending.h" _header)
extract_between("${_source}" "\tstruct EngineHookTechniqueOverrideState"
    "\n}\n\nvoid TerrainBlending::DrawSettings()" terrain_blending_helpers.h)
extract_between("${_source}" "\tstruct DepthOverrideCacheEntry"
    "\n\t// Engine-hook override map" terrain_blending_depth_cache.h)
extract_between("${_source}" "void TerrainBlending::OnBeginTechnique("
    "\nID3D11VertexShader* TerrainBlending::GetTerrainOffsetVertexShader()" terrain_blending_hooks.h)
extract_between("${_source}" "void TerrainBlending::TerrainShaderHacks()"
    "\nvoid TerrainBlending::ResetDepth()" terrain_blending_depth_binding.h)
extract_between("${_source}" "void TerrainBlending::ResetTerrainDepth()"
    "\nvoid TerrainBlending::BlendPrepassDepths()" terrain_blending_depth_restore.h)
extract_between("${_source}" "void TerrainBlending::SetupResources()"
    "\tauto renderer = globals::game::renderer;" terrain_blending_reset.h)
file(APPEND "${OUTPUT_DIRECTORY}/terrain_blending_reset.h" "}\n")
extract_between("${_source}" "\tDepthBlendCB depthBlendData{};"
    "\n\tcontext->OMSetRenderTargets" terrain_blending_upload.h)
extract_between("${_header}" "\tstruct alignas(16) DepthBlendCB"
    "\n\tSettings settings;" terrain_blending_payload.h)
extract_between("${_header}" "private:\n\tuint32_t uploadedDepthBlendWidth"
    "\n};" terrain_blending_storage.h)
file(READ "${PROJECT_ROOT}/src/Buffer.h" _buffer)
extract_between("${_buffer}" "namespace detail\n{"
    "\n#define STATIC_ASSERT_ALIGNAS_16" terrain_blending_buffer_naming.h)
extract_between("${_buffer}" "static constexpr std::uint32_t GetCBufferSize("
    "template <typename T>\nD3D11_BUFFER_DESC StructuredBufferDesc(UINT" terrain_blending_buffer.h)
