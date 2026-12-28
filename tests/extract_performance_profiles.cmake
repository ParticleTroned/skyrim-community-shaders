if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Menu/PerformancePage.cpp" source)
extract_between("${source}" "\t\tusing json = nlohmann::json;" "\t\tvoid DrawPresets()" "profile_helpers.h")
extract_between("${source}" "\tvoid QueueAutomaticDefaults(" "\tvoid Save(nlohmann::json&" "profile_startup.h")
extract_between("${source}" "\tvoid Save(nlohmann::json&" "\tSettingsFooter FeatureEditFooter()" "profile_actions.h")
file(READ "${OUTPUT_DIRECTORY}/profile_helpers.h" helpers)
file(READ "${OUTPUT_DIRECTORY}/profile_actions.h" actions)
file(READ "${OUTPUT_DIRECTORY}/profile_startup.h" startup)
file(WRITE "${OUTPUT_DIRECTORY}/performance_profile_actions_under_test.h"
    "namespace MenuUI::PerformancePage { namespace {\n${helpers}\n}\n${startup}\n${actions}\n}\n")

file(READ "${PROJECT_ROOT}/src/Menu/PerformanceTuningRenderer.cpp" source)
extract_between("${source}" "\tconst char* GetFeatureToggleBlockReason(" "\tPerformanceQuickScan::RenderConfiguration CaptureQuickScanRenderConfiguration(" "performance_feature_toggle_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/performance_feature_toggle_under_test.h" toggle_guard)
extract_between("${source}" "\tbool SetRuntimeFeatureEnabled(" "\tbool StartNextFeatureCostBatchMeasurement(" "performance_feature_toggle_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/performance_feature_toggle_under_test.h" toggle_body)
file(WRITE "${OUTPUT_DIRECTORY}/performance_feature_toggle_under_test.h" "${toggle_guard}\n${toggle_body}")
extract_between("${source}" "const char* PerformanceTuningRenderer::GetFeatureToggleFailureReason(" "void PerformanceTuningRenderer::RenderFeatureEnabledControl(" "performance_feature_toggle_failure.h")
file(READ "${OUTPUT_DIRECTORY}/performance_feature_toggle_failure.h" failure_accessor)
file(APPEND "${OUTPUT_DIRECTORY}/performance_feature_toggle_under_test.h" "\n${failure_accessor}")
extract_between("${source}" "bool PerformanceTuningRenderer::ApplyFeatureSettingsTransaction(" "json PerformanceTuningRenderer::CaptureFeatureToggleHistory(" "performance_feature_transaction_under_test.h")

file(READ "${PROJECT_ROOT}/src/Features/ScreenSpaceGI.h" ssgi_header)
file(READ "${PROJECT_ROOT}/src/Features/ScreenSpaceGI.cpp" ssgi_source)
extract_between("${ssgi_source}" "\tbool ApproximatelyEqual(" "\tvoid ClampSampleCounts(" "ssgi_preset_functions.h")
extract_between("${ssgi_source}" "std::vector<std::string> ScreenSpaceGI::GetPerformancePresetNames()" "void ScreenSpaceGI::SetGIEnabled(" "ssgi_preset_methods.h")
file(READ "${OUTPUT_DIRECTORY}/ssgi_preset_methods.h" preset_methods)
file(READ "${OUTPUT_DIRECTORY}/ssgi_preset_functions.h" preset_functions)
include("${PROJECT_ROOT}/tests/extract_ssgi_settings_reload.cmake")
file(WRITE "${OUTPUT_DIRECTORY}/ssgi_presets_under_test.h"
    "namespace SsgiPresetTest { using uint = unsigned int; using float2 = std::array<float, 2>; using json = nlohmann::json;
namespace REL { struct Module { static inline bool vr = false; static bool IsVR() { return vr; } }; }
struct ScreenSpaceGI : ::Feature {
    ScreenSpaceGI() : Feature(\"ScreenSpaceGI\") {}
#include \"ssgi_settings.h\"
    Util::RuntimeToggle runtimeToggle{ !REL::Module::IsVR() };
    bool recompileFlag = false;
    std::atomic_bool queuedResetHistory{ false };
    bool IsEnabledRequested() const { return runtimeToggle.Get(); }
    void SetEnabled(bool value) { runtimeToggle.Set(value); }
    bool IsPerformanceToggleEnabled() const override { return IsEnabledRequested(); }
    void SetPerformanceToggleEnabled(bool value) override { SetEnabled(value); }
    void SaveBaseSettings(json& value) override { SaveSettings(value); }
    void LoadSettings(json&) override;
    void SaveSettings(json&) override;
    void SetGIEnabled(bool);
    void SetGIResourcesRequested(bool);
    void SetFoveationEnabled(bool);
    void SetPerformanceCostMeasurementEnabled(bool);
    json CapturePerformanceCostMeasurementState() const override;
    void RestorePerformanceCostMeasurementState(const json&);
    std::vector<std::string> GetPerformancePresetNames() const override;
    std::string GetPerformancePresetName() const override;
    bool ApplyPerformancePreset(std::string_view) override;
    std::string_view ResolveAutomaticPerformancePreset(std::string_view) const override;
};
#include \"ssgi_settings_json.h\"
namespace globals::features { struct Upscaling {
    bool loaded = true, maskActive = true;
    struct ActiveUpscalingFoveatedProfile {
        bool available;
        float sharedVisibleScale = .8f, sharedVisibleFeather = 0.0f, centerHorizontalScale = 1.0f;
        std::array<float2, 2> centerOffsets{};
    };
    ActiveUpscalingFoveatedProfile GetActiveUpscalingFoveatedProfile() const { return { maskActive }; }
} upscaling; }
using Upscaling = globals::features::Upscaling;
void ClearScreenSpaceGIProfilerTimersIfDisabled(bool, const ScreenSpaceGI::Settings&) {}
#include \"ssgi_settings_reload.h\"
${preset_functions}\n${preset_methods}\n}\n")

file(READ "${PROJECT_ROOT}/src/Features/VR.cpp" vr_source)
extract_between("${vr_source}" "bool VR::IsPerformanceToggleEnabled() const" "bool VR::IsPerformanceCostMeasurementEnabled() const" "vr_profile_toggle_under_test.h")

file(READ "${PROJECT_ROOT}/src/Menu/FeaturePresets.cpp" preset_source)
string(FIND "${preset_source}" "namespace MenuUI::FeaturePresets" preset_start)
if(preset_start LESS 0)
    message(FATAL_ERROR "Feature preset implementation is missing")
endif()
string(SUBSTRING "${preset_source}" ${preset_start} -1 preset_body)
file(WRITE "${OUTPUT_DIRECTORY}/feature_presets_under_test.h" "${preset_body}")
