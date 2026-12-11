#include "Features/DetailMaps/RuleCache.h"
#include "Features/DetailMapsPolicy.h"

#include <array>
#include <fmt/ranges.h>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace logger
{
	template <class... Args>
	void warn(Args&&...)
	{}
}

// Inject content-loader failures while exercising the production transaction.
struct DetailMaps
{
	struct Set
	{
		std::string name;
		std::shared_ptr<int> view;
	};
	struct Rule
	{
		uint32_t set;
	};
	std::vector<Set> sets;
	std::vector<Rule> rules;
	std::vector<int> excludes;
	DetailMapsRules::RuleCache<int, int, std::string> ruleCache;
	std::vector<std::string> ruleErrors;
	std::vector<std::weak_ptr<int>> loadedViews;
	std::vector<Rule> nextRules{ { 1 }, { 1 }, { 3 }, { std::numeric_limits<uint32_t>::max() } };
	int failure = 0;
	bool activePass = true;
	void EndPass() { activePass = false; }
	void LoadSets()
	{
		sets.clear();
		loadedViews.clear();
		for (size_t i = 0; i < DetailMapsPolicy::MaxSets; ++i) {
			sets.push_back({ std::to_string(i), std::make_shared<int>(static_cast<int>(i)) });
			loadedViews.push_back(sets.back().view);
		}
		if (failure == 1)
			throw std::runtime_error("DDS read failed");
	}
	void LoadRules()
	{
		rules = nextRules;
		excludes = { 4 };
		if (failure == 2)
			ruleErrors.push_back("Malformed rule");
		if (failure == 3)
			throw std::runtime_error("Rule read failed");
	}
	void Reload();
};
#include "detail_maps_reload_under_test.h"

int main()
{
	try {
		for (int failure : { 1, 2, 3 }) {
			DetailMaps feature;
			feature.sets = { { "previous", std::make_shared<int>(42) } };
			const auto previous = std::weak_ptr(feature.sets[0].view);
			feature.rules = { { 0 } };
			feature.excludes = { 1 };
			feature.ruleCache.Find(nullptr, std::string("textures\\stone.dds"), nullptr, nullptr, [](const char*) { return 0; });
			feature.failure = failure;
			feature.Reload();
			if (feature.sets.size() != 1 || feature.sets[0].name != "previous" || previous.expired() ||
				feature.sets[0].view != previous.lock() || *feature.sets[0].view != 42 ||
				feature.rules.size() != 1 || feature.rules[0].set != 0 || feature.excludes != std::vector{ 1 } ||
				feature.activePass || !feature.ruleCache.Empty() || feature.ruleErrors.empty())
				throw std::runtime_error("Failed reload discarded valid content or retained stale draw state");
			for (const auto& view : feature.loadedViews)
				if (!view.expired())
					throw std::runtime_error("Failed reload leaked a replacement texture");
			feature.failure = 0;
			feature.Reload();
			if (feature.sets.size() != DetailMapsPolicy::MaxSets || feature.rules.size() != feature.nextRules.size() ||
				feature.excludes != std::vector{ 4 } || !feature.ruleErrors.empty() || !previous.expired())
				throw std::runtime_error("Successful reload failed to publish new content");
			for (size_t i = 0; i < feature.sets.size(); ++i) {
				const bool referenced = i == 1 || i == 3;
				if (feature.sets[i].name != std::to_string(i) || bool(feature.sets[i].view) != referenced ||
					feature.loadedViews[i].expired() == referenced)
					throw std::runtime_error("Pruning changed catalog indices, released a referenced set or retained an unused texture");
			}
			feature.nextRules = { { 0 }, { static_cast<uint32_t>(DetailMapsPolicy::MaxSets - 1) } };
			feature.Reload();
			if (!feature.sets.front().view || !feature.sets.back().view || feature.sets[1].view)
				throw std::runtime_error("Changed rules did not restore previously unreferenced textures");
			const auto retained = std::weak_ptr(feature.sets.front().view);
			feature.failure = failure;
			feature.nextRules = { { 2 } };
			feature.Reload();
			if (retained.expired() || feature.sets.front().view != retained.lock() || feature.sets[1].view ||
				!feature.sets.back().view || feature.rules.size() != 2 || feature.rules.front().set != 0)
				throw std::runtime_error("Failed reload changed the pruned working set or its rules");
			feature.failure = 0;
			feature.nextRules = { { std::numeric_limits<uint32_t>::max() } };
			feature.Reload();
			for (const auto& view : feature.loadedViews)
				if (!view.expired())
					throw std::runtime_error("Exclusion-only rules retained unused textures");
			feature.nextRules.clear();
			feature.Reload();
			for (const auto& view : feature.loadedViews)
				if (!view.expired())
					throw std::runtime_error("An empty rule set retained unused textures");
		}
		DetailMaps firstLoad;
		firstLoad.failure = 2;
		firstLoad.Reload();
		if (!firstLoad.sets.empty() || !firstLoad.rules.empty() || !firstLoad.excludes.empty())
			throw std::runtime_error("Failed first load published partial content");
		std::cout << "Reload rollback, unused texture release and rule-change recovery passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
