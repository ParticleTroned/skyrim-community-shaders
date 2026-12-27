#include "PerformancePage.h"

#include "ExternalSettingsPage.h"
#include "Feature.h"
#include "FeatureListRenderer.h"
#include "FeaturePresets.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "Menu.h"
#include "PerformanceProfiles.h"
#include "PerformanceTuningController.h"
#include "PerformanceTuningRenderer.h"
#include "Presets/LookPack.h"
#include "Presets/LookProfileState.h"
#include "Presets/LookProfiles.h"
#include "Presets/PerformancePolicy.h"
#include "ProfileExchange.h"
#include "SceneSettingsManager.h"
#include "SettingsActions.h"
#include "SettingsPage.h"
#include "SettingsSearch.h"
#include "SettingsSerialization.h"
#include "State.h"
#include "Utils/FileSystem.h"
#include "Utils/HardwareProfile.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/UI.h"
#include "WeatherManager.h"
#include "WeatherVariableRegistry.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace MenuUI::PerformancePage
{
	namespace
	{
		ProfileExchangeState exchange;
		using json = nlohmann::json;
		PerformanceProfiles::UserProfile user;
		int selectedProfile = 4;
		std::string activeProfile;
		bool pendingAutomaticDefaults = false;
		ActionFeedback feedback;
		json includedFeatureChoices;
		bool includedFeaturesOpen = false;
		Feature* editedFeature = nullptr;
		json editBaseline;
		json editToggleHistory;
		json editPresetSelections;

		Feature* FindFeature(std::string_view a_name)
		{
			for (auto* feature : Feature::GetFeatureList())
				if (feature->GetShortName() == a_name)
					return feature;
			return nullptr;
		}

		bool UpscalingAllowedForVisuals(Upscaling& upscaling, Upscaling::UpscaleMethod method, uint32_t quality)
		{
			const auto renderScale = upscaling.GetVRRenderScaleModePreference();
			if (!upscaling.IsNeuralRenderingUpscalingProfileAllowed(method, quality, renderScale))
				return false;
			if (!Presets::LookProfiles::Get().ControlsFeatureSwitch("NeuralRendering"))
				return true;
			const auto* neural = FindFeature("NeuralRendering");
			return !neural || !neural->IsPerformanceToggleEnabled() ||
			       !upscaling.GetNeuralRenderingUpscalingProfileBlocker(upscaling.GetNeuralRenderingMode(), method, quality, renderScale);
		}

		bool IsEnabledAtStartup(Feature* a_feature)
		{
			return a_feature && globals::state && !globals::state->IsFeatureDisabled(a_feature->GetShortName());
		}

		bool IsLoaded(Feature* a_feature)
		{
			return IsEnabledAtStartup(a_feature) && a_feature->loaded;
		}

		bool IsAvailable(Feature* a_feature)
		{
			return IsLoaded(a_feature) && !a_feature->GetPresetConflictReason();
		}

		void RecordUnavailable(json& unavailable, const std::string& id)
		{
			if (std::ranges::find(unavailable, json(id)) == unavailable.end())
				unavailable.push_back(id);
		}

		struct ProfileSelection
		{
			json* settings = nullptr;
			json* resolvedPresets = nullptr;
			json* skipped = nullptr;
		};

		void SelectPerformanceSettings(const json& snapshot, ProfileSelection output)
		{
			if (output.settings)
				*output.settings = json::object();
			if (snapshot.empty())
				return;
			const bool resolving = output.resolvedPresets != nullptr;
			for (auto* feature : Feature::GetFeatureList()) {
				const auto name = feature->GetName();
				const auto section = snapshot.find(name);
				if (section == snapshot.end() || !section->is_object())
					continue;
				const auto shortName = feature->GetShortName();
				// Status only needs to know which named presets a custom section supersedes.
				if (!output.settings && (!resolving || !output.resolvedPresets->contains(shortName)))
					continue;
				const bool unavailable = (resolving || output.skipped) && !IsAvailable(feature);
				if (unavailable && !output.skipped)
					continue;
				json settings;
				if (Presets::HasProfileSettings(shortName))
					settings = Presets::SelectDomain(shortName, *section, Presets::SettingsDomain::Performance);
				else if (shortName == "TextureStreaming" || shortName == "GrassOptimizations")
					settings = *section;
				if (!settings.is_object() || settings.empty())
					continue;
				if (output.skipped && unavailable) {
					RecordUnavailable(*output.skipped, shortName);
					if (resolving)
						continue;
				}
				// Protecting a visual switch must not reactivate an obsolete quality preset.
				if (resolving)
					output.resolvedPresets->erase(shortName);
				if (!output.settings)
					continue;
				if (resolving && Presets::LookProfiles::Get().ControlsFeatureSwitch(shortName))
					for (auto field = settings.begin(); field != settings.end();)
						if (Presets::IsFeatureSwitchSetting(field.key()))
							field = settings.erase(field);
						else
							++field;
				if (resolving && shortName == "ScreenSpaceGI") {
					json current;
					feature->SaveBaseSettings(current);
					if (current.value("EnableGI", false) || current.value("EnableExperimentalSpecularGI", false))
						settings.erase("ResourceProfile");
				}
				if (!settings.empty())
					(*output.settings)[name] = std::move(settings);
			}
		}

		json PortableSettings(const json& snapshot, json* unavailable = nullptr)
		{
			json result;
			SelectPerformanceSettings(snapshot, { .settings = &result, .skipped = unavailable });
			return result;
		}

		struct ReadOnlyFeature
		{
			const char* reason;
			bool enabled;
		};

		ReadOnlyFeature IncludedFeatureReadOnlyState(Feature* a_feature)
		{
			if (const auto* reason = a_feature->GetPresetConflictReason())
				return { reason, false };
			if (const auto* reason = a_feature->GetPerformanceProfileReadOnlyReason())
				return { reason, a_feature->IsPerformanceToggleEnabled() };
			return {};
		}

		bool IsSelectable(Feature* a_feature)
		{
			return a_feature && !a_feature->GetPerformanceProfileReadOnlyReason() && !a_feature->IsHiddenFromUserView() && a_feature->IsInMenu() &&
			       (a_feature == &globals::features::upscaling || a_feature->SupportsPerformanceProfileToggle());
		}

		const char* SelectionAvailabilityBlockReason(Feature* a_feature)
		{
			if (!IsLoaded(a_feature))
				return "Feature is unavailable or disabled for the next startup.";
			if (const auto* reason = IncludedFeatureReadOnlyState(a_feature).reason)
				return reason;
			if (!IsSelectable(a_feature))
				return "Feature is unavailable for performance selections.";
			return nullptr;
		}

		const char* SelectionBlockReason(Feature* a_feature)
		{
			if (const auto* reason = SelectionAvailabilityBlockReason(a_feature))
				return reason;
			if (a_feature == &globals::features::upscaling)
				return PerformanceTuningRenderer::GetFeatureSceneControlBlockReason(a_feature);
			return PerformanceTuningRenderer::GetFeatureControlBlockReason(a_feature);
		}

		const char* MutationBlockReason(bool a_allowFeatureEdit = false)
		{
			if (editedFeature && !a_allowFeatureEdit)
				return "Return to MyPerformance before changing profiles.";
			if (PerformanceTuningRenderer::BlocksSettingsInteraction())
				return "Finish the active measurement before changing profiles.";
			if (Util::IsRuntimeToggleBlocked(globals::state))
				return "Load a game and finish loading or saving before changing performance choices.";
			if (!globals::menu)
				return "The settings menu is unavailable.";
			return nullptr;
		}

		const char* PrepareProfileMutation()
		{
			if (const auto* reason = MutationBlockReason())
				return reason;
			if (!globals::menu->PrepareSettingsMutation())
				return "Could not preserve saved settings.";
			pendingAutomaticDefaults = false;
			return nullptr;
		}

		Upscaling::UpscaleMethod CurrentUpscalingMethod()
		{
			auto& upscaling = globals::features::upscaling;
			const auto pending = upscaling.GetPendingVRRenderScaleDesiredProfile();
			return pending.HasPendingSettings() ? pending.method : upscaling.GetUpscaleMethod();
		}

		json CaptureUpscaling()
		{
			const auto captured = globals::features::upscaling.CapturePerformanceCostMeasurementState();
			json result = json::object();
			for (const auto* key : { "upscaleMethod", "upscaleMethodNoDLSS", "qualityMode", "dlssPreset", "fsr4RuntimeEnable" })
				result[key] = captured.at(key);
			// A non-DLSS selection is portable; an inactive vendor preference must not replace it.
			const auto method = CurrentUpscalingMethod();
			result["upscaleMethod"] = static_cast<uint32_t>(method);
			if (method != Upscaling::UpscaleMethod::kDLSS)
				result["upscaleMethodNoDLSS"] = static_cast<uint32_t>(method);
			return result;
		}

		bool IsIncludedFeature(Feature* a_feature)
		{
			if (!IsEnabledAtStartup(a_feature) || a_feature->IsHiddenFromUserView())
				return false;
			if (a_feature->loaded && (IsSelectable(a_feature) || a_feature->GetPerformanceProfileReadOnlyReason()))
				return true;
			return a_feature->IsInMenu() && a_feature->GetPresetConflictReason();
		}

		void AppendChoices(json& a_choices, Feature* a_feature)
		{
			const auto name = a_feature->GetShortName();
			if (a_feature == &globals::features::upscaling) {
				a_choices["upscaling"] = CaptureUpscaling();
				return;
			}
			a_choices["features"][name] = a_feature->IsPerformanceToggleEnabled();
			const auto preset = FeaturePresets::Selected(*a_feature);
			if (!preset.empty())
				a_choices["presets"][name] = preset;
			else if (a_choices.contains("presets"))
				a_choices["presets"].erase(name);
		}

		std::string_view ProfileName(std::string_view name)
		{
			return name == "User defined" ? PerformanceProfiles::Names[3] : name;
		}

		json Resolve(std::string_view a_profile, json* a_settings = nullptr, json* skipped = nullptr)
		{
			if (ProfileName(a_profile) != PerformanceProfiles::Names[3])
				return PerformanceProfiles::BuiltIn(a_profile, REL::Module::IsVR(), PerformancePresets::Hardware()->rendering);
			auto choices = user.Resolve(REL::Module::IsVR());
			SelectPerformanceSettings(user.settings, { .settings = a_settings, .resolvedPresets = &choices.at("presets"), .skipped = skipped });
			return choices;
		}

		const char* IncludedFeaturesBlockReason()
		{
			if (!globals::menu)
				return "The settings menu is unavailable.";
			return PerformanceTuningRenderer::BlocksSettingsInteraction() ? "Finish the active measurement before editing MyPerformance feature choices." : nullptr;
		}

		json MakeIncludedFeatureChoices(bool a_current)
		{
			auto selections = json::object();
			const auto resolved = user.Resolve(REL::Module::IsVR());
			for (auto* feature : Feature::GetFeatureList()) {
				if (!IsAvailable(feature) || !IsSelectable(feature))
					continue;
				const auto name = feature->GetShortName();
				bool enabled = feature == &globals::features::upscaling ? CurrentUpscalingMethod() != Upscaling::UpscaleMethod::kNONE : feature->IsPerformanceToggleEnabled();
				if (!a_current) {
					if (feature == &globals::features::upscaling) {
						const auto& upscaling = resolved.at("upscaling");
						enabled = Upscaling::ResolvePerformanceCostMeasurementMethod(upscaling.at("upscaleMethod"), upscaling.at("upscaleMethodNoDLSS")) != Upscaling::UpscaleMethod::kNONE;
					} else if (resolved.at("features").contains(name)) {
						enabled = resolved["features"][name];
					}
				}
				selections[name] = enabled;
			}
			return selections;
		}

		void CopyEntry(json& destination, const json& source, const std::string& key)
		{
			if (const auto entry = source.find(key); entry != source.end())
				destination[key] = *entry;
			else
				destination.erase(key);
		}

		const char* EditorBlockReason(GlobalSettingsAction action)
		{
			if (!editedFeature)
				return "No profile feature editor is open.";
			if (const auto* reason = SelectionAvailabilityBlockReason(editedFeature))
				return reason;
			return GetFeatureSettingsActionBlockReason(editedFeature, action);
		}

		json CaptureEditorSettings(Feature* a_feature)
		{
			auto snapshot = json::object();
			a_feature->SaveBaseSettings(snapshot["settings"]);
			snapshot["runtime"] = a_feature->CapturePerformanceCostMeasurementState();
			snapshot["menu"] = json::object();
			globals::menu->CaptureFeatureMenuSettings(a_feature->GetName(), snapshot["menu"]);
			return snapshot;
		}

		void RestoreEditorSettings(Feature* a_feature, const json& a_snapshot)
		{
			auto settings = a_snapshot.at("settings");
			a_feature->LoadSettings(settings);
			WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(a_feature->GetShortName());
			a_feature->RestorePerformanceToggleState(a_snapshot.at("runtime"));
			globals::menu->ApplyFeatureMenuSettings(a_feature->GetName(), &a_snapshot.at("menu"));
		}

		std::optional<Upscaling::UpscaleMethod> UpscalingChange(const json& choices, json& desired, json* skipped = nullptr)
		{
			if (!choices.contains("upscaling"))
				return std::nullopt;
			auto& upscaling = globals::features::upscaling;
			if (!IsAvailable(&upscaling)) {
				if (skipped)
					skipped->push_back("Upscaling");
				return std::nullopt;
			}
			desired = CaptureUpscaling();
			const auto current = desired.at("upscaleMethod").get<uint32_t>();
			bool changed = false;
			for (const auto& [key, value] : choices.at("upscaling").items()) {
				if (key != "upscaleMethod" && key != "upscaleMethodNoDLSS" && desired.at(key) != value)
					changed = true;
				desired.at(key) = value;
			}
			const auto method = Upscaling::ResolvePerformanceCostMeasurementMethod(desired.at("upscaleMethod"), desired.at("upscaleMethodNoDLSS"));
			if (!changed && static_cast<uint32_t>(method) == current)
				return std::nullopt;
			if (UpscalingAllowedForVisuals(upscaling, method, desired.at("qualityMode")))
				return method;
			if (skipped)
				skipped->push_back("Upscaling: required by Neural Rendering");
			return std::nullopt;
		}

		bool Matches(const json& a_choices)
		{
			json desired;
			if (UpscalingChange(a_choices, desired))
				return false;
			for (const auto* category : { "features", "presets" }) {
				if (!a_choices.contains(category))
					continue;
				for (const auto& [name, value] : a_choices[category].items()) {
					if (std::string_view(category) == "features" && Presets::LookProfiles::Get().ControlsFeatureSwitch(name))
						continue;
					auto* feature = FindFeature(name);
					if (!IsAvailable(feature))
						continue;
					if (std::string_view(category) == "features" ? json(feature->IsPerformanceToggleEnabled()) != value : json(FeaturePresets::Selected(*feature)) != value)
						return false;
				}
			}
			return true;
		}

		bool SupportsPreset(Feature& feature, const json& value)
		{
			const auto names = FeaturePresets::Names(feature);
			return std::ranges::find(names, value.get_ref<const std::string&>()) != names.end();
		}

		json StageImportedProfile(const json& document)
		{
			PerformanceProfiles::UserProfile candidate;
			if (!PerformanceProfiles::ReadExport(document, candidate))
				return { { "accepted", false }, { "error", "Choose a valid MyPerformance profile." } };

			// Validate against portable settings even when a session conflict prevents applying them.
			auto unavailable = json::array();
			const auto settings = PortableSettings(candidate.settings, &unavailable);
			if (candidate.choices.contains("upscaling") && !IsAvailable(&globals::features::upscaling))
				RecordUnavailable(unavailable, "Upscaling");
			for (const auto* category : { "features", "presets" }) {
				if (!candidate.choices.contains(category))
					continue;
				for (const auto& [id, value] : candidate.choices[category].items()) {
					auto* feature = FindFeature(id);
					if (feature && !IsSelectable(feature) && !feature->GetPresetConflictReason())
						return { { "accepted", false }, { "error", id + ": this feature cannot be changed by a performance profile." } };
					if (!IsAvailable(feature))
						RecordUnavailable(unavailable, id);
					if (std::string_view(category) == "presets" && feature && !settings.contains(feature->GetName()) && !SupportsPreset(*feature, value))
						return { { "accepted", false }, { "error", id + ": unsupported quality preset." } };
				}
			}
			user = std::move(candidate);
			selectedProfile = 3;
			includedFeatureChoices = nullptr;
			globals::menu->RequestSettingsDirtyCheck();
			return { { "accepted", true }, { "unavailableFeatures", unavailable },
				{ "message", unavailable.empty() ? "Imported. Use Apply MyPerformance to use these choices." : "Imported with unavailable features. They will be skipped when applied." } };
		}

		bool CollectFeatureTargets(const json& a_choices, std::vector<Feature*>& a_targets, json& a_skipped, std::string& a_error)
		{
			a_targets.clear();
			for (const auto* category : { "features", "presets" }) {
				if (!a_choices.contains(category))
					continue;
				for (const auto& [name, value] : a_choices[category].items()) {
					if (std::string_view(category) == "features" && Presets::LookProfiles::Get().ControlsFeatureSwitch(name))
						continue;
					auto* feature = FindFeature(name);
					if (!IsAvailable(feature)) {
						RecordUnavailable(a_skipped, name);
						continue;
					}
					if (const auto* reason = SelectionAvailabilityBlockReason(feature)) {
						a_error = name + ": " + reason;
						return false;
					}
					if (std::string_view(category) == "presets" && !SupportsPreset(*feature, value)) {
						a_error = "Unsupported feature preset: " + name;
						return false;
					}
					if (std::ranges::find(a_targets, feature) == a_targets.end())
						a_targets.push_back(feature);
				}
			}
			return true;
		}

		bool NeedsPresetChange(Feature* a_feature, const json& a_choices)
		{
			const auto name = a_feature->GetShortName();
			return a_choices.contains("presets") && a_choices["presets"].contains(name) &&
			       FeaturePresets::Selected(*a_feature) != a_choices["presets"][name].get<std::string>();
		}

		bool NeedsToggleChange(Feature* a_feature, const json& a_choices)
		{
			const auto name = a_feature->GetShortName();
			return !Presets::LookProfiles::Get().ControlsFeatureSwitch(name) &&
			       a_choices.contains("features") && a_choices["features"].contains(name) &&
			       a_feature->IsPerformanceToggleEnabled() != a_choices["features"][name].get<bool>();
		}

		void Report(const json& a_result)
		{
			feedback.error = !a_result.value("accepted", false);
			feedback.message = a_result.value("message", a_result.value("error", std::string{}));
		}

		void DrawPresets()
		{
			if (const auto hardware = Util::Hardware::Get()) {
				MenuUI::SectionPanelScope sectionPanels;
				SectionHeading("Hardware assessment");
				ImGui::Text("Rendering recommendation: %s%s", hardware->inventory.gpu.valid ? Util::Hardware::Name(hardware->rendering) : "Waiting for GPU",
					hardware->gpu.IsEstimated() ? " (Estimated)" : "");
				Util::AddTooltip("Uses the exact GPU rating when known. Other GPUs use an estimated model-variant or dedicated-VRAM tier: below 12 GiB Performance, 12 through 20 GiB Balanced, above 20 GiB Quality. CPU downgrades apply at known tier boundaries. This assessment does not change saved settings.");
				MenuUI::SectionPanelScope::CloseCurrent();
				if (ImGui::CollapsingHeader("Detected hardware")) {
					ImGui::TextWrapped("GPU: %s (%s)", hardware->inventory.gpu.name.empty() ? "Unavailable" : hardware->inventory.gpu.name.c_str(), Util::Hardware::Name(hardware->gpu.form));
					ImGui::Text("Rating basis: %s", Util::Hardware::Name(hardware->gpu.basis));
					ImGui::TextWrapped("CPU: %s (%s)", hardware->inventory.cpu.name.empty() ? "Unavailable" : hardware->inventory.cpu.name.c_str(), hardware->cpu.matched ? Util::Hardware::Name(hardware->cpu.tier) : "Unclassified");
					const auto capacity = [](std::uint64_t bytes) {
						return bytes ? std::format("{:.1f} GiB", static_cast<double>(bytes) / Util::Hardware::GiB) : std::string("Unavailable");
					};
					const auto unifiedMemory = hardware->inventory.gpu.unifiedMemory;
					ImGui::Text("%s: %s", unifiedMemory.value_or(false) ? "GPU memory reservation" : "Dedicated VRAM", capacity(hardware->inventory.gpu.dedicatedBytes).c_str());
					Util::AddTooltip("Driver-reported dedicated capacity. On unified-memory GPUs this may be reserved system RAM, which cannot promote the VRAM-based recommendation. Exact model ratings take precedence.");
					ImGui::Text("GPU memory architecture: %s", unifiedMemory ? (*unifiedMemory ? "Unified" : "Separate") : "Unconfirmed");
					ImGui::Text("RAM: %s installed, %s usable", capacity(hardware->inventory.installedRamBytes).c_str(),
						capacity(hardware->inventory.usableRamBytes).c_str());
					ImGui::Text("Texture-memory recommendation: %s", Util::Hardware::Name(hardware->textureMemory));
					Util::AddTooltip("Performance at 12 GiB or less, Balanced above 12 through 16 GiB, and Quality above 16 GiB. Missing VRAM or integrated/shared memory uses Performance.");
					DetailNote(hardware->reason.c_str());
				}
			}

			std::array choices{
				Choice{ "automatic", "Automatic", "Choose for this hardware.", "Click to apply hardware-based performance choices once. Visual profile switches and appearance are preserved. Saved settings are kept on startup." },
				Choice{ "performance", "Performance", "Prioritise frame time.", "Click to apply Performance switches, upscaling and feature-owned presets. Save CSX settings to keep them." },
				Choice{ "balanced", "Balanced", "Balance cost and quality.", "Click to apply Balanced switches, upscaling and feature-owned presets. Save CSX settings to keep them." },
				Choice{ "quality", "Quality", "Prioritise rendering quality.", "Click to apply Quality switches, upscaling and feature-owned presets. Save CSX settings to keep them." },
				Choice{ "user", "MyPerformance", "Your saved performance choices.", "Review a base tier plus selections saved from Tuning, then use Apply MyPerformance below to apply them." }
			};
			choices.back().startNewRow = true;
			for (auto& choice : choices)
				choice.selected = activeProfile == choice.title;
			if (const auto* reason = MutationBlockReason()) {
				for (auto& choice : std::span{ choices }.first(4)) {
					choice.enabled = false;
					choice.tooltip = reason;
				}
			}
			const char* profileNames[]{ "Performance", "Balanced", "Quality", "MyPerformance", "Automatic" };
			SettingsSearch::SelectNavigationChoice("Performance preset", selectedProfile, profileNames, 5);
			const int clicked = ChoiceCards("Performance preset", -1, choices, nullptr, true);
			if (clicked >= 0) {
				const std::string_view name = choices[clicked].title;
				const int profile = static_cast<int>(std::ranges::find(PerformanceProfiles::Names, name) - PerformanceProfiles::Names.begin());
				if (choices[clicked].selected)
					Report(ClearSelection());
				else if (name == "MyPerformance") {
					selectedProfile = profile;
					feedback = {};
				} else {
					const auto result = Apply(name);
					Report(result);
					if (result.value("accepted", false))
						selectedProfile = profile;
				}
			}
			if (!activeProfile.empty())
				DetailText("Selected baseline; individual feature settings remain editable. Click the selected preset to keep its values and deselect it.");
			DetailText("Visual profile feature switches take priority over performance presets. Your feature changes remain in effect.");
			switch (selectedProfile) {
			case 3:
				{
					MenuUI::SectionPanelScope sectionPanels;
					SectionHeading("Preset selections", "Choose a base and review your saved choices, then use Apply MyPerformance. Saved custom settings replace the base values; individual adjustments outside the preset are preserved.");
					const char* names[]{ "Performance", "Balanced", "Quality" };
					int base = static_cast<int>(std::ranges::find(PerformanceProfiles::Names, user.base) - PerformanceProfiles::Names.begin());
					{
						const auto disabled = Util::DisableGuard(MutationBlockReason() != nullptr);
						if (ChoiceSetting("Base preset", &base, names, 3))
							Report(SetBase(names[base]));
					}
					if (ImGui::Button("Included Features")) {
						includedFeatureChoices = MakeIncludedFeatureChoices(false);
						includedFeaturesOpen = true;
						feedback = {};
						ImGui::SetScrollY(0);
					}
					Util::AddTooltip("Choose which loaded features MyPerformance will turn on or off when applied. Editing these tiles does not change the running features.");
					{
						const auto disabled = Util::DisableGuard(MutationBlockReason() != nullptr);
						if (ImGui::Button("Apply current settings to my preset"))
							Report(CaptureCurrentSettings());
					}
					Util::AddTooltip("Copy current performance settings and feature choices into MyPerformance, then save CSX settings. Visual settings remain separate.");
					SectionHeading("Saved performance choices");
					for (const auto& [category, values] : user.choices.items()) {
						if (category == "upscaling") {
							const auto method = Upscaling::ResolvePerformanceCostMeasurementMethod(
								values.value("upscaleMethod", 3u), values.value("upscaleMethodNoDLSS", 2u));
							const char* methodName = method == Upscaling::UpscaleMethod::kDLSS ? "NVIDIA DLSS" :
							                         method == Upscaling::UpscaleMethod::kFSR  ? "AMD FSR" :
							                         method == Upscaling::UpscaleMethod::kTAA  ? "TAA" :
							                                                                     "None";
							ImGui::TextWrapped("Upscaling: %s", methodName);
							if (values.contains("qualityMode"))
								ImGui::TextWrapped("Quality: %s", Upscaling::GetQualityModeName(values["qualityMode"], method == Upscaling::UpscaleMethod::kDLSS));
							if (values.contains("dlssPreset"))
								ImGui::TextWrapped("DLSS profile: %s", Upscaling::GetDLSSPresetName(values["dlssPreset"]));
							if (values.contains("fsr4RuntimeEnable"))
								ImGui::TextWrapped("FSR 4: %s", values["fsr4RuntimeEnable"].get<bool>() ? "On when available" : "Off");
							continue;
						}
						for (const auto& [key, value] : values.items()) {
							auto* feature = FindFeature(key);
							if (category == "presets" && feature && user.settings.contains(feature->GetName()))
								continue;
							const auto label = feature ? feature->GetDisplayName() : key;
							if (category == "features")
								ImGui::TextWrapped("%s: %s", label.c_str(), value.get<bool>() ? "On" : "Off");
							else
								ImGui::TextWrapped("%s preset: %s", label.c_str(), value.get_ref<const std::string&>().c_str());
						}
					}
					if (user.choices.empty() && user.settings.empty()) {
						ImGui::TextDisabled("Base preset only");
						Util::AddTooltip("MyPerformance currently uses only its base preset. To add your own choices, open Performance Tuning and use Save settings to MyPerformance for individual features or all editable features.");
					}
					if (!user.settings.empty())
						ImGui::TextWrapped("Custom settings saved for %zu sections.", user.settings.size());
					if (!Matches(Resolve(PerformanceProfiles::Names[3]))) {
						PageNotice("MyPerformance performance choices differ from current settings.", NoticeKind::Pending,
							"Use Apply MyPerformance to apply its base, choices and custom settings, then Save settings to keep the result.");
					}
					{
						const auto disabled = Util::DisableGuard(MutationBlockReason() != nullptr);
						if (ImGui::Button("Apply MyPerformance"))
							Report(Apply(PerformanceProfiles::Names[3]));
					}
					Util::AddTooltip("Applies the chosen base plus your saved performance choices. Save CSX settings to keep the result.");
					DrawProfileExchange(exchange, "Share MyPerformance", Util::PathHelpers::GetCommunityShaderPath() / "Presets", false, MutationBlockReason(), [](const auto& path, const auto&) { Report(ImportProfile(path)); }, [](const auto& folder, const auto& name) { Report(ExportProfile(folder, name)); });
					break;
				}
			default:
				break;
			}
			if (const auto* reason = MutationBlockReason())
				PageNotice(reason, NoticeKind::Unavailable);
			feedback.Draw();
		}

		void DrawIncludedFeatures()
		{
			const auto toolbarStart = ImGui::GetCursorScreenPos();
			const float toolbarWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
			const auto& style = ImGui::GetStyle();
			const float restoreSize = ImGui::GetFrameHeight();
			const float applyWidth = ImGui::CalcTextSize("Apply to MyPerformance").x + style.FramePadding.x * 2;
			const float actionsWidth = applyWidth + style.ItemSpacing.x + restoreSize;
			if (ImGui::Button("Back to MyPerformance")) {
				includedFeaturesOpen = false;
				selectedProfile = 3;
				feedback = {};
				ImGui::SetScrollY(0);
				return;
			}
			Util::AddTooltip("Return to MyPerformance. Use Apply to MyPerformance first to keep edited selections.");
			const float actionsLeft = toolbarStart.x + std::max(0.0f, toolbarWidth - actionsWidth);
			if (actionsLeft >= ImGui::GetItemRectMax().x + style.ItemSpacing.x) {
				ImGui::SameLine();
				ImGui::SetCursorScreenPos({ actionsLeft, toolbarStart.y });
			} else {
				ImGui::SetCursorScreenPos({ actionsLeft, ImGui::GetCursorScreenPos().y });
			}
			const auto* blocked = IncludedFeaturesBlockReason();
			{
				const auto disabled = Util::DisableGuard(blocked != nullptr);
				if (ImGui::Button("Apply to MyPerformance"))
					Report(SaveIncludedFeatures());
				Util::AddTooltip(blocked ? blocked : "Store these On/Off choices in MyPerformance. Live features stay unchanged. Apply MyPerformance on the previous page to use them; Save settings persists the preset.");
				if (actionsWidth <= toolbarWidth)
					ImGui::SameLine();
				if (ImGui::Button("##RestoreIncludedFeatures", { restoreSize, restoreSize }))
					Report(RestoreIncludedFeatures());
				Util::DrawActionGlyph(ImGui::GetWindowDrawList(), Util::ActionGlyph::LoadSettings, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetColorU32(ImGuiCol_Text));
				Util::AddTooltip(blocked ? blocked : "Reset the draft to current Enabled settings. This does not change MyPerformance or any running feature.");
			}
			ImGui::SetCursorScreenPos({ toolbarStart.x, ImGui::GetCursorScreenPos().y });
			MenuUI::SectionPanelScope sectionPanels;
			SectionHeading("Included Features", "Click once to switch On or Off. Double-click to open a feature's settings. Tile switches are saved to MyPerformance; the feature editor changes the running game.");
			feedback.Draw();
			if (includedFeatureChoices.is_null())
				includedFeatureChoices = MakeIncludedFeatureChoices(false);
			std::vector<Feature*> features;
			for (auto* feature : Feature::GetFeatureList())
				if (IsIncludedFeature(feature))
					features.push_back(feature);
			std::ranges::sort(features, {}, [](Feature* feature) { return feature->GetDisplayName(); });
			if (features.empty())
				ImGui::TextDisabled("No loaded features with Enabled controls.");
			for (size_t categoryIndex = 0; categoryIndex < FeatureCategories::kMenuOrder.size(); ++categoryIndex) {
				const auto category = FeatureCategories::kMenuOrder[categoryIndex];
				struct CardText
				{
					std::string id, name, description, help;
					bool enabled, selected;
				};
				std::vector<CardText> text;
				for (auto* feature : features) {
					if (feature->GetCategory() != category)
						continue;
					auto description = feature->GetFeatureSummary().first;
					const auto [readOnlyReason, enabled] = IncludedFeatureReadOnlyState(feature);
					const auto help = description + "\n\n" + (readOnlyReason ? readOnlyReason : "Click to stage this feature On or Off in MyPerformance. Double-click to edit its live settings.");
					description = description.substr(0, description.find_first_of("\r\n"));
					if (const auto sentence = description.find(". "); sentence != std::string::npos)
						description.resize(sentence + 1);
					text.push_back({ feature->GetShortName(), feature->GetDisplayName(), std::move(description), help,
						!blocked && !readOnlyReason, readOnlyReason ? enabled : includedFeatureChoices.value(feature->GetShortName(), false) });
				}
				if (text.empty())
					continue;
				ImVec4 color{ 0, 0, 0, 1 };
				ImGui::ColorConvertHSVtoRGB(std::fmod(.58f + static_cast<float>(categoryIndex) * .618034f, 1.0f), .55f, .9f, color.x, color.y, color.z);
				MenuUI::SectionPanelScope nestedSectionPanels;
				SectionHeading(category.data());
				std::vector<Choice> cards;
				for (const auto& item : text)
					cards.push_back({ item.id.c_str(), item.name.c_str(), item.description.c_str(), item.help.c_str(), item.enabled, item.selected, color, true });
				int doubleClicked = -1;
				const int clicked = ChoiceCards(category.data(), -1, cards, &doubleClicked);
				if (doubleClicked >= 0) {
					// Undo the first click's switch before entering the editor.
					Report(SelectIncludedFeature(text[doubleClicked].id, !includedFeatureChoices.value(text[doubleClicked].id, false)));
					Report(BeginFeatureEdit(text[doubleClicked].id));
					return;
				} else if (clicked >= 0)
					Report(SelectIncludedFeature(text[clicked].id, !includedFeatureChoices.value(text[clicked].id, false)));
			}
		}

	}

	void QueueAutomaticDefaults(bool freshSettings) { pendingAutomaticDefaults = freshSettings; }

	void ApplyStartupDefaults()
	{
		if (!pendingAutomaticDefaults)
			return;
		const auto hardware = Util::Hardware::Get();
		if (!hardware || !hardware->inventory.hostReady || !hardware->inventory.gpu.valid)
			return;
		pendingAutomaticDefaults = false;
		const auto choices = Resolve("Automatic");
		const auto selections = FeaturePresets::Save();
		std::vector<Feature*> targets;
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			if ((choices["features"].contains(name) || choices["presets"].contains(name)) &&
				IsAvailable(feature) && !feature->GetPerformanceProfileReadOnlyReason())
				targets.push_back(feature);
		}
		auto& upscaling = globals::features::upscaling;
		const bool applyUpscaling = IsAvailable(&upscaling);
		if (applyUpscaling)
			targets.push_back(&upscaling);
		bool retainedUpscaling = false;
		try {
			const bool applied = PerformanceTuningRenderer::ApplyFeatureSettingsTransaction(targets, [&] {
				for (auto* feature : targets) {
					const auto name = feature->GetShortName();
					if (choices["presets"].contains(name) && !FeaturePresets::Apply(*feature, "Automatic"))
						return false;
					if (choices["features"].contains(name) && !Presets::LookProfiles::Get().ControlsFeatureSwitch(name)) {
						const bool enabled = choices["features"][name];
						feature->SetPerformanceToggleEnabled(enabled);
						if (feature->IsPerformanceToggleEnabled() != enabled)
							return false;
					}
				}
				if (applyUpscaling) {
					json settings;
					upscaling.SaveSettings(settings);
					auto desired = settings;
					desired.update(choices["upscaling"]);
					const auto method = Upscaling::ResolvePerformanceCostMeasurementMethod(desired["upscaleMethod"], desired["upscaleMethodNoDLSS"]);
					if (UpscalingAllowedForVisuals(upscaling, method, desired["qualityMode"]))
						upscaling.LoadSettings(desired);
					else {
						retainedUpscaling = true;
						logger::warn("Automatic upscaling was retained because the requested profile conflicts with Neural Rendering.");
					}
				}
				return true;
			});
			if (!applied)
				throw std::runtime_error("A feature rejected its Automatic preset");
			for (auto* feature : targets)
				WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(feature->GetShortName());
			WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
			activeProfile = "Automatic";
			selectedProfile = 4;
			if (retainedUpscaling) {
				feedback.error = false;
				feedback.message = "Automatic kept the current upscaler because Neural Rendering requires it.";
			}
			if (globals::menu)
				globals::menu->ResetSettingsDirtyState();
		} catch (const std::exception& error) {
			FeaturePresets::Load(selections);
			logger::error("Automatic startup defaults failed: {}", error.what());
		}
	}

	void Save(nlohmann::json& a_settings)
	{
		a_settings["Performance Profiles"] = user.Save();
		a_settings["Performance Selection"] = { { "profile", activeProfile }, { "features", FeaturePresets::Save() } };
	}

	void Load(const nlohmann::json& a_settings)
	{
		pendingAutomaticDefaults = false;
		editedFeature = nullptr;
		includedFeatureChoices = nullptr;
		editBaseline = editToggleHistory = editPresetSelections = nullptr;
		PerformanceProfiles::UserProfile candidate;
		if (a_settings.contains("Performance Profiles") && !candidate.Load(a_settings["Performance Profiles"])) {
			logger::warn("Performance Profiles: invalid saved selections; retaining the last valid user profile");
		} else {
			user = std::move(candidate);
		}
		try {
			const auto selection = a_settings.value("Performance Selection", json::object());
			const auto savedName = selection.value("profile", std::string{});
			const auto profile = ProfileName(savedName);
			const auto position = std::ranges::find(PerformanceProfiles::Names, profile);
			if (!profile.empty() && position == PerformanceProfiles::Names.end())
				throw std::invalid_argument("Unknown selected performance preset");
			FeaturePresets::Load(selection.value("features", json::object()));
			activeProfile = profile;
			selectedProfile = profile.empty() ? 4 : static_cast<int>(position - PerformanceProfiles::Names.begin());
		} catch (const std::exception& error) {
			activeProfile.clear();
			selectedProfile = 4;
			FeaturePresets::Load(json::object());
			logger::warn("Performance Selection: invalid metadata ignored; feature settings retained: {}", error.what());
		}

		for (auto* feature : Feature::GetFeatureList()) {
			if (!feature->GetPerformanceProfileReadOnlyReason())
				continue;
			for (const auto* category : { "features", "presets" }) {
				const auto found = user.choices.find(category);
				if (found == user.choices.end())
					continue;
				found->erase(feature->GetShortName());
				if (found->empty())
					user.choices.erase(found);
			}
		}
	}

	nlohmann::json SetBase(std::string_view a_profile)
	{
		if (a_profile == "Automatic" || PerformanceProfiles::BuiltIn(a_profile, REL::Module::IsVR()).is_null())
			return { { "accepted", false }, { "error", "Unknown base profile." } };
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		user.base = a_profile;
		globals::menu->RequestSettingsDirtyCheck();
		return { { "accepted", true }, { "message", "MyPerformance base updated. Save CSX settings in the header to keep it." } };
	}

	nlohmann::json Capture(std::string_view a_name)
	{
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		auto* feature = FindFeature(a_name);
		if (const auto* reason = SelectionBlockReason(feature))
			return { { "accepted", false }, { "error", reason } };
		auto candidate = user.choices;
		AppendChoices(candidate, feature);
		if (!PerformanceProfiles::ValidateChoices(candidate))
			return { { "accepted", false }, { "error", "These selections cannot be stored in a performance profile." } };
		user.choices = std::move(candidate);
		user.settings.erase(feature->GetName());
		globals::menu->RequestSettingsDirtyCheck();
		return { { "accepted", true }, { "message", "Performance choices added to MyPerformance. Custom visual tuning is excluded. Save CSX settings in the header to keep MyPerformance." } };
	}

	nlohmann::json CaptureAll()
	{
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		auto candidate = user.choices;
		auto captured = json::array();
		auto skipped = json::object();
		for (auto* feature : Feature::GetFeatureList()) {
			if (!IsSelectable(feature) && (!feature->IsInMenu() || !feature->GetPresetConflictReason()))
				continue;
			const auto name = feature->GetShortName();
			if (const auto* reason = SelectionBlockReason(feature)) {
				skipped[name] = reason;
				continue;
			}
			AppendChoices(candidate, feature);
			captured.push_back(name);
		}
		if (captured.empty())
			return { { "accepted", false }, { "skippedFeatures", skipped }, { "error", "No editable performance choices are available to save." } };
		if (!PerformanceProfiles::ValidateChoices(candidate))
			return { { "accepted", false }, { "error", "These selections cannot be stored in a performance profile." } };
		user.choices = std::move(candidate);
		for (const auto& name : captured)
			user.settings.erase(FindFeature(name.get<std::string>())->GetName());
		globals::menu->RequestSettingsDirtyCheck();
		std::string message = "Saved settings for " + std::to_string(captured.size()) + " features to MyPerformance.";
		if (!skipped.empty())
			message += " Skipped " + std::to_string(skipped.size()) + " unavailable or controlled features; their saved choices were kept.";
		message += " Save CSX settings in the header to keep MyPerformance.";
		return { { "accepted", true }, { "capturedFeatures", captured }, { "skippedFeatures", skipped }, { "message", message } };
	}

	nlohmann::json CaptureCurrentSettings()
	{
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		const auto previous = user;
		try {
			json snapshot;
			std::string error;
			if (!globals::state->CaptureSettingsSnapshot(snapshot, error))
				return { { "accepted", false }, { "error", error } };
			if (!PerformanceProfiles::ValidateSnapshot(snapshot))
				return { { "accepted", false }, { "error", "The current settings cannot be stored in a preset." } };
			// Recapture only usable controls, retaining preferences for other installations.
			auto choices = user.choices;
			for (auto* feature : Feature::GetFeatureList()) {
				if (!IsAvailable(feature))
					CopyEntry(snapshot, user.settings, feature->GetName());
				else if (IsSelectable(feature))
					AppendChoices(choices, feature);
			}
			auto settings = PortableSettings(snapshot);
			if (!PerformanceProfiles::ValidateChoices(choices) || !PerformanceProfiles::ValidateSnapshot(settings))
				return { { "accepted", false }, { "error", "The combined settings cannot be stored in a preset." } };
			user.choices = std::move(choices);
			user.settings = std::move(settings);
			if (!globals::state->Save()) {
				user = previous;
				return { { "accepted", false }, { "error", globals::menu->GetSettingsSaveMessage() } };
			}
			includedFeatureChoices = nullptr;
			return { { "accepted", true }, { "message", "Current performance settings copied to MyPerformance and saved." } };
		} catch (const std::exception& error) {
			user = previous;
			return { { "accepted", false }, { "error", error.what() } };
		}
	}

	nlohmann::json ClearSelection()
	{
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		activeProfile.clear();
		globals::menu->RequestSettingsDirtyCheck();
		return { { "accepted", true }, { "message", "Preset deselected. Current settings retained." } };
	}

	const char* FeaturePresetBlockReason(Feature* feature)
	{
		if (const auto* reason = MutationBlockReason(editedFeature == feature))
			return reason;
		return SelectionAvailabilityBlockReason(feature);
	}

	nlohmann::json ApplyFeaturePreset(std::string_view name, std::string_view preset)
	{
		auto* feature = FindFeature(name);
		if (const auto* reason = FeaturePresetBlockReason(feature))
			return { { "accepted", false }, { "error", reason } };
		const auto names = FeaturePresets::Names(*feature);
		if (names.empty() || (!preset.empty() && std::ranges::find(names, preset) == names.end()))
			return { { "accepted", false }, { "error", "Unknown feature quality preset." } };
		if (!globals::menu || !globals::menu->PrepareSettingsMutation())
			return { { "accepted", false }, { "error", "Could not preserve saved settings." } };
		std::optional<SceneSettingsManager::BaseSettingsScope> sceneScope;
		try {
			sceneScope.emplace();
		} catch (const std::exception& failure) {
			return { { "accepted", false }, { "error", std::string("Could not suspend scene settings: ") + failure.what() } };
		}
		if (const auto* reason = SelectionBlockReason(feature))
			return { { "accepted", false }, { "error", reason } };
		pendingAutomaticDefaults = false;
		if (preset.empty()) {
			FeaturePresets::Clear(*feature);
			globals::menu->RequestSettingsDirtyCheck();
			return { { "accepted", true }, { "selected", "" } };
		}
		const auto selections = FeaturePresets::Save();
		try {
			const bool accepted = PerformanceTuningRenderer::ApplyFeatureSettingsTransaction({ feature }, [&] {
				if (!FeaturePresets::Apply(*feature, preset))
					return false;
				sceneScope->Finish();
				return true; }, true);
			if (!accepted) {
				FeaturePresets::Load(selections);
				return { { "accepted", false }, { "error", "Unknown feature quality preset." } };
			}
		} catch (const std::exception& error) {
			FeaturePresets::Load(selections);
			return { { "accepted", false }, { "error", error.what() } };
		}
		WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(feature->GetShortName());
		WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
		globals::menu->RequestSettingsDirtyCheck();
		return { { "accepted", true }, { "selected", FeaturePresets::Selected(*feature) } };
	}

	nlohmann::json Apply(std::string_view a_profile)
	{
		a_profile = ProfileName(a_profile);
		if (std::ranges::find(PerformanceProfiles::Names, a_profile) == PerformanceProfiles::Names.end())
			return { { "accepted", false }, { "error", "Unknown or invalid performance profile." } };
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		std::optional<SceneSettingsManager::BaseSettingsScope> sceneScope;
		std::optional<SceneSettingsManager::BaseSettingsScope> rollbackSceneScope;
		try {
			sceneScope.emplace();
		} catch (const std::exception& failure) {
			return { { "accepted", false }, { "error", std::string("Could not suspend scene settings: ") + failure.what() } };
		}
		// Preset suppression and snapshot application must use the same suspended base settings.
		auto settings = json::object();
		auto skipped = json::array();
		const auto choices = Resolve(a_profile, &settings, &skipped);
		if (!PerformanceProfiles::ValidateChoices(choices))
			return { { "accepted", false }, { "error", "Unknown or invalid performance profile." } };
		std::vector<Feature*> targets;
		std::string error;
		if (!CollectFeatureTargets(choices, targets, skipped, error))
			return { { "accepted", false }, { "error", error } };
		auto& upscaling = globals::features::upscaling;
		bool applied = false;
		bool transactionRestored = true;
		json previousSettings;
		const auto previousToggleHistory = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
		const auto previousPresetSelections = FeaturePresets::Save();
		const auto previousProfile = activeProfile;
		try {
			if (!settings.empty()) {
				if (!globals::state->CaptureSettingsSnapshot(previousSettings, error) || !globals::state->ApplySettingsSnapshot(settings, error)) {
					FeaturePresets::Load(previousPresetSelections);
					activeProfile = previousProfile;
					PerformanceTuningRenderer::RestoreFeatureToggleHistory(previousToggleHistory);
					return { { "accepted", false }, { "error", error } };
				}
				if (!CollectFeatureTargets(choices, targets, skipped, error))
					throw std::runtime_error(error);
			}
			auto history = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
			for (auto* feature : targets)
				if (settings.contains(feature->GetName()) || (choices.contains("presets") && choices["presets"].contains(feature->GetShortName())))
					history.erase(feature->GetShortName());
			std::erase_if(targets, [&](Feature* feature) { return !NeedsPresetChange(feature, choices) && !NeedsToggleChange(feature, choices); });
			for (auto* feature : targets)
				if (const auto* reason = SelectionBlockReason(feature))
					throw std::runtime_error(feature->GetShortName() + ": " + reason);
			applied = PerformanceTuningRenderer::ApplyFeatureSettingsTransaction(targets, [&] {
				PerformanceTuningRenderer::RestoreFeatureToggleHistory(history);
				for (auto* feature : targets) {
					const auto name = feature->GetShortName();
					if (NeedsPresetChange(feature, choices) && !FeaturePresets::Apply(*feature, choices["presets"][name].get<std::string>())) {
						error = "Feature rejected its preset: " + name;
						return false;
					}
					if (NeedsToggleChange(feature, choices) && !PerformanceTuningRenderer::SetFeatureEnabled(feature, choices["features"][name])) {
						error = "Feature rejected its toggle: " + name;
						if (const auto* reason = PerformanceTuningRenderer::GetFeatureToggleFailureReason(feature))
							error += ": " + std::string(reason);
						return false;
					}
				}
				json desiredUpscaling;
				const auto desiredMethod = UpscalingChange(choices, desiredUpscaling, &skipped);
				if (desiredMethod) {
					if (const auto* reason = SelectionBlockReason(&upscaling)) {
						error = std::string("Upscaling: ") + reason;
						return false;
					}
				}
				sceneScope->Finish();
				if (desiredMethod) {
					const auto suspendForRollback = [&] {
						try {
							rollbackSceneScope.emplace();
						} catch (const std::exception& failure) {
							throw PerformanceTuningController::SettingsRollbackError(std::string("Could not suspend scene settings for rollback: ") + failure.what());
						}
					};
					Upscaling::UpscalingTransitionApplyDisposition disposition;
					try {
						disposition = upscaling.ApplyCSMenuUpscalingTransition(*desiredMethod, upscaling.GetVRRenderScaleModePreference(),
												   desiredUpscaling["qualityMode"], desiredUpscaling["dlssPreset"], "performance profile", Upscaling::VRUpscalingTransitionOrigin::CSMenu, 0, desiredUpscaling["fsr4RuntimeEnable"].get<bool>())
						                  .disposition;
					} catch (...) {
						suspendForRollback();
						throw;
					}
					if (disposition == Upscaling::UpscalingTransitionApplyDisposition::Rejected) {
						suspendForRollback();
						error = "The upscaling transition was rejected.";
						return false;
					}
				}
				return true;
			});
		} catch (const PerformanceTuningController::SettingsRollbackError& exception) {
			transactionRestored = false;
			error = exception.what();
		} catch (const std::exception& exception) {
			error = std::string("Performance preset failed: ") + exception.what();
		} catch (...) {
			error = "Performance preset failed unexpectedly.";
		}
		if (!applied) {
			bool restored = transactionRestored;
			if (!previousSettings.is_null()) {
				std::string restoreError;
				bool snapshotRestored = false;
				try {
					snapshotRestored = globals::state->ApplySettingsSnapshot(previousSettings, restoreError);
				} catch (const std::exception& failure) {
					restoreError = failure.what();
				} catch (...) {
					restoreError = "Unexpected restoration failure.";
				}
				restored &= snapshotRestored;
				if (!snapshotRestored)
					error += "; rollback failed: " + restoreError;
			}
			FeaturePresets::Load(previousPresetSelections);
			activeProfile = previousProfile;
			PerformanceTuningRenderer::RestoreFeatureToggleHistory(previousToggleHistory);
			try {
				if (rollbackSceneScope)
					rollbackSceneScope->Finish();
				else
					sceneScope->Finish();
			} catch (const std::exception& failure) {
				restored = false;
				error += "; restoring scene settings failed: " + std::string(failure.what());
			}
			globals::menu->RequestSettingsDirtyCheck();
			return { { "accepted", false }, { "error", error + (restored ? " Previous feature settings and toggle history were restored." : "") } };
		}
		activeProfile = a_profile;
		globals::menu->RequestSettingsDirtyCheck();
		std::string message = "Performance profile accepted. Upscaling may finish asynchronously. Save CSX settings to keep it.";
		if (!skipped.empty()) {
			message = "Performance profile accepted. Skipped: ";
			for (const auto& entry : skipped) {
				if (message.back() != ' ')
					message += ", ";
				message += entry.get<std::string>();
			}
			message += ". Save CSX settings to keep it.";
		}
		return { { "accepted", true }, { "skippedUnavailableFeatures", skipped }, { "message", message } };
	}

	nlohmann::json Status()
	{
		auto profiles = json::array();
		for (const auto name : PerformanceProfiles::Names) {
			const auto choices = Resolve(name);
			profiles.push_back({ { "name", name }, { "choices", choices }, { "matches", Matches(choices) } });
		}
		return { { "userDefined", user.Save() }, { "profiles", profiles }, { "selected", activeProfile }, { "featureSelections", FeaturePresets::Status() } };
	}

	nlohmann::json IncludedFeaturesStatus()
	{
		auto features = json::array();
		const auto selections = includedFeatureChoices.is_null() ? MakeIncludedFeatureChoices(false) : includedFeatureChoices;
		const auto current = MakeIncludedFeatureChoices(true);
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			if (!IsIncludedFeature(feature))
				continue;
			const auto [readOnlyReason, readOnlyEnabled] = IncludedFeatureReadOnlyState(feature);
			const bool enabled = readOnlyReason ? readOnlyEnabled : current.value(name, false);
			features.push_back({ { "feature", name }, { "name", feature->GetDisplayName() }, { "category", feature->GetCategory() },
				{ "currentEnabled", enabled }, { "selected", readOnlyReason ? enabled : selections.value(name, enabled) },
				{ "editable", !readOnlyReason && !IncludedFeaturesBlockReason() }, { "readOnlyReason", readOnlyReason ? json(readOnlyReason) : json(nullptr) } });
		}
		return { { "features", features }, { "open", includedFeaturesOpen }, { "editingFeature", editedFeature ? json(editedFeature->GetShortName()) : json(nullptr) } };
	}

	nlohmann::json SelectIncludedFeature(std::string_view a_name, bool a_enabled)
	{
		if (const auto* reason = IncludedFeaturesBlockReason())
			return { { "accepted", false }, { "error", reason } };
		auto* feature = FindFeature(a_name);
		if (const auto* reason = SelectionAvailabilityBlockReason(feature))
			return { { "accepted", false }, { "error", reason } };
		if (includedFeatureChoices.is_null())
			includedFeatureChoices = MakeIncludedFeatureChoices(false);
		includedFeatureChoices[std::string(a_name)] = a_enabled;
		return { { "accepted", true }, { "message", "" } };
	}

	nlohmann::json RestoreIncludedFeatures()
	{
		if (const auto* reason = IncludedFeaturesBlockReason())
			return { { "accepted", false }, { "error", reason } };
		includedFeatureChoices = MakeIncludedFeatureChoices(true);
		return { { "accepted", true }, { "message", "Selection restored from current settings." } };
	}

	nlohmann::json SaveIncludedFeatures()
	{
		if (const auto* reason = IncludedFeaturesBlockReason())
			return { { "accepted", false }, { "error", reason } };
		if (!includedFeatureChoices.is_object() || includedFeatureChoices.empty())
			return { { "accepted", false }, { "error", "No feature selections to save." } };
		auto candidate = user.choices;
		for (const auto& [name, enabled] : includedFeatureChoices.items()) {
			auto* feature = FindFeature(name);
			if (feature && feature->GetPresetConflictReason())
				continue;
			if (!IsLoaded(feature) || !IsSelectable(feature) || !enabled.is_boolean())
				return { { "accepted", false }, { "error", "Feature availability changed. Restore the selection from current settings." } };
			if (feature != &globals::features::upscaling) {
				candidate["features"][name] = enabled;
				continue;
			}
			auto upscaling = user.Resolve(REL::Module::IsVR()).at("upscaling");
			if (!enabled.get<bool>()) {
				upscaling["upscaleMethod"] = 0;
				upscaling["upscaleMethodNoDLSS"] = 0;
			} else if (Upscaling::ResolvePerformanceCostMeasurementMethod(upscaling.at("upscaleMethod"), upscaling.at("upscaleMethodNoDLSS")) == Upscaling::UpscaleMethod::kNONE) {
				upscaling = CurrentUpscalingMethod() != Upscaling::UpscaleMethod::kNONE ? CaptureUpscaling() : PerformanceProfiles::BuiltIn(user.base, REL::Module::IsVR()).at("upscaling");
			}
			candidate["upscaling"] = std::move(upscaling);
		}
		if (!PerformanceProfiles::ValidateChoices(candidate))
			return { { "accepted", false }, { "error", "These feature selections cannot be stored in MyPerformance." } };
		if (!globals::menu->PrepareSettingsMutation())
			return { { "accepted", false }, { "error", "Could not preserve saved settings." } };
		user.choices = std::move(candidate);
		globals::menu->RequestSettingsDirtyCheck();
		return { { "accepted", true }, { "message", "Feature choices stored in MyPerformance. Save settings to keep them." } };
	}

	Feature* EditedFeature() { return editedFeature; }

	nlohmann::json BeginFeatureEdit(std::string_view a_name)
	{
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		auto* feature = FindFeature(a_name);
		if (const auto* reason = SelectionBlockReason(feature))
			return { { "accepted", false }, { "error", reason } };
		try {
			auto baseline = json::object();
			for (auto* item : Feature::GetFeatureList()) {
				if (!IsAvailable(item))
					continue;
				baseline[item->GetShortName()] = CaptureEditorSettings(item);
			}
			editBaseline = std::move(baseline);
			editToggleHistory = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
			editPresetSelections = FeaturePresets::Save();
			editedFeature = feature;
			globals::menu->OpenMenu();
			includedFeaturesOpen = true;
			selectedProfile = 3;
			return { { "accepted", true }, { "message", "Editing live settings. Apply saves to MyPerformance and CSX; Restore returns to the opening settings." } };
		} catch (const std::exception& error) {
			return { { "accepted", false }, { "error", error.what() } };
		}
	}

	nlohmann::json EndFeatureEdit()
	{
		editedFeature = nullptr;
		editBaseline = editToggleHistory = editPresetSelections = nullptr;
		includedFeaturesOpen = true;
		selectedProfile = 3;
		globals::menu->SelectFeatureMenu(FeatureListRenderer::GetBuiltInPageMenuEntryId("PerformancePresets"));
		return { { "accepted", true }, { "message", "Returned to MyPerformance. Current game settings were kept." } };
	}

	nlohmann::json RestoreFeatureEdit()
	{
		if (const auto* reason = EditorBlockReason(GlobalSettingsAction::Load))
			return { { "accepted", false }, { "error", reason } };
		try {
			std::vector<Feature*> targets;
			auto previous = json::object();
			auto history = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
			auto selections = FeaturePresets::Save();
			for (auto* feature : Feature::GetFeatureList()) {
				const auto id = feature->GetShortName();
				if (!editBaseline.contains(id) || !IsAvailable(feature))
					continue;
				CopyEntry(history, editToggleHistory, id);
				CopyEntry(selections, editPresetSelections, feature->GetName());
				auto current = CaptureEditorSettings(feature);
				if (current != editBaseline[id]) {
					targets.push_back(feature);
					previous[id] = std::move(current);
				}
			}
			for (auto* feature : targets)
				if (const auto* reason = PerformanceTuningRenderer::GetFeatureSceneControlBlockReason(feature))
					return { { "accepted", false }, { "error", reason } };
			const bool restored = PerformanceTuningRenderer::ApplyFeatureSettingsTransaction(targets, [&] {
				try {
					for (auto* feature : targets)
						RestoreEditorSettings(feature, editBaseline.at(feature->GetShortName()));
				} catch (const std::exception& error) {
					std::string message = error.what();
					for (auto* feature : targets) {
						try {
							RestoreEditorSettings(feature, previous.at(feature->GetShortName()));
						} catch (const std::exception& rollback) {
							message += "; restoring " + feature->GetName() + " also failed: " + rollback.what();
						}
					}
					throw std::runtime_error(message);
				}
				return true;
			});
			if (!restored)
				return { { "accepted", false }, { "error", "The opening settings could not be restored." } };
			PerformanceTuningRenderer::RestoreFeatureToggleHistory(history);
			FeaturePresets::Load(selections);
			WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
			WeatherManager::GetSingleton()->RefreshFeatureOverrides();
			globals::menu->RequestSettingsDirtyCheck();
			return { { "accepted", true }, { "message", "Opening settings restored. Apply to save this restored state." } };
		} catch (const std::exception& error) {
			return { { "accepted", false }, { "error", error.what() } };
		}
	}

	nlohmann::json ApplyFeatureEdit()
	{
		if (const auto* reason = EditorBlockReason(GlobalSettingsAction::Save))
			return { { "accepted", false }, { "error", reason } };
		const auto previous = user;
		try {
			json settings;
			editedFeature->SaveBaseSettings(settings);
			if (!settings.is_object() || !PerformanceProfiles::ValidateSettings(settings))
				return { { "accepted", false }, { "error", "The feature settings cannot be stored in this profile." } };
			AppendChoices(user.choices, editedFeature);
			const auto filtered = PortableSettings(json{ { editedFeature->GetName(), settings } });
			CopyEntry(user.settings, filtered, editedFeature->GetName());
			if (!globals::state->Save()) {
				user = previous;
				return { { "accepted", false }, { "error", globals::menu->GetSettingsSaveMessage() } };
			}
			if (includedFeatureChoices.is_object())
				includedFeatureChoices[editedFeature->GetShortName()] = editedFeature == &globals::features::upscaling ? CurrentUpscalingMethod() != Upscaling::UpscaleMethod::kNONE : editedFeature->IsPerformanceToggleEnabled();
			return { { "accepted", true }, { "message", "Saved to MyPerformance and CSX settings." } };
		} catch (const std::exception& error) {
			user = previous;
			return { { "accepted", false }, { "error", error.what() } };
		}
	}

	SettingsFooter FeatureEditFooter()
	{
		const auto* saveReason = EditorBlockReason(GlobalSettingsAction::Save);
		const auto* restoreReason = EditorBlockReason(GlobalSettingsAction::Load);
		return { globals::menu->HasUnsavedSettings(), feedback.error, "MyPerformance feature", feedback.message,
			{ SettingsAction{ "Back to MyPerformance", "Return to the tiles and keep current game settings.", true, [] { Report(EndFeatureEdit()); }, nullptr, "Back" },
				SettingsAction{ "Apply to profile", saveReason ? saveReason : "Save these feature settings to MyPerformance and normal CSX settings.", !saveReason, [] { Report(ApplyFeatureEdit()); }, nullptr, "Apply" },
				SettingsAction{ "Restore", restoreReason ? restoreReason : "Restore the game settings from before opening this feature.", !restoreReason, [] { Report(RestoreFeatureEdit()); } } } };
	}

	void DrawSaveChoice(Feature* a_feature, float a_rightEdge)
	{
		if (a_feature && !IsSelectable(a_feature))
			return;
		const auto* reason = MutationBlockReason();
		if (!reason && a_feature)
			reason = SelectionBlockReason(a_feature);
		if (!reason && !a_feature && std::ranges::none_of(Feature::GetFeatureList(), [](Feature* feature) { return IsSelectable(feature) && !SelectionBlockReason(feature); }))
			reason = "No editable performance choices are available to save.";
		const auto start = ImGui::GetCursorScreenPos();
		const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
		const float padding = ImGui::GetStyle().FramePadding.x * 2;
		const char* label = "Save settings to MyPerformance###SaveToMyPerformance";
		if (ImGui::CalcTextSize(label, nullptr, true).x + padding > available)
			label = "Save settings\nto MyPerformance###SaveToMyPerformance";
		const float width = std::min(available, ImGui::CalcTextSize(label, nullptr, true).x + padding);
		const float right = a_rightEdge > 0 ? std::min(a_rightEdge, start.x + available) : start.x + available;
		ImGui::SetCursorScreenPos({ std::max(start.x, right - width), start.y });
		{
			const auto disabled = Util::DisableGuard(reason != nullptr);
			if (ImGui::Button(label, { width, 0 }))
				Report(a_feature ? Capture(a_feature->GetShortName()) : CaptureAll());
		}
		Util::AddTooltip(reason ? reason : a_feature ? "Adds this feature's current On/Off state and named preset, or Upscaling choices, to MyPerformance. Other features and individual visual adjustments are excluded. Save CSX settings in the header to keep MyPerformance." :
													   "Adds current On/Off states, named feature presets and Upscaling choices for all editable features to MyPerformance, including features switched off. Unavailable or controlled features keep their previously saved choices. Individual visual adjustments are excluded. Save CSX settings in the header to keep MyPerformance.");
		ImGui::SetCursorScreenPos({ start.x, ImGui::GetCursorScreenPos().y });
		feedback.Draw();
	}

	void RenderPresets()
	{
		if (includedFeaturesOpen)
			DrawIncludedFeatures();
		else
			DrawPresets();
	}
	nlohmann::json ImportProfile(const std::filesystem::path& source)
	{
		if (const auto* reason = PrepareProfileMutation())
			return { { "accepted", false }, { "error", reason } };
		try {
			return StageImportedProfile(Presets::ReadProfileDocument(source));
		} catch (const std::exception& error) {
			return { { "accepted", false }, { "error", error.what() } };
		}
	}

	nlohmann::json ExportProfile(const std::filesystem::path& folder, const std::string& name)
	{
		try {
			if (!Presets::IsPackId(name))
				throw std::runtime_error("Choose a valid profile name.");
			if (!folder.is_absolute())
				throw std::runtime_error("Choose an absolute export folder.");
			std::filesystem::create_directories(folder);
			const auto path = folder / std::filesystem::path(std::u8string(name.begin(), name.end()) + u8".MyPerformance.json");
			if (std::filesystem::exists(path))
				throw std::runtime_error("That profile already exists. Choose another name.");
			std::string error;
			auto portable = user;
			portable.settings = PortableSettings(user.settings);
			if (!Util::FileHelpers::WriteTextFileAtomic(path, SettingsSerialization::Serialize(PerformanceProfiles::MakeExport(portable, Plugin::VERSION_LABEL)), error, false, false))
				throw std::runtime_error(error);
			return { { "accepted", true }, { "path", Util::PathToUtf8(path) }, { "message", "MyPerformance exported." } };
		} catch (const std::exception& error) {
			return { { "accepted", false }, { "error", error.what() } };
		}
	}

}
