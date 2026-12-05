#pragma once

#include "Utils/Game.h"

#include <array>
#include <memory>

struct CloudShadows : Feature
{
	struct alignas(16) Settings
	{
		float Opacity = 0.8f;
		uint Enabled = true;
		float pad[2];
	};

	Settings settings;

private:
	static constexpr std::string_view MOD_ID = "139185";
	bool occlusionClearedWithoutClouds = false;
	bool occlusionNeedsClear = true;
	bool occlusionChanged = true;
	bool copyInitialized = false;
	bool sceneActive = false;
	bool resourcesReady = false;
	Util::FrameChecker copyFrameChecker;
	std::array<Util::FrameChecker, 6> faceFrameCheckers;
	bool PrepareOcclusion();
	void BindOcclusion(ID3D11ShaderResourceView* a_view);

public:
	/** Composes the active Adaptive Balance layer without changing authored settings. */
	Settings GetCommonBufferData() const;

	virtual inline std::string GetName() override { return "Cloud Shadows"; }
	virtual inline std::string GetShortName() override { return "CloudShadows"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kSky; }
	virtual inline std::string_view GetShaderDefineName() override { return "CLOUD_SHADOWS"; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Casts moving cloud shadows across the landscape.",
			{ "Dynamic cloud shadow projection on terrain and objects",
				"Configurable shadow opacity for artistic control",
				"Real-time shadow movement synchronized with cloud motion",
				"Cubemap-based shadow calculation for accurate projection",
				"Enhanced sky rendering integration" }
		};
	}
	virtual inline bool HasShaderDefine(RE::BSShader::Type) override { return true; }

	bool overrideSky = false;
	void SkyShaderHacks();

	std::unique_ptr<Texture2D> texCubemapCloudOcc;
	std::unique_ptr<Texture2D> texCubemapCloudOccCopy;

	std::array<winrt::com_ptr<ID3D11RenderTargetView>, 6> cubemapCloudOccRTVs;
	winrt::com_ptr<ID3D11BlendState> cloudShadowBlendState;

	virtual void SetupResources() override;
	void Reset() override;
	/** Invalidates captures on the render thread; the next use clears old faces. */
	void ResetRuntimeStateAfterGameLoad();

	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Keeps the overview toggle independent of scene activity and resource readiness. */
	bool IsPerformanceToggleEnabled() const override { return settings.Enabled != 0; }
	virtual bool IsPerformanceCostMeasurementEnabled() const override;
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override { settings.Enabled = a_enabled ? 1u : 0u; }
	virtual bool IsPerformanceCostMeasurementReady() const override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void RestoreDefaultSettings() override;

	void CheckResourcesSide(int side);
	void ModifySky(RE::BSRenderPass* Pass);

	virtual void ReflectionsPrepass() override;
	virtual void EarlyPrepass() override;

	virtual inline void PostPostLoad() override { Hooks::Install(); }

	struct Hooks
	{
		struct BSSkyShader_SetupMaterial
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		static void Install()
		{
			stl::write_vfunc<0x6, BSSkyShader_SetupMaterial>(RE::VTABLE_BSSkyShader[0]);
			logger::info("[Cloud Shadows] Installed hooks");
		}
	};
	virtual bool SupportsVR() override { return true; };
};
