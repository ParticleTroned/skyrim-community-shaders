if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/ShaderCache.h" _header)
file(READ "${PROJECT_ROOT}/src/ShaderCache.cpp" _source)
file(READ "${PROJECT_ROOT}/src/ShaderCacheSmartClear.cpp" _capture)
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/HostPasses.cpp" _upscaling)
file(READ "${PROJECT_ROOT}/src/State.cpp" _state)
file(READ "${PROJECT_ROOT}/src/Features/GrassOptimizations.cpp" _grass)
extract_between("${_grass}" "void GrassOptimizations::GenerateShaderPermutations("
    "GrassPolicy::Settings GrassOptimizations::GetSettings()" "shader_grass_prewarm.h")
extract_between("${_header}" "enum class GrassShaderTechniques"
    "enum class ParticleShaderTechniques" "shader_grass_variants.h")
extract_between("${_source}" "void ShaderCache::PrewarmRuntimeShaderVariants("
    "void ShaderCache::PrewarmDeferredPixelShaders(" "shader_runtime_prewarm.h")
extract_between("${_state}" "case RE::BSShader::Type::Lighting:"
    "case RE::BSShader::Type::Grass:" "shader_lighting_lookup.h")
extract_between(
    "${_header}" "\tenum class ShaderClass" "\n}"
    "shader_task_declarations.h"
)
extract_between(
    "${_header}" "struct TaskPriorityLess" "\nnamespace SIE"
    "shader_task_comparison.h"
)
extract_between(
    "${_header}" "\t\tstruct ActiveShaderInfo" "\n\t\tHANDLE managementThread"
    "shader_capture_declarations.h"
)
extract_between(
    "${_header}" "\t\tstd::atomic<uint32_t> activeShaderCaptureFramesRemaining"
    "\n\t\tstruct hlslRecord" "shader_capture_state.h"
)
extract_between(
    "${_source}" "\tsize_t ShaderCompilationTask::GetId() const"
    "\n\tstd::string ShaderCompilationTask::GetString() const"
    "shader_task_identity_under_test.h"
)
extract_between(
    "${_source}" "\tvoid CompilationSet::Add("
    "\n\tvoid CompilationSet::Complete(" "shader_queue_add_under_test.h"
)
extract_between(
    "${_source}" "\tShaderCompilationEstimate::Category ShaderCompilationTask::GetEstimateCategory() const"
    "\n\tstd::optional<ShaderCompilationTask> CompilationSet::WaitTake(" "shader_estimate_category.h"
)
extract_between(
    "${_header}" "\t\tuint64_t LiveGeneration("
    "\n\t\tvoid Clear();" "shader_queue_generation.h"
)
extract_between(
    "${_source}" "\tvoid CompilationSet::ClearTypeLocked("
    "\n\tvoid CompilationSet::Forget(" "shader_queue_clear_type.h"
)
extract_between(
    "${_source}" "\tstd::optional<ShaderCompilationTask> CompilationSet::WaitTake("
    "\n\tvoid CompilationSet::ReleaseDispatchSlot(" "shader_queue_dispatch.h"
)
extract_between(
    "${_source}" "\tvoid CompilationSet::ReleaseDispatchSlot("
    "\n\tvoid CompilationSet::Add(" "shader_queue_release_slot.h"
)
extract_between(
    "${_source}" "\tvoid ShaderCache::TrackActiveShader("
    "\n\tvoid ShaderCache::ResetFrameShaderTracking("
    "shader_capture_tracking_under_test.h"
)
extract_between(
    "${_source}" "\ttemplate <typename ShaderType, typename MutexType>"
    "\n\tvoid ShaderCache::DeleteScopedDiskCacheEntries("
    "shader_eviction_under_test.h"
)
extract_between(
    "${_capture}" "\tbool ShaderCache::IsTrackingActiveShaders() const"
    "\n}" "shader_capture_under_test.h"
)

extract_between(
    "${_header}" "\t\tstatic constexpr uint32_t GetCharacterCategoryFlag("
    "\n\t\tRE::BSGraphics::PixelShader* GetPixelShader("
    "shader_category_flag.h"
)
extract_between(
    "${_source}" "\tvoid ShaderCache::PrewarmDeferredPixelShaders("
    "\n\tRE::BSGraphics::PixelShader* ShaderCache::GetPixelShader("
    "shader_category_prewarm.h"
)
extract_between(
    "${_upscaling}" "\tNeuralRendering::CharacterSettings BuildConfiguredCharacterSettings("
    "\n\tNeuralRendering::CharacterSettings BuildCharacterSettings("
    "shader_category_configured.h"
)
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/HostRouting.cpp" _upscaling)
extract_between(
    "${_upscaling}" "bool Upscaling::NeedsCharacterCategoryShaders() const"
    "\nbool Upscaling::IsCharacterNeuralRenderingRouteRequested() const"
    "shader_category_demand.h"
)

file(READ "${PROJECT_ROOT}/src/TruePBR.cpp" _pbr)
extract_between("${_pbr}" "struct BSLightingShader_GetPixelTechnique"
    "void SetupPBRLandscapeTextureParameters(" "shader_pbr_pixel_technique.h")
extract_between(
    "${_header}" "enum class LightingShaderTechniques"
    "enum class BloodSplatterShaderTechniques" "shader_pbr_lighting_flags.h"
)
extract_between(
    "${_header}" "enum class UtilityShaderFlags"
    "// Shader blocking data" "shader_pbr_utility_flags.h"
)
extract_between(
    "${_pbr}" "namespace Permutations"
    "struct ExtendedRendererState" "shader_pbr_prewarm.h"
)
extract_between(
    "${_source}" "const bool precompile = a_lookup == PixelShaderLookup::Precompile;"
    "auto state = globals::state;" "shader_prewarm_lookup_gate.h"
)
extract_between(
    "${_source}" "compilationSet.Add({ ShaderClass::Pixel, shader, descriptor, precompile });"
    "} else if" "shader_prewarm_lookup_queue.h"
)
extract_between(
    "${_source}" "bool ShaderCache::SetBackgroundCompilation("
    "static const std::filesystem::path& DiskCachePath()" "shader_background_mode.h"
)
