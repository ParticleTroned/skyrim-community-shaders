#pragma once

#include <nlohmann/json.hpp>
#include <span>
#include <string_view>

namespace Presets::SceneNumericRanges
{
	struct Entry
	{
		std::string_view path;
		double minimum;
		double maximum;
	};
	/** Immutable bounds generated from serialized CSX controls, in stored units. */
	std::span<const Entry> Entries();
	/** Clamp a numeric scene leaf without changing valid values or their JSON types. */
	bool Normalize(std::string_view path, nlohmann::json& value);
	/** Return whether a private layer changed; absent and unsupported fields remain untouched. */
	bool NormalizeLayer(nlohmann::json& layer);
}
