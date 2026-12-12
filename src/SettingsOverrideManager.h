#pragma once

#include <ctime>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <vector>

using json = nlohmann::json;

/**
 * @brief Manages layered JSON override system for CSX features
 *
 * This class handles discovery and application of feature setting overrides
 * from external mod files without requiring changes to existing feature code.
 *
 * Override files follow the format: {ModName}_{FeatureShortName}.json
 * or {ModName}_Global.json for global overrides affecting multiple features.
 */
class SettingsOverrideManager
{
public:
	struct OverrideInfo
	{
		std::string modName;
		std::string featureName;  // Empty for global overrides
		std::string filePath;
		json overrideData;
		// A source file can carry settings which were moved to another feature.
		// Routing them through the normal feature map preserves override ordering,
		// hashing, and user customizations without duplicating the source file.
		std::unordered_map<std::string, json> routedFeatureData;
		bool isGlobal = false;

		// Metadata from override file
		std::string version;
		std::string description;
		bool enabled = true;

		// Hash for change detection
		std::string fileHash;
	};

	static SettingsOverrideManager* GetSingleton()
	{
		static SettingsOverrideManager instance;
		return &instance;
	}

	/**
	 * @brief Discovers overrides in native filename order; later files win within each layer.
	 * Keeps the previous valid discovery on directory errors or more than 1000 entries.
	 * @return Number of available overrides, including retained files after failure.
	 */
	size_t DiscoverOverrides();

	/**
	 * @brief Applies overrides to a specific feature's settings JSON
	 * @param featureName The short name of the feature
	 * @param featureJson The feature's JSON settings to modify
	 * @return Number of overrides applied
	 */
	size_t ApplyOverrides(const std::string& featureName, json& featureJson);

	/**
	 * @brief Applies global overrides to the main settings JSON
	 * @param mainJson The main settings JSON to modify
	 * @return Number of global overrides applied
	 */
	size_t ApplyGlobalOverrides(json& mainJson);

	/**
	 * @brief Gets list of all discovered overrides
	 * @return Vector of override information
	 */
	const std::vector<OverrideInfo>& GetOverrides() const { return overrides; }

	/**
	 * @brief Gets overrides for a specific feature
	 * @param featureName The short name of the feature
	 * @return Vector of override information for the feature
	 */
	std::vector<const OverrideInfo*> GetFeatureOverrides(const std::string& featureName) const;

	/**
	 * @brief Checks if there are any overrides available for a specific feature
	 * @param featureName The short name of the feature
	 * @return True if the feature has overrides available
	 */
	bool HasFeatureOverrides(const std::string& featureName) const;

	/**
	 * @brief Manually reapplies all overrides for a specific feature to the provided JSON
	 * @param featureName The short name of the feature
	 * @param featureJson JSON object to apply overrides to
	 * @return Number of overrides applied
	 */
	size_t ReapplyFeatureOverrides(const std::string& featureName, json& featureJson);

	/**
	 * @brief Enables or disables a specific override
	 * @param modName Name of the mod
	 * @param featureName Feature name (empty for global)
	 * @param isEnabled Whether to enable the override
	 */
	void SetOverrideEnabled(const std::string& modName, const std::string& featureName, bool isEnabled);

	/**
	 * @brief Refreshes overrides, retaining the previous valid discovery on failure.
	 */
	void RefreshOverrides();

	/**
	 * @brief Gets the overrides directory path
	 */
	std::filesystem::path GetOverridesDirectory() const;

	/**
	 * @brief Loads applied overrides tracking data
	 * @return JSON object containing tracking data for previously applied overrides
	 */
	json LoadAppliedOverridesTracking() const;

	/**
	 * @brief Saves applied overrides tracking data
	 * @param appliedOverrides JSON object containing tracking data
	 * @return True when the tracking file was written successfully
	 */
	bool SaveAppliedOverridesTracking(const json& appliedOverrides) const;

	/**
	 * @brief Gets the path to the applied overrides tracking file
	 */
	std::filesystem::path GetAppliedOverridesTrackingPath() const;

	/**
	 * @brief Checks if override system is enabled
	 */
	bool IsEnabled() const { return enabled; }

	/** True when enabled discovery could not inspect all potential override sources. */
	bool HasDiscoveryFailed() const { return enabled && discoveryFailed; }

	/**
	 * @brief Enables or disables the entire override system
	 */
	void SetEnabled(bool enable) { enabled = enable; }

	/**
	 * @brief Reports an override failure to the Feature Issues system
	 * @param modName Name of the mod
	 * @param featureName Feature name (empty for global overrides)
	 * @param errorMessage Description of the failure
	 */
	void ReportOverrideFailure(const std::string& modName, const std::string& featureName, const std::string& errorMessage);

	/**
	 * @brief Gets the user overrides directory path (Overrides/User/)
	 */
	std::filesystem::path GetUserOverridesDirectory() const;

	/**
	 * @brief Loads user override file for a feature if it exists
	 * @param featureName The short name of the feature (or "Global")
	 * @param featureJson JSON to merge user overrides into
	 * @return True if user override was loaded and applied
	 */
	bool LoadUserOverride(const std::string& featureName, json& featureJson);

	/**
	 * @brief Saves user modifications to the user override file
	 * Only saves if current settings differ from the merged override state
	 * @param featureName The short name of the feature (or "Global")
	 * @param currentSettings Current settings to compare and potentially save
	 * @param overrideSettings The base override settings (after all overrides applied)
	 * @param a_section Optional root section to replace, preserving other saved overrides
	 * @return True when the desired user override state was persisted, including
	 *         when no override delta exists and any obsolete user file was removed
	 */
	bool SaveUserOverride(const std::string& featureName, const json& currentSettings, const json& overrideSettings, const std::string& a_section = {});

	/**
	 * @brief Checks if a feature has user modifications on top of overrides
	 * @param featureName The short name of the feature (or "Global")
	 * @return True if a .user file exists for this feature
	 */
	bool HasUserOverride(const std::string& featureName) const;

	/**
	 * @brief Deletes user override file for a feature (used by "Apply Override" button)
	 * @param featureName The short name of the feature (or "Global")
	 * @return True if file was deleted or didn't exist
	 */
	bool DeleteUserOverride(const std::string& featureName);

	/**
	 * @brief Computes combined hash of all override files for a feature
	 * Used to detect when overrides have changed (mod update/reinstall)
	 * @param featureName The short name of the feature, or "Global"
	 * @return Combined hash string, empty if no overrides
	 */
	std::string GetCombinedOverrideHash(const std::string& featureName) const;

	/**
	 * @brief Validates and cleans up user override files
	 * Preserves user customizations when provider overrides change and removes
	 * files only when a complete discovery confirms their provider no longer exists.
	 */
	void CleanupStaleUserOverrides();

	/**
	 * @brief Gets the merged override settings for a feature (all overrides applied, no user modifications)
	 * @param featureName The short name of the feature, or "Global"
	 * @param baseSettings The base settings to start with
	 * @return Settings with all overrides applied
	 */
	json GetMergedOverrideSettings(const std::string& featureName, const json& baseSettings);

private:
	SettingsOverrideManager() = default;
	~SettingsOverrideManager() = default;
	SettingsOverrideManager(const SettingsOverrideManager&) = delete;
	SettingsOverrideManager& operator=(const SettingsOverrideManager&) = delete;

	/**
	 * @brief Loads a single override file
	 * @param filePath Path to the override file
	 * @return Override info if successful, nullptr otherwise
	 */
	std::unique_ptr<OverrideInfo> LoadOverrideFile(const std::filesystem::path& filePath);

	/**
	 * @brief Parses mod name and feature name from filename
	 * @param filename The override filename
	 * @return Pair of {modName, featureName} (featureName empty for global)
	 */
	std::pair<std::string, std::string> ParseOverrideFilename(const std::string& filename);

	/**
	 * @brief Validates override file format and content
	 * @param overrideJson The JSON to validate
	 * @param filePath Path to the file being validated (for error reporting)
	 * @return True if valid
	 */
	bool ValidateOverrideFormat(const json& overrideJson, const std::string& filePath = "");

	/**
	 * @brief Validates JSON data types and ranges for safety
	 * @param jsonData The JSON data to validate
	 * @param path Current path in the JSON (for error reporting)
	 * @param filePath Path to the file being validated (for error reporting)
	 * @return True if all data types are safe
	 */
	bool ValidateJsonDataTypes(const json& jsonData, const std::string& path = "", const std::string& filePath = "");

	/**
	 * @brief Sanitizes JSON data to prevent corruption
	 * @param jsonData The JSON data to sanitize
	 * @return Sanitized JSON data
	 */
	json SanitizeJsonData(const json& jsonData);

	/**
	 * @brief Recursively merges override JSON into target JSON
	 * @param target The target JSON to modify
	 * @param override The override JSON to apply
	 */
	void MergeJson(json& target, const json& override);

	std::vector<OverrideInfo> overrides;
	std::unordered_map<std::string, std::vector<size_t>> featureOverrideMap;  // Maps feature name to override indices
	bool DeleteUserOverrideFile(const std::string& featureName);
	/** Clean unchanged legacy sources after their destination has been persisted. */
	bool CompleteLegacyUtilityUserMigration();
	/** Removes supported values while preserving unknown fields and inactive presets. */
	bool RetireLegacyUtilityUserSource(const std::string& a_name, const json* a_expected = nullptr);
	std::unordered_map<std::string, json> pendingLegacyUtilityUserSources;
	json pendingLegacyUtilityUserPatch = json::object();
	bool enabled = true;
	bool discovered = false;
	bool discoveryFailed = false;

	static constexpr const char* GLOBAL_SUFFIX = "_Global.json";

	// Security limits for JSON validation
	static constexpr size_t MAX_JSON_DEPTH = 10;
	static constexpr size_t MAX_STRING_LENGTH = 1000;
	static constexpr size_t MAX_ARRAY_SIZE = 100;
	static constexpr size_t MAX_OBJECT_SIZE = 100;
	static constexpr double MAX_NUMERIC_VALUE = 1e6;
	static constexpr double MIN_NUMERIC_VALUE = -1e6;
};
