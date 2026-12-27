
namespace
{
	void Check(bool a_value, const char* a_message)
	{
		if (!a_value) {
			std::cerr << a_message << '\n';
			std::exit(1);
		}
	}

	json Read(const std::filesystem::path& a_path)
	{
		std::ifstream input(a_path);
		json value;
		input >> value;
		return value;
	}

	void Write(const std::filesystem::path& a_path, const json& a_value)
	{
		std::filesystem::create_directories(a_path.parent_path());
		std::ofstream output(a_path);
		output << a_value.dump();
		Check(output.good(), "Fixture write failed");
	}

	json Legacy()
	{
		json saved = AdaptiveBalanceDepthOfField::Settings{};
		saved["enabled"] = false;
		saved["fixUnderwaterFogDofBlur"] = true;
		saved["sceneDof"]["locked"] = true;
		saved["sceneDof"]["values"]["autoFocus"] = true;
		saved["sceneDof"]["values"]["autoFocusSettings"]["farBlur"] = 0.8f;
		saved["sceneDof"]["values"]["strength"] = 0.4f;
		saved["sceneDof"]["baseline"]["distance"] = 144.0f;
		saved["underwaterDof"]["values"]["strength"] = 0.2f;
		saved["underwaterDof"]["baseline"]["blurRadius"] = 7;
		return saved;
	}
}

int main(int argc, char** argv)
{
	Check(argc == 3, "Expected test name and scratch directory");
	const std::string test = argv[1];
	Fixture::root = argv[2];
	const auto providers = Util::PathHelpers::GetOverridesPath();
	const auto users = Util::PathHelpers::GetUserOverridesPath();
	std::filesystem::create_directories(users);
	auto& manager = *SettingsOverrideManager::GetSingleton();
	const std::string adaptive = "AdaptiveBrightness";
	if (test == "legacy-visuals-profiles") {
		const json legacy = {
			{ "enabled", false }, { "globalLightingEnabled", true }, { "lighting", { { "skyBrightness", 1.6 } } },
			{ "bloomEnhancement", { { "Enabled", true }, { "SelectedPreset", 1 }, { "Fantasy", { { "EnhancementIntensity", 2.5 } } } } },
			{ "profiles", json::array({ json{ { "pointLightMult", 1.7 }, { "bloomOverride", false } } }) },
			{ "locationOverrides", json::array({ json{ { "key", "Skyrim.esm|000123" }, { "profile", { { "pointLightMult", 1.8 } } } } }) }
		};
		for (const auto* name : { "Visuals", "Adaptive Balance", "Adaptive Brightness", "AdaptiveBalance", "AdaptiveBrightness" }) {
			json layer{ { name, legacy }, { "Menu", { { "ToggleKey", 42 } } } };
			std::string error;
			Check(SettingsMigrations::PrepareUserSettingsLayer(layer, error), "Legacy visual settings root did not migrate");
			const auto converted = LegacyVisualsFixture::AdaptiveBrightness::MigrateProfileSettings(layer.at("Visuals"));
			Check(converted.at("enabled") == false && converted.at("globalProfile").at("skyBrightnessMult") == 1.6, "Native migration lost the master switch or global lighting");
			Check(converted.at("profiles").size() == 5 && converted["profiles"][0]["linearPointLightMult"] == 1.7, "Legacy time/location profile lighting was lost");
			Check(converted["profiles"][0]["bloom"]["EnhancementIntensity"] == 2.5, "Legacy selected bloom appearance was lost");
			Check(converted["locationOverrides"][0]["profile"]["linearPointLightMult"] == 1.8, "Legacy saved-place lighting was lost");
			Check(layer["Menu"]["ToggleKey"] == 42 && !converted.contains("bloomEnhancement"), "Migration changed UI or retained obsolete bloom fields");
		}
	} else if (test == "user-layer-conversion") {
		const json editor = { { "enabled", false }, { "unknown", nullptr } };
		const json upscaling = { { "upscaleMethod", 2 }, { "qualityMode", 1 } };
		const json extension = { false, 0, nullptr };
		json layer = { { "CS Editor", editor }, { "CS Utility", Legacy() },
			{ "Upscaling", upscaling }, { "Unknown extension", extension } };
		std::string error = "stale error";
		Check(SettingsMigrations::PrepareUserSettingsLayer(layer, error) && error.empty(), "Supported user conversions failed");
		Check(!layer.contains("CS Editor") && layer.at("CSX Editor") == editor, "Editor conversion lost saved values");
		Check(!layer.contains("CS Utility") && layer.at("Visuals").at("depthOfField") == Legacy(), "User conversion lost legacy visual settings");
		Check(layer.at("Upscaling") == upscaling && layer.at("Unknown extension") == extension, "User conversion changed unrelated choices");
		const auto converted = layer;
		Check(SettingsMigrations::PrepareUserSettingsLayer(layer, error) && layer == converted, "User conversion is not idempotent");
		for (const auto& invalid : { json(nullptr), json(false), json::array() }) {
			layer = invalid;
			Check(!SettingsMigrations::PrepareUserSettingsLayer(layer, error) && !error.empty() && layer == invalid,
				"Rejected source changed during user conversion");
		}
	} else if (test == "automatic-default-eligibility") {
		Check(manager.DiscoverOverrides() == 0 && !manager.HasDiscoveryFailed(), "Empty discovery must allow fresh hardware defaults");
		for (const auto& source : { json::object(), json(42), json{ { "value", 7 } },
				 json{ { "value", 7 }, { "_metadata", { { "enabled", false } } } } }) {
			Write(providers / "author_UnavailableFeature.json", source);
			manager.DiscoverOverrides();
			json settings = json::object();
			Check(manager.ApplyOverrides("OtherFeature", settings) == 0 && !manager.HasDiscoveryFailed(),
				"Unapplied files alone must not block automatic defaults as a discovery failure");
		}
		std::filesystem::remove(providers / "author_UnavailableFeature.json");
		Check(manager.DiscoverOverrides() == 0 && !manager.HasDiscoveryFailed(), "Removing the last source restores the empty snapshot");
		const auto retained = Fixture::root / "retained-overrides";
		std::filesystem::rename(providers, retained);
		Write(providers, json::object());
		Check(manager.DiscoverOverrides() == 0 && manager.HasDiscoveryFailed(), "Failed discovery cannot reuse an empty snapshot as clean-install evidence");
		manager.SetEnabled(false);
		Check(!manager.HasDiscoveryFailed(), "Explicitly disabling overrides removes their load blocker");
		manager.SetEnabled(true);
		std::filesystem::remove(providers);
		std::filesystem::rename(retained, providers);
		Check(manager.DiscoverOverrides() == 0 && !manager.HasDiscoveryFailed(), "Successful rediscovery restores clean-install eligibility");
	} else if (test == "wetterness-overrides") {
		const json legacy = { { "EnableWetnessEffects", false }, { "WetnessFadeRange", 5500.0 }, { "EnableProceduralPuddleNoise", false } };
		const json current = { { "EnableWetterness", 1u }, { "WetternessFadeRange", 9000.0 }, { "PuddleMaskMode", 1u } };
		const json expected = { { "EnableWetterness", 0u }, { "WetternessFadeRange", 5500.0 }, { "PuddleMaskMode", 0u } };
		Write(providers / "author_Global.json", { { "Wetterness", legacy } });
		Write(providers / "author_Wetterness.json", legacy);
		Write(users / "Wetterness.user.json", { { "EnableWetnessEffects", 1 }, { "WetnessDistanceFadeRange", 9000.0 }, { "EnableProceduralPuddleNoise", true } });
		Check(manager.DiscoverOverrides() == 2, "Wetterness override discovery failed");
		json root = { { "Wetterness", current } };
		Check(manager.ApplyGlobalOverrides(root) == 1 && root["Wetterness"] == expected, "Global aliases lost to inherited defaults");
		auto feature = current;
		Check(manager.ApplyOverrides("Wetterness", feature) == 1 && feature == expected, "Feature aliases lost to inherited defaults");
		Check(manager.LoadUserOverride("Wetterness", feature) && feature == current, "Personal Wetterness overrides lost to provider values");
		Check(Read(providers / "author_Wetterness.json") == legacy, "Wetterness migration rewrote the provider");
	} else if (test == "override-order") {
		Write(providers / "zeta_TestFeature.json", { { "value", 9 } });
		Write(providers / "alpha_TestFeature.json", { { "value", 1 } });
		Write(providers / "zeta_Global.json", { { "value", 8 } });
		Write(providers / "alpha_Global.json", { { "value", 2 } });
		Write(providers / "zeta_OSUtility.json", { { "vlIntensity", 5 } });
		Write(providers / "alpha_CSUtility.json", { { "vlIntensity", 2 } });
		Write(providers / "middle_AdaptiveBrightness.json", { { "godrayFinalBrightness", 3 } });
		Write(providers / "zzdisabled_TestFeature.json", { { "value", 20 }, { "_metadata", { { "enabled", false } } } });
		Check(manager.DiscoverOverrides() == 8, "Ordered discovery lost a provider");
		json target = json::object();
		Check(manager.ApplyGlobalOverrides(target) == 2 && target["value"] == 8, "Global filename precedence changed");
		Check(manager.ApplyOverrides("TestFeature", target) == 2 && target["value"] == 9, "Feature indices or disabled-provider filtering changed");
		json routed = json::object();
		Check(manager.ApplyOverrides(adaptive, routed) == 3 && routed["godrayFinalBrightness"] == 5, "Routed and native sources lost shared filename ordering");
		const auto hash = manager.GetCombinedOverrideHash("TestFeature");
		manager.RefreshOverrides();
		Check(manager.GetCombinedOverrideHash("TestFeature") == hash, "Unchanged discovery changed provider identity");
		Check(manager.SaveUserOverride("TestFeature", { { "value", 7 } }, target), "Personal override did not save");
		Write(providers / "alpha_TestFeature.json", { { "value", 10 } });
		manager.RefreshOverrides();
		Check(manager.GetCombinedOverrideHash("TestFeature") != hash, "Provider edit did not change tracking identity");
		manager.CleanupStaleUserOverrides();
		Check(manager.LoadUserOverride("TestFeature", target) && target["value"] == 7, "New provider ordering discarded personal choices");
	} else if (test == "override-discovery-boundaries" || test == "override-initial-overflow") {
		Write(providers / "zeta_TestFeature.json", { { "value", 7 } });
		// The User subdirectory counts toward the enumeration bound.
		for (size_t index = 0; index < 998; ++index)
			Write(providers / (std::to_string(index) + ".txt"), json::object());
		if (test == "override-initial-overflow") {
			Write(providers / "overflow.txt", json::object());
			Check(manager.DiscoverOverrides() == 0 && !manager.HasFeatureOverrides("TestFeature"), "Initial overflow published a partial provider list");
			Check(manager.HasDiscoveryFailed(), "Initial overflow cannot queue automatic defaults");
			std::filesystem::remove(providers / "overflow.txt");
		}
		Check(manager.DiscoverOverrides() == 1, "Exactly 1000 entries must be accepted");
		const auto hash = manager.GetCombinedOverrideHash("TestFeature");
		Write(providers / "zeta_TestFeature.json", { { "value", 9 } });
		Write(providers / "overflow.txt", json::object());
		manager.RefreshOverrides();
		json target = json::object();
		Check(manager.ApplyOverrides("TestFeature", target) == 1 && target["value"] == 7, "Overflow changed or disabled the valid provider snapshot");
		Check(manager.GetCombinedOverrideHash("TestFeature") == hash, "Overflow published incomplete tracking identity");
		Write(users / "NewFeature.user.json", { { "value", 6 } });
		manager.CleanupStaleUserOverrides();
		Check(Read(users / "NewFeature.user.json")["value"] == 6, "Failed discovery must not infer missing providers and clean personal files");
		std::filesystem::remove(providers / "overflow.txt");
		manager.RefreshOverrides();
		Check(manager.ApplyOverrides("TestFeature", target) == 1 && target["value"] == 9, "Discovery failed to recover after overflow");

		const auto retained = Fixture::root / "retained-overrides";
		std::filesystem::rename(providers, retained);
		Write(providers, json::object());
		manager.RefreshOverrides();
		Check(manager.ApplyOverrides("TestFeature", target) == 1 && target["value"] == 9, "Directory enumeration failure discarded the valid snapshot");
		std::filesystem::remove(providers);
		manager.RefreshOverrides();
		Check(manager.GetOverrides().empty() && !manager.HasFeatureOverrides("TestFeature"), "Removed directory must publish an empty discovery");
		std::filesystem::rename(retained, providers);
		Check(manager.DiscoverOverrides() == 1, "Discovery failed to recover after directory restoration");
	} else if (test == "feature-scoped-global-save") {
		const auto path = users / "Global.user.json";
		const json original = { { "Selected", { { "value", 2 } } }, { "Other", { { "value", 3 } } }, { "Unknown", 7 } };
		const json current = { { "Selected", { { "value", 5 } } }, { "Other", { { "value", 99 } } } };
		const json provider = { { "Selected", { { "value", 1 } } }, { "Other", { { "value", 1 } } } };
		Write(path, original);
		Check(manager.SaveUserOverride("Global", current, provider, "Selected"), "Feature-scoped global save failed");
		auto expected = original;
		expected["Selected"] = current["Selected"];
		Check(Read(path) == expected, "Feature save changed another feature's saved override or unknown data");
		Check(manager.SaveUserOverride("Global", provider, provider, "Selected"), "Feature-scoped provider reset failed");
		expected.erase("Selected");
		Check(Read(path) == expected, "Empty feature delta discarded other saved overrides");
		Fixture::failedWrite = "Global.user.json";
		Check(!manager.SaveUserOverride("Global", current, provider, "Selected") && Read(path) == expected,
			"Failed feature override write must preserve the prior file");
		Fixture::failedWrite.clear();
		Write(path, json::array({ 1, 2 }));
		Check(!manager.SaveUserOverride("Global", current, provider, "Selected") && Read(path) == json::array({ 1, 2 }),
			"Malformed shared overrides must block a feature save without overwriting the file");
	} else if (test == "godray-context-migration") {
		const json exterior = VolumetricLightingTuning::Profile{ .ShaftIntensity = 1.8f, .Opacity = 0.7f, .Saturation = 1.4f, .CustomColorContribution = 0.4f, .CustomColorRed = 0.1f, .CustomColorGreen = 0.3f, .CustomColorBlue = 0.8f };
		const json interior = VolumetricLightingTuning::Profile{ .ShaftIntensity = 0.6f, .Opacity = 1.2f, .Saturation = 0.4f };
		json source = { { "ExteriorGodrays", exterior }, { "InteriorGodrays", interior }, { "ExteriorEnabled", false }, { "InteriorQuality", 3 } };
		json root = { { "Volumetric Lighting", source } };
		root["Visuals"] = { { "enabled", false } };
		root["Visuals"]["globalProfile"]["appearance"]["godrayIntensity"] = 0.7;
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(root), "Context godray migration did not run");
		Check(root["Visuals"]["godrays"] == json({ { "exterior", exterior }, { "interior", interior } }), "Context godray values changed");
		Check(root["Visuals"]["enabled"] == false && root["Visuals"]["globalProfile"]["appearance"]["godrayIntensity"] == 0.7, "Migration changed master or profile tuning");
		Check(root["Volumetric Lighting"] == json({ { "ExteriorEnabled", false }, { "InteriorQuality", 3 } }), "Renderer settings changed or duplicate appearance remains");
		Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(root), "Godray migration repeats");
		root["Volumetric Lighting"] = source;
		root["Visuals"]["godrays"]["exterior"]["ShaftIntensity"] = 0.25;
		root["Visuals"]["godrays"]["interior"]["Opacity"] = "invalid";
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(root);
		Check(root["Visuals"]["godrays"]["exterior"]["ShaftIntensity"] == 0.25, "Canonical context did not win");
		Check(root["Visuals"]["godrays"]["interior"]["Opacity"] == interior["Opacity"], "Malformed destination did not recover");
		json flat = { { "GodrayIntensity", 1.5 }, { "GodrayShaftIntensity", 2.0 }, { "GodrayOpacity", 0.6 }, { "CustomColorRed", 0.2 }, { "ExteriorQuality", 1 } };
		const auto patch = SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(flat);
		Check(patch["godrays"]["exterior"] == patch["godrays"]["interior"], "Flat godray settings did not seed both contexts");
		Check(patch["godrays"]["exterior"]["ShaftIntensity"] == 2.0 && !patch["godrays"]["exterior"].contains("Saturation"), "Flat alias precedence or partial migration changed");
		Check(flat == json({ { "ExteriorQuality", 1 } }), "Flat legacy fields survived migration");
	} else if (test == "godray-context-import") {
		const json legacy = {
			{ "Adaptive Brightness", { { "profiles", json::array() }, { "volumetricClarity", 0.25 } } },
			{ "Volumetric Lighting", { { "ExteriorGodrays", { { "Opacity", 0.4 } } }, { "InteriorGodrays", { { "Saturation", 0.3 } } } } }
		};
		const auto path = Fixture::root / "old-preset.json";
		Write(path, legacy);
		json imported;
		std::string status;
		Check(ReadJsonPresetFile(path, imported, status), "Legacy settings preset did not import");
		Check(imported["Visuals"]["godrays"] == json({ { "exterior", { { "Opacity", 0.4 } } }, { "interior", { { "Saturation", 0.3 } } } }), "Preset import lost legacy context tuning");
		Check(imported["Visuals"]["volumetricClarity"] == 0.25 && imported["Visuals"].contains("profiles"), "Preset import lost existing Visuals values");
		Check(Read(path) == legacy, "Import rewrote the source preset");
		const auto places = json::array({ json{ { "key", "Skyrim.esm|00018A53" }, { "profile", json::object() } } });
		Write(path, places);
		Check(ReadJsonPresetFile(path, imported, status) && imported == places, "Legacy standalone saved-place arrays must reach the native place importer");
		json mixed = {
			{ "Visuals", { { "enabled", false }, { "globalProfile", { { "ambientMult", 0.5 } } } } },
			{ "Adaptive Balance", { { "enabled", true }, { "globalProfile", { { "ambientMult", 0.8 }, { "brightnessMult", 1.2 } } } } },
			{ "Adaptive Brightness", { { "globalProfile", { { "brightnessMult", 1.5 }, { "saturationMult", 0.9 } } } } }
		};
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(mixed), "Legacy appearance names did not migrate");
		Check(!mixed.contains("Adaptive Balance") && !mixed.contains("Adaptive Brightness"), "Legacy names remain after migration");
		Check(mixed["Visuals"]["enabled"] == false && mixed["Visuals"]["globalProfile"] == json({ { "ambientMult", 0.5 }, { "brightnessMult", 1.2 }, { "saturationMult", 0.9 } }),
			"Visuals must retain canonical values and recover missing legacy adjustments in priority order");
		Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(mixed), "Appearance rename migration repeats");
	} else if (test == "godray-context-renderer-reset") {
		const json appearance = { { "ExteriorGodrays", { { "Opacity", 0.4 } } }, { "InteriorGodrays", { { "Saturation", 0.3 } } } };
		auto legacy = appearance;
		legacy["ExteriorQuality"] = 1;
		Write(users / "VolumetricLighting.user.json", legacy);
		manager.DiscoverOverrides();
		json current = json::object();
		Check(manager.LoadUserOverride(adaptive, current), "Legacy appearance did not load before reset");
		Fixture::failedWrite = "VolumetricLighting.user.json";
		Check(!manager.DeleteUserOverride("VolumetricLighting"), "Failed renderer reset reported success");
		Check(Read(users / "VolumetricLighting.user.json") == legacy, "Failed renderer reset lost settings");
		Fixture::failedWrite.clear();
		Check(manager.DeleteUserOverride("VolumetricLighting"), "Renderer reset failed");
		Check(Read(users / "VolumetricLighting.user.json") == appearance, "Renderer reset discarded pending appearance or retained quality");
		Check(manager.SaveUserOverride(adaptive, current, json::object()), "Appearance could not migrate after renderer reset");
		Check(!std::filesystem::exists(users / "VolumetricLighting.user.json"), "Appearance-only legacy source survived retirement");
		Check(Read(users / "AdaptiveBrightness.user.json")["godrays"] == current["godrays"], "Renderer reset lost durable appearance");
	} else if (test == "godray-context-disabled") {
		const json legacy = { { "ExteriorGodrays", { { "Opacity", 0.4 } } } };
		Write(providers / "Rays_VolumetricLighting.json", { { "_metadata", { { "enabled", false } } }, { "ExteriorGodrays", { { "Opacity", 0.2 } } } });
		Write(users / "VolumetricLighting.user.json", legacy);
		manager.DiscoverOverrides();
		json current = json::object();
		Check(manager.ApplyOverrides(adaptive, current) == 0 && !manager.LoadUserOverride(adaptive, current), "Disabled godray provider or user layer applied");
		Check(manager.SaveUserOverride(adaptive, current, json::object()), "Empty destination save failed");
		Check(Read(users / "VolumetricLighting.user.json") == legacy, "Unapplied legacy godrays were retired");
	} else if (test == "godray-context-providers") {
		Write(providers / "Rays_VolumetricLighting.json", { { "ExteriorGodrays", { { "ShaftIntensity", 1.8 }, { "Opacity", 0.4 } } }, { "InteriorGodrays", { { "Saturation", 0.6 } } }, { "ExteriorQuality", 1 } });
		manager.DiscoverOverrides();
		Check(manager.HasFeatureOverrides(adaptive), "Volumetric provider did not route to Visuals");
		json current;
		Check(manager.ApplyOverrides(adaptive, current) == 1, "Godray provider did not apply");
		Check(current["godrays"]["exterior"]["ShaftIntensity"] == 1.8 && current["godrays"]["interior"]["Saturation"] == 0.6, "Routed context values changed");
		json renderer;
		manager.ApplyOverrides("VolumetricLighting", renderer);
		Check(renderer == json({ { "ExteriorQuality", 1 } }), "Appearance remained in renderer provider");
	} else if (test == "godray-context-users" || test == "godray-context-failure") {
		const json legacy = { { "ExteriorGodrays", { { "ShaftIntensity", 2.0 }, { "Opacity", 0.4 } } }, { "InteriorGodrays", { { "Saturation", 0.3 } } }, { "ExteriorQuality", 1 } };
		Write(users / "VolumetricLighting.user.json", legacy);
		Write(users / "AdaptiveBrightness.user.json", { { "godrays", { { "exterior", { { "ShaftIntensity", 0.5 } } } } } });
		manager.DiscoverOverrides();
		manager.CleanupStaleUserOverrides();
		Check(std::filesystem::exists(users / "VolumetricLighting.user.json"), "Provider cleanup deleted unmigrated godray values");
		Check(manager.HasUserOverride(adaptive), "Godray user settings are not discoverable");
		json current = json::object();
		Check(manager.LoadUserOverride(adaptive, current), "Godray user values were not loaded");
		Check(current["godrays"]["exterior"]["ShaftIntensity"] == 0.5 && current["godrays"]["exterior"]["Opacity"] == 0.4, "Canonical user precedence changed");
		Check(Read(users / "VolumetricLighting.user.json") == legacy, "Loading destroyed the legacy source");
		if (test == "godray-context-failure") {
			Fixture::failedWrite = "AdaptiveBrightness.user.json";
			Check(!manager.SaveUserOverride(adaptive, current, json::object()), "Failed destination save was accepted");
			Check(Read(users / "VolumetricLighting.user.json") == legacy, "Failed destination save lost the source");
			Fixture::failedWrite.clear();
			auto edited = legacy;
			edited["ExteriorGodrays"]["Opacity"] = 0.8;
			Write(users / "VolumetricLighting.user.json", edited);
			const auto savedDestination = Read(users / "AdaptiveBrightness.user.json");
			Check(!manager.SaveUserOverride("VolumetricLighting", { { "ExteriorQuality", 2 } }, { { "ExteriorQuality", 0 } }), "Renderer save accepted a concurrent godray edit");
			Check(!manager.DeleteUserOverride("VolumetricLighting"), "Renderer reset discarded a concurrent godray edit");
			Check(!manager.SaveUserOverride(adaptive, current, json::object()), "Concurrent source edit was retired");
			Check(Read(users / "VolumetricLighting.user.json") == edited, "Concurrent source edit was lost");
			Check(Read(users / "AdaptiveBrightness.user.json") == savedDestination, "Conflict published stale migrated values");
			manager.DiscoverOverrides();
			json reloaded = json::object();
			manager.LoadUserOverride(adaptive, reloaded);
			Check(reloaded["godrays"]["exterior"]["Opacity"] == 0.8, "Concurrent source edit did not survive reload");
		} else {
			Check(manager.SaveUserOverride("VolumetricLighting", { { "ExteriorQuality", 2 } }, { { "ExteriorQuality", 0 } }), "Renderer save before migration failed");
			Check(Read(users / "VolumetricLighting.user.json")["ExteriorGodrays"] == legacy["ExteriorGodrays"], "Renderer save lost unmigrated tuning");
			Check(manager.SaveUserOverride(adaptive, current, json::object()), "Godray destination save failed");
			Check(Read(users / "VolumetricLighting.user.json") == json({ { "ExteriorQuality", 2 } }), "Retirement changed rendering quality or left tuning");
			manager.DiscoverOverrides();
			json reloaded = json::object();
			manager.LoadUserOverride(adaptive, reloaded);
			Check(reloaded["godrays"] == current["godrays"], "Migrated godray choices did not survive reload");
			Check(manager.SaveUserOverride(adaptive, reloaded, json::object()), "Second godray save failed");
			Check(Read(users / "AdaptiveBrightness.user.json")["godrays"] == current["godrays"], "Second save discarded godray settings");
			Check(manager.DeleteUserOverride(adaptive), "Godray reset failed");
			Check(Read(users / "VolumetricLighting.user.json") == json({ { "ExteriorQuality", 2 } }), "Godray reset changed renderer settings");
		}
	} else if (test == "saved-values") {
		const auto legacy = Legacy();
		json layer = { { "CS Utility", legacy } };
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "DOF-only settings were not migrated");
		Check(!layer.contains("CS Utility"), "Recognized legacy settings retained duplicate ownership");
		Check(layer.at("Visuals").at("depthOfField") == legacy, "Saved DOF values or independent boolean flags changed");
		Check(!layer.at("Visuals").contains("globalLightingEnabled"), "DOF-only migration changed the lighting gate");
		Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Canonical migration is not idempotent");
		layer = { { "CS Utility", legacy } };
		layer["CS Utility"]["skyBrightness"] = 2.0;
		layer["CS Utility"]["bloomEnhancement"]["Enabled"] = 1;
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Renderer and DOF migration failed");
		Check(layer["Visuals"]["globalProfile"]["advanced"] == false, "Legacy renderer enable value changed");
		Check(layer["Visuals"]["globalProfile"]["skyBrightnessMult"] == 2.0, "Legacy lighting migration regressed");
		Check(layer["CS Utility"]["bloomEnhancement"]["Enabled"] == 1, "Legacy Bloom migration regressed");
		Check(layer["Visuals"]["depthOfField"] == legacy, "Mixed renderer migration lost DOF");
	} else if (test == "precedence") {
		json layer = { { "CS Utility", Legacy() } };
		layer["Visuals"]["depthOfField"]["enabled"] = true;
		layer["Visuals"]["depthOfField"]["sceneDof"]["values"]["strength"] = 0.9f;
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["depthOfField"]["enabled"] == true, "Explicit destination enabled did not win");
		Check(layer["Visuals"]["depthOfField"]["sceneDof"]["values"]["strength"] == 0.9f, "Explicit nested destination did not win");
		Check(layer["Visuals"]["depthOfField"]["sceneDof"]["baseline"]["distance"] == 144.0f, "Missing destination baseline was not migrated");
		json higher = { { "OS Utility", { { "enabled", false }, { "sceneDof", { { "values", { { "strength", 0.7f } } } } } } } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(higher);
		layer.merge_patch(higher);
		Check(layer["Visuals"]["depthOfField"]["enabled"] == false, "Higher priority legacy flag did not override lower canonical source");
		Check(layer["Visuals"]["depthOfField"]["sceneDof"]["values"]["strength"] == 0.7f, "Higher priority legacy nested value did not win");
		layer = { { "CS Utility", { { "enabled", true }, { "skyBrightness", 2.0 } } } };
		layer["Visuals"]["lighting"]["skyBrightness"] = 3.0;
		layer["Visuals"]["globalLightingEnabled"] = false;
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["globalProfile"]["skyBrightnessMult"] == 3.0, "Historical canonical lighting lost same-source precedence");
		Check(layer["Visuals"]["globalProfile"]["advanced"] == false, "Historical canonical lighting gate lost same-source precedence");
	} else if (test == "malformed") {
		json layer = { { "CS Utility", Legacy() } };
		layer["Visuals"]["depthOfField"]["enabled"] = "bad";
		layer["Visuals"]["depthOfField"]["sceneDof"]["values"] = { { "strength", false }, { "distance", 100.0 } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		const auto& depth = layer["Visuals"]["depthOfField"];
		Check(depth["enabled"] == false && depth["sceneDof"]["values"]["strength"] == 0.4f, "Malformed destination did not recover usable legacy values");
		Check(depth["sceneDof"]["values"]["distance"] == 100.0, "Recovering malformed sibling discarded valid destination");
		layer = { { "CS Utility", Legacy() }, { "Visuals", false } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["depthOfField"] == Legacy(), "Malformed destination root prevented recovery");
	} else if (test == "disabled-at-boot") {
		for (const auto* alias : { "CSUtility", "OSUtility" }) {
			json lower = { { "CS Utility", Legacy() } };
			lower["CS Utility"]["enabled"] = true;
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(lower);
			json higher = { { "Disable at Boot", { { alias, true } } } };
			Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(higher), "Legacy boot-disable choice was not migrated");
			lower.merge_patch(higher);
			const auto& depth = lower["Visuals"]["depthOfField"];
			Check(depth["enabled"] == false && depth["fixUnderwaterFogDofBlur"] == false, "Removed boot feature unexpectedly became active");
			Check(depth["sceneDof"] == Legacy()["sceneDof"] && !lower["Visuals"].contains("enabled"), "Boot migration changed saved values or the master gate");
			Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(higher), "Boot migration is not idempotent");
			json explicitChoice = { { "Disable at Boot", { { alias, true } } }, { "CS Utility", Legacy() }, { "Visuals", { { "depthOfField", { { "enabled", true }, { "fixUnderwaterFogDofBlur", true } } } } } };
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(explicitChoice);
			Check(explicitChoice["Visuals"]["depthOfField"]["enabled"] == true && explicitChoice["Visuals"]["depthOfField"]["fixUnderwaterFogDofBlur"] == true, "Explicit canonical choices did not win over obsolete boot data");
		}
	} else if (test == "dof-retained-invalid") {
		json legacy = Legacy();
		legacy["sceneDof"]["values"]["strength"] = "broken";
		legacy["sceneDof"]["values"]["future"] = { { "value", 7 } };
		legacy["underwaterDof"]["values"]["mode"] = -1;
		legacy["underwaterDof"]["values"]["blurRadius"] = 2.5;
		legacy["underwaterDof"]["baseline"]["distance"] = 1e100;
		json layer = { { "CS Utility", legacy }, { "Visuals", { { "depthOfField", { { "sceneDof", { { "values", { { "strength", 0.9 } } } } } } } } } };
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Mixed usable DOF settings did not migrate");
		const auto remaining = layer.at("CS Utility");
		Check(remaining["sceneDof"]["values"]["strength"] == "broken" && remaining["sceneDof"]["values"]["future"] == legacy["sceneDof"]["values"]["future"], "Malformed or unknown scene values were discarded");
		Check(remaining["underwaterDof"]["values"]["mode"] == -1 && remaining["underwaterDof"]["values"]["blurRadius"] == 2.5 && remaining["underwaterDof"]["baseline"]["distance"] == 1e100, "Invalid numeric DOF values were consumed");
		Check(layer["Visuals"]["depthOfField"]["sceneDof"]["values"]["strength"] == 0.9, "Explicit valid canonical value lost precedence");
		Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer) && layer.at("CS Utility") == remaining, "Retained DOF values are not idempotent");
		for (const double invalid : { 1e100, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN() }) {
			json recovery = { { "CS Utility", { { "sceneDof", { { "values", { { "strength", 0.4 } } } } } } },
				{ "Visuals", { { "depthOfField", { { "sceneDof", { { "values", { { "strength", invalid } } } } } } } } } };
			Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(recovery) && recovery["Visuals"]["depthOfField"]["sceneDof"]["values"]["strength"] == 0.4, "Invalid canonical numeric value blocked usable legacy recovery");
		}
	} else if (test == "appearance-invalid-numeric") {
		json legacy = { { "skyBrightness", 1e100 }, { "cloudBrightness", 0.7 }, { "water", { { "parallaxQuality", -1 }, { "reflectionAmount", 0.5 } } } };
		json layer = { { "CS Utility", legacy } };
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Usable appearance fields did not migrate");
		Check(layer["CS Utility"]["skyBrightness"] == 1e100 && layer["CS Utility"]["water"]["parallaxQuality"] == -1, "Unrepresentable appearance values were consumed");
		Check(layer["Visuals"]["globalProfile"]["cloudBrightnessMult"] == 0.7, "Valid sibling appearance value did not migrate");
		Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Invalid retained appearance values keep replaying");
	} else if (test == "upstream-appearance") {
		json legacy = json::object();
		for (const auto& [sourceName, destinationName] : SettingsMigrations::kLegacyUtilityAppearanceFields) {
			legacy[json::json_pointer{ std::string(sourceName) }] = sourceName == "/useAmbientEffectLighting" ? json(true) : sourceName == "/water/parallaxQuality" ? json(16) :
			                                                                                                                                                          json(0.75);
		}
		legacy["vlIntensity"] = 4.0;
		legacy["sceneDof"]["locked"] = true;
		json layer = { { "CS Utility", legacy } };
		Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Upstream settings were not migrated");
		for (const auto& [sourceName, destinationName] : SettingsMigrations::kLegacyUtilityAppearanceFields) {
			Check(layer.at("Visuals").at(json::json_pointer{ std::string(destinationName) }) == legacy.at(json::json_pointer{ std::string(sourceName) }), "Upstream appearance field was lost or redirected incorrectly");
		}
		Check(layer["Visuals"]["globalProfile"]["advanced"] == true, "Upstream appearance values remain gated off");
		Check(layer["Visuals"]["depthOfField"]["enabled"] == true, "Upstream locked DOF was not activated");
		Check(!layer.contains("CS Utility") && layer["Visuals"]["godrayFinalBrightness"] == 4.0, "Upstream final godray brightness did not move into its global setting");
		legacy["enabled"] = false;
		layer = { { "CS Utility", legacy } };
		layer["Visuals"]["globalProfile"]["ambientMult"] = 2.0;
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["globalProfile"]["advanced"] == false, "Explicit legacy renderer disable was lost");
		Check(layer["Visuals"]["globalProfile"]["ambientMult"] == 2.0, "Canonical appearance did not override upstream value");
		Check(layer["Visuals"]["depthOfField"]["enabled"] == false, "Lock inference overrode explicit disabled DOF");
		layer = { { "CS Utility", { { "underwaterDof", { { "locked", true } } } } } };
		layer["Visuals"]["depthOfField"]["enabled"] = false;
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["depthOfField"]["enabled"] == false, "Lock inference overrode canonical disabled DOF");
	} else if (test == "godray-migration") {
		for (const auto* alias : { "CS Utility", "OS Utility" }) {
			for (const auto& value : { json(0), json(1.0), json(5.0) }) {
				json layer = { { alias, { { "vlIntensity", value } } } };
				Check(SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Retained legacy godray brightness did not migrate");
				Check(layer == json({ { "Visuals", { { "godrayFinalBrightness", value } } } }), "Godray brightness affected a profile or another global control");
				Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Godray brightness migration is not idempotent");
			}
		}
		json layer = { { "CS Utility", { { "vlIntensity", 5.0 } } } };
		layer["Visuals"] = { { "enabled", false }, { "godrayFinalBrightness", 0.0 } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["godrayFinalBrightness"] == 0.0 && layer["Visuals"]["enabled"] == false,
			"Legacy godray brightness overwrote explicit canonical values or enabled the feature");
		Check(!layer.contains("CS Utility"), "Canonical godray override retained an obsolete duplicate");
		json higher = { { "OS Utility", { { "vlIntensity", 5.0 } } } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(higher);
		layer.merge_patch(higher);
		Check(layer["Visuals"]["godrayFinalBrightness"] == 5.0, "Higher-priority legacy godray override did not win");
		for (const auto& malformed : { json(nullptr), json(false), json("5"), json::array({ 1 }), json({ { "value", 5 } }) }) {
			layer = { { "CS Utility", { { "vlIntensity", malformed }, { "enabled", false } } } };
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
			Check(layer["CS Utility"]["vlIntensity"] == malformed, "Malformed legacy godray value was destroyed");
			Check(!layer["Visuals"].contains("godrayFinalBrightness"), "Malformed legacy godray value was applied");
			layer = { { "CS Utility", { { "vlIntensity", 1.0 } } } };
			layer["Visuals"]["godrayFinalBrightness"] = malformed;
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
			Check(layer["Visuals"]["godrayFinalBrightness"] == 1.0, "Valid legacy godray value did not repair malformed destination");
		}
	} else if (test == "godray-invalid-numeric") {
		for (const double invalid : { -1.0, 5.01, 1e100, std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN() }) {
			json layer = { { "CS Utility", { { "vlIntensity", invalid }, { "enabled", false } } } };
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
			const auto& retained = layer["CS Utility"]["vlIntensity"];
			Check(retained.is_number() && (std::isnan(invalid) ? std::isnan(retained.get<double>()) : retained == invalid), "Unrepresentable legacy godray number was destroyed");
			Check(!layer["Visuals"].contains("godrayFinalBrightness"), "Unrepresentable legacy godray number was applied");
			layer = { { "CS Utility", { { "vlIntensity", 1.0 } } } };
			layer["Visuals"]["godrayFinalBrightness"] = invalid;
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
			Check(layer["Visuals"]["godrayFinalBrightness"] == 1.0 && !layer.contains("CS Utility"), "Valid legacy godray number did not repair unrepresentable destination");
		}
		for (const double invalid : { -1.0, 5.01, 1e100 }) {
			Write(users / "CSUtility.user.json", { { "vlIntensity", invalid }, { "enabled", false } });
			manager.DiscoverOverrides();
			json current = { { "godrayFinalBrightness", 5.0 } };
			Check(manager.LoadUserOverride(adaptive, current), "Valid sibling beside unrepresentable godray number did not load");
			Check(current["godrayFinalBrightness"] == 5.0, "Unrepresentable retained godray number overrode canonical value");
			Check(manager.SaveUserOverride(adaptive, current, json::object()), "Valid sibling beside unrepresentable godray number did not save");
			Check(Read(users / "CSUtility.user.json") == json({ { "vlIntensity", invalid } }), "Durable migration discarded unrepresentable legacy godray number");
		}
	} else if (test == "godray-retained-user") {
		const json retained = { { "vlIntensity", 0.0 } };
		Write(users / "OSUtility.user.json", retained);
		manager.DiscoverOverrides();
		manager.CleanupStaleUserOverrides();
		json current = { { "godrayFinalBrightness", 1.0 } };
		Check(manager.LoadUserOverride(adaptive, current) && current["godrayFinalBrightness"] == 0.0, "Previously retained user godray value was not recovered without a provider");
		Fixture::failedWrite = "AdaptiveBrightness.user.json";
		Check(!manager.SaveUserOverride(adaptive, current, json::object()), "Failed godray destination write was reported as successful");
		Check(Read(users / "OSUtility.user.json") == retained, "Failed destination write removed retained godray source");
		Fixture::failedWrite.clear();
		Check(manager.SaveUserOverride(adaptive, current, json::object()), "Retained godray source did not migrate durably");
		Check(!std::filesystem::exists(users / "OSUtility.user.json"), "Durable godray migration left a replayable source");
		Check(Read(users / "AdaptiveBrightness.user.json")["godrayFinalBrightness"] == 0.0, "Zero godray choice was lost during migration");
		current["godrayFinalBrightness"] = 5.0;
		Check(manager.SaveUserOverride(adaptive, current, json::object()), "Second godray user edit failed to save");
		manager.DiscoverOverrides();
		manager.CleanupStaleUserOverrides();
		json reloaded = json::object();
		Check(manager.LoadUserOverride(adaptive, reloaded) && reloaded["godrayFinalBrightness"] == 5.0, "Saved godray choice was lost without its retired provider");
		Write(users / "CSUtility.user.json", { { "vlIntensity", "malformed" }, { "enabled", false } });
		manager.DiscoverOverrides();
		manager.LoadUserOverride(adaptive, reloaded);
		Check(manager.SaveUserOverride(adaptive, reloaded, json::object()), "Valid sibling migration failed beside malformed godray value");
		Check(Read(users / "CSUtility.user.json") == json({ { "vlIntensity", "malformed" } }), "Malformed retained godray data was silently removed");
		Check(Read(users / "AdaptiveBrightness.user.json")["godrayFinalBrightness"] == 5.0, "Malformed source overrode saved canonical godray value");
	} else if (test == "bloom-preservation") {
		const json blob = {
			{ "Enabled", 1 }, { "SelectedPreset", 1 },
			{ "Default", { { "EnhancementIntensity", 0.25 }, { "HaloRadius", 1.0 } } },
			{ "Fantasy", { { "EnhancementIntensity", 3.5 }, { "HaloRadius", 6.0 } } },
			{ "Dreamy", { { "EnhancementIntensity", 2.0 }, { "HaloRadius", 2.5 } } }
		};
		json layer = { { "CS Utility", { { "bloomEnhancement", blob } } } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer);
		Check(layer["Visuals"]["globalProfile"]["bloom"]["EnhancementIntensity"] == 3.5, "Selected Bloom did not migrate into global controls");
		Check(layer["Visuals"]["globalProfile"]["bloom"]["HaloRadius"] == 6.0, "Selected Bloom parameters changed");
		Check(layer["CS Utility"]["bloomEnhancement"] == blob, "Inactive/custom Bloom presets were discarded");
		layer["Visuals"]["globalProfile"]["bloom"]["EnhancementIntensity"] = 1.5;
		Check(!SettingsMigrations::MigrateAdaptiveBalanceRootLayer(layer), "Retained Bloom source keeps rewriting migrated settings");
		Check(layer["Visuals"]["globalProfile"]["bloom"]["EnhancementIntensity"] == 1.5, "Retained Bloom source overrode newer canonical choices");
		json historical = { { "CS Utility", { { "bloomEnhancement", blob } } } };
		historical["Visuals"]["bloomEnhancement"] = { { "Enabled", 0 }, { "SelectedPreset", 0 } };
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(historical);
		Check(!historical["Visuals"].contains("globalProfile"), "Legacy canonical Bloom was composed twice with utility fallback");
		Write(providers / "Bloom_CSUtility.json", { { "bloomEnhancement", blob } });
		Write(users / "CSUtility.user.json", { { "bloomEnhancement", blob }, { "vlIntensity", 4.0 } });
		manager.DiscoverOverrides();
		json current = manager.GetMergedOverrideSettings(adaptive, json::object());
		manager.LoadUserOverride(adaptive, current);
		current["globalProfile"]["bloom"]["EnhancementIntensity"] = 1.75;
		Check(manager.SaveUserOverride(adaptive, current, manager.GetMergedOverrideSettings(adaptive, json::object())), "Bloom user migration failed");
		auto retainedBloom = blob;
		retainedBloom["_adaptiveBalanceMigrated"] = true;
		Check(Read(users / "CSUtility.user.json") == json({ { "bloomEnhancement", retainedBloom } }), "User source lost inactive Bloom data or retained migrated godray brightness");
		Check(Read(users / "AdaptiveBrightness.user.json")["godrayFinalBrightness"] == 4.0, "Migrated godray brightness was not persisted beside Bloom");
		manager.DiscoverOverrides();
		json reloaded = json::object();
		manager.LoadUserOverride(adaptive, reloaded);
		Check(reloaded["globalProfile"]["bloom"]["EnhancementIntensity"] == 1.75, "Retained user source overrode newer active Bloom values");
	} else if (test == "providers") {
		Write(providers / "Scene_CSUtility.json", { { "enabled", false }, { "sceneDof", { { "values", { { "strength", 0.4 } } } } } });
		Write(providers / "Underwater_OSUtility.json", { { "fixUnderwaterFogDofBlur", true }, { "underwaterDof", { { "locked", false } } }, { "vlIntensity", 5.0 } });
		Write(providers / "Global_Global.json", { { "OS Utility", { { "enabled", true } } }, { "Visuals", { { "depthOfField", { { "enabled", false } } } } } });
		Check(manager.DiscoverOverrides() == 3, "Legacy provider discovery failed");
		Check(manager.HasFeatureOverrides(adaptive), "Legacy utility provider was not mapped to Visuals");
		json target = json::object();
		Check(manager.ApplyOverrides(adaptive, target) == 2, "Both aliases were not routed");
		Check(target["depthOfField"]["sceneDof"]["values"]["strength"] == 0.4 && target["depthOfField"]["underwaterDof"]["locked"] == false, "Routed data missing");
		Check(target["depthOfField"]["enabled"] == false && target["depthOfField"]["fixUnderwaterFogDofBlur"] == true, "Routed independent booleans changed");
		Check(target["godrayFinalBrightness"] == 5.0 && !target.contains("globalProfile"), "Legacy provider godray value did not remain a global control");
		Check(!manager.GetCombinedOverrideHash(adaptive).empty(), "Routed overrides lack source hash identity");
		json global = json::object();
		Check(manager.ApplyGlobalOverrides(global) == 1 && global["Visuals"]["depthOfField"]["enabled"] == false, "Global alias/canonical precedence failed");
	} else if (test == "user-migration" || test == "user-failure") {
		Write(providers / "Scene_CSUtility.json", { { "enabled", true } });
		const auto legacy = Legacy();
		Write(users / "CSUtility.user.json", legacy);
		Write(users / "OSUtility.user.json", { { "sceneDof", { { "values", { { "strength", 0.1 } } } } } });
		Write(users / "AdaptiveBrightness.user.json", { { "depthOfField", { { "sceneDof", { { "values", { { "strength", 0.9 } } } } } } } });
		manager.DiscoverOverrides();
		json current = manager.GetMergedOverrideSettings(adaptive, json::object());
		Check(manager.LoadUserOverride(adaptive, current), "Legacy user layer did not load");
		Check(current["depthOfField"]["sceneDof"]["values"]["strength"] == 0.9, "Native user values did not win over aliases");
		Check(Read(users / "CSUtility.user.json") == legacy, "Loading consumed the only durable legacy source");
		const auto base = manager.GetMergedOverrideSettings(adaptive, json::object());
		if (test == "user-failure") {
			Fixture::failedWrite = "AdaptiveBrightness.user.json";
			Check(!manager.SaveUserOverride(adaptive, current, base), "Injected destination failure was reported as success");
			Check(Read(users / "CSUtility.user.json") == legacy, "Failed destination write destroyed legacy values");
			Fixture::failedWrite.clear();
			auto changed = legacy;
			changed["sceneDof"]["values"]["strength"] = 0.6;
			Write(users / "CSUtility.user.json", changed);
			Check(!manager.SaveUserOverride(adaptive, current, base), "Concurrent source change was silently consumed");
			Check(Read(users / "CSUtility.user.json") == changed, "Concurrent source edit was overwritten");
			Write(users / "CSUtility.user.json", legacy);
		}
		Check(manager.SaveUserOverride(adaptive, current, base), "Migration retry did not finish");
		Check(!std::filesystem::exists(users / "CSUtility.user.json") && !std::filesystem::exists(users / "OSUtility.user.json"), "Successful durable migration left replayable aliases");
		const auto saved = Read(users / "AdaptiveBrightness.user.json");
		Check(saved["depthOfField"] == current["depthOfField"], "User fields absent from provider mask were lost");
		manager.DiscoverOverrides();
		json reloaded = base;
		manager.LoadUserOverride(adaptive, reloaded);
		Check(reloaded["depthOfField"] == current["depthOfField"], "Saved canonical user layer did not roundtrip");
		reloaded["depthOfField"]["sceneDof"]["values"]["strength"] = 0.6;
		Check(manager.SaveUserOverride(adaptive, reloaded, base), "Second canonical save failed");
		Check(Read(users / "AdaptiveBrightness.user.json")["depthOfField"] == reloaded["depthOfField"], "Second save discarded migrated fields outside provider mask");
		std::filesystem::remove(providers / "Scene_CSUtility.json");
		manager.DiscoverOverrides();
		manager.CleanupStaleUserOverrides();
		json withoutProvider = json::object();
		Check(manager.LoadUserOverride(adaptive, withoutProvider), "Removing provider lost the durable user layer");
		Check(withoutProvider["depthOfField"] == reloaded["depthOfField"], "Provider removal lost saved migrated settings");
	} else if (test == "provider-rename") {
		Write(providers / "Scene_AdaptiveBrightness.json", { { "depthOfField", { { "enabled", true } } } });
		Write(users / "OSUtility.user.json", Legacy());
		manager.DiscoverOverrides();
		manager.CleanupStaleUserOverrides();
		Check(std::filesystem::exists(users / "OSUtility.user.json"), "Provider rename prematurely deleted recoverable legacy user values");
		Check(manager.HasUserOverride(adaptive), "Legacy user state is missing from destination UI");
		json current = json::object();
		Check(manager.LoadUserOverride(adaptive, current) && current["depthOfField"] == Legacy(), "Renamed provider did not retain user values");
		Check(manager.DeleteUserOverride(adaptive), "Apply Override did not clear user state");
		Check(!std::filesystem::exists(users / "OSUtility.user.json"), "Cleared alias would replay on next load");
	} else if (test == "reset-preservation") {
		Write(providers / "Scene_CSUtility.json", { { "enabled", true } });
		auto legacy = Legacy();
		legacy["opaque"] = { { "future", 42 } };
		legacy["sceneDof"]["values"]["future"] = "preserved";
		legacy["underwaterDof"]["values"]["strength"] = "invalid";
		legacy["bloomEnhancement"] = { { "Enabled", 1 }, { "SelectedPreset", 1 }, { "Fantasy", { { "EnhancementIntensity", 0.7 } } }, { "Default", { { "HaloRadius", 9.0 } } } };
		Write(users / "CSUtility.user.json", legacy);
		Write(users / "AdaptiveBrightness.user.json", { { "depthOfField", { { "enabled", false } } } });
		manager.DiscoverOverrides();
		Fixture::failedWrite = "CSUtility.user.json";
		Check(!manager.DeleteUserOverride(adaptive), "Failed selective reset was reported as success");
		Check(Read(users / "CSUtility.user.json") == legacy && std::filesystem::exists(users / "AdaptiveBrightness.user.json"), "Failed reset discarded a source or canonical user layer");
		Fixture::failedWrite.clear();
		Check(manager.DeleteUserOverride(adaptive), "Selective reset failed");
		const auto retained = Read(users / "CSUtility.user.json");
		Check(retained["opaque"] == legacy["opaque"] && retained["sceneDof"]["values"]["future"] == "preserved" && retained["underwaterDof"]["values"]["strength"] == "invalid", "Reset discarded unsupported user data");
		Check(retained["bloomEnhancement"]["Default"] == legacy["bloomEnhancement"]["Default"] && retained["bloomEnhancement"]["Fantasy"] == legacy["bloomEnhancement"]["Fantasy"], "Reset lost retained Bloom presets");
		Check(!manager.HasUserOverride(adaptive), "Opaque retained data masquerades as an Visuals user override");
		manager.DiscoverOverrides();
		json current = json::object();
		Check(!manager.LoadUserOverride(adaptive, current) && current.empty(), "Retained Bloom or unsupported fields replayed after reset");
	} else if (test == "disabled-provider") {
		Write(providers / "Scene_CSUtility.json", { { "_metadata", { { "enabled", false } } }, { "enabled", true } });
		Write(users / "CSUtility.user.json", Legacy());
		manager.DiscoverOverrides();
		json current = json::object();
		Check(manager.ApplyOverrides(adaptive, current) == 0, "Disabled legacy provider applied");
		Check(!manager.LoadUserOverride(adaptive, current), "Disabled legacy provider applied its user layer");
		Check(manager.SaveUserOverride(adaptive, current, json::object()), "Empty destination delta did not save");
		Check(Read(users / "CSUtility.user.json") == Legacy(), "Automatic destination cleanup discarded unapplied legacy user layer");
	} else {
		Check(false, "Unknown case");
	}
	std::cout << test << " passed\n";
}
