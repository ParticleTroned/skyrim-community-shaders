#pragma once

#include "Feature.h"

/**
 * @brief Core feature enabling water rendering beyond the far clip plane for HorizonFix.
 *
 * HorizonFix (an SKSE plugin) fills the horizon gap between the farthest visible water and the
 * sky with a skirt of distant water tiles. Those tiles need shader-side support: the HORIZON_FIX
 * define in Water.hlsl folds beyond-far-plane water back onto the far plane and shades it as
 * bottomless where nothing rendered behind it. DOF and reflection shaders distinguish
 * that folded surface from clear depth and reject pre-water color as a reflection hit.
 *
 * This feature's only job is to enable that define while the HorizonFix plugin is installed. It
 * self-disables in PostPostLoad when the plugin is absent, so water keeps exact vanilla
 * far-clip behavior. Detection fixes the active contract before cache admission; managed
 * caches retain both compatibility variants, and only a missing variant compiles from source.
 */
struct HorizonFix : Feature
{
	virtual inline std::string GetName() override { return "Horizon Fix"; }
	virtual inline std::string GetShortName() override { return "HorizonFix"; }
	virtual inline std::string_view GetShaderDefineName() override { return "HORIZON_FIX"; }
	// Scoped compatibility providers own this feature's shader ABI.
	virtual std::string_view GetShaderCacheAbiVersion() override { return ""; }
	virtual inline bool HasShaderDefine(RE::BSShader::Type t) override { return t == RE::BSShader::Type::Water || t == RE::BSShader::Type::ImageSpace; }
	/** @brief Limits imagespace macros to sources that consume folded water depth. */
	static constexpr bool HasImagespaceShaderDefine(std::string_view a_source)
	{
		return a_source == "ISDepthOfField" || a_source == "ISReflectionsRayTracing";
	}
	virtual std::string_view GetCategory() const override { return FeatureCategories::kWater; }
	virtual inline bool SupportsVR() override { return true; }
	virtual bool IsInMenu() const override { return !pluginDetectionComplete || pluginInstalled; }
	virtual bool IsRuntimeDisabledByMissingDependency() const override { return pluginDetectionComplete && !pluginInstalled; }

	/** @brief Returns a summary description for the UI. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { "Helps distant water reach the horizon when the HorizonFix plugin is installed.",
			{ "Allows the plugin's extra water tiles to remain visible beyond the game's normal drawing distance, filling the gap between distant water and the sky.",
				"Requires the HorizonFix SKSE plugin. The effect is easiest to see across open water towards the horizon." } };
	}

	virtual void DrawSettings() override;
	virtual void LoadSettings(json&) override {}
	virtual void SaveSettings(json&) override {}

	/** @brief Disables the feature when the HorizonFix plugin is not installed. */
	virtual void PostPostLoad() override;

	virtual bool IsCore() const override { return true; }

private:
	bool pluginDetectionComplete = false;
	bool pluginInstalled = false;
};
