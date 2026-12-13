#include "Features/TerrainTessellationSettings.h"

#include <cstdio>
#include <limits>
#include <stdexcept>

namespace
{
	using namespace TerrainTessellationPolicy;
	using json = nlohmann::json;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void Reject(const json& patch, const Settings& original)
	{
		bool rejected = false;
		try {
			(void)Parse(patch, original);
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected, "Invalid settings must be rejected before publication");
	}
}

int main()
{
	try {
		const Settings defaults;
		Validate(defaults);
		const json serialized = defaults;
		Require(Parse(serialized) == defaults, "Settings must round-trip without changing defaults");
		Require(!defaults.SurfaceNormals && defaults.Curvature == 1 && defaults.SmoothingRadius == 256 && defaults.SmoothingAmount == 0,
			"New surface controls must preserve the original appearance by default");
		auto legacy = serialized;
		for (const char* name : { "SurfaceNormals", "Curvature", "SmoothingRadius", "SmoothingAmount" })
			legacy.erase(name);
		Require(Parse(legacy) == defaults, "Older saved settings must acquire appearance-preserving surface defaults");
		for (const auto& [name, property] : Schema().at("properties").items())
			Require(serialized.at(name) == property.at("default"), "Discovery and runtime defaults must agree");

		auto configured = Parse({ { "Enabled", true }, { "Mode", AdaptiveMode }, { "Range", MaximumRange },
			{ "AdaptiveMaxFactor", MaximumFactor }, { "Strength", 0.5f } });
		const auto unchanged = configured;
		configured = Parse({ { "Mode", FixedMode }, { "FixedFactor", 3 } }, configured);
		Require(configured.Mode == FixedMode && configured.FixedFactor == 3 && configured.Enabled &&
					configured.Range == MaximumRange && configured.AdaptiveMaxFactor == MaximumFactor && configured.Strength == 0.5f,
			"Switching methods must preserve independent settings and arbitrary integer fixed factors");
		Require(Parse({ { "Range", 0 } }, configured).Range == 0, "Zero range must retain unlimited-coverage semantics");
		Require(Parse({ { "Range", -0.0 } }, configured).Range == 0, "Signed zero must retain explicit unlimited-coverage semantics");
		Reject({ { "Range", 1e-100 } }, configured);
		Reject({ { "Range", std::numeric_limits<double>::denorm_min() } }, configured);
		Reject({ { "Range", std::numeric_limits<float>::denorm_min() } }, configured);
		Require(Parse({ { "Range", std::numeric_limits<float>::min() } }, configured).Range == std::numeric_limits<float>::min(),
			"Small normal ranges must remain valid");
		Require(Difference(configured, configured).empty(), "Unchanged UI snapshots must not replace settings");
		auto edited = configured;
		edited.Mode = AdaptiveMode;
		const auto patch = Difference(configured, edited);
		Require(patch == json{ { "Mode", AdaptiveMode } }, "UI changes must contain only edited fields");
		auto concurrent = configured;
		concurrent.Range = 2048;
		Require(Parse(patch, concurrent).Range == 2048, "A stale UI snapshot must preserve unrelated concurrent settings");
		edited = Parse({ { "SurfaceNormals", true }, { "Curvature", 2 }, { "SmoothingRadius", 512 }, { "SmoothingAmount", 1 } }, configured);
		const auto surfacePatch = Difference(configured, edited);
		Require(surfacePatch == json{ { "SurfaceNormals", true }, { "Curvature", 2 }, { "SmoothingRadius", 512 }, { "SmoothingAmount", 1 } },
			"Surface controls must participate in changed-field publication");
		const auto surface = Parse(surfacePatch, concurrent);
		Require(surface.Range == concurrent.Range && surface.Mode == concurrent.Mode && Parse(json(surface)) == surface,
			"Surface settings must survive serialization without replacing concurrent coverage or mode changes");
		for (const char* name : { "Curvature", "SmoothingRadius", "SmoothingAmount" }) {
			const auto& property = Schema().at("properties").at(name);
			for (const char* limit : { "minimum", "maximum" })
				Require(json(Parse({ { name, property.at(limit) } }, configured)).at(name) == property.at(limit),
					"Surface controls must accept both endpoints of their advertised range");
		}
		const auto disabledBroad = Parse({ { "SmoothingRadius", 0 }, { "SmoothingAmount", 0 } }, surface);
		Require(disabledBroad.SmoothingRadius == 0 && disabledBroad.SmoothingAmount == 0 && disabledBroad.Curvature == 2 && disabledBroad.SurfaceNormals,
			"Zero broad-smoothing controls must preserve independent curvature and normal settings");

		for (uint32_t factor = MinimumFactor; factor <= MaximumFactor; ++factor) {
			Require(Parse({ { "FixedFactor", factor } }).FixedFactor == factor, "All fixed factors must be accepted");
			if (std::has_single_bit(factor))
				Require(Parse({ { "AdaptiveMaxFactor", factor } }).AdaptiveMaxFactor == factor, "Adaptive powers of two must be accepted");
			else
				Reject({ { "AdaptiveMaxFactor", factor } }, configured);
		}
		for (const auto& [name, property] : Schema().at("properties").items()) {
			if (property.at("type") == "boolean") {
				Reject({ { name, 1 } }, configured);
				continue;
			}
			Reject({ { name, true } }, configured);
			Reject({ { name, "1" } }, configured);
			Reject({ { name, nullptr } }, configured);
			Reject({ { name, property.at("minimum").get<double>() - 1 } }, configured);
			Reject({ { name, property.at("maximum").get<double>() + 1 } }, configured);
			Reject({ { name, std::numeric_limits<double>::infinity() } }, configured);
			Reject({ { name, std::numeric_limits<double>::quiet_NaN() } }, configured);
			if (property.at("type") == "integer")
				Reject({ { name, 1.5 } }, configured);
		}
		Reject({ { "Range", 2048 }, { "AdaptiveMaxFactor", 3 } }, unchanged);
		Require(unchanged.Range == MaximumRange && unchanged.AdaptiveMaxFactor == MaximumFactor,
			"A rejected partial patch must preserve its input snapshot");
		Reject({ { "Unknown", true } }, configured);
		Reject(json::array(), configured);
		Reject(nullptr, configured);
		for (const auto field : { &Settings::Range, &Settings::Curvature, &Settings::SmoothingRadius, &Settings::SmoothingAmount })
			for (const auto invalid : { std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
				auto direct = defaults;
				direct.*field = invalid;
				bool rejected = false;
				try {
					Validate(direct);
				} catch (const std::invalid_argument&) {
					rejected = true;
				}
				Require(rejected, "Native callers must not publish non-finite terrain controls");
			}
		std::puts("Terrain tessellation settings passed");
		return 0;
	} catch (const std::exception& error) {
		std::printf("FAIL: %s\n", error.what());
		return 1;
	}
}
