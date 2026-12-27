#include "SettingsActions.h"

#include "Feature.h"
#include "FeatureSettingsScope.h"
#include "Features/LightLimitFix/ParticleLights.h"
#include "Globals.h"
#include "Menu.h"
#include "PerformanceTuningRenderer.h"
#include "SettingsPage.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/UI.h"
#include "WeatherManager.h"
#include "WeatherVariableRegistry.h"

#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace MenuUI
{
	namespace
	{
		std::unordered_map<Feature*, ActionFeedback> featureFeedback;

		const char* FeatureActionBlockReason(Feature* feature, bool requireEnabledAtBoot, GlobalSettingsAction action)
		{
			if (const auto* reason = GetGlobalSettingsActionBlockReason(action))
				return reason;
			if (!feature || !feature->loaded || (requireEnabledAtBoot && globals::state->IsFeatureDisabled(feature->GetShortName())))
				return "This feature's settings are unavailable in this session.";
			return PerformanceTuningRenderer::GetFeatureSceneControlBlockReason(feature);
		}

		const char* FeatureSettingsActionBlockReason(Feature* feature, bool requireEnabledAtBoot, GlobalSettingsAction action)
		{
			if (const auto* reason = FeatureActionBlockReason(feature, requireEnabledAtBoot, action))
				return reason;
			return feature->HasFeatureSettings() ? nullptr : "This feature has no saved settings.";
		}
	}

	const ActionFeedback& GetFeatureSettingsFeedback(Feature* feature) { return featureFeedback[feature]; }

	const char* GetFeatureMutationBlockReason(Feature* feature, bool requireEnabledAtBoot)
	{
		return FeatureActionBlockReason(feature, requireEnabledAtBoot, GlobalSettingsAction::Load);
	}

	const char* GetFeatureSettingsActionBlockReason(Feature* feature, GlobalSettingsAction action)
	{
		if (action != GlobalSettingsAction::Save && action != GlobalSettingsAction::Load && action != GlobalSettingsAction::RestoreDefaults)
			return "Unknown feature settings action.";
		return FeatureSettingsActionBlockReason(feature, action != GlobalSettingsAction::Save, action);
	}

	bool InvokeFeatureSettingsAction(GlobalSettingsAction action, Feature* feature)
	{
		auto& feedback = featureFeedback[feature];
		feedback.error = true;
		if (const auto* reason = GetFeatureSettingsActionBlockReason(feature, action)) {
			feedback.message = reason;
			return false;
		}
		try {
			if (action == GlobalSettingsAction::Save) {
				const bool saved = globals::state->Save(State::ConfigMode::USER, feature);
				feedback.message = saved ? "This feature's settings were saved." : globals::menu->GetSettingsSaveMessage();
				feedback.error = !saved;
				return saved;
			}
			if (!globals::menu->PrepareSettingsMutation())
				throw std::runtime_error("Could not preserve the saved settings baseline.");
			json saved;
			if (action == GlobalSettingsAction::Load && !globals::menu->CopySavedFeatureSettings(feature->GetName(), saved))
				throw std::runtime_error("No saved settings are available for this feature.");
			if (action != GlobalSettingsAction::Load && action != GlobalSettingsAction::RestoreDefaults)
				throw std::runtime_error("Unknown feature settings action.");
			std::vector<Feature*> targets{ feature };
			for (auto* related : Feature::GetFeatureList())
				if (related != feature && related->loaded && FeatureSettingsScope::Includes(feature->GetName(), related->GetName()))
					targets.push_back(related);
			json previous = json::object();
			for (auto* target : targets) {
				// Hosted preferences remain editable independently of their owner's startup switch.
				const bool requireEnabledAtBoot = !FeatureSettingsScope::IsWaterHorizonScope(feature->GetName(), target->GetName()) &&
				                                  !FeatureSettingsScope::IsVRFoveationScope(feature->GetName(), target->GetName());
				if (const auto* reason = FeatureSettingsActionBlockReason(target, requireEnabledAtBoot, action))
					throw std::runtime_error(reason);
				target->SaveBaseSettings(previous[target->GetName()]);
				if (action == GlobalSettingsAction::Load && !saved.contains(target->GetName()) &&
					!FeatureSettingsScope::IsWaterSurfaceScope(feature->GetName(), target->GetName()) &&
					!FeatureSettingsScope::IsWaterHorizonScope(feature->GetName(), target->GetName()) &&
					!FeatureSettingsScope::IsVRFoveationScope(feature->GetName(), target->GetName()))
					throw std::runtime_error("No saved settings are available for " + target->GetName() + ".");
			}
			json previousMenu = json::object();
			globals::menu->CaptureFeatureMenuSettings(feature->GetName(), previousMenu);
			const bool applied = PerformanceTuningRenderer::ApplyFeatureSettingsTransaction(targets, [&] {
				try {
					for (auto* target : targets) {
						if (action == GlobalSettingsAction::Load) {
							auto loaded = FeatureSettingsScope::MergeSection(feature->GetName(), target->GetName(), previous.at(target->GetName()), saved.value(target->GetName(), json::object()));
							target->LoadSettings(loaded);
						} else if (FeatureSettingsScope::IsVRFoveationScope(feature->GetName(), target->GetName())) {
							// Omitted FOV fields decode to defaults without temporarily resetting the renderer or quality profile.
							auto restored = FeatureSettingsScope::MergeSection(feature->GetName(), target->GetName(), previous.at(target->GetName()), json::object());
							target->LoadSettings(restored);
						} else {
							target->RestoreDefaultSettings();
							if (FeatureSettingsScope::IsPartialSection(feature->GetName(), target->GetName())) {
								json defaults;
								target->SaveSettings(defaults);
								auto restored = FeatureSettingsScope::MergeSection(feature->GetName(), target->GetName(), previous.at(target->GetName()), defaults);
								target->LoadSettings(restored);
							}
						}
					}
					globals::menu->ApplyFeatureMenuSettings(feature->GetName(), action == GlobalSettingsAction::Load ? &saved : nullptr);
				} catch (...) {
					bool rollbackFailed = false;
					try {
						globals::menu->ApplyFeatureMenuSettings(feature->GetName(), &previousMenu);
					} catch (...) {
						rollbackFailed = true;
					}
					for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
						try {
							(*it)->LoadSettings(previous.at((*it)->GetName()));
						} catch (...) {
							rollbackFailed = true;
						}
					}
					if (rollbackFailed)
						throw std::runtime_error("The feature action failed and its previous settings could not be recovered.");
					throw;
				}
				return true; }, true);
			if (!applied)
				throw std::runtime_error("The feature rejected the settings change.");
			auto* registry = WeatherVariables::GlobalWeatherRegistry::GetSingleton();
			bool weatherChanged = false;
			for (auto* target : targets) {
				if (registry->HasWeatherSupport(target->GetShortName())) {
					registry->CaptureFeatureUserSettings(target->GetShortName());
					weatherChanged = true;
				}
			}
			if (weatherChanged) {
				WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
				WeatherManager::GetSingleton()->RefreshFeatureOverrides();
			}
			globals::menu->RequestSettingsDirtyCheck();
			feedback.message = action == GlobalSettingsAction::Load ? "This feature's last saved settings were restored." : "Defaults restored for this feature. Save to keep them.";
			feedback.error = false;
			return true;
		} catch (const std::exception& error) {
			feedback.message = error.what();
		} catch (...) {
			feedback.message = "The feature action failed. Check CSX.log.";
		}
		logger::warn("Feature settings action failed for {}: {}", feature->GetShortName(), feedback.message);
		globals::menu->RequestSettingsDirtyCheck();
		return false;
	}

	const char* GetGlobalSettingsActionBlockReason(GlobalSettingsAction action)
	{
		if (action == GlobalSettingsAction::None)
			return nullptr;
		if (PerformanceTuningRenderer::BlocksSettingsInteraction())
			return "Finish or cancel the performance comparison before changing settings or clearing shaders.";
		if (action == GlobalSettingsAction::Save ? Util::IsSettingsSaveBlocked(globals::state) : Util::IsSettingsMutationBlocked(globals::state)) {
			if (globals::state && !globals::state->IsStartupMenuInitializationComplete())
				return "Wait for startup initialization to finish before changing graphics settings.";
			return "Wait for the current game save or load to finish before changing settings.";
		}
		if (action == GlobalSettingsAction::ClearShaderCache) {
			if (globals::shaderCache->IsAwaitingMenuCloseCapture())
				return "Close the menu to finish the active-shader capture.";
			if (globals::shaderCache->IsCapturingActiveShaders())
				return "Wait for the active-shader capture to finish.";
		}
		return nullptr;
	}

	const char* GetGlobalSettingsActionHelp(GlobalSettingsAction action)
	{
		switch (action) {
		case GlobalSettingsAction::Save:
			if (const auto& message = globals::menu->GetSettingsSaveMessage(); !message.empty())
				return message.c_str();
			return "Save global CSX settings, menu zoom and theme selection. Theme appearance, Stabilizer profiles and editor files have their own Save actions.";
		case GlobalSettingsAction::Load:
			return "Replace current CSX settings with saved settings, including the saved theme selection.";
		case GlobalSettingsAction::RestoreDefaults:
			return "Restore installed CSX defaults for the menu, shaders and loaded features. Save CSX settings to keep these changes.";
		case GlobalSettingsAction::ClearShaderCache:
			return Util::GetClearShaderCacheTooltip();
		default:
			return "";
		}
	}

	void InvokeGlobalSettingsAction(GlobalSettingsAction action)
	{
		if (const auto* reason = GetGlobalSettingsActionBlockReason(action)) {
			globals::menu->ReportSettingsSaveResult(false, reason);
			return;
		}
		switch (action) {
		case GlobalSettingsAction::Save:
			if (globals::state->Save())
				featureFeedback.clear();
			break;
		case GlobalSettingsAction::Load:
			globals::state->Load();
			featureFeedback.clear();
			globals::features::llf::particleLights.GetConfigs();
			break;
		case GlobalSettingsAction::RestoreDefaults:
			{
				std::string error;
				if (!globals::state->RestoreDefaultSettings(error))
					globals::menu->ReportSettingsSaveResult(false, std::move(error));
				else
					featureFeedback.clear();
				break;
			}
		case GlobalSettingsAction::ClearShaderCache:
			Util::RequestClearShaderCacheConfirmation(Util::ResolveShaderCacheClearScope());
			break;
		case GlobalSettingsAction::None:
			break;
		}
	}

	void DrawGlobalSettingsButton(GlobalSettingsAction action, const char* label, ImVec2 size)
	{
		const bool dirty = action == GlobalSettingsAction::Save && (globals::menu->HasUnsavedSettings() || globals::menu->HasPendingUIPreferences());
		ImGui::PushStyleColor(ImGuiCol_Text, dirty ? globals::menu->GetTheme().StatusPalette.Warning : ImGui::GetStyleColorVec4(ImGuiCol_Text));
		const SKSE::stl::scope_exit restoreText([] { ImGui::PopStyleColor(); });
		const auto* reason = GetGlobalSettingsActionBlockReason(action);
		{
			const auto disabled = Util::DisableGuard(reason != nullptr);
			if (Util::ButtonWithFlash(label, size))
				InvokeGlobalSettingsAction(action);
		}
		Util::AddTooltip(reason ? reason : GetGlobalSettingsActionHelp(action), ImGuiHoveredFlags_AllowWhenDisabled);
	}
}
