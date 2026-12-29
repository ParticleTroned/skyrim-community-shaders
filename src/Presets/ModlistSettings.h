#pragma once

#include "LookPack.h"

namespace Presets::ModlistSettings
{
	inline constexpr auto FileName = "SettingsModlist.json";
	/** Whether this root section contains portable interface preferences. */
	bool OwnsSection(std::string_view section);
	/** Portable interface fields; rendering, diagnostics and setup state remain personal. */
	bool Owns(std::string_view section, std::string_view key);
	/** Extracts only reviewed interface and input preferences from root settings. */
	Json SelectInterface(const Json& settings);
	/** Normalize earlier VR exports before validating portable fields and personal edits. */
	Json ReadInterface(Json settings, const Json& schema);
	/** Embedded themes are portable without the author's separately saved theme file. */
	Json PortableInterface(Json settings);
	/** Validates portable preferences against native serializers before applying a layer. */
	bool ValidateInterface(const Json& settings, const Json& schema, std::string& error);
	/** Reads one installed/default descriptor, rejecting unknown ownership and unsafe identifiers. */
	Json Read(const std::filesystem::path& path, const Json& interfaceSchema);
	/** Only empty or preference-only user files remain eligible for initial hardware tuning. */
	bool HasOnlyPreferences(const Json& settings);
	/** Removes inherited preferences while retaining personal changes and unrelated fields. */
	void RemoveInherited(Json& settings, const Json& baseline, std::string_view onlySection = {});
}
