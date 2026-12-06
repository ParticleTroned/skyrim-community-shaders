#pragma once
#include <cstddef>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
namespace SnowConfig
{
	using json = nlohmann::json;
	inline constexpr std::size_t MaximumRegions = 512;
	/** Shared finite ranges and types for persisted settings and DevBench. */
	const json& Schemas();
	/** Rejects malformed or unknown values before changing active settings. */
	void Validate(const json& value, const json& schema, const std::string& path);
	/** Checks complete world settings, including vector and range invariants. */
	void ValidateWorld(const json& config);
	/** Personal edits overlay installed world files without modifying those files. */
	struct Overrides
	{
		json global = json::object();
		std::map<std::string, json, std::less<>> regions;

		/** Validates persisted edits before replacing the current configuration. */
		static Overrides Load(const json& settings);
		/** Includes pending edits in ordinary saves and unsaved-change detection. */
		void Save(json& settings) const;
		/** Resolves installed defaults, global edits and optional regional overrides. Validate before runtime use. */
		json Resolve(const json& base, std::string_view region, bool includeRegion = true) const;
		/** Records only edited controls, keeping range endpoints together. Drafts are validated before use or save. */
		void Edit(std::string_view region, bool globally, const json& before, const json& after);
		/** Removes shared appearance overrides while retaining this region's map and enabled state. */
		void UseGlobal(std::string_view region);
	};
	/** Maps and per-region eligibility cannot be copied globally. */
	bool IsRegional(std::string_view key);
}
