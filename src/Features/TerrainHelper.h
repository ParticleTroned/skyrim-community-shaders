#pragma once

#include <optional>

struct TerrainHelper : Feature
{
private:
	static constexpr std::string_view MOD_ID = "143149";

public:
	virtual inline std::string GetName() override { return "Terrain Helper"; }
	virtual inline std::string GetShortName() override { return "TerrainHelper"; }
	virtual inline std::string_view GetShaderDefineName() override { return "TERRAIN_HELPER"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLandscapeAndTextures; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Supports terrain mods with extra texture detail and surface depth.",
			{ "Uses height detail supplied by compatible landscape textures",
				"Requires the TerrainHelper.esp companion plugin",
				"Surface depth is adjusted in Extended Materials > Depth" }
		};
	}

	struct Settings
	{
		bool EnableTerrainHelper = true;
	} settings;

	struct ExtendedSlots
	{
		std::array<RE::NiSourceTexturePtr, 6> parallax;
	};

	std::shared_mutex extendedSlotsMutex;
	std::unordered_map<uint32_t, ExtendedSlots> extendedSlots;
	RE::BGSTextureSet* defaultLandTexture = nullptr;
	// Startup profiles can set the preference before DataLoaded checks the companion.
	std::optional<bool> featureAvailable;

	virtual void DataLoaded() override;
	/** Exposes the runtime toggle only when its companion plugin is present. */
	bool SupportsPerformanceCostMeasurement() const override { return featureAvailable.value_or(false); }
	bool SupportsPerformanceProfileToggle() const override { return featureAvailable.value_or(true); }
	const char* GetPresetConflictReason() const override
	{
		return SupportsPerformanceProfileToggle() ? nullptr : "Terrain Helper requires the LandscapeDefault texture set from TerrainHelper.esp.";
	}
	/** Returns the requested terrain-helper state. */
	bool IsPerformanceCostMeasurementEnabled() const override { return settings.EnableTerrainHelper; }
	/** Changes the runtime toggle and clears transient terrain bindings when disabled. */
	void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;

	virtual void DrawSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	virtual bool SupportsVR() override { return true; };
	virtual std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	bool IsRuntimeEnabled() const;

	void SetShaderResouces(ID3D11DeviceContext* a_context);
	bool TESObjectLAND_SetupMaterial(RE::TESObjectLAND* land);
	void BSLightingShader_SetupMaterial(RE::BSLightingShaderMaterialBase const* material);
};
