#pragma once

#include "SettingsDomains.h"
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace Presets
{
	/** Optional NR failures are reported without weakening validation of other features. */
	template <class Apply, class Report>
	bool TryLookFeatureSettings(std::string_view feature, Apply apply, Report report)
	{
		try {
			apply();
			return true;
		} catch (const std::exception& error) {
			if (feature != "NeuralRendering")
				throw;
			report("Neural Rendering settings were skipped: " + std::string(error.what()));
			return false;
		}
	}

	struct LookPack
	{
		std::string id;
		std::filesystem::path sourceRoot;
		std::map<std::string, Json> scenes, documents;
		std::map<std::string, Json> ignoredBaselineSettings;
		std::set<std::string> skippedOptionalDocuments;
		std::map<std::string, bool> periodicContexts;
		std::vector<std::filesystem::path> assets;
		Json manifest = Json::object();
		Json baseline = Json::object();
		Json featureSwitches = Json::object();
		Json compositeFeatures = Json::array();
		Json sceneOverrides = Json::object();
		Json interfaceSettings = Json::object();
		Json interior = Json::object();
		std::vector<std::string> errors;
		std::vector<std::string> unavailable;
		std::vector<std::string> notices;
		bool requiresPostProcessing = false;
		bool hasOptionalSettings = false;
		bool IsCompatible() const { return errors.empty() && unavailable.empty(); }
		/** Separates malformed profiles from profiles requiring unavailable capabilities. */
		std::string_view CompatibilityStatus() const;
		/** Short card/header message; detailed requirements belong in the tooltip. */
		std::string CompatibilitySummary() const;
		/** Includes every validation error and unavailable requirement without losing either. */
		std::string CompatibilityDetails() const;
	};

	/** Reads bounded JSON; arrays are accepted only for legacy saved-place imports. */
	Json ReadProfileDocument(const std::filesystem::path& path, bool allowArray = false);
	/** Requires loaded settings and, for PP, reviewed profile ownership before accepting imports. */
	bool IsLookFeatureAvailable(std::string_view feature, const Json& schemas);
	/** Accepts one portable folder name, never a path or Windows device name. */
	bool IsPackId(std::string_view id);
	/** Reads supported layers, reporting ignored baseline fields and unavailable capabilities. */
	LookPack ReadLookPack(const std::filesystem::path& root, const std::string& id, const Json& schemas, const Json& interfaceSchema = Json::object());
	/** Reads optional interface defaults without loading visual assets; absent companions return an empty object. */
	Json ReadLookInterface(const std::filesystem::path& root, const std::string& id, const Json& interfaceSchema);
	/** Publishes a new pack only after all files are written; existing packs are never overwritten. */
	bool WriteLookPack(const std::filesystem::path& root, const LookPack& pack, const Json& schemas, std::string& error, const Json& interfaceSchema = Json::object());
}
