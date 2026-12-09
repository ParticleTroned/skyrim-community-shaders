#pragma once

#include "Buffer.h"

struct GrassLighting : Feature
{
private:
	static constexpr std::string_view MOD_ID = "86502";

public:
	static constexpr float kGlossinessMin = 1.0f;
	static constexpr float kGlossinessMax = 100.0f;
	static constexpr float kSpecularStrengthMin = 0.0f;
	static constexpr float kSpecularStrengthMax = 1.0f;
	static constexpr float kSubsurfaceScatteringAmountMin = 0.0f;
	static constexpr float kSubsurfaceScatteringAmountMax = 1.5f;
	static constexpr float kComplexGrassThresholdMin = 0.001f;
	static constexpr float kComplexGrassThresholdMax = 0.1f;

	virtual inline std::string GetName() override { return "Grass Lighting"; }
	virtual inline std::string GetShortName() override { return "GrassLighting"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline std::string_view GetShaderDefineName() override { return "GRASS_LIGHTING"; }
	virtual std::string_view GetShaderCacheAbiVersion() override { return "2"; }
	virtual bool IsCore() const override { return true; };
	virtual bool HasShaderDefine(RE::BSShader::Type shaderType) override { return shaderType == RE::BSShader::Type::Grass; };
	virtual std::string_view GetCategory() const override { return FeatureCategories::kFoliage; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Adds natural lighting, highlights and light transmission to grass.",
			{ "Enhanced grass lighting model",
				"Specular highlights on grass",
				"Subsurface scattering effects",
				"Improved grass visual quality",
				"Configurable material properties" }
		};
	}

	struct alignas(16) Settings
	{
		float Glossiness = 20.0f;
		float SpecularStrength = 0.5f;
		float SubsurfaceScatteringAmount = 1.0f;
		uint OverrideComplexGrassSettings = REL::Module::IsVR();
		float BasicGrassBrightness = REL::Module::IsVR() ? 0.75f : 1.0f;
		uint EnableWrappedLighting = false;
		float ComplexGrassThreshold = 0.03f;
		uint Enabled = true;
		uint EnableNewLightingModel = false;
		float PBRWrappedLightingAmount = 0.5f;
		float SubsurfaceBalance = 1.0f;
		float CanopyOcclusion = 0.5f;
		float ClumpShading = 0.5f;
		uint padding[3]{};
	};
	STATIC_ASSERT_ALIGNAS_16(Settings);
	static_assert(sizeof(Settings) == 64);
	static_assert(offsetof(Settings, EnableNewLightingModel) == 32 && offsetof(Settings, ClumpShading) == 48);

	Settings settings;

	static float ClampGlossiness(float glossiness, float fallback);
	static float ClampSpecularStrength(float specularStrength, float fallback);
	static float ClampSubsurfaceScatteringAmount(float subsurfaceScatteringAmount, float fallback);
	void SanitizeSettings();
	/** Encode flat meshes without canopy occlusion while retaining their clump scale. */
	static float GetCanopyHeight(float centerZ, float radius);

	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return settings.Enabled != 0; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override { settings.Enabled = a_enabled ? 1u : 0u; }

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void RestoreDefaultSettings() override;

	virtual bool SupportsVR() override { return true; };

private:
	bool DrawEnabledCheckbox();
	void DrawComplexGrassDetectionThreshold();
};
