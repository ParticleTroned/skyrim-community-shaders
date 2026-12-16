#pragma once

#include <array>
#include <nlohmann/json.hpp>
#include <string_view>

namespace MenuUI
{
	/** Feature ownership for developer menu commands that change rendering settings. */
	struct FeatureMutationTarget
	{
		std::string_view action, feature, patchField;
		bool changesResources = false;
	};
	inline constexpr auto featureMutationTargets = std::to_array<FeatureMutationTarget>({
		{ "location_sky_lighting", "AdaptiveBrightness", "skyLighting" },
		{ "grass_placement", "AdaptiveBrightness", "grassPlacement" },
		{ "reset_adaptive_balance_dof", "AdaptiveBrightness" },
		{ "set_adaptive_balance_dof", "AdaptiveBrightness" },
		{ "set_adaptive_balance_enabled", "AdaptiveBrightness" },
		{ "set_adaptive_balance_visuals", "AdaptiveBrightness" },
		{ "configure_grass_collision", "GrassCollision" },
		{ "set_grass_collision_strength", "GrassCollision" },
		{ "set_grass_culling_controls", "GrassOptimizations", {}, true },
		{ "set_grass_background_preparation_enabled", "GrassOptimizations", {}, true },
		{ "set_grass_optimizations_settings", "GrassOptimizations" },
		{ "set_grass_hiz_enabled", "GrassOptimizations" },
		{ "set_grass_optimizations_enabled", "GrassOptimizations" },
		{ "configure_grass_lighting", "GrassLighting" },
		{ "set_sky_sync_disabled_worldspaces", "SkySync" },
		{ "set_sky_sync_sunlight", "SkySync" },
		{ "set_terrain_shadow_fix", "ExtendedMaterials" },
		{ "set_parallax_strength", "ExtendedMaterials" },
		{ "set_shallow_water_strength", "UnifiedWater" },
		{ "set_depth_culling_settings", "VR" },
		{ "set_depth_culling_legacy_mode", "VR" },
		{ "set_fov_enabled", "Upscaling" },
		{ "set_fov_blend_curve", "Upscaling" },
		{ "set_motion_adaptive_sharpening", "Upscaling" },
		{ "set_foliage_lighting_enabled", "FoliageLighting" },
		{ "set_terrain_variation_mesh_enabled", "TerrainVariation" },
		{ "set_pbr_grass_enabled", "TruePBR" },
		{ "set_dynamic_cubemap_resolution", "DynamicCubemaps" },
		{ "request_dynamic_cubemap_refresh", "DynamicCubemaps", {}, true },
	});

	/** Inspection requests bypass mutation snapshots and remain available during captures. */
	inline const FeatureMutationTarget* FindFeatureMutationTarget(std::string_view action, const nlohmann::json& request)
	{
		for (const auto& target : featureMutationTargets)
			if (target.action == action && (target.patchField.empty() || request.contains(target.patchField)))
				return &target;
		return nullptr;
	}
}
