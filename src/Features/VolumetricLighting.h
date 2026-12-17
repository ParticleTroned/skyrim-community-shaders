#pragma once

#include "RE/B/BSVolumetricLightingRenderData.h"
#include "VolumetricLightingRuntime.h"
#include "VolumetricLightingTuning.h"

#include <array>
#include <atomic>
#include <mutex>
#include <optional>

struct VolumetricLighting : Feature
{
public:
	using GodrayProfile = VolumetricLightingTuning::Profile;

	struct TextureSize
	{
		int32_t Width = 320;
		int32_t Height = 192;
		int32_t Depth = 90;

		bool operator==(const TextureSize&) const = default;
	};

	struct Settings
	{
		bool ExteriorEnabled = true;
		bool DisableWeatherInteractionDuringRain = false;
		int32_t ExteriorQuality = 2;
		TextureSize ExteriorCustomSize;
		bool InteriorEnabled = true;
		int32_t InteriorQuality = 2;
		TextureSize InteriorCustomSize;

		bool operator==(const Settings&) const = default;
	};

private:
	Settings settings;
	Settings runtimeSettings;
	mutable std::mutex settingsMutex;

public:
	virtual inline std::string GetName() override { return "Volumetric Lighting"; }
	virtual inline std::string GetShortName() override { return "VolumetricLighting"; }
	virtual std::string_view GetShaderCacheAbiVersion() override { return "godray-depth-separated-haze-5"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Adds shafts of light and atmospheric scattering through fog and dust.",
			{ "Realistic light scattering",
				"God rays and atmospheric effects",
				"Separate interior/exterior settings",
				"Configurable quality levels",
				"Enhanced atmospheric immersion" }
		};
	}

	virtual void SaveSettings(json&) override;
	virtual void LoadSettings(json&) override;
	virtual void RestoreDefaultSettings() override;
	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Returns the requested enable setting for the current interior/exterior context. */
	bool IsPerformanceToggleEnabled() const override;
	bool AreSettingsEnabled() const override { return true; }  // Interior and exterior switches are independent.
	virtual bool IsPerformanceCostMeasurementEnabled() const override;
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Uses the native runtime control without replacing the current tuning. */
	void SetPerformanceToggleEnabled(bool a_enabled) override;
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;
	/** @return The latest requested exterior setting, including changes awaiting a safe frame. */
	bool IsExteriorEnabled() const;
	/** @brief Stage an exterior preference from any thread; never touches engine or graphics state. */
	void SetExteriorEnabled(bool enabled);
	/** @brief Reconcile engine state at the next safe render boundary after a load. */
	void RequestRuntimeReset();
	bool IsPerformanceCostMeasurementReady() const override;
	const char* GetPerformanceCostMeasurementWaitText() const override { return "Waiting for volumetric lighting transition"; }
	/** @return Adaptive Balance tuning for the active renderer context, or neutral when unavailable. */
	GodrayProfile GetRuntimeGodrayProfile() const;
	virtual void PostPostLoad() override;
	virtual void SetupResources() override;
	/** @brief Warm the compute stages when the native volumetric shader loads. */
	void GenerateShaderPermutations(RE::BSShader* shader) override;
	virtual void EarlyPrepass() override;

	std::map<std::string, Util::GameSetting> hiddenVREnableSettings{
		{ "bEnableVolumetricLighting:Display", { "Enable VL Shaders (INI) ",
												   "Enables volumetric lighting effects by creating shaders. "
												   "Needed at startup. ",
												   0x1ed63d8, true, false, true } },
		{ "bVolumetricLightingEnable:Display", { "Enable VL (INI))", "Enables volumetric lighting. ", 0x3485360, true, false, true } },
		{ "bVolumetricLightingEnabled_143232EF0", { "Enable VL (Papyrus) ",
													  "Enables volumetric lighting. "
													  "This is the Papyrus command. ",
													  REL::Relocate<uintptr_t>(0x3232ef0, 0, 0x3485362), true, false, true } },
	};

	std::map<std::string, Util::GameSetting> hiddenVRWeatherUpdateSettings{
		{ "bVolumetricLightingUpdateWeather:Display", { "Enable Volumetric Lighting (Weather) (INI) ",
														  "Enables volumetric lighting for weather. "
														  "Only used during startup and used to set bVLWeatherUpdate.",
														  0x3485361, true, false, true } },
		{ "bVLWeatherUpdate", { "Enable VL (Weather)", "Enables volumetric lighting for weather.", 0x3485363, true, false, true } },
	};

	virtual bool SupportsVR() override { return true; };
	virtual bool IsCore() const override { return true; };

	RE::BSImagespaceShader* GetOrCreateGenerateCS(RE::BSComputeShader* computeShader);
	RE::BSImagespaceShader* GetOrCreateRaymarchCS(RE::BSComputeShader* computeShader);
	RE::BSImagespaceShader* GetOrCreateBlurHCS(RE::BSComputeShader* computeShader);
	RE::BSImagespaceShader* GetOrCreateBlurVCS(RE::BSComputeShader* computeShader);
	/** Require compatible Reverse Z passes and recover only at a fresh density generation. */
	bool AdmitDepthDispatch(bool replacementAvailable, bool beginsGeneration);
	/** Reject application of a volume whose current generation could not complete. */
	bool IsDepthDispatchRejected() const;
	/** @brief Whether the current render area and camera are safe for replacement blur dispatch. */
	bool HasValidBlurDimensions() const { return blurDimensionsValid; }
	/** @brief Bind active blur bounds and camera data at b1 after selecting a replacement shader. */
	void SetDimensionsCB() const;
	/** @brief Set both active-area dispatch axes, keeping horizontal VR groups within each eye. */
	void SetGroupCountsHCS(uint32_t& threadGroupCountX, uint32_t& threadGroupCountY) const;
	/** @brief Set both active-area dispatch axes for the vertical blur. */
	void SetGroupCountsVCS(uint32_t& threadGroupCountX, uint32_t& threadGroupCountY) const;

	// hooks

	struct CopyResource
	{
		static void thunk(ID3D11DeviceContext* a_this, ID3D11Resource* a_renderTarget, ID3D11Resource* a_renderTargetSource);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct RenderDepth
	{
		static void thunk();
		static inline REL::Relocation<decltype(thunk)> func;
	};

private:
	using VolumetricLightingDescriptor = RE::BSVolumetricLightingRenderData;

	struct ApplyVolumetricLighting_VolumetricLightingDescriptor_Get
	{
		static VolumetricLightingDescriptor* thunk();
		static inline REL::Relocation<decltype(thunk)> func;
	};

	static const char* FromUnits(int32_t value, int32_t unitScale);
	static VolumetricLightingDescriptor& GetVLDescriptor();
	static void SetVLQuality(VolumetricLightingDescriptor& descriptor, std::uint32_t quality);
	static void RenderVolumetricLighting(VolumetricLightingDescriptor* descriptor, RE::NiCamera* camera, bool flag);

	void DrawVolumetricLightingSettings(int32_t& quality, TextureSize& customSize, bool isInterior);
	TextureSize& FetchCurrentSizeInUnits(bool interior);
	bool TryGetActiveGodrayProfile(GodrayProfile& profile) const;
	void SanitizeSettings();
	bool IsRuntimeTransitionBlocked() const;
	void ApplyRuntimeTarget(const VolumetricLightingRuntime::Target& target, const VolumetricLightingRuntime::Changes& changes);
	void UpdateBlurDimensions();
	void ClearVolumetricLightingTargets(bool reuseClearedTargets = false);
	std::optional<uint32_t> depthTargetsClearedFrame;
	uint64_t depthTargetsClearedGeneration = 0;
	std::array<ID3D11View*, 14> depthClearedViews{};
	bool depthDispatchRejected = false;
	bool depthDispatchWarningLogged = false;
	uint32_t depthDispatchRejectedFrame = 0;
	static int32_t ClampQualityIndex(int32_t quality);
	static TextureSize ClampTextureSize(const TextureSize& size);

	enum class Quality : uint8_t
	{
		Low,
		Medium,
		High,
		Custom,
		Count
	};

	const char* QualityNames[static_cast<uint8_t>(Quality::Count)] = { "Low", "Medium", "High", "Custom" };

	TextureSize exteriorSizeInUnits;
	TextureSize interiorSizeInUnits;
	TextureSize defaultSizeHigh;

	TextureSize* gVolumetricLightingSizeHigh = nullptr;
	TextureSize* gVolumetricLightingSizeMedium = nullptr;
	TextureSize* gVolumetricLightingSizeLow = nullptr;

	std::atomic_bool runtimeResetRequested{ true };
	std::atomic_bool runtimeReady{ false };
	VolumetricLightingRuntime::Controller runtimeController;
	bool enabledAtBoot = false;
	bool runtimeEnabled = false;
	bool initialised = false;
	bool inInterior = false;
	VolumetricLightingDescriptor runtimeDescriptor{};

	struct VLData
	{
		int32_t screenX;
		int32_t screenY;
		int32_t screenXMin1;
		int32_t screenYMin1;
		int32_t eyeWidth;
		uint32_t horizontalGroupsPerEye;
		uint32_t pad[2];
		float4 cameraData;
	};
	STATIC_ASSERT_ALIGNAS_16(VLData);
	static_assert(sizeof(VLData) == 48);
	VLData vlData = VLData();
	ConstantBuffer* vlDataCB = nullptr;
	bool blurDimensionsValid = false;

	static constexpr int32_t BlurThreadGroupSizeX = 256;
	static constexpr int32_t BlurThreadGroupSizeY = 256;
	static constexpr int32_t BlurWindow = 12;

	struct ComputeShaderWrapper
	{
		RE::BSImagespaceShader* shader = nullptr;
		bool allocationFailureLogged = false;
	};
	/** @brief Keep compile identities alive for queued tasks and attach native dispatch state when available. */
	static RE::BSImagespaceShader* GetOrCreateShader(ComputeShaderWrapper& wrapper,
		const char* name, const char* fileName, RE::BSComputeShader* computeShader);
	ComputeShaderWrapper generateCS, raymarchCS, blurHCS, blurVCS;
};
