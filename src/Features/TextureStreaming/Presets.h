#pragma once

#include "Categories.h"
#include "Presets/PerformancePolicy.h"
#include "Settings.h"
#include <algorithm>
#include <stdexcept>

namespace StreamingTextures
{
	struct QualityPreset
	{
		Options options;
		Categories categories;
		Modes modes{ false, true };
		unsigned maximumDrop = 6;
	};

	/** Quality presets leave exclusions, the master switch and load-time size limits alone. */
	inline QualityPreset MakePreset(std::string_view name, const Util::Hardware::Assessment& hardware, const Options& current)
	{
		if (std::ranges::find(Util::Hardware::TierNames, name) == Util::Hardware::TierNames.end())
			throw std::invalid_argument("Unknown streaming quality preset");
		QualityPreset result;
		result.modes = { name == "Quality", name != "Quality" };
		result.options.excludedPaths = current.excludedPaths;
		result.options.maximumSize = current.maximumSize;
		result.options.ramCacheMiB = PerformancePresets::RestorationCacheMiB(hardware);
		result.options.maximumReducedTextures = 0;
		result.options.reserveMiB = name == "Performance" ? 1024 : name == "Balanced" ? 1536 :
		                                                                                2048;
		result.options.minimumSize = name == "Performance" ? 256 : name == "Balanced" ? 512 :
		                                                                                1024;
		result.maximumDrop = name == "Performance" ? 6 : name == "Balanced" ? 4 :
		                                                                      3;
		result.categories.worldObjects = true;
		result.categories.characters = name == "Performance";
		result.categories.clothing = name != "Quality";
		result.categories.heightMaps = name == "Performance";
		result.categories.parallax = name == "Performance";
		result.categories.characterDetailMaps = name == "Performance";
		result.categories.terrainDetailMaps = name != "Quality";
		return result;
	}
}
