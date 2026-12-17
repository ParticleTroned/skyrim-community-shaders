#pragma once

#include "TerrainTessellation/TerrainTessellationConstants.h"
#include "TerrainTessellation/TerrainTessellationDecalSurface.h"
#include "Utils/SettingsValidation.h"

#include <bit>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace TerrainTessellationPolicy
{
	inline constexpr uint32_t FixedMode = 0, AdaptiveMode = 1;
	inline constexpr uint32_t MinimumFactor = 1, MaximumFactor = 16;
	inline constexpr uint32_t MinimumMaterialFactor = 4;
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
		bool SharedBorders = true;
		bool PatchCulling = true;
		bool AutomaticCulling = true;
		bool AggressiveCulling = true;
		bool MaterialDisplacement = false;
		bool AutomaticMaterialDisplacement = true;
		bool AggressiveMaterialDisplacement = true;
		uint32_t MaterialFactor = MinimumMaterialFactor;
		uint32_t Mode = FixedMode;
		uint32_t FixedFactor = 3;
		uint32_t AdaptiveMaxFactor = 8;
		float AdaptiveErrorPixels = 0.125f;
		bool ReusePatchSurface = true;
		bool SeparateShadowDetail = true;
		uint32_t ShadowMaxFactor = 4;
		float Range = 3000.0f;
		float FadeFraction = 0.15f;
		float Strength = 1.0f;
		float RiseLimit = 3.0f;
		bool SurfaceNormals = false;
		float Curvature = 1.5f;
		float SmoothingRadius = 180.0f;
		float SmoothingAmount = 0.25f;
		uint32_t DecalMode = TerrainTessellationDecals::FollowTerrain;
		bool operator==(const Settings&) const = default;
	};

	/** @brief Factor-one draws still need the domain stage when knots or surface normals change. */
	inline bool RequiresStages(const Settings& settings)
	{
		const auto factor = settings.Mode == FixedMode ? settings.FixedFactor : settings.AdaptiveMaxFactor;
		const bool movesKnots = settings.SmoothingRadius > 0 && settings.SmoothingAmount > 0;
		return settings.Enabled && (settings.MaterialDisplacement ||
									   (settings.Strength > 0 && (factor > 1 || movesKnots || settings.SurfaceNormals)));
	}

	/** @brief Rejects invalid resource and interpolation controls before publication. */
	inline void Validate(const Settings& value)
	{
		if (value.ShadowMaxFactor < MinimumFactor || value.ShadowMaxFactor > MaximumFactor)
			throw std::invalid_argument("Terrain shadow detail must be between 1 and 16 subdivisions");
		if (value.MaterialFactor < MinimumMaterialFactor || value.MaterialFactor > MaximumFactor)
			throw std::invalid_argument("Terrain material detail must be between 4 and 16 subdivisions");
		if (value.DecalMode > TerrainTessellationDecals::FollowTerrain)
			throw std::invalid_argument("Terrain tessellation DecalMode must be 0 (protect chunk), 1 (protect footprint) or 2 (follow terrain)");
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
		constexpr Settings defaults{};
		static const json schema{
			{ "type", "object" }, { "additionalProperties", false },
			{ "properties", {
								{ "Enabled", { { "type", "boolean" }, { "default", defaults.Enabled } } },
								{ "SharedBorders", { { "type", "boolean" }, { "default", defaults.SharedBorders }, { "description", "Experimental shared borders within complete landscape cells. Prepares compatible shader passes before removing internal fades; missing neighbours, decals, material displacement or unready passes retain native borders. Disable for the original coverage and CPU-cost baseline." } } },
								{ "PatchCulling", { { "type", "boolean" }, { "default", defaults.PatchCulling }, { "description", "Skip offscreen terrain patches using conservative displaced bounds and the active pass projection. Retains either-eye visibility in VR; nonlinear shadow projections retain all patches." } } },
								{ "AutomaticCulling", { { "type", "boolean" }, { "default", defaults.AutomaticCulling }, { "description", "Select patch culling using side-plane coverage from the matching bound camera buffer and subdivision workload. Skips fully visible or low-benefit chunks. Adaptive, range-boundary and selectively subdivided material chunks require whole-chunk rejection unless fixed smoothing determines their workload. Disable with PatchCulling enabled to force culling for A/B comparisons. This heuristic selects a shader; only the active pass GPU bounds may reject geometry." } } },
								{ "AggressiveCulling", { { "type", "boolean" }, { "default", defaults.AggressiveCulling }, { "description", "Experimental full-frustum, per-eye rejection when PatchCulling is enabled. Disabling selects side-plane rejection with either-eye retention. Depth clipping follows the bound rasterizer; offset and clamped shadow passes remain bounded. Nonlinear paraboloid shadows retain all patches." } } },
								{ "DecalMode", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 2 }, { "default", defaults.DecalMode }, { "description", "0: retain native chunks touched by decals; 1: retain native ground around each decal footprint; 2: project supported decals onto the same tessellated patches, with footprint protection for unsupported decals. Unknown or excessive footprint coverage retains the native chunk." } } },
								{ "AutomaticMaterialDisplacement", { { "type", "boolean" }, { "default", defaults.AutomaticMaterialDisplacement }, { "description", "Adjust the material subdivision cap between 4 and MaterialFactor from projected coverage and estimated camera/shadow work, with margin and hysteresis. Supported terrain and following decals retain full displacement strength and fixed height-map samples across view changes. SeparateShadowDetail can further cap shadow density; smoothing may require higher detail. This heuristic does not measure live GPU time or occlusion. Disable to retain the configured cap." } } },
								{ "MaterialDisplacement", { { "type", "boolean" }, { "default", defaults.MaterialDisplacement }, { "description", "Experimental height-map displacement on tessellated terrain. Replaces pixel parallax where geometry fully covers the surface, preserving residual parallax at fades. Uses existing material heights and Terrain Variation, with native collision and a 32-unit displacement bound." } } },
								{ "AggressiveMaterialDisplacement", { { "type", "boolean" }, { "default", defaults.AggressiveMaterialDisplacement }, { "description", "When MaterialDisplacement is enabled, removes residual pixel parallax, parallax self-shadows and pixel height blending on supported chunks. Geometry is unchanged; fine shading and fade detail may differ. Disable for conservative replacement; disable MaterialDisplacement for the original workload." } } },
								{ "MaterialFactor", { { "type", "integer" }, { "minimum", MinimumMaterialFactor }, { "maximum", MaximumFactor }, { "default", defaults.MaterialFactor }, { "description", "Maximum material subdivision detail. Active layer coverage, displacement strength, fades and projected size reduce unnecessary subdivisions using AdaptiveErrorPixels in both smoothing modes. Smoothing may require higher detail. Height-map mip selection uses the configured maximum and remains unchanged when automatic or shadow detail caps reduce subdivision." } } },
								{ "Mode", { { "type", "integer" }, { "minimum", FixedMode }, { "maximum", AdaptiveMode }, { "default", defaults.Mode }, { "description", "0: fixed quad tessellation; 1: adaptive quad tessellation." } } },
								{ "FixedFactor", { { "type", "integer" }, { "minimum", MinimumFactor }, { "maximum", MaximumFactor }, { "default", defaults.FixedFactor } } },
								{ "ReusePatchSurface", { { "type", "boolean" }, { "default", defaults.ReusePatchSurface }, { "description", "Per-patch reuse of height samples and smoothing weights across generated vertices, including following decals. Retains canonical edge sampling, current/previous surfaces, normals and material sampling. May trade domain work for hull work and patch storage; disable for the original shader path." } } },
								{ "SeparateShadowDetail", { { "type", "boolean" }, { "default", defaults.SeparateShadowDetail }, { "description", "Subdivision cap for terrain and following decals in shadow-map passes. Camera colour, depth and shadow-mask passes retain their normal detail. Lower shadow detail can change shadow silhouettes and self-shadowing; displacement heights and texture mips stay unchanged." } } },
								{ "ShadowMaxFactor", { { "type", "integer" }, { "minimum", MinimumFactor }, { "maximum", MaximumFactor }, { "default", defaults.ShadowMaxFactor }, { "description", "Maximum subdivisions for both smoothing and material displacement in shadow maps when SeparateShadowDetail is enabled. Caps the configured subdivision limits; 1 retains the native patch density. Quantized material detail can differ at non-power-of-two caps." } } },
								{ "AdaptiveMaxFactor", { { "type", "integer" }, { "minimum", MinimumFactor }, { "maximum", MaximumFactor }, { "enum", { 1, 2, 4, 8, 16 } }, { "default", defaults.AdaptiveMaxFactor } } },
								{ "AdaptiveErrorPixels", { { "type", "number" }, { "minimum", MinimumErrorPixels }, { "maximum", MaximumErrorPixels }, { "default", defaults.AdaptiveErrorPixels }, { "description", "Projected detail target for adaptive smoothing and selective material subdivision. Lower values request more detail. Smoothing is limited by AdaptiveMaxFactor; material detail is limited by MaterialFactor in both smoothing modes." } } },
								{ "Range", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumRange }, { "default", defaults.Range }, { "description", "Horizontal player-centred range in game units. 0 allows all loaded full-detail terrain; distant LOD remains native. Positive values must be representable as normal 32-bit floats." } } },
								{ "FadeFraction", { { "type", "number" }, { "minimum", MinimumFadeFraction }, { "maximum", 1 }, { "default", defaults.FadeFraction }, { "description", "Outer fraction of Range that blends smoothly to native terrain. Ignored when Range is 0." } } },
								{ "Strength", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", defaults.Strength }, { "description", "Smooth displacement amount. 0 retains native terrain height." } } },
								{ "RiseLimit", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumRiseLimit }, { "default", defaults.RiseLimit }, { "description", "Maximum interpolation rise allowance around sampled heights, in game units. Broad smoothing can also move those heights; this limit does not cap its displacement." } } },
								{ "SurfaceNormals", { { "type", "boolean" }, { "default", defaults.SurfaceNormals }, { "description", "Derive lighting normals from terrain smoothing while retaining authored material normal maps; material displacement does not add geometric normal gradients. Blends to native lighting at coverage borders; changes shading without changing geometry." } } },
								{ "Curvature", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumCurvature }, { "default", defaults.Curvature }, { "description", "Tangent scale before the rise limiter: 0 gives horizontal endpoint tangents, 1 retains the original interpolation, and 2 doubles tangent slopes before limiting. This does not control subdivision density." } } },
								{ "SmoothingRadius", { { "type", "number" }, { "minimum", 0 }, { "maximum", MaximumSmoothingRadius }, { "default", defaults.SmoothingRadius }, { "description", "Neighbourhood radius for broad terrain smoothing in game units. 0 disables broad smoothing; this is independent of the player-centred tessellation Range." } } },
								{ "SmoothingAmount", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", defaults.SmoothingAmount }, { "description", "Blend amount for the cached broad-smoothed terrain heights. 0 disables broad smoothing; 1 applies the full smoothed result, limited to 128 game units at the sampled vertices. Terrain collision remains native." } } },
							} }
		};
		return schema;
	}

	inline void to_json(nlohmann::json& result, const Settings& settings)
	{
		result = { { "Enabled", settings.Enabled }, { "PatchCulling", settings.PatchCulling }, { "AutomaticCulling", settings.AutomaticCulling }, { "AggressiveCulling", settings.AggressiveCulling }, { "Mode", settings.Mode }, { "FixedFactor", settings.FixedFactor },
			{ "AdaptiveMaxFactor", settings.AdaptiveMaxFactor }, { "AdaptiveErrorPixels", settings.AdaptiveErrorPixels },
			{ "ReusePatchSurface", settings.ReusePatchSurface }, { "SeparateShadowDetail", settings.SeparateShadowDetail }, { "ShadowMaxFactor", settings.ShadowMaxFactor },
			{ "SharedBorders", settings.SharedBorders },
			{ "MaterialDisplacement", settings.MaterialDisplacement }, { "AutomaticMaterialDisplacement", settings.AutomaticMaterialDisplacement }, { "AggressiveMaterialDisplacement", settings.AggressiveMaterialDisplacement }, { "MaterialFactor", settings.MaterialFactor },
			{ "Range", settings.Range }, { "FadeFraction", settings.FadeFraction }, { "Strength", settings.Strength }, { "RiseLimit", settings.RiseLimit },
			{ "SurfaceNormals", settings.SurfaceNormals }, { "Curvature", settings.Curvature },
			{ "SmoothingRadius", settings.SmoothingRadius }, { "SmoothingAmount", settings.SmoothingAmount }, { "DecalMode", settings.DecalMode } };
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
		result.SharedBorders = patch.value("SharedBorders", result.SharedBorders);
		result.PatchCulling = patch.value("PatchCulling", result.PatchCulling);
		result.AutomaticCulling = patch.value("AutomaticCulling", result.AutomaticCulling);
		result.AggressiveCulling = patch.value("AggressiveCulling", result.AggressiveCulling);
		result.MaterialDisplacement = patch.value("MaterialDisplacement", result.MaterialDisplacement);
		result.AutomaticMaterialDisplacement = patch.value("AutomaticMaterialDisplacement", result.AutomaticMaterialDisplacement);
		result.AggressiveMaterialDisplacement = patch.value("AggressiveMaterialDisplacement", result.AggressiveMaterialDisplacement);
		result.MaterialFactor = patch.value("MaterialFactor", result.MaterialFactor);
		result.Mode = patch.value("Mode", result.Mode);
		result.FixedFactor = patch.value("FixedFactor", result.FixedFactor);
		result.AdaptiveMaxFactor = patch.value("AdaptiveMaxFactor", result.AdaptiveMaxFactor);
		result.AdaptiveErrorPixels = patch.value("AdaptiveErrorPixels", result.AdaptiveErrorPixels);
		result.ReusePatchSurface = patch.value("ReusePatchSurface", result.ReusePatchSurface);
		result.SeparateShadowDetail = patch.value("SeparateShadowDetail", result.SeparateShadowDetail);
		result.ShadowMaxFactor = patch.value("ShadowMaxFactor", result.ShadowMaxFactor);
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
		result.DecalMode = patch.value("DecalMode", result.DecalMode);
		Validate(result);
		return result;
	}
}
