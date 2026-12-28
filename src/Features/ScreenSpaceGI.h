#pragma once

#include "Utils/RuntimeToggle.h"

#include "Buffer.h"
#include "OCUEffectFoveationClient.h"
#include "ScreenSpaceGIFoveationPolicy.h"
#include <algorithm>

namespace ScreenSpaceGIDetail
{
	struct FoveatedMask;
}

namespace Util
{
	struct ShaderCompileTiming;
}

struct ScreenSpaceGI : Feature
{
private:
	Util::RuntimeToggle runtimeToggle{ !REL::Module::IsVR() };
	static constexpr std::string_view MOD_ID = "130375";

public:
	/** @brief Read or stage the preference without touching render-owned settings. */
	bool IsEnabledRequested() const { return runtimeToggle.Get(); }
	void SetEnabled(bool enabled) { runtimeToggle.Set(enabled); }

	bool inline SupportsVR() override { return true; }

	virtual inline std::string GetName() override { return "Screen Space GI"; }
	virtual inline std::string GetShortName() override { return "ScreenSpaceGI"; }
	virtual inline bool IsCore() const override { return true; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		std::string desc =
			"Adds indirect lighting and shading where nearby surfaces block light.";
		if (REL::Module::IsVR()) {
			desc +=
				"\nIn VR, use AO only for lowest cost, AO + GI for a lighter GI baseline, or Reference for highest quality. Half/Quarter Res can reduce cost further.";
		}
		return std::make_pair(
			desc,
			std::vector<std::string>{
				"Realistic indirect lighting",
				"Enhanced ambient occlusion",
				"Improved visual depth and atmosphere",
				"Temporal denoising for smooth results",
				"Configurable quality and performance settings" });
	}

	virtual void RestoreDefaultSettings() override;
	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	/** Native presets retain the requested On/Off state and runtime-specific defaults. */
	std::vector<std::string> GetPerformancePresetNames() const override;
	std::string GetPerformancePresetName() const override;
	bool ApplyPerformancePreset(std::string_view a_name) override;
	std::string_view ResolveAutomaticPerformancePreset(std::string_view a_name) const override;
	/** Stage effects and next-start resources; current allocations remain fixed. */
	void SetGIEnabled(bool a_enabled);
	void SetGIResourcesRequested(bool a_enabled);
	void DrawResourceSettings();
	void DrawResourceStatus() const;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Reports staged changes before the next render pass applies them. */
	bool IsPerformanceToggleEnabled() const override { return IsEnabledRequested(); }
	/** Uses the native switch without resetting detailed settings. */
	void SetPerformanceToggleEnabled(bool a_enabled) override { SetEnabled(a_enabled); }
	virtual bool IsPerformanceCostMeasurementReady() const override;
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return settings.Enabled; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;
	/** Reports whether the feature is loaded and its current effect switch is on. */
	bool IsRuntimeEnabled() const;
	/** Reports saved FOV intent and whether the current configuration admits masked AO. */
	ScreenSpaceGIFoveation::Status GetFoveationStatus() const;
	/** Stage shared-mask selection and synchronize its shader settings. */
	void SetFoveationEnabled(bool a_enabled);
	void DrawFoveationSettings();
	void DrawOCUEffectFoveationSettings();
	/** Stage optional sampling for the next render pass; shared by UI and DevBench. */
	void SetOCUEffectFoveationEnabled(bool a_enabled);

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	/** @brief Registers the loading-screen listener that queues temporal history resets. */
	virtual void PostPostLoad() override;
	virtual void SetupResources() override;
	virtual void SetupRenderTargetResources() override;
	virtual void ClearShaderCache() override;
	bool CompileComputeShaders(Util::ShaderCompileTiming* a_timing = nullptr, bool a_prepareCache = false);

	/** Checks the prepared native shader cohort, independently of the current render route. */
	bool RequiredShadersOK() const;
	bool ShadersOK();
	/** @brief Compiles the currently admitted SSGI permutation set before relatch. */
	bool PrewarmShaders(Util::ShaderCompileTiming* a_timing = nullptr);

	void DrawSSGI();
	/** @brief Applies native SSAO compatibility before world rendering, even when this feature is unloaded. */
	void SyncVanillaSSAO();

private:
	bool UseStereoReprojection(bool a_runGI) const;
	bool ShadersOK(const ScreenSpaceGIDetail::FoveatedMask& a_mask) const;
	bool ShadersOK(const ScreenSpaceGIDetail::FoveatedMask& a_mask, bool a_runGI, bool a_useStereoReproject) const;
	void UpdateSB(const ScreenSpaceGIDetail::FoveatedMask& a_mask);

public:
	//////////////////////////////////////////////////////////////////////////////////

	bool recompileFlag = false;
	uint outputAoIdx = 0;
	uint outputIlIdx = 0;
	bool idleOutputsCleared = false;
	bool previousGeometryActive = false;
	std::atomic_bool queuedResetHistory{ true };

	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;

		static bool Register();
	};

	struct CenterDispatchRect
	{
		uint x = 0;
		uint y = 0;
		uint width = 0;
		uint height = 0;
	};

	struct CenterRectCacheState
	{
		uint frameWidth = 0;
		uint frameHeight = 0;
		bool isVR = false;
		float scale = -1.0f;
		float feather = -1.0f;
		float horizontalScale = 1.0f;
		std::array<float2, 2> centerOffsets{};
		std::array<CenterDispatchRect, 2> rects{};
	} centerRectCache;

	static constexpr int kResourceProfileFullGI = 0;
	static constexpr int kResourceProfileAOOnly = 1;

	struct Settings
	{
		bool Enabled = !REL::Module::IsVR();
		bool EnableGI = REL::Module::IsVR() ? false : true;  // AO only for VR by default
		bool EnableExperimentalSpecularGI = false;
		bool EnableVanillaSSAO = false;
		bool AOInteriorsOnly = REL::Module::IsVR() ? true : false;
		bool ILInteriorsOnly = REL::Module::IsVR() ? true : false;
		// performance/quality
		uint NumSlices = REL::Module::IsVR() ? 3u : 4u;
		uint NumSteps = REL::Module::IsVR() ? 6u : 8u;  // AO preset for VR
		bool EnableAdaptiveSampling = true;
		int ResolutionMode = REL::Module::IsVR() ? 0 : 1;  // Full Res for VR, Half Res for SE/AE
		int ResourceProfile = REL::Module::IsVR() ? kResourceProfileAOOnly : kResourceProfileFullGI;
		float VRCullDistance = REL::Module::IsVR() ? 1500.0f : 0.0f;  // Distance culling is VR-only
		float CenterFullResMaskScale = 0.0f;                          // runtime cache; SSGI FOV derives this from the shared VR foveation profile
		bool EnableFoveated = REL::Module::IsVR() ? true : false;
		bool ExperimentalOCUEffectFoveation = false;
		bool EnableStereoSync = false;    // VR-only bilateral cross-eye stabilization pass
		bool UseStereoReproject = false;  // VR-only exact cross-eye transfer for AO/diffuse GI when compatible
		// visual
		float MinScreenRadius = 0.01f;
		float AORadius = 256.f;
		float GIRadius = 256.f;
		float Thickness = 32.f;
		float2 DepthFadeRange = { 4e4, 5e4 };
		// gi
		float GISaturation = 0.8f;
		float GIDistanceCompensation = 0.f;
		// mix
		float AOPower = REL::Module::IsVR() ? 1.8f : 1.0f;
		float GIStrength = 1.0f;
		// denoise
		bool EnableTemporalDenoiser = REL::Module::IsVR() ? false : true;
		bool EnableBlur = REL::Module::IsVR() ? false : true;
		float DepthDisocclusion = .1f;
		float NormalDisocclusion = .1f;  // Legacy preset key; temporal rejection uses depth.
		uint MaxAccumFrames = 16;
		float BlurRadius = 2.f;
		float DistanceNormalisation = 2.f;
		bool operator==(const Settings&) const = default;
	} settings;

	int activeResourceProfile = REL::Module::IsVR() ? kResourceProfileAOOnly : kResourceProfileFullGI;
	bool resourceProfileLatched = false;

	/** Latch once after startup presets; target/device rebuilds keep this session's allocation policy. */
	void LatchResourceProfile()
	{
		if (!resourceProfileLatched) {
			activeResourceProfile = std::clamp(settings.ResourceProfile, kResourceProfileFullGI, kResourceProfileAOOnly);
			resourceProfileLatched = true;
		}
	}

	bool HasGIResources() const { return activeResourceProfile == kResourceProfileFullGI; }
	bool IsResourceProfileRestartPending() const { return resourceProfileLatched && settings.ResourceProfile != activeResourceProfile; }
#ifdef DEVBENCH_BRIDGE_ENABLED
	const char* GetPerformanceComparisonBlockReason(const json& target) const override
	{
		return IsResourceProfileRestartPending() || target.value("ResourceProfile", settings.ResourceProfile) != activeResourceProfile ?
		           "SSGI resource profile requires a restart" :
		           nullptr;
	}
#endif
	bool IsGIActive() const { return settings.EnableGI && HasGIResources(); }
	bool IsSpecularGIActive() const { return IsGIActive() && settings.EnableExperimentalSpecularGI; }

	struct SSGICB
	{
		float4x4 PrevInvViewMat[2];
		float2 NDCToViewMul[2];
		float2 NDCToViewAdd[2];

		float2 TexDim;
		float2 RcpTexDim;  //
		float2 FrameDim;
		float2 RcpFrameDim;  //
		uint AOOutputResolved;

		uint NumSlices;
		uint NumSteps;

		float MinScreenRadius;  //
		float AORadius;
		float GIRadius;
		float EffectRadius;
		float Thickness;  //
		float2 DepthFadeRange;
		float DepthFadeScaleConst;

		float GISaturation;  //
		float GIDistanceCompensation;
		float GICompensationMaxDist;
		float pad1;

		float AOPower;  //
		float GIStrength;

		float DepthDisocclusion;
		float NormalDisocclusion;
		uint MaxAccumFrames;  //

		float BlurRadius;
		float DistanceNormalisation;
		float VRCullDistance;
		float CenterFullResMaskScale;
		float4 CenterFullResMaskOffsets;
		float CenterFullResMaskHorizontalScale;
		float CenterFullResMaskFeather;
		float CenterDispatchOffsetX;
		float CenterDispatchOffsetY;
		float CenterDispatchSizeX;
		float CenterDispatchSizeY;
		float pad[2];
	};
	STATIC_ASSERT_ALIGNAS_16(SSGICB);
	eastl::unique_ptr<ConstantBuffer> ssgiCB;
	SSGICB ssgiCBData{};
	eastl::unique_ptr<ConstantBuffer> ocuEffectCB;
	OCUEffectFoveation::Client ocuEffectClient;
	std::atomic_bool ocuEffectActive{ false };
	std::atomic<const char*> ocuEffectStatus{ "OCU peripheral sampling disabled" };

	eastl::unique_ptr<Texture2D> texNoise = nullptr;
	eastl::unique_ptr<Texture2D> texWorkingDepth = nullptr;
	winrt::com_ptr<ID3D11UnorderedAccessView> uavWorkingDepth[5] = { nullptr };
	eastl::unique_ptr<Texture2D> texPrevGeo = nullptr;
	eastl::unique_ptr<Texture2D> texRadiance = nullptr;
	eastl::unique_ptr<Texture2D> texRadianceTemp = nullptr;
	winrt::com_ptr<ID3D11UnorderedAccessView> uavRadiance[5] = { nullptr };
	eastl::unique_ptr<Texture2D> texNormal = nullptr;
	winrt::com_ptr<ID3D11UnorderedAccessView> uavNormal[5] = { nullptr };
	eastl::unique_ptr<Texture2D> texAccumFrames[2] = { nullptr };
	eastl::unique_ptr<Texture2D> texAo[2] = { nullptr };
	eastl::unique_ptr<Texture2D> texIlY[2] = { nullptr };
	eastl::unique_ptr<Texture2D> texIlCoCg[2] = { nullptr };
	eastl::unique_ptr<Texture2D> texGiSpecular[2] = { nullptr };
	eastl::unique_ptr<Texture2D> texCenterAo = nullptr;

	inline std::tuple<ID3D11ShaderResourceView*, ID3D11ShaderResourceView*, ID3D11ShaderResourceView*, ID3D11ShaderResourceView*> GetOutputTextures()
	{
		if (!(loaded && settings.Enabled) || outputAoIdx >= 2 || outputIlIdx >= 2 || !texAo[outputAoIdx])
			return { nullptr, nullptr, nullptr, nullptr };

		return {
			texAo[outputAoIdx]->srv.get(),
			texIlY[outputIlIdx] ? texIlY[outputIlIdx]->srv.get() : nullptr,
			texIlCoCg[outputIlIdx] ? texIlCoCg[outputIlIdx]->srv.get() : nullptr,
			texGiSpecular[outputAoIdx] ? texGiSpecular[outputAoIdx]->srv.get() : nullptr
		};
	}

	winrt::com_ptr<ID3D11SamplerState> linearClampSampler = nullptr;
	winrt::com_ptr<ID3D11SamplerState> pointClampSampler = nullptr;

	winrt::com_ptr<ID3D11ComputeShader> prefilterDepthsCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> prefilterRadianceCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> prefilterNormalCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> prefilterNormalAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> radianceDisoccCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> radianceDisoccAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> giCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> giAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> giOCUEffectCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> giAOOnlyOCUEffectCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> giEye0OnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> giAOOnlyEye0OnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> centerGIMaskedAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> blurCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> stereoSyncCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> stereoSyncAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> reprojectCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> reprojectAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> upsampleCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> upsampleAOOnlyCompute = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> centerBlendAOOnlyCompute = nullptr;
};
