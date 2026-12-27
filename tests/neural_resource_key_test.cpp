#include "Features/FoveatedCommon.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/FoveatedMaskCalibration.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>

using uint = unsigned int;
struct float2
{
	float x, y;
};
namespace RE
{
	struct MapMenu
	{
		static constexpr const char* MENU_NAME = "MapMenu";
	};
}
namespace globals
{
	struct StateFixture
	{
		bool inWorld = true, pendingPostLoadRuntimeReset = false;
		float2 screenSize{ 2000, 1800 };
	} stateStorage;
	auto* state = &stateStorage;
}
namespace globals::game
{
	bool isVR = true;
	struct UIFixture
	{
		bool mapOpen = false;
		bool IsMenuOpen(const char*) const { return mapOpen; }
	} uiStorage;
	auto* ui = &uiStorage;
	float elapsed = 0.01f;
	float* deltaTime = &elapsed;
	struct FrameBufferFixture
	{
		struct Position
		{
			float x = 0, y = 0, z = 0;
		};
		std::array<Position, 2> current{}, previous{};
		const Position& GetCameraPosAdjust(uint32_t eye) const { return current[eye]; }
		const Position& GetCameraPreviousPosAdjust(uint32_t eye) const { return previous[eye]; }
	} frameBufferCached;
}
namespace Util
{
	float2 ConvertToDynamic(float2 size) { return { size.x * 0.5f, size.y * 0.5f }; }
}
bool providerInstalled = true;
bool NeuralRendering::Runtime::IsInstalled() noexcept { return providerInstalled; }
const NeuralRendering::DriverSupport& NeuralRendering::Runtime::GetDriverSupport() noexcept
{
	static const DriverSupport support{ kMinimumNvidiaDriverRelease };
	return support;
}

namespace globals::features
{
	struct ReverseZFixture
	{
		bool active = false;
		bool IsActive() const { return active; }
		double GetAdditionalDepthBytesPerPixel() const { return active ? 20.25 : 0; }
	} reverseZ;
	struct AdapterFixture
	{
		bool IsNeuralRenderingHardwareSupported() const noexcept { return true; }
	} upscaling;
}

struct Upscaling
{
	enum class UpscaleMethod
	{
		kNONE,
		kTAA,
		kFSR,
		kDLSS
	};
	enum class DLSSSharpenerMode
	{
		RCAS
	};
	enum class VRUpscalingTransitionOrigin
	{
		CSMenu
	};
	static constexpr uint32_t kDLSSPresetK = 3, kQualityModeMaxIndex = 6;
	struct Settings
	{
		uint upscaleMethod = 3, upscaleMethodNoDLSS = 2, qualityMode = 3, dlssPreset = 3;
		uint renderScaleMode = 1, perfMode = 1, frameGenerationMode = 0;
		bool fsr4RuntimeEnable = true;
		bool neuralRenderingEnabled = true, neuralRenderingFovOnly = false;
		bool neuralRenderingRenderscaleFov = false, foveatedVendorDispatch = false;
		bool periphery_taa_enable = false;
		uint32_t neuralRenderingMode = 2;
		float foveatedCenterArea = 0.6f, periphery_taa_center_area = 0.3f;
		float periphery_taa_outer_scale = 0.8f, periphery_taa_center_blend_feather = 0.05f;
		float foveatedOuterBlendFeather = FoveatedCommon::kCenterFeather;
		bool foveatedDisableOuterFeather = true, foveatedPeripheryMaskVisualization = false;
		float neuralRenderingBlendFeather = 0.05f;
		bool foveatedBlendCurveEnabled = false;
		float foveatedBlendFalloff = 1.0f;
		FoveatedMaskCalibration::Reference foveatedCalibrationReference;
		FoveatedMaskCalibration::SetupConfirmation foveatedMaskSetup;
		float foveatedCenterHorizontalScale = 1.1f;
		float foveatedLeftEyeMaskOffsetX = 0, foveatedLeftEyeMaskOffsetY = 0;
		float foveatedRightEyeMaskOffsetX = 0, foveatedRightEyeMaskOffsetY = 0;
	} settings;
#include "neural_resource_key_types.h"
	struct FidelityFXFixture
	{
		bool runtime = false, failed = false, fsr4 = false, fsr4Failed = false;
		bool IsNvidiaAdapterDetected() const { return true; }
		bool IsRuntimeUpscalerFailureLatched() const { return failed; }
		bool ShouldUseRuntimeUpscalerForFSR(bool automatic = false) const { return runtime || (automatic && fsr4); }
		bool ShouldRequestRuntimeFsr4() const { return fsr4 && !fsr4Failed; }
		bool IsRuntimeFsr4FailureLatched() const { return fsr4Failed; }
		bool IsRuntimeFsr4Available() const { return fsr4; }
	};
	static FidelityFXFixture fidelityFX;
	bool loaded = true;
	bool neuralRenderingFeatureAvailable = true;
	bool requested = true, latched = true, active = true;
	mutable uint32_t liveRequestReads = 0;
	std::mutex pendingRequestMutex;
	// This boundary records reentry without aborting inside the noexcept caller.
	bool GetVRRenderScaleModeRequested() const
	{
		++liveRequestReads;
		return requested;
	}
	bool IsVRRenderScaleModeLatched() const { return latched; }
	bool GetVRRenderScaleModePreference() const { return requested; }
	bool IsVRRenderScaleModeActive() const { return active; }
	bool IsNeuralRenderingFovConfigurationAvailable() const { return settings.foveatedVendorDispatch && settings.foveatedCenterArea < 0.999f; }
	auto GetNeuralRenderingMode() const { return NeuralRendering::ConfiguredRenderingMode(settings.neuralRenderingMode); }
	static uint32_t ClampDLSSPresetUInt(uint32_t value) { return std::min(value, 5u); }
	static bool IsNeuralRenderingEnabled(const Settings&) noexcept;
	bool IsNeuralRenderingEnabled() const noexcept { return neuralRenderingFeatureAvailable && IsNeuralRenderingEnabled(settings); }
	bool IsNeuralRenderingUpscalingProfileAllowed(UpscaleMethod, uint32_t, bool) const noexcept;

	bool IsNeuralRenderingRenderScaleRequired() const noexcept;
	const char* GetNeuralRenderingUpscalingProfileBlocker(NeuralRendering::RenderingMode, UpscaleMethod, uint32_t, bool) const noexcept;
	bool IsNeuralRenderingUpscalingAvailable(NeuralRendering::RenderingMode) const noexcept;
	UpscaleMethod GetUpscaleMethod() const { return UpscaleMethod::kDLSS; }
	uint32_t GetEffectiveUpscalingQualityMode() const { return 3; }
	UpscaleMethod runtimeMethod = UpscaleMethod::kDLSS;
	UpscaleMethod GetRuntimeUpscaleMethod() const { return runtimeMethod; }
	uint32_t GetRuntimeQualityMode() const { return 3; }
	struct DesiredProfile
	{
		UpscaleMethod method = UpscaleMethod::kDLSS;
		uint32_t qualityMode = 3;
		bool renderScaleModeEnabled;
	};
	DesiredProfile GetPendingVRRenderScaleDesiredProfile() const
	{
		++liveRequestReads;
		return { UpscaleMethod::kDLSS, 3, requested };
	}
	bool IsNeuralRenderingUpscalingAvailable() const noexcept;
	bool IsNeuralRenderingRequested() const noexcept;
	bool IsFoveatedVendorDispatchEnabled(UpscaleMethod) const;
	bool IsPeripheryTAAEnabled(UpscaleMethod) const;
	bool IsPeripheryTAAPathActive(UpscaleMethod) const;
	VRRenderScaleResourceKey BuildVRRenderScaleResourceKey(const VRRenderScaleProfileSnapshot&) const;
	bool IsFSRRuntimePathActive(UpscaleMethod) const;
	bool IsFSRRuntimeFsr4PathActive(UpscaleMethod) const;
	uint32_t GetRuntimeDLSSPreset() const { return settings.dlssPreset; }
	bool IsRenderScaleModeRequested() const { return requested; }
	uint64_t GetVRVendorEffectiveWorkGateState() const { return 1; }
	bool GetRuntimeFSR4Enabled() const { return settings.fsr4RuntimeEnable; }
	bool d3d12SwapChainActive = false;
	enum class ResolutionOwner
	{
		Native,
		RenderScale
	};
	struct ResolutionPlan
	{
		float2 engineRenderSize{ 1000, 900 }, finalOutputSize{ 2000, 1800 };
		ResolutionOwner owner = ResolutionOwner::RenderScale;
	} runtimeResolutionPlan;
	const ResolutionPlan& GetRuntimeResolutionPlan() const { return runtimeResolutionPlan; }
	struct TransitionSnapshot
	{
		uint64_t targetEpoch = 1;
	} transition;
	const TransitionSnapshot& GetVRRenderScaleTransitionSnapshot() const { return transition; }
	uint64_t contractGeneration = 1;
	uint64_t GetVRVendorEvaluationContractGeneration(UpscaleMethod) const { return contractGeneration; }
	float2 resolutionScale{ 0.5f, 0.5f };
	bool mainMenuActive = false, loadingMenuActive = false, menuCameraMVsValid = true;
	bool IsMainMenuContextActive() const { return mainMenuActive; }
	bool IsLoadingMenuContextActive() const { return loadingMenuActive; }
	void PrepareMenuCameraMotionVectors() {}
	void EnsureRuntimeResolutionStateCurrent() {}
	unsigned historyResets = 0;
	void RequestHistoryReset() { ++historyResets; }
	float2 GetDefaultFoveatedMaskCenterOffset(uint32_t) const;
	float2 GetResolvedFoveatedMaskCenterOffset(uint32_t, bool) const;
	std::array<float2, 2> GetResolvedFoveatedMaskCenterOffsets(bool) const;
	float GetFoveatedBlendFalloff() const;
	void UpdateHistoryResetState(UpscaleMethod);
#include "upscaling_history_fields.h"
};
Upscaling::FidelityFXFixture Upscaling::fidelityFX;

bool IsRenderScaleQualityMode(uint32_t quality) { return quality != 0; }
bool IsRenderScaleMethodEligible(Upscaling::UpscaleMethod method)
{
	return globals::game::isVR && (method == Upscaling::UpscaleMethod::kFSR || method == Upscaling::UpscaleMethod::kDLSS);
}
constexpr float kFoveatedMaskOffsetAdjustMin = FoveatedMaskCalibration::kMinimumOffset;
constexpr float kFoveatedMaskOffsetAdjustMax = FoveatedMaskCalibration::kMaximumOffset;
constexpr float kFoveatedMaskOffsetResolvedMin = FoveatedCommon::kMaskOffsetMin;
constexpr float kFoveatedMaskOffsetResolvedMax = FoveatedCommon::kMaskOffsetMax;
constexpr float kPeripheryTAAOuterScaleMin = FoveatedCommon::kCenterScaleMin;
constexpr float kPeripheryTAAOuterScaleMax = FoveatedCommon::kCenterScaleMax;
#include "neural_resource_key_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

#include "upscaling_invalidation_test.h"

int main()
{
	try {
		using Method = Upscaling::UpscaleMethod;
		using Mode = NeuralRendering::RenderingMode;
		using Backend = Upscaling::VRRenderScaleBackendKind;
		Upscaling upscaling;
		upscaling.settings.foveatedCalibrationReference.version = FoveatedMaskCalibration::kReferenceVersion;
		upscaling.settings.foveatedCalibrationReference.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		upscaling.settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(upscaling.settings);
		Upscaling::VRRenderScaleProfileSnapshot profile{};
		profile.valid = profile.active = true;
		profile.method = Method::kDLSS;
		profile.displayEyeWidth = 2000;
		profile.displayEyeHeight = 1800;
		profile.renderEyeWidth = 1000;
		profile.renderEyeHeight = 900;
		{
			std::scoped_lock requestLock(upscaling.pendingRequestMutex);
			const auto key = upscaling.BuildVRRenderScaleResourceKey(profile);
			Require(upscaling.liveRequestReads == 0, "Resource-key construction reentered the live pending-request query under its lock");
			Require(key.foveatedVendorDispatch && !key.peripheryTAA, "Full-image reduced NR must reserve its VR dispatch resources");
		}
		globals::features::reverseZ.active = true;
		const auto reversedKey = upscaling.BuildVRRenderScaleResourceKey(profile);
		Require(reversedKey.reversedDepth && reversedKey.additionalDepthBytesPerPixel > 0, "Depth format and cost are missing from resource identity");
		globals::features::reverseZ.active = false;
		// Desired resources must exist before the incoming mode has latched.
		upscaling.requested = upscaling.latched = upscaling.active = false;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).foveatedVendorDispatch, "Target resources must not depend on the previous live latch");
		Require(!upscaling.IsNeuralRenderingRequested(), "Resource planning must not bypass runtime NR admission");
		upscaling.requested = upscaling.latched = upscaling.active = true;
		for (const bool vr : { false, true })
			for (const auto method : { Method::kNONE, Method::kTAA, Method::kDLSS, Method::kFSR })
				for (const auto mode : { Mode::FullResolution, Mode::Foveated, Mode::ReducedResolution })
					for (const bool enabled : { false, true })
						for (const bool available : { false, true })
							for (const bool masked : { false, true })
								for (const bool fov : { false, true })
									for (const bool taa : { false, true }) {
										globals::game::isVR = vr;
										profile.method = method;
										upscaling.settings.neuralRenderingMode = static_cast<uint32_t>(mode);
										upscaling.settings.neuralRenderingEnabled = enabled;
										upscaling.neuralRenderingFeatureAvailable = available;
										upscaling.settings.neuralRenderingRenderscaleFov = masked;
										upscaling.settings.foveatedVendorDispatch = fov;
										upscaling.settings.periphery_taa_enable = taa;
										NeuralRendering::NormalizeRenderingCoverage(upscaling.settings, vr);
										const bool expectedDispatch = upscaling.IsFoveatedVendorDispatchEnabled(method);
										const bool expectedTAA = upscaling.IsPeripheryTAAEnabled(method);
										const auto reads = upscaling.liveRequestReads;
										std::scoped_lock requestLock(upscaling.pendingRequestMutex);
										const auto key = upscaling.BuildVRRenderScaleResourceKey(profile);
										Require(upscaling.liveRequestReads == reads, "Resource keys must not read unrelated pending state");
										Require(key.foveatedVendorDispatch == expectedDispatch && key.peripheryTAA == expectedTAA, "Settled resource keys must match runtime dispatch for every mode");
										Require(key.valid && key.contextCount == (vr ? 2u : 1u), "Runtime-specific resource identity must remain intact");
									}
		providerInstalled = false;
		globals::game::isVR = true;
		profile.method = Method::kDLSS;
		upscaling.settings.neuralRenderingEnabled = true;
		upscaling.settings.foveatedVendorDispatch = upscaling.settings.periphery_taa_enable = true;
		const auto missingProvider = upscaling.BuildVRRenderScaleResourceKey(profile);
		Require(!upscaling.IsNeuralRenderingRequested() && missingProvider.foveatedVendorDispatch && missingProvider.peripheryTAA,
			"Missing NR provider must preserve normal FOV and periphery TAA resources despite the saved master preference");
		providerInstalled = true;
		profile.active = false;
		const auto inactive = upscaling.BuildVRRenderScaleResourceKey(profile);
		Require(inactive.backend == Backend::None && !inactive.foveatedVendorDispatch && !inactive.peripheryTAA, "Native recovery must not request scaled vendor resources");
		profile.active = true;
		profile.method = Method::kFSR;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSRHost, "Host FSR selection changed");
		profile.fsr4RuntimeEnabled = upscaling.fidelityFX.fsr4 = true;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSR4Runtime,
			"NVIDIA host-to-automatic planning must use the target preference");
		profile.fsr4RuntimeEnabled = false;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSRHost,
			"NVIDIA automatic-to-host planning must use the target preference");
		upscaling.fidelityFX.fsr4 = false;
		upscaling.fidelityFX.runtime = true;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSRRuntime, "Runtime FSR selection changed");
		profile.fsr4RuntimeEnabled = upscaling.fidelityFX.fsr4 = true;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSR4Runtime, "FSR4 selection changed");
		upscaling.fidelityFX.fsr4Failed = true;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSRRuntime, "FSR4 fallback changed");
		upscaling.fidelityFX.failed = true;
		Require(upscaling.BuildVRRenderScaleResourceKey(profile).backend == Backend::FSRHost, "Runtime FSR fallback changed");
		CheckUpscalingInvalidation();
		std::cout << "NR resource-key lock, target identity, runtime parity, fallback and FOV invalidation checks passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
