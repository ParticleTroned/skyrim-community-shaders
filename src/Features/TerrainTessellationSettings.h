#pragma once

#include "TerrainTessellation/TerrainTessellationConstants.h"
#include "Utils/SettingsValidation.h"

#include <bit>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace TerrainTessellationPolicy
{
	inline constexpr uint32_t FixedMode = 0, AdaptiveMode = 1;
	inline constexpr uint32_t MinimumFactor = 1, MaximumFactor = 16;
	inline constexpr float MaximumRange = 40960.0f;
	inline constexpr float MinimumErrorPixels = 0.125f, MaximumErrorPixels = 64.0f;
	inline constexpr float MinimumFadeFraction = 0.01f;
	inline constexpr float MaximumRiseLimit = 128.0f;
	using TerrainTessellationLimits::MaximumCurvature;
	using TerrainTessellationLimits::MaximumSmoothingRadius;

	/** @brief A complete validated configuration, published together at a render-frame boundary. */
	struct Settings
	{
		bool Enabled = false;
		uint32_t Mode = FixedMode;
		uint32_t FixedFactor = 8;
		uint32_t AdaptiveMaxFactor = 8;
		float AdaptiveErrorPixels = 4.0f;
		float Range = 1024.0f;
		float FadeFraction = 0.125f;
		float Strength = 1.0f;
		float RiseLimit = 3.0f;
		bool SurfaceNormals = false;
		float Curvature = 1.0f;
		float SmoothingRadius = 256.0f;
		float SmoothingAmount = 0.0f;
		bool operator==(const Settings&) const = default;
	};

	/** @brief Rejects invalid resource and interpolation controls before publication. */
	inline void Validate(const Settings& value)
	{
		if (value.Mode > AdaptiveMode)
			throw std::invalid_argument("Terrain tessellation Mode must be 0 (fixed) or 1 (adaptive)");
		if (value.FixedFactor < MinimumFactor || value.FixedFactor > MaximumFactor)
			throw std::invalid_argument("Terrain tessellation FixedFactor must be 1..16");
		if (value.AdaptiveMaxFactor > MaximumFactor || !std::has_single_bit(value.AdaptiveMaxFactor))
			throw std::invalid_argument("Terrain tessellation AdaptiveMaxFactor must be 1, 2, 4, 8 or 16");
		if (!Util::IsFinite(value.AdaptiveErrorPixels) || value.AdaptiveErrorPixels < MinimumErrorPixels || value.AdaptiveErrorPixels > MaximumErrorPixels)
			throw std::invalid_argument("Terrain tessellation AdaptiveErrorPixels must be 0.125..64");
		if (!Util::IsFinite(value.Range) || value.Range < 0 || value.Range > MaximumRange)
			throw std::invalid_argument("Terrain tessellation Range must be 0..40960 game units");
		const auto rangeBits = std::bit_cast<uint32_t>(value.Range) & 0x7fffffffu;
		if (rangeBits != 0 && rangeBits < 0x00800000u)
			throw std::invalid_argument("Terrain tessellation Range must not be a subnormal value");
		if (!Util::IsFinite(value.FadeFraction) || value.FadeFraction < MinimumFadeFraction || value.FadeFraction > 1)
			throw std::invalid_argument("Terrain tessellation FadeFraction must be 0.01..1");
		if (!Util::IsFinite(value.Strength) || value.Strength < 0 || value.Strength > 1)
			throw std::invalid_argument("Terrain tessellation Strength must be 0..1");
		if (!Util::IsFinite(value.RiseLimit) || value.RiseLimit < 0 || value.RiseLimit > MaximumRiseLimit)
			throw std::invalid_argument("Terrain tessellation RiseLimit must be 0..128 game units");
		if (!Util::IsFinite(value.Curvature) || value.Curvature < 0 || value.Curvature > MaximumCurvature)
			throw std::invalid_argument("Terrain tessellation Curvature must be 0..2");
		if (!Util::IsFinite(value.SmoothingRadius) || value.SmoothingRadius < 0 || value.SmoothingRadius > MaximumSmoothingRadius)
			throw std::invalid_argument("Terrain tessellation SmoothingRadius must be 0..512 game units");
		if (!Util::IsFinite(value.SmoothingAmount) || value.SmoothingAmount < 0 || value.SmoothingAmount > 1)
			throw std::invalid_argument("Terrain tessellation SmoothingAmount must be 0..1");
	}

	/** @brief Shares finite limits between persisted settings and DevBench control discovery. */
	inline const nlohmann::json& Schema()
	{
		using json = nlohmann::json;
		static const json schema{
			{ "type", "object" }, { "additionalProperties", false },
			{ "properties", {
								{ "Enabled", { { "type", "boolean" }, { "default", false } } },
								{ "Mode", { { "type", "integer" }, { "minimum", FixedMode }, { "maximum", AdaptiveMode }, { "default", FixedMode }, { "description", "0: fixed quad tessellation; 1: adaptive quad tessellation." } } },
								{ "FixedFactor", { { "type", "integer" }, { "minimum", MinimumFactor }, { "maximum", MaximumFactor }, { "default", 8 } } },
								{ "AdaptiveMaxFactor", { { "type", "integer" }, { "minimum", MinimumFactor }, { "maximum", MaximumFactor }, { "enum", { 1, 2, 4, 8, 16 } }, { "default", 8 } } },
								{ "AdaptiveErrorPixels", { { "type", "number" }, { "minimum", MinimumErrorPixels }, { "maximum", MaximumErrorPixels }, { "default", 4.0f }, { "description", "Projected shape-error target. Lower values request more detail, limited by AdaptiveMaxFactor." } } },
								{ "Range", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumRange }, { "default", 1024.0f }, { "description", "Horizontal player-centred range in game units. 0 allows all loaded full-detail terrain; distant LOD remains native. Positive values must be representable as normal 32-bit floats." } } },
								{ "FadeFraction", { { "type", "number" }, { "minimum", MinimumFadeFraction }, { "maximum", 1 }, { "default", 0.125f }, { "description", "Outer fraction of Range that blends smoothly to native terrain. Ignored when Range is 0." } } },
								{ "Strength", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", 1.0f }, { "description", "Smooth displacement amount. 0 retains native terrain height." } } },
								{ "RiseLimit", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumRiseLimit }, { "default", 3.0f }, { "description", "Maximum interpolation rise allowance around sampled heights, in game units. Broad smoothing can also move those heights; this limit does not cap its displacement." } } },
								{ "SurfaceNormals", { { "type", "boolean" }, { "default", false }, { "description", "Derive lighting normals from the displaced surface while retaining terrain normal maps. Blends to native lighting at coverage borders; changes shading without changing geometry." } } },
								{ "Curvature", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumCurvature }, { "default", 1.0f }, { "description", "Tangent scale before the rise limiter: 0 gives horizontal endpoint tangents, 1 retains the original interpolation, and 2 doubles tangent slopes before limiting. This does not control subdivision density." } } },
								{ "SmoothingRadius", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumSmoothingRadius }, { "default", 256.0f }, { "description", "Neighbourhood radius for broad terrain smoothing in game units. 0 disables broad smoothing; this is independent of the player-centred tessellation Range." } } },
								{ "SmoothingAmount", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", 0.0f }, { "description", "Blend amount for the cached broad-smoothed terrain heights. 0 disables broad smoothing; 1 applies the full smoothed result, limited to 128 game units at the sampled vertices. Terrain collision remains native." } } },
							} }
		};
		return schema;
	}

	inline void to_json(nlohmann::json& result, const Settings& settings)
	{
		result = { { "Enabled", settings.Enabled }, { "Mode", settings.Mode }, { "FixedFactor", settings.FixedFactor },
			{ "AdaptiveMaxFactor", settings.AdaptiveMaxFactor }, { "AdaptiveErrorPixels", settings.AdaptiveErrorPixels },
			{ "Range", settings.Range }, { "FadeFraction", settings.FadeFraction }, { "Strength", settings.Strength }, { "RiseLimit", settings.RiseLimit },
			{ "SurfaceNormals", settings.SurfaceNormals }, { "Curvature", settings.Curvature },
			{ "SmoothingRadius", settings.SmoothingRadius }, { "SmoothingAmount", settings.SmoothingAmount } };
	}

	/** Returns only edited fields so a UI snapshot cannot replace unrelated concurrent changes. */
	inline nlohmann::json Difference(const Settings& original, const Settings& edited)
	{
		const nlohmann::json before = original;
		const nlohmann::json after = edited;
		auto patch = nlohmann::json::object();
		for (const auto& [name, value] : after.items())
			if (before.at(name) != value)
				patch[name] = value;
		return patch;
	}

	/** @brief Applies a strict partial patch to a private copy; failure cannot mutate the prior settings. */
	inline Settings Parse(const nlohmann::json& patch, Settings result = {})
	{
		Util::ValidateSettingsSchema<float>(patch, Schema(), "TerrainTessellation", [](const auto&, const auto&) {});
		result.Enabled = patch.value("Enabled", result.Enabled);
		result.Mode = patch.value("Mode", result.Mode);
		result.FixedFactor = patch.value("FixedFactor", result.FixedFactor);
		result.AdaptiveMaxFactor = patch.value("AdaptiveMaxFactor", result.AdaptiveMaxFactor);
		result.AdaptiveErrorPixels = patch.value("AdaptiveErrorPixels", result.AdaptiveErrorPixels);
		result.Range = patch.value("Range", result.Range);
		if (patch.contains("Range") && (std::bit_cast<uint32_t>(result.Range) & 0x7fffffffu) == 0 &&
			(std::bit_cast<uint64_t>(patch.at("Range").get<double>()) & 0x7fffffffffffffffull) != 0)
			throw std::invalid_argument("Terrain tessellation Range must not underflow to unlimited coverage");
		result.FadeFraction = patch.value("FadeFraction", result.FadeFraction);
		result.Strength = patch.value("Strength", result.Strength);
		result.RiseLimit = patch.value("RiseLimit", result.RiseLimit);
		result.SurfaceNormals = patch.value("SurfaceNormals", result.SurfaceNormals);
		result.Curvature = patch.value("Curvature", result.Curvature);
		result.SmoothingRadius = patch.value("SmoothingRadius", result.SmoothingRadius);
		result.SmoothingAmount = patch.value("SmoothingAmount", result.SmoothingAmount);
		Validate(result);
		return result;
	}
}
