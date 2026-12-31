#include "PresetCompatibility.h"
#include "legacy_preset_fixtures.h"

#include <nlohmann/json.hpp>

#include <cassert>
#include <string>
#include <string_view>

namespace
{
	nlohmann::json CompatiblePreset()
	{
		return {
			{ "Preset Compatibility",
				{
					{ "contractVersion", 1u },
					{ "presetId", "csx-unified-balanced" },
					{ "presetVersion", "d2026.08.30.2" },
					{ "target",
						{
							{ "runtime", "VR" },
							{ "minimumVersion", "3.21" },
							{ "maximumVersionExclusive", "3.22" },
						} },
					{ "settingsContract",
						{
							{ "revision", PresetCompatibility::kSettingsContractRevision },
							{ "sourceTreeSha256", std::string(64, 'A') },
						} },
				} },
		};
	}

	void VerifyLegacySettingsFormats()
	{
		using Json = nlohmann::json;
		const auto reject = [](const Json& document, std::string_view label = "CSX 3.21.0-VR") {
			const auto evaluation = PresetCompatibility::Evaluate(document, label);
			assert(!evaluation.ShouldApply() && !evaluation.message.empty());
			for (const bool migrate : { false, true }) {
				auto saved = document;
				std::string error;
				assert(!PresetCompatibility::PrepareUserSave(saved, label, migrate, error));
				assert(saved == document && !error.empty());
			}
		};
		for (const auto id : { "csx-unified-performance", "csx-amd-balanced", "csx-nvidia-quality", "author-custom-preset" }) {
			for (auto revision = 1u; revision <= PresetCompatibility::kSettingsContractRevision; ++revision) {
				auto document = CompatiblePreset();
				auto& marker = document["Preset Compatibility"];
				marker["presetId"] = id;
				marker["settingsContract"]["revision"] = revision;
				marker["target"]["minimumVersion"] = "3.18";
				marker["target"]["maximumVersionExclusive"] = "3.19";
				document["Upscaling"] = { { "upscaleMethod", 2 }, { "upscaleMethodNoDLSS", 2 }, { "qualityMode", 1 } };
				document["Unavailable Feature"] = { { "enabled", false }, { "value", 0 }, { "future", nullptr } };
				const auto original = document;
				for (const auto label : { "CSX 3.19.2-VR", "CSX 3.20.1-VR", "CSX 3.21.1-VR", "CSX 3.21.3-VR", "CSX 3.22.0-VR", "CSX 4.0.0-VR" }) {
					assert(PresetCompatibility::Evaluate(document, label).ShouldApply() && document == original);
					auto saved = document;
					std::string error;
					assert(PresetCompatibility::PrepareUserSave(saved, label, true, error));
					auto expected = original;
					expected["Preset Source"] = expected["Preset Compatibility"];
					expected.erase("Preset Compatibility");
					expected["Version"] = label;
					expected["Settings Format"] = { { "version", 1u }, { "settingsRevision", PresetCompatibility::kSettingsContractRevision }, { "runtime", "VR" } };
					assert(saved == expected);
					assert(PresetCompatibility::PrepareUserSave(saved, label, true, error) && saved == expected);
				}
				reject(document, "CSX 3.21.0-SE");
				reject(document, "CSX 3.21.0-AE");
			}
		}
		const auto invalidMarkers = Json::parse(R"json([
			{"contractVersion": 2}, {"contractVersion": 4294967297}, {"presetVersion": ""},
			{"settingsContract": {"revision": 0}}, {"settingsContract": {"revision": null}},
			{"settingsContract": {"revision": -1}}, {"settingsContract": {"revision": 5.0}},
			{"settingsContract": {"revision": "5"}}, {"settingsContract": {"revision": 4294967301}},
			{"settingsContract": {"sourceTreeSha256": null}}, {"settingsContract": {"sourceTreeSha256": "invalid"}},
			{"target": {"minimumVersion": "3.19.0"}}, {"target": {"maximumVersionExclusive": null}},
			{"target": {"minimumVersion": "3.20-VR"}}, {"target": {"minimumVersion": "3.20-"}},
			{"target": {"minimumVersion": "CSX 3.20"}}, {"target": {"maximumVersionExclusive": "3.22-VR"}},
			{"target": {"maximumVersionExclusive": "3.22-"}}, {"target": {"maximumVersionExclusive": "CSX 3.22"}},
			{"target": {"minimumVersion": "3.23", "maximumVersionExclusive": "3.24"}},
			{"target": {"minimumVersion": "3.21", "maximumVersionExclusive": "3.20"}}
		])json");
		for (const auto& patch : invalidMarkers) {
			auto invalid = CompatiblePreset();
			invalid["Preset Compatibility"].merge_patch(patch);
			reject(invalid);
		}
		for (const bool marked : { false, true }) {
			auto document = marked ? CompatiblePreset() : Json::object();
			auto recoverable = document;
			recoverable["Disable at Boot"] = Json::array();
			auto draft = recoverable;
			std::string error;
			assert(PresetCompatibility::PrepareUserSave(draft, "CSX 3.21.0-VR", false, error) && draft == recoverable);
			assert(PresetCompatibility::PrepareUserSave(draft, "CSX 3.21.0-VR", true, error) && draft.at("Disable at Boot") == Json::object());
			if (marked)
				reject(recoverable, "CSX 3.21.0-SE");
			recoverable["General"] = false;
			reject(recoverable);
			for (const auto& patch : { Json{ { "Menu", Json::array() } }, Json{ { "Visuals", false } },
					 Json{ { "Adaptive Balance", nullptr } }, Json{ { "Upscaling", "invalid" } },
					 Json{ { "Presets", { { "csxLookSchema", 2 } } } }, Json{ { "Performance Profiles", { { "version", 3 } } } },
					 Json{ { "Version", 42 } } }) {
				auto invalid = document;
				invalid.update(patch);
				reject(invalid);
			}
			document["Performance Profiles"] = { { "version", 1 }, { "base", "Quality" }, { "choices", Json::object() } };
			document["CS Editor"] = { { "unknown", 0 } };
			document["Adaptive Brightness"] = { { "enabled", false } };
			document["Unknown extension"] = { false, 0, nullptr };
			const auto original = document;
			assert(PresetCompatibility::Evaluate(document, "CSX 3.21.0-VR").ShouldApply() && document == original);
			document["CS Editor"] = nullptr;
			assert(PresetCompatibility::Evaluate(document, "CSX 3.21.0-VR").ShouldApply());
		}
		reject(Json::array());
		reject(Json(nullptr));
		{
			constexpr auto runtime = "VR";
			const auto label = std::string("CSX 3.21.2-") + runtime;
			const auto next = std::string("CSX 3.21.3-") + runtime;
			for (const auto revision : { 1u, 40u, 41u }) {
				Json saved{ { "Settings Format", { { "version", 1u }, { "settingsRevision", revision }, { "runtime", runtime } } },
					{ "Presets", { { "csxLookSchema", 1 }, { "csxProfiles", { { "", { { "manualEdits", { { "Skylighting", { { "MinDiffuseVisibility", .35 } } } } } } } } } } },
					{ "Performance Profiles", { { "version", 2 }, { "base", "Quality" }, { "choices", { { "features", { { "Wetterness", false } } } } }, { "settings", Json::object() } } },
					{ "Upscaling", { { "upscaleMethod", 2 }, { "qualityMode", 1 } } },
					{ "Unavailable Feature", { { "enabled", false }, { "custom", 0 } } } };
				assert(PresetCompatibility::Evaluate(saved, label).ShouldApply());
				assert(PresetCompatibility::NeedsUserMigration(saved) == (revision != PresetCompatibility::kSettingsContractRevision));
				auto expected = saved;
				expected["Settings Format"]["settingsRevision"] = PresetCompatibility::kSettingsContractRevision;
				expected["Version"] = label;
				std::string error;
				assert(PresetCompatibility::PrepareUserSave(saved, label, true, error) && saved == expected);
				assert(!PresetCompatibility::NeedsUserMigration(saved));
				assert(PresetCompatibility::Evaluate(saved, next).ShouldApply());
				assert(PresetCompatibility::PrepareUserSave(saved, next, false, error) && saved == expected);
				expected["Version"] = next;
				assert(PresetCompatibility::PrepareUserSave(saved, next, true, error) && saved == expected);
				assert(PresetCompatibility::Evaluate(saved, label).ShouldApply());
				saved["Disable at Boot"] = false;
				assert(PresetCompatibility::NeedsUserMigration(saved));
				expected["Disable at Boot"] = Json::object();
				assert(PresetCompatibility::PrepareUserSave(saved, next, true, error) && saved == expected);
				assert(!PresetCompatibility::NeedsUserMigration(saved));
			}
		}
	}

}

int main()
{
	using PresetCompatibility::Disposition;
	VerifyLegacySettingsFormats();
	LegacyPresetFixtures::ForEach([](const auto&, const nlohmann::json& preset, const auto& fixture) {
		const auto& marker = preset.at("Preset Compatibility");
		assert(marker.at("presetId") == fixture.at("presetId"));
		assert(marker.at("settingsContract").at("revision") == fixture.at("revision"));
		for (const auto label : { "CSX 3.21.1-VR", "CSX 3.22.0-VR", "CSX 4.0.0-VR" }) {
			assert(PresetCompatibility::Evaluate(preset, label).disposition == Disposition::kCompatible);
			auto saved = preset;
			std::string error;
			assert(PresetCompatibility::PrepareUserSave(saved, label, false, error) && saved == preset);
			assert(PresetCompatibility::PrepareUserSave(saved, label, true, error));
			auto expected = preset;
			expected["Preset Source"] = marker;
			expected.erase("Preset Compatibility");
			expected["Version"] = label;
			expected["Settings Format"] = { { "version", 1u }, { "settingsRevision", PresetCompatibility::kSettingsContractRevision }, { "runtime", "VR" } };
			assert(saved == expected);
			assert(!PresetCompatibility::NeedsUserMigration(saved));
			assert(PresetCompatibility::Evaluate(saved, label).ShouldApply());
			assert(PresetCompatibility::PrepareUserSave(saved, label, true, error) && saved == expected);
		}
		for (const auto label : { "CSX 3.20.0-VR", "CSX 3.21.1-SE", "CSX 3.21.1-AE" }) {
			assert(!PresetCompatibility::Evaluate(preset, label).ShouldApply());
			auto saved = preset;
			std::string error;
			assert(!PresetCompatibility::PrepareUserSave(saved, label, true, error) && saved == preset);
		}
	});

	const auto unmarked = PresetCompatibility::Evaluate(nlohmann::json::object(), "CSX 3.21.0-VR");
	assert(unmarked.disposition == Disposition::kUnmarked);
	assert(unmarked.ShouldApply());

	const auto compatible = PresetCompatibility::Evaluate(CompatiblePreset(), "CSX 3.21.0-VR");
	assert(compatible.disposition == Disposition::kCompatible);
	assert(compatible.ShouldApply());
	assert(compatible.presetId == "csx-unified-balanced");

	// The shipped 3.20.1 preset used revision 14 and a 3.20-to-3.21 range.
	auto legacyUser = CompatiblePreset();
	legacyUser["Version"] = "CSX 3.20.1-VR";
	auto& legacyMarker = legacyUser["Preset Compatibility"];
	legacyMarker["presetVersion"] = "d2026.10.15.1";
	legacyMarker["settingsContract"]["revision"] = 14u;
	legacyMarker["target"]["minimumVersion"] = "3.20";
	legacyMarker["target"]["maximumVersionExclusive"] = "3.21";
	legacyUser["Adaptive Balance"] = { { "enabled", false }, { "globalProfile", { { "brightness", 0.73 } } } };
	legacyUser["Unavailable Feature"] = { { "enabled", false }, { "customValue", 0 } };
	const auto originalUser = legacyUser;
	std::string saveError;
	assert(PresetCompatibility::Evaluate(legacyUser, "CSX 3.21.0-VR").ShouldApply());
	assert(PresetCompatibility::PrepareUserSave(legacyUser, "CSX 3.21.0-VR", false, saveError));
	assert(legacyUser == originalUser && saveError.empty());
	assert(PresetCompatibility::PrepareUserSave(legacyUser, "CSX 3.21.0-VR", true, saveError));
	auto expectedUser = originalUser;
	expectedUser["Preset Source"] = expectedUser["Preset Compatibility"];
	expectedUser.erase("Preset Compatibility");
	expectedUser["Version"] = "CSX 3.21.0-VR";
	expectedUser["Settings Format"] = { { "version", 1u }, { "settingsRevision", PresetCompatibility::kSettingsContractRevision }, { "runtime", "VR" } };
	assert(legacyUser == expectedUser);
	assert(PresetCompatibility::Evaluate(legacyUser, "CSX 3.21.0-VR").disposition == Disposition::kUnmarked);
	assert(PresetCompatibility::PrepareUserSave(legacyUser, "CSX 3.21.0-VR", true, saveError));
	assert(legacyUser == expectedUser);
	auto unmarkedLegacy = originalUser;
	unmarkedLegacy.erase("Preset Compatibility");
	assert(PresetCompatibility::PrepareUserSave(unmarkedLegacy, "CSX 3.21.0-VR", true, saveError));
	auto expectedUnmarked = expectedUser;
	expectedUnmarked.erase("Preset Source");
	assert(unmarkedLegacy == expectedUnmarked);
	assert(!PresetCompatibility::NeedsUserMigration(legacyUser));
	assert(PresetCompatibility::Evaluate(legacyUser, "CSX 3.22.0-VR").ShouldApply());
	assert(!PresetCompatibility::Evaluate(legacyUser, "CSX 3.21.0-SE").ShouldApply());
	for (const auto& invalid : { nlohmann::json(nullptr), nlohmann::json(-1), nlohmann::json(1.0),
			 nlohmann::json(PresetCompatibility::kSettingsContractRevision + 1u), nlohmann::json(std::uint64_t{ 1 } << 32) }) {
		auto future = legacyUser;
		future["Settings Format"]["settingsRevision"] = invalid;
		const auto original = future;
		assert(!PresetCompatibility::PrepareUserSave(future, "CSX 3.21.0-VR", true, saveError) && future == original);
	}
	for (const auto runtime : { "SE", "AE" }) {
		auto foreign = legacyUser;
		foreign["Settings Format"]["runtime"] = runtime;
		foreign["Performance Overlay"]["ShowPostFGFrameTimeGraph"] = true;
		const auto original = foreign;
		assert(!PresetCompatibility::PrepareUserSave(foreign, "CSX 3.21.0-VR", true, saveError));
		assert(foreign == original && !saveError.empty());
	}
	for (const auto runtime : { "CSX 3.21.0-SE", "CSX 3.21.0-AE" }) {
		auto rejectedUser = originalUser;
		assert(!PresetCompatibility::PrepareUserSave(rejectedUser, runtime, true, saveError));
		assert(rejectedUser == originalUser && !saveError.empty());
	}
	auto futureUser = CompatiblePreset();
	futureUser["Preset Compatibility"]["settingsContract"]["revision"] = PresetCompatibility::kSettingsContractRevision + 1;
	const auto beforeFutureSave = futureUser;
	assert(!PresetCompatibility::PrepareUserSave(futureUser, "CSX 3.21.0-VR", true, saveError));
	assert(futureUser == beforeFutureSave && !saveError.empty());
	auto malformedUser = nlohmann::json::array();
	assert(!PresetCompatibility::PrepareUserSave(malformedUser, "CSX 3.21.0-VR", true, saveError));
	assert(malformedUser.is_array() && !saveError.empty());
	for (const bool fullSave : { false, true }) {
		for (const auto& invalidMarker : { nlohmann::json(nullptr), nlohmann::json::array(), nlohmann::json::object() }) {
			auto invalidUser = originalUser;
			invalidUser["Preset Compatibility"] = invalidMarker;
			const auto beforeInvalidSave = invalidUser;
			assert(!PresetCompatibility::PrepareUserSave(invalidUser, "CSX 3.21.0-VR", fullSave, saveError));
			assert(invalidUser == beforeInvalidSave && !saveError.empty());
		}
	}

	const auto older = PresetCompatibility::Evaluate(CompatiblePreset(), "CSX 3.18-VR");
	assert(older.disposition == Disposition::kRejected);
	assert(!older.ShouldApply());
	assert(older.message.find("csx-unified-balanced") != std::string::npos &&
		   older.message.find("d2026.08.30.2") != std::string::npos && older.message.find("CSX 3.18-VR") != std::string::npos);

	const auto newer = PresetCompatibility::Evaluate(CompatiblePreset(), "CSX 3.22.0-VR");
	assert(newer.ShouldApply());
	for (const auto label : { "CSX 3.21.x-VR", "CSX 3.21.0.1-VR", "CSX 3.21.-VR", "CSX 3.21.4294967296-VR" }) {
		assert(!PresetCompatibility::Evaluate(CompatiblePreset(), label).ShouldApply());
	}
	auto invalidRange = CompatiblePreset();
	invalidRange["Preset Compatibility"]["target"]["minimumVersion"] = "3.19.0";
	assert(!PresetCompatibility::Evaluate(invalidRange, "CSX 3.21.0-VR").ShouldApply());

	auto wrongTarget = CompatiblePreset();
	wrongTarget["Preset Compatibility"]["target"]["runtime"] = "SE";
	const auto wrongRuntime = PresetCompatibility::Evaluate(wrongTarget, "CSX 3.21.0-VR");
	assert(wrongRuntime.disposition == Disposition::kRejected);
	assert(wrongRuntime.message.find("SE runtime") != std::string::npos && wrongRuntime.message.find("requires VR") != std::string::npos);

	auto futureContract = CompatiblePreset();
	futureContract["Preset Compatibility"]["contractVersion"] = 2u;
	const auto unsupported = PresetCompatibility::Evaluate(futureContract, "CSX 3.21.0-VR");
	assert(unsupported.disposition == Disposition::kRejected);

	auto malformed = CompatiblePreset();
	malformed["Preset Compatibility"]["target"].erase("maximumVersionExclusive");
	const auto invalid = PresetCompatibility::Evaluate(malformed, "CSX 3.21.0-VR");
	assert(invalid.disposition == Disposition::kRejected);

	auto previousSettings = CompatiblePreset();
	previousSettings["Preset Compatibility"]["presetId"] = "another-preset";
	previousSettings["Preset Compatibility"]["settingsContract"]["revision"] = PresetCompatibility::kSettingsContractRevision - 1;
	assert(PresetCompatibility::Evaluate(previousSettings, "CSX 3.21.0-VR").ShouldApply());

	auto futureSettings = CompatiblePreset();
	futureSettings["Preset Compatibility"]["settingsContract"]["revision"] = PresetCompatibility::kSettingsContractRevision + 1;
	const auto unsupportedSettings = PresetCompatibility::Evaluate(futureSettings, "CSX 3.21.0-VR");
	assert(unsupportedSettings.disposition == Disposition::kRejected);
	for (const auto key : { "contractVersion", "revision" }) {
		auto oversized = CompatiblePreset();
		auto& marker = oversized["Preset Compatibility"];
		if (std::string_view(key) == "contractVersion")
			marker[key] = (std::uint64_t{ 1 } << 32) + PresetCompatibility::kContractVersion;
		else
			marker["settingsContract"][key] = (std::uint64_t{ 1 } << 32) + PresetCompatibility::kSettingsContractRevision;
		assert(!PresetCompatibility::Evaluate(oversized, "CSX 3.21.0-VR").ShouldApply());
	}

	auto invalidSourceHash = CompatiblePreset();
	invalidSourceHash["Preset Compatibility"]["settingsContract"]["sourceTreeSha256"] = std::string(64, 'Z');
	const auto malformedSourceHash = PresetCompatibility::Evaluate(invalidSourceHash, "CSX 3.21.0-VR");
	assert(malformedSourceHash.disposition == Disposition::kRejected);

	PresetCompatibility::Publish(compatible);
	const auto published = PresetCompatibility::GetPublished();
	assert(published.disposition == Disposition::kCompatible);
	assert(PresetCompatibility::ToJson(published).at("shouldApply").get<bool>());
}
