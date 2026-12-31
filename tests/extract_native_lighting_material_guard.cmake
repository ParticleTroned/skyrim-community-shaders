if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()

file(READ "${PROJECT_ROOT}/src/Hooks.cpp" _hooks)
file(READ "${PROJECT_ROOT}/src/Utils/Game.h" _game)
file(READ "${PROJECT_ROOT}/src/Utils/D3D.h" _d3d)
file(READ "${PROJECT_ROOT}/src/ShaderCache.h" _shader_cache)
file(READ "${PROJECT_ROOT}/src/TruePBR.cpp" _pbr)
file(
    READ
        "${PROJECT_ROOT}/extern/CommonLibSSE-NG/include/RE/B/BSLightingShader.h"
    _lighting_shader
)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")

function(extract_between source start end output)
    string(FIND "${source}" "${start}" _start)
    if(_start EQUAL -1)
        message(FATAL_ERROR "Lighting material guard test cannot find ${start}")
    endif()
    string(SUBSTRING "${source}" ${_start} -1 _remaining)
    string(FIND "${_remaining}" "${end}" _end)
    if(_end LESS_EQUAL 0)
        message(FATAL_ERROR "Lighting material guard test cannot find ${end}")
    endif()
    string(SUBSTRING "${_remaining}" 0 ${_end} _extracted)
    set(${output} "${_extracted}" PARENT_SCOPE)
endfunction()

extract_between(
    "${_shader_cache}" "enum class LightingShaderTechniques"
    "enum class BloodSplatterShaderTechniques" _lighting_types
)
extract_between(
    "${_lighting_shader}" "enum class TechniqueFlag"
    "};" _lighting_technique
)
extract_between(
    "${_lighting_shader}" "static constexpr std::uint32_t kTechniqueIDBase"
    ";" _lighting_technique_base
)
file(
    WRITE "${OUTPUT_DIRECTORY}/native_lighting_material_types_under_test.h"
    "namespace SIE { struct ShaderCache {\n${_lighting_types}\n}; }\n"
    "namespace RE { struct BSLightingShader : BSShader {\n${_lighting_technique}};\n"
    "${_lighting_technique_base};\n"
    "uint32_t unk90 = 0;\nuint32_t currentRawTechnique = 0;\n}; }\n"
)
extract_between(
    "${_pbr}" "bool TruePBR::UsesCustomMaterialSetup("
    "bool TruePBR::BSLightingShader_SetupMaterial(" _custom_setup
)
file(
    WRITE "${OUTPUT_DIRECTORY}/native_lighting_material_pbr_under_test.h"
    "${_custom_setup}"
)
extract_between(
    "${_pbr}" "static bool IsPBRObjectTechnique("
    "struct BSLightingShaderProperty_GetRenderPasses" _material_techniques
)
file(APPEND "${OUTPUT_DIRECTORY}/native_lighting_material_pbr_under_test.h"
    "${_material_techniques}")
extract_between(
    "${_pbr}" "bool TruePBR::BSLightingShader_SetupMaterial("
    "auto shadowState = globals::game::shadowState;" _setup_admission
)
string(
    FIND "${_setup_admission}"
    "if (UsesCustomMaterialSetup(shader->currentRawTechnique))"
    _shared_admission
)
string(
    FIND "${_setup_admission}"
    "ShaderConstants::LightingPS::Get()"
    _first_resource_read
)
if(
    _shared_admission EQUAL -1
    OR _first_resource_read LESS_EQUAL _shared_admission
)
    message(
        FATAL_ERROR
        "PBR setup must check shared ownership before reading graphics resources"
    )
endif()

# End at the last tested hook so unrelated profiling guards cannot truncate extraction.
extract_between(
    "${_hooks}" "enum class VRLightingMaterialRejection"
    "void DrawRenderPassImmediately(" _guard
)
extract_between(
    "${_hooks}" "void DrawRenderPassImmediately(" "\n\t}\n" _draw_entry
)
file(
    WRITE "${OUTPUT_DIRECTORY}/native_lighting_material_guard_under_test.h"
    "${_guard}${_draw_entry}\n\t}\n"
)
extract_between(
    "${_game}" "[[nodiscard]] inline bool IsLikelyValidPointer("
    "inline constexpr float DirectionalLightDiscontinuityThreshold" _pointer
)
extract_between(
    "${_d3d}" "constexpr int GetRenderTargetCount()"
    "constexpr int GetDepthStencilCount()" _count
)
extract_between(
    "${_d3d}" "[[nodiscard]] constexpr bool IsValidRenderTargetIndex("
    "HRESULT SaveTextureToFile(" _index
)
file(
    WRITE "${OUTPUT_DIRECTORY}/native_lighting_material_utilities_under_test.h"
    "${_pointer}\n${_count}\n${_index}"
)

file(READ "${PROJECT_ROOT}/src/Features/LightLimitFix.cpp" _particle)
file(READ "${PROJECT_ROOT}/src/Features/TerrainBlending.cpp" _terrain)
extract_between(
    "${_particle}" "bool LightLimitFix::CheckParticleLights("
    "bool LightLimitFix::AddParticleLight(" _particle_routing
)
extract_between(
    "${_terrain}" "TerrainBlending::RenderPassImmediatelyAction TerrainBlending::OnRenderPassImmediately("
    "void TerrainBlending::Hooks::BSUtilityShader_SetupGeometry::thunk(" _terrain_routing
)
file(
    WRITE "${OUTPUT_DIRECTORY}/render_pass_admission_routing_under_test.h"
    "${_particle_routing}\n${_terrain_routing}"
)
