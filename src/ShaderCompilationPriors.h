#pragma once

#include "ShaderCompilationEstimate.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>

namespace ShaderCompilationEstimate
{
	struct RelativeCost
	{
		std::size_t category;
		double weight;
	};

	// Configuration-normalized source timings; these are priors, never local observations.
	inline constexpr std::array<RelativeCost, 80> kFirstRunRelativeCosts{ {
		{ 3, 5.89 },
		{ 4, 5.94 },
		{ 6, 1.21 },
		{ 7, 0.0545 },
		{ 9, 3.11 },
		{ 10, 2.32 },
		{ 15, 0.52 },
		{ 16, 0.128 },
		{ 21, 2.11 },
		{ 22, 0.456 },
		{ 24, 1.2 },
		{ 25, 0.0657 },
		{ 30, 0.987 },
		{ 31, 0.213 },
		{ 48, 0.871 },
		{ 49, 1.53 },
		{ 52, 1.35 },
		{ 55, 1.22 },
		{ 58, 1.01 },
		{ 61, 2.13 },
		{ 64, 1.39 },
		{ 67, 1.34 },
		{ 70, 1.0 },
		{ 72, 1.18 },
		{ 73, 1.98 },
		{ 79, 1.61 },
		{ 85, 2.69 },
		{ 91, 1.66 },
		{ 121, 1.26 },
		{ 133, 1.18 },
		{ 145, 1.78 },
		{ 157, 2.26 },
		{ 169, 1.78 },
		{ 181, 2.32 },
		{ 193, 1.98 },
		{ 199, 1.48 },
		{ 205, 2.0 },
		{ 211, 1.31 },
		{ 241, 0.82 },
		{ 244, 0.306 },
		{ 250, 0.227 },
		{ 253, 1.01 },
		{ 256, 0.331 },
		{ 262, 0.264 },
		{ 264, 0.657 },
		{ 265, 1.08 },
		{ 277, 1.21 },
		{ 312, 1.0 },
		{ 313, 1.94 },
		{ 325, 2.14 },
		{ 336, 0.963 },
		{ 337, 1.64 },
		{ 340, 1.11 },
		{ 346, 0.855 },
		{ 349, 2.02 },
		{ 352, 0.93 },
		{ 358, 0.727 },
		{ 361, 0.832 },
		{ 364, 0.391 },
		{ 373, 0.677 },
		{ 376, 0.348 },
		{ 385, 1.91 },
		{ 397, 2.29 },
		{ 409, 0.843 },
		{ 412, 0.419 },
		{ 421, 0.647 },
		{ 424, 0.364 },
		{ 432, 1.38 },
		{ 433, 0.366 },
		{ 445, 0.566 },
		{ 480, 0.716 },
		{ 481, 0.79 },
		{ 493, 0.633 },
		{ 504, 0.353 },
		{ 505, 0.776 },
		{ 508, 0.32 },
		{ 514, 0.259 },
		{ 517, 0.911 },
		{ 520, 0.375 },
		{ 526, 0.274 },
	} };
	inline constexpr std::array<double, kStageCount> kReferenceStageScales{ 0.333, 1.79, 1.0 };
	inline constexpr auto kStagesWithReferenceCosts = [] {
		std::array<bool, kStageCount> stages{};
		for (const auto& cost : kFirstRunRelativeCosts)
			stages[cost.category % kStageCount] = true;
		return stages;
	}();

	static_assert(kStageCount == 3 && kLightingCategoryOffset == 48 && kCategoryCount == 1584,
		"Reference category IDs require the matching timing-history layout");

	static_assert([] {
		const auto valid = [](double a_value) { return a_value > 0 && a_value <= std::numeric_limits<double>::max(); };
		if (!std::all_of(kReferenceStageScales.begin(), kReferenceStageScales.end(), valid))
			return false;
		std::size_t next = 0;
		for (const auto& cost : kFirstRunRelativeCosts) {
			if (cost.category < next || cost.category >= kCategoryCount || !valid(cost.weight) ||
				!valid(cost.weight * kReferenceStageScales[cost.category % kStageCount]))
				return false;
			next = cost.category + 1;
		}
		return true;
	}());

	/** Refines cold-start costs while leaving calibration and measured history to the estimator. */
	[[nodiscard]] inline Category WithFirstRunPrior(Category a_category)
	{
		if (a_category.index >= kCategoryCount)
			return a_category;
		const auto found = std::lower_bound(kFirstRunRelativeCosts.begin(), kFirstRunRelativeCosts.end(), a_category.index,
			[](const RelativeCost& a_cost, std::size_t a_index) { return a_cost.category < a_index; });
		if (found != kFirstRunRelativeCosts.end() && found->category == a_category.index)
			a_category.fallbackMs *= kReferenceStageScales[a_category.index % kStageCount] * found->weight;
		else if (kStagesWithReferenceCosts[a_category.index % kStageCount])
			a_category.useStageCalibration = false;
		return a_category;
	}
}
