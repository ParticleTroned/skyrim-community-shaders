if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
foreach(kind IN ITEMS page widget)
    if(kind STREQUAL "page")
        set(path "src/Menu/SettingsPage.cpp")
        set(marker "namespace MenuUI")
    else()
        set(path "src/Utils/Slider.cpp")
        set(marker "namespace Util::Widgets")
    endif()
    file(READ "${PROJECT_ROOT}/${path}" source)
    string(FIND "${source}" "${marker}" start)
    if(start LESS 0)
        message(FATAL_ERROR "Settings UI namespace is missing")
    endif()
    string(SUBSTRING "${source}" ${start} -1 body)
    file(WRITE "${OUTPUT_DIRECTORY}/settings_${kind}_under_test.h" "${body}")
endforeach()
file(READ "${PROJECT_ROOT}/src/Utils/UI.h" source)
string(FIND "${source}" "\tnamespace Widgets" start)
string(FIND "${source}" "\n\tvoid UpdateImGuiInput" end)
math(EXPR length "${end} - ${start}")
string(SUBSTRING "${source}" ${start} ${length} declarations)
string(FIND "${source}" "		inline ImVec4 SecondaryText()" color_start)
string(SUBSTRING "${source}" ${color_start} -1 color_rest)
string(FIND "${color_rest}" "
		}" color_end)
math(EXPR color_length "${color_end} + 4")
string(SUBSTRING "${color_rest}" 0 ${color_length} secondary_text)
file(WRITE "${OUTPUT_DIRECTORY}/settings_widget_declarations.h"
    "#pragma once\nnamespace Util { ${declarations} }")

file(READ "${PROJECT_ROOT}/src/Utils/UI.cpp" color_source)
string(FIND "${color_source}" "\t\tImVec4 Readiness(bool ready)" readiness_start)
string(FIND "${color_source}" "\t\tImVec4 Blend(" readiness_end)
math(EXPR readiness_length "${readiness_end} - ${readiness_start}")
string(SUBSTRING "${color_source}" ${readiness_start} ${readiness_length} readiness)

file(READ "${OUTPUT_DIRECTORY}/settings_page_under_test.h" page_body)
file(WRITE "${OUTPUT_DIRECTORY}/settings_page_under_test.h"
    "#include \"settings_widget_declarations.h\"\nnamespace Util::Color { ${secondary_text} ${readiness} }\n${page_body}")

file(READ "${PROJECT_ROOT}/src/Features/VolumetricLighting.cpp" source)
set(prefixes "")
foreach(method IN ITEMS DrawSettings)
    string(FIND "${source}" "void VolumetricLighting::${method}()" start)
    string(SUBSTRING "${source}" ${start} -1 rest)
    string(FIND "${rest}" "\n\tif (page.Is(\"coverage\"))" end)
    if(start LESS 0 OR end LESS 0)
        message(FATAL_ERROR "Volumetric lighting page preamble is missing")
    endif()
    string(SUBSTRING "${rest}" 0 ${end} prefix)
    string(APPEND prefixes "${prefix}}\n")
endforeach()
file(WRITE "${OUTPUT_DIRECTORY}/settings_lighting_pages_under_test.h" "${prefixes}")

include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/GrassOptimizations.cpp" grass_source)
extract_between("${grass_source}" "GrassPolicy::Settings GrassOptimizations::GetSettings() const" "bool GrassOptimizations::IsEnabled()" "settings_grass_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_grass_under_test.h" grass_methods)
extract_between("${grass_source}" "bool GrassOptimizations::SetSettings(" "void GrassOptimizations::SetEnabled(" "settings_grass_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_grass_under_test.h" grass_setter)
string(REPLACE "Util::Widgets::SliderFloat(" "TrackedGrassSlider(" grass_source "${grass_source}")
extract_between("${grass_source}" "void GrassOptimizations::DrawControls(" "#ifdef DEVBENCH_BRIDGE_ENABLED" "settings_grass_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_grass_under_test.h" grass_controls)
file(WRITE "${OUTPUT_DIRECTORY}/settings_grass_under_test.h" "${grass_methods}\n${grass_setter}\n${grass_controls}")
file(READ "${PROJECT_ROOT}/src/Features/LightLimitFix/ShadowCulling.cpp" source)
string(REPLACE "Util::Widgets::Checkbox(" "TrackedShadowCheckbox(" source "${source}")
string(REPLACE "Util::Widgets::SliderFloat(" "TrackedShadowSlider(" source "${source}")
string(REPLACE "Util::Widgets::SliderScalar(" "TrackedShadowScalar(" source "${source}")
extract_between("${source}" "\tvoid DrawSettings(Settings& settings, bool advanced)" "\tnlohmann::json Status(" "settings_shadow_culling_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/LightLimitFix.cpp" source)
string(REPLACE "Util::Widgets::Checkbox(" "TrackedShadowCheckbox(" source "${source}")
string(REPLACE "Util::Widgets::SliderInt(" "TrackedShadowInt(" source "${source}")
extract_between("${source}" "\t\tif (page.Is(\"shadows\")) {" "\n\t}\n\tauto shaderCache = globals::shaderCache;" "settings_llf_shadows_under_test.h")
string(REPLACE "void LightLimitFix::DrawContactShadowSettings(" "void LLFShadowsFixture::DrawContactShadowSettings(" source "${source}")
extract_between("${source}" "void LLFShadowsFixture::DrawContactShadowSettings(" "void LightLimitFix::DrawPerformanceSettings(" "settings_llf_contact_shadows_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/HostSettingsUI.cpp" source)
extract_between("${source}"
    "\tvoid DrawNeuralIntegerSetting("
    "\tvoid DrawNeuralRenderingSharedImageSettings("
    "settings_model_resolution_under_test.h")

# Exercise the production menu settings declaration and serializer with legacy inputs.
file(READ "${PROJECT_ROOT}/src/Menu.h" source)
string(FIND "${source}" "	struct Settings\n	{" start)
string(SUBSTRING "${source}" ${start} -1 rest)
string(FIND "${rest}" "\n	};" end)
math(EXPR length "${end} + 4")
string(SUBSTRING "${rest}" 0 ${length} declaration)
file(READ "${PROJECT_ROOT}/src/Menu.cpp" source)
string(FIND "${source}" "NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(\n	Menu::Settings," start)
string(SUBSTRING "${source}" ${start} -1 rest)
string(FIND "${rest}" ")" end)
math(EXPR length "${end} + 1")
string(SUBSTRING "${rest}" 0 ${length} serializer)
file(WRITE "${OUTPUT_DIRECTORY}/menu_settings_under_test.h"
    "struct Menu { struct ThemeSettings { float GlobalScale = 0; }; ${declaration} };\n${serializer}\n")
extract_between("${source}" "\tsettings.GlobalScale = MenuUI::Layout::SanitizeGlobalScale(" "\n\n\tif (settings.BackgroundShaderCompilationOnBoot)" "menu_zoom_load_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/menu_zoom_load_under_test.h" zoom_load)
file(APPEND "${OUTPUT_DIRECTORY}/menu_settings_under_test.h"
    "inline void RestoreMenuZoom(Menu::Settings& settings, const nlohmann::json& o_json) { ${zoom_load} }\n")

# Exercise RenderDoc toggle/load/default transitions without loading its runtime DLL.
file(READ "${PROJECT_ROOT}/src/Features/RenderDoc.cpp" source)
extract_between("${source}" "void RenderDoc::LoadSettings(" "void RenderDoc::ClearShaderCache(" "settings_renderdoc_under_test.h")
extract_between("${source}" "uint32_t RenderDoc::GetCaptureFrameCount()" "uint64_t RenderDoc::GetRequiredCaptureSpaceBytes()" "settings_renderdoc_frames_under_test.h")
file(READ "${PROJECT_ROOT}/src/State.cpp" source)
extract_between("${source}" "\t\tif (advanced.contains(\"Frame Annotations\")" "\t\tif (advanced.contains(\"Refraction Scale\")" "settings_annotations_under_test.h")

# Exercise shared external actions and the Stabilizer's draft guard with real ImGui.
file(READ "${PROJECT_ROOT}/src/Menu/FeatureListRenderer.cpp" source)
extract_between("${source}"
    "\tconstexpr float footerTextScale"
    "\tstruct FeatureBannerTexture"
    "settings_footer_under_test.h")
file(READ "${PROJECT_ROOT}/src/Menu/ExternalSettingsPage.h" source)
extract_between("${source}"
    "\tstruct SettingsAction"
    "\t/** Menu-only"
    "settings_external_actions_under_test.h")
file(READ "${PROJECT_ROOT}/src/Menu/StabilizerPage.cpp" source)
extract_between("${source}"
    "\tstd::string editorGroup"
    "\n}\n\nnamespace MenuUI"
    "settings_stabilizer_navigation_under_test.h")

# Exercise complete material-page draw paths with only game services substituted.
file(READ "${PROJECT_ROOT}/src/Utils/UI.cpp" source)
extract_between("${source}" "	bool UIntCheckbox(" "
	namespace" "settings_uint_checkbox_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/FoliageLighting.cpp" source)
extract_between("${source}" "void FoliageLighting::DrawFoliageScatteringSetting()" "void FoliageLighting::DrawPerformanceSettings" "settings_foliage_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/FoliageLighting.h" source)
extract_between("${source}" "	struct alignas(16) Settings" "	STATIC_ASSERT_ALIGNAS_16" "settings_foliage_fields_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/SubsurfaceScattering.cpp" source)
extract_between("${source}" "	void DrawHumanSkinControls(" "
	void ApplyClampedHumanSkinControls(" "settings_skin_controls_under_test.h")
extract_between("${source}" "void SubsurfaceScattering::DrawSettings()" "void SubsurfaceScattering::DrawPerformanceSettings" "settings_skin_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/SubsurfaceScattering.h" source)
extract_between("${source}" "	struct DiffusionProfile" "
	float CharacterLightingStrengthOriginal" "settings_skin_fields_under_test.h")

file(READ "${PROJECT_ROOT}/src/Utils/WinApi.cpp" source)
extract_between("${source}" "	bool OpenInShell(" "
	std::optional<REL::Version>" "settings_shell_under_test.h")
file(READ "${PROJECT_ROOT}/src/Menu/ProfilerRecordingUI.cpp" source)
extract_between("${source}" "		bool HasCurrentReport(" "
	}

	void Shutdown()" "settings_recording_files_under_test.h")
extract_between("${source}" "	bool OwnsFrameObserver()" "	bool HasPendingStart()" "settings_recording_owner_under_test.h")
extract_between("${source}" "	void Update()" "	void Draw()" "settings_recording_controls_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_recording_controls_under_test.h" controls)
string(REPLACE "ImGui::Button(" "TrackedRecordingButton(" controls "${controls}")
file(WRITE "${OUTPUT_DIRECTORY}/settings_recording_controls_under_test.h" "${controls}")
file(READ "${PROJECT_ROOT}/src/Menu/PerformanceTuningRenderer.cpp" source)
extract_between("${source}" "bool PerformanceTuningRenderer::HasActiveMeasurements()" "bool PerformanceTuningRenderer::HasExclusiveMeasurement()" "settings_measurement_ownership_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/ScreenshotFeature.cpp" source)
extract_between("${source}" "	MenuUI::ActionFeedback CaptureRequestFeedback(" "
}

void ScreenshotFeature::DrawSettings()" "settings_capture_feedback_under_test.h")

file(READ "${PROJECT_ROOT}/src/Menu/FeatureListRenderer.cpp" source)
string(FIND "${source}" "void FeatureListRenderer::DrawMenuVisitor::RenderReactiveConstraintWarningDialog()" warning_start)
if(warning_start LESS 0)
    message(FATAL_ERROR "Constraint warning dialog is missing")
endif()
string(SUBSTRING "${source}" ${warning_start} -1 warning_body)
string(REPLACE "ImGui::Selectable(" "TrackedSelectable(" warning_body "${warning_body}")
file(WRITE "${OUTPUT_DIRECTORY}/settings_constraint_warning_under_test.h" "${warning_body}")
extract_between("${source}" "void FeatureListRenderer::RenderPerformancePage(" "void FeatureListRenderer::SetSidebarVisible(" "settings_performance_navigation_under_test.h")

file(READ "${PROJECT_ROOT}/src/State.cpp" source)
extract_between("${source}" "\tvoid ApplyDefaultDisableAtBootSettings(" "\tfloat2 GetMainRenderTargetSize()" "settings_restore_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_restore_under_test.h" boot_settings)
extract_between("${source}" "bool State::CaptureSettingsSnapshot(" "void State::Load(" "settings_restore_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_restore_under_test.h" snapshot_settings)
file(WRITE "${OUTPUT_DIRECTORY}/settings_restore_under_test.h" "${boot_settings}\n${snapshot_settings}")
file(READ "${PROJECT_ROOT}/src/Menu/ProfilingRenderer.cpp" source)
extract_between("${source}" "bool ProfilingRenderer::RenderEnabledControl()" "void ProfilingRenderer::RenderStatistics(" "settings_profiling_enabled_under_test.h")
file(READ "${PROJECT_ROOT}/src/Menu/PerformanceTuningRenderer.cpp" source)
extract_between("${source}" "\tvoid RenderMetricCounter(" "\tvoid RenderMeasurementStatus(" "settings_performance_counters_under_test.h")

extract_between("${source}" "void PerformanceTuningRenderer::RenderFeaturePerformanceCounters(" "void PerformanceTuningRenderer::RenderMeasurementSuite(" "settings_performance_preview_under_test.h")

file(READ "${PROJECT_ROOT}/src/Menu/SettingsActions.cpp" source)
string(FIND "${source}" "namespace MenuUI" start)
string(SUBSTRING "${source}" ${start} -1 body)
file(WRITE "${OUTPUT_DIRECTORY}/settings_global_actions_under_test.h" "${body}")

file(READ "${PROJECT_ROOT}/src/State.cpp" source)
extract_between("${source}" "\tstd::vector<std::string> SaveUserOverrides(" "\tstd::string JoinSettingLayerNames(" "feature_settings_save_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/feature_settings_save_under_test.h" overrides)
extract_between("${source}" "bool State::SaveFirstTimeSetupSettings(" "bool State::ValidateCache(" "feature_settings_save_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/feature_settings_save_under_test.h" save)
file(WRITE "${OUTPUT_DIRECTORY}/feature_settings_save_under_test.h" "${overrides}\n${save}")
foreach(feature IN ITEMS DynamicCubemaps Upscaling)
    file(READ "${PROJECT_ROOT}/src/Features/${feature}.cpp" native_source)
    extract_between("${native_source}" "void ${feature}::OnSettingsSaved()" "\n}\n" "native_settings_save_under_test.h")
    file(READ "${OUTPUT_DIRECTORY}/native_settings_save_under_test.h" native_save)
    file(APPEND "${OUTPUT_DIRECTORY}/feature_settings_save_under_test.h" "\n${native_save}\n}\n")
endforeach()

file(READ "${PROJECT_ROOT}/src/Menu/AdaptiveBalancePresets.cpp" source)
string(FIND "${source}" "namespace MenuUI::AdaptiveBalancePresets" start)
string(SUBSTRING "${source}" ${start} -1 body)
string(REPLACE "ImGui::Button(" "TrackedPresetButton(" body "${body}")
string(REPLACE "ImGui::InputTextWithHint(" "TrackedPresetNameInput(" body "${body}")
file(WRITE "${OUTPUT_DIRECTORY}/settings_adaptive_presets_under_test.h" "${body}")
file(READ "${PROJECT_ROOT}/src/Menu/ProfileExchange.cpp" exchange_source)
string(FIND "${exchange_source}" "namespace MenuUI" exchange_start)
string(SUBSTRING "${exchange_source}" ${exchange_start} -1 exchange_body)
string(REPLACE "ImGui::Button(" "TrackedPresetButton(" exchange_body "${exchange_body}")
file(APPEND "${OUTPUT_DIRECTORY}/settings_adaptive_presets_under_test.h" "\n${exchange_body}")


# Exercise shared warning/error routing through the production notice functions.
extract_between("${color_source}" "\t\tstatic void PageNoticeV(" "#undef UTIL_TEXT_WRAPPED" "settings_notices_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_notices_under_test.h" notices)
string(REGEX REPLACE "\n[\t ]+UTIL_TEXT[^\n]+" "" notices "${notices}")
file(WRITE "${OUTPUT_DIRECTORY}/settings_notices_under_test.h" "namespace Util::Text {\n${notices}\n#undef UTIL_TEXT_WRAPPED\n}\n")

file(READ "${PROJECT_ROOT}/src/Menu/PerformanceResultsUI.cpp" source)
extract_between("${source}" "\t\tvoid ContextLine(" "\n\t}\n\n\tvoid Draw()" "settings_results_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/settings_results_under_test.h" body)
file(WRITE "${OUTPUT_DIRECTORY}/settings_results_under_test.h" "namespace MenuUI::PerformanceResultsPage { namespace {\n${body}\n} }\n")

# Exercise Advanced Skin's production serialization, controls and shared page layout.
file(READ "${PROJECT_ROOT}/src/Features/Skin.h" source)
extract_between("${source}" "	struct Settings
" "
	struct alignas(16) SkinData" "settings_advanced_skin_fields_under_test.h")
file(READ "${PROJECT_ROOT}/src/Features/Skin.cpp" source)
extract_between("${source}" "namespace
{" "
std::pair<std::string, std::vector<std::string>> Skin::GetFeatureSummary()" "settings_advanced_skin_metadata_under_test.h")
extract_between("${source}" "void Skin::LoadSettings(" "
void Skin::DrawPerformanceSettings(" "settings_advanced_skin_save_under_test.h")
string(REPLACE "Util::Widgets::Checkbox(" "TrackedShadowCheckbox(" source "${source}")
string(REPLACE "Util::Widgets::SliderFloat(" "TrackedShadowSlider(" source "${source}")
extract_between("${source}" "void Skin::DrawSettings()" "
Skin::SkinData Skin::GetCommonBufferData()" "settings_advanced_skin_under_test.h")

file(READ "${PROJECT_ROOT}/src/Menu.cpp" ui_preference_source)
extract_between("${ui_preference_source}" "bool Menu::SetUIPreferences(" "void Menu::OpenMenu(" "ui_preferences_under_test.h")
