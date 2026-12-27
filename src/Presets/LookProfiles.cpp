#include "LookProfiles.h"
#include "LookProfileState.h"
#include "LookSceneRuntime.h"
#include "ModlistSettings.h"
#include "UpscalingAppearance.h"

#include "Feature.h"
#include "FeatureSettingsScope.h"
#include "Features/AdaptiveBrightness.h"
#include "Features/NeuralRenderingFeature.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/UnifiedWaterSettingsMigration.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Globals.h"
#include "Menu.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "Menu/SettingsActions.h"
#include "PresetCompatibility.h"
#include "SceneSettingsManager.h"
#include "SettingsOverrideManager.h"
#include "State.h"
#include "Utils/FileSystem.h"
#include "WeatherManager.h"
#include "WeatherVariableRegistry.h"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace Presets
{
	namespace
	{
		bool HasVisualRuntime(std::string_view feature)
		{
			return feature != "NeuralRendering" || NeuralRendering::Runtime::IsInstalled();
		}

		void ApplyFeatureAppearance(Feature* feature, Json& settings)
		{
			const auto name = feature->GetShortName();
			if (name == "Upscaling")
				ApplyUpscalingAppearance(globals::features::upscaling.settings, settings, Upscaling::kDLSSSharpenerModeMaxIndex);
			else if (name == "NeuralRendering") {
				const auto rendering = settings.value("rendering", Json::object());
				if (rendering.contains("neuralRenderingEnabled") && rendering.at("neuralRenderingEnabled").get<bool>() && !feature->IsPerformanceToggleEnabled()) {
					if (!feature->SupportsPerformanceProfileToggle() || !globals::features::upscaling.IsNeuralRenderingUpscalingAvailable())
						throw std::runtime_error("the current hardware, driver or upscaling profile cannot enable NR");
					if (const auto* reason = PerformanceTuningRenderer::GetFeatureControlBlockReason(feature))
						throw std::runtime_error(reason);
				}
				NeuralRenderingFeature::Instance().LoadSettingsChecked(settings);
			} else
				feature->LoadSettings(settings);
		}

		Json CoreAppearance()
		{
			const auto* state = globals::state;
			return { { "Refraction Scale", state->refractionScale }, { "PBR Metal Reflection Scale", state->pbrMetalReflectionScale },
				{ "PBR Metal Highlight Scale", state->pbrMetalHighlightScale } };
		}

		void ApplyCoreAppearance(const Json& values)
		{
			auto* state = globals::state;
			state->refractionScale = std::clamp(values.at("Refraction Scale").get<float>(), 0.0f, 2.0f);
			state->pbrMetalReflectionScale = std::clamp(values.at("PBR Metal Reflection Scale").get<float>(), 0.0f, 2.0f);
			state->pbrMetalHighlightScale = std::clamp(values.at("PBR Metal Highlight Scale").get<float>(), 0.0f, 2.0f);
		}

		Json AvailableEdits(const Json& personal, const Json& schemas)
		{
			if (!personal.is_object())
				throw std::runtime_error("Invalid personal Visuals profile");
			Json result = Json::object();
			for (const auto* key : { "edits", "manualEdits" }) {
				auto edits = personal.value(key, Json::object());
				if (!edits.is_object())
					throw std::runtime_error("Invalid personal Visuals edits");
				for (auto& [feature, values] : edits.items()) {
					if (!HasVisualRuntime(feature))
						continue;
					TryLookFeatureSettings(feature, [&] {
					if (!values.is_object())
						throw std::runtime_error("Invalid personal edits for " + feature);
					if (!schemas.contains(feature) || schemas.at(feature).empty())
						return;
					if (feature == "UnifiedWater")
						UnifiedWaterSettingsMigration::MigrateShallowSurface(values);
					std::string error;
					if (!ValidatePatch(values, schemas.at(feature), error, "/" + feature))
						throw std::runtime_error(error);
					auto& current = result[feature];
					Overlay(current, InheritLegacyVisualsFlags(feature, current, SelectDomain(feature, values, SettingsDomain::Appearance))); }, [](const auto& warning) { logger::warn("{}", warning); });
				}
			}
			return result;
		}

		void OverlayProfileEdits(Json& target, const Json& edits)
		{
			for (const auto& [feature, values] : edits.items()) {
				auto& current = target[feature];
				Overlay(current, InheritLegacyVisualsFlags(feature, current, values));
			}
		}

		void RestoreProfileState(const SceneSettingsManager::LookState& scenes, const std::vector<LookPack>& packs, std::string& error)
		{
			try {
				SceneSettingsManager::GetSingleton()->RestoreLookState(scenes);
				LookSceneRuntime::Use(packs.empty() ? nullptr : &packs.front());
			} catch (const std::exception& failure) {
				error += "\nCould not restore profile ownership: " + std::string(failure.what());
			}
		}

		Json PersonalSwitches(const LookPack& pack, const Json& personal)
		{
			auto result = pack.featureSwitches;
			const auto edits = personal.value("featureSwitches", Json::object());
			if (!edits.is_object())
				throw std::runtime_error("Invalid personal feature switches");
			for (const auto& [name, value] : edits.items()) {
				if (!HasVisualRuntime(name))
					continue;
				TryLookFeatureSettings(name, [&] {
				if (!value.is_boolean() || !pack.featureSwitches.contains(name))
					throw std::runtime_error("Invalid personal feature switch: " + name);
				result[name] = value; }, [](const auto& warning) { logger::warn("{}", warning); });
			}
			return result;
		}

		void RemoveSceneOverrides(Json& layer, const Json& overrides)
		{
			for (const auto& [feature, values] : overrides.items())
				if (layer.contains(feature)) {
					RemoveCovered(layer[feature], values);
					if (layer[feature].empty())
						layer.erase(feature);
				}
		}
	}

	LookProfiles& LookProfiles::Get()
	{
		static LookProfiles instance;
		return instance;
	}

	std::filesystem::path LookProfiles::RootPath() { return Util::PathHelpers::GetCommunityShaderPath() / "Presets"; }

	void LookProfiles::CaptureFactorySettings()
	{
		if (!factory.empty())
			return;
		factory["Advanced"] = CoreAppearance();
		for (auto* feature : Feature::GetFeatureList()) {
			if (!HasProfileSettings(feature->GetShortName()) || !HasVisualRuntime(feature->GetShortName()))
				continue;
			if (feature->GetShortName() == "Upscaling") {
				factory["Upscaling"] = CaptureUpscalingAppearance(globals::features::upscaling.settings);
				continue;
			}
			Json values;
			feature->SaveSettings(values);
			if (values.is_object())
				factory[feature->GetShortName()] = std::move(values);
		}
	}

	bool LookProfiles::HasVisualConflict(const Feature& feature, std::string_view name)
	{
		// NR validates optional settings independently. Upscaling appearance is independent of its method.
		return name != "NeuralRendering" && name != "Upscaling" && feature.GetPresetConflictReason();
	}

	Json LookProfiles::Capture() const
	{
		Json values = { { "Advanced", CoreAppearance() } };
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			if (!feature->loaded || !HasProfileSettings(name) || !HasVisualRuntime(name) || HasVisualConflict(*feature, name))
				continue;
			if (name == "Upscaling") {
				values[name] = CaptureUpscalingAppearance(globals::features::upscaling.settings);
				continue;
			}
			Json settings;
			feature->SaveBaseSettings(settings);
			if (settings.is_object())
				values[name] = std::move(settings);
		}
		return values;
	}

	Json LookProfiles::Schemas(Json schemas) const
	{
		for (auto& [feature, values] : schemas.items()) values = CompleteSettingsSchema(feature, std::move(values));
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			// A conflict can disable a known feature after its serializer supplied the factory schema.
			if (!schemas.contains(name) && factory.contains(name) && HasVisualConflict(*feature, name))
				schemas[name] = CompleteSettingsSchema(name, factory.at(name));
			else if (feature->loaded && !HasProfileSettings(name))
				schemas[name] = Json::object();
		}
		if (schemas.contains("AdaptiveBrightness")) {
			auto& ab = schemas["AdaptiveBrightness"];
			// Dynamic location lists need an entry shape even before the first authored location.
			ab["locationOverrides"] = Json::array({ Json{ { "key", "" }, { "name", "" }, { "type", "Location" },
				{ "cocCode", "" }, { "layered", false }, { "profile", ab.at("globalProfile") },
				{ "skyLighting", { { "MinShadowElevation", 0.f }, { "HorizonFadeHours", 0.f } } } } });
		}
		return schemas;
	}

	Json LookProfiles::Appearance(const Json& values) const
	{
		Json result = Json::object();
		for (const auto& [feature, settings] : values.items()) {
			if (!HasVisualRuntime(feature))
				continue;
			auto part = SelectDomain(feature, settings, SettingsDomain::Appearance);
			if (!part.empty())
				result[feature] = std::move(part);
		}
		return result;
	}

	Json LookProfiles::BuildBase(const std::vector<LookPack>& packs) const
	{
		auto base = Appearance(installed);
		for (const auto& pack : packs) Overlay(base, pack.baseline);
		return base;
	}

	Json LookProfiles::DocumentAppearance(const Json& settings) const
	{
		Json values = Json::object();
		if (settings.contains("Advanced"))
			values["Advanced"] = settings.at("Advanced");
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			if (HasProfileSettings(name) && HasVisualRuntime(name) && (feature->loaded || HasVisualConflict(*feature, name)))
				if (const auto found = settings.find(feature->GetName()); found != settings.end() && found->is_object())
					TryLookFeatureSettings(name, [&] {
						if (name == "NeuralRendering") {
							std::string error;
							if (found->contains("schemaVersion") && found->at("schemaVersion") != 1)
								throw std::runtime_error("unsupported NR settings schema");
							Json schema;
							feature->SaveBaseSettings(schema);
							if (!ValidatePatch(*found, CompleteSettingsSchema("NeuralRendering", std::move(schema)), error, "/NeuralRendering"))
								throw std::runtime_error(error);
						}
						values[name] = *found; }, [](const auto& warning) { logger::warn("{}", warning); });
		}
		return Appearance(values);
	}

	bool LookProfiles::ControlsFeatureSwitch(std::string_view feature) const
	{
		if (selected.empty() || !HasVisualRuntime(feature))
			return false;
		const auto name = std::string(feature);
		return selected.front().featureSwitches.contains(name) ||
		       std::ranges::find(selected.front().compositeFeatures, Json(name)) != selected.front().compositeFeatures.end();
	}

	Json LookProfiles::VisualFeatureOverrides() const
	{
		Json result = Json::array();
		if (!selected.empty())
			for (auto* feature : Feature::GetFeatureList()) {
				const auto name = feature->GetShortName();
				if (feature->loaded && HasVisualRuntime(name) && selected.front().featureSwitches.contains(name) && !HasVisualConflict(*feature, name) &&
					feature->IsPerformanceToggleEnabled() != selected.front().featureSwitches[name].get<bool>())
					result.push_back(name);
			}
		return result;
	}

	bool LookProfiles::IndirectLightingRestartPending() const
	{
		const auto& gi = globals::features::screenSpaceGI;
		return !selected.empty() && selected.front().baseline.contains("ScreenSpaceGI") && gi.loaded &&
		       (gi.settings.EnableGI || gi.settings.EnableExperimentalSpecularGI) && gi.IsResourceProfileRestartPending();
	}

	void LookProfiles::RecordUserEdits(const std::string& feature, const Json& before, const Json& after)
	{
		if (!ready || !loadError.empty())
			return;
		auto edits = SelectDomain(feature, Difference(after, before), SettingsDomain::Appearance);
		if (edits.empty())
			return;
		Overlay(savedSelection["csxProfiles"][ActiveId()]["manualEdits"][feature], edits);
		SceneSettingsManager::GetSingleton()->UpdateBaseSettings(feature, edits);
		LookSceneRuntime::UpdateBaseSettings(feature, edits);
	}

	Json LookProfiles::PersonalAppearance(const std::string& feature, const Json& values) const
	{
		if (!managed || !activeBase.contains(feature))
			return Json::object();
		const auto appearance = SelectDomain(feature, values, SettingsDomain::Appearance);
		auto edits = Difference(appearance, activeBase.at(feature));
		const auto profiles = savedSelection.find("csxProfiles");
		if (profiles != savedSelection.end() && profiles->is_object()) {
			const auto personal = profiles->find(ActiveId());
			if (personal != profiles->end() && personal->is_object()) {
				const auto explicitEdits = personal->find("manualEdits");
				if (explicitEdits != personal->end() && explicitEdits->is_object()) {
					const auto owned = explicitEdits->find(feature);
					if (owned != explicitEdits->end()) {
						auto current = *owned;
						RefreshOwnedValues(current, appearance);
						Overlay(edits, current);
					}
				}
			}
		}
		return edits;
	}

	void LookProfiles::Load(const Json& installedDefaults, const Json& userSettings, bool fromSavedSettings)
	{
		ready = false;
		legacySource = legacySavedSettings = nullptr;
		loadError.clear();
		savedSelection = userSettings.value("Presets", Json::object());
		if (!savedSelection.is_object())
			savedSelection = Json::object();
		managed = savedSelection.contains("csxLookSchema");
		followsModlist = false;
		auto* scenes = SceneSettingsManager::GetSingleton();
		SceneSettingsManager::BaseSettingsScope scope;
		const auto previousScenes = scenes->CaptureLookState();
		const auto previous = Capture();
		const auto restoreInterface = CaptureInterfaceRollback();
		bool interfaceTouched = false;
		const auto previousSelection = selected;
		const auto previousBase = activeBase;
		try {
			if (managed && savedSelection["csxLookSchema"] != 1)
				throw std::runtime_error("Unsupported saved CSX Look schema");
			followsModlist = !managed || savedSelection.value("followModlist", false);
			if (followsModlist && !modlistError.empty())
				throw std::runtime_error(modlistError);
			if (followsModlist && (HasModlistDefaults() || managed)) {
				const auto id = modlistDefaults.value("visualProfile", std::string{});
				SetLookSelection(savedSelection, id, true);
				managed = true;
			}
			auto defaults = installedDefaults;
			auto* overrides = SettingsOverrideManager::GetSingleton();
			overrides->ApplyGlobalOverrides(defaults);
			installed = factory;
			if (defaults.contains("Advanced"))
				Overlay(installed["Advanced"], SelectDomain("Advanced", defaults["Advanced"], SettingsDomain::Appearance));
			for (auto* feature : Feature::GetFeatureList()) {
				const auto name = feature->GetShortName();
				if (!feature->loaded || !installed.contains(name))
					continue;
				if (defaults.contains(feature->GetName()))
					Overlay(installed[name], defaults[feature->GetName()]);
				overrides->ApplyOverrides(name, installed[name]);
			}
			std::vector<LookPack> packs;
			Json interior = Json::object();
			const auto schemas = managed ? Schemas(previous) : Json::object();
			if (managed) {
				const auto ids = savedSelection.value("baselinePackIds", Json::array());
				if (!ids.is_array() || ids.size() > 1)
					throw std::runtime_error("CSX selects one Look at a time");
				for (const auto& id : ids) {
					if (!id.is_string())
						throw std::runtime_error("Invalid saved Look identifier");
					auto pack = ReadInstalledPack(id.get<std::string>(), schemas);
					if (!pack.IsCompatible())
						throw std::runtime_error(pack.id + ": " + pack.CompatibilityDetails());
					packs.push_back(std::move(pack));
				}
				const auto activeId = savedSelection.value("activePackId", std::string{});
				if (activeId != (packs.empty() ? std::string{} : packs.front().id))
					throw std::runtime_error("Interior selection must belong to the selected Look");
				if (!packs.empty())
					interior = packs.front().interior;
				if (!packs.empty())
					RemoveSceneOverrides(interior, packs.front().sceneOverrides);
				// Parse every saved entry before changing feature values or pack ownership.
				scenes->LoadLookEdits(SupportedInteriorEdits(savedSelection.value("csxInteriorEdits", Json::array())), schemas);
			}
			auto newBase = BuildBase(packs);
			if (managed) {
				auto candidate = previous;
				const auto id = packs.empty() ? std::string{} : packs.front().id;
				const auto profiles = savedSelection.value("csxProfiles", Json::object());
				if (!profiles.is_object())
					throw std::runtime_error("Invalid personal Visuals profiles");
				const auto personal = profiles.value(id, Json::object());
				const auto edits = AvailableEdits(personal, schemas);
				Json preferences = Json::object();
				if (!packs.empty()) {
					ApplyModlistSwitches(PersonalSwitches(packs.front(), personal), userSettings, candidate);
					preferences = PresetInterface(packs.front(), personal, userSettings);
				}
				for (auto* feature : Feature::GetFeatureList()) {
					const auto name = feature->GetShortName();
					if (!feature->loaded || !candidate.contains(name))
						continue;
					if (newBase.contains(name))
						candidate[name] = ReplaceAppearance(name, candidate[name], newBase[name]);
					if (const auto user = userSettings.find(feature->GetName()); user != userSettings.end() && user->is_object())
						Overlay(candidate[name], InheritLegacyVisualsFlags(name, candidate[name], *user));
				}
				candidate["Advanced"] = newBase.at("Advanced");
				if (userSettings.contains("Advanced"))
					Overlay(candidate["Advanced"], SelectDomain("Advanced", userSettings["Advanced"], SettingsDomain::Appearance));
				if (profiles.contains(id)) {
					auto appearance = Appearance(candidate);
					OverlayProfileEdits(appearance, Appearance(edits));
					for (const auto& [feature, values] : appearance.items())
						candidate[feature] = ReplaceAppearance(feature, candidate[feature], values);
					scenes->LoadLookEdits(ReplaceInteriorAppearance(scenes->SerializeLookEdits(), personal.value("interior", Json::array())), schemas);
				}
				std::string error;
				if (!packs.empty() && packs.front().baseline.contains("ScreenSpaceGI") && candidate.contains("ScreenSpaceGI") &&
					(candidate["ScreenSpaceGI"].value("EnableGI", false) || candidate["ScreenSpaceGI"].value("EnableExperimentalSpecularGI", false)))
					candidate["ScreenSpaceGI"]["ResourceProfile"] = ScreenSpaceGI::kResourceProfileFullGI;
				if (!Apply(candidate, error))
					throw std::runtime_error(error);
				if (!preferences.empty()) {
					interfaceTouched = true;
					ApplyInterface(preferences);
				}
			}
			scenes->UseLookPersistence(managed);
			scenes->SetLookLayer(interior, packs.empty() ? "" : packs.front().id);
			LookSceneRuntime::Use(packs.empty() ? nullptr : &packs.front());
			selected = std::move(packs);
			activeBase = std::move(newBase);
			scope.Finish();
			if (fromSavedSettings)
				importPendingSave = false;
		} catch (const std::exception& error) {
			loadError = error.what();
			selected = previousSelection;
			activeBase = previousBase;
			RestoreProfileState(previousScenes, selected, loadError);
			std::string rollback;
			if (!Apply(previous, rollback))
				loadError += "\n" + rollback;
			if (interfaceTouched) {
				try {
					restoreInterface();
				} catch (const std::exception& failure) {
					loadError += "\nInterface rollback failed: " + std::string(failure.what());
				}
			}
			try {
				scope.Finish();
			} catch (const std::exception& failure) {
				loadError += "\n" + std::string(failure.what());
			}
			logger::error("Saved Look could not be restored; SettingsUser is protected until another Look is selected or cleared: {}", loadError);
		}
		ready = true;
	}

	void LookProfiles::SaveSelection(Json& settings) const
	{
		if (!managed)
			return;
		auto state = savedSelection;
		if (loadError.empty()) {
			state["csxInteriorEdits"] = SceneSettingsManager::GetSingleton()->SerializeLookEdits();
			const auto id = selected.empty() ? std::string{} : selected.front().id;
			StoreSelectionEdits(state, Capture(), CaptureInterface(), state["csxInteriorEdits"]);
			SetLookSelection(state, id, followsModlist);
		}
		settings["Presets"] = std::move(state);
	}

	void LookProfiles::StageLegacySettings(const Json& source, const Json& effective)
	{
		if (!managed && loadError.empty()) {
			legacySource = source;
			legacySavedSettings = effective;
		}
	}

	bool LookProfiles::PrepareLegacySave(Json& settings, std::string& error) const
	{
		if (!ValidateSavedLookSchema(settings, error))
			return false;
		if (managed || !legacySavedSettings.is_object())
			return true;
		if (settings != legacySource) {
			error = "Legacy settings changed since loading. Reload settings before converting them.";
			return false;
		}
		settings = legacySavedSettings;
		return true;
	}

	void LookProfiles::AcceptLegacySettingsPatch(const Json& previous, const Json& saved)
	{
		if (managed || !legacySavedSettings.is_object() || legacySource != previous)
			return;
		auto next = legacySavedSettings;
		Overlay(next, Difference(saved, previous));
		legacySource = saved;
		legacySavedSettings = std::move(next);
	}

	bool LookProfiles::AcceptSavedSettings(const Json& settings, std::string& error)
	{
		if (managed)
			return true;
		try {
			auto next = settings.at("Presets");
			const auto baseline = legacySavedSettings.is_object() ? DocumentAppearance(legacySavedSettings) : activeBase;
			const auto pending = savedSelection.value("csxProfiles", Json::object()).value("", Json::object()).value("manualEdits", Json::object());
			Overlay(next["csxProfiles"][""]["manualEdits"], pending);
			const auto current = Appearance(Capture());
			Overlay(next["csxProfiles"][""]["manualEdits"], Difference(current, baseline));
			RefreshOwnedValues(next["csxProfiles"][""]["manualEdits"], current);
			SceneSettingsManager::GetSingleton()->UseLookPersistence(true);
			savedSelection = std::move(next);
			managed = true;
			legacySource = legacySavedSettings = nullptr;
			return true;
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}

	bool LookProfiles::PrepareSave(Json& settings, std::string& error, Feature* onlyFeature) const
	{
		if (!ValidateSavedLookSchema(settings, error))
			return false;
		if (!loadError.empty()) {
			error = "The saved Look is unavailable. Select or clear it before saving: " + loadError;
			return false;
		}
		if (!managed) {
			auto state = settings.value("Presets", Json::object());
			if (!state.is_object() || !state.value("activePackId", std::string{}).empty()) {
				error = "The saved profile changed. Reload settings before converting them.";
				return false;
			}
			auto* scenes = SceneSettingsManager::GetSingleton();
			auto interior = scenes->ReadSavedLookEdits();
			const auto currentInterior = scenes->SerializeLookEdits();
			for (auto* feature : Feature::GetFeatureList())
				if (feature->loaded && (!onlyFeature || FeatureSettingsScope::IncludesAppearance(onlyFeature->GetName(), feature->GetName())))
					CopyFeatureInteriorEdits(interior, currentInterior, feature->GetShortName());
			const auto schemas = Schemas();
			interior = SupportedInteriorEdits(std::move(interior));
			for (const auto& entry : interior) {
				const auto name = entry.at("feature").get<std::string>();
				const auto key = entry.at("setting").get<std::string>();
				if (name.empty() || key.empty() || (schemas.contains(name) && !schemas[name].empty() && !ValidatePatch(Json{ { key, entry.at("value") } }, schemas[name], error, "/" + name)))
					throw std::runtime_error("Invalid legacy interior settings: " + error);
			}
			SetLookSelection(state, "", followsModlist);
			state["csxInteriorEdits"] = interior;
			const auto appearance = DocumentAppearance(settings);
			StoreProfileEdits(state, "", appearance, activeBase, interior);
			const auto baseline = legacySavedSettings.is_object() ? DocumentAppearance(legacySavedSettings) : activeBase;
			Overlay(state["csxProfiles"][""]["manualEdits"], Difference(appearance, baseline));
			const auto pending = savedSelection.value("csxProfiles", Json::object()).value("", Json::object()).value("manualEdits", Json::object());
			for (const auto& [name, edits] : pending.items())
				if (!onlyFeature || FeatureSettingsScope::IncludesAppearance(onlyFeature->GetShortName(), name))
					Overlay(state["csxProfiles"][""]["manualEdits"][name], edits);
			RefreshOwnedValues(state["csxProfiles"][""]["manualEdits"], appearance);
			settings["Presets"] = std::move(state);
			PreparePersonalSettings(settings, nullptr);
			return true;
		}
		const auto previousState = settings.value("Presets", Json::object());
		const auto activeIds = selected.empty() ? Json::array() : Json::array({ ActiveId() });
		const auto previousIds = previousState.value("baselinePackIds", Json::array());
		const auto previousId = previousState.value("activePackId", Json(""));
		if (onlyFeature && previousState.contains("csxLookSchema") &&
			(!previousIds.is_array() || previousIds.size() > 1 || !previousId.is_string() ||
				(previousState.contains("followModlist") && !previousState["followModlist"].is_boolean()) ||
				(!previousIds.empty() && !previousIds.front().is_string()) ||
				previousId != (previousIds.empty() ? Json("") : previousIds.front()))) {
			error = "The saved Visuals selection is inconsistent. Reload compatible settings before saving a feature.";
			return false;
		}
		if (onlyFeature && (!previousState.contains("csxLookSchema") || previousIds != activeIds || previousId != ActiveId() ||
							   previousState.value("followModlist", false) != followsModlist)) {
			if (!followsModlist || (previousState.contains("csxLookSchema") && !previousState.value("followModlist", false))) {
				error = "Save CSX settings first to keep the selected Visuals profile.";
				return false;
			}
			// Inherited selection is already applied; persist its identity without other pending edits.
			SetLookSelection(settings["Presets"], ActiveId(), true);
		}
		PreparePersonalSettings(settings, onlyFeature);
		if (!onlyFeature)
			SaveSelection(settings);
		else {
			Json current;
			SaveSelection(current);
			CopyFeatureProfileState(settings, current, onlyFeature->GetShortName(), onlyFeature->GetName());
		}
		return true;
	}

	void LookProfiles::PreparePersonalSettings(Json& settings, Feature* onlyFeature) const
	{
		auto inheritedInterface = interfaceBaseline;
		if (!selected.empty())
			Overlay(inheritedInterface, selected.front().interfaceSettings);
		ModlistSettings::RemoveInherited(settings, inheritedInterface, onlyFeature ? onlyFeature->GetName() : std::string{});
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			const auto key = feature->GetName();
			if ((!onlyFeature || FeatureSettingsScope::IncludesAppearance(onlyFeature->GetName(), key)) && feature->loaded && activeBase.contains(name) && settings.contains(key) && !HasVisualConflict(*feature, name))
				settings[key] = PersonalSettings(name, settings[key], activeBase[name]);
		}
		if (!onlyFeature && settings.contains("Advanced") && activeBase.contains("Advanced"))
			settings["Advanced"] = PersonalSettings("Advanced", settings["Advanced"], activeBase["Advanced"]);
	}

	bool LookProfiles::Apply(const Json& candidate, std::string& error)
	{
		optionalSettingsWarning.clear();
		const auto before = Capture();
		std::vector<Feature*> touched;
		try {
			for (auto* feature : Feature::GetFeatureList()) {
				const auto name = feature->GetShortName();
				if (!feature->loaded || !HasVisualRuntime(name) || !candidate.contains(name) || (before.contains(name) && before[name] == candidate[name]) || HasVisualConflict(*feature, name))
					continue;
				touched.push_back(feature);
				auto settings = candidate[name];
				if (!TryLookFeatureSettings(name, [&] { ApplyFeatureAppearance(feature, settings); }, [&](const auto& warning) {
					optionalSettingsWarning = warning;
					logger::warn("{}", warning); })) {
					Json actual;
					feature->SaveBaseSettings(actual);
					if (actual != before.at(name)) {
						auto old = before.at(name);
						TryLookFeatureSettings(name, [&] { ApplyFeatureAppearance(feature, old); }, [&](const auto& warning) {
							optionalSettingsWarning += "\nNR rollback: " + warning;
							logger::warn("NR rollback: {}", warning); });
					}
				}
				WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(name);
				PerformanceTuningRenderer::NotifyFeatureSettingsChanged(feature);
			}
			if (candidate.contains("Advanced"))
				ApplyCoreAppearance(candidate["Advanced"]);
			WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
			return true;
		} catch (const std::exception& failure) {
			error = failure.what();
			for (auto it = touched.rbegin(); it != touched.rend(); ++it) {
				auto* feature = *it;
				try {
					auto old = before.at(feature->GetShortName());
					ApplyFeatureAppearance(feature, old);
					WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(feature->GetShortName());
					PerformanceTuningRenderer::NotifyFeatureSettingsChanged(feature);
				} catch (const std::exception& rollback) {
					error += "\nRollback failed for " + feature->GetShortName() + ": " + rollback.what();
				}
			}
			ApplyCoreAppearance(before.at("Advanced"));
			WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
			return false;
		}
	}

	const char* LookProfiles::MutationBlockReason() const
	{
		if (!ready)
			return "Look profiles are not ready.";
		if (!PresetCompatibility::GetPublished().ShouldApply())
			return "The existing SettingsUser.json was rejected; resolve it before changing profiles.";
		if (globals::features::adaptiveBrightness.locationOverrideEditProfile)
			return "Apply or cancel your place edits before changing or exporting profiles.";
		return MenuUI::GetGlobalSettingsActionBlockReason(MenuUI::GlobalSettingsAction::Load);
	}

	bool LookProfiles::Change(const std::vector<LookPack>& packs, bool resetEdits, std::string& error)
	{
		if (const auto* reason = MutationBlockReason()) {
			error = reason;
			return false;
		}
		if (!globals::menu->PrepareSettingsMutation()) {
			error = "Could not preserve the saved-settings baseline.";
			return false;
		}
		auto nextSelection = packs;
		SceneSettingsManager::BaseSettingsScope scope;
		const auto current = Capture();
		const auto currentInterface = CaptureInterface();
		const auto restoreInterface = CaptureInterfaceRollback();
		bool interfaceTouched = false;
		const auto previousToggleHistory = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
		const auto previousSelection = selected;
		const auto previousBase = activeBase;
		const auto previousSavedSelection = savedSelection;
		const bool previouslyManaged = managed;
		auto* scenes = SceneSettingsManager::GetSingleton();
		const auto previousScenes = scenes->CaptureLookState();
		try {
			auto nextState = savedSelection;
			auto& profiles = nextState["csxProfiles"];
			if (!profiles.is_object())
				profiles = Json::object();
			const auto newId = packs.empty() ? std::string{} : packs.front().id;
			if (loadError.empty())
				StoreSelectionEdits(nextState, current, currentInterface, scenes->SerializeLookEdits());
			if (resetEdits)
				profiles.erase(newId);
			const auto personal = profiles.value(newId, Json::object());
			const auto schemas = Schemas(current);
			const auto edits = AvailableEdits(personal, schemas);
			const auto requestedSwitches = packs.empty() ? Json::object() : PersonalSwitches(packs.front(), personal);
			const auto preferences = packs.empty() ? Json::object() : PresetInterface(packs.front(), personal);
			std::vector<Feature*> switches;
			if (!packs.empty()) {
				for (const auto& [name, enabled] : requestedSwitches.items()) {
					if (!HasVisualRuntime(name) || name == "NeuralRendering")
						continue;
					Feature* target = nullptr;
					for (auto* feature : Feature::GetFeatureList())
						if (feature->GetShortName() == name) {
							target = feature;
							break;
						}
					if (target && HasVisualConflict(*target, name))
						continue;
					if (!target || !target->loaded)
						throw std::runtime_error("Visuals feature switch is unavailable: " + name);
					if (target->IsPerformanceToggleEnabled() != enabled.get<bool>()) {
						if (!target->SupportsPerformanceProfileToggle())
							throw std::runtime_error("Visuals feature switch is unavailable: " + name);
						if (const auto* reason = PerformanceTuningRenderer::GetFeatureControlBlockReason(target))
							throw std::runtime_error(name + ": " + reason);
						switches.push_back(target);
					}
				}
			}
			auto base = BuildBase(packs);
			auto look = packs.empty() ? base : packs.front().baseline;
			OverlayProfileEdits(look, Appearance(edits));
			if (!switches.empty() && !PerformanceTuningRenderer::ApplyFeatureSettingsTransaction(switches, [&] {
					for (auto* feature : switches) {
						if (!PerformanceTuningRenderer::SetFeatureEnabled(feature, requestedSwitches.at(feature->GetShortName()).get<bool>())) {
							error = feature->GetShortName() + ": ";
							if (const auto* reason = PerformanceTuningRenderer::GetFeatureToggleFailureReason(feature))
								error += reason;
							else
								error += "visual feature switch could not be applied";
							return false;
						}
					}
					return true;
				}))
				throw std::runtime_error(error);
			auto candidate = switches.empty() ? current : Capture();
			for (const auto& [feature, appearance] : look.items()) {
				if (!candidate.contains(feature))
					continue;
				auto merged = SelectDomain(feature, candidate[feature], SettingsDomain::Appearance);
				Overlay(merged, appearance);
				candidate[feature] = ReplaceAppearance(feature, candidate[feature], merged);
			}
			if (candidate.contains("NeuralRendering") && requestedSwitches.contains("NeuralRendering"))
				candidate["NeuralRendering"]["rendering"]["neuralRenderingEnabled"] = requestedSwitches.at("NeuralRendering");
			if (!packs.empty() && packs.front().baseline.contains("ScreenSpaceGI") && candidate.contains("ScreenSpaceGI")) {
				const auto& authored = candidate.at("ScreenSpaceGI");
				if (authored.value("EnableGI", false) || authored.value("EnableExperimentalSpecularGI", false))
					candidate["ScreenSpaceGI"]["ResourceProfile"] = ScreenSpaceGI::kResourceProfileFullGI;
			}
			if (!Apply(candidate, error))
				throw std::runtime_error(error);
			if (!preferences.empty()) {
				interfaceTouched = true;
				ApplyInterface(preferences);
			}
			scenes->LoadLookEdits(ReplaceInteriorAppearance(scenes->SerializeLookEdits(), personal.value("interior", Json::array())), schemas);
			scenes->UseLookPersistence(true);
			Json interior = Json::object();
			for (const auto& pack : packs) Overlay(interior, pack.interior);
			if (!packs.empty())
				RemoveSceneOverrides(interior, packs.front().sceneOverrides);
			scenes->SetLookLayer(interior, packs.empty() ? "" : packs.back().id);
			LookSceneRuntime::Use(packs.empty() ? nullptr : &packs.front());
			savedSelection = std::move(nextState);
			selected = std::move(nextSelection);
			managed = true;
			activeBase = std::move(base);
			scope.Finish();
			loadError.clear();
			followsModlist = false;
			globals::menu->RequestSettingsDirtyCheck();
			return true;
		} catch (const std::exception& failure) {
			error = failure.what();
			selected = previousSelection;
			activeBase = previousBase;
			savedSelection = previousSavedSelection;
			managed = previouslyManaged;
			PerformanceTuningRenderer::RestoreFeatureToggleHistory(previousToggleHistory);
			const auto originalError = error;
			RestoreProfileState(previousScenes, selected, error);
			if (error != originalError) {
				loadError = error;
				managed = true;
			}
			std::string rollback;
			if (!Apply(current, rollback)) {
				error += "\n" + rollback;
				loadError = error;
				managed = true;
			}
			if (interfaceTouched) {
				try {
					restoreInterface();
				} catch (const std::exception& failure) {
					error += "\nInterface rollback failed: " + std::string(failure.what());
					loadError = error;
				}
			}
			try {
				scope.Finish();
			} catch (const std::exception& failure) {
				error += "\n" + std::string(failure.what());
				loadError = error;
				managed = true;
			}
			return false;
		}
	}

	bool LookProfiles::Select(const std::string& id, std::string& error, bool resetEdits)
	{
		try {
			auto pack = ReadInstalledPack(id, Schemas());
			if (!pack.IsCompatible()) {
				error = pack.CompatibilityDetails();
				return false;
			}
			return Change({ pack }, resetEdits, error);
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}

	bool LookProfiles::Clear(std::string& error)
	{
		try {
			return Change({}, false, error);
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}

	void LookProfiles::OnDefaultsRestored()
	{
		followsModlist = false;
		auto base = BuildBase({});
		auto* scenes = SceneSettingsManager::GetSingleton();
		const auto previous = scenes->CaptureLookState();
		SceneSettingsManager::BaseSettingsScope scope;
		try {
			scenes->SetLookLayer(Json::object(), "");
			scenes->LoadLookEdits(Json::array(), Schemas());
			LookSceneRuntime::Use(nullptr);
			scope.Finish();
		} catch (const std::exception& failure) {
			std::string error = failure.what();
			RestoreProfileState(previous, selected, error);
			throw std::runtime_error(error);
		}
		selected.clear();
		loadError.clear();
		activeBase = std::move(base);
	}

	std::string LookProfiles::ActiveName() const
	{
		if (selected.empty())
			return "Installed settings";
		return selected.back().manifest.value("name", selected.back().id);
	}

	Json LookProfiles::Inspect()
	{
		Json result = { { "active", ActiveName() }, { "managed", managed }, { "loadError", loadError }, { "packs", Json::array() } };
		result["modlistDefaults"] = HasModlistDefaults();
		result["modlistError"] = modlistError;
		result["followsModlist"] = followsModlist;
		result["importPendingSave"] = importPendingSave;
		result["optionalSettingsWarning"] = optionalSettingsWarning;
		result["defaultExportFolder"] = Util::PathToUtf8(ExportPath());
		result["visualFeatureOverrides"] = VisualFeatureOverrides();
		result["indirectLightingRestartPending"] = IndirectLightingRestartPending();
		try {
			const auto schemas = Schemas();
			const auto root = RootPath();
			result["supportedLayers"] = { "Baseline", "InteriorOnly", "TimeOfDay", "Weather", "Locations" };
			result["sceneError"] = LookSceneRuntime::Error();
			result["postProcessingAvailable"] = IsLookFeatureAvailable("PostProcessing", schemas);
			result["appearanceFeatures"] = Json::array();
			const auto availableAppearance = Appearance(schemas);
			for (const auto& [name, values] : availableAppearance.items()) {
				(void)values;
				result["appearanceFeatures"].push_back(name);
			}
			if (!std::filesystem::exists(root))
				return result;
			std::vector<std::string> ids;
			for (const auto& entry : std::filesystem::directory_iterator(root)) {
				if (entry.is_directory() && IsPackId(Util::PathToUtf8(entry.path().filename())))
					ids.push_back(Util::PathToUtf8(entry.path().filename()));
				if (ids.size() > 1024)
					throw std::runtime_error("Too many Look folders; limit the presets directory to 1024 packs");
			}
			std::sort(ids.begin(), ids.end());
			for (const auto& id : ids) {
				const auto pack = ReadInstalledPack(id, schemas);
				const auto name = pack.manifest.contains("name") && pack.manifest["name"].is_string() ? pack.manifest["name"].get<std::string>() : id;
				result["packs"].push_back({ { "id", id }, { "name", name }, { "manifest", pack.manifest },
					{ "compatible", pack.IsCompatible() }, { "status", pack.CompatibilityStatus() }, { "summary", pack.CompatibilitySummary() },
					{ "errors", pack.errors }, { "unavailable", pack.unavailable }, { "notices", pack.notices } });
			}
		} catch (const std::exception& error) {
			result["discoveryError"] = error.what();
		}
		return result;
	}

	bool LookProfiles::Export(const std::string& id, std::string& error, const std::filesystem::path& folder)
	{
		return ExportPack(id, error, folder, Json::object());
	}

	LookPack LookProfiles::ReadSavedSettings(const Json& document, const std::filesystem::path& source) const
	{
		std::string error;
		if (!ValidateSavedLookSchema(document, error))
			throw std::runtime_error(error);
		const auto state = document.find("Presets");
		if (state == document.end() || !state->contains("csxLookSchema")) {
			LookPack pack;
			pack.baseline = DocumentAppearance(document);
			pack.hasOptionalSettings = document.contains("Neural Rendering");
			return pack;
		}
		const auto id = state->value("activePackId", std::string{});
		if (id.empty() || state->value("baselinePackIds", Json::array()) != Json::array({ id }))
			throw std::runtime_error("Saved settings need their authored Visuals baseline. Use Export mod folder to share complete settings.");
		const auto schemas = Schemas();
		auto pack = ReadLookPack(source.parent_path() / "Presets", id, schemas, CaptureInterface());
		if (!pack.IsCompatible())
			throw std::runtime_error("Saved settings need the matching Presets folder beside the JSON. Use Export mod folder to share complete settings.\n" + pack.CompatibilityDetails());
		const auto personal = state->value("csxProfiles", Json::object()).value(id, Json::object());
		auto edits = DocumentAppearance(document);
		// Legacy arrays omitted activation flags that still belong to the saved source.
		for (auto& [feature, values] : edits.items()) {
			if (!ValidatePatch(values, schemas.at(feature), error, "/" + feature))
				throw std::runtime_error(error);
			values = InheritLegacyVisualsFlags(feature, pack.baseline.value(feature, Json::object()), values);
		}
		const auto personalEdits = AvailableEdits(personal, schemas);
		for (const auto& [feature, values] : personalEdits.items()) {
			auto inherited = pack.baseline.value(feature, Json::object());
			Overlay(inherited, edits.value(feature, Json::object()));
			Overlay(edits[feature], InheritLegacyVisualsFlags(feature, inherited, values));
		}
		Overlay(pack.baseline, edits);
		Overlay(pack.sceneOverrides, edits);
		pack.featureSwitches = PersonalSwitches(pack, personal);
		auto interior = state->value("csxInteriorEdits", Json::array());
		if (personal.contains("interior"))
			interior = ReplaceInteriorAppearance(interior, personal.at("interior"));
		for (const auto& entry : InteriorEditsForDomain(interior, true)) {
			if (entry.value("paused", false))
				continue;
			const auto name = entry.at("feature").get<std::string>();
			if (!HasVisualRuntime(name))
				continue;
			if (!schemas.contains(name))
				throw std::runtime_error("Saved interior feature is unavailable: " + name);
			const Json patch{ { entry.at("setting").get<std::string>(), entry.at("value") } };
			if (!ValidatePatch(patch, schemas.at(name), error, "/" + name))
				throw std::runtime_error(error);
			Overlay(pack.interior[name], patch);
		}
		// A reconstructed snapshot must be installed as a new pack, even beside its source.
		pack.id.clear();
		return pack;
	}

	bool LookProfiles::ExportPack(const std::string& id, std::string& error, const std::filesystem::path& folder, const Json& preferences)
	{
		if (const auto* reason = MutationBlockReason()) {
			error = reason;
			return false;
		}
		if (!loadError.empty()) {
			error = loadError;
			return false;
		}
		try {
			LookPack pack;
			if (!selected.empty())
				pack = selected.front();
			pack.id = id;
			pack.interfaceSettings = preferences;
			if (pack.manifest.empty())
				pack.manifest = { { "version", "1.0.0" }, { "description", "CSX appearance preset" } };
			const auto captured = Capture();
			const auto schemas = Schemas(captured);
			auto baseline = Appearance(captured);
			for (const auto& [feature, values] : captured.items()) {
				auto personal = PersonalAppearance(feature, values);
				if (!personal.empty())
					Overlay(pack.sceneOverrides[feature], personal);
			}
			auto switches = Json::object();
			auto savedEdits = Json::object();
			if (const auto profiles = savedSelection.find("csxProfiles"); profiles != savedSelection.end() && profiles->contains(ActiveId())) {
				const auto& personal = profiles->at(ActiveId());
				if (!selected.empty())
					pack.featureSwitches = PersonalSwitches(pack, personal);
				savedEdits = AvailableEdits(personal, schemas);
			}
			pack.compositeFeatures = Json::array();
			for (auto* feature : Feature::GetFeatureList()) {
				const auto name = feature->GetShortName();
				if (!HasVisualFeatureSwitch(name) || !HasVisualRuntime(name))
					continue;
				if (HasVisualConflict(*feature, name)) {
					if (pack.featureSwitches.contains(name))
						switches[name] = pack.featureSwitches.at(name);
					if (pack.baseline.contains(name))
						baseline[name] = pack.baseline.at(name);
					// Dormant personal edits still take precedence over weather and interior layers.
					if (const auto edit = savedEdits.find(name); edit != savedEdits.end()) {
						const auto values = InheritLegacyVisualsFlags(name, baseline[name], *edit);
						Overlay(baseline[name], values);
						Overlay(pack.sceneOverrides[name], values);
					}
				} else if (feature->loaded)
					switches[name] = feature->IsPerformanceToggleEnabled();
			}
			pack.featureSwitches = std::move(switches);
			pack.baseline = std::move(baseline);
			for (const auto* name : { "ExtendedMaterials", "VolumetricLighting", "LightLimitFix" })
				if (pack.baseline.contains(name))
					pack.compositeFeatures.push_back(name);
			pack.interior = Appearance(SceneSettingsManager::GetSingleton()->ExportLookLayer());
			return WriteLookPack(folder.empty() ? RootPath() : folder, pack, schemas, error, CaptureInterface());
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}

	bool LookProfiles::InstallAndSelect(LookPack pack, const std::string& id, std::string& error)
	{
		if (!IsPackId(id)) {
			error = "Use a valid visual profile name.";
			return false;
		}
		const auto root = RootPath();
		const auto destination = root / Util::PathFromUtf8(id);
		const auto applyImport = [&] {
			auto supplied = ReadInstalledPack(id, Schemas());
			if (!supplied.IsCompatible()) {
				error = supplied.CompatibilityDetails();
				return false;
			}
			supplied.interfaceSettings = pack.interfaceSettings;
			if (!Change({ supplied }, true, error))
				return false;
			importPendingSave = true;
			return true;
		};
		if (pack.id == id && !pack.sourceRoot.empty() && std::filesystem::exists(destination) && std::filesystem::equivalent(pack.sourceRoot, destination)) {
			if (ReadInstalledPack(id, Schemas()).interfaceSettings != pack.interfaceSettings) {
				error = "Choose a new profile name to change the imported domains.";
				return false;
			}
			return applyImport();
		}
		pack.id = id;
		if (!WriteLookPack(root, pack, Schemas(), error, CaptureInterface()))
			return false;
		if (applyImport())
			return true;
		// Only a newly created pack belongs to this failed transaction.
		if (Util::IsPathWithinDirectory(root, destination)) {
			std::error_code cleanup;
			std::filesystem::remove_all(destination, cleanup);
			if (cleanup)
				error += "\nCould not remove unapplied profile: " + cleanup.message();
		} else {
			error += "\nUnapplied profile no longer resolves inside the profile library.";
		}
		return false;
	}

	bool LookProfiles::Import(const std::filesystem::path& source, const std::string& id, std::string& error)
	{
		if (const auto* reason = MutationBlockReason()) {
			error = reason;
			return false;
		}
		try {
			LookPack pack;
			if (std::filesystem::is_directory(source)) {
				pack = ReadLookPack(source.parent_path(), Util::PathToUtf8(source.filename()), Schemas(), CaptureInterface());
			} else {
				const auto folder = source.parent_path();
				if (source.filename() == "preset.json" || source.stem() == folder.filename()) {
					pack = ReadLookPack(folder.parent_path(), Util::PathToUtf8(folder.filename()), Schemas(), CaptureInterface());
				} else {
					Json converted;
					SceneSettingsManager::BaseSettingsScope scope;
					if (!selected.empty())
						pack = selected.front();
					pack.id.clear();
					pack.interfaceSettings = Json::object();
					pack.featureSwitches = Json::object();
					pack.compositeFeatures = Json::array();
					pack.baseline = Appearance(Capture());
					pack.interior = SceneSettingsManager::GetSingleton()->ExportLookLayer();
					if (!globals::features::adaptiveBrightness.ReadLegacyVisuals(source, converted, error))
						return false;
					pack.baseline["AdaptiveBrightness"] = SelectDomain("AdaptiveBrightness", converted, SettingsDomain::Appearance);
					pack.manifest["description"] = "Imported Visuals profile";
					scope.Finish();
				}
			}
			if (!pack.IsCompatible()) {
				error = pack.CompatibilityDetails();
				return false;
			}
			return InstallAndSelect(std::move(pack), id, error);
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}

	bool LookProfiles::Restore(std::string& error, const std::string& id)
	{
		const bool retainModlist = followsModlist && (id.empty() || id == ActiveId());
		try {
			const bool restored = id.empty() ? Change(selected, true, error) : Select(id, error, true);
			if (restored)
				followsModlist = retainModlist;
			return restored;
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}
}
