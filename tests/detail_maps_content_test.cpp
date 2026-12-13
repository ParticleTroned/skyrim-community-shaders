#include "Features/DetailMaps/RuleCache.h"
#include "Features/DetailMapsPolicy.h"
#include "Utils/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

using json = nlohmann::json;
namespace logger
{
	template <class... Args>
	void info(Args&&...)
	{}
}

namespace
{
	using DetailMapsRules::Excluded;
	using DetailMapsRules::NoMatch;
	constexpr uint32_t NoSet = std::numeric_limits<uint32_t>::max();
	constexpr std::string_view RulesPath = "features/Detail Maps/Shaders/DetailMaps/Rules";
#include "detail_maps_content_helpers_under_test.h"
}

struct DetailMaps
{
	struct Set
	{
		std::string name;
	};
	struct Rule
	{
		std::vector<std::string> match, exclude;
		uint32_t set = 0;
		float scale = 4, albedo = 1, normal = 1, roughness = 1;
		bool transpose = false;
		int priority = 0;
		size_t file = 0;
	};
	std::vector<Set> sets;
	std::vector<Rule> rules;
	std::vector<std::string> excludes, ruleErrors;
	void LoadRules();
	int32_t MatchRule(const char* path) const;
};
#include "detail_maps_matching_under_test.h"
#include "detail_maps_rules_under_test.h"

int main()
{
	try {
		DetailMaps detail;
		for (const auto& path : ListFiles("features/Detail Maps/Shaders/DetailMaps/Sets", ".dds"))
			detail.sets.push_back({ ToLower(Util::PathToUtf8(path.stem())) });
		if (detail.sets.size() != 8)
			throw std::runtime_error("Bundled feature must contain all eight detail sets");
		detail.LoadRules();
		if (!detail.ruleErrors.empty() || detail.rules.empty() || detail.excludes.empty())
			throw std::runtime_error("Bundled rules did not load with the bundled sets");
		for (const auto& [path, expected] : std::vector<std::pair<const char*, const char*>>{
				 { "textures/trees/treebark01.dds", "bark" },
				 { "textures/architecture/whiterun/wallwood.dds", "wood" },
				 { "textures/pbr/architecture/whiterun/wallwood.dds", "wood" },
				 { "textures/clothes/fine/fabric.dds", "fabric" },
				 { "textures/weapons/iron/sword.dds", "metal" },
				 { "textures/clutter/stone_statue.dds", "stone" },
				 { "textures/clutter/leather.dds", "leather" },
				 { "textures/architecture/stucco.dds", "plaster" },
				 { "textures/architecture/unknown.dds", "generic" } }) {
			const auto index = detail.MatchRule(path);
			if (index < 0 || detail.sets.at(detail.rules.at(index).set).name != expected)
				throw std::runtime_error(std::format("Bundled rule selected the wrong set for {}", path));
		}
		if (detail.MatchRule("textures/effects/wood.dds") != Excluded ||
			detail.MatchRule("textures/architecture/house/thatch.dds") != Excluded ||
			detail.MatchRule("textures/unmatched/object.dds") != NoMatch)
			throw std::runtime_error("Bundled exclusion or fallback changed");
		std::cout << "Bundled rules loaded and matched legacy and PBR paths\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
