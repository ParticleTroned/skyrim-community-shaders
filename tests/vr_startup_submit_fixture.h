#pragma once

// GPU dispatch and vendor observations are injected; admission, repair proof,
// candidate scheduling and accepted stereo publication compile from production.

#include "Features/Upscaling/FSRHostLifecyclePolicy.h"
#include "Features/Upscaling/VRLoadingState.h"
#include "Features/Upscaling/VRPresentationTypes.h"
#include "Features/Upscaling/VRRenderScaleTransitionTypes.h"
#include "Features/Upscaling/VRRenderScaleTypes.h"
#include "Features/Upscaling/VRStartupRenderTargetSize.h"
#include "Features/Upscaling/VRSubmitInputReusePolicy.h"
#include "Features/Upscaling/VRVendorRelatchPolicy.h"
#include "vr_submit_resource_fixture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>

struct float2
{
	float x = 0, y = 0;
};
#include "Features/Upscaling/FoveatedRegionPlan.h"
struct State
{
	uint32_t frameCount = 100, lastWorldRenderFrame = 100, lastCompletedWorldRenderFrame = 100;
	std::atomic_uint32_t worldLoadTransitionEndFrame{ 200 }, saveLoadSafeModeEndFrame{ 200 };
	bool pendingPostLoadRuntimeReset = false, worldLoad = true, saveLoad = true, engineIdle = true;
	float2 screenSize{ 128, 48 };
	bool IsWorldLoadTransitionActive() const { return worldLoad; }
	bool IsSaveLoadSafeModeActive() const { return saveLoad; }
	bool IsEngineSaveLoadKnownIdle() const { return engineIdle; }
	bool IsEngineSaveLoadActivityActive() const { return !engineIdle; }
};
namespace vr
{
	enum EVREye
	{
		Eye_Left,
		Eye_Right
	};
	enum EVRCompositorError
	{
		VRCompositorError_None,
		VRCompositorError_AlreadySubmitted,
		VRCompositorError_RequestFailed,
		VRCompositorError_DoNotHaveFocus,
		VRCompositorError_InvalidTexture,
		VRCompositorError_TextureIsOnWrongDevice,
		VRCompositorError_TextureUsesUnsupportedFormat,
		VRCompositorError_SharedTexturesNotSupported,
		VRCompositorError_InvalidBounds,
		VRCompositorError_IncompatibleVersion,
		VRCompositorError_IsNotSceneApplication,
		VRCompositorError_IndexOutOfRange
	};
	enum EColorSpace
	{
		ColorSpace_Auto,
		ColorSpace_Gamma
	};
	enum ETextureType
	{
		TextureType_DirectX,
		TextureType_OpenGL
	};
	struct Texture_t
	{
		void* handle = nullptr;
		ETextureType eType = TextureType_DirectX;
		EColorSpace eColorSpace = ColorSpace_Gamma;
	};
	struct VRTextureBounds_t
	{
		float uMin = 0, vMin = 0, uMax = 1, vMax = 1;
	};
}
namespace RE::RENDER_TARGETS_DEPTHSTENCIL
{
	inline constexpr unsigned kMAIN = 0;
}
namespace RE::RENDER_TARGETS
{
	inline constexpr unsigned kVR_FRAMEBUFFER = 0;
}
namespace REX::W32
{
	template <class T>
	T* AsReal(T* input)
	{
		return input;
	}
}
inline bool FAILED(long result) { return result < 0; }
#define IID_PPV_ARGS(output) output
struct DepthTarget
{
	ID3D11Texture2D* texture = nullptr;
	ID3D11ShaderResourceView* depthSRV = nullptr;
};
struct FixtureRenderer
{
	struct Depths
	{
		std::array<DepthTarget, 1> depthStencils;
	} depths;
	struct Targets
	{
		std::array<DepthTarget, 1> renderTargets;
	} targets;
	auto& GetDepthStencilData() { return depths; }
	auto& GetRuntimeData() { return targets; }
};
namespace globals
{
	struct ShaderCache
	{
		bool requested = true;
		bool IsEnableRequested() const { return requested; }
	};
	inline ShaderCache* shaderCache = nullptr;
	inline State* state = nullptr;
	namespace game
	{
		inline void* ui = nullptr;
		inline FixtureRenderer* renderer = nullptr;
	}
}
namespace logger
{
	template <class... Args>
	void info(const char*, Args...)
	{}
}
namespace magic_enum
{
	constexpr auto enum_name(auto) { return ""; }
}
inline bool gameLoadStarted = false;
inline bool HasVRGameLoadStarted() { return gameLoadStarted; }
inline uint64_t tickMs = 100;
inline uint64_t GetTickCount64() { return tickMs; }
inline bool physicalMenu = false, otherMenu = false, unresolvedStabilizer = false, deferMask = true;
using UpscalingDetail::GetVRLoadingState;
inline std::atomic_uint32_t g_vrMenuPresentationTailEndFrame{ 0 };
inline auto GetVRFpsStabilizerSyncOwnerLocked()
{
	const auto& loading = GetVRLoadingState();
	return VRVendorRelatchPolicy::StabilizerSyncOwner{ { loading.Serial(), loading.CloseFrame() }, 1 };
}
inline std::optional<VRVendorRelatchPolicy::StabilizerSyncOutcome> GetVRFpsStabilizerSyncOutcomeLocked(
	const VRVendorRelatchPolicy::StabilizerSyncOwner&)
{
	return unresolvedStabilizer ? std::nullopt : std::optional(VRVendorRelatchPolicy::StabilizerSyncOutcome::Resolved);
}
inline bool IsLoadingMenuContextActive() { return physicalMenu; }
inline bool IsLoadingMenuPhysicallyOpen() { return physicalMenu; }
inline bool IsMainMenuContextActive() { return false; }
inline bool IsNonLoadingVRMenuPresentationContextActive() { return otherMenu; }
inline bool IsRaceSexMenuContextActive(void*) { return false; }
inline bool IsVRRaceSexMenuEventContextActive(const State*) { return false; }
inline bool IsFrameTailActive(const State* state, const std::atomic_uint32_t& tail) { return tail > state->frameCount; }
inline bool IsVRLoadingPresentationTailActive(const State*) { return physicalMenu; }
inline bool IsSaveLoadTransitionContextActive(const State* state) { return state->saveLoad; }
inline bool HasCompletedVRWorldFrameAfterLatestLoad(const State* state) { return state->lastCompletedWorldRenderFrame > GetVRLoadingState().CloseFrame(); }
inline bool ShouldDeferHMDClearMask() { return deferMask; }
inline uint32_t ClampPositiveDimension(float value) { return std::isfinite(value) && value > 0 ? uint32_t(value) : 0; }
inline uint32_t ClampQualityModeUInt(uint32_t value) { return std::min(value, 6u); }
inline uint32_t ElapsedFrames(uint32_t first, uint32_t last) { return last >= first ? last - first : 0; }
inline uintptr_t GetCOMIdentityAddress(ID3D11Resource* input) { return reinterpret_cast<uintptr_t>(input); }
inline bool TryGetTexture2DDesc(ID3D11Resource* input, D3D11_TEXTURE2D_DESC& desc)
{
	if (!input)
		return false;
	desc = static_cast<ID3D11Texture2D*>(input)->desc;
	return true;
}
inline constexpr uint32_t DXGI_FORMAT_UNKNOWN = 0;
inline constexpr uint64_t kVRPostLoadCompositorQuarantineMaxMilliseconds = 500;
inline constexpr uint32_t kVRRenderTransitionCompositorStableStereoFrames = 2, kVRPostLoadCompositorStableStereoFrames = 2;
#ifdef DEVBENCH_BRIDGE_ENABLED
namespace VRRenderScaleDevBenchBridge
{
	enum class SubmitFreshnessWork
	{
		InputSanitizationEyes
	};
	inline void RecordSubmitFreshnessWork(SubmitFreshnessWork, uint32_t) {}
}
#endif

struct Upscaling
{
	using UpscaleMethod = UpscalingContracts::UpscaleMethod;
	using VRUpscalingTransitionOrigin = UpscalingContracts::VRUpscalingTransitionOrigin;
	using VRRenderScaleDesiredProfile = UpscalingContracts::VRRenderScaleDesiredProfile;
	using VRRenderScaleTransitionState = UpscalingContracts::VRRenderScaleTransitionState;
	using VRRenderScalePresentationObservation = UpscalingContracts::VRRenderScalePresentationObservation<>;
	using VRRenderScalePresentationPath = UpscalingContracts::VRRenderScalePresentationPath;
#include "vr_startup_submit_types.h"
	RuntimeResolutionPlan runtimeResolutionPlan;
	struct Settings
	{
		bool renderScaleStartupTargets = true;
		uint32_t qualityMode = 5;
	} settings;
	struct PerfModeState
	{
		using BootSnapshot = UpscalingContracts::VRRenderScaleBootSnapshot;
		BootSnapshot boot;
		uint32_t trueHMDEyeWidth = 128, trueHMDEyeHeight = 96;
		bool eligible = true;
		bool IsEligible(const Settings&, UpscaleMethod) const { return eligible; }
		const auto& GetBootSnapshot() const { return boot; }
	} perfMode;
	UpscalingContracts::VRRenderScaleHotPresentationContract presentationContract;
	auto ReadVRRenderScalePresentationContract() const { return presentationContract; }
	auto GetVRRenderScaleTransitionSnapshot() const
	{
		UpscalingContracts::VRRenderScaleTransitionSnapshot result;
		result.state = presentationContract.state;
		result.targetEpoch = presentationContract.targetEpoch;
		result.applied = presentationContract.applied;
		result.stable = presentationContract.stable;
		return result;
	}
	const auto& GetRuntimeResolutionPlan() const { return runtimeResolutionPlan; }
	VRRenderScaleTransitionState ReadVRRenderScaleState() const { return presentationContract.state; }
	static uint32_t ClampDLSSPresetUInt(uint32_t value) { return value; }
	std::array<std::unique_ptr<Texture2D>, 2> vrIntermediateColorIn, vrIntermediateColorOut;
	struct VendorEye
	{
		const Texture2D* colorIn;
		const Texture2D* colorOut;
	};
	VendorEye BorrowVendorEye(uint32_t eye) const { return { vrIntermediateColorIn[eye].get(), vrIntermediateColorOut[eye].get() }; }
	uint32_t vrIntermediateTextureGeneration = 9;
	bool lost = false, vendorReset = false, pendingTransition = false, latched = true, presentation = true;
	bool clearSucceeds = true, keepaliveSucceeds = true;
	unsigned clearDispatches = 0, inputDeferralBypasses = 0, fadeReleases = 0, keepaliveAttempts = 0;
	UpscaleMethod configured = UpscaleMethod::kDLSS;
	UpscaleMethod GetRuntimeUpscaleMethod() const { return runtimeResolutionPlan.upscaleMethod; }
	UpscaleMethod GetConfiguredUpscaleMethodForTransition() const { return configured; }
	bool IsVRRenderScaleModeLatched() const { return latched; }
	bool IsPresentationUpscalingActive() const { return presentation; }
	bool IsSubmitStageDeviceLost() const { return lost; }
	bool IsOpenCompositeUpscalingBlocked() const { return false; }
	bool IsRenderDocUpscalingBlocked() const { return false; }
	bool IsVRRelatchQueued() const { return pendingPerfModeRenderTargetRecreate.load(); }
	bool IsPerfModeRenderTargetRecreateInProgress() const { return perfModeRenderTargetRecreateInProgress.load(); }
	bool HasPendingVRUpscalingTransition() const { return pendingTransition || pendingVRRenderScaleRequest.has_value(); }
	bool HasVRNativeRestoreGuardEpoch() const { return false; }
	bool IsVRNativeRestorePresentationGuardActive() const { return false; }
	struct
	{
		bool quarantined = false;
		bool IsHostFSRStateQuarantined() const { return quarantined; }
	} fidelityFX;
	bool loaded = true, stabilizer = true;
	std::atomic_bool deferredVRRenderScaleRequestPending{ false };
	std::recursive_mutex perfModeRenderTargetRecreateQueueMutex;
	std::mutex pendingVRRenderScaleRequestMutex;
	std::optional<VRRenderScaleDesiredProfile> pendingVRRenderScaleRequest;
	VRRenderScaleDesiredProfile configuredProfile;
	unsigned requests = 0;
	void (*onPublished)(Upscaling&) = nullptr;
	VRRenderScaleDesiredProfile GetPendingVRRenderScaleDesiredProfile() const { return pendingVRRenderScaleRequest.value_or(configuredProfile); }
	UpscalingContracts::VRRenderScaleRequestQueueResult QueueVRRenderScaleRequest(
		UpscaleMethod method, bool enabled, uint32_t quality, uint32_t preset, bool fsr4)
	{
		++requests;
		pendingVRRenderScaleRequest = VRRenderScaleDesiredProfile{
			.pending = true,
			.requestID = requests,
			.transitionEpoch = 4,
			.method = method,
			.qualityMode = quality,
			.renderScaleModePreference = enabled,
			.renderScaleModeEnabled = enabled,
			.dlssPreset = preset,
			.perfModeEnabled = enabled,
			.fsr4RuntimeEnabled = fsr4,
		};
		if (onPublished)
			onPublished(*this);
		return { UpscalingContracts::VRRenderScaleRequestQueueDisposition::Published, requests, 4 };
	}
	static constexpr auto kQualityModeMaxIndex = UpscalingContracts::kQualityModeMaxIndex;
	static uint32_t ScaleVRRenderDimension(uint32_t, float);
	VRStartupRenderTargetSize startupRenderTargetSize;
	bool IsVRStartupNativeFallbackRestartRequired() const { return false; }
	void DecideStartupRenderTargetSize(uint32_t, uint32_t);
	VRVendorRelatchPolicy::PreLoadReadiness vrPreLoadReadiness;
	bool IsPerfModeActive() const { return latched; }
	bool GetVRRenderScaleModeRequested() const { return globals::shaderCache->IsEnableRequested() && configuredProfile.renderScaleModeEnabled; }
	uint32_t GetVRUpscalingApplyBlockReasonsForAPI() const { return pendingTransition ? 1u : 0u; }
	auto ApplyCSMenuUpscalingTransition(UpscaleMethod method, bool enabled, uint32_t quality, uint32_t preset, const char*, VRUpscalingTransitionOrigin origin)
	{
		Require(origin == VRUpscalingTransitionOrigin::VRAPI, "Pre-load publication bypassed API admission");
		return QueueVRRenderScaleRequest(method, enabled, quality, preset, configuredProfile.fsr4RuntimeEnabled);
	}
	void ServiceVRPreLoadRenderScaleReadiness();
	void BindVRInitialSaveLoadProfile();
	bool IsVRRenderScaleTransitionEpochCurrent(uint64_t epoch) const { return presentationContract.targetEpoch == epoch; }
	bool IsVRFpsStabilizerSyncActive() const { return stabilizer; }
	bool HasLiveVRRenderScaleProviderNeutralRecoveryWorker() const { return false; }
	void ClearVRRenderScalePreMutationNativeFallback() {}
	bool TryRetireVRRenderScalePostMutationSerializationLocked() { return true; }
	void ReleaseVRLoadingFadeInHoldLocked(const char*) { ++fadeReleases; }
	static uint64_t GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(VRPostLoadCompositorHoldRoute) { return 6500; }

	std::atomic_bool postLoadRuntimeResetPending{ false }, pendingPerfModeRenderTargetRecreate{ false },
		perfModeRenderTargetRecreateInProgress{ false }, vrInitialLoadPresentationProtectionActive{ true },
		vrPostLoadCompositorHoldLoadingMenuClosed{ true }, vrRenderScaleTerminalFailureSignaled{ false },
		vrPostLoadCompositorPrePoseCycleQuarantined{ false }, vrPostLoadCompositorCycleDrainPending{ false };
	std::atomic_uint32_t pendingVRFpsStabilizerSyncFrame{ 0 }, submitStageVendorResumeFrame{ 0 };
	mutable std::mutex vrPostLoadCompositorHoldMutex, vrRenderScalePhysicalMutationMutex;
	std::atomic_uint64_t vrPostLoadCompositorHoldLoadingSerial{ 1 }, vrStartupRenderScaleActivationEpoch{ 4 },
		vrPostLoadCompositorHoldStartTickMs{ 100 }, vrPostLoadCompositorHoldEpoch{ 12 },
		vrRenderScaleUnresolvedPhysicalMutationEpoch{ 0 }, vrRenderScalePostMutationSerializationEpoch{ 4 };
	std::atomic_uint32_t vrPostLoadCompositorHoldState{ uint32_t(VRPostLoadCompositorHoldState::Holding) },
		vrPostLoadCompositorHoldRoute{ uint32_t(VRPostLoadCompositorHoldRoute::MainMenuLoad) },
		vrPostLoadCompositorHoldStartFrame{ 0 }, vrPostLoadCompositorHoldReleaseFrame{ 0 },
		vrPostLoadCompositorHoldReleaseMethod{ 0 }, vrPostLoadCompositorHoldReleaseGeneration{ 0 },
		vrPostLoadCompositorHoldCandidateMethod{ 0 }, vrPostLoadCompositorHoldCandidateGeneration{ 0 },
		vrPostLoadCompositorHoldCandidateTextureFormat{ 0 }, vrPostLoadCompositorHoldCandidateColorSpace{ 0 },
		vrPostLoadCompositorHoldCandidateStableFrame{ 0 }, vrPostLoadCompositorHoldCandidateStableFrameCount{ 0 };
	std::atomic_bool vrPostLoadCompositorHoldReleaseSubmitStage{ false }, vrPostLoadCompositorHoldCandidateSubmitStage{ false };
	std::atomic_uint64_t vrPostLoadCompositorHoldAwaitingSyncEpoch{ 0 }, vrPostLoadCompositorDeadlineFallbackHoldEpoch{ 0 },
		vrPostLoadCompositorDeadlineFallbackLoadingSerial{ 0 }, vrPostLoadCompositorDeadlineFallbackStartTickMs{ 0 },
		vrPostLoadCompositorHoldReleaseMutationEpoch{ 0 }, vrPostLoadCompositorHoldCandidateEyeMaskState{ 0 },
		vrPostLoadCompositorHoldReleaseAttemptEyeMaskState{ 0 }, vrPostLoadCompositorHoldReleasedEyeMaskState{ 0 },
		vrPostLoadCompositorQuarantinedCycleToken{ 0 }, vrPostLoadCompositorQuarantineDeadlineTickMs{ 0 };
	std::array<std::atomic_uintptr_t, 2> vrPostLoadCompositorHoldCandidateTextureIdentity{};
	VRPostLoadHMDMaskRepairEvidence vrPostLoadCompositorHoldFixedRepair, vrPostLoadCompositorHoldSubmitRepair;
	uint64_t vrPostLoadCompositorKeepaliveOccupiedCycleToken = 0, vrPostLoadCompositorInFlightCycleToken = 0;
	uint32_t vrPostLoadCompositorKeepaliveOccupiedEyeMask = 0, vrPostLoadCompositorReleaseOccupiedEyeMask = 0,
			 vrPostLoadCompositorUnknownOccupiedEyeMask = 0, vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask = 0,
			 vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask = 0, vrPostLoadCompositorInFlightSubmitCount = 0;
	std::array<uint64_t, 2> vrPostLoadCompositorReleaseOccupiedEpoch{};
	bool vrInitialSaveLoadHold = false;
	ReleasedStartupMask vrReleasedStartupMask;
	std::atomic_bool vrPostLoadRecoveryLivenessCueActive{ false };
	uint64_t vrPostLoadRecoveryLivenessCueCachedHoldEpoch = 0, vrPostLoadRecoveryLivenessCueCachedCycleToken = 0;
	bool vrPostLoadRecoveryLivenessCueCachedActive = false;
	float vrPostLoadRecoveryLivenessCueCachedLinearIntensity = 0;

	bool IsVRStartupRenderScaleRequest(uint64_t) const noexcept;
	uint64_t GetVRStartupActivationBudgetMs(uint64_t) const noexcept;
	bool IsVRStartupWorldReady(uint64_t, uint64_t) const;
	bool IsVRStartupActivationSafe(uint64_t) const;
	bool CanActivateVRRenderScaleDuringStartupGrace(uint64_t = 0) const;
	bool CanContinueVRStartupSubmitMasks() const;
	bool IsVRPostLoadCompositorHoldOwnedByLoadingSerial(uint64_t) const noexcept;
	bool IsVRInitialLoadPresentationProtectionActive() const noexcept;
	uint64_t BeginVRPostLoadCompositorSubmitScope(uint64_t);
	void EndVRPostLoadCompositorSubmitScope(uint64_t);
	bool IsVRPostLoadCompositorHoldActive() const noexcept;
	bool ShouldClearHMDMaskInPhase(HMDMaskClearPhase) const;
	void RecordVRPostLoadHMDMaskRepair(HMDMaskClearPhase, uint32_t, ID3D11UnorderedAccessView*, ID3D11ShaderResourceView*,
		uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, bool);
	void ResetVRPostLoadCompositorHoldLocked(VRPostLoadCompositorHoldState = VRPostLoadCompositorHoldState::Idle);
	void FinishVRInitialLoadPresentationProtectionLocked(bool = false);
	void FinishVRInitialLoadPresentationProtectionPhysicalLocked(bool);
	void QuarantineVRPostLoadCompositorCycleLocked(uint64_t);
	bool ShouldSuppressVRPostLoadCompositorSubmit(vr::EVREye, const vr::Texture_t*, const vr::VRTextureBounds_t*,
		const VRRenderScalePresentationObservation*, uint64_t, uint64_t&, VRPostLoadCompositorKeepaliveSubmission&);
	VRPostLoadCompositorKeepaliveDisposition CompleteVRPostLoadCompositorSubmit(vr::EVREye, vr::EVRCompositorError,
		uint64_t, uint64_t, uint64_t, uint64_t);
	bool SanitizeInput(uint32_t eye, bool peerProven, bool currentProven, uint32_t targetEye);
	bool ConsiderCandidate(uint32_t eye, uint64_t cycle, uint64_t& releaseToken, bool vendorEvaluated = true);
	VRRenderScalePresentationObservation Observation(uint32_t eye, bool vendorEvaluated = true) const;
	bool PrepareVRPostLoadCompositorKeepaliveLocked(const vr::Texture_t* texture, const vr::VRTextureBounds_t* bounds,
		uint64_t, VRPostLoadCompositorKeepaliveSubmission& result)
	{
		++keepaliveAttempts;
		if (!keepaliveSucceeds)
			return false;
		result.texture = *texture;
		if (bounds)
			result.bounds = *bounds;
		result.lifetime.copy_from(static_cast<ID3D11Texture2D*>(texture->handle));
		result.token = vrPostLoadCompositorHoldEpoch.load();
		return true;
	}
	bool TryRepairVRPostLoadFixedCompositorCandidate(ID3D11Texture2D*, const D3D11_TEXTURE2D_DESC&, UpscaleMethod,
		uint32_t, uint32_t, uint32_t) { return clearSucceeds; }
	bool MarkSubmitStageDeviceLostIfDeviceRemoved(const char*) const { return lost; }
	struct MaskDispatch
	{
		ID3D11UnorderedAccessView* color = nullptr;
		ID3D11ShaderResourceView* depth = nullptr;
		uint32_t inputWidth = 0, inputHeight = 0, outputWidth = 0, outputHeight = 0;
		uint32_t inputX = 0, outputX = 0, inputY = 0, outputY = 0;
		bool bypass = false, final = false;
	} lastMaskDispatch;
	bool DispatchHMDMaskClear(ID3D11UnorderedAccessView* color, ID3D11ShaderResourceView* depth,
		uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight,
		uint32_t inputX, uint32_t outputX, uint32_t inputY, uint32_t outputY, bool bypass, bool final)
	{
		Require(!final, "Input sanitation marked an output repair dispatch");
		lastMaskDispatch = { color, depth, inputWidth, inputHeight, outputWidth, outputHeight,
			inputX, outputX, inputY, outputY, bypass, final };
		++clearDispatches;
		if (bypass)
			++inputDeferralBypasses;
		return clearSucceeds;
	}
};

inline bool IsVendorUpscalingMethod(Upscaling::UpscaleMethod method)
{
	return method == Upscaling::UpscaleMethod::kDLSS || method == Upscaling::UpscaleMethod::kFSR;
}
inline bool IsRenderScaleQualityMode(uint32_t quality) { return quality != 0; }
inline bool HasPendingVRVendorRuntimeReset(const Upscaling& upscaling, Upscaling::UpscaleMethod) { return upscaling.vendorReset; }
inline bool HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(const Upscaling&) { return unresolvedStabilizer; }
inline bool ShouldDeferVRLoadingPresentationMaskRepair(const Upscaling&, const State*) { return deferMask; }
inline bool IsVRRenderScaleCurrentOrTargetRelevant(const Upscaling& u) { return u.latched; }
inline bool IsVRFixedVendorRuntimeStableForPostLoad(const Upscaling&) { return false; }
inline bool IsVRFixedVendorOutputSubmitTexture(const Upscaling&, ID3D11Texture2D*) { return false; }
inline bool IsVRNativeEngineOutputSubmitTexture(ID3D11Texture2D*) { return false; }
inline bool IsVRFixedVendorResolutionPlanOwnerExact(const Upscaling::RuntimeResolutionPlan&, Upscaling::UpscaleMethod) { return false; }
template <class... Args>
bool IsVRFixedVendorMaskRepairContractExact(Args&&...)
{
	return false;
}
template <class... Args>
void LogWarnOnceFmt(bool&, const char*, Args&&...)
{}

#include "vr_startup_submit_helpers.h"
#include "vr_startup_submit_methods.h"
#include "vr_submit_source_region.h"

inline bool Upscaling::SanitizeInput(uint32_t eyeIndex, bool peerInputFreshnessProven, bool currentProven, uint32_t targetEye)
{
	const bool vrRenderScaleMode = IsVRRenderScaleModeLatched(), transitionPresentationCooldown = false, presentationRenderTarget = false;
	const uint64_t activeTransitionEpoch = presentationContract.applied.transitionEpoch;
	const uint32_t activeContractGeneration = perfMode.boot.generation;
	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	const auto* state = globals::state;
	const uint32_t eyeWidthIn = perfMode.boot.renderEyeWidth, eyeHeightIn = perfMode.boot.renderEyeHeight;
	auto& depth = globals::game::renderer->depths.depthStencils[0];
	struct Identity
	{
		bool valid;
		bool IsValid() const { return valid; }
	} currentEyeInputIdentity{ currentProven };
#include "vr_startup_input_sanitation.h"
	return sanitizeSubmitStageInputEye(targetEye,
		{ .depthOffsetX = targetEye * eyeWidthIn, .depthWidth = eyeWidthIn, .depthHeight = eyeHeightIn });
}

inline Upscaling::VRRenderScalePresentationObservation Upscaling::Observation(uint32_t eye, bool vendorEvaluated) const
{
	const auto& boot = perfMode.boot;
	return {
		.valid = true,
		.path = vendorEvaluated ? VRRenderScalePresentationPath::VendorEvaluated : VRRenderScalePresentationPath::NativeOriginal,
		.eyeIndex = eye,
		.frame = globals::state->frameCount,
		.transitionEpoch = presentationContract.applied.transitionEpoch,
		.contractGeneration = boot.generation,
		.method = GetRuntimeUpscaleMethod(),
		.inputWidth = boot.renderEyeWidth,
		.inputHeight = boot.renderEyeHeight,
		.expectedInputWidth = boot.renderEyeWidth,
		.expectedInputHeight = boot.renderEyeHeight,
		.outputWidth = boot.displayEyeWidth,
		.outputHeight = boot.displayEyeHeight,
#ifdef DEVBENCH_BRIDGE_ENABLED
		.neuralCapture = {},
#endif
	};
}

inline bool Upscaling::ConsiderCandidate(uint32_t eye, uint64_t cycle, uint64_t& releaseToken, bool vendorEvaluated)
{
	const auto observation = Observation(eye, vendorEvaluated);
	const vr::Texture_t texture{ .handle = vrIntermediateColorOut[eye]->resource.get() };
	const vr::VRTextureBounds_t bounds{};
	VRPostLoadCompositorKeepaliveSubmission keepalive;
	return ShouldSuppressVRPostLoadCompositorSubmit(static_cast<vr::EVREye>(eye), &texture, &bounds,
		&observation, cycle, releaseToken, keepalive);
}
