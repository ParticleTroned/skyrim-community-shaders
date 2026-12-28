#include "PresetCompatibility.h"
#include "Menu/PerformanceProfiles.h"
#include "Presets/LookProfileState.h"
#include "SettingsMigrations.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <charconv>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace
{
	struct Version
	{
		std::uint32_t major{ 0 };
		std::uint32_t minor{ 0 };
		std::string runtime;

		auto operator<=>(const Version&) const = default;
	};

	std::mutex g_evaluationMutex;
	PresetCompatibility::Evaluation g_evaluation;

	std::optional<std::uint32_t> ParseComponent(std::string_view a_value)
	{
		if (a_value.empty())
			return std::nullopt;

		std::uint32_t result = 0;
		const auto parsed = std::from_chars(a_value.data(), a_value.data() + a_value.size(), result);
		if (parsed.ec != std::errc{} || parsed.ptr != a_value.data() + a_value.size())
			return std::nullopt;
		return result;
	}

	std::optional<Version> ParseVersion(std::string_view a_value, bool a_requireRuntime)
	{
		if (a_value.starts_with("CSX ")) {
			if (!a_requireRuntime)
				return std::nullopt;
			a_value.remove_prefix(4);
		}

		std::string_view runtime;
		if (const auto separator = a_value.find('-'); separator != std::string_view::npos) {
			if (!a_requireRuntime)
				return std::nullopt;
			runtime = a_value.substr(separator + 1);
			a_value = a_value.substr(0, separator);
		}
		if (a_requireRuntime && runtime.empty())
			return std::nullopt;

		const auto dot = a_value.find('.');
		if (dot == std::string_view::npos)
			return std::nullopt;
		if (const auto patchDot = a_value.find('.', dot + 1); patchDot != std::string_view::npos) {
			if (!a_requireRuntime || !ParseComponent(a_value.substr(patchDot + 1)))
				return std::nullopt;
			a_value = a_value.substr(0, patchDot);
		}
		const auto major = ParseComponent(a_value.substr(0, dot));
		const auto minor = ParseComponent(a_value.substr(dot + 1));
		if (!major || !minor)
			return std::nullopt;

		return Version{ *major, *minor, std::string(runtime) };
	}

	std::string ValidateSettingsFormat(const nlohmann::json& settings)
	{
		if (!settings.is_object())
			return "Settings must be a JSON object.";
		if (const auto version = settings.find("Version"); version != settings.end() && !version->is_string())
			return "Settings Version must be a string.";
		// Disable at Boot can safely inherit defaults when its container is malformed.
		const std::string_view objectSections[]{ "Menu", "General", "Advanced", "Replace Original Shaders",
			"Performance Selection", "Upscaling", "VR", "Reverse Z", SettingsMigrations::kEditorSettingsName,
			SettingsMigrations::kLegacyEditorSettingsName, SettingsMigrations::kAdaptiveBalanceSettingsName,
			SettingsMigrations::kLegacyAdaptiveBalanceSettingsName, SettingsMigrations::kLegacyAdaptiveBrightnessSettingsName,
			SettingsMigrations::kCSUtilitySettingsName, SettingsMigrations::kOSUtilitySettingsName };
		for (const auto section : objectSections) {
			const auto value = settings.find(section);
			if (value == settings.end() || value->is_object())
				continue;
			// The editor has no serialized settings; shipped presets contain null.
			if (value->is_null() && (section == SettingsMigrations::kEditorSettingsName || section == SettingsMigrations::kLegacyEditorSettingsName))
				continue;
			return std::format("Settings section '{}' must be an object before it can be loaded or converted.", section);
		}
		std::string error;
		if (!Presets::ValidateSavedLookSchema(settings, error))
			return error;
		if (const auto profile = settings.find("Performance Profiles"); profile != settings.end() && !PerformanceProfiles::UserProfile::Validate(*profile))
			return "The saved performance profile format is invalid or unsupported.";
		return {};
	}

	bool IsSha256(std::string_view a_value)
	{
		if (a_value.size() != 64)
			return false;
		for (const auto character : a_value) {
			if (!std::isxdigit(static_cast<unsigned char>(character)))
				return false;
		}
		return true;
	}

	PresetCompatibility::Evaluation Reject(
		PresetCompatibility::Evaluation&& a_evaluation,
		std::string a_message)
	{
		a_evaluation.disposition = PresetCompatibility::Disposition::kRejected;
		a_evaluation.message = std::move(a_message);
		return std::move(a_evaluation);
	}
}

PresetCompatibility::Evaluation PresetCompatibility::Evaluate(
	const nlohmann::json& a_settings,
	std::string_view a_currentVersionLabel)
{
	Evaluation evaluation;
	evaluation.currentVersion = std::string(a_currentVersionLabel);
	if (const auto error = ValidateSettingsFormat(a_settings); !error.empty())
		return Reject(std::move(evaluation), error);
	if (const auto format = a_settings.find(kUserFormatKey); format != a_settings.end()) {
		const auto current = ParseVersion(a_currentVersionLabel, true);
		if (!format->is_object() || !format->contains("version") || !(*format)["version"].is_number_unsigned() ||
			(*format)["version"].get<std::uint64_t>() != kUserFormatVersion ||
			!format->contains("settingsRevision") || !(*format)["settingsRevision"].is_number_unsigned() ||
			(*format)["settingsRevision"].get<std::uint64_t>() == 0 ||
			(*format)["settingsRevision"].get<std::uint64_t>() > kSettingsContractRevision ||
			!current || format->value("runtime", nlohmann::json{}) != current->runtime)
			return Reject(std::move(evaluation), "Saved settings format or runtime is not supported by this build.");
		evaluation.settingsContractRevision = (*format)["settingsRevision"].get<std::uint32_t>();
		evaluation.targetRuntime = current->runtime;
	}

	const auto contractIt = a_settings.find(kSettingsKey);
	if (contractIt == a_settings.end()) {
		evaluation.message = a_settings.contains(kUserFormatKey) ?
		                         "User-owned settings accepted; source preset metadata is retained only as provenance." :
		                         "Settings file has no preset compatibility marker; accepted as a legacy or user-authored configuration.";
		return evaluation;
	}
	if (!contractIt->is_object())
		return Reject(std::move(evaluation), "Preset compatibility marker must be a JSON object.");

	const auto& contract = *contractIt;
	const auto contractVersionIt = contract.find("contractVersion");
	if (contractVersionIt == contract.end() || !contractVersionIt->is_number_unsigned() ||
		contractVersionIt->get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max())
		return Reject(std::move(evaluation), "Preset compatibility contractVersion is missing or invalid.");
	evaluation.contractVersion = contractVersionIt->get<std::uint32_t>();
	if (evaluation.contractVersion != kContractVersion) {
		return Reject(
			std::move(evaluation),
			std::format(
				"Preset compatibility contract {} is not supported by this build (supported: {}).",
				evaluation.contractVersion,
				kContractVersion));
	}

	const auto readRequiredString = [&](std::string_view a_key, std::string& a_output) {
		const auto valueIt = contract.find(a_key);
		if (valueIt == contract.end() || !valueIt->is_string() || valueIt->get_ref<const std::string&>().empty())
			return false;
		a_output = valueIt->get<std::string>();
		return true;
	};
	if (!readRequiredString("presetId", evaluation.presetId) ||
		!readRequiredString("presetVersion", evaluation.presetVersion)) {
		return Reject(std::move(evaluation), "Preset compatibility identity is missing or invalid.");
	}

	const auto targetIt = contract.find("target");
	if (targetIt == contract.end() || !targetIt->is_object())
		return Reject(std::move(evaluation), "Preset compatibility target is missing or invalid.");
	const auto& target = *targetIt;
	const auto readTargetString = [&](std::string_view a_key, std::string& a_output) {
		const auto valueIt = target.find(a_key);
		if (valueIt == target.end() || !valueIt->is_string() || valueIt->get_ref<const std::string&>().empty())
			return false;
		a_output = valueIt->get<std::string>();
		return true;
	};
	if (!readTargetString("runtime", evaluation.targetRuntime) ||
		!readTargetString("minimumVersion", evaluation.minimumVersion) ||
		!readTargetString("maximumVersionExclusive", evaluation.maximumVersionExclusive)) {
		return Reject(std::move(evaluation), "Preset compatibility target range is missing or invalid.");
	}

	const auto settingsContractIt = contract.find("settingsContract");
	if (settingsContractIt == contract.end() || !settingsContractIt->is_object())
		return Reject(std::move(evaluation), "Preset settings contract is missing or invalid.");
	const auto revisionIt = settingsContractIt->find("revision");
	const auto sourceHashIt = settingsContractIt->find("sourceTreeSha256");
	if (revisionIt == settingsContractIt->end() || !revisionIt->is_number_unsigned() ||
		revisionIt->get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max() ||
		sourceHashIt == settingsContractIt->end() || !sourceHashIt->is_string()) {
		return Reject(std::move(evaluation), "Preset settings contract identity is missing or invalid.");
	}
	evaluation.settingsContractRevision = revisionIt->get<std::uint32_t>();
	evaluation.settingsContractSourceTreeSha256 = sourceHashIt->get<std::string>();

	if (!IsSha256(evaluation.settingsContractSourceTreeSha256))
		return Reject(std::move(evaluation), "Preset settings contract sourceTreeSha256 is invalid.");

	const auto current = ParseVersion(a_currentVersionLabel, true);
	const auto minimum = ParseVersion(evaluation.minimumVersion, false);
	const auto maximum = ParseVersion(evaluation.maximumVersionExclusive, false);
	if (!current)
		return Reject(std::move(evaluation), "This CSX build has an unrecognized version label; marked preset was not applied.");
	if (!minimum || !maximum || *minimum >= *maximum)
		return Reject(std::move(evaluation), "Preset compatibility version range is invalid.");
	if (current->runtime != evaluation.targetRuntime) {
		return Reject(
			std::move(evaluation),
			std::format(
				"Preset targets the {} runtime, but the loaded CSX build is {}.",
				evaluation.targetRuntime,
				current->runtime));
	}

	if (evaluation.settingsContractRevision == 0 || evaluation.settingsContractRevision > kSettingsContractRevision) {
		return Reject(
			std::move(evaluation),
			std::format(
				"Preset settings contract revision {} is invalid or newer than this build supports (latest: {}).",
				evaluation.settingsContractRevision,
				kSettingsContractRevision));
	}

	const Version currentWithoutRuntime{ current->major, current->minor, {} };
	if (currentWithoutRuntime < *minimum) {
		return Reject(
			std::move(evaluation),
			std::format(
				"Preset {} {} requires at least CSX {} {}; loaded build is {}.",
				evaluation.presetId,
				evaluation.presetVersion,
				evaluation.targetRuntime,
				evaluation.minimumVersion,
				evaluation.currentVersion));
	}

	evaluation.disposition = Disposition::kCompatible;
	evaluation.message = std::format(
		"Preset {} {} has a supported settings format for {}; older revisions use the existing settings conversions.",
		evaluation.presetId,
		evaluation.presetVersion,
		evaluation.currentVersion);
	return evaluation;
}

bool PresetCompatibility::NeedsUserMigration(const nlohmann::json& settings)
{
	const auto format = settings.find(kUserFormatKey);
	return SettingsMigrations::HasMalformedBootSettings(settings) ||
	       settings.contains(kSettingsKey) || format == settings.end() || !format->is_object() ||
	       format->value("version", nlohmann::json{}) != kUserFormatVersion ||
	       format->value("settingsRevision", nlohmann::json{}) != kSettingsContractRevision;
}

bool PresetCompatibility::PrepareUserSave(
	nlohmann::json& a_settings,
	std::string_view a_currentVersionLabel,
	bool a_migrate,
	std::string& o_error)
{
	o_error.clear();
	if (!a_settings.is_object()) {
		o_error = "Saved settings must be a JSON object.";
		return false;
	}
	const auto evaluation = Evaluate(a_settings, a_currentVersionLabel);
	if (!evaluation.ShouldApply()) {
		o_error = evaluation.message;
		return false;
	}
	if (a_migrate) {
		const auto current = ParseVersion(a_currentVersionLabel, true);
		if (!current) {
			o_error = "This CSX build has an unrecognized version label.";
			return false;
		}
		SettingsMigrations::NormalizeBootSettings(a_settings);
		if (const auto source = a_settings.find(kSettingsKey); source != a_settings.end())
			a_settings[std::string(kSourcePresetKey)] = *source;
		a_settings.erase(std::string(kSettingsKey));
		a_settings[std::string(kUserFormatKey)] = { { "version", kUserFormatVersion },
			{ "settingsRevision", kSettingsContractRevision }, { "runtime", current->runtime } };
		a_settings["Version"] = a_currentVersionLabel;
	}
	return true;
}

void PresetCompatibility::Publish(Evaluation a_evaluation)
{
	std::scoped_lock lock(g_evaluationMutex);
	g_evaluation = std::move(a_evaluation);
}

PresetCompatibility::Evaluation PresetCompatibility::GetPublished()
{
	std::scoped_lock lock(g_evaluationMutex);
	return g_evaluation;
}

std::string_view PresetCompatibility::GetDispositionName(Disposition a_disposition) noexcept
{
	switch (a_disposition) {
	case Disposition::kUnmarked:
		return "unmarked";
	case Disposition::kCompatible:
		return "compatible";
	case Disposition::kRejected:
		return "rejected";
	default:
		return "unknown";
	}
}

nlohmann::json PresetCompatibility::ToJson(const Evaluation& a_evaluation)
{
	return {
		{ "disposition", GetDispositionName(a_evaluation.disposition) },
		{ "shouldApply", a_evaluation.ShouldApply() },
		{ "contractVersion", a_evaluation.contractVersion },
		{ "presetId", a_evaluation.presetId },
		{ "presetVersion", a_evaluation.presetVersion },
		{ "targetRuntime", a_evaluation.targetRuntime },
		{ "minimumVersion", a_evaluation.minimumVersion },
		{ "maximumVersionExclusive", a_evaluation.maximumVersionExclusive },
		{ "settingsContractRevision", a_evaluation.settingsContractRevision },
		{ "settingsContractSourceTreeSha256", a_evaluation.settingsContractSourceTreeSha256 },
		{ "currentVersion", a_evaluation.currentVersion },
		{ "message", a_evaluation.message },
	};
}
