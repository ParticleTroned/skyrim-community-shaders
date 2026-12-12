#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace PresetCompatibility
{
	inline constexpr std::string_view kSettingsKey = "Preset Compatibility";
	inline constexpr std::string_view kUserFormatKey = "Settings Format";
	inline constexpr std::string_view kSourcePresetKey = "Preset Source";
	inline constexpr std::uint32_t kUserFormatVersion = 1;
	inline constexpr std::uint32_t kContractVersion = 1;
	inline constexpr std::uint32_t kSettingsContractRevision = 40;

	enum class Disposition
	{
		kUnmarked,
		kCompatible,
		kRejected
	};

	struct Evaluation
	{
		Disposition disposition{ Disposition::kUnmarked };
		std::uint32_t contractVersion{ 0 };
		std::string presetId;
		std::string presetVersion;
		std::string targetRuntime;
		std::string minimumVersion;
		std::string maximumVersionExclusive;
		std::uint32_t settingsContractRevision{ 0 };
		std::string settingsContractSourceTreeSha256;
		std::string currentVersion;
		std::string message;

		bool ShouldApply() const noexcept { return disposition != Disposition::kRejected; }
	};

	/** Validates readable settings formats and runtime requirements without mutating data or applying a preset-ID whitelist. */
	Evaluation Evaluate(const nlohmann::json& a_settings, std::string_view a_currentVersionLabel);

	/** Whether an explicit settings save needs a format upgrade and an original-file backup. */
	bool NeedsUserMigration(const nlohmann::json& settings);
	/** Validate saves; explicit feature/global saves record the current format and source provenance. */
	bool PrepareUserSave(nlohmann::json& a_settings, std::string_view a_currentVersionLabel, bool a_migrate, std::string& o_error);

	/** Publishes the last SettingsUser compatibility decision for diagnostics. */
	void Publish(Evaluation a_evaluation);

	/** Returns the last published SettingsUser compatibility decision. */
	Evaluation GetPublished();

	/** Returns a stable diagnostic name for a compatibility disposition. */
	std::string_view GetDispositionName(Disposition a_disposition) noexcept;

	/** Serializes a compatibility decision for diagnostic APIs. */
	nlohmann::json ToJson(const Evaluation& a_evaluation);
}
