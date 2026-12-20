"""Extract production adjustment methods for a test with simulated engine state."""

import argparse
from pathlib import Path


def between(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


def function(source, signature):
    begin = source.index(signature)
    brace = source.index("{", begin)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[begin:end] + "\n"


def extract(root, output):
    def read(name):
        return (root / "src/Features" / name).read_text(encoding="utf-8-sig")

    header = read("AdaptiveBrightness.h")
    source = read("AdaptiveBrightness.cpp")
    linear = read("LinearLighting.h")
    bloom = read("Bloom.cpp")
    water = read("WaterAppearance.cpp")
    menu = (root / "src/MenuDevBenchBridge.cpp").read_text(encoding="utf-8-sig")
    migrations = (root / "src/SettingsMigrations.cpp").read_text(encoding="utf-8-sig")
    state = (root / "src/State.cpp").read_text(encoding="utf-8-sig")
    state_header = (root / "src/State.h").read_text(encoding="utf-8-sig")
    output.mkdir(parents=True, exist_ok=True)
    (output / "adaptive_balance_travel_members.h").write_text(
        between(header, "\tstd::atomic_bool locationTeleportPending", "\tstd::string locationOverrideEditKey"), encoding="utf-8")
    (output / "adaptive_balance_travel_under_test.h").write_text(
        between(source, "\tconst char* GetCellEditorIDError(", "\tvoid DrawTableWrappedText(")
        + between(source, "const char* AdaptiveBrightness::GetLocationTeleportBlockReason()", "void AdaptiveBrightness::DrawPresets()"), encoding="utf-8")
    (output / "adaptive_balance_travel_ui_under_test.h").write_text(
        between(source, "\t\t\tconst float teleportButtonSize", "\n\t\t\tImGui::TableSetColumnIndex(4)"), encoding="utf-8")
    (output / "adaptive_balance_travel_menu_under_test.h").write_text(
        between(menu, '\t\tif (action == "adaptive_balance_locations"', '\t\tif (action == "request_dynamic_cubemap_refresh")'), encoding="utf-8")
    (output / "linear_lighting_members.h").write_text(
        between(linear, "\tstruct Settings", "\tstruct alignas(16) PerFrameData"), encoding="utf-8")
    (output / "adaptive_balance_effect_permutation_members.h").write_text(
        between(state_header, "\tenum class ExtraShaderDescriptors", "\tbool inWorld"), encoding="utf-8")
    (output / "adaptive_balance_members.h").write_text(
        between(header, "\tenum class Profile", "\tstruct LocationOverrideTarget")
        + between(header, "\tstruct Settings", "\tstruct alignas(16) VanillaPointLightData")
        + between(header, "\tstruct EffectiveLinearLightingSettings", "\tstatic constexpr std::size_t kInvalidLocationOverrideIndex")
        + between(header, "\tmutable float smoothedWaterWindSpeed", "\n\tvirtual void DrawSettings()")
        + between(header, "\tvirtual bool SupportsPerformanceCostMeasurement()", "\n\tvirtual void LoadSettings").replace(" override", "")
        + between(header, "\tstruct ActiveProfileBlend", "\tProfile GetInteriorProfile()")
        + between(header, "\tusing WeatherColorLayer", "\tvoid RegisterWeatherColorReaders").replace("std::mutex", "TestWeatherMutex"), encoding="utf-8")
    weather_hook = source[source.index("\tstruct Sky_GetFog\n"):]
    (output / "adaptive_balance_weather_hook_under_test.h").write_text(
        function(weather_hook, "\t\tstatic void thunk("), encoding="utf-8")
    bodies = [
        "struct WaterHorizonRenderer { " + between(read("WaterHorizonRenderer.h"), "\tstatic constexpr float MaxHazeDegrees", "\n") + " };\n",
        function(state, "void State::UpdateSkyShaderPermutation(").replace("State::", "globals::State::"),
        function(state, "void State::UpdateEffectShaderPermutation(").replace("State::", "globals::State::"),
        between(source, "AdaptiveBrightness::ProfileSettings AdaptiveBrightness::ProfileSettings::AdjustmentDefaults()", "namespace"),
        between(source, "\tconstexpr float kBrightnessMin", "\tconstexpr std::size_t kMaxOverrideHierarchyDepth"),
        function(source, "\tbool UsesClassifiedPointLightMultipliers("),
        between(source, "\tfloat SafeFinite(", "\tfloat WrapHour("),
        between(source, "\tvoid SanitizeWaterWindSettings(AdaptiveBrightness::WaterWindSettings& a_settings)\n", "\tvoid NormalizeBaseSettings("),
        function(source, "\tvoid ClampProfileSettings("),
        function(migrations, "bool SettingsMigrations::MigrateCloudProfileSettings("),
        function(migrations, "bool SettingsMigrations::MigrateCloudSettingsLayer("),
        function(source, "\tvoid MigrateLegacyProfileLighting("),
        function(menu, "\tdouble AdaptiveBalanceAppearanceBound("),
        function(menu, "\tjson BuildAdaptiveBalanceAppearanceSchema("),
        function(menu, "\tjson BuildAdaptiveBalanceGodraySchema("),
        function(menu, "\tstd::string ValidateAdaptiveBalanceVisuals("),
        function(source, "bool AdaptiveBrightness::IsRuntimeAvailable()"),
        function(source, "void AdaptiveBrightness::SetEnabled("),
        function(source, "void AdaptiveBrightness::SetPerformanceCostMeasurementEnabled("),
        function(source, "bool AdaptiveBrightness::IsRuntimeEnabled()"),
        function(source, "float AdaptiveBrightness::GetEffectiveVolumetricClarity()"),
        function(source, "VolumetricLightingTuning::Profile AdaptiveBrightness::GetEffectiveGodrayProfile("),
        function(source, "float AdaptiveBrightness::GetEffectiveMoonReflectionStrength()"),
        between(source, "constexpr std::array weatherColorTypes", "std::array<WeatherColorGrading::Grade, 5> GetWeatherColorGrades"),
        function(source, "std::array<WeatherColorGrading::Grade, 5> GetWeatherColorGrades"),
        function(source, "AdaptiveBrightness::ProfileSettings WeatherColorProfile"),
        function(source, "RE::NiColor BlendWeatherColor"),
        function(source, "void AdaptiveBrightness::RegisterWeatherColorReaders"),
        function(source, "void AdaptiveBrightness::OnWeatherTransitionUpdated"),
        function(source, "std::optional<std::array<RE::NiColor, 5>> AdaptiveBrightness::GetCorrectedWeatherColors"),
        function(source, "void AdaptiveBrightness::RegisterWeatherVariables()"),
        function(source, "const AdaptiveBrightness::ProfileSettings* AdaptiveBrightness::GetActiveWeatherProfile()"),
        between(source, "LinearLighting::Settings AdaptiveBrightness::GetNeutralLinearLightingSettings()", "void AdaptiveBrightness::UpdateVanillaPointLightData("),
        between(bloom, "\tconstexpr float kEnhancementIntensityMax", "\tvoid DrawTooltip("),
        function(bloom, "\tvoid SanitizeProfileWithDefaults("),
        function(bloom, "Bloom::Profile Bloom::GetPresetProfile("),
        function(bloom, "void Bloom::SanitizePresets("),
        function(bloom, "void Bloom::SelectPreset("),
        function(bloom, "void Bloom::ResetPreset("),
        function(bloom, "Bloom::Settings Bloom::GetCommonBufferData("),
        function(bloom, "Bloom::Profile Bloom::LerpProfiles("),
        function(bloom, "void Bloom::SanitizeProfile("),
        between(water, "\tconstexpr float kWaterBrightnessMin", "\tvoid DrawTooltip("),
        function(water, "\tbool HasIdentityValues("),
        water[water.index("WaterAppearance::Settings WaterAppearance::GetCommonBufferData("):],
    ]
    (output / "adaptive_balance_under_test.h").write_text("\n".join(bodies), encoding="utf-8")
    (output / "adaptive_balance_point_lights_under_test.h").write_text(
        between(source, "\tconstexpr uint32_t kMaxVanillaPointLights", "\tconstexpr float kBrightnessMin")
        + function(source, "void AdaptiveBrightness::UpdateVanillaPointLightData("), encoding="utf-8")
    (output / "adaptive_balance_point_light_members.h").write_text(
        between(header, "\tstruct alignas(16) VanillaPointLightData", "\tstruct EffectiveLinearLightingSettings"), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    extract(args.source_dir, args.output_dir)
