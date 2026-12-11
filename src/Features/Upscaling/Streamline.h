#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "FrameTelemetryRing.h"
#	include "VRRenderScaleRetryTelemetry.h"
#endif

#include "../../Buffer.h"
#include "../../State.h"
#include "../../Utils/Logging.h"
#include "DLSSResultPolicy.h"
#include "DLSSViewportCrop.h"
#include "ReflexBackend.h"
#include "StreamlineFrameTokenPublication.h"
#include "VRRelatchDrainFence.h"
#include "VRRelatchDrainPolicy.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <d3d11_4.h>
#include <directx/d3d12.h>
#include <mutex>
#include <vector>

#define NV_WINDOWS

#pragma warning(push)
#pragma warning(disable: 4471)
#include <sl.h>
#include <sl_consts.h>
#include <sl_dlss.h>
#include <sl_matrix_helpers.h>
#include <sl_pcl.h>
#include <sl_version.h>
#pragma warning(pop)

namespace UpscalingTextures
{
	struct VRInputSourceDescriptions;
}

class Streamline
{
public:
	static constexpr const wchar_t* PluginDir = L"Data\\Shaders\\Upscaling\\Streamline";

	Streamline() = default;
	~Streamline();

	inline std::string GetShortName() { return "Streamline"; }

	bool enabledAtBoot = false;
	std::atomic_bool initialized{ false };
	std::atomic_bool triedInitialization{ false };
	std::atomic_bool featureCheckComplete{ false };

	std::atomic_bool featureDLSS{ false };
	std::atomic_bool featureReflex{ false };
	std::atomic_bool featurePCL{ false };
	std::atomic_bool reflexSupportedOnCurrentAdapter{ false };

	sl::ViewportHandle viewport{ 0 };
	sl::ViewportHandle viewportRight{ 1 };
	enum class DLSSViewportRole : uint8_t
	{
		FullEye = 0,
		FoveatedCenter,
		// Submit-stage foveated DLSS needs isolated Streamline viewport state.
		SubmitStageFoveatedCenter,
		Count
	};
	enum class DLSSPassRoute : uint8_t
	{
		Main,
		Submit,
		Count
	};
	static constexpr std::size_t kDLSSPassRouteCount =
		static_cast<std::size_t>(DLSSPassRoute::Count);
	static constexpr std::size_t kDLSSPassEyeCount = 2;
	static constexpr std::size_t kDLSSPassTelemetryFrameCount = 4;
	struct DLSSPassTelemetrySnapshot
	{
		bool valid = false;
		uint32_t frame = 0;
		std::array<std::array<uint32_t, kDLSSPassEyeCount>, kDLSSPassRouteCount> attempts{};
		std::array<std::array<uint32_t, kDLSSPassEyeCount>, kDLSSPassRouteCount> successes{};
	};
	/** Returns an invalid snapshot when development diagnostics are not built. */
	[[nodiscard]] DLSSPassTelemetrySnapshot GetDLSSPassTelemetrySnapshot(
		uint32_t a_frame) const noexcept;
	struct DLSSViewportCropTelemetrySnapshot
	{
		bool valid = false;
		bool evaluationSucceeded = false;
		uint32_t frame = 0;
		uint64_t captureEpoch = 0, compositorCycle = 0;
		DLSSPassRoute route = DLSSPassRoute::Main;
		uint32_t eyeIndex = 0;
		DLSSViewportRole viewportRole = DLSSViewportRole::FullEye;
		uint32_t viewport = UINT32_MAX;
		uint64_t generation = 0;
		UpscalingDLSS::ViewportCrop current{};
		UpscalingDLSS::ViewportCrop previous{};
		bool continuous = false;
		bool sameFrameReplay = false;
		bool cropReset = true;
		bool effectiveReset = true;
		UpscalingDLSS::CropHistoryResetReason resetReason =
			UpscalingDLSS::CropHistoryResetReason::InvalidDescriptor;
		float motionVectorScaleX = 1.0f;
		float motionVectorScaleY = 1.0f;
	};
	/** Returns an invalid snapshot when development diagnostics are not built. */
	[[nodiscard]] DLSSViewportCropTelemetrySnapshot
	GetDLSSViewportCropTelemetrySnapshot(
		DLSSViewportRole a_role,
		uint32_t a_eyeIndex) const noexcept;
	static constexpr uint32_t kVRDLSSViewportRoleCount = static_cast<uint32_t>(DLSSViewportRole::Count);
	static constexpr uint32_t kVRDLSSViewportSlotCount = 2;
	static constexpr uint32_t kVRDLSSSlotViewportBase = 0x1000;
	static constexpr uint32_t kVRDLSSSlotViewportRoleStride = 0x100;
	static constexpr uint32_t kVRDLSSSlotViewportEyeStride = 2;
	static constexpr uint32_t GetDLSSViewportRoleIndex(DLSSViewportRole a_role)
	{
		const auto roleIndex = static_cast<uint32_t>(a_role);
		return roleIndex < kVRDLSSViewportRoleCount ? roleIndex : static_cast<uint32_t>(DLSSViewportRole::FullEye);
	}
	static constexpr uint32_t MAX_RESOLUTION = 8192;
#ifdef DEVBENCH_BRIDGE_ENABLED
	mutable std::mutex dlssPassTelemetryMutex;
	UpscalingTelemetry::FrameTelemetryRing<
		DLSSPassTelemetrySnapshot,
		kDLSSPassTelemetryFrameCount>
		dlssPassTelemetryFrames;
	mutable std::mutex dlssViewportCropTelemetryMutex;
	std::array<
		std::array<DLSSViewportCropTelemetrySnapshot, kDLSSPassEyeCount>,
		kVRDLSSViewportRoleCount>
		dlssViewportCropTelemetry{};
#endif
	HMODULE interposer = NULL;

	// SL Interposer Functions
	PFun_slInit* slInit{};
	PFun_slShutdown* slShutdown{};
	PFun_slIsFeatureSupported* slIsFeatureSupported{};
	PFun_slIsFeatureLoaded* slIsFeatureLoaded{};
	PFun_slSetFeatureLoaded* slSetFeatureLoaded{};
	PFun_slEvaluateFeature* slEvaluateFeature{};
	PFun_slAllocateResources* slAllocateResources{};
	PFun_slSetTagForFrame* slSetTagForFrame{};
	PFun_slFreeResources* slFreeResources{};
	PFun_slGetFeatureRequirements* slGetFeatureRequirements{};
	PFun_slGetFeatureVersion* slGetFeatureVersion{};
	PFun_slUpgradeInterface* slUpgradeInterface{};
	PFun_slSetConstants* slSetConstants{};
	PFun_slGetNativeInterface* slGetNativeInterface{};
	PFun_slGetFeatureFunction* slGetFeatureFunction{};
	PFun_slGetNewFrameToken* slGetNewFrameToken{};
	PFun_slSetD3DDevice* slSetD3DDevice{};

	// DLSS specific functions
	PFun_slDLSSGetOptimalSettings* slDLSSGetOptimalSettings{};
	PFun_slDLSSGetState* slDLSSGetState{};
	PFun_slDLSSSetOptions* slDLSSSetOptions{};

	// PCL marker delivery remains owned by Streamline.
	PFun_slPCLSetMarker* slPCLSetMarker{};
	PFun_slPCLSetOptions* slPCLSetOptions{};

	using FrameTokenCoordinator =
		StreamlineFrameTokenPublication::Coordinator<sl::FrameToken*>;
	using FrameTokenSnapshot = FrameTokenCoordinator::Snapshot;
	FrameTokenCoordinator frameTokenCoordinator;
	Util::OnceFlag frameTokenSDKErrorLogged;
	Util::OnceFlag frameTokenNullErrorLogged;
	Util::OnceFlag frameTokenMismatchErrorLogged;

	bool isRTXBelow40series = false;
	struct DLSSOptionsCache
	{
		bool valid = false;
		bool startupAllocationComplete = false;
		uint32_t viewport = UINT32_MAX;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = 0;
		bool isHDR = false;
		bool useLegacyProfile = false;
	};
	struct DLSSFrameConstantsCache
	{
		sl::Constants constants{};
		bool valid = false;
		uint32_t frame = 0;
		std::uintptr_t frameToken = 0;
		uint32_t viewport = UINT32_MAX;
		uint32_t eyeIndex = 0;
		uint32_t viewportRole = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = 0;
		uint32_t extentInWidth = 0;
		uint32_t extentInHeight = 0;
		uint32_t extentInLeft = 0;
		uint32_t extentInTop = 0;
		uint32_t extentOutWidth = 0;
		uint32_t extentOutHeight = 0;
		uint32_t extentOutLeft = 0;
		uint32_t extentOutTop = 0;
		int32_t viewportScaleXQ = 0;
		int32_t viewportScaleYQ = 0;
		int32_t pinholeOffsetXQ = 0;
		int32_t pinholeOffsetYQ = 0;
		UpscalingDLSS::ViewportCrop currentCrop{};
		UpscalingDLSS::ViewportCrop previousCrop{};
		uint64_t cropGeneration = 0;
		uint32_t cropResetReason = 0;
		int32_t motionVectorScaleXQ = 0;
		int32_t motionVectorScaleYQ = 0;
		bool cropContinuous = false;
		int32_t jitterXQ = 0;
		int32_t jitterYQ = 0;
		bool historyResetRequested = false;
		uint64_t constantsIdentity = 0;
	};

	struct VRDLSSViewportSlot
	{
		bool valid = false;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = 0;
		uint64_t lastUse = 0;
		uint64_t generation = 0;
		sl::ViewportHandle viewport[2] = { sl::ViewportHandle(0), sl::ViewportHandle(1) };
		bool resourcesAllocated[2] = { false, false };
		DLSSOptionsCache optionsCache[2]{};
		UpscalingDLSS::SuccessfulCropHistory cropHistory[2]{};
	};

	DLSSOptionsCache nonVRDLSSOptionsCache{};
	UpscalingDLSS::SuccessfulCropHistory nonVRDLSSCropHistory{};
	VRDLSSViewportSlot vrDLSSViewportSlots[kVRDLSSViewportRoleCount][kVRDLSSViewportSlotCount]{};
	static constexpr uint32_t kDLSSFrameConstantsCacheSize = 16;
	std::array<DLSSFrameConstantsCache, kDLSSFrameConstantsCacheSize> dlssFrameConstantsCache{};
	uint64_t vrDLSSViewportUseCounter = 0;
	uint64_t vrDLSSViewportGenerationCounter = 0;
	std::array<bool, 2> activeDLSSViewportResourcesAllocated = {};
	ID3D11Query* pendingDLSSResourceFreeIdleFence = nullptr;
	VRRelatchDrainPolicy::Proof dlssRelatchDrainProof;
	VRRelatchDrainFence dlssRelatchDrainFence;
	winrt::com_ptr<ID3D11Device> dlssRelatchDrainDevice;
	struct VRDLSSSlotRecycleFence
	{
		ID3D11Query* query = nullptr;
		uint32_t victimSlot = kVRDLSSViewportSlotCount;
	};
	std::array<VRDLSSSlotRecycleFence, kVRDLSSViewportRoleCount> pendingVRDLSSSlotRecycleIdleFences{};

	Reflex::Backend reflexBackend;
	DLSSResultPolicy::BudgetWarningThrottle dlssBudgetWarningThrottle;
	bool lastDLSSFailureDuplicatedConstants = false;

	struct DLSSDispatchDiagnostics
	{
		const char* label = "DLSS Evaluate";
		uint32_t frame = 0;
		uint32_t eyeIndex = 0;
		sl::ViewportHandle requestedViewport{ 0 };
		sl::ViewportHandle resolvedViewport{ 0 };
		sl::Extent extentIn{};
		sl::Extent extentOut{};
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = 0;
		DLSSViewportRole viewportRole = DLSSViewportRole::FullEye;
		float viewportScaleX = 1.0f;
		float viewportScaleY = 1.0f;
		bool croppedViewport = false;
		UpscalingDLSS::ViewportCrop currentCrop{};
		UpscalingDLSS::ViewportCrop previousCrop{};
		uint64_t cropGeneration = 0;
		UpscalingDLSS::CropHistoryResetReason cropResetReason =
			UpscalingDLSS::CropHistoryResetReason::InvalidDescriptor;
		bool cropContinuous = false;
		bool cropSameFrameReplay = false;
		bool cropReset = true;
		float motionVectorScaleX = 1.0f;
		float motionVectorScaleY = 1.0f;
		float pinholeOffsetX = 0.0f;
		float pinholeOffsetY = 0.0f;
		bool submitStageVRDLSS = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		float jitterX = 0.0f;
		float jitterY = 0.0f;
		bool colorBuffersHDR = false;
		bool presentationUpscalingActive = false;
		bool renderScaleActive = false;
		bool foveatedDispatchEnabled = false;
		bool peripheryTAAEnabled = false;
		bool historyResetRequested = false;
		bool optionsCacheValid = false;
		uint32_t optionsCacheViewport = UINT32_MAX;
		uint32_t optionsCacheOutputWidth = 0;
		uint32_t optionsCacheOutputHeight = 0;
		uint32_t optionsCacheQualityMode = 0;
		uint32_t optionsCacheDLSSPreset = 0;
		bool optionsCacheHDR = false;
		bool optionsCacheLegacyProfile = false;
		sl::FrameToken* frameToken = nullptr;
		ID3D11Resource* colorIn = nullptr;
		ID3D11Resource* colorOut = nullptr;
		ID3D11Resource* depth = nullptr;
		ID3D11Resource* motionVectors = nullptr;
		ID3D11Resource* reactiveMask = nullptr;
		ID3D11Resource* transparencyMask = nullptr;
#endif
	};

#ifdef DEVBENCH_BRIDGE_ENABLED
	static constexpr std::size_t kDLSSDevBenchTraceCapacity = 256;
	enum class DLSSDevBenchTraceStage : uint8_t
	{
		ConstantsCacheReuse,
		SetConstants,
		Evaluate
	};
	enum class DLSSDevBenchTraceSignatureField : uint8_t
	{
		Frame,
		FrameToken,
		RequestedViewport,
		ResolvedViewport,
		EyeIndex,
		ViewportRole,
		OutputWidth,
		OutputHeight,
		QualityMode,
		DLSSPreset,
		ExtentInLeft,
		ExtentInTop,
		ExtentInWidth,
		ExtentInHeight,
		ExtentOutLeft,
		ExtentOutTop,
		ExtentOutWidth,
		ExtentOutHeight,
		ViewportScaleX,
		ViewportScaleY,
		PinholeOffsetX,
		PinholeOffsetY,
		JitterX,
		JitterY,
		HistoryReset,
		ColorBuffersHDR,
		SubmitStageVR,
		ColorInput,
		ColorOutput,
		Depth,
		MotionVectors,
		ReactiveMask,
		TransparencyMask,
		CameraViewToClip,
		ClipToCameraView,
		ClipToLensClip,
		ClipToPrevClip,
		PrevClipToClip,
		ConstantsJitterOffset,
		MotionVectorScale,
		CameraPinholeOffset,
		CameraPosition,
		CameraUp,
		CameraRight,
		CameraForward,
		CameraNear,
		CameraFar,
		CameraFOV,
		CameraAspectRatio,
		MotionVectorsInvalidValue,
		DepthInverted,
		CameraMotionIncluded,
		MotionVectors3D,
		Reset,
		OrthographicProjection,
		MotionVectorsDilated,
		MotionVectorsJittered,
		MinRelativeLinearDepthObjectSeparation,
		Count
	};
	struct DLSSDevBenchConstantsPayload
	{
		std::array<uint32_t, 16> cameraViewToClip{};
		std::array<uint32_t, 16> clipToCameraView{};
		std::array<uint32_t, 16> clipToLensClip{};
		std::array<uint32_t, 16> clipToPrevClip{};
		std::array<uint32_t, 16> prevClipToClip{};
		std::array<uint32_t, 2> jitterOffset{};
		std::array<uint32_t, 2> motionVectorScale{};
		std::array<uint32_t, 2> cameraPinholeOffset{};
		std::array<uint32_t, 3> cameraPosition{};
		std::array<uint32_t, 3> cameraUp{};
		std::array<uint32_t, 3> cameraRight{};
		std::array<uint32_t, 3> cameraForward{};
		uint32_t cameraNear = 0;
		uint32_t cameraFar = 0;
		uint32_t cameraFOV = 0;
		uint32_t cameraAspectRatio = 0;
		uint32_t motionVectorsInvalidValue = 0;
		uint32_t minRelativeLinearDepthObjectSeparation = 0;
		uint8_t depthInverted = 0;
		uint8_t cameraMotionIncluded = 0;
		uint8_t motionVectors3D = 0;
		uint8_t reset = 0;
		uint8_t orthographicProjection = 0;
		uint8_t motionVectorsDilated = 0;
		uint8_t motionVectorsJittered = 0;
	};
	struct DLSSDevBenchTraceSignature
	{
		uint64_t traceSessionID = 0;
		uint32_t frame = 0;
		uint32_t frameToken = 0;
		uint64_t frameTokenAddress = 0;
		uint32_t requestedViewport = UINT32_MAX;
		uint32_t resolvedViewport = UINT32_MAX;
		uint32_t eyeIndex = 0;
		uint32_t viewportRole = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = 0;
		uint32_t extentInLeft = 0;
		uint32_t extentInTop = 0;
		uint32_t extentInWidth = 0;
		uint32_t extentInHeight = 0;
		uint32_t extentOutLeft = 0;
		uint32_t extentOutTop = 0;
		uint32_t extentOutWidth = 0;
		uint32_t extentOutHeight = 0;
		int32_t viewportScaleXQ = 0;
		int32_t viewportScaleYQ = 0;
		int32_t pinholeOffsetXQ = 0;
		int32_t pinholeOffsetYQ = 0;
		int32_t jitterXQ = 0;
		int32_t jitterYQ = 0;
		bool historyResetRequested = false;
		bool colorBuffersHDR = false;
		bool submitStageVRDLSS = false;
		uint64_t colorIn = 0;
		uint64_t colorOut = 0;
		uint64_t depth = 0;
		uint64_t motionVectors = 0;
		uint64_t reactiveMask = 0;
		uint64_t transparencyMask = 0;
		DLSSDevBenchConstantsPayload constants{};
	};
	struct DLSSDevBenchTraceCall
	{
		uint64_t sequence = 0;
		uint64_t timestampQPC = 0;
		uint64_t compositorCycleToken = 0;
		uint32_t threadID = 0;
		int32_t resultCode = 0;
		DLSSDevBenchTraceStage stage = DLSSDevBenchTraceStage::SetConstants;
		std::array<char, 64> label{};
		DLSSDevBenchTraceSignature signature{};
	};
	struct DLSSDevBenchTraceRecord
	{
		uint64_t constantsChangedFieldMask = 0;
		uint64_t evaluationChangedFieldMask = 0;
		bool previousConstantsFound = false;
		bool previousEvaluationFound = false;
		DLSSDevBenchTraceCall current{};
		DLSSDevBenchTraceCall previousConstants{};
		DLSSDevBenchTraceCall previousEvaluation{};
	};
	struct DLSSDevBenchTraceSnapshot
	{
		bool active = false;
		uint64_t sessionID = 0;
		uint64_t timestampQPCFrequency = 0;
		uint64_t retainedRecords = 0;
		uint64_t totalRecords = 0;
		uint64_t overwrittenRecords = 0;
		uint64_t droppedRecords = 0;
		uint64_t constantsCacheReuses = 0;
		uint64_t setConstantsCalls = 0;
		uint64_t evaluateCalls = 0;
		uint64_t duplicatedConstantsFailures = 0;
		/** Failed evaluations, excluding successful VRAM-budget warnings retained in raw records. */
		uint64_t evaluateFailures = 0;
		uint64_t lastDuplicatedConstantsFailureSequence = 0;
		uint64_t lastEvaluateFailureSequence = 0;
		bool lastDuplicatedConstantsFailureFound = false;
		bool lastEvaluateFailureFound = false;
		DLSSDevBenchTraceRecord lastDuplicatedConstantsFailure{};
		DLSSDevBenchTraceRecord lastEvaluateFailure{};
		std::vector<DLSSDevBenchTraceRecord> records;
	};

	/** Starts a cleared, fixed-capacity DLSS call trace for DevBench. */
	bool StartDLSSDevBenchTrace();
	/** Stops DLSS trace collection while preserving its records.
	 * A nonzero session ID fails closed if ownership changed. */
	bool StopDLSSDevBenchTrace(uint64_t a_expectedSessionID = 0);
	/** Clears a stopped DLSS trace. */
	bool ResetDLSSDevBenchTrace();
	/** Reports whether a DLSS trace session is accepting records. */
	[[nodiscard]] bool IsDLSSDevBenchTraceActive() const noexcept;
	/** Copies trace counters and, when requested, the retained records. */
	[[nodiscard]] DLSSDevBenchTraceSnapshot GetDLSSDevBenchTraceSnapshot(bool a_includeRecords = true) const;
	/** Sets this thread's compositor-cycle context and returns its prior value. */
	uint64_t SetDLSSDevBenchCompositorCycleContext(uint64_t a_compositorCycleToken) noexcept;
#endif

	enum class DLSSResourceTeardownResult : uint8_t
	{
		Ready,
		Pending,
		Failed,
		FailedAfterMutation
	};
	enum class DLSSViewportPreparationResult : uint8_t
	{
		Ready,
		Pending,
		Failed
	};

	/** Evaluates one viewport; a VRAM-budget warning retains valid output, while real failures return false. */
	bool EvaluateDLSS(sl::ViewportHandle vp, uint32_t eyeIndex,
		ID3D11Resource* colorIn, ID3D11Resource* colorOut, ID3D11Resource* depth,
		ID3D11Resource* mvec, ID3D11Resource* reactiveMask, ID3D11Resource* transparencyMask,
		const sl::Extent& extentIn, const sl::Extent& extentOut, uint32_t outputWidth,
		const char* label = "DLSS Evaluate",
		DLSSViewportRole viewportRole = DLSSViewportRole::FullEye,
		bool useAuthoritativeProfile = false,
		uint32_t authoritativeQualityMode = 0,
		uint32_t authoritativeDLSSPreset = 1,
		const UpscalingDLSS::ViewportCrop& viewportCrop = {});

	// Cached DLL version info for Streamline plugin directory
	static std::vector<std::pair<std::string, std::string>> dllVersions;

	bool LoadInterposer();
	void Shutdown();
	bool TryUpgradeInterface(void** a_interface);
	bool TrySetD3DDevice(ID3D11Device* a_device);
	/// Bind native Reflex to the unwrapped D3D11 rendering device.
	void BindNativeReflex(ID3D11Device* a_device);
	void MarkAdapterUnavailable(const char* a_reason);

	bool CheckFeatures(IDXGIAdapter* a_adapter);

	bool PostDevice();

	bool CheckFrameConstants(sl::ViewportHandle p_viewport, sl::FrameToken* frameToken,
		uint32_t eyeIndex, const UpscalingDLSS::ViewportCrop& currentCrop,
		const UpscalingDLSS::CropContinuityDecision& cropContinuity,
		const DLSSDispatchDiagnostics* diagnostics = nullptr,
		sl::Constants* capturedConstants = nullptr
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		DLSSDevBenchTraceSignature* outFrameConstantsSignature = nullptr
#endif
	);
	/** Acquires or reuses the token published for the exact logical frame. */
	[[nodiscard]] std::optional<FrameTokenSnapshot> AcquireFrameToken(
		uint32_t a_frame,
		const char* a_consumer);

	bool IsRTXAndBelow40Series(const DXGI_ADAPTER_DESC& a_adapterDesc) const;
	[[nodiscard]] bool IsFrameGenerationQuarantinedByReflex() const noexcept
	{
		return frameGenerationQuarantinedByReflex.load(std::memory_order_acquire);
	}

	/** @brief Makes the bounded VR viewport slot for a DLSS profile safe to use without dispatching DLSS. */
	DLSSViewportPreparationResult PrepareVRDLSSViewport(DLSSViewportRole viewportRole, uint32_t qualityMode, uint32_t dlssPreset
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		VRRenderScaleRetryTelemetry::ViewportObservation* a_observation = nullptr
#endif
	);
	bool ResolveDLSSViewport(DLSSViewportRole viewportRole, sl::ViewportHandle p_viewport, uint32_t eyeIndex, uint32_t qualityMode, uint32_t dlssPreset, sl::ViewportHandle& outViewport);
	int FindVRDLSSViewportSlot(DLSSViewportRole viewportRole, uint32_t qualityMode, uint32_t dlssPreset) const;
	bool TryResolveExistingVRDLSSViewport(
		DLSSViewportRole a_viewportRole,
		uint32_t a_eyeIndex,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		uint32_t a_outputWidth,
		uint32_t a_outputHeight,
		ID3D11Resource* a_colorInput,
		sl::ViewportHandle& a_viewport) const;
	int ChooseVRDLSSViewportSlotForAllocation(DLSSViewportRole viewportRole) const;
	/** @brief Reports whether a profile can use an existing or unused slot without evicting another profile. */
	[[nodiscard]] bool CanPrepareVRDLSSViewportWithoutRecycle(
		DLSSViewportRole a_viewportRole,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset) const noexcept;
	bool FreeDLSSViewportResources(sl::ViewportHandle a_viewport, uint32_t a_eyeIndex, bool a_logFailures);
	bool FreeVRDLSSViewportSlot(DLSSViewportRole viewportRole, uint32_t slotIndex, bool logFailures);
	DLSSOptionsCache& GetDLSSOptionsCache(DLSSViewportRole viewportRole, uint32_t eyeIndex, uint32_t qualityMode, uint32_t dlssPreset);
	UpscalingDLSS::SuccessfulCropHistory* GetDLSSCropHistory(
		DLSSViewportRole viewportRole,
		uint32_t eyeIndex,
		uint32_t qualityMode,
		uint32_t dlssPreset);
	uint64_t GetDLSSViewportGeneration(
		DLSSViewportRole viewportRole,
		uint32_t qualityMode,
		uint32_t dlssPreset) const;
	bool SetDLSSOptions(DLSSViewportRole viewportRole, sl::ViewportHandle p_viewport, uint32_t eyeIndex, uint32_t width, uint32_t height, bool colorBuffersHDR, uint32_t qualityMode, uint32_t dlssPreset, const DLSSDispatchDiagnostics* diagnostics = nullptr);
	/** Allocates a cold VR viewport without evaluating unrendered scene inputs. */
	DLSSViewportPreparationResult AllocateStartupVRDLSSViewport(DLSSViewportRole a_role, uint32_t a_eye,
		uint32_t a_quality, uint32_t a_preset, const sl::Extent& a_input, const sl::Extent& a_output,
		ID3D11Resource* a_color, ID3D11Resource* a_outputColor, ID3D11Resource* a_depth, ID3D11Resource* a_motion);
	void InvalidateDLSSOptionsCache();
	void InvalidateDLSSCropHistory();
	void ResetDLSSIdleFences();
	/** Clears constants tracking while preserving token publication during dispatch failure recovery. */
	void ResetFrameTracking(StreamlineFrameTokenPublication::ResetScope a_scope = StreamlineFrameTokenPublication::ResetScope::Lifecycle);
	void ClearLastDLSSFailureState() { lastDLSSFailureDuplicatedConstants = false; }
	bool WasLastDLSSFailureDuplicatedConstants() const { return lastDLSSFailureDuplicatedConstants; }
	bool HasDLSSResourcesPendingTeardown() const;
	/** @brief Verifies one eye's exact cached DLSS option contract. */
	[[nodiscard]] bool IsVRDLSSViewportResourceCompatible(
		const VRDLSSViewportSlot& a_slot,
		uint32_t a_eyeIndex,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		uint32_t a_outputWidth,
		uint32_t a_outputHeight,
		ID3D11Resource* a_colorInput) const noexcept;
	[[nodiscard]] bool HasCompleteVRDLSSViewportResources() const noexcept
	{
		if (activeDLSSViewportResourcesAllocated[0] &&
			activeDLSSViewportResourcesAllocated[1]) {
			return true;
		}

		for (const auto& roleSlots : vrDLSSViewportSlots) {
			for (const auto& slot : roleSlots) {
				if (slot.valid &&
					slot.resourcesAllocated[0] && slot.resourcesAllocated[1] &&
					slot.optionsCache[0].valid && slot.optionsCache[1].valid) {
					return true;
				}
			}
		}
		return false;
	}
	/** @brief Reports whether the complete Streamline DLSS activation contract is live. */
	[[nodiscard]] bool IsDLSSRuntimeReady() const noexcept;
	/** @brief Reports whether Streamline still owns the exact current D3D device. */
	[[nodiscard]] bool IsBoundToD3DDevice(ID3D11Device* a_device) const noexcept
	{
		return a_device && boundDeviceIdentity == a_device;
	}
	/** @brief Requires successful explicit startup allocation for both eyes of one slot. */
	[[nodiscard]] bool HasVRDLSSStartupAllocation(DLSSViewportRole a_role, uint32_t a_quality, uint32_t a_preset) const noexcept;
	/** @brief Proves exact option identity and ownership for both eyes of one slot. */
	[[nodiscard]] bool HasCompleteVRDLSSViewportResources(
		DLSSViewportRole a_viewportRole,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		uint32_t a_outputWidth,
		uint32_t a_outputHeight,
		ID3D11Resource* a_colorInput) const noexcept;
	/** @brief Proves one exact stereo allocation against each eye's input format. */
	[[nodiscard]] bool HasCompleteVRDLSSViewportResources(
		DLSSViewportRole a_viewportRole,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		const std::array<uint32_t, 2>& a_outputWidths,
		const std::array<uint32_t, 2>& a_outputHeights,
		const std::array<ID3D11Resource*, 2>& a_colorInputs) const noexcept;

	bool Upscale(ID3D11Resource* a_upscalingTexture, ID3D11Resource* a_reactiveMask, ID3D11Resource* a_transparencyCompositionMask, ID3D11Resource* a_motionVectors,
		const UpscalingTextures::VRInputSourceDescriptions* a_sourceDescriptions = nullptr);
	bool UpscaleRegion(uint32_t eyeIndex, ID3D11Resource* colorIn, ID3D11Resource* colorOut, ID3D11Resource* depth,
		ID3D11Resource* mvec, ID3D11Resource* reactiveMask, ID3D11Resource* transparencyMask,
		uint32_t renderWidth, uint32_t renderHeight, uint32_t outputWidth, uint32_t outputHeight,
		const UpscalingDLSS::ViewportCrop& viewportCrop = {});
	/** @brief Enforces the same-frame Reflex exclusion required before frame generation admission. */
	bool EnsureReflexDisabledForFrameGeneration();
	void UpdateReflex();

	DLSSResourceTeardownResult DestroyDLSSResources(uint64_t a_drainEpoch = 0);
	/** Render-thread-only readiness observation; never frees or reconfigures DLSS. */
	DLSSResourceTeardownResult PollDLSSRelatchDrain(uint64_t a_epoch);
	[[nodiscard]] bool IsDLSSRelatchDrainReady(uint64_t a_epoch) const noexcept;
	void CancelDLSSRelatchDrain() noexcept;
	void InvalidateDLSSRelatchDrain() noexcept;
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Copies observations of the existing drain fence without polling it. */
	void CaptureDLSSRelatchDrainTelemetry(VRRenderScaleRetryTelemetry::Event& a_event) const noexcept;
#endif

	enum class LifecycleState : uint8_t
	{
		Uninitialized,
		Initializing,
		Initialized,
		Unavailable,
		ShuttingDown,
		ShutdownQuarantined,
	};
	std::mutex lifecycleMutex;
	std::atomic<LifecycleState> lifecycleState{ LifecycleState::Uninitialized };
	ID3D11Device* boundDeviceIdentity = nullptr;
	bool adapterSupportsDLSS = false;
	bool adapterSupportsReflex = false;
	bool adapterSupportsPCL = false;
	bool runtimeHasDLSS = false;
	bool runtimeHasReflex = false;
	bool runtimeHasPCL = false;
	std::atomic_bool frameGenerationQuarantinedByReflex{ false };
};
