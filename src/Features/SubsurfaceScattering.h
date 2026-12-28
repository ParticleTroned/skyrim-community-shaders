#pragma once

#include <array>
#include <mutex>

#include "Buffer.h"
#include "SubsurfaceScattering/DeferredInput.h"
#include "Utils/LazyShader.h"

#define SSSS_N_SAMPLES 21

struct SubsurfaceScattering : Feature
{
private:
	static constexpr std::string_view MOD_ID = "114114";

public:
	struct DiffusionProfile
	{
		float BlurRadius;
		float Thickness;
		float3 Strength;
		float3 Falloff;
	};

	struct Settings
	{
		bool EnableSubsurfaceScattering = true;
		uint EnableCharacterLighting = false;
		float CharacterLightingStrength = 1.0f;
		int SSMode = 1;
		DiffusionProfile BaseProfile{ REL::Module::IsVR() ? 0.5f : 1.0f, 1.0f, { 0.48f, 0.41f, 0.28f }, { 0.56f, 0.56f, 0.56f } };
		DiffusionProfile HumanProfile{ REL::Module::IsVR() ? 0.5f : 1.0f, 1.0f, { 0.48f, 0.41f, 0.28f }, { 1.0f, 0.37f, 0.3f } };
		uint BurleySamples = 16;
		float4 MeanFreePathBase = { 0.56f, 0.56f, 0.56f, 2.67f };
		float4 MeanFreePathHuman = { 1.0f, 0.37f, 0.3f, 2.67f };
		// Burley-only: per-sex human skin controls.
		float HumanMaleSSSIntensity = 1.0f;
		float HumanMaleSSSSaturation = 1.0f;
		float HumanMaleSSSBrightness = 1.0f;
		float HumanMaleSSSBaseSaturation = 1.0f;
		float HumanFemaleSSSIntensity = 1.0f;
		float HumanFemaleSSSSaturation = 1.0f;
		float HumanFemaleSSSBrightness = 1.0f;
		float HumanFemaleSSSBaseSaturation = 1.0f;
	};

	Settings settings;

	float CharacterLightingStrengthOriginal = -1.0f;

	struct alignas(16) Kernel
	{
		float4 Sample[SSSS_N_SAMPLES];
	};
	STATIC_ASSERT_ALIGNAS_16(Kernel);

	struct alignas(16) BlurCB
	{
		Kernel BaseKernel;
		Kernel HumanKernel;
		float4 BaseProfile;
		float4 HumanProfile;
		float SSSS_FOVY;
		uint BurleySamples;
		uint ActiveDim[2];
		float4 MeanFreePathBase;
		float4 MeanFreePathHuman;
		uint BufferDim[2];
		uint ReceiverY0[2];
		SSS::Regions DispatchRects;
		uint DispatchSplit;
		uint ReceiverY1[2];
		uint dispatchPad;
	};
	STATIC_ASSERT_ALIGNAS_16(BlurCB);
	static_assert(sizeof(BlurCB) == 816);
	static_assert(offsetof(BlurCB, ActiveDim) == 712);
	static_assert(offsetof(BlurCB, BufferDim) == 752);
	static_assert(offsetof(BlurCB, ReceiverY0) == 760);
	static_assert(offsetof(BlurCB, DispatchRects) == 768);
	static_assert(offsetof(BlurCB, DispatchSplit) == 800);
	static_assert(offsetof(BlurCB, ReceiverY1) == 804);

	ConstantBuffer* blurCB = nullptr;
	BlurCB blurCBData{};

	bool validMaterial = true;
	bool updateKernels = true;
	/** Render-thread snapshots; uncertainty and budget exhaustion retain full coverage. */
	struct SkinBounds
	{
		static constexpr uint32_t kMaximumBounds = 128;
		std::array<RE::NiBound, kMaximumBounds> spheres{};
		uint32_t count = 0;
		bool fullScreen = false;
		bool Empty() const { return !fullScreen && count == 0; }
		void Clear()
		{
			count = 0;
			fullScreen = false;
		}
		void Add(RE::BSGeometry* a_geometry);
	} skinBounds;

	/** Conservative skin/hair receivers and their separable intermediate support. */
	SSS::DispatchPlan GetDispatchPlan() const;

	Texture2D* blurHorizontalTemp = nullptr;

	Util::LazyShader<ID3D11ComputeShader> horizontalSSBlur;
	Util::LazyShader<ID3D11ComputeShader> verticalSSBlur;
	Util::LazyShader<ID3D11ComputeShader> burleySS;
	RE::BGSKeyword* isBeastRaceKeyword = nullptr;

	virtual inline std::string GetName() override { return "Subsurface Scattering"; }
	virtual inline std::string GetShortName() override { return "SubsurfaceScattering"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline std::string_view GetShaderDefineName() override { return "SSS"; }
	virtual bool IsCore() const override { return true; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kCharacters; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Lets light pass through skin for softer character lighting.",
			{ "Realistic skin lighting",
				"Light penetration simulation",
				"Separate profiles for different materials",
				"Enhanced character appearance",
				"Configurable scattering properties" }
		};
	}

	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	virtual void SetupResources() override;
	virtual void SetupRenderTargetResources() override;
	virtual void Reset() override;
	virtual void RestoreDefaultSettings() override;

	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return settings.EnableSubsurfaceScattering; }
	bool AreSettingsEnabled() const override { return true; }  // Character lighting is independent of skin scattering.
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Uses the native master switch while preserving detailed settings. */
	void SetPerformanceToggleEnabled(bool a_enabled) override { settings.EnableSubsurfaceScattering = a_enabled; }
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;

	float3 Gaussian(DiffusionProfile& a_profile, float variance, float r);
	float3 Profile(DiffusionProfile& a_profile, float r);
	void CalculateKernel(DiffusionProfile& a_profile, Kernel& kernel);
	bool EnsureBlurHorizontalTemp(const RE::BSGraphics::RenderTargetData& a_main, uint32_t a_width, uint32_t a_height, bool a_throwOnFailure = true);

	/** Scatters and materializes into the same scene target used by deferred composition. */
	SSS::DeferredInput DrawSSS(const RE::BSGraphics::RenderTargetData& a_main, bool a_deferCopy = false);

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void ClearShaderCache() override;
	ID3D11ComputeShader* GetComputeShaderHorizontalBlur();
	ID3D11ComputeShader* GetComputeShaderVerticalBlur();
	ID3D11ComputeShader* GetComputeShaderBurley();

	virtual void DataLoaded() override;
	virtual void PostPostLoad() override;

	void BSLightingShader_SetupSkin(RE::BSRenderPass* Pass);

	struct Hooks
	{
		struct BSLightingShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		static void Install()
		{
			static std::once_flag installed;
			std::call_once(installed, [] {
				stl::write_vfunc<0x6, BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
				logger::info("[SSS] Installed hooks");
			});
		}
	};

	virtual bool SupportsVR() override { return true; };
};
