#include "SettingsOverrideManager.h"
#include "FeatureSettingsScope.h"

#include "FeatureIssues.h"
#include "Features/LightLimitFix/ShadowCullingPolicy.h"
#include "SettingsMigrations.h"
#include "Util.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <new>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string_view>

using namespace SKSE;

namespace
{
	struct OverrideDirectoryEntry
	{
		std::filesystem::directory_entry entry;
		std::filesystem::path filename;
	};

	std::vector<OverrideDirectoryEntry> CollectOverrideEntries(const std::filesystem::path& directory)
	{
		std::vector<OverrideDirectoryEntry> entries;
		if (!std::filesystem::exists(directory))
			return entries;

		constexpr size_t maxEntries = 1000;
		for (const auto& entry : std::filesystem::directory_iterator(directory)) {
			// A truncated directory would choose providers by filesystem enumeration order.
			if (entries.size() == maxEntries)
				throw std::runtime_error("Override directory exceeds the 1000-entry limit");
			entries.push_back({ entry, entry.path().filename() });
		}
		std::ranges::sort(entries, {}, &OverrideDirectoryEntry::filename);
		return entries;
	}

	void MigrateOverrideSettings(json& layer, std::string_view feature)
	{
		if (feature.empty() || feature == "Global") {
			SettingsMigrations::MigrateWetternessRootLayer(layer);
			if (auto lightLimitFix = layer.find("Light Limit Fix"); lightLimitFix != layer.end())
				LightLimitFixDetail::ShadowCulling::MigrateLegacyOverride(*lightLimitFix);
		} else if (feature == "Wetterness") {
			SettingsMigrations::MigrateWetternessSettings(layer);
		} else if (feature == "LightLimitFix") {
			LightLimitFixDetail::ShadowCulling::MigrateLegacyOverride(layer);
		}
	}
	// Simple hash function for file contents
	std::string ComputeContentHash(const std::string& content)
	{
		std::hash<std::string> hasher;
		auto hash = hasher(content);
		std::ostringstream oss;
		oss << std::hex << hash;
		return oss.str();
	}

	bool IsLegacyUtilityFeature(const std::string& a_name)
	{
		return std::ranges::find(SettingsMigrations::kLegacyUtilityFeatureNames, a_name) != SettingsMigrations::kLegacyUtilityFeatureNames.end();
	}

	Util::FileHelpers::JsonFileReadResult ReadUserSettingsLayer(const std::filesystem::path& a_path, json& a_json, std::string& a_error)
	{
		using Result = Util::FileHelpers::JsonFileReadResult;
		std::error_code error;
		if (!std::filesystem::exists(a_path, error) && !error)
			return Result::NotFound;
		const auto size = std::filesystem::file_size(a_path, error);
		if (error || size == 0 || size > 1024 * 1024) {
			a_error = error ? error.message() : "User settings file has an invalid size";
			return Result::Error;
		}
		const auto result = Util::FileHelpers::ReadJsonFile(a_path, a_json, a_error);
		if (result == Result::Success && !a_json.is_object()) {
			a_error = "User settings must be an object";
			return Result::Error;
		}
		return result;
	}

	json CaptureMigratedUserValues(const json& a_current, const json& a_migrated)
	{
		json captured = a_migrated;
		for (auto& [key, value] : captured.items()) {
			const auto current = a_current.find(key);
			if (current == a_current.end())
				continue;
			value = value.is_object() && current->is_object() ? CaptureMigratedUserValues(*current, value) : *current;
		}
		return captured;
	}

	json CaptureUnprovidedUserValues(const json& a_current, const json& a_saved, const json& a_providers)
	{
		json captured = json::object();
		for (const auto& [key, value] : a_saved.items()) {
			const auto current = a_current.find(key);
			if (current == a_current.end())
				continue;
			const auto provider = a_providers.find(key);
			if (provider == a_providers.end()) {
				captured[key] = value.is_object() && current->is_object() ? CaptureMigratedUserValues(*current, value) : *current;
			} else if (value.is_object() && current->is_object() && provider->is_object()) {
				auto child = CaptureUnprovidedUserValues(*current, value, *provider);
				if (!child.empty())
					captured[key] = std::move(child);
			}
		}
		return captured;
	}

	json BuildUserOverride(const json& a_current, const json& a_override)
	{
		json userOverride = json::object();
		if (!a_current.is_object() || !a_override.is_object())
			return userOverride;

		for (const auto& [key, overrideValue] : a_override.items()) {
			if (!a_current.contains(key))
				continue;

			const auto& currentValue = a_current[key];
			if (currentValue.is_object() && overrideValue.is_object()) {
				json nestedOverride = BuildUserOverride(currentValue, overrideValue);
				if (!nestedOverride.empty())
					userOverride[key] = std::move(nestedOverride);
			} else if (currentValue.is_number() && overrideValue.is_number()) {
				const double current = currentValue.get<double>();
				const double overridden = overrideValue.get<double>();
				const double tolerance = std::max(1e-6, std::abs(overridden) * 1e-5);
				if (std::abs(current - overridden) > tolerance)
					userOverride[key] = currentValue;
			} else if (currentValue != overrideValue) {
				userOverride[key] = currentValue;
			}
		}

		return userOverride;
	}
}

size_t SettingsOverrideManager::DiscoverOverrides()
{
	if (!enabled) {
		return 0;
	}

	try {
		const auto overridesDir = GetOverridesDirectory();
		logger::info("Discovering override files in: {}", overridesDir.string());
		const auto entries = CollectOverrideEntries(overridesDir);
		std::vector<OverrideInfo> nextOverrides;
		std::unordered_map<std::string, std::vector<size_t>> nextFeatureOverrideMap;

		for (const auto& candidate : entries) {
			const auto& entry = candidate.entry;

			// Skip if not a regular file or not a JSON file
			if (!entry.is_regular_file() || entry.path().extension() != ".json") {
				continue;
			}

			// Check filename length to prevent overly long names
			std::string filename = candidate.filename.string();
			if (filename.length() > MAX_STRING_LENGTH) {
				logger::info("Skipping override file with overly long name: {}", filename.substr(0, 50) + "...");
				continue;
			}

			// Skip hidden files or files starting with special characters
			if (filename.empty() || filename[0] == '.' || filename[0] == '~') {
				logger::info("Skipping hidden/temporary file: {}", filename);
				continue;
			}

			std::error_code ec;
			auto fileSize = std::filesystem::file_size(entry.path(), ec);
			if (ec) {
				logger::info("Could not get size of override file, skipping: {}", entry.path().string());
				continue;
			}

			// Skip empty files or overly large files
			if (fileSize == 0) {
				logger::info("Skipping empty override file: {}", entry.path().string());
				continue;
			}

			constexpr size_t MAX_OVERRIDE_FILE_SIZE = 1024 * 1024;  // 1MB
			if (fileSize > MAX_OVERRIDE_FILE_SIZE) {
				logger::info("Skipping overly large override file ({}KB): {}", fileSize / 1024, entry.path().string());
				continue;
			}

			try {
				auto overrideInfo = LoadOverrideFile(entry.path());
				if (overrideInfo) {
					nextOverrides.push_back(std::move(*overrideInfo));
					const auto& override = nextOverrides.back();
					logger::info("Loaded override: {} for {}",
						override.modName,
						override.isGlobal ? "Global" : override.featureName);
				} else {
					// LoadOverrideFile returned nullptr, parse filename to report error
					auto [modName, featureName] = ParseOverrideFilename(filename);
					if (!modName.empty()) {
						ReportOverrideFailure(modName, featureName, "File could not be loaded or parsed");
					}
				}
			} catch (const std::bad_alloc&) {
				throw;
			} catch (const std::exception& e) {
				logger::info("Error loading override file {}: {}", entry.path().string(), e.what());

				// Report to Feature Issues
				auto [modName, featureName] = ParseOverrideFilename(filename);
				if (!modName.empty()) {
					ReportOverrideFailure(modName, featureName, e.what());
				}
				continue;
			}
		}

		// Build indices in final filename order so primary and routed layers share one source record.
		for (size_t index = 0; index < nextOverrides.size(); ++index) {
			const auto& override = nextOverrides[index];
			if (override.isGlobal)
				continue;
			if (!override.featureName.empty() && override.featureName.length() <= MAX_STRING_LENGTH) {
				nextFeatureOverrideMap[override.featureName].push_back(index);
			} else {
				logger::info("Override has invalid feature name, skipping feature mapping: {}", override.modName);
			}
			for (const auto& [targetFeature, targetData] : override.routedFeatureData) {
				if (targetData.empty())
					continue;
				if (!targetFeature.empty() && targetFeature.length() <= MAX_STRING_LENGTH) {
					nextFeatureOverrideMap[targetFeature].push_back(index);
				} else {
					logger::info("Override has invalid routed feature name, skipping feature mapping: {}", override.modName);
				}
			}
		}

		json nextLegacyUtilityUserPatch = json::object();
		overrides.swap(nextOverrides);
		featureOverrideMap.swap(nextFeatureOverrideMap);
		pendingLegacyUtilityUserSources.clear();
		pendingLegacyUtilityUserPatch.swap(nextLegacyUtilityUserPatch);
		discovered = true;
		discoveryFailed = false;
		logger::info("Discovered {} override files ({} entries processed)", overrides.size(), entries.size());
	} catch (const std::exception& e) {
		discoveryFailed = true;
		logger::warn("Override discovery failed; retaining {} previously discovered files: {}", overrides.size(), e.what());
	}

	return overrides.size();
}

size_t SettingsOverrideManager::ApplyOverrides(const std::string& featureName, json& featureJson)
{
	if (!enabled || !discovered) {
		return 0;
	}

	size_t appliedCount = 0;

	auto it = featureOverrideMap.find(featureName);
	if (it != featureOverrideMap.end()) {
		for (size_t index : it->second) {
			const auto& override = overrides[index];
			const json* overrideData = nullptr;
			if (override.featureName == featureName) {
				overrideData = &override.overrideData;
			} else if (const auto routedIt = override.routedFeatureData.find(featureName); routedIt != override.routedFeatureData.end()) {
				overrideData = &routedIt->second;
			}

			if (override.enabled && overrideData && !overrideData->empty()) {
				try {
					if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName &&
						SettingsMigrations::HasForcedLegacyWaterAppearance(*overrideData))
						SettingsMigrations::ClearExplicitAdaptiveBalanceWaterProfiles(featureJson);
					MergeJson(featureJson, *overrideData);
					appliedCount++;
					logger::info("Applied override from {} to {}", override.modName, featureName);
				} catch (const std::exception& e) {
					logger::info("Failed to apply override from {} to {}: {}",
						override.modName, featureName, e.what());

					// Report application failure to Feature Issues
					ReportOverrideFailure(override.modName, featureName, "Failed to apply override: " + std::string(e.what()));
				}
			}
		}
	}

	return appliedCount;
}

size_t SettingsOverrideManager::ApplyGlobalOverrides(json& mainJson)
{
	if (!enabled || !discovered) {
		return 0;
	}

	size_t appliedCount = 0;

	for (const auto& override : overrides) {
		if (override.isGlobal && override.enabled) {
			try {
				if (auto adaptiveIt = override.overrideData.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
					adaptiveIt != override.overrideData.end() && SettingsMigrations::HasForcedLegacyWaterAppearance(*adaptiveIt)) {
					if (auto targetAdaptiveIt = mainJson.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
						targetAdaptiveIt != mainJson.end())
						SettingsMigrations::ClearExplicitAdaptiveBalanceWaterProfiles(*targetAdaptiveIt);
				}
				MergeJson(mainJson, override.overrideData);
				appliedCount++;
				logger::info("Applied global override from {}", override.modName);
			} catch (const std::exception& e) {
				logger::info("Failed to apply global override from {}: {}",
					override.modName, e.what());

				// Report application failure to Feature Issues
				ReportOverrideFailure(override.modName, "", "Failed to apply global override: " + std::string(e.what()));
			}
		}
	}

	return appliedCount;
}

std::vector<const SettingsOverrideManager::OverrideInfo*> SettingsOverrideManager::GetFeatureOverrides(const std::string& featureName) const
{
	std::vector<const OverrideInfo*> result;

	auto it = featureOverrideMap.find(featureName);
	if (it != featureOverrideMap.end()) {
		for (size_t index : it->second) {
			result.push_back(&overrides[index]);
		}
	}

	return result;
}

bool SettingsOverrideManager::HasFeatureOverrides(const std::string& featureName) const
{
	if (!enabled || !discovered) {
		return false;
	}

	auto it = featureOverrideMap.find(featureName);
	return it != featureOverrideMap.end() && !it->second.empty();
}

size_t SettingsOverrideManager::ReapplyFeatureOverrides(const std::string& featureName, json& featureJson)
{
	// Reuse ApplyOverrides - same logic, just different use case
	return ApplyOverrides(featureName, featureJson);
}

void SettingsOverrideManager::SetOverrideEnabled(const std::string& modName, const std::string& featureName, bool isEnabled)
{
	for (auto& override : overrides) {
		if (override.modName == modName &&
			((featureName.empty() && override.isGlobal) ||
				override.featureName == featureName ||
				override.routedFeatureData.contains(featureName))) {
			override.enabled = isEnabled;
			logger::info("{} override from {} for {}",
				isEnabled ? "Enabled" : "Disabled",
				modName,
				featureName.empty() ? "Global" : featureName);
			break;
		}
	}
}

void SettingsOverrideManager::RefreshOverrides()
{
	DiscoverOverrides();
}

std::filesystem::path SettingsOverrideManager::GetOverridesDirectory() const
{
	return Util::PathHelpers::GetOverridesPath();
}

json SettingsOverrideManager::LoadAppliedOverridesTracking() const
{
	json appliedOverrides;
	try {
		auto trackingPath = GetAppliedOverridesTrackingPath();

		// Check if file exists and is reasonable size
		std::error_code ec;
		if (!std::filesystem::exists(trackingPath, ec)) {
			logger::info("Applied overrides tracking file does not exist yet: {}", trackingPath.string());
			return appliedOverrides;
		}

		auto fileSize = std::filesystem::file_size(trackingPath, ec);
		if (ec) {
			logger::info("Could not get size of applied overrides tracking file: {}", trackingPath.string());
			return appliedOverrides;
		}

		// Limit tracking file size to prevent abuse
		constexpr size_t MAX_TRACKING_FILE_SIZE = 10 * 1024 * 1024;  // 10MB
		if (fileSize > MAX_TRACKING_FILE_SIZE) {
			logger::info("Applied overrides tracking file too large ({}KB), ignoring: {}", fileSize / 1024, trackingPath.string());
			return appliedOverrides;
		}

		std::ifstream file(trackingPath);
		if (file.is_open()) {
			try {
				file >> appliedOverrides;

				// Validate the loaded JSON structure
				if (!appliedOverrides.is_object()) {
					logger::info("Applied overrides tracking file contains invalid data structure, resetting");
					appliedOverrides = json::object();
				} else {
					// Validate each tracking entry - must be string hash with "_hash" key suffix
					auto it = appliedOverrides.begin();
					while (it != appliedOverrides.end()) {
						const std::string& key = it.key();
						const auto& value = it.value();

						// Valid format: simple string hash for "_hash" keys
						if (key.ends_with("_hash") && value.is_string()) {
							++it;
							continue;
						}

						// Invalid entry
						logger::info("Invalid tracking entry for '{}', removing", key);
						it = appliedOverrides.erase(it);
					}
				}
			} catch (const json::parse_error& e) {
				logger::info("Parse error in applied overrides tracking file: {} at byte {}", e.what(), e.byte);
				appliedOverrides = json::object();
			} catch (const json::exception& e) {
				logger::info("JSON error reading applied overrides tracking file: {}", e.what());
				appliedOverrides = json::object();
			}
		}
	} catch (const std::filesystem::filesystem_error& e) {
		logger::info("Filesystem error loading applied overrides tracking: {}", e.what());
	} catch (const std::exception& e) {
		logger::info("Error loading applied overrides tracking: {}", e.what());
	}
	return appliedOverrides;
}

bool SettingsOverrideManager::SaveAppliedOverridesTracking(const json& appliedOverrides) const
{
	try {
		// Validate input data
		if (!appliedOverrides.is_object()) {
			logger::warn("Cannot save applied overrides tracking - invalid data type");
			return false;
		}

		auto trackingPath = GetAppliedOverridesTrackingPath();

		// Create a backup of existing file before overwriting
		std::error_code ec;
		if (std::filesystem::exists(trackingPath, ec) && !ec) {
			auto backupPath = trackingPath;
			backupPath += ".backup";
			std::filesystem::copy_file(trackingPath, backupPath,
				std::filesystem::copy_options::overwrite_existing, ec);
			if (ec) {
				logger::info("Could not create backup of tracking file: {}", ec.message());
			}
		}

		std::string writeError;
		if (!Util::FileHelpers::WriteTextFileAtomic(trackingPath, appliedOverrides.dump(1), writeError)) {
			logger::warn(
				"Failed to save applied overrides tracking file {}: {}",
				trackingPath.string(), writeError);
			return false;
		}

		return true;
	} catch (const std::filesystem::filesystem_error& e) {
		logger::warn("Filesystem error saving applied overrides tracking: {}", e.what());
	} catch (const std::exception& e) {
		logger::warn("Error saving applied overrides tracking: {}", e.what());
	}
	return false;
}

std::filesystem::path SettingsOverrideManager::GetAppliedOverridesTrackingPath() const
{
	return Util::PathHelpers::GetAppliedOverridesPath();
}

std::unique_ptr<SettingsOverrideManager::OverrideInfo> SettingsOverrideManager::LoadOverrideFile(const std::filesystem::path& filePath)
{
	try {
		// Check file size to prevent loading extremely large files
		std::error_code ec;
		auto fileSize = std::filesystem::file_size(filePath, ec);
		if (ec) {
			logger::info("Could not get file size for override file: {}", filePath.string());
			return nullptr;
		}

		// Limit file size to 1MB to prevent abuse
		constexpr size_t MAX_OVERRIDE_FILE_SIZE = 1024 * 1024;
		if (fileSize > MAX_OVERRIDE_FILE_SIZE) {
			logger::info("Override file too large ({}KB, max 1MB): {}", fileSize / 1024, filePath.string());
			return nullptr;
		}

		std::ifstream file(filePath);
		if (!file.is_open()) {
			logger::info("Could not open override file: {}", filePath.string());
			return nullptr;
		}

		// Read entire file content for hash computation
		std::string fileContent;
		fileContent.reserve(static_cast<size_t>(fileSize));
		fileContent.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		file.close();

		// Validate file content is not empty
		if (fileContent.empty()) {
			logger::info("Override file is empty: {}", filePath.string());
			return nullptr;
		}

		// Parse JSON from content with error handling
		json overrideJson;
		try {
			overrideJson = json::parse(fileContent);
		} catch (const json::parse_error& e) {
			logger::info("JSON parse error in override file {}: {} at byte {}",
				filePath.string(), e.what(), e.byte);
			return nullptr;
		} catch (const json::exception& e) {
			logger::info("JSON error in override file {}: {}", filePath.string(), e.what());
			return nullptr;
		}

		// Validate override format and data types
		if (!ValidateOverrideFormat(overrideJson, filePath.string())) {
			logger::info("Invalid override file format: {}", filePath.string());
			return nullptr;
		}

		if (!ValidateJsonDataTypes(overrideJson, "", filePath.string())) {
			logger::info("Invalid data types in override file: {}", filePath.string());
			return nullptr;
		}

		auto overrideInfo = std::make_unique<OverrideInfo>();

		auto [modName, featureName] = ParseOverrideFilename(filePath.filename().string());

		// Validate mod name and feature name
		if (modName.empty() || modName.length() > MAX_STRING_LENGTH) {
			logger::info("Invalid mod name in override file: {}", filePath.string());
			return nullptr;
		}

		if (!featureName.empty() && featureName.length() > MAX_STRING_LENGTH) {
			logger::info("Invalid feature name in override file: {}", filePath.string());
			return nullptr;
		}

		overrideInfo->modName = modName;
		overrideInfo->featureName = featureName;
		overrideInfo->filePath = filePath.string();
		overrideInfo->isGlobal = featureName.empty();
		overrideInfo->fileHash = ComputeContentHash(fileContent);

		// Extract and validate metadata if present
		if (overrideJson.contains("_metadata") && overrideJson["_metadata"].is_object()) {
			const auto& metadata = overrideJson["_metadata"];

			try {
				if (metadata.contains("version") && metadata["version"].is_string()) {
					std::string version = metadata["version"];
					if (version.length() <= MAX_STRING_LENGTH) {
						overrideInfo->version = version;
					} else {
						logger::info("Version string too long in override file: {}", filePath.string());
					}
				}

				if (metadata.contains("description") && metadata["description"].is_string()) {
					std::string description = metadata["description"];
					if (description.length() <= MAX_STRING_LENGTH) {
						overrideInfo->description = description;
					} else {
						logger::info("Description string too long in override file: {}", filePath.string());
					}
				}

				if (metadata.contains("enabled") && metadata["enabled"].is_boolean()) {
					overrideInfo->enabled = metadata["enabled"];
				}
			} catch (const json::exception& e) {
				logger::info("Error parsing metadata in override file {}: {}", filePath.string(), e.what());
				// Continue without metadata if it's malformed
			}
		}

		// Store the override data (excluding metadata) and sanitize it
		overrideInfo->overrideData = SanitizeJsonData(overrideJson);
		if (overrideInfo->overrideData.contains("_metadata")) {
			overrideInfo->overrideData.erase("_metadata");
		}
		MigrateOverrideSettings(overrideInfo->overrideData, overrideInfo->featureName);

		if (overrideInfo->isGlobal) {
			if (SettingsMigrations::MigrateAdaptiveBalanceRootLayer(overrideInfo->overrideData, true))
				logger::info("Migrated legacy appearance settings in global override {}", filePath.string());
			if (auto adaptiveIt = overrideInfo->overrideData.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
				adaptiveIt != overrideInfo->overrideData.end())
				SettingsMigrations::MarkExplicitAdaptiveBalanceWaterProfiles(*adaptiveIt);
		} else if (IsLegacyUtilityFeature(overrideInfo->featureName)) {
			auto adaptiveBalancePatch = SettingsMigrations::ExtractAdaptiveBalanceFeaturePatch(overrideInfo->overrideData);
			if (!adaptiveBalancePatch.empty()) {
				overrideInfo->routedFeatureData.emplace(
					std::string(SettingsMigrations::kAdaptiveBalanceFeatureName),
					std::move(adaptiveBalancePatch));
				logger::info("Routed legacy utility settings in {} to Visuals", filePath.string());
			}
		} else if (overrideInfo->featureName == SettingsMigrations::kVolumetricLightingFeatureName) {
			auto patch = SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(overrideInfo->overrideData);
			if (!patch.empty()) {
				overrideInfo->routedFeatureData.emplace(
					std::string(SettingsMigrations::kAdaptiveBalanceFeatureName), std::move(patch));
				logger::info("Routed legacy Volumetric Lighting appearance settings in {} to Visuals", filePath.string());
			}
		} else if (overrideInfo->featureName == SettingsMigrations::kUnifiedWaterFeatureName) {
			auto adaptiveBalancePatch = SettingsMigrations::ExtractAdaptiveBalanceWaterFeaturePatch(overrideInfo->overrideData);
			if (!adaptiveBalancePatch.empty()) {
				overrideInfo->routedFeatureData.emplace(
					std::string(SettingsMigrations::kAdaptiveBalanceFeatureName),
					std::move(adaptiveBalancePatch));
				logger::info("Routed legacy Unified Water appearance settings in {} to Visuals", filePath.string());
			}
		} else if (overrideInfo->featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
			SettingsMigrations::MigrateCloudSettingsLayer(overrideInfo->overrideData);
			SettingsMigrations::MarkExplicitAdaptiveBalanceWaterProfiles(overrideInfo->overrideData);
		}

		return overrideInfo;

	} catch (const std::filesystem::filesystem_error& e) {
		logger::info("Filesystem error loading override file {}: {}", filePath.string(), e.what());
		return nullptr;
	} catch (const std::exception& e) {
		logger::info("Unexpected error loading override file {}: {}", filePath.string(), e.what());
		return nullptr;
	}
}

std::pair<std::string, std::string> SettingsOverrideManager::ParseOverrideFilename(const std::string& filename)
{
	// Remove .json extension
	std::string nameWithoutExt = filename;
	const std::string jsonExt = ".json";
	if (nameWithoutExt.ends_with(jsonExt)) {
		nameWithoutExt = nameWithoutExt.substr(0, nameWithoutExt.length() - jsonExt.length());
	}

	// Check for global override
	const std::string globalSuffix = "_Global";
	if (nameWithoutExt.ends_with(globalSuffix)) {
		std::string modName = nameWithoutExt.substr(0, nameWithoutExt.length() - globalSuffix.length());
		return { modName, "" };  // Empty feature name indicates global
	}

	// Parse ModName_FeatureName format
	size_t lastUnderscore = nameWithoutExt.find_last_of('_');
	if (lastUnderscore != std::string::npos && lastUnderscore > 0) {
		std::string modName = nameWithoutExt.substr(0, lastUnderscore);
		std::string featureName = nameWithoutExt.substr(lastUnderscore + 1);
		return { modName, featureName };
	}

	// Fallback: treat entire name as mod name with no specific feature
	return { nameWithoutExt, "" };
}

bool SettingsOverrideManager::ValidateOverrideFormat(const json& overrideJson, const std::string& filePath)
{
	try {
		// Basic validation - must be an object
		if (!overrideJson.is_object()) {
			if (!filePath.empty()) {
				logger::info("Override file must contain a JSON object: {}", filePath);
			}
			return false;
		}

		// Check object size limits
		if (overrideJson.size() > MAX_OBJECT_SIZE) {
			if (!filePath.empty()) {
				logger::info("Override file contains too many top-level properties (max {}): {}", MAX_OBJECT_SIZE, filePath);
			}
			return false;
		}

		// Must have at least one non-metadata field
		bool hasNonMetadata = false;
		for (const auto& [key, value] : overrideJson.items()) {
			if (key.length() == 0 || key[0] != '_') {
				hasNonMetadata = true;
				break;
			}
		}

		if (!hasNonMetadata) {
			if (!filePath.empty()) {
				logger::info("Override file contains only metadata, no actual overrides: {}", filePath);
			}
			return false;
		}

		// Validate metadata section if present
		if (overrideJson.contains("_metadata")) {
			const auto& metadata = overrideJson["_metadata"];
			if (!metadata.is_object()) {
				if (!filePath.empty()) {
					logger::info("_metadata must be an object in override file: {}", filePath);
				}
				return false;
			}

			// Validate metadata fields
			for (const auto& [key, value] : metadata.items()) {
				if (key == "version" || key == "description") {
					if (!value.is_string()) {
						if (!filePath.empty()) {
							logger::info("Metadata field '{}' must be a string in override file: {}", key, filePath);
						}
						return false;
					}
					if (value.get<std::string>().length() > MAX_STRING_LENGTH) {
						if (!filePath.empty()) {
							logger::info("Metadata field '{}' too long (max {} chars) in override file: {}", key, MAX_STRING_LENGTH, filePath);
						}
						return false;
					}
				} else if (key == "enabled") {
					if (!value.is_boolean()) {
						if (!filePath.empty()) {
							logger::info("Metadata field 'enabled' must be a boolean in override file: {}", filePath);
						}
						return false;
					}
				} else if (key == "modName") {
					// Allow modName in metadata but validate it
					if (!value.is_string()) {
						if (!filePath.empty()) {
							logger::info("Metadata field 'modName' must be a string in override file: {}", filePath);
						}
						return false;
					}
				} else {
					// Unknown metadata field - warn but don't fail
					if (!filePath.empty()) {
						logger::info("Unknown metadata field '{}' in override file: {}", key, filePath);
					}
				}
			}
		}

		return true;

	} catch (const json::exception& e) {
		if (!filePath.empty()) {
			logger::info("JSON error during validation of override file {}: {}", filePath, e.what());
		}
		return false;
	} catch (const std::exception& e) {
		if (!filePath.empty()) {
			logger::info("Error during validation of override file {}: {}", filePath, e.what());
		}
		return false;
	}
}

bool SettingsOverrideManager::ValidateJsonDataTypes(const json& jsonData, const std::string& path, const std::string& filePath)
{
	try {
		// Check nesting depth
		if (std::count(path.begin(), path.end(), '.') > MAX_JSON_DEPTH) {
			if (!filePath.empty()) {
				logger::info("JSON nesting too deep at '{}' (max {}) in override file: {}", path, MAX_JSON_DEPTH, filePath);
			}
			return false;
		}

		if (jsonData.is_object()) {
			if (jsonData.size() > MAX_OBJECT_SIZE) {
				if (!filePath.empty()) {
					logger::info("JSON object too large at '{}' (max {} properties) in override file: {}", path, MAX_OBJECT_SIZE, filePath);
				}
				return false;
			}

			for (const auto& [key, value] : jsonData.items()) {
				// Validate key length
				if (key.length() > MAX_STRING_LENGTH) {
					if (!filePath.empty()) {
						logger::info("JSON property name too long at '{}' (max {} chars) in override file: {}", path + "." + key, MAX_STRING_LENGTH, filePath);
					}
					return false;
				}

				// Recursively validate value
				std::string newPath = path.empty() ? key : path + "." + key;
				if (!ValidateJsonDataTypes(value, newPath, filePath)) {
					return false;
				}
			}
		} else if (jsonData.is_array()) {
			if (jsonData.size() > MAX_ARRAY_SIZE) {
				if (!filePath.empty()) {
					logger::info("JSON array too large at '{}' (max {} elements) in override file: {}", path, MAX_ARRAY_SIZE, filePath);
				}
				return false;
			}

			for (size_t i = 0; i < jsonData.size(); ++i) {
				std::string newPath = path + "[" + std::to_string(i) + "]";
				if (!ValidateJsonDataTypes(jsonData[i], newPath, filePath)) {
					return false;
				}
			}
		} else if (jsonData.is_string()) {
			if (jsonData.get<std::string>().length() > MAX_STRING_LENGTH) {
				if (!filePath.empty()) {
					logger::info("JSON string too long at '{}' (max {} chars) in override file: {}", path, MAX_STRING_LENGTH, filePath);
				}
				return false;
			}
		} else if (jsonData.is_number()) {
			double value = jsonData.get<double>();
			if (value > MAX_NUMERIC_VALUE || value < MIN_NUMERIC_VALUE) {
				if (!filePath.empty()) {
					logger::info("JSON numeric value out of range at '{}' ({} to {}) in override file: {}", path, MIN_NUMERIC_VALUE, MAX_NUMERIC_VALUE, filePath);
				}
				return false;
			}

			// Check for NaN and infinity
			if (std::isnan(value) || std::isinf(value)) {
				if (!filePath.empty()) {
					logger::info("JSON numeric value is NaN or infinity at '{}' in override file: {}", path, filePath);
				}
				return false;
			}
		}
		// Boolean and null values are always valid

		return true;

	} catch (const json::exception& e) {
		if (!filePath.empty()) {
			logger::info("JSON error during data type validation at '{}' in override file {}: {}", path, filePath, e.what());
		}
		return false;
	} catch (const std::exception& e) {
		if (!filePath.empty()) {
			logger::info("Error during data type validation at '{}' in override file {}: {}", path, filePath, e.what());
		}
		return false;
	}
}

json SettingsOverrideManager::SanitizeJsonData(const json& jsonData)
{
	try {
		json sanitized = jsonData;

		// Remove any potentially dangerous keys that start with system prefixes
		std::vector<std::string> dangerousPrefixes = { "__", "System", "Windows", "HKEY_", "C:\\" };

		std::function<void(json&)> sanitizeRecursive = [&](json& data) {
			if (data.is_object()) {
				auto it = data.begin();
				while (it != data.end()) {
					const std::string& key = it.key();

					// Check for dangerous key prefixes
					bool isDangerous = false;
					for (const auto& prefix : dangerousPrefixes) {
						if (key.length() >= prefix.length() &&
							key.substr(0, prefix.length()) == prefix) {
							isDangerous = true;
							break;
						}
					}

					if (isDangerous) {
						logger::info("Removing potentially dangerous key from override: {}", key);
						it = data.erase(it);
					} else {
						// Recursively sanitize the value
						sanitizeRecursive(it.value());
						++it;
					}
				}
			} else if (data.is_array()) {
				for (auto& element : data) {
					sanitizeRecursive(element);
				}
			} else if (data.is_string()) {
				std::string str = data.get<std::string>();

				// Remove any null characters or control characters except common ones
				str.erase(std::remove_if(str.begin(), str.end(), [](char c) {
					return (c >= 0 && c < 32 && c != '\t' && c != '\n' && c != '\r');
				}),
					str.end());

				// Truncate if too long
				if (str.length() > MAX_STRING_LENGTH) {
					str = str.substr(0, MAX_STRING_LENGTH);
					logger::info("Truncated overly long string in override data");
				}

				data = str;
			} else if (data.is_number()) {
				double value = data.get<double>();

				// Clamp to safe ranges
				if (value > MAX_NUMERIC_VALUE) {
					data = MAX_NUMERIC_VALUE;
					logger::info("Clamped numeric value to maximum allowed value");
				} else if (value < MIN_NUMERIC_VALUE) {
					data = MIN_NUMERIC_VALUE;
					logger::info("Clamped numeric value to minimum allowed value");
				} else if (std::isnan(value) || std::isinf(value)) {
					data = 0.0;
					logger::info("Replaced NaN/infinity numeric value with 0");
				}
			}
		};

		sanitizeRecursive(sanitized);
		return sanitized;

	} catch (const std::exception& e) {
		logger::info("Error during JSON sanitization: {}", e.what());
		return json::object();  // Return empty object on error
	}
}

void SettingsOverrideManager::MergeJson(json& target, const json& override)
{
	try {
		if (!override.is_object()) {
			logger::info("Attempting to merge non-object JSON data, skipping");
			return;
		}

		for (const auto& [key, value] : override.items()) {
			// Skip metadata fields during merge
			if (key.length() > 0 && key[0] == '_') {
				continue;
			}

			// Validate key length
			if (key.length() > MAX_STRING_LENGTH) {
				logger::info("Skipping merge of key '{}' - too long", key.substr(0, 50) + "...");
				continue;
			}

			try {
				if (target.contains(key) && target[key].is_object() && value.is_object()) {
					// Recursively merge objects
					MergeJson(target[key], value);
				} else {
					// Validate the value before assignment
					if (value.is_string()) {
						std::string strValue = value.get<std::string>();
						if (strValue.length() > MAX_STRING_LENGTH) {
							logger::info("Truncating string value for key '{}' - too long", key);
							target[key] = strValue.substr(0, MAX_STRING_LENGTH);
						} else {
							target[key] = value;
						}
					} else if (value.is_number()) {
						double numValue = value.get<double>();
						if (std::isnan(numValue) || std::isinf(numValue)) {
							logger::info("Skipping merge of key '{}' - invalid numeric value", key);
							continue;
						}
						if (numValue > MAX_NUMERIC_VALUE || numValue < MIN_NUMERIC_VALUE) {
							logger::info("Clamping numeric value for key '{}'", key);
							target[key] = std::clamp(numValue, MIN_NUMERIC_VALUE, MAX_NUMERIC_VALUE);
						} else {
							target[key] = value;
						}
					} else if (value.is_array()) {
						if (value.size() > MAX_ARRAY_SIZE) {
							logger::info("Truncating array for key '{}' - too large", key);
							json truncatedArray = json::array();
							for (size_t i = 0; i < std::min(value.size(), MAX_ARRAY_SIZE); ++i) {
								truncatedArray.push_back(value[i]);
							}
							target[key] = truncatedArray;
						} else {
							target[key] = value;
						}
					} else if (value.is_object()) {
						if (value.size() > MAX_OBJECT_SIZE) {
							logger::info("Skipping merge of key '{}' - object too large", key);
							continue;
						}
						target[key] = value;
					} else {
						// Boolean, null, or other safe types
						target[key] = value;
					}
				}
			} catch (const json::exception& e) {
				logger::info("JSON error merging key '{}': {}", key, e.what());
				continue;
			} catch (const std::exception& e) {
				logger::info("Error merging key '{}': {}", key, e.what());
				continue;
			}
		}
	} catch (const json::exception& e) {
		logger::info("JSON error during merge operation: {}", e.what());
	} catch (const std::exception& e) {
		logger::info("Error during merge operation: {}", e.what());
	}
}

void SettingsOverrideManager::ReportOverrideFailure(const std::string& modName, const std::string& featureName, const std::string& errorMessage)
{
	// Create a feature file info for the override failure
	FeatureIssues::FeatureFileInfo fileInfo;
	fileInfo.featureName = featureName.empty() ? "Global" : featureName;

	// Try to find the override file path for better error reporting
	std::string filename = modName + "_" + (featureName.empty() ? "Global" : featureName) + ".json";
	auto overridesDir = GetOverridesDirectory();
	auto filePath = overridesDir / filename;

	if (std::filesystem::exists(filePath)) {
		fileInfo.hasINI = true;  // Using hasINI to indicate file exists (even though it's JSON)
		fileInfo.iniPath = filePath.string();

		try {
			auto timestamp = std::filesystem::last_write_time(filePath);
			fileInfo.latestTimestamp = timestamp;
			fileInfo.latestTimestampFile = filePath.string();

			// Format timestamp for display
			auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
				timestamp - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
			auto time_t = std::chrono::system_clock::to_time_t(sctp);
			std::stringstream ss;
			ss << std::put_time(std::localtime(&time_t), "%Y-%m-%d %H:%M:%S");
			fileInfo.timestampDisplay = ss.str();
		} catch (const std::exception&) {
			fileInfo.timestampDisplay = "Unknown";
		}
	}

	// Create a descriptive error message
	std::string fullErrorMessage;
	if (featureName.empty()) {
		fullErrorMessage = "Global override from mod '" + modName + "' failed to load: " + errorMessage;
	} else {
		fullErrorMessage = "Override for feature '" + featureName + "' from mod '" + modName + "' failed to load: " + errorMessage;
	}

	// Add to Feature Issues as an override failure
	FeatureIssues::AddFeatureIssue(
		modName + (featureName.empty() ? "_Global" : "_" + featureName),  // Use combined name as shortName
		"unknown",                                                        // version
		fullErrorMessage,
		FeatureIssues::FeatureIssueInfo::IssueType::OVERRIDE_FAILED,
		fileInfo);
}

std::filesystem::path SettingsOverrideManager::GetUserOverridesDirectory() const
{
	return Util::PathHelpers::GetUserOverridesPath();
}

bool SettingsOverrideManager::LoadUserOverride(const std::string& featureName, json& featureJson)
{
	if (!enabled || featureName.empty()) {
		return false;
	}

	const auto readUserLayer = [&](const std::string& a_sourceFeature, json& o_userJson) {
		std::string error;
		const auto result = ReadUserSettingsLayer(GetUserOverridesDirectory() / (a_sourceFeature + ".user.json"), o_userJson, error);
		if (result == Util::FileHelpers::JsonFileReadResult::Success) {
			try {
				MigrateOverrideSettings(o_userJson, a_sourceFeature);
				return true;
			} catch (const std::exception& exception) {
				logger::warn("Cannot migrate user settings for {}: {}", a_sourceFeature, exception.what());
				return false;
			}
		}
		if (result == Util::FileHelpers::JsonFileReadResult::Error)
			logger::warn("Cannot load user settings for {}: {}", a_sourceFeature, error);
		return false;
	};
	bool applied = false;
	if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
		// Destination user choices win over both legacy aliases in this layer.
		for (const auto alias : SettingsMigrations::kLegacyUtilityFeatureNames) {
			const bool hasProvider = std::ranges::any_of(overrides, [&](const OverrideInfo& a_override) {
				return !a_override.isGlobal && a_override.featureName == alias;
			});
			const bool hasEnabledProvider = std::ranges::any_of(overrides, [&](const OverrideInfo& a_override) {
				return a_override.enabled && !a_override.isGlobal && a_override.featureName == alias &&
				       a_override.routedFeatureData.contains(std::string(SettingsMigrations::kAdaptiveBalanceFeatureName));
			});
			if (hasProvider && !hasEnabledProvider)
				continue;
			json legacyUser;
			if (!readUserLayer(std::string(alias), legacyUser))
				continue;
			const json original = legacyUser;
			auto patch = SettingsMigrations::ExtractAdaptiveBalanceFeaturePatch(legacyUser);
			if (patch.empty())
				continue;
			pendingLegacyUtilityUserSources[std::string(alias)] = original;
			MergeJson(pendingLegacyUtilityUserPatch, patch);
			MergeJson(featureJson, patch);
			applied = true;
			logger::info("Loaded legacy {} user settings for Visuals", alias);
		}
	}

	// Preserve feature-scoped water customizations saved before the appearance
	// controls moved into Visuals. Apply the native destination user
	// layer afterward so explicitly saved profile values retain final precedence.
	if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
		json legacyUnifiedWaterUser;
		if (readUserLayer(std::string(SettingsMigrations::kUnifiedWaterFeatureName), legacyUnifiedWaterUser)) {
			auto adaptiveBalancePatch = SettingsMigrations::ExtractAdaptiveBalanceWaterFeaturePatch(legacyUnifiedWaterUser);
			if (!adaptiveBalancePatch.empty()) {
				SettingsMigrations::ClearExplicitAdaptiveBalanceWaterProfiles(featureJson);
				MergeJson(featureJson, adaptiveBalancePatch);
				applied = true;
				logger::info("Loaded legacy Unified Water user appearance settings for Visuals");
			}
		}
	}

	if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
		const std::string source(SettingsMigrations::kVolumetricLightingFeatureName);
		const bool hasProvider = std::ranges::any_of(overrides, [&](const OverrideInfo& info) {
			return !info.isGlobal && info.featureName == source;
		});
		const bool hasEnabledProvider = std::ranges::any_of(overrides, [&](const OverrideInfo& info) {
			return info.enabled && !info.isGlobal && info.featureName == source;
		});
		json legacyUser;
		if ((!hasProvider || hasEnabledProvider) && readUserLayer(source, legacyUser)) {
			const json original = legacyUser;
			auto patch = SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(legacyUser);
			if (!patch.empty()) {
				pendingLegacyUtilityUserSources[source] = original;
				MergeJson(pendingLegacyUtilityUserPatch, patch);
				MergeJson(featureJson, patch);
				applied = true;
			}
		}
	}

	json userJson;
	if (!readUserLayer(featureName, userJson))
		return applied;

	if (featureName == "Global") {
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(userJson, true);
		if (auto adaptiveIt = userJson.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
			adaptiveIt != userJson.end() && SettingsMigrations::HasForcedLegacyWaterAppearance(*adaptiveIt)) {
			if (auto targetAdaptiveIt = featureJson.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
				targetAdaptiveIt != featureJson.end())
				SettingsMigrations::ClearExplicitAdaptiveBalanceWaterProfiles(*targetAdaptiveIt);
		}
		if (auto adaptiveIt = userJson.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
			adaptiveIt != userJson.end())
			SettingsMigrations::MarkExplicitAdaptiveBalanceWaterProfiles(*adaptiveIt);
	} else if (IsLegacyUtilityFeature(featureName)) {
		SettingsMigrations::ExtractAdaptiveBalanceFeaturePatch(userJson);
	} else if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
		SettingsMigrations::MigrateCloudSettingsLayer(userJson);
		SettingsMigrations::MarkExplicitAdaptiveBalanceWaterProfiles(userJson);
	}

	MergeJson(featureJson, userJson);
	logger::info("Loaded user override for {}", featureName);
	return true;
}

bool SettingsOverrideManager::SaveUserOverride(const std::string& featureName, const json& currentSettings, const json& overrideSettings, const std::string& a_section)
{
	if (!enabled || featureName.empty()) {
		return false;
	}

	json userOverride = BuildUserOverride(currentSettings, overrideSettings);
	if (!a_section.empty()) {
		json saved = json::object();
		std::string error;
		const auto path = GetUserOverridesDirectory() / (featureName + ".user.json");
		if (ReadUserSettingsLayer(path, saved, error) == Util::FileHelpers::JsonFileReadResult::Error) {
			logger::warn("Cannot preserve other settings in {}: {}", path.string(), error);
			return false;
		}
		FeatureSettingsScope::Copy(saved, userOverride, a_section);
		userOverride = std::move(saved);
	}
	if (featureName == SettingsMigrations::kVolumetricLightingFeatureName) {
		json saved;
		std::string error;
		const auto path = GetUserOverridesDirectory() / (featureName + ".user.json");
		const auto result = ReadUserSettingsLayer(path, saved, error);
		if (result == Util::FileHelpers::JsonFileReadResult::Error) {
			logger::warn("Cannot preserve legacy godray settings {}: {}", path.string(), error);
			return false;
		}
		if (const auto expected = pendingLegacyUtilityUserSources.find(featureName);
			expected != pendingLegacyUtilityUserSources.end() &&
			(result != Util::FileHelpers::JsonFileReadResult::Success || saved != expected->second)) {
			logger::warn("Legacy godray settings changed during migration; preserving {}", path.string());
			return false;
		}
		if (result == Util::FileHelpers::JsonFileReadResult::Success) {
			auto remaining = saved;
			SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(remaining);
			for (const auto& [key, value] : saved.items()) {
				if (!remaining.contains(key))
					userOverride[key] = value;
			}
		}
	}
	const bool isAdaptiveBalance = featureName == SettingsMigrations::kAdaptiveBalanceFeatureName;
	if (isAdaptiveBalance) {
		if (const auto source = pendingLegacyUtilityUserSources.find(std::string(SettingsMigrations::kVolumetricLightingFeatureName));
			source != pendingLegacyUtilityUserSources.end()) {
			const auto sourcePath = GetUserOverridesDirectory() / (source->first + ".user.json");
			json savedSource;
			std::string error;
			const auto result = ReadUserSettingsLayer(sourcePath, savedSource, error);
			if (result != Util::FileHelpers::JsonFileReadResult::Success || savedSource != source->second) {
				logger::warn("Cannot save migrated godray settings; legacy source {} changed or is unavailable: {}", sourcePath.string(), error);
				return false;
			}
		}
		const auto path = GetUserOverridesDirectory() / (featureName + ".user.json");
		try {
			if (std::filesystem::exists(path)) {
				if (std::filesystem::file_size(path) > 1024 * 1024)
					throw std::runtime_error("Saved user settings exceed the size limit");
				json saved;
				std::ifstream input(path);
				input >> saved;
				if (!saved.is_object())
					throw std::runtime_error("Saved user settings must be an object");
				MergeJson(userOverride, CaptureUnprovidedUserValues(currentSettings, saved, overrideSettings));
			}
		} catch (const std::exception& error) {
			logger::warn("Cannot preserve existing Visuals user settings {}: {}", path.string(), error.what());
			return false;
		}
	}
	if (isAdaptiveBalance && !pendingLegacyUtilityUserPatch.empty()) {
		// Persist every moved choice, including keys absent from today's providers.
		MergeJson(userOverride, CaptureMigratedUserValues(currentSettings, pendingLegacyUtilityUserPatch));
	}

	if (userOverride.empty()) {
		// User hasn't changed any overridden settings, delete user file if it exists
		if (!DeleteUserOverrideFile(featureName))
			return false;

		return !isAdaptiveBalance || CompleteLegacyUtilityUserMigration();
	}

	try {
		auto userDir = GetUserOverridesDirectory();
		std::filesystem::create_directories(userDir);

		auto userFilePath = userDir / (featureName + ".user.json");

		std::string writeError;
		if (!Util::FileHelpers::WriteTextFileAtomic(userFilePath, userOverride.dump(1), writeError)) {
			logger::warn("Failed to write user override file {}: {}", userFilePath.string(), writeError);
			return false;
		}
		if (featureName == SettingsMigrations::kVolumetricLightingFeatureName && pendingLegacyUtilityUserSources.contains(featureName))
			pendingLegacyUtilityUserSources[featureName] = userOverride;

		// Store the current override hash so we can detect if overrides change later
		json tracking = LoadAppliedOverridesTracking();
		std::string trackingKey = featureName + "_hash";
		tracking[trackingKey] = GetCombinedOverrideHash(featureName);
		if (!SaveAppliedOverridesTracking(tracking))
			logger::warn(
				"Saved user override for {}, but could not persist its tracking state",
				featureName);
		logger::info("Saved user override for {}", featureName);
		return !isAdaptiveBalance || CompleteLegacyUtilityUserMigration();

	} catch (const std::exception& e) {
		logger::warn("Error saving user override for {}: {}", featureName, e.what());
		return false;
	}
}

bool SettingsOverrideManager::RetireLegacyUtilityUserSource(const std::string& a_name, const json* a_expected)
{
	const auto path = GetUserOverridesDirectory() / (a_name + ".user.json");
	try {
		json current;
		std::string readError;
		const auto result = ReadUserSettingsLayer(path, current, readError);
		if (result == Util::FileHelpers::JsonFileReadResult::NotFound)
			return a_expected == nullptr;
		if (result == Util::FileHelpers::JsonFileReadResult::Error)
			throw std::runtime_error(readError);
		if (a_expected && current != *a_expected) {
			logger::warn("Legacy user settings changed during migration; preserving {}", path.string());
			return false;
		}
		const auto original = current;
		if (a_name == SettingsMigrations::kVolumetricLightingFeatureName)
			SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(current);
		else
			SettingsMigrations::RetireAdaptiveBalanceFeaturePatch(current);
		if (current.empty())
			return DeleteUserOverrideFile(a_name);
		if (current == original)
			return true;
		std::string error;
		if (!Util::FileHelpers::WriteTextFileAtomic(path, current.dump(1), error)) {
			logger::warn("Cannot retire legacy user settings {}: {}", path.string(), error);
			return false;
		}
		return true;
	} catch (const std::exception& error) {
		logger::warn("Cannot retire legacy user settings {}: {}", path.string(), error.what());
		return false;
	}
}

bool SettingsOverrideManager::CompleteLegacyUtilityUserMigration()
{
	for (auto source = pendingLegacyUtilityUserSources.begin(); source != pendingLegacyUtilityUserSources.end();) {
		if (!RetireLegacyUtilityUserSource(source->first, &source->second))
			return false;
		source = pendingLegacyUtilityUserSources.erase(source);
	}
	pendingLegacyUtilityUserPatch = json::object();
	return true;
}

bool SettingsOverrideManager::HasUserOverride(const std::string& featureName) const
{
	if (!enabled || featureName.empty()) {
		return false;
	}

	auto userFilePath = GetUserOverridesDirectory() / (featureName + ".user.json");
	std::error_code ec;
	if (std::filesystem::exists(userFilePath, ec))
		return true;
	if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
		{
			const auto path = GetUserOverridesDirectory() / (std::string(SettingsMigrations::kVolumetricLightingFeatureName) + ".user.json");
			json legacy;
			std::string error;
			const auto result = ReadUserSettingsLayer(path, legacy, error);
			if (result == Util::FileHelpers::JsonFileReadResult::Error)
				logger::warn("Cannot inspect legacy godray settings {}: {}", path.string(), error);
			if (result == Util::FileHelpers::JsonFileReadResult::Success && !SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(legacy).empty())
				return true;
		}
		for (const auto alias : SettingsMigrations::kLegacyUtilityFeatureNames) {
			const auto path = GetUserOverridesDirectory() / (std::string(alias) + ".user.json");
			try {
				json legacy;
				std::string error;
				const auto result = ReadUserSettingsLayer(path, legacy, error);
				if (result == Util::FileHelpers::JsonFileReadResult::Error)
					logger::warn("Cannot inspect legacy user settings {}: {}", path.string(), error);
				if (result == Util::FileHelpers::JsonFileReadResult::Success && !SettingsMigrations::ExtractAdaptiveBalanceFeaturePatch(legacy).empty())
					return true;
			} catch (const std::exception& error) {
				logger::warn("Cannot inspect legacy user settings {}: {}", path.string(), error.what());
			}
		}
	}
	return false;
}

bool SettingsOverrideManager::DeleteUserOverride(const std::string& featureName)
{
	if (featureName.empty()) {
		return false;
	}
	// A renderer reset must preserve appearance until its destination is durable.
	if (featureName == SettingsMigrations::kVolumetricLightingFeatureName)
		return SaveUserOverride(featureName, json::object(), json::object());

	if (featureName == SettingsMigrations::kAdaptiveBalanceFeatureName) {
		if (!RetireLegacyUtilityUserSource(std::string(SettingsMigrations::kVolumetricLightingFeatureName)))
			return false;
		for (const auto alias : SettingsMigrations::kLegacyUtilityFeatureNames) {
			if (!RetireLegacyUtilityUserSource(std::string(alias)))
				return false;
		}
		pendingLegacyUtilityUserSources.clear();
		pendingLegacyUtilityUserPatch = json::object();
	}
	return DeleteUserOverrideFile(featureName);
}

bool SettingsOverrideManager::DeleteUserOverrideFile(const std::string& featureName)
{
	try {
		auto userFilePath = GetUserOverridesDirectory() / (featureName + ".user.json");
		std::error_code ec;
		const bool fileExists = std::filesystem::exists(userFilePath, ec);
		if (ec) {
			logger::warn(
				"Failed to inspect user override file before deletion ({}): {}",
				userFilePath.string(), ec.message());
			return false;
		}
		if (fileExists) {
			const bool removed = std::filesystem::remove(userFilePath, ec);
			if (ec || !removed) {
				logger::warn(
					"Failed to delete user override file {}: {}",
					userFilePath.string(), ec ? ec.message() : "file was not removed");
				return false;
			}
		}

		// Clean up the tracking entry even when the file was already absent. This
		// makes a failed tracking write retryable on the next save attempt.
		json tracking = LoadAppliedOverridesTracking();
		std::string trackingKey = featureName + "_hash";
		if (tracking.contains(trackingKey)) {
			tracking.erase(trackingKey);
			if (!SaveAppliedOverridesTracking(tracking))
				logger::warn("Deleted user override for {}, but could not clean up its tracking state", featureName);
		}

		if (fileExists)
			logger::info("Deleted user override for {}", featureName);
		return true;
	} catch (const std::exception& e) {
		logger::warn("Error deleting user override for {}: {}", featureName, e.what());
		return false;
	}
}

std::string SettingsOverrideManager::GetCombinedOverrideHash(const std::string& featureName) const
{
	if (!enabled || !discovered) {
		return "";
	}

	std::string combinedHashes;

	if (featureName == "Global") {
		for (const auto& override : overrides) {
			if (override.isGlobal)
				combinedHashes += override.fileHash;
		}
	} else {
		auto it = featureOverrideMap.find(featureName);
		if (it != featureOverrideMap.end()) {
			for (size_t index : it->second) {
				if (index < overrides.size()) {
					combinedHashes += overrides[index].fileHash;
				}
			}
		}
	}

	if (combinedHashes.empty()) {
		return "";
	}

	return ComputeContentHash(combinedHashes);
}

void SettingsOverrideManager::CleanupStaleUserOverrides()
{
	if (!enabled || !discovered || discoveryFailed) {
		return;
	}

	auto userDir = GetUserOverridesDirectory();
	std::error_code ec;

	if (!std::filesystem::exists(userDir, ec)) {
		return;
	}

	json tracking = LoadAppliedOverridesTracking();

	try {
		for (const auto& entry : std::filesystem::directory_iterator(userDir)) {
			if (!entry.is_regular_file()) {
				continue;
			}

			std::string filename = entry.path().filename().string();

			// Check for .user.json extension
			const std::string suffix = ".user.json";
			if (!filename.ends_with(suffix)) {
				continue;
			}

			// Extract feature name
			std::string featureName = filename.substr(0, filename.length() - suffix.length());
			std::string trackingKey = featureName + "_hash";

			// Check if this settings layer still has a provider override. Global
			// layers are not represented in featureOverrideMap, so use their
			// combined hash as the presence check.
			const bool hasProviderOverride = featureName == "Global" ?
			                                     !GetCombinedOverrideHash(featureName).empty() :
			                                     HasFeatureOverrides(featureName) ||
			                                         (IsLegacyUtilityFeature(featureName) && HasFeatureOverrides(std::string(SettingsMigrations::kAdaptiveBalanceFeatureName)));
			// Migrated utility choices remain global preferences after providers leave.
			if (!hasProviderOverride && (IsLegacyUtilityFeature(featureName) || featureName == SettingsMigrations::kAdaptiveBalanceFeatureName))
				continue;
			if (!hasProviderOverride && featureName == SettingsMigrations::kVolumetricLightingFeatureName) {
				json legacy;
				std::string error;
				const auto result = ReadUserSettingsLayer(entry.path(), legacy, error);
				if (result == Util::FileHelpers::JsonFileReadResult::Error) {
					logger::warn("Cannot inspect unmigrated godray settings {}: {}", entry.path().string(), error);
					continue;
				}
				if (result == Util::FileHelpers::JsonFileReadResult::Success && !SettingsMigrations::ExtractAdaptiveBalanceGodrayFeaturePatch(legacy).empty())
					continue;
			}
			if (!hasProviderOverride) {
				// Override was removed, delete user file
				logger::info("Cleaning up orphaned user override: {}", featureName);
				ec.clear();
				const bool removed = std::filesystem::remove(entry.path(), ec);
				if (ec || !removed) {
					logger::warn(
						"Failed to clean up orphaned user override {}: {}",
						entry.path().string(), ec ? ec.message() : "file was not removed");
				} else {
					tracking.erase(trackingKey);
				}
				continue;
			}

			// Check if override hash has changed
			std::string currentHash = GetCombinedOverrideHash(featureName);

			if (tracking.contains(trackingKey) && tracking[trackingKey].is_string()) {
				std::string storedHash = tracking[trackingKey].get<std::string>();
				if (storedHash != currentHash) {
					// The user layer contains explicit choices for overridden keys. Keep
					// those choices when a provider mod updates instead of silently
					// reverting them to the new provider defaults.
					logger::info(
						"Override changed for {}; preserving user customizations and refreshing tracking",
						featureName);
					tracking[trackingKey] = currentHash;
				}
			} else {
				// First time tracking or invalid entry, set the hash
				tracking[trackingKey] = currentHash;
			}
		}

		if (!SaveAppliedOverridesTracking(tracking))
			logger::warn("Could not persist refreshed user override tracking state");

	} catch (const std::exception& e) {
		logger::info("Error during user override cleanup: {}", e.what());
	}
}

json SettingsOverrideManager::GetMergedOverrideSettings(const std::string& featureName, const json& baseSettings)
{
	json merged = baseSettings;
	if (featureName == "Global") {
		ApplyGlobalOverrides(merged);
	} else {
		ApplyOverrides(featureName, merged);
	}
	return merged;
}
