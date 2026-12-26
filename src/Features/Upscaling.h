#pragma once

#include "Upscaling/NeuralRendering/ReconstructionTuning.h"

#include "Upscaling/FrameTelemetryRing.h"

#include "Feature.h"
#include "Upscaling/DX12SwapChain.h"
#include "Upscaling/FidelityFX.h"
#include "Upscaling/FoveatedInputBundle.h"
#include "Upscaling/FoveatedMaskCalibration.h"
#include "Upscaling/FoveatedMaskVisualization.h"
#include "Upscaling/FoveatedRegionPlan.h"
#include "Upscaling/Foveation/RegionCache.h"
#include "Upscaling/LumaSharpen/LumaSharpen.h"
#include "Upscaling/NeuralRendering/CaptureEvidence.h"
#include "Upscaling/NeuralRendering/CentralAreaPolicy.h"
#include "Upscaling/NeuralRendering/CharacterRendering.h"
#include "Upscaling/NeuralRendering/CombatPausePolicy.h"
#include "Upscaling/NeuralRendering/CombatState.h"
#include "Upscaling/NeuralRendering/MainDepthPresentation.h"
#include "Upscaling/NeuralRendering/ModelResolutionPolicy.h"
#include "Upscaling/NeuralRendering/PipelinePolicy.h"
#include "Upscaling/NeuralRendering/PreDlssInputHistory.h"
#include "Upscaling/NeuralRendering/Style.h"
#include "Upscaling/RCAS/RCAS.h"
#include "Upscaling/Streamline.h"
#include "Upscaling/TextureSourceDescriptions.h"
#include "Upscaling/VRLoadingStatusPolicy.h"
#include "Upscaling/VRMenuPointerOverlay.h"
#include "Upscaling/VRMenuShaders.h"
#include "Upscaling/VROrdinarySaveRecovery.h"
#include "Upscaling/VRPresentationStretchTelemetryPolicy.h"
#include "Upscaling/VRPresentationTypes.h"
#include "Upscaling/VRRelatchReleasePolicy.h"
#include "Upscaling/VRRenderScaleAuthorityPolicy.h"
#include "Upscaling/VRRenderScalePreparationPolicy.h"
#include "Upscaling/VRSubmitCamera.h"
#include "Upscaling/VRSubmitColorContract.h"
#include "Upscaling/VRSubmitInputFreshnessPolicy.h"
#include "Upscaling/VRSubmitInputReusePolicy.h"
#include "Upscaling/VRSubmitStereoBatch.h"
#include "Upscaling/VRSubmitTemporalSnapshot.h"
#include "Upscaling/VRVendorRelatchPolicy.h"
#include "Utils/CaptureRetention.h"
#include "Utils/LazyShader.h"
#include "VR/InSceneOverlaySubmitPolicy.h"
#include <EASTL/fixed_vector.h>
#include <array>
#include <atomic>
#include <d3d11_4.h>
#include <directx/d3d12.h>
#include <dxgi1_5.h>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <openvr.h>
#include <optional>
#include <string_view>
#include <vector>
#include <winrt/base.h>

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Upscaling/VRRenderScaleRetryTelemetry.h"
#endif

namespace UpscalingDetail
{
	struct VREngineTargetGenerationSnapshot;
	struct VREngineTargetGenerationDelta;
	struct VRRenderScaleOfferedResourceReachability;
}

namespace NeuralRendering
{
	class FramebufferTransaction;
}

namespace RE
{
	class MapMenu;
	class RaceSexMenu;
}

namespace NeuralRendering
{
	struct RendererApplyArgs;
}

/**
 * @brief Provides upscaling functionality including DLSS, FSR and TAA.
 *
 * This feature handles various upscaling methods and frame generation technologies
 * to improve performance while maintaining visual quality.
 */
struct Upscaling : Feature
{
public:
	// Feature interface
	virtual inline std::string GetName() override { return "Upscaling"; }
	virtual inline std::string GetShortName() override { return "Upscaling"; }
	virtual inline bool SupportsVR() override { return true; }
	virtual inline bool IsCore() const override { return true; }
	virtual inline std::string_view GetCategory() const override { return FeatureCategories::kDisplay; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Balances image quality and performance with upscaling and anti-aliasing.",
			{ "DLSS (Deep Learning Super Sampling) support",
				"FSR (FidelityFX Super Resolution) support",
				"TAA (Temporal Anti-Aliasing) support",
				"Frame generation for supported systems" }
		};
	}

	float2 jitter = { 0, 0 };

	using UpscaleMethod = UpscalingContracts::UpscaleMethod;

	enum class NeuralStereoRouteRole : uint8_t
	{
		Main,
		Submit,
		Count
	};

	enum class NeuralStereoPairDisposition : uint8_t
	{
		Unknown,
		NotRequested,
		NormalDLSSPair,
		NeuralPair,
		FallbackRequired
	};

	enum class NeuralStereoFallbackReason : uint8_t
	{
		None,
		NeuralDisabled,
		MethodIneligible,
		RouteIneligible,
		MenuContext,
		GamePaused,
		TemporalSourceStale,
		MaskVisualization,
		FrameGeneration,
		SubmitDeviceUnavailable,
		SubmitPresentationGate,
		SubmitSourceContractRejected,
		SubmitResourcePreparationFailed,
		SubmitVendorDispatchFailed,
		SourceBatchUnavailable,
		SourceSignatureUnproven,
		StereoPreflightFailed,
		CachedPairSignatureMismatch,
		NeuralEvaluationFailed,
		StereoDispatchFailed,
		CombatPause
	};

	/** Last frame-latched combat decision; reading status never samples gameplay. */
	[[nodiscard]] NeuralRendering::CombatPauseSnapshot GetNeuralCombatPauseSnapshot() const noexcept;

	/** @brief Publishes combat and menu state from the main thread after the game update. */
	void UpdateNeuralCombatState();

	/** @brief One coherent two-eye neural-rendering routing decision. */
	struct NeuralStereoRouteSnapshot
	{
		bool valid = false;
		NeuralStereoRouteRole role = NeuralStereoRouteRole::Main;
		uint64_t sequence = 0;
		uint64_t compositorCycle = 0;
		uint32_t frame = 0;
		uint64_t generation = 0;
		uint32_t arrangement = 0;
		uint32_t insertionPoint = 0;
		bool requested = false;
		bool eligible = false;
		bool sourceBatchEligible = false;
		bool sourceSignatureProven = false;
		bool pairComplete = false;
		bool colorBuffersHDRKnown = false;
		bool colorBuffersHDR = false;
		bool hdrRequired = false;
		bool frameGenerationActive = false;
		bool frameGenerationGatePassed = false;
		bool hardMenuBlocked = false;
		bool lateMenuCompositeReady = false;
		bool csOverlayOpen = false;
		bool menuContinuityAllowed = false;
		NeuralRendering::TemporalAdmissionResult temporalAdmission{};
		NeuralStereoPairDisposition disposition = NeuralStereoPairDisposition::Unknown;
		NeuralStereoFallbackReason fallbackReason = NeuralStereoFallbackReason::None;
		uint32_t preparedEyeMask = 0;
		uint32_t attemptedEyeMask = 0;
		uint32_t appliedEyeMask = 0;
		uint32_t bypassedEyeMask = 0;
		/** Eyes whose successful Feature 18 output reached presentation. */
		uint32_t committedEyeMask = 0;
		uint32_t dlssEyeMask = 0;
		std::array<uint32_t, 2> dlssEvaluationAttemptCount{};
		std::array<uint32_t, 2> dlssEvaluationSuccessCount{};
		std::array<uint32_t, 2> featureEvaluationAttemptCount{};
		std::array<uint32_t, 2> featureEvaluationSuccessCount{};
		std::array<uint32_t, 2> centerBlendAttemptCount{};
		std::array<uint32_t, 2> centerBlendSuccessCount{};
		std::array<uint32_t, 2> lateNeuralBlendAttemptCount{};
		std::array<uint32_t, 2> lateNeuralBlendSuccessCount{};
		uint32_t unexpectedPassEyeMask = 0;
	};
	enum class NeuralPhysicalPass : uint8_t
	{
		Feature18,
		CenterBlend,
		LateNeuralBlend,
		Count
	};
	/** @brief Records one physical render-pass attempt or success for DevBench. */
#ifdef DEVBENCH_BRIDGE_ENABLED
	void RecordNeuralPassTelemetry(
		NeuralStereoRouteRole a_role,
		uint32_t a_eyeIndex,
		NeuralPhysicalPass a_pass,
		bool a_attempt,
		bool a_success,
		uint32_t a_frame) noexcept;
#else
	void RecordNeuralPassTelemetry(NeuralStereoRouteRole, uint32_t, NeuralPhysicalPass,
		bool, bool, uint32_t) noexcept {}
#endif

	/** @brief Latest valid-eye submit entry, independent of later route admission. */
	struct NeuralSubmitCycleSnapshot
	{
		bool entryObserved = false;
		uint64_t compositorCycle = 0;
		uint32_t frame = 0;
	};

	enum class ResolutionOwner : uint8_t
	{
		Native,
		VendorDynamicResolution,
		VRRenderScaleMode,
		PerfMode = VRRenderScaleMode  // Legacy alias for older source compatibility.
	};

	enum class UpscalingOutputTarget : uint8_t
	{
		Main,
		Sharpener,
		SubmitStageIntermediate
	};

	enum class VRRenderScaleStatus : uint8_t
	{
		Disabled,
		IneligibleMethod,
		NativeQuality,
		RuntimeBlocked,
		PendingRelatch,
		Active,
		RestartRequired
	};

	using VRRenderScaleTransitionState = UpscalingContracts::VRRenderScaleTransitionState;
	/** Stable render-scale states do not block streaming restoration. */
	[[nodiscard]] static constexpr bool IsVRRenderScaleTransitionPending(VRRenderScaleTransitionState state) noexcept
	{
		return state != VRRenderScaleTransitionState::Idle && state != VRRenderScaleTransitionState::Active;
	}

	using VRRenderScalePhysicalPhase = UpscalingContracts::VRRenderScalePhysicalPhase;
	using VRRenderScalePresentationPhase = UpscalingContracts::VRRenderScalePresentationPhase;
	using VRRenderScaleOwnerKey = UpscalingContracts::VRRenderScaleOwnerKey;
	using VRUpscalingTransitionOrigin = UpscalingContracts::VRUpscalingTransitionOrigin;

	enum class DLSSSharpenerMode : uint8_t
	{
		Off,
		RCAS,
		LumaUnsharp
	};

	// Shared DLSS/FSR/FSR4.1 render-scale presets:
	// 0=Native AA/DLAA, 1=Hoshipa, 2=Ultra Quality, 3=Quality,
	// 4=Balanced, 5=Performance, 6=Ultra Performance
	static constexpr uint32_t kQualityModeMaxIndex = 6;
	static constexpr uint32_t kDLSSPresetJ = 0;
	static constexpr uint32_t kDLSSPresetK = 1;
	static constexpr uint32_t kDLSSPresetL = 2;
	static constexpr uint32_t kDLSSPresetM = 3;
	static constexpr uint32_t kDLSSPresetF = 4;
	static constexpr uint32_t kDLSSPresetE = 5;
	static constexpr uint32_t kDLSSPresetMaxIndex = kDLSSPresetE;
	static constexpr uint32_t kFsr4RuntimeSelectionSchemaVersion = 2;
	// CSX owns renderer-transition coverage; the external Stabilizer fade must
	// stay disabled to avoid stacking a second timed black hold.
	static constexpr float kVRFpsStabilizerDefaultFadeDuration = 0.0f;
	static constexpr uint32_t kDLSSSharpenerModeMaxIndex = 2;
	static constexpr float kFoveatedManualOffsetMin = FoveatedMaskCalibration::kMinimumOffset;
	static constexpr float kFoveatedManualOffsetMax = FoveatedMaskCalibration::kMaximumOffset;
	static constexpr float kFoveatedBlendFeatherMin = 0.0f;
	static constexpr float kFoveatedBlendFeatherMax = FoveatedCommon::kMaximumFeather;
	static constexpr float kPeripheryTAAOuterScaleMin = FoveatedCommon::kCenterScaleMin;
	static constexpr float kPeripheryTAAOuterScaleMax = 1.0f;
	// Explicit profile changes remain blocked while RaceSex owns presentation or its handoff tail.
	static constexpr uint32_t kVRUpscalingApplyBlockRaceSexMenu = 1u << 0;
	static constexpr uint32_t kVRUpscalingApplyBlockRaceSexStartupTail = 1u << 1;
	static constexpr uint32_t kVRUpscalingApplyBlockLoadingMenu = 1u << 2;
	static constexpr uint32_t kVRUpscalingApplyBlockRelatchPending = 1u << 3;
	static constexpr uint32_t kVRUpscalingApplyBlockTransitionPending = 1u << 4;
	static constexpr uint32_t kVRUpscalingApplyBlockOpenComposite = 1u << 5;
	static constexpr uint32_t kVRUpscalingApplyBlockStartupNativeFallback = 1u << 6;
	static constexpr uint32_t ClampDLSSPresetUInt(uint32_t a_preset)
	{
		return a_preset <= kDLSSPresetMaxIndex ? a_preset : kDLSSPresetMaxIndex;
	}

	/** Return the stable one-letter name used by settings and automation. */
	static constexpr const char* GetDLSSPresetName(uint32_t a_preset)
	{
		switch (a_preset) {
		case kDLSSPresetJ:
			return "J";
		case kDLSSPresetL:
			return "L";
		case kDLSSPresetM:
			return "M";
		case kDLSSPresetF:
			return "F";
		case kDLSSPresetE:
			return "E";
		case kDLSSPresetK:
		default:
			return "K";
		}
	}

	/** Parse a one-letter DLSS profile without accepting clamped aliases. */
	static constexpr bool TryParseDLSSPresetName(
		std::string_view a_name,
		uint32_t& a_preset)
	{
		if (a_name.size() != 1)
			return false;

		switch (a_name.front()) {
		case 'J':
		case 'j':
			a_preset = kDLSSPresetJ;
			return true;
		case 'K':
		case 'k':
			a_preset = kDLSSPresetK;
			return true;
		case 'L':
		case 'l':
			a_preset = kDLSSPresetL;
			return true;
		case 'M':
		case 'm':
			a_preset = kDLSSPresetM;
			return true;
		case 'F':
		case 'f':
			a_preset = kDLSSPresetF;
			return true;
		case 'E':
		case 'e':
			a_preset = kDLSSPresetE;
			return true;
		default:
			return false;
		}
	}

	/** Return the shared user-facing quality label for DLSS or FSR. */
	static constexpr const char* GetQualityModeName(uint32_t a_qualityMode, bool a_isDLSS)
	{
		switch (a_qualityMode <= kQualityModeMaxIndex ? a_qualityMode : kQualityModeMaxIndex) {
		case 1:
			return "Hoshipa";
		case 2:
			return "Ultra Quality";
		case 3:
			return "Quality";
		case 4:
			return "Balanced";
		case 5:
			return "Performance";
		case 6:
			return "Ultra Performance";
		default:
			return a_isDLSS ? "DLAA" : "Native AA";
		}
	}

	static constexpr float GetQualityModeResolutionScale(uint32_t a_qualityMode)
	{
		switch (a_qualityMode) {
		case 1:
			return 0.85f;
		case 2:
			return 1.0f / 1.3f;
		case 3:
			return 1.0f / 1.5f;
		case 4:
			return 1.0f / 1.7f;
		case 5:
			return 0.5f;
		case 6:
			return 1.0f / 3.0f;
		default:
			return 1.0f;
		}
	}

	// Resolve an active sub-native per-eye dimension. Keep the result even so
	// half-resolution engine resources and stereo offsets cannot lose a pixel.
	// Native/inactive callers must retain the headset-provided dimension.
	static uint32_t ScaleVRRenderDimension(uint32_t a_dimension, float a_scale);

	struct Settings
	{
		uint upscaleMethod = (uint)UpscaleMethod::kDLSS;
		uint upscaleMethodNoDLSS = (uint)UpscaleMethod::kFSR;
		uint qualityMode = 3;            // Shared upscaler preset; defaults to Quality
		uint dlssPreset = kDLSSPresetK;  // Settings ids: J, K, L, M, F, E (default K)
		uint renderScaleMode = 1;
		bool renderScaleLinkedToUpscaling = true;
		uint perfMode = 1;
		uint frameLimitMode = 1;
		uint frameGenerationMode = 0;  // Disabled by default
		uint frameGenerationForceEnable = 0;
		bool frameGenerationAllowInMenus = false;
		bool antiLag2Enabled = false;
		uint streamlineLogLevel = 0;  // 0=Off, 1=Default, 2=Verbose
		float sharpnessFSR = REL::Module::IsVR() ? 0.9f : 0.0f;
		bool fsrSharedGuideInputs = true;
		FSRTemporalTuningPolicy::Settings fsrTemporalTuning{};
		float sharpnessDLSS = REL::Module::IsVR() ? 0.9f : 0.5f;
		uint dlssSharpener = static_cast<uint>(DLSSSharpenerMode::RCAS);
		bool motionAdaptiveRCAS = false;
		float motionSharpnessAdjustment = -0.5f;
		float motionSharpnessThreshold = 2.0f;
		float motionSharpnessCap = 1.0f;
		bool fsr4RuntimeEnable = true;
		uint fsr4RuntimeSelectionSchemaVersion = kFsr4RuntimeSelectionSchemaVersion;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool pipelineDiagnostics = false;
		bool pipelineDiagnosticsStructured = false;
#endif
		bool foveatedVendorDispatch = false;
		bool neuralRenderingEnabled = false;
		bool neuralRenderingPrewarmEnabled = true;
		bool neuralRenderingParallelEyes = true;
		bool neuralCharacterPackedCrops = false;
		uint neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::ReducedResolution);
		// Compatibility fields are derived from shared VR FOV coverage for both placements.
		bool neuralRenderingFovOnly = false;
		bool neuralRenderingRenderscaleFov = false;
		// Retained for saved-settings compatibility; effective placement follows the mode.
		uint neuralRenderingInsertionPoint = static_cast<uint>(
			NeuralRendering::ResolveInsertionPoint(NeuralRendering::RenderingMode::ReducedResolution));
		bool neuralRenderingBatchedStereo = true;
		bool neuralRenderingDirectCommit = true;
		uint neuralRenderingModelResolutionPercent = 90;
		bool neuralRenderingGuidedReconstruction = true;
		uint neuralRenderingConfidenceRejectionPercent = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		NeuralRendering::ReconstructionTuning neuralReconstructionTuning{};
#endif
		uint neuralRenderingPeripheralCompressionPercent = 100;
		uint neuralRenderingFaceDetailProtectionPercent = 0;
		bool neuralRenderingPauseInCombat = true;
		bool neuralRenderingPressureResolutionEnabled = true;
		uint neuralRenderingCentralAreaPercent = NeuralRendering::kMaximumCentralAreaPercent;
		uint neuralRenderingCentralFeatherPixels = NeuralRendering::kDefaultCentralFeatherPixels;
		uint neuralRenderingPreset = 4;
		float neuralRenderingIntensity = 1.75f;
		float neuralRenderingLocalTone = 1.25f;
		float neuralRenderingLocalStructure = 1.5f;
		float neuralRenderingSkinStructure = 1.3f;
		uint neuralRenderingStyle = NeuralRendering::kDefaultStyle;
		uint neuralRenderingNetwork = 0;
		bool neuralRenderingAutoMask = true;
		bool neuralRenderingUICorrection = false;
		float neuralRenderingSingleSubrectScale = 1.0f;
		float neuralRenderingBlendFeather = 0.05f;
		bool neuralCharacterSceneStrengthsEnabled = false;
		bool neuralCharacterRenderingEnabled =
			NeuralRendering::CharacterPolicy::kDefaultEnabled;
		bool neuralCharacterVisualIsolationEnabled =
			NeuralRendering::CharacterPolicy::kDefaultVisualIsolation;
		bool neuralCharacterFacesEnabled =
			NeuralRendering::CharacterPolicy::kDefaultFaces;
		bool neuralCharacterSkinEnabled =
			NeuralRendering::CharacterPolicy::kDefaultSkin;
		bool neuralCharacterHairEnabled =
			NeuralRendering::CharacterPolicy::kDefaultHair;
		bool neuralCharacterHumansEnabled = true;
		bool neuralCharacterOtherHumanoidsEnabled = true;
		bool neuralCharacterCreaturesEnabled = NeuralRendering::CharacterPolicy::kDefaultCreatures;
		bool neuralCharacterAnimalsEnabled = NeuralRendering::CharacterPolicy::kDefaultAnimals;
		bool neuralCharacterOtherActorsEnabled = NeuralRendering::CharacterPolicy::kDefaultOtherActors;
		bool neuralCharacterProviderBlending = false;
		bool neuralCharacterArmorEnabled = NeuralRendering::CharacterPolicy::kDefaultArmor;
		bool neuralCharacterWeaponsEnabled = NeuralRendering::CharacterPolicy::kDefaultWeapons;
		float neuralCharacterFaceStrength =
			NeuralRendering::CharacterPolicy::kDefaultFaceStrength;
		float neuralCharacterSkinStrength =
			NeuralRendering::CharacterPolicy::kDefaultSkinStrength;
		float neuralCharacterHairStrength =
			NeuralRendering::CharacterPolicy::kDefaultHairStrength;
		float neuralCharacterArmorStrength =
			NeuralRendering::CharacterPolicy::kDefaultArmorStrength;
		float neuralCharacterWeaponsStrength =
			NeuralRendering::CharacterPolicy::kDefaultWeaponsStrength;
		float neuralCharacterMaximumDistanceMeters =
			NeuralRendering::CharacterPolicy::kDefaultMaximumDistanceMeters;
		float neuralCharacterFocusScale = NeuralRendering::CharacterPolicy::kDefaultFocusScale;
		bool neuralCharacterAdaptiveRoiSelectionEnabled =
			NeuralRendering::CharacterPolicy::kDefaultAdaptiveRoiSelection;
#ifdef DEVBENCH_BRIDGE_ENABLED
		/** Session-only C context experiment; excluded from persisted settings. */
		bool neuralCharacterCurrentContextEnabled = false;
		bool neuralCharacterGpuMaskSupportEnabled = false;
#endif
		uint neuralCharacterMinimumFacePixelSize =
			NeuralRendering::CharacterPolicy::kDefaultMinimumFacePixelSize;
		uint neuralCharacterCropMode = NeuralRendering::CharacterPolicy::kDefaultCropMode;
		float neuralCharacterRoiMargin =
			NeuralRendering::CharacterPolicy::kDefaultRoiMargin;
		uint neuralCharacterRoiHoldFrames =
			NeuralRendering::CharacterPolicy::kDefaultRoiHoldFrames;
		bool neuralCharacterDepthAwareFeatherEnabled =
			NeuralRendering::CharacterPolicy::kDefaultDepthAwareFeather;
		bool neuralCharacterVisibilityDepthTestEnabled =
			NeuralRendering::CharacterPolicy::kDefaultVisibilityDepthTest;
		uint neuralCharacterFeatherRadius =
			NeuralRendering::CharacterPolicy::kDefaultFeatherRadius;
		float neuralCharacterDepthThreshold =
			NeuralRendering::CharacterPolicy::kDefaultFeatherDepthThreshold;
		uint neuralCharacterDebugView = static_cast<uint>(
			NeuralRendering::CharacterDebugView::Off);
		uint neuralCharacterMaskTestMode = static_cast<uint>(
			NeuralRendering::CharacterMaskTestMode::Authored);
		float foveatedCenterArea = 0.3f;
		float foveatedOuterBlendFeather = FoveatedCommon::kCenterFeather;
		bool foveatedDisableOuterFeather = false;
		float foveatedCenterHorizontalScale = 1.0f;
		bool foveatedBlendCurveEnabled = false;
		float foveatedBlendFalloff = 1.0f;
		float foveatedLeftEyeMaskOffsetX = 0.0f;
		float foveatedLeftEyeMaskOffsetY = 0.0f;
		float foveatedRightEyeMaskOffsetX = 0.0f;
		float foveatedRightEyeMaskOffsetY = 0.0f;
		float periphery_taa_center_area = 0.3f;
		// Setup preview is session-only and must never resume from saved settings.
		bool foveatedPeripheryMaskVisualization = false;
		FoveatedMaskCalibration::Reference foveatedCalibrationReference;
		FoveatedMaskCalibration::SetupConfirmation foveatedMaskSetup;
		float foveatedAutomaticMaskScaling = 100.0f;
		bool periphery_taa_enable = false;
		float periphery_taa_outer_scale = 0.80f;
		float periphery_taa_center_blend_feather = 0.05f;
		bool reflexLowLatencyMode = true;
		bool reflexLowLatencyBoost = false;
		bool reflexUseMarkersToOptimize = true;
		bool reflexUseFPSLimit = false;
		float reflexFPSLimit = 60.0f;
		bool operator==(const Settings&) const = default;
	};

	Settings settings;
	struct VRRenderScalePresentationObservation;
#ifdef DEVBENCH_BRIDGE_ENABLED
	struct NeuralCaptureStage
	{
		const char* name = "";
		uint32_t eye = 0, frame = 0, sourceWorldFrame = 0;
		uint64_t generation = 0;
		std::optional<uint64_t> dirtyPixels, copiedLogicalBytes;
		Util::PassTimingHandle timing;
	};
	struct NeuralCaptureRecord
	{
		bool begun = false;
		std::uint32_t frame = 0;
		std::uint64_t cycle = 0;
		std::uint64_t exposureEpoch = 0;
		std::uint64_t sourceTransactionId = 0, captureEpoch = 0, configurationEpoch = 0;
		std::array<NeuralRendering::ExecutionContext, 2> sourceContexts{};
		std::array<Streamline::DLSSViewportCropTelemetrySnapshot, 6> dlssObservations{};
		std::array<std::shared_ptr<const NeuralRendering::CharacterPreparationEvidence>, 2> characters{};
		std::array<NeuralCaptureStage, 16> stages{};
		uint32_t stageCount = 0, droppedStages = 0;
		uint64_t evidenceFailuresAtBegin = 0, sourceEvidenceFailures = 0;
		Settings settings{};
		NeuralRendering::Color::Configuration color{};
		NeuralRendering::CaptureInputs inputs{};
		NeuralStereoRouteSnapshot route{};
		bool inputsMatched = false;
		bool settingsChanged = false;
		std::uint32_t viewSourceFrame = 0;
		std::array<std::array<float, 16>, 2> view{}, projection{};
		std::array<std::array<float, 4>, 2> positionAdjust{};
	};
	/** Freeze the engine framebuffer camera when its mapped buffer is published. */
	void RecordNeuralCaptureCamera(uint32_t a_frame) noexcept;
	/** Frozen render/route values; never reconstruct applied state from current settings. */
	nlohmann::json GetNeuralCaptureStatus() const;
	/** Current requested values for guarded diagnostic configuration changes. */
	nlohmann::json GetNeuralRequestedConfiguration() const;
	std::string GetNeuralRequestedConfigurationFingerprint() const;
	/** Retain the exact source transaction through screenshot finalization. */
	std::function<nlohmann::json()> PinNeuralExecutionDiagnostics(std::uint64_t a_sourceTransactionId, std::uint64_t a_publicationSequence) const;
	nlohmann::json CaptureNeuralSubmission(vr::EVREye a_eye, uint64_t a_cycle,
		ID3D11Texture2D* a_texture, std::string_view a_path,
		const VRRenderScalePresentationObservation* a_observation) const;

#endif

	/** @brief One unconditional Interior or Exterior CSX profile from VRFpsStabilizer.ini. */
	struct VRFpsStabilizerProfile
	{
		bool hasUpscaleMethod = false;
		UpscaleMethod upscaleMethod = UpscaleMethod::kNONE;
		bool hasLegacyMethodSelection = false;
		bool hasQualityMode = false;
		uint32_t qualityMode = 0;
		bool hasDLSSPreset = false;
		uint32_t dlssPreset = kDLSSPresetK;
		bool hasRenderScaleMode = false;
		bool renderScaleMode = false;
		bool hasScreenSpaceShadows = false;
		bool screenSpaceShadowsEnabled = false;
		bool hasScreenSpaceGI = false;
		bool screenSpaceGIEnabled = false;
		bool hasVolumetricLightingExterior = false;
		bool volumetricLightingExteriorEnabled = false;
		bool hasContactShadows = false;
		bool contactShadowsEnabled = false;
		uint32_t invalidSettingCount = 0;

		/** @return True when the INI supplied any recognized upscaling setting for this profile. */
		[[nodiscard]] bool HasAnyUpscalingSetting() const
		{
			return hasUpscaleMethod || hasLegacyMethodSelection || hasQualityMode || hasDLSSPreset || hasRenderScaleMode;
		}

		/** @return True when the INI supplied any recognized direct CSX feature setting for this profile. */
		[[nodiscard]] bool HasAnyFeatureSetting() const
		{
			return hasScreenSpaceShadows || hasScreenSpaceGI || hasVolumetricLightingExterior || hasContactShadows;
		}

		/** @return True when the INI supplied any recognized setting for this profile. */
		[[nodiscard]] bool HasAnySetting() const
		{
			return HasAnyUpscalingSetting() || HasAnyFeatureSetting();
		}

		/** @return True when the profile contains every canonical editable upscaling setting. */
		[[nodiscard]] bool HasCompleteUpscalingSettings() const
		{
			return (hasUpscaleMethod || hasLegacyMethodSelection) && hasQualityMode && hasDLSSPreset && hasRenderScaleMode;
		}

		/** @return True when the profile contains every canonical editable direct CSX feature setting. */
		[[nodiscard]] bool HasCompleteFeatureSettings() const
		{
			return hasScreenSpaceShadows && hasScreenSpaceGI && hasVolumetricLightingExterior && hasContactShadows;
		}

		/** @return True when the profile contains every canonical editable setting. */
		[[nodiscard]] bool HasCompleteSettings() const
		{
			return HasCompleteUpscalingSettings() && HasCompleteFeatureSettings();
		}

		/** @brief Marks the resolved profile as canonical after a successful save. */
		void MarkSettingsComplete()
		{
			hasUpscaleMethod = true;
			hasLegacyMethodSelection = false;
			hasQualityMode = true;
			hasDLSSPreset = true;
			hasRenderScaleMode = true;
			hasScreenSpaceShadows = true;
			hasScreenSpaceGI = true;
			hasVolumetricLightingExterior = true;
			hasContactShadows = true;
			invalidSettingCount = 0;
		}
	};

	/** @brief Editable VR FPS Stabilizer settings owned by the VR Stabilizer menu tab. */
	struct VRFpsStabilizerConfig
	{
		uint64_t revision = 0;
		std::filesystem::path path;
		bool fileExists = false;
		bool fileReadable = false;
		bool upscalingSwitchingEnabled = true;
		bool hasMixedUpscalingSwitchingActivation = false;
		bool hasFadeDuration = false;
		float fadeDuration = kVRFpsStabilizerDefaultFadeDuration;
		uint32_t invalidFadeSettingCount = 0;
		VRFpsStabilizerProfile interior;
		VRFpsStabilizerProfile exterior;

		/** @return True when either Interior or Exterior supplied a recognized setting. */
		[[nodiscard]] bool HasAnyProfile() const
		{
			return interior.HasAnySetting() || exterior.HasAnySetting();
		}

		/** @return True when either Interior or Exterior supplied a recognized upscaling setting. */
		[[nodiscard]] bool HasAnyUpscalingProfile() const
		{
			return interior.HasAnyUpscalingSetting() || exterior.HasAnyUpscalingSetting();
		}

		/** @return True when both Interior and Exterior contain every editable setting. */
		[[nodiscard]] bool HasCompleteProfiles() const
		{
			return interior.HasCompleteSettings() && exterior.HasCompleteSettings();
		}

		/** @return True when the fade and both profiles contain every editable setting. */
		[[nodiscard]] bool HasCompleteSettings() const
		{
			return hasFadeDuration && HasCompleteProfiles();
		}

		/** @return Number of recognized values or combinations that need normalization. */
		[[nodiscard]] uint32_t GetInvalidSettingCount() const
		{
			return invalidFadeSettingCount + interior.invalidSettingCount + exterior.invalidSettingCount;
		}

		/** @return True when the INI supplied any valid or invalid managed profile setting. */
		[[nodiscard]] bool HasAnyManagedSetting() const
		{
			return hasFadeDuration || HasAnyProfile() || GetInvalidSettingCount() > 0;
		}

		/** @brief Marks all resolved settings as canonical after a successful save. */
		void MarkSettingsComplete()
		{
			hasMixedUpscalingSwitchingActivation = false;
			hasFadeDuration = true;
			invalidFadeSettingCount = 0;
			interior.MarkSettingsComplete();
			exterior.MarkSettingsComplete();
		}
	};

	struct RuntimeResolutionPlan
	{
		VRVendorRelatchPolicy::NativeResolutionPlanKey nativeStabilization{};
		UpscaleMethod upscaleMethod = UpscaleMethod::kNONE;
		ResolutionOwner owner = ResolutionOwner::Native;
		UpscalingOutputTarget outputTarget = UpscalingOutputTarget::Main;
		uint32_t qualityMode = 0;
		float2 trueHMDDisplaySize{ 0.0f, 0.0f };
		float2 engineRenderSize{ 0.0f, 0.0f };
		float2 finalOutputSize{ 0.0f, 0.0f };
		bool vendorMethod = false;
		bool foveatedActive = false;
		bool peripheryTAAActive = false;
		bool menuContextActive = false;
		bool knownMenuContextActive = false;
		bool loadingMenuActive = false;
		bool perfModeRestartRequired = false;
		FoveatedRegionPlan foveatedRegion{};
	};

	enum class VRNativeRestorePreparationReject : uint64_t
	{
		None = 0,
		InvalidInput = 1ull << 0,
		TransitionOwnership = 1ull << 1,
		FrameNotReady = 1ull << 2,
		MenuOrLoadContext = 1ull << 3,
		RelatchPending = 1ull << 4,
		VendorResetPending = 1ull << 5,
		StabilizerPending = 1ull << 6,
		PhysicalTargets = 1ull << 7,
		ResolutionPlan = 1ull << 8,
		SourceIdentity = 1ull << 9,
		VendorDispatchFrame = 1ull << 10,
		TextureLayout = 1ull << 11,
		RuntimeContract = 1ull << 12,
	};

#ifdef DEVBENCH_BRIDGE_ENABLED
	enum class VRMainPassDispatchStage : uint8_t
	{
		None,
		Entered,
		MissingGlobals,
		LifecycleDeferred,
		SubmitStageOwned,
		MissingMotionVectors,
		EncodingStarted,
		EncodePrerequisitesMissing,
		EncodeResolutionInvalid,
		EncodeStereoLayoutInvalid,
		EncodeActiveIntermediatesIncompatible,
		EncodeIntermediateCreationFailed,
		EncodeIntermediateResourcesMissing,
		EncodeCompleted,
		VendorResetBlocked,
		FidelityDispatchStarted,
		FidelityDispatchFailed,
		FidelityDispatchSucceeded,
		Completed
	};

	struct VRMainPassDispatchDiagnosticSnapshot
	{
		VRMainPassDispatchStage lastStage = VRMainPassDispatchStage::None;
		uint32_t lastFrame = 0;
		uint64_t callCount = 0;
		uint64_t encodeAttemptCount = 0;
		uint64_t encodeSuccessCount = 0;
		uint64_t vendorResetBlockedCount = 0;
		uint64_t fidelityAttemptCount = 0;
		uint64_t fidelitySuccessCount = 0;
	};

	struct VRNativeRestorePreparationDiagnosticSnapshot
	{
		uint64_t rejectMask = 0;
		uint32_t frame = 0;
		uint64_t compositorCycleToken = 0;
		uint32_t commitOutcome = 0;
		uint32_t commitFrame = 0;
		uint64_t commitCompositorCycleToken = 0;
		uint64_t commitAttemptCount = 0;
		uint64_t commitSuccessCount = 0;
	};

	enum class VRNativeRestoreCommitDiagnosticOutcome : uint32_t
	{
		NotAttempted,
		PreSubmitProtectionRejected,
		SubmitLeaseRejected,
		PostSubmitPreparationRejected,
		PostSubmitProtectionRejected,
		ControllerCommitRejected,
		Recorded,
	};
#endif

	/** @brief Complete, immutable target captured for one deferred VR render-scale request. */
	struct VRRenderScaleDesiredProfile
	{
		bool pending = false;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint64_t preparationOptionsGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		// Persisted user intent, retained while native-quality modes force the
		// physical render-scale path inactive.
		bool renderScaleModePreference = false;
		bool renderScaleModeEnabled = false;
		uint32_t dlssPreset = kDLSSPresetK;
		bool perfModeEnabled = false;
		bool fsr4RuntimeEnabled = false;
		uint32_t dlssSharpener = static_cast<uint32_t>(DLSSSharpenerMode::RCAS);
		float dlssSharpness = 0.0f;
		float fsrSharpness = 0.0f;
		uint32_t queuedFrame = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		bool directMenuEdit = false;
		VRVendorRelatchPolicy::StartupNativeFallbackControlAction
			startupNativeFallbackControlAction =
				VRVendorRelatchPolicy::StartupNativeFallbackControlAction::PassThrough;
		bool stabilizerDoorHandoff = false;
		uint64_t stabilizerDoorHandoffSerial = 0;

		bool HasPendingSettings() const
		{
			return pending;
		}
	};

	enum class VRRenderScaleRequestQueueDisposition : uint8_t
	{
		Rejected,
		Deferred,
		Coalesced,
		Published
	};

	struct VRRenderScaleRequestQueueResult
	{
		VRRenderScaleRequestQueueDisposition disposition =
			VRRenderScaleRequestQueueDisposition::Rejected;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;

		[[nodiscard]] bool Accepted() const
		{
			return disposition != VRRenderScaleRequestQueueDisposition::Rejected &&
			       requestID != 0 &&
			       transitionEpoch != 0;
		}

		[[nodiscard]] bool Published() const
		{
			return disposition == VRRenderScaleRequestQueueDisposition::Published;
		}

		[[nodiscard]] bool Deferred() const
		{
			return disposition == VRRenderScaleRequestQueueDisposition::Deferred;
		}
	};

	enum class UpscalingTransitionApplyDisposition : uint8_t
	{
		Rejected,
		NoChange,
		AppliedSynchronously,
		Queued,
		Deferred,
		Coalesced
	};

	enum class UpscalingTransitionApplyRejection : uint8_t
	{
		None,
		OpenComposite,
		StartupNativeFallback,
		TransitionOwnership,
		QueueRejected,
		NeuralRenderScaleRequired
	};

	/** Exact outcome from the internal atomic profile transition entry point. */
	struct UpscalingTransitionApplyResult
	{
		UpscalingTransitionApplyDisposition disposition =
			UpscalingTransitionApplyDisposition::Rejected;
		UpscalingTransitionApplyRejection rejection =
			UpscalingTransitionApplyRejection::None;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
	};

	struct VRRenderScaleRelatchSignature
	{
		bool valid = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		bool renderScaleActive = false;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
	};

	using VRRenderScaleBackendKind = UpscalingContracts::VRRenderScaleBackendKind;

	enum class VRRenderScaleResourceChange : uint32_t
	{
		None = 0,
		RenderTargets = 1u << 0,
		VendorRuntime = 1u << 1,
		Presentation = 1u << 2,
		Options = 1u << 3
	};

	/** @brief Backend-neutral identity for resources owned by one physical render-scale contract. */
	struct VRRenderScaleResourceKey
	{
		bool reversedDepth = false;
		double additionalDepthBytesPerPixel = 0;
		bool valid = false;
		bool active = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t contextCount = 0;
		bool foveatedVendorDispatch = false;
		bool peripheryTAA = false;
	};

	struct VRRenderScaleResourceCompatibility
	{
		uint32_t changeMask = static_cast<uint32_t>(VRRenderScaleResourceChange::None);
		bool exact = false;
		bool canReuseRenderTargets = false;
		bool canReuseVendorRuntime = false;
		bool canReusePresentation = false;
	};

	enum class VRRenderScaleRelatchAction : uint32_t
	{
		None = 0,
		RecreateRenderTargets = 1u << 0,
		ResetDLSS = 1u << 1,
		ResetFSR = 1u << 2,
		RecreateFSR = 1u << 3,
		RefreshPresentation = 1u << 4,
		UpdateOptions = 1u << 5,
		RetireTransientResources = 1u << 6
	};

	enum class VRRenderScaleMemoryPressure : uint8_t
	{
		Unknown,
		Normal,
		Elevated,
		High,
		Critical
	};

	enum class VRRenderScaleSystemCommitAdmissionPolicy : uint8_t
	{
		None,
		BoundedReserve,
		DoorHandoffFixedReserve
	};

	enum class VRRenderScaleMemoryTrimReason : uint8_t
	{
		None,
		RapidRelatch,
		Pressure,
		PostLoad,
		NativeRestore
	};

	/** @brief Immutable physical work plan admitted for one transition epoch. */
	struct VRRenderScaleRelatchPlan
	{
		bool valid = false;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		UpscaleMethod previousVendorMethod = UpscaleMethod::kNONE;
		VRRenderScaleResourceKey current{};
		VRRenderScaleResourceKey target{};
		VRRenderScaleResourceCompatibility compatibility{};
		uint32_t actionMask = static_cast<uint32_t>(VRRenderScaleRelatchAction::None);
		bool reuseRenderTargets = false;
		bool reuseStableRenderTargets = false;
		bool reusePublishableInactiveRenderTargets = false;
		bool renderTargetDimensionsMatch = false;
		bool stableContractEvidenceMatches = false;
		bool stateScreenDimensionsMatch = false;
		uint64_t renderTargetMissingMask = 0;
		uint64_t renderTargetRequiredMissingMask = 0;
		uint64_t renderTargetDimensionMismatchMask = 0;
		uint64_t stableContractEvidenceBlockers = 0;
		uint32_t stateScreenWidth = 0;
		uint32_t stateScreenHeight = 0;
		bool vendorDimensionsUnchanged = false;
		bool reuseSharedSubmitResources = false;
		bool preserveDLSSResources = false;
		bool preserveFSRResources = false;
		bool reuseCompatibleFSRResources = false;
		bool preserveCompatibleFSRIntermediates = false;
		bool retainInactiveDLSSResources = false;
		bool retainWarmDLSSResources = false;
		bool retainWarmFSRResources = false;
		bool reuseWarmTargetRuntime = false;
		bool destroyDLSSResources = false;
		bool destroyFSRResources = false;
		bool recreateFSRResources = false;
		bool waitForFSRDrain = false;
		bool lowPeakNativeRestore = false;
		bool preserveStablePresentationResources = false;
		VRRenderScaleMemoryPressure memoryPressure = VRRenderScaleMemoryPressure::Unknown;
		uint64_t estimatedCurrentBytes = 0;
		uint64_t estimatedTargetBytes = 0;
		uint64_t estimatedAdditionalBytes = 0;
		uint64_t projectedAdditionalBytes = 0;
		uint64_t projectedUsageBytes = 0;
		uint64_t admissionUsageLimitBytes = 0;
		uint64_t postTrimAdmissionUsageLimitBytes = 0;
		uint64_t projectedSystemCommitAdditionalBytes = 0;
		uint64_t projectedSystemCommitBytes = 0;
		VRRenderScaleSystemCommitAdmissionPolicy systemCommitAdmissionPolicy =
			VRRenderScaleSystemCommitAdmissionPolicy::None;
		uint64_t systemCommitLimitBytes = 0;
		uint64_t systemCommitReserveBytes = 0;
		uint64_t systemCommitAdmissionLimitBytes = 0;
		bool pressureCleanupRequired = false;
		bool projectedResidencyGuardActive = false;
		bool projectedResidencyPostTrimRelaxed = false;
		bool projectedResidencyDeferred = false;
		bool systemCommitGuardActive = false;
		bool doorHandoffHardReserveOnly = false;
		bool systemCommitDeferred = false;
		bool pressureDeferred = false;
		bool emergencySystemCommitGuardActive = false;
		uint64_t emergencySystemCommitProjectionMultiplier = 0;
		uint64_t emergencySystemCommitMinimumProjectionBytes = 0;
		bool emergencySystemCommitProjectionValid = false;
		uint64_t emergencyProjectedSystemCommitAdditionalBytes = 0;
		uint64_t emergencyProjectedSystemCommitBytes = 0;
		uint64_t emergencySystemCommitReserveBytes = 0;
		uint64_t emergencySystemCommitAdmissionLimitBytes = 0;
		bool emergencySystemCommitSafe = false;
	};

	struct VRRenderScaleRetirementSnapshot
	{
		uint32_t pendingSets = 0;
		uint64_t oldestEpoch = 0;
		uint64_t newestEpoch = 0;
		uint32_t nextCleanupFrame = 0;
		bool fencePending = false;
		bool capacityBlocked = false;
	};

	struct VREngineTargetRetirementSnapshot
	{
		bool supported = false;
		bool pending = false;
		uint64_t oldestEpoch = 0;
		uint64_t newestEpoch = 0;
		uint32_t pendingGenerations = 0;
		uint32_t capturedPointerCount = 0;
		uint32_t aliasedPointerCount = 0;
		uint32_t provenPointerCount = 0;
		uint32_t retainedUnprovenPointerCount = 0;
		uint32_t replacedPointerCount = 0;
		uint32_t poisonReferenceCount = 0;
		uint32_t restoredPointerCount = 0;
		uint32_t pendingReleaseCount = 0;
		uint32_t lastReleasedPointerCount = 0;
		uint64_t totalReleasedPointerCount = 0;
		uint32_t completedCount = 0;
		uint32_t fenceFailures = 0;
		bool fencePending = false;
		bool capacityBlocked = false;
	};

	struct VRRenderScaleMemorySnapshot
	{
		bool valid = false;
		uint32_t sampleFrame = 0;
		uint64_t transitionEpoch = 0;
		uint64_t budgetBytes = 0;
		uint64_t currentUsageBytes = 0;
		uint64_t currentReservationBytes = 0;
		uint64_t availableForReservationBytes = 0;
		uint64_t headroomBytes = 0;
		double usageRatio = 0.0;
		bool systemCommitValid = false;
		uint64_t systemCommitBytes = 0;
		uint64_t systemCommitLimitBytes = 0;
		uint64_t systemCommitHeadroomBytes = 0;
		double systemCommitRatio = 0.0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool processPrivateUsageValid = false;
		uint64_t processPrivateUsageBytes = 0;
#endif
		VRRenderScaleMemoryPressure observedPressure = VRRenderScaleMemoryPressure::Unknown;
		VRRenderScaleMemoryPressure pressure = VRRenderScaleMemoryPressure::Unknown;
		uint32_t pressureSinceFrame = 0;
		uint32_t recoverySamples = 0;
	};

	struct VRRenderScaleMemoryTrimSnapshot
	{
		bool pending = false;
		VRRenderScaleMemoryTrimReason reason = VRRenderScaleMemoryTrimReason::None;
		uint64_t ownerEpoch = 0;
		uint32_t requestedFrame = 0;
		uint32_t completedFrame = 0;
		uint32_t fenceFailures = 0;
		uint32_t completedCount = 0;
		uint32_t failures = 0;
		bool lastSucceeded = false;
		uint32_t preRecreateDrainCount = 0;
		uint32_t preRecreateDrainFailures = 0;
		uint32_t lastOfferedResourceCount = 0;
		bool lastOfferUsedDecommit = false;
	};

	static constexpr std::size_t kVRRenderScaleCommonTargetOfferCapacity = 64u;
	enum class VRRenderScaleCommonTargetOfferAPI : uint8_t
	{
		None,
		Device4,
		Device2
	};

	// One synchronous pre-recreate offer transaction. Fixed storage keeps this
	// transition-only optimization allocation-free and preserves the exact API
	// pair required for reclaim when the old generation remains reachable.
	struct VRRenderScaleCommonTargetOffer
	{
		HRESULT result = E_NOINTERFACE;
		VRRenderScaleCommonTargetOfferAPI api =
			VRRenderScaleCommonTargetOfferAPI::None;
		uint32_t resourceCount = 0;
		bool usedDecommit = false;
		std::array<winrt::com_ptr<IDXGIResource>,
			kVRRenderScaleCommonTargetOfferCapacity>
			resources{};
		std::array<std::uintptr_t,
			kVRRenderScaleCommonTargetOfferCapacity>
			identities{};
		winrt::com_ptr<IDXGIDevice4> device4;
		winrt::com_ptr<IDXGIDevice2> device2;

		[[nodiscard]] bool Succeeded() const noexcept
		{
			return SUCCEEDED(result) && resourceCount != 0 &&
			       api != VRRenderScaleCommonTargetOfferAPI::None;
		}
	};

	struct VRRenderScalePostLoadRecoverySnapshot
	{
		bool active = false;
		uint64_t recoveryEpoch = 0;
		uint64_t transitionEpoch = 0;
		uint64_t loadingSerial = 0;
		uint32_t startFrame = 0;
		uint32_t lastSampleFrame = 0;
		uint32_t admissionWaitStartFrame = 0;
		uint32_t firstSettledFrame = 0;
		uint32_t lastSettledFrame = 0;
		uint32_t settledSamples = 0;
		uint64_t baselineUsageBytes = 0;
		uint64_t peakUsageBytes = 0;
		uint64_t baselineSystemCommitBytes = 0;
		uint64_t peakSystemCommitBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint64_t baselineProcessPrivateUsageBytes = 0;
		uint64_t peakProcessPrivateUsageBytes = 0;
#endif
		VRRenderScaleMemoryPressure peakPressure = VRRenderScaleMemoryPressure::Unknown;
		bool cleanupArmed = false;
		bool cleanupDrained = false;
		bool trimArmed = false;
		bool trimCompleted = false;
		bool trimSucceeded = false;
		bool settleTimeoutUsed = false;
		bool settleDeadlineExpired = false;
		bool timedAttemptConsumed = false;
		bool timedAttemptInProgress = false;
		uint64_t timedAttemptStartTickMs = 0;
		VRVendorRelatchPolicy::PostLoadVendorTeardownPhase vendorTeardownPhase =
			VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Idle;
		bool vendorTeardownFallbackRequested = false;
		bool engineTargetCreateEntered = false;
		bool relatchAdmitted = false;
		bool cleanupDeferredUntilStable = false;
	};

	struct VRRenderScalePhysicalMutationSnapshot
	{
		uint64_t epoch = 0;
		uint64_t serializationEpoch = 0;
		uint64_t chainSerial = 0;
		uint64_t startTickMs = 0;
		VRVendorRelatchPolicy::PostMutationProgressPhase progressPhase =
			VRVendorRelatchPolicy::PostMutationProgressPhase::None;
		uint64_t lastProgressTickMs = 0;
		bool emergencyAttemptConsumed = false;
		bool emergencyRecoveryRequested = false;
	};

	enum class VRVendorRuntimeLifecyclePhase : uint8_t
	{
		Inactive,
		Dirty,
		WaitingForDrain,
		Destroying,
		Creating,
		Ready,
		Failed
	};

	enum class VRVendorResourceResetResult : uint8_t
	{
		Ready,
		Pending,
		Failed,
		FailedAfterMutation
	};

	struct VRVendorRuntimeLifecycleSnapshot
	{
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		VRVendorRuntimeLifecyclePhase phase = VRVendorRuntimeLifecyclePhase::Inactive;
		uint64_t transitionEpoch = 0;
		uint32_t requestedGeneration = 0;
		uint32_t runtimeGeneration = 0;
		uint32_t stateFrame = 0;
		uint32_t attempts = 0;
		uint32_t deferrals = 0;
		uint32_t failures = 0;
		bool resourcesPresent = false;
		bool readyForContract = false;
	};

	enum class VRRenderScaleRetryKind : uint8_t
	{
		Other,
		Pressure,
		Retirement,
		Backend,
		PreMutationReadiness
	};

	enum class VRRenderScaleFailureKind : uint8_t
	{
		None,
		Unknown,
		Backend,
		OutOfMemory,
		DeviceLost
	};

	struct VRRenderScaleTransitionMetrics
	{
		bool valid = false;
		bool completed = false;
		bool superseded = false;
		uint64_t transitionEpoch = 0;
		uint64_t requestID = 0;
		uint32_t contractGeneration = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleResourceKey resources{};
		uint32_t requestedFrame = 0;
		uint32_t preparingFrame = 0;
		uint32_t applyingFrame = 0;
		uint32_t appliedFrame = 0;
		uint32_t stableFrame = 0;
		uint32_t totalFrames = 0;
		uint32_t retries = 0;
		uint32_t pressureDeferrals = 0;
		uint32_t retirementDeferrals = 0;
		uint32_t backendDeferrals = 0;
		uint32_t readinessDeferrals = 0;
		uint32_t failures = 0;
		uint32_t outOfMemoryFailures = 0;
		uint32_t deviceLostFailures = 0;
		uint32_t fidelityMismatches = 0;
		VRRenderScaleFailureKind lastFailure = VRRenderScaleFailureKind::None;
		VRRenderScaleMemoryPressure peakPressure = VRRenderScaleMemoryPressure::Unknown;
		uint64_t peakUsageBytes = 0;
		uint64_t peakSystemCommitBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint64_t peakProcessPrivateUsageBytes = 0;
#endif
		uint32_t peakRetiredSets = 0;
		uint32_t memoryTrimCount = 0;
		uint32_t memoryTrimFailures = 0;
		uint32_t memoryPreRecreateDrainCount = 0;
		uint32_t memoryPreRecreateDrainFailures = 0;
	};

	static constexpr std::size_t kVRRenderScaleTransitionMetricRetentionCapacity = 50;
	static constexpr std::size_t kVRRenderScaleStressEventRetentionCapacity =
		(kVRRenderScaleTransitionMetricRetentionCapacity * 6) + 2;

	struct VRRenderScaleMetricsSnapshot
	{
		VRRenderScaleTransitionMetrics current{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::array<VRRenderScaleTransitionMetrics, kVRRenderScaleTransitionMetricRetentionCapacity> recent{};
		uint32_t nextIndex = 0;
		uint32_t count = 0;
#endif
	};

	enum class VRRenderScaleFidelityMismatch : uint32_t
	{
		None = 0,
		Evaluation = 1u << 0,
		Epoch = 1u << 1,
		Method = 1u << 2,
		Generation = 1u << 3,
		InputDimensions = 1u << 4,
		OutputDimensions = 1u << 5,
		EyeAsymmetry = 1u << 6
	};

	struct VRRenderScaleFidelityEyeSnapshot
	{
		uint32_t frame = 0;
		uint32_t generation = 0;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		bool evaluated = false;
		bool valid = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool fsrDispatchPathValid = false;
		VRRenderScaleBackendKind fsrDispatchBackend = VRRenderScaleBackendKind::None;
		bool fsrRuntimeFallback = false;
		uint64_t fsrDispatchSerial = 0;
#endif
	};

	struct VRRenderScaleFidelitySnapshot
	{
		bool active = false;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		uint32_t expectedInputWidth = 0;
		uint32_t expectedInputHeight = 0;
		uint32_t expectedOutputWidth = 0;
		uint32_t expectedOutputHeight = 0;
		uint32_t observationEyeMask = 0;
		uint32_t evaluationEyeMask = 0;
		uint32_t invariantEyeMask = 0;
		uint32_t lastMismatchMask = static_cast<uint32_t>(VRRenderScaleFidelityMismatch::None);
		uint32_t mismatchCount = 0;
		uint32_t consecutiveValidFrames = 0;
		uint32_t lastBothEyesFrame = 0;
		bool bothEyesValid = false;
		std::array<VRRenderScaleFidelityEyeSnapshot, 2> eyes{};
	};

	using VRRenderScalePresentationPath = UpscalingContracts::VRRenderScalePresentationPath;

	struct VRRenderScalePresentationObservation
	{
		bool valid = false;
		VRRenderScalePresentationPath path = VRRenderScalePresentationPath::Unknown;
		uint32_t eyeIndex = 0;
		uint32_t frame = 0;
		uint64_t compositorCycleToken = 0;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t expectedInputWidth = 0;
		uint32_t expectedInputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		VRRenderScaleBackendKind vendorBackend = VRRenderScaleBackendKind::None;
		uint32_t vendorDispatchFrame = 0;
		uint64_t vendorDispatchSerial = 0;
		bool vendorRuntimeFallback = false;
		bool loadingOrMenuContext = false;
		bool transitionCooldown = false;
		VRPresentationStretchTelemetryPolicy::StretchReason stretchReason =
			VRPresentationStretchTelemetryPolicy::StretchReason::Unattributed;
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::shared_ptr<const NeuralCaptureRecord> neuralCapture;
		std::uintptr_t neuralCaptureTexture = 0;
#endif
		bool retainedNeuralPair = false;
		uint64_t retainedNeuralCompositorCycleToken = 0;
		uint64_t retainedNeuralSettingsKey = 0;
		NeuralRendering::SubmitStereoSourceProof retainedNeuralSubmitSourceProof{};
	};

	using VRRenderScalePresentationEyeSnapshot = UpscalingContracts::VRRenderScalePresentationEyeSnapshot;
	using VRRenderScaleStereoPresentationProof = UpscalingContracts::VRRenderScaleStereoPresentationProof;
	using VRRenderScalePresentationSnapshot = UpscalingContracts::VRRenderScalePresentationSnapshot;

#ifdef DEVBENCH_BRIDGE_ENABLED
	static constexpr uint32_t kVRLoadPresentationProbeGridSize = 5;
	static constexpr uint32_t kVRLoadPresentationProbeSampleCount =
		kVRLoadPresentationProbeGridSize * kVRLoadPresentationProbeGridSize;
	static constexpr uint32_t kVRLoadPresentationProbeRetentionCapacity = 4096;
	static constexpr uint32_t kVRLoadPresentationProbePendingCapacity = 16;

	enum class VRLoadPresentationProbeCaptureStatus : uint8_t
	{
		Pending,
		Complete,
		InvalidTexture,
		UnsupportedTexture,
		ResourceFailure,
		QueueSaturated,
		MapFailure
	};

	enum class VRLoadPresentationProbeSubmitPath : uint8_t
	{
		Unknown,
		Original,
		Upscaled,
		TransitionHold,
		CompositorHold,
		InSceneOverlay,
		CompositorKeepalive,
		CompositorQuarantine
	};

	struct VRLoadPresentationProbeRecord
	{
		uint64_t sequence = 0;
		uint64_t sessionID = 0;
		uint64_t queuedQpc = 0;
		uint64_t completedQpc = 0;
		uint64_t compositorCycleToken = 0;
		uint32_t frame = 0;
		uint32_t lastCompletedWorldFrame = 0;
		uint32_t loadingCloseFrame = 0;
		uint32_t eyeIndex = 0;
		VRLoadPresentationProbeSubmitPath submitPath = VRLoadPresentationProbeSubmitPath::Unknown;
		VRRenderScalePresentationPath presentationPath = VRRenderScalePresentationPath::Unknown;
		VRLoadPresentationProbeCaptureStatus captureStatus = VRLoadPresentationProbeCaptureStatus::Pending;
		uintptr_t textureAddress = 0;
		uint32_t textureWidth = 0;
		uint32_t textureHeight = 0;
		uint32_t textureFormat = 0;
		uint32_t textureArraySize = 0;
		uint32_t textureSampleCount = 0;
		uint32_t textureColorSpace = 0;
		uint32_t sourceSubresource = 0;
		uintptr_t textureIdentity = 0;
		float boundsUMin = 0.0f;
		float boundsVMin = 0.0f;
		float boundsUMax = 1.0f;
		float boundsVMax = 1.0f;
		uint32_t viewportCount = 0;
		float viewportTopLeftX = 0.0f;
		float viewportTopLeftY = 0.0f;
		float viewportWidth = 0.0f;
		float viewportHeight = 0.0f;
		uint32_t scissorCount = 0;
		int32_t scissorLeft = 0;
		int32_t scissorTop = 0;
		int32_t scissorRight = 0;
		int32_t scissorBottom = 0;
		bool rasterizerScissorEnabled = false;
		uint32_t submitFlags = 0;
		uint32_t compositorResult = 0;
		bool compositorResultKnown = false;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		bool loadingMenu = false;
		bool mainMenu = false;
		bool postLoadResetPending = false;
		bool stabilizerSyncPending = false;
		bool renderScaleModeActive = false;
		bool presentationUpscalingActive = false;
		uint32_t handoffSource = 0;
		uint32_t handoffRoute = 0;
		uint64_t handoffProtectionEpoch = 0;
		uint64_t handoffLoadingSerial = 0;
		uint64_t handoffCompositorCycleToken = 0;
		uint64_t handoffHoldElapsedMs = 0;
		uint64_t handoffSoftDeadlineMs = 0;
		uint64_t handoffHardDeadlineMs = 0;
		uint64_t handoffTimeoutElapsedMs = 0;
		uint64_t handoffTimeoutBudgetMs = 0;
		bool firstPostTimeoutSubmit = false;
		uint32_t timeoutSubmitCorrelation = 0;
		bool hamClearObserved = false;
		bool hamClearEligible = false;
		bool hamClearDeferred = false;
		bool hamClearExecuted = false;
		uint32_t hamClearPhase = 0;
		uint64_t hamClearDispatchSequence = 0;
		bool hamCaptureRequested = false;
		uint64_t hamCaptureSequence = 0;
		VRLoadPresentationProbeCaptureStatus hamCaptureStatus = VRLoadPresentationProbeCaptureStatus::Pending;
		bool luminanceValid = false;
		float minimumLuminance = 0.0f;
		float maximumLuminance = 0.0f;
		float meanLuminance = 0.0f;
		float edgeMeanLuminance = 0.0f;
		float centerLuminance = 0.0f;
		uint32_t whiteSampleCount = 0;
		uint32_t brightSampleCount = 0;
		uint32_t blackSampleCount = 0;
		uint32_t darkSampleCount = 0;
		uint32_t edgeWhiteSampleCount = 0;
		uint32_t edgeBrightSampleCount = 0;
		uint32_t edgeBlackSampleCount = 0;
		uint32_t edgeDarkSampleCount = 0;
		float edgeBrightMinimumLuminance = 0.0f;
		float edgeBrightMaximumLuminance = 0.0f;
		bool predominantlyWhite = false;
		bool predominantlyBlack = false;
		bool hamWhitePattern = false;
		bool hamBrightPattern = false;
		bool hamBlackPattern = false;
		bool hamDarkPattern = false;
		std::array<float, kVRLoadPresentationProbeSampleCount> luminance{};
	};

	static constexpr std::size_t
		kVRRenderScalePreparationEventRetentionCapacity = 512;

	enum class VRRenderScalePreparationEventType : uint8_t
	{
		RequestQueued,
		AdmissionCheck,
		EarlyExit,
		ShaderCacheBusyWait,
		SSSRaymarchPrewarm,
		SSGIPrewarm,
		DLSSPreparation,
		FSRPreparation,
		FSR4Preparation,
		D3DObjectCreation,
		TotalPreparation,
		RequestToPrepared,
		PreparedToCreator
	};

	enum class VRRenderScalePreparationOutcome : uint8_t
	{
		Observed,
		Eligible,
		Busy,
		Ready,
		NotNeeded,
		Failed,
		Superseded,
		DeviceChanged,
		Cancelled,
		ProtectedFallback
	};

	enum class VRRenderScalePreparationReason : uint64_t
	{
		None = 0,
		InactiveRequest = 1ull << 0,
		WrongOrigin = 1ull << 1,
		MethodIneligible = 1ull << 2,
		RenderScaleDisabled = 1ull << 3,
		QualityIneligible = 1ull << 4,
		MissingDevice = 1ull << 5,
		InvalidDimensions = 1ull << 6,
		DeviceLost = 1ull << 7,
		PostLoadReset = 1ull << 8,
		ProviderReset = 1ull << 9,
		ShaderCacheBusy = 1ull << 10,
		AlreadyAttempted = 1ull << 11,
		MemoryUnavailable = 1ull << 12,
		Superseded = 1ull << 13,
		DeviceChanged = 1ull << 14,
		ShaderFailure = 1ull << 15,
		ProviderFailure = 1ull << 16,
		NonDirectEdit = 1ull << 17
	};

	struct VRRenderScalePreparationEvent
	{
		uint64_t sequence = 0;
		uint64_t sessionID = 0;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint64_t optionsGeneration = 0;
		uint64_t shaderDefinesGeneration = 0;
		uintptr_t deviceIdentity = 0;
		uint32_t frame = 0;
		uint32_t lastFrame = 0;
		uint32_t occurrences = 1;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		bool fsr4RuntimeEnabled = false;
		VRRenderScalePreparationEventType type =
			VRRenderScalePreparationEventType::AdmissionCheck;
		VRRenderScalePreparationOutcome outcome =
			VRRenderScalePreparationOutcome::Observed;
		uint64_t reasonMask = 0;
		uint64_t beginQpc = 0;
		uint64_t endQpc = 0;
		uint64_t durationQpcTicks = 0;
		uint64_t bytecodeCompilationQpcTicks = 0;
		uint64_t d3dObjectCreationQpcTicks = 0;
	};

	struct VRRenderScalePreparationTelemetrySnapshot
	{
		bool active = false;
		uint64_t sessionID = 0;
		uint64_t qpcFrequency = 0;
		uint64_t nextSequence = 1;
		uint32_t nextIndex = 0;
		uint32_t count = 0;
		uint32_t overwrittenEvents = 0;
		uint32_t coalescedEvents = 0;
		std::array<
			VRRenderScalePreparationEvent,
			kVRRenderScalePreparationEventRetentionCapacity>
			events{};
	};

	struct VRRenderScalePreparationAdmissionSnapshot
	{
		bool observed = false;
		uint64_t sequence = 0;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint32_t frame = 0;
		VRRenderScalePreparationOutcome outcome =
			VRRenderScalePreparationOutcome::Observed;
		uint64_t reasonMask = 0;
	};
#endif

	enum class VRRenderScaleStressEventType : uint8_t
	{
		SessionStarted,
		Request,
		Retry,
		Applied,
		Stable,
		Failure,
		SessionStopped
	};

	struct VRRenderScaleStressEvent
	{
		uint64_t sequence = 0;
		uint64_t sessionID = 0;
		uint32_t frame = 0;
		uint32_t lastFrame = 0;
		uint32_t occurrences = 1;
		VRRenderScaleStressEventType type = VRRenderScaleStressEventType::Request;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		UpscaleMethod method = UpscaleMethod::kNONE;
		bool active = false;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Idle;
		VRRenderScaleMemoryPressure pressure = VRRenderScaleMemoryPressure::Unknown;
		VRRenderScaleRetryKind retryKind = VRRenderScaleRetryKind::Other;
		VRRenderScaleFailureKind failureKind = VRRenderScaleFailureKind::None;
		uint64_t usageBytes = 0;
		uint64_t systemCommitBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint64_t processPrivateUsageBytes = 0;
#endif
		uint32_t retries = 0;
		uint32_t failures = 0;
		uint32_t fidelityMismatches = 0;
		uint64_t vendorWorkGateState = 0;
		uint32_t vendorWorkGateMask = 0;
		uint32_t vendorWorkGateEffectiveMask = 0;
		uint32_t vendorWorkGateEpoch = 0;
		bool vendorLifecycleGateRelevant = false;
		bool vendorLifecycleMutationDeferred = false;
		bool existingVendorDispatchReady = false;
	};

	struct VRRenderScaleStressSessionSnapshot
	{
		bool active = false;
		uint64_t sessionID = 0;
		uint32_t startFrame = 0;
		uint32_t endFrame = 0;
		uint64_t nextSequence = 1;
		uint32_t nextIndex = 0;
		uint32_t count = 0;
		uint32_t overwrittenEvents = 0;
		uint32_t coalescedDuplicateCount = 0;
		uint64_t baselineVendorEvaluatedEyeObservations = 0;
		uint64_t baselineValidatedPresentationHoldEyeObservations = 0;
		uint64_t baselinePresentationStretchEyeObservations = 0;
		uint64_t baselineVendorFailureStretchEyeObservations = 0;
		uint64_t baselineBoundsMismatchOriginalFallbackEyeObservations = 0;
		uint64_t baselinePresentationStretchEpisodes = 0;
		uint64_t baselinePresentationStretchCompletedEpisodes = 0;
		uint64_t baselinePresentationStretchTimedCompletedEpisodes = 0;
		uint64_t baselinePresentationStretchCompletedFrames = 0;
		uint64_t baselinePresentationStretchCompletedQpcTicks = 0;
		uint64_t baselineMaximumPresentationStretchFrames = 0;
		uint64_t baselineMaximumPresentationStretchQpcTicks = 0;
		// Session-local compositor-cycle metrics. Counters saturate at uint64 max;
		// frame fields count cycles and duration fields are QPC ticks.
		uint64_t presentationStretchEpisodes = 0;
		uint64_t presentationStretchCompletedEpisodes = 0;
		uint64_t presentationStretchTimedCompletedEpisodes = 0;
		uint64_t presentationStretchCompletedFrames = 0;
		uint64_t presentationStretchCompletedQpcTicks = 0;
		bool presentationStretchEpisodeActive = false;
		uint64_t presentationStretchActiveFrames = 0;
		uint64_t presentationStretchActiveQpcTicks = 0;
		bool presentationStretchActiveQpcTimingAvailable = false;
		uint64_t maximumPresentationStretchFrames = 0;
		uint64_t maximumPresentationStretchQpcTicks = 0;
		uint64_t presentationStretchQpcFrequency = 0;
		std::vector<VRPresentationStretchTelemetryPolicy::EpisodeTrace> presentationStretchEpisodeTrace{};
		uint64_t presentationStretchEpisodeTraceOverflow = 0;
		// Stop closes an in-progress episode into the completed totals while
		// retaining this tail evidence from immediately before closure.
		bool presentationStretchEpisodeActiveAtStop = false;
		uint64_t presentationStretchActiveFramesAtStop = 0;
		uint64_t presentationStretchActiveQpcTicksAtStop = 0;
		bool presentationStretchActiveQpcTimingAvailableAtStop = false;
		// Bit zero is left eye and bit one is right eye. An incomplete cycle is
		// failure evidence and never contributes to the completed frame count.
		bool presentationStretchIncompleteStereoCycleAtStop = false;
		uint32_t presentationStretchIncompleteStereoEyeMaskAtStop = 0;
		std::array<VRRenderScaleStressEvent, kVRRenderScaleStressEventRetentionCapacity> events{};
	};

	/** @brief Immutable controller-visible profile at one transition milestone. */
	struct VRRenderScaleProfileSnapshot
	{
		bool valid = false;
		bool active = false;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint64_t preparationOptionsGeneration = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t dlssSharpener = static_cast<uint32_t>(DLSSSharpenerMode::RCAS);
		float dlssSharpness = 0.0f;
		float fsrSharpness = 0.0f;
		float renderScale = 1.0f;
		bool renderScaleModePreference = false;
		bool renderScaleModeEnabled = false;
		bool perfModeEnabled = false;
		bool fsr4RuntimeEnabled = false;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t queuedFrame = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		bool directMenuEdit = false;
		bool stabilizerDoorHandoff = false;
		uint64_t stabilizerDoorHandoffSerial = 0;
		VRRenderScaleResourceKey resources{};
	};

	/** @brief Coherent read model for the complete render-scale transition controller. */
	struct VRRenderScaleTransitionSnapshot
	{
		VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Idle;
		uint64_t targetEpoch = 0;
		uint64_t transitionStartEpoch = 0;
		uint32_t transitionStartFrame = 0;
		uint32_t stateFrame = 0;
		uint64_t revision = 0;
		VRRenderScaleProfileSnapshot requested{};
		VRRenderScaleProfileSnapshot applying{};
		VRRenderScaleProfileSnapshot applied{};
		VRRenderScaleProfileSnapshot stable{};
		VRRenderScaleRelatchPlan relatchPlan{};
		VRRenderScaleRetirementSnapshot retirement{};
		VREngineTargetRetirementSnapshot engineTargetRetirement{};
		VRRenderScaleMemorySnapshot memory{};
		VRRenderScaleMemoryTrimSnapshot memoryTrim{};
		VRRenderScalePostLoadRecoverySnapshot postLoadRecovery{};
		VRVendorRuntimeLifecycleSnapshot dlssLifecycle{};
		VRVendorRuntimeLifecycleSnapshot fsrLifecycle{};
		VRRenderScaleMetricsSnapshot metrics{};
		VRRenderScaleFidelitySnapshot fidelity{};
		VRRenderScalePresentationSnapshot presentation{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleOwnerKey desiredOwner{};
		VRRenderScaleOwnerKey physicalOwner{};
		VRRenderScaleOwnerKey presentationOwner{};
		VRRenderScalePhysicalPhase physicalPhase =
			VRRenderScalePhysicalPhase::None;
		VRRenderScalePresentationPhase presentationPhase =
			VRRenderScalePresentationPhase::Idle;
#endif
	};

	/** @brief Compact controller state consumed by the per-eye presentation path. */
	struct VRRenderScaleHotPresentationContract
	{
		uint64_t compositorCycleToken = 0;
		uint32_t frame = 0;
		uint64_t revision = 0;
		VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Idle;
		uint64_t targetEpoch = 0;
		uint32_t stateFrame = 0;
		VRRenderScaleProfileSnapshot applied{};
		VRRenderScaleProfileSnapshot stable{};
		VRRenderScalePresentationSnapshot presentation{};
		uint64_t postLoadRecoveryLoadingSerial = 0;
	};
	static_assert(
		sizeof(VRRenderScaleHotPresentationContract) <
		sizeof(VRRenderScaleTransitionSnapshot));

	struct VRRenderScaleStereoEyeResourceContract
	{
		uint32_t contractGeneration = 0;
		D3D11_TEXTURE2D_DESC colorInputDesc{};
		D3D11_TEXTURE2D_DESC colorOutputDesc{};
		winrt::com_ptr<ID3D11Texture2D> colorInput;
		winrt::com_ptr<ID3D11Texture2D> colorOutput;
		winrt::com_ptr<ID3D11Texture2D> depth;
		winrt::com_ptr<ID3D11Texture2D> linearDepth;
		winrt::com_ptr<ID3D11Texture2D> motionVectors;
		winrt::com_ptr<ID3D11Texture2D> reactiveMask;
		winrt::com_ptr<ID3D11Texture2D> transparencyMask;
		winrt::com_ptr<ID3D11Texture2D> dlssSharpener;
	};

	struct VRRenderScaleStereoResourceLifetime
	{
		static constexpr uint32_t kAuxiliaryLifetimeCapacity = 36;

		winrt::com_ptr<ID3D11Device> device;
		uint64_t revision = 0;
		uint32_t intermediateGeneration = 0;
		std::array<VRRenderScaleStereoEyeResourceContract, 2> eyes{};
		std::array<winrt::com_ptr<ID3D11Texture2D>,
			kAuxiliaryLifetimeCapacity>
			auxiliaryLifetimes{};
		uint32_t auxiliaryLifetimeCount = 0;
	};

	/** @brief Immutable stereo policy and strong resource ownership for one compositor cycle. */
	struct VRRenderScaleStereoPresentationPacket
	{
		VRRenderScaleHotPresentationContract contract{};
		std::shared_ptr<const VRRenderScaleStereoResourceLifetime> resources;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return contract.compositorCycleToken != 0 && resources;
		}
	};

#ifdef DEVBENCH_BRIDGE_ENABLED
	struct VRRenderScaleAuthorityDiagnosticSnapshot
	{
		VRRenderScaleAuthorityPolicy::Facts facts{};
		VRRenderScaleAuthorityPolicy::Resolution resolution{};
		uint64_t controllerRevision = 0;
		bool controllerRevisionStable = false;
	};

	enum class VRRenderScaleCPUPerformanceCounter : std::size_t
	{
		WindowStartFrame,
		ResourceFullValidations,
		ResourceContractPublishes,
		ResourceContractInvalidations,
		ResourceContractStableChecks,
		ResourceContractStableHits,
		ResourceContractStableMisses,
		HotContractPublishes,
		HotContractReuses,
		PromotionFastSkips,
		PromotionCandidates,
		BoundsGuardFastSkips,
		BoundsGuardCandidates,
		DeferredRecoveryFastSkips,
		DeferredRecoveryCandidates,
		NativeGuardFastSkips,
		NativeGuardCandidates,
		RetirementFastSkips,
		RetirementServices,
		TrimFastSkips,
		TrimServices,
		MemoryTelemetryFastSkips,
		MemoryTelemetryCandidates,
		PostMutationGuardFastSkips,
		PostMutationGuardServices,
		PresentationPacketFastSkips,
		PresentationPacketCaptures,
		PresentationPacketCycleReuses,
		PresentationLifetimeReuses,
		PresentationLifetimeRebuilds,
		PresentationPacketInvalidations,
		PresentationCommitValidations,
		PresentationCommitAccepts,
		PresentationCommitRejects,
		PresentationQueueWaitTotalNanoseconds,
		PresentationQueueWaitMaximumNanoseconds,
		PresentationQueueHoldTotalNanoseconds,
		PresentationQueueHoldMaximumNanoseconds,
		Count
	};
	using VRRenderScaleCPUPerformanceSnapshot = std::array<
		uint64_t,
		static_cast<std::size_t>(
			VRRenderScaleCPUPerformanceCounter::Count)>;

	enum class VRRenderScaleGPUPerformanceCounter : std::size_t
	{
		WindowStartFrame,
		FSRActiveInputCopyCalls,
		FSRActiveInputPixels,
		FSRAvoidedInputPixels,
		FSRDirectGuideInputs,
		FSRDirectGuidePixels,
		FSRGuideCopyFallbacks,
		FSRGuideImportFailures,
		RuntimeFSRStereoBatchAttempts,
		RuntimeFSRStereoBatchReuses,
		RuntimeFSRStereoBatchSuccesses,
		RuntimeFSRStereoBatchNotHandled,
		RuntimeFSRStereoBatchFailures,
		EarlyHAMProtectedInputs,
		EarlyHAMDirectOutputSkips,
		EarlyHAMClearExecutions,
		MirrorConsumerRequests,
		MirrorConsumerSkips,
		MirrorCopyPairs,
		MirrorBlitPairs,
		SpatialCompositeDispatches,
		SpatialCompositePixels,
		SpatialCenterPixels,
		PeripheryTAAHistoryDispatches,
		PeripheryTAAHistoryPixels,
		PeripheryTAAFullEyePixels,
		Count
	};
	using VRRenderScaleGPUPerformanceSnapshot = std::array<
		uint64_t,
		static_cast<std::size_t>(VRRenderScaleGPUPerformanceCounter::Count)>;
#endif

	struct PerfModeState
	{
		struct BootSnapshot
		{
			bool valid = false;
			bool active = false;
			UpscaleMethod method = UpscaleMethod::kNONE;
			uint32_t qualityMode = 0;
			uint32_t dlssPreset = kDLSSPresetK;
			float renderScale = 1.0f;
			uint32_t displayEyeWidth = 0;
			uint32_t displayEyeHeight = 0;
			uint32_t renderEyeWidth = 0;
			uint32_t renderEyeHeight = 0;
			bool renderScaleEnabled = false;
			bool perfModeEnabled = false;
			bool submitStageVendorAllowed = false;
			uint32_t generation = 0;
		};

		void ResetBootLatch();
		void RestoreBootLatch(const BootSnapshot& a_snapshot);
		void RecordTrueHMDSize(uint32_t a_eyeWidth, uint32_t a_eyeHeight);
		bool IsRequested(const Settings& a_settings) const;
		bool IsEligible(const Settings& a_settings, UpscaleMethod a_method) const;
		void UpdateRestartRequiredState(const Settings& a_settings, UpscaleMethod a_method);
		bool EnsureBootLatch(const Settings& a_settings, UpscaleMethod a_method, bool a_allowCreate, uint32_t a_generation = 0);
		bool IsActive(const Settings& a_settings, UpscaleMethod a_method) const;
		bool TryGetOpenVRRenderTargetSize(const Settings& a_settings, UpscaleMethod a_method, uint32_t& a_width, uint32_t& a_height, bool a_allowCreate, uint32_t a_generation = 0);
		void SetSubmitStageVendorAllowed(bool a_allowed);
		float2 GetDisplayScreenSize() const;
		float2 GetRenderScreenSize() const;
		const BootSnapshot& GetBootSnapshot() const { return boot; }
		bool HasKnownHMDSize() const { return trueHMDEyeWidth != 0 && trueHMDEyeHeight != 0; }
		bool HasRestartRequiredChange() const { return restartRequired; }

		uint32_t trueHMDEyeWidth = 0;
		uint32_t trueHMDEyeHeight = 0;
		BootSnapshot boot{};
		bool restartRequired = false;
		bool displaySizeChanged = false;
	};

	PerfModeState perfMode;
	RuntimeResolutionPlan runtimeResolutionPlan;
	void ServiceNeuralRenderingPrewarm();
	std::uint64_t neuralPrewarmOpportunity = 0, neuralPrewarmServiceAtMs = 0;
	bool neuralPrewarmWasMenu = false, neuralPrewarmWasEnabled = false;
	/** @brief Returns the pending request, or a non-pending snapshot of current settings. */
	VRRenderScaleDesiredProfile GetPendingVRRenderScaleDesiredProfile() const;
	/** @brief Resolves a queued portable DLSS preference after adapter capability is known. */
	bool ResolvePendingVRUpscalingProviderSelection();
	/** @brief Publishes or coalesces one complete latest-wins request. */
	VRRenderScaleRequestQueueResult QueueVRRenderScaleRequest(
		UpscaleMethod a_method,
		bool a_renderScaleModeEnabled,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		bool a_fsr4RuntimeEnabled,
		VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu,
		uint64_t a_bufferedStabilizerDoorHandoffSerial = 0,
		VRVendorRelatchPolicy::StartupNativeFallbackControl a_startupFallbackControl =
			VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
		bool a_directMenuEdit = false);
	/** @brief Atomically removes and returns the complete pending request. */
	std::optional<VRRenderScaleDesiredProfile> TakePendingVRRenderScaleRequest();
	/** @brief Rejects a request that was cleared or superseded before application began. */
	bool IsLatestVRRenderScaleRequest(uint64_t a_requestID) const;
	/** @brief Returns one lock-consistent copy of requested, applying, applied, and stable state. */
	VRRenderScaleTransitionSnapshot GetVRRenderScaleTransitionSnapshot() const;
	/// Revalidate the live controller without copying its diagnostics or reusing an earlier eye's publication.
	[[nodiscard]] VRRenderScaleHotPresentationContract ReadVRRenderScalePresentationContract() const;
#ifdef DEVBENCH_BRIDGE_ENABLED
	VRRenderScaleStressSessionSnapshot GetVRRenderScaleStressSessionSnapshot() const;
	/** @brief Returns lock-consistent main- and submit-stage stereo NR route decisions. */
	std::array<NeuralStereoRouteSnapshot, 2> GetNeuralStereoRouteSnapshot() const;
	/** @brief Returns the latest valid-eye submit entry used to judge route freshness. */
	NeuralSubmitCycleSnapshot GetLatestNeuralSubmitCycleSnapshot() const;
#endif
	/** @brief Captures an engine-owned outer submit scope using an opaque source identity. */
	uint64_t BeginNeuralSubmitPairBoundary(
		uint64_t a_compositorCycle,
		uintptr_t a_sourceIdentity,
		vr::EVRSubmitFlags a_flags) noexcept;
	/** @brief Ends an outer submit scope without changing presentation. */
	void EndNeuralSubmitPairBoundary(uint64_t a_token) noexcept;
	/** @brief Proves that one nested eye belongs to the active outer submit. */
	uint64_t ObserveNeuralSubmitPairBoundaryEye(
		uint64_t a_expectedToken,
		uint64_t a_compositorCycle,
		vr::EVREye a_eye,
		const vr::Texture_t* a_texture,
		vr::EVRSubmitFlags a_flags) noexcept;
	static const char* GetNeuralStereoRouteRoleName(NeuralStereoRouteRole a_role);
	static const char* GetNeuralStereoPairDispositionName(NeuralStereoPairDisposition a_disposition);
	static const char* GetNeuralStereoFallbackReasonName(NeuralStereoFallbackReason a_reason);
#ifdef DEVBENCH_BRIDGE_ENABLED
	void StartVRRenderScaleStressSession();
	void StopVRRenderScaleStressSession();
	void ResetVRRenderScaleStressSession();
	json BuildVRRenderScaleIterationRecord() const;
	bool WriteVRRenderScaleIterationRecord() const;
	/** @brief Resolves live render-scale owners for diagnostics without scheduling work. */
	VRRenderScaleAuthorityDiagnosticSnapshot
	GetVRRenderScaleAuthorityDiagnosticSnapshot() const;
	VRRenderScalePreparationTelemetrySnapshot
	GetVRRenderScalePreparationTelemetrySnapshot() const;
	/** @brief Returns bounded retry causes, observed waits and stabilization milestones. */
	json BuildVRRenderScaleRetryTelemetry() const;
	/** @brief Returns the latest admission decision for one exact preparation request. */
	VRRenderScalePreparationAdmissionSnapshot
	GetVRRenderScalePreparationAdmissionSnapshot(
		uint64_t a_requestID,
		uint64_t a_transitionEpoch) const;
	VRRenderScaleCPUPerformanceSnapshot
	GetVRRenderScaleCPUPerformanceSnapshot() const noexcept;
	/** @brief Reports whether the current CPU telemetry session is recording. */
	[[nodiscard]] bool IsVRRenderScaleCPUPerformanceTelemetryActive() const noexcept;
	/** @brief Returns zero after reset, otherwise the retained active or stopped session ID. */
	[[nodiscard]] uint64_t GetVRRenderScaleCPUPerformanceSessionID() const noexcept;
	/** @brief Starts a new monotonically identified session, or returns zero if IDs are exhausted. */
	[[nodiscard]] uint64_t StartVRRenderScaleCPUPerformanceTelemetry() noexcept;
	/** @brief Starts CPU telemetry at an exact caller-owned frame boundary. */
	[[nodiscard]] uint64_t StartVRRenderScaleCPUPerformanceTelemetry(uint32_t a_startFrame) noexcept;
	/** @brief Stops recording while retaining the current session ID and counters. */
	void StopVRRenderScaleCPUPerformanceTelemetry() noexcept;
	/** @brief Clears retained telemetry and its session ID without rewinding ID allocation. */
	void ResetVRRenderScaleCPUPerformanceTelemetry() noexcept;
	VRRenderScaleGPUPerformanceSnapshot GetVRRenderScaleGPUPerformanceSnapshot() const noexcept;
	[[nodiscard]] bool IsVRRenderScaleGPUPerformanceTelemetryActive() const noexcept;
	void StartVRRenderScaleGPUPerformanceTelemetry() noexcept;
	/** @brief Starts GPU telemetry at an exact caller-owned frame boundary. */
	void StartVRRenderScaleGPUPerformanceTelemetry(uint32_t a_startFrame) noexcept;
	void StopVRRenderScaleGPUPerformanceTelemetry() noexcept;
	void ResetVRRenderScaleGPUPerformanceTelemetry() noexcept;
	void RecordVRRenderScaleGPUPerformanceCounter(VRRenderScaleGPUPerformanceCounter a_counter, uint64_t a_delta = 1) const noexcept;
	void StartVRLoadPresentationProbe();
	void StopVRLoadPresentationProbe();
	void ResetVRLoadPresentationProbe();
	json BuildVRLoadPresentationProbeStatus() const;
	json BuildVRLoadPresentationProbeRecord() const;
	uint64_t BeginVRLoadPresentationProbeSubmit(
		const char* a_path,
		vr::EVREye a_eye,
		const vr::Texture_t* a_texture,
		const vr::VRTextureBounds_t* a_bounds,
		vr::EVRSubmitFlags a_flags,
		uint64_t a_compositorCycleToken,
		bool a_openVRAttempt,
		const VRRenderScalePresentationObservation* a_presentationObservation = nullptr) noexcept;
	void CompleteVRLoadPresentationProbeSubmit(uint64_t a_sequence, vr::EVRCompositorError a_result) noexcept;
	void ResetVRHMDMaskDiagnostics();
	json BuildVRHMDMaskDiagnosticsStatus();
#endif
	/** @brief Returns a stable diagnostic name for a controller state. */
	static const char* GetVRRenderScaleTransitionStateName(VRRenderScaleTransitionState a_state);
	static const char* GetVRRenderScaleMemoryPressureName(VRRenderScaleMemoryPressure a_pressure);
	static const char* GetVRRenderScaleSystemCommitAdmissionPolicyName(
		VRRenderScaleSystemCommitAdmissionPolicy a_policy);
	static const char* GetVRRenderScaleMemoryTrimReasonName(VRRenderScaleMemoryTrimReason a_reason);
	static const char* GetVRRenderScalePresentationPathName(VRRenderScalePresentationPath a_path);
#ifdef DEVBENCH_BRIDGE_ENABLED
	static const char* GetVRLoadPresentationProbeCaptureStatusName(VRLoadPresentationProbeCaptureStatus a_status);
	static const char* GetVRLoadPresentationProbeSubmitPathName(VRLoadPresentationProbeSubmitPath a_path);
#endif
	static const char* GetVRVendorRuntimeLifecyclePhaseName(VRVendorRuntimeLifecyclePhase a_phase);
	VRRenderScaleResourceKey BuildVRRenderScaleResourceKey(const VRRenderScaleProfileSnapshot& a_profile) const;
	static VRRenderScaleResourceCompatibility CompareVRRenderScaleResourceKeys(
		const VRRenderScaleResourceKey& a_current,
		const VRRenderScaleResourceKey& a_target);
	static uint64_t EstimateVRRenderScaleResourceBytes(const VRRenderScaleResourceKey& a_key);
	uint32_t GetActiveVRRenderScaleContractGeneration() const;
	uint32_t GetVRVendorEvaluationContractGeneration(
		UpscaleMethod a_upscaleMethod) const;
	bool IsVendorRuntimeReadyForActiveContract(UpscaleMethod a_upscaleMethod) const;
	void MarkVendorRuntimeResourcesDirty(UpscaleMethod a_upscaleMethod, uint32_t a_generation = 0);
	void MarkVendorRuntimeResourcesReady(UpscaleMethod a_upscaleMethod, uint32_t a_generation = 0);
	void ClearVendorRuntimeResourcesDirty(UpscaleMethod a_upscaleMethod, bool a_clearRuntimeGeneration = false);

	struct JitterCB
	{
		float2 jitter;
		float useWideKernel;
		float pad0;
	};

	struct UpscalingDataCB
	{
		float2 dispatchDim;      // Current dispatch/output dimensions (per-eye in VR, full in flat)
		float2 trueSamplingDim;  // BufferDim.xy * ResolutionScale
		float2 invTrueSamplingDim;
		float seamCenterX;
		float seamHalfWidthPx;
		float maskDepthThreshold;
		float vrSeamHardening;
		float2 sourceOffset;  // Source offset in combined stereo inputs
		float2 outputOffset;  // Output offset in per-eye intermediates
		// Full-eye [minX, maxX) bounds, never the foveated dispatch crop; full texture in flat.
		float2 sourceSamplingXBounds;
	};

	struct DynamicResolutionStretchCB
	{
		float2 inputSize;
		float2 outputSize;
		float2 sourceTextureSize;
		float2 sourceOffset;
		float2 outputOffset;
		float2 pad;
	};

	struct VRMenuLayerCompositeCB
	{
		float2 sourceScale;
		float2 sourceOffset;
	};

	struct FoveatedPeripheryCB
	{
		float2 outputDim;
		float2 invOutputDim;
		float2 invSourceDim;
		float2 sourceScale;
		float2 sourceOffset;
		float2 dispatchDim;
		float2 outputOffset;
		float2 jitter;
		float4 centerAndMask;  // xy=centerOffset, z=visualizeMask, w=showThreeZoneMask
		float4 tuning0;        // x=centerScale, y=centerFeather, z=centerHorizontalScale, w=taaOuterScale
		float4 preview;        // xy=other eye center, z=eye index, w=full-image coverage
		Matrix previewClipToOtherEye;
		float4 previewArea;  // x=area saved percent, y=validated stereo projection, z=binocular diagnostic overlay
	};

	struct FoveatedCenterBlendCB
	{
		float2 invOutputDim;
		float centerScale;
		float centerFeather;
		float2 centerOffset;
		float2 outputOffset;
		float2 dispatchDim;
		float2 sourceOffset;
		float2 invSourceDim;
		float centerHorizontalScale;
		uint32_t targetOffsetX;
		uint32_t characterSelectionMode;
		uint32_t finalLdrColorMode;  // 0=ordinary, 1=finite/alpha, 2=finite/alpha + UNORM range
		uint32_t fullImage;
		float blendFalloff;
		float4 characterMaskBounds;  // normalized min/max, includes the linear footprint
	};

	struct FoveatedSpatialCompositeCB
	{
		float2 outputDim;
		float2 invOutputDim;
		float2 invPeripherySourceDim;
		float2 peripherySourceScale;
		float2 peripherySourceOffset;
		float2 jitter;
		float2 centerRectOffset;
		float2 centerRectDim;
		float2 invCenterSourceDim;
		float2 centerOffset;
		float4 tuning;  // x=centerScale, y=centerFeather, z=centerHorizontalScale, w=blendFalloff
	};

	struct PeripheryTAACB
	{
		float2 outputDim;
		float2 invOutputDim;
		float2 inputDim;
		float2 invInputDim;
		float2 inputTextureScale;
		float2 inputTextureOffset;
		float2 dispatchDim;
		float2 outputOffset;
		float2 jitter;
		float2 centerOffset;
		float4 tuning0;      // x=centerScale, y=centerFeather, z=resetHistory, w=taaOuterScale
		float4 tuning1;      // x=historyValid, y=centerHorizontalScale, z=tileDispatch, w=tileDispatchWidth
		float4 tuning2;      // x=reactivityScale, y=instabilityScale, z=velocityScale, w=lockDecay
		float4 tuning3;      // xy=min output color-write bounds, zw=max output color-write bounds
		float4 historyRect;  // xy=full-eye offset, zw=cropped history dimensions
		float4x4 currentViewProjInverse;
		float4x4 previousViewProj;
		float4 currentCameraPosAdjust;
		float4 previousCameraPosAdjust;
		float4 blendTuning;  // x=blendFalloff
	};

	struct CameraMotionVectorsCB
	{
		float4x4 curViewProjUnjitteredInverse[2];  // index 1 unused in flat
		float4x4 prevViewProjUnjittered[2];
	};

	static_assert(sizeof(JitterCB) == 16, "JitterCB layout changed; update HLSL cbuffer.");
	static_assert(sizeof(UpscalingDataCB) == 64, "UpscalingDataCB layout changed; update HLSL cbuffer.");
	static_assert(offsetof(UpscalingDataCB, sourceSamplingXBounds) == 56,
		"UpscalingDataCB source bounds offset changed; update HLSL cbuffer.");
	static_assert(sizeof(DynamicResolutionStretchCB) == 48, "DynamicResolutionStretchCB layout changed; update HLSL cbuffer.");
	static_assert(sizeof(VRMenuLayerCompositeCB) == 16, "VRMenuLayerCompositeCB layout changed; update HLSL cbuffer.");
	static_assert(sizeof(FoveatedPeripheryCB) == 192, "FoveatedPeripheryCB layout changed; update HLSL cbuffer.");
	static_assert(offsetof(FoveatedPeripheryCB, preview) == 96, "Preview offsets must match HLSL.");
	static_assert(offsetof(FoveatedPeripheryCB, previewClipToOtherEye) == 112, "Preview projection must match HLSL.");
	static_assert(offsetof(FoveatedPeripheryCB, previewArea) == 176, "Preview area must match HLSL.");
	static_assert(sizeof(FoveatedCenterBlendCB) == 96, "FoveatedCenterBlendCB layout changed; update HLSL cbuffer.");
	static_assert(sizeof(FoveatedSpatialCompositeCB) == 96, "FoveatedSpatialCompositeCB layout changed; update HLSL cbuffer.");
	static_assert(sizeof(PeripheryTAACB) == 336, "PeripheryTAACB layout changed; update HLSL cbuffer.");
	static_assert(offsetof(FoveatedCenterBlendCB, blendFalloff) == 76, "Center blend falloff must match HLSL.");
	static_assert(offsetof(FoveatedSpatialCompositeCB, tuning) == 80, "Spatial blend tuning must match HLSL.");
	static_assert(offsetof(PeripheryTAACB, blendTuning) == 320, "Periphery blend tuning must match HLSL.");
	static_assert(offsetof(FoveatedCenterBlendCB, finalLdrColorMode) == 68, "Final-LDR mode must match HLSL.");
	static_assert(sizeof(CameraMotionVectorsCB) == 256, "CameraMotionVectorsCB layout changed; update HLSL cbuffer.");

	using FoveatedDispatchRect = UpscalingContracts::FoveatedDispatchRect;

private:
	FoveatedRegionCache foveatedRectCache;

public:
	using FoveatedEncodeRegion = UpscalingContracts::FoveatedEncodeRegion;

	ConstantBuffer* jitterCB = nullptr;
	ConstantBuffer* upscalingDataCB = nullptr;
	ConstantBuffer* cameraMotionVectorsCB = nullptr;
	ConstantBuffer* dynamicResolutionStretchCB = nullptr;
	ConstantBuffer* vrMenuLayerCompositeCB = nullptr;
	eastl::unique_ptr<ConstantBuffer> foveatedPeripheryCB;
	ConstantBuffer* foveatedCenterBlendCB = nullptr;
	ConstantBuffer* foveatedSpatialCompositeCB = nullptr;
	ConstantBuffer* peripheryTAACB = nullptr;

	// Runtime state
	bool isWindowed = false;
	bool lowRefreshRate = false;
	std::atomic_bool d3d12SwapChainActive{ false };

	// Timing and scaling
	double refreshRate = 0.0f;
	float2 resolutionScale = { 1.0f, 1.0f };
	LARGE_INTEGER qpf;
	int64_t frameLimitDeadline = 0;
	int64_t frameLimitInterval = 0;

	// FG FPS Measurement for Overlay
	bool IsFrameGenerationDx12PathActive() const;
	/** Returns whether current settings, menus and provider health permit preparing inputs. */
	bool ShouldPrepareFrameGeneration() const;
	/** Uses the prepared frame's menu decision while retaining live provider safety gates. */
	bool ShouldUseFrameGenerationThisFrame() const;
	/** Invalidates copied inputs after presentation or before replacing their resources. */
	void InvalidateFrameGenerationInputs() noexcept;
	bool IsFrameGenerationActive() const;
	bool IsUpscalingActive() const;

	// Feature interface overrides
	/** Show compact DLSS guidance and VR FOV status beneath the feature description. */
	virtual void DrawSettingsHeaderControls() override;
	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	/** Runtime compatibility reason shared by the menu and Performance presets. */
	const char* GetPresetConflictReason() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override;
	virtual bool IsPerformanceCostMeasurementEnabled() const override;
	virtual bool UsesTotalPerformanceCostMeasurement() const override { return true; }
	/** Prevents an Off comparison from violating the active NR route's required upscaler. */
	const char* GetPerformanceToggleBlockReason() const override;
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Uses the native runtime control without replacing the current tuning. */
	void SetPerformanceToggleEnabled(bool a_enabled) override;
	bool AreSettingsEnabled() const override { return true; }  // Method selection must remain available when set to None.
	virtual bool IsPerformanceCostMeasurementReady() const override;
	/** Allow upscaler teardown and render targets to settle in the None comparison. */
	virtual double GetPerformanceCostMeasurementSettleSeconds(bool a_targetEnabled) const override
	{
		return a_targetEnabled ? Feature::GetPerformanceCostMeasurementSettleSeconds(true) : 10.0;
	}
	virtual const char* GetPerformanceCostMeasurementWaitText() const override;
	virtual bool RequiresMenuCloseForPerformanceCostMeasurement(bool a_targetEnabled) const override;
	virtual bool RequiresMenuCloseForPerformanceCostMeasurementRestore(const json& a_state) const override;
	/** Resolve a captured primary/fallback pair against current DLSS capability. */
	static UpscaleMethod ResolvePerformanceCostMeasurementMethod(
		uint32_t a_primaryMethod,
		uint32_t a_fallbackMethod);
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;
	/** Draw the link preference and native-AA availability for the desired profile. */
	void DrawVRRenderScaleLinkSetting();
	/** Apply the shared menu/API link policy without bypassing transition admission. */
	bool SetRenderScaleLinkedToUpscaling(bool a_enabled);
	/** Apply a VR FOV switch change and select screen-space FOV defaults on enable. */
	bool SetFoveatedUpscalingEnabled(bool a_enabled);
	/** Draw shared NR controls, optionally limited to route and character selection. */
	/** Draws the existing NR master toggle using the shared settings transaction. */
	void DrawNeuralRenderingEnableControl();
	/** Explain the active or pending upscaling condition that prevents NR from running. */
	std::string GetNeuralRenderingUpscalingWaitMessage() const;
	void DrawNeuralRenderingSettings(UpscaleMethod a_upscaleMethod,
		const std::function<void(bool)>& a_drawColourSettings = {});
	/** Resolve the master preference only when the optional NR provider is installed. */
	[[nodiscard]] static bool IsNeuralRenderingEnabled(const Settings& a_settings) noexcept;
	/** Select the centre-only FOV profile when NR can be enabled. */
	static bool ApplyNeuralRenderingFovConstraint(Settings& a_settings) noexcept;
	/** Shared FOV toggle and NR incompatibility warning for both menu layouts. */
	void DrawPeripheryTAAControl();
	/** Persist only the Neural Rendering feature's renderer-facing configuration. */
	[[nodiscard]] json GetNeuralRenderingConfiguration() const;
	/** Apply feature configuration through the existing history transition. */
	bool ApplyNeuralRenderingConfiguration(const json& a_configuration, std::string& a_error);
	bool ResetNeuralRenderingConfiguration();
	/** Toggle through the settings transition on the menu render thread. */
	bool ToggleNeuralRendering(std::string* a_error = nullptr);
	void SetNeuralRenderingFeatureAvailable(bool a_available);
	/** Tests the active rendering device rather than other installed adapters. */
	[[nodiscard]] bool IsNeuralRenderingHardwareSupported() const noexcept;
	/** Returns the installed, supported and loaded NR enable preference. */
	[[nodiscard]] bool IsNeuralRenderingEnabled() const noexcept;
	/** Enabled pre-DLSS NR requires compatible profiles; physical Render Scale is VR-only. */
	[[nodiscard]] bool IsNeuralRenderingRenderScaleRequired() const noexcept;
	/** User-facing incompatible setting, or null when the profile supports the NR route. */
	[[nodiscard]] const char* GetNeuralRenderingUpscalingProfileBlocker(NeuralRendering::RenderingMode a_mode, UpscaleMethod a_method, uint32_t a_qualityMode, bool a_renderScaleMode) const noexcept;
	/** Rejects incompatible profile selections while the NR preference is enabled. */
	[[nodiscard]] bool IsNeuralRenderingUpscalingProfileAllowed(UpscaleMethod a_method, uint32_t a_qualityMode, bool a_renderScaleMode) const noexcept;
	/** Requires a compatible pending profile and, for pre-DLSS NR, active scaled targets. */
	[[nodiscard]] bool IsNeuralRenderingUpscalingAvailable() const noexcept;
	[[nodiscard]] bool IsNeuralRenderingUpscalingAvailable(NeuralRendering::RenderingMode a_mode) const noexcept;
	/** Flat frame-generation requests and DX12 ownership block NR; VR ignores the saved request. */
	[[nodiscard]] bool IsNeuralRenderingFrameGenerationBlocked() const noexcept;
	[[nodiscard]] bool IsNeuralRenderingRequested() const noexcept;
	[[nodiscard]] NeuralRendering::RenderingMode GetNeuralRenderingMode() const noexcept;
	[[nodiscard]] NeuralRendering::PipelineArrangement GetNeuralRenderingArrangement() const noexcept;
	bool neuralRenderingFeatureAvailable = false;
	/** Return the effective curve, neutral when disabled or outside VR. */
	float GetFoveatedBlendFalloff() const;
	/** Set the saved VR curve and invalidate affected temporal/frame state. */
	bool SetFoveatedBlendCurve(bool a_enabled, float a_falloff);
	/** Draw the shared FOV-only and FOV + TAA blend controls. */
	void DrawFoveatedBlendSettings();
	/** Applies a verified fit: manual capture retains the current percentage, headset capture starts at 100; failure retains settings. */
	bool PrepareFoveatedMaskCalibration(Settings& a_candidate, FoveatedMaskCalibration::CaptureMode a_captureMode, float a_percent, std::string& a_error) const;
	/** Checks configured shared-view coverage independently of the diagnostic overlay. */
	FoveatedMaskCalibration::CoverageCheck GetFoveatedBinocularCoverage() const { return GetFoveatedBinocularCoverage(settings); }
	FoveatedMaskCalibration::CoverageCheck GetFoveatedBinocularCoverage(const Settings& a_settings) const;
	/** Require enabled VR FOV and a loaded scene for calibration or explicit confirmation. */
	bool ValidateFoveatedMaskSetupContext(const Settings& a_settings, std::string& a_error) const;
	/** Accept a user-checked FOV-only fit; reject any available shared-view gap. */
	bool ConfirmFoveatedMaskSetup(Settings& a_candidate, std::string& a_error) const;
	void DrawFoveatedCalibration();
	std::string foveatedCalibrationMessage;
	bool foveatedCalibrationWarning = false;
	std::optional<float> pendingFoveatedMaskScaling;
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Session-only overlay for DevBench diagnostics; normal setup shows only the current eye. */
	bool foveatedMaskBinocularGapVisualization = false;
#endif
	void DrawFoveatedSetupInstructions();
	void DrawFoveatedSettings();
	virtual void SaveSettings(json& o_json) override;
	virtual void OnSettingsSaved() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	/** Disabling remains accepted when retirement fails; enabling still requires safe retirement. */
	bool HandleNeuralRenderingSettingsTransition(
		const Settings& a_previousSettings,
		const char* a_reason,
		bool* a_backendResetSucceeded = nullptr);
	/** Applies one complete NR preset; preset zero preserves custom tuning values. */
	static bool ApplyNeuralRenderingPreset(
		Settings& a_settings,
		uint32_t a_preset) noexcept;
	/** Compares the canonical key for settings that affect an NR dispatch or lane. */
	static bool HasSameNeuralRenderingSettingsKey(
		const Settings& a_left,
		const Settings& a_right) noexcept;
	virtual void DataLoaded() override;

	/**
	 * @brief Installs Direct3D-related hooks for device and factory creation.
	 *
	 * Loads FidelityFX support and patches the import address table (IAT) to redirect D3D11 device and DXGI factory creation functions to custom hook implementations.
	**/
	virtual void Load() override;
	virtual void PostPostLoad() override;
	virtual void SetupResources() override;
	virtual void SetupRenderTargetResources() override;
	virtual void Reset() override;

	UpscaleMethod GetUpscaleMethod() const;
	UpscaleMethod GetConfiguredUpscaleMethodForTransition() const;
	UpscaleMethod GetLegacyDLSSPreferredUpscaleMethodForAPI() const;
	UpscaleMethod GetRuntimeUpscaleMethod() const;
	void UpdateVRStartupMainMenuRenderState();
	bool IsVRStartupMainMenuRenderStateActive() const noexcept
	{
		return vrStartupMainMenuRenderStateActive.load(std::memory_order_acquire);
	}
	/** @brief Configured category consumers, independent of startup or temporary route suspension. */
	bool NeedsCharacterCategoryShaders() const;
	/** @return Whether a character-NR route can execute with the current runtime settings. */
	/** Whether the configured NR route consumes authored material categories. */
	bool IsCharacterNeuralRenderingRouteConfigured() const;
	bool IsCharacterNeuralRenderingRouteRequested() const;
	/** Returns the enabled actor-material category bits for G-buffer capture. */
	std::uint32_t GetCharacterNeuralRenderingCategoryMask() const noexcept;
	/** Canonical character policy for draw-time admission. */
	NeuralRendering::CharacterSettings GetCharacterNeuralRenderingSettings() const;
	/** Reuse FOV shape/offsets for whole-actor selection without enabling TAA. */
	NeuralRendering::CharacterFocusMask GetCharacterFocusMask() const;
	/** Full-eye final-output dimensions keep actor size admission independent of NR mode. */
	bool GetCharacterNeuralRenderingProjectionExtent(uint32_t& a_widthPerEye, uint32_t& a_height) const;
	uint32_t GetRuntimeQualityMode() const;
	uint32_t GetRuntimeDLSSPreset() const;
	bool GetRuntimeFSR4Enabled() const;
	/** Shared menu/DevBench admission: VR only, with no active GPU performance capture. */
	[[nodiscard]] bool CanChangeFSRSharedGuideInputs() const noexcept;
	/** Updates live and savable preferences on the UI/main thread without releasing imported resources. */
	bool SetFSRSharedGuideInputsEnabled(bool a_enabled) noexcept;
	DLSSSharpenerMode GetDLSSSharpenerMode() const;
	bool ShouldApplyDLSSSharpening() const;
	bool ShouldRouteDLSSMainPassThroughSharpener() const;
	const RuntimeResolutionPlan& GetRuntimeResolutionPlan() const;
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** @brief Returns fixed-path progress without affecting release dispatch behavior. */
	VRMainPassDispatchDiagnosticSnapshot GetVRMainPassDispatchDiagnosticSnapshot() const noexcept;
	/** @brief Returns the latest strict native-presentation proof rejection. */
	VRNativeRestorePreparationDiagnosticSnapshot GetVRNativeRestorePreparationDiagnosticSnapshot() const noexcept;
	/** @brief Records the exact DevBench-only post-submit proof outcome. */
	void RecordVRNativeRestoreCommitDiagnostic(
		VRNativeRestoreCommitDiagnosticOutcome a_outcome,
		uint32_t a_frame,
		uint64_t a_compositorCycleToken) noexcept;
#endif
	/** @return Frame that produced the cached resolution plan, or UINT32_MAX when invalidated. */
	uint32_t GetRuntimeResolutionPlanFrame() const { return runtimeResolutionStateLastRefreshFrame; }
	/** @return Current frame identity used by resolution-plan latching. */
	uint32_t GetRuntimeResolutionWorkFrame() const;
	/** @brief Resolve material mip bias from the active resolution owner or OpenComposite Unleashed. */
	float ResolveRuntimeMipBias(bool a_temporal);
	/** Validates and queues reconstruction settings on the game/UI thread; does not change resolution. */
	bool SetFSRTemporalTuningSettings(const FSRTemporalTuningPolicy::Settings& a_settings);
	// Refresh both the cached plan and restart-required state from the current VR render-scale settings.
	void RefreshRuntimeResolutionState();
	// Reuse the plan only while both work-frame and native ownership match.
	void EnsureRuntimeResolutionStateCurrent();
	void InvalidateFrameScopedUpscalingState();
	bool IsRenderScaleModeRequested() const;
	/** Return saved intent while native AA suspends physical Render Scale. */
	bool GetVRRenderScaleModePreference() const;
	bool GetVRRenderScalePreferenceForSelection(UpscaleMethod a_targetMethod) const;
	bool GetVRRenderScaleModeRequested() const;
	bool CanUseVRRenderScaleMode() const;
	bool IsVRRenderScaleModeLatched() const;
	bool IsVRRenderScaleModeActive() const;
	VRRenderScaleStatus GetVRRenderScaleModeStatus() const;
	static const char* GetVRRenderScaleModeStatusName(VRRenderScaleStatus a_status);
	bool IsVRStartupNativeFallbackRestartRequired() const noexcept
	{
		return VRVendorRelatchPolicy::IsStartupNativeFallbackActive(
			vrStartupRenderScaleNativeFallbackState.load(
				std::memory_order_acquire));
	}
	bool IsVRStartupNativeFallbackSavedIntentActive() const;
	bool CanRetryVRStartupNativeFallbackFromCSMenu(bool a_forceMemorySample = false);
	/** Explicit VR intent uses atomic admission; a_allowDefer applies only outside VR. */
	void SetVRRenderScaleModeRequested(bool a_enabled, const char* a_reason = nullptr, bool a_allowDefer = false, VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu);
	bool IsPerfModeActive() const;
	bool IsPerfModePresentationActive() const;
	bool IsPresentationUpscalingActive() const;
	bool GetPerfModeRequested() const;
	void SetPerfModeRequested(bool a_enabled, const char* a_reason = nullptr, bool a_allowDefer = false, VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu);
	UpscalingTransitionApplyResult ApplyCSMenuUpscalingTransition(
		UpscaleMethod a_targetMethod,
		bool a_renderScaleModeEnabled,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		const char* a_reason = nullptr,
		VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu,
		uint64_t a_bufferedStabilizerDoorHandoffSerial = 0,
		std::optional<bool> a_targetFSR4RuntimeEnable = std::nullopt,
		VRVendorRelatchPolicy::StartupNativeFallbackControl a_startupFallbackControl =
			VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
		bool a_directMenuEdit = false);
	void SetVRUpscalingTransitionProfile(bool a_renderScaleModeEnabled, uint32_t a_qualityMode, uint32_t a_dlssPreset, const char* a_reason = nullptr, VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu);
	uint32_t GetVRUpscalingApplyBlockReasonsForAPI() const;
	/** @return The admitted LoadingMenu serial when an atomic Stabilizer profile may be staged; otherwise zero. */
	uint64_t CanBufferVRFpsStabilizerAPITransitionProfile(uint32_t a_blockReasons);
	bool ConsumeVRFpsStabilizerAPITransitionProfileAdmission(uint64_t a_loadingSerial);
	void ClearVRFpsStabilizerAPITransitionProfileAdmission(uint64_t a_expectedLoadingSerial);
	void ClearAllVRFpsStabilizerAPITransitionProfileAdmissions();
	/** @return True when an atomic VRAPI profile is a valid stabilizer destination transition. */
	bool IsVRFpsStabilizerAPITransitionProfileAllowed(UpscaleMethod a_targetMethod, bool a_renderScaleModeEnabled, uint32_t a_qualityMode, uint32_t a_dlssPreset, uint64_t a_bufferedStabilizerDoorHandoffSerial) const;
	/** @return True only when settings and the physical contract already match the complete atomic target. */
	bool IsVRUpscalingTransitionProfileNoOp(UpscaleMethod a_targetMethod, bool a_renderScaleModeEnabled, uint32_t a_qualityMode, uint32_t a_dlssPreset) const;
	void RequestPerfModeRenderTargetRecreate(
		const char* a_reason = nullptr,
		VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu,
		const PerfModeState::BootSnapshot* a_recoverySnapshot = nullptr,
		uint32_t a_minDelayFrames = 0,
		bool a_providerNeutralNativeRecovery = false);
	bool ApplyPendingPerfModeRenderTargetRecreate(const char* a_caller = nullptr);
	/** Per-draw admission only; queued mutation and unfinished drain cleanup remain authoritative. */
	[[nodiscard]] bool HasPendingPerfModeRenderTargetWork() const noexcept
	{
		return pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		       vrRenderScaleRelatchDrainEpoch.load(std::memory_order_acquire) != 0;
	}
	/** Service settings relatches only after the complete native stereo submit has returned. */
	void ServiceVRRenderScaleRelatchAtFrameBoundary();
	void RecordTrueHMDRenderTargetSize(uint32_t a_eyeWidth, uint32_t a_eyeHeight);
	bool TryGetPerfModeOpenVRRenderTargetSize(uint32_t& a_width, uint32_t& a_height, bool a_allowCreate = false);
	bool ConsumePerfModeBootLatchCreate();
	bool AdjustVRRenderScaleRenderTargetProperties(RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties) const;
	bool UseActiveFoveatedPeripheryTAAProfile() const;
	bool IsActiveUpscalingFoveatedProfileAvailable() const;
	/** Tests FOV execution readiness using the effective runtime upscaler. */
	bool IsNeuralRenderingFovConfigurationAvailable() const;
	/** Tests a mask against a supplied upscaler; UI passes the configured method. */
	bool IsNeuralRenderingFovConfigurationAvailable(UpscaleMethod a_upscaleMethod) const;
	enum class FoveatedUpscalingMode : uint8_t
	{
		Disabled,
		CenterOnly,
		PeripheralTAA
	};
	struct ActiveUpscalingFoveatedProfile
	{
		bool available = false;
		FoveatedUpscalingMode mode = FoveatedUpscalingMode::Disabled;
		bool usesPeripheryTAAOuterMask = false;
		// Actual DLSS/FSR foveated center dispatch scale.
		float vendorCenterScale = 1.0f;
		// Shared HMD-visible/protected boundary used by VR foveation consumers.
		float sharedVisibleScale = 1.0f;
		float sharedVisibleFeather = FoveatedCommon::kCenterFeather;
		float centerHorizontalScale = 1.0f;
		std::array<float2, 2> centerOffsets{};
	};
	static const char* GetFoveatedUpscalingModeName(FoveatedUpscalingMode a_mode);
	ActiveUpscalingFoveatedProfile GetActiveUpscalingFoveatedProfile() const;
	/** Reports whether loaded VR upscaling provides a shared mask below full coverage. */
	bool IsSharedFoveatedMaskActive() const;
	float GetActiveFoveatedSharedVisibleScale() const;
	float GetActiveFoveatedCenterHorizontalScale() const;
	std::array<float2, 2> GetActiveResolvedFoveatedMaskCenterOffsets() const;

	bool CheckResources(UpscaleMethod a_upscalemethod);
	bool EnsureResourcesCurrent(UpscaleMethod a_upscalemethod);
	void CreateUpscalingTextureResources(UpscaleMethod a_upscalemethod);
	void DestroyUpscalingTextureResources(UpscaleMethod a_upscalemethod);

	Util::LazyShader<ID3D11ComputeShader> encodeTexturesCS[5];          // One for each UpscaleMethod
	Util::LazyShader<ID3D11ComputeShader> encodeTexturesCSDepthOutput;  // FSR: converts game depth to typed R32_FLOAT for FidelityFX
	ID3D11ComputeShader* GetEncodeTexturesCS();

	Util::LazyShader<ID3D11PixelShader> depthRefractionUpscalePS;
	ID3D11PixelShader* GetDepthRefractionUpscalePS();

	Util::LazyShader<ID3D11PixelShader> underwaterMaskUpscalePS;
	Util::LazyShader<ID3D11PixelShader> underwaterMaskUpscaleDynamicDepthNoStencilPS;
	Util::LazyShader<ID3D11PixelShader> underwaterMaskUpscaleRawDepthNoStencilPS;
	enum class UnderwaterMaskUpscaleVariant : uint8_t
	{
		Default,
		DynamicDepthNoStencil,
		RawDepthNoStencil
	};
	ID3D11PixelShader* GetUnderwaterMaskUpscalePS(UnderwaterMaskUpscaleVariant a_variant = UnderwaterMaskUpscaleVariant::Default);

	Util::LazyShader<ID3D11PixelShader> cameraMotionVectorsPS;
	ID3D11PixelShader* GetCameraMotionVectorsPS();

	/**
	 * @brief Writes camera-derived motion vectors into kMOTION_VECTOR from depth and the
	 *        unjittered view-proj delta. Valid only when nothing but the camera moves
	 *        (the main menu, where no geometry pass writes motion vectors).
	 *        Sets menuCameraMVsValid on success.
	 */
	void FillMenuCameraMotionVectors();
	void PrepareMenuCameraMotionVectors();

	Util::LazyShader<ID3D11VertexShader> upscaleVS;
	ID3D11VertexShader* GetUpscaleVS();

	Util::LazyShader<ID3D11ComputeShader> foveatedPeripheryCS;
	ID3D11ComputeShader* GetFoveatedPeripheryCS();

	Util::LazyShader<ID3D11ComputeShader> foveatedCenterBlendCS;
	Util::LazyShader<ID3D11ComputeShader> foveatedCenterBlendUnormCS;
	/** Selects the output's typed shader; protected save frames only use an already cached variant. */
	ID3D11ComputeShader* GetFoveatedCenterBlendCS(DXGI_FORMAT outputFormat);

	Util::LazyShader<ID3D11ComputeShader> foveatedSpatialCompositeCS;
	ID3D11ComputeShader* GetFoveatedSpatialCompositeCS();

	Util::LazyShader<ID3D11ComputeShader> peripheryTAACS;
	ID3D11ComputeShader* GetPeripheryTAACS();

	Util::LazyShader<ID3D11ComputeShader> submitStageStretchCS;
	ID3D11ComputeShader* GetSubmitStageStretchCS();

	Util::LazyShader<ID3D11PixelShader> vrDesktopMirrorBlitPS;
	ID3D11PixelShader* GetVRDesktopMirrorBlitPS();
	winrt::com_ptr<ID3D11RenderTargetView> vrDesktopMirrorBlitRTV;
	ID3D11Texture2D* vrDesktopMirrorBlitTarget = nullptr;

	/** Notify from the source watcher; frame-boundary service owns invalidation. */
	void NotifyVRMenuShaderSourceChanged() { vrMenuShaders.SourceChanged(); }
	ID3D11PixelShader* GetVRMenuLayerCompositePS() noexcept;

	winrt::com_ptr<ID3D11DepthStencilState> upscaleDepthStencilState;
	winrt::com_ptr<ID3D11DepthStencilState> vrMenuCaptureDepthDisabledState;
	winrt::com_ptr<ID3D11BlendState> upscaleBlendState;
	winrt::com_ptr<ID3D11BlendState> vrMenuCompositeBlendState;
	winrt::com_ptr<ID3D11BlendState> vrMenuLayerCaptureBlendState;
	winrt::com_ptr<ID3D11RasterizerState> upscaleRasterizerState;

	// Shared VR HMD mask clearing
	Util::LazyShader<ID3D11ComputeShader> vrClearHMDMaskCS;
	winrt::com_ptr<ID3D11Buffer> vrClearHMDMaskCB;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic<uint64_t> vrHMDMaskInputDispatches{ 0 };
	std::atomic<uint64_t> vrHMDMaskFinalDispatches{ 0 };
	std::atomic<uint64_t> vrHMDMaskRejectedDispatches{ 0 };
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	mutable std::array<
		std::atomic<uint64_t>,
		static_cast<std::size_t>(VRRenderScaleGPUPerformanceCounter::Count)>
		vrRenderScaleGPUPerformanceCounters{};
	std::atomic_bool vrRenderScaleGPUPerformanceTelemetryActive{ false };
	void ServiceVRLoadPresentationProbeReadbacks() noexcept;
	void PublishVRLoadPresentationProbeRecord(const VRLoadPresentationProbeRecord& a_record) noexcept;
#endif

	// Shared VR Per-Eye Intermediate Buffers
	// Owned here so both Streamline (DLSS) and FidelityFX (FSR) can use them.
	/// Borrowed only for synchronous dispatch after per-eye preparation. Packets retain their own COM references.
	struct VendorEye
	{
		Texture2D* colorIn;
		Texture2D* colorOut;
		Texture2D* depth;
		Texture2D* linearDepth;
		Texture2D* motionVectors;
		Texture2D* reactiveMask;
		Texture2D* transparencyMask;
	};
	[[nodiscard]] VendorEye BorrowVendorEye(uint32_t eye) const noexcept
	{
		if (eye >= 2)
			return {};
		return { vrIntermediateColorIn[eye].get(), vrIntermediateColorOut[eye].get(), vrIntermediateDepth[eye].get(),
			vrIntermediateLinearDepth[eye].get(), vrIntermediateMotionVectors[eye].get(),
			vrIntermediateReactiveMask[eye].get(), vrIntermediateTransparencyMask[eye].get() };
	}
	/// Publish the pair only when both current-eye stretches succeed.
	bool PresentVendorFallback(ID3D11Resource* output, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight);
	/// The sharpener owns its left eye until both DLSS evaluations finish.
	void CommitDirectVendorPair(ID3D11DeviceContext* context, ID3D11Resource* output, ID3D11UnorderedAccessView* outputUAV,
		ID3D11ShaderResourceView* depth, bool sharpener, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight);

private:
	eastl::unique_ptr<Texture2D> vrIntermediateColorIn[2];           // per-eye render resolution
	eastl::unique_ptr<Texture2D> vrIntermediateColorOut[2];          // per-eye output resolution
	eastl::unique_ptr<Texture2D> vrIntermediateDepth[2];             // per-eye render resolution, numeric raw R32_FLOAT depth
	eastl::unique_ptr<Texture2D> vrIntermediateLinearDepth[2];       // per-eye render resolution (R32_FLOAT, FSR input)
	eastl::unique_ptr<Texture2D> vrIntermediateMotionVectors[2];     // per-eye render resolution
	eastl::unique_ptr<Texture2D> vrIntermediateReactiveMask[2];      // per-eye render resolution
	eastl::unique_ptr<Texture2D> vrIntermediateTransparencyMask[2];  // per-eye render resolution

	eastl::unique_ptr<Texture2D> submitStageDLSSSharpenerTexture[2];  // per-eye output resolution
	mutable std::recursive_mutex vrRenderScaleStereoPresentationPacketMutex;
	std::atomic<uint64_t> vrRenderScaleStereoResourceRevision{ 1 };
	mutable std::shared_ptr<const VRRenderScaleStereoResourceLifetime>
		vrRenderScaleStereoResourceLifetime;
	mutable VRRenderScaleStereoPresentationPacket
		vrRenderScaleStereoPresentationPacket;

public:
#ifdef DEVBENCH_BRIDGE_ENABLED
	mutable std::atomic_bool vrRenderScaleCPUPerformanceTelemetryActive{ false };
	std::atomic<uint64_t> vrRenderScaleCPUPerformanceSessionID{ 0 };
	std::atomic<uint64_t> nextVRRenderScaleCPUPerformanceSessionID{ 1 };
	mutable std::array<
		std::atomic<uint64_t>,
		static_cast<std::size_t>(
			VRRenderScaleCPUPerformanceCounter::Count)>
		vrRenderScaleCPUPerformanceCounters{};
	void RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter a_counter,
		uint64_t a_delta = 1) const noexcept;
	void RecordVRRenderScaleCPUPerformanceMaximum(
		VRRenderScaleCPUPerformanceCounter a_counter,
		uint64_t a_value) const noexcept;
#endif
	static constexpr size_t kVRRetiredIntermediateTextureMaxSets = 4u;
	struct RetiredVRIntermediateTextures
	{
		uint32_t retireFrame = 0;
		uint64_t transitionEpoch = 0;
		uint64_t retirementSerial = 0;
		uint32_t contractGeneration = 0;
		eastl::unique_ptr<Texture2D> colorIn[2];
		eastl::unique_ptr<Texture2D> colorOut[2];
		eastl::unique_ptr<Texture2D> depth[2];
		eastl::unique_ptr<Texture2D> linearDepth[2];
		eastl::unique_ptr<Texture2D> motionVectors[2];
		eastl::unique_ptr<Texture2D> reactiveMask[2];
		eastl::unique_ptr<Texture2D> transparencyMask[2];
		eastl::unique_ptr<Texture2D> submitStageDLSSSharpener[2];
	};

private:
	// Retired submit-stage intermediates stay alive briefly so in-flight GPU work can drain.
	eastl::fixed_vector<RetiredVRIntermediateTextures, kVRRetiredIntermediateTextureMaxSets, false> retiredVRIntermediateTextures;
	/// Render-thread admission must succeed before moving any live texture.
	[[nodiscard]] bool PrepareVRIntermediateRetirement(RetiredVRIntermediateTextures& retired);
	void EnqueueVRIntermediateRetirement(RetiredVRIntermediateTextures&& retired);
	[[nodiscard]] bool CanAdmitVRIntermediateRetirement(uint64_t a_epoch);
	void UpdateVRIntermediateRetirementSnapshot(bool a_capacityBlocked = false);
	[[nodiscard]] bool DestroyVRIntermediateTextures(bool a_clearRapidTransitionGuard = true);
	uint32_t deferredVRIntermediateTextureCleanupFrame = 0;
	winrt::com_ptr<ID3D11Query> vrIntermediateTextureCleanupFence;
	// A pending fence owns only the tail-eligible prefix captured at End().
	uint64_t vrIntermediateTextureCleanupFenceBatchMaxSerial = 0;
	std::atomic<uint64_t> vrRenderScaleCleanupFailureSerial{ 0 };
	void RecordVRRenderScaleCleanupFailure() noexcept;
	std::atomic<uint64_t> vrIntermediateRetirementNextSerial{ 1 };
	std::atomic<uint64_t> vrIntermediateRetirementLastIssuedSerial{ 0 };
	std::atomic<uint64_t> vrIntermediateRetirementCompletedSerial{ 0 };
	std::atomic_bool vrIntermediateRetirementCapacityLogged{ false };
	struct RetiredVREngineTargetGeneration
	{
		uint64_t oldestEpoch = 0;
		uint64_t newestEpoch = 0;
		uint32_t generationCount = 0;
		std::vector<winrt::com_ptr<IUnknown>> resources;
	};
	std::optional<RetiredVREngineTargetGeneration> retiredVREngineTargetGeneration;

	// Reclaimed resources whose contents DXGI discarded remain poisoned until a
	// later native checkpoint proves their identities left every live table slot.
	std::array<winrt::com_ptr<IUnknown>,
		kVRRenderScaleCommonTargetOfferCapacity>
		vrRenderScalePoisonedOfferedResources{};
	uint32_t vrRenderScalePoisonedOfferedResourceCount = 0;

	winrt::com_ptr<ID3D11Query> vrEngineTargetRetirementFence;
	uint32_t vrEngineTargetRetirementFenceFailures = 0;
	std::atomic_bool vrEngineTargetRetirementCapacityLogged{ false };

public:
	struct VREngineTargetSlotProvenance
	{
		void* address = nullptr;
		void* pointer = nullptr;
	};

private:
	std::vector<VREngineTargetSlotProvenance> vrEngineTargetOwnedOutputProvenance;
	void* vrEngineTargetProvenanceRenderer = nullptr;
	ID3D11Device* vrEngineTargetProvenanceDevice = nullptr;

	uint32_t vrRenderScaleMemoryLastSampleFrame = 0;
	std::atomic_bool vrRenderScaleMemorySnapshotValid{ false };
	winrt::com_ptr<ID3D11Query> vrRenderScaleMemoryTrimFence;
	// Publishes the thread-affine trim payload to polling call sites.
	std::atomic_bool vrRenderScaleMemoryTrimPending{ false };
	uint64_t vrRenderScaleMemoryTrimOwnerEpoch = 0;
	VRRenderScaleMemoryTrimReason vrRenderScaleMemoryTrimPendingReason = VRRenderScaleMemoryTrimReason::None;
	uint32_t vrRenderScaleMemoryTrimRequestedFrame = 0;
	uint32_t vrRenderScaleMemoryTrimFenceFailures = 0;

	uint32_t vrIntermediateTextureGeneration = 0;

public:
	// Helper to create/resize per-eye buffers matching source formats
	bool CreateVRIntermediateTextures(uint32_t inWidth, uint32_t inHeight, uint32_t outWidth, uint32_t outHeight,
		ID3D11Resource* colorSrc, ID3D11Resource* mvecSrc, ID3D11Resource* reactiveSrc, ID3D11Resource* transparencySrc, uint32_t contractGeneration = 0,
		const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions = nullptr);
	void EnsureVRIntermediateTextures(uint32_t inWidth, uint32_t inHeight, uint32_t outWidth, uint32_t outHeight,
		ID3D11Resource* colorSrc, ID3D11Resource* mvecSrc, ID3D11Resource* reactiveSrc, ID3D11Resource* transparencySrc, uint32_t contractGeneration = 0,
		const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions = nullptr);
	bool EnsureVRPresentationTextures(uint32_t inWidth, uint32_t inHeight, uint32_t outWidth, uint32_t outHeight,
		ID3D11Resource* colorSrc, bool allowResourceCreation = true, DXGI_FORMAT colorFormat = DXGI_FORMAT_R8G8B8A8_UNORM);
	struct VRExistingVendorProviderSnapshot
	{
		bool valid = false;
		bool renderScaleActive = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		uint32_t contractGeneration = 0;
		VRRenderScaleResourceKey resources{};
	};

	// Helper: Create a Texture2D matching source format at a given size
	static eastl::unique_ptr<Texture2D> CreateTextureFromSource(ID3D11Resource* src, uint32_t width, uint32_t height,
		bool copyBindFlags = false, bool createSRV = false, bool createUAV = false, const char* name = nullptr, bool createRTV = false, bool shareWithRuntime = false, DXGI_FORMAT formatOverride = DXGI_FORMAT_UNKNOWN,
		const UpscalingTextures::TextureSourceDescription* sourceDescription = nullptr);

	// Shared Pipeline Steps
	/** Prepares color and optional guides after encoding; DLSS depth is already encoded. */
	bool PreparePerEyeInputs(ID3D11Resource* colorSrc, ID3D11Resource* depthSrc, ID3D11Resource* mvecSrc,
		ID3D11Resource* reactiveSrc, ID3D11Resource* transparencySrc, bool copyAuxiliaryInputs = true, bool copyDepthInput = true,
		const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions = nullptr);
	bool AreVRPerEyeUpscalingResourcesReady(bool requireDepth, bool requireLinearDepth) const;
	/** Rejects any guide retained by an unsafe optional-provider ownership domain. */
	bool HasQuarantinedVRGuideInputs() const;
	bool AreVRIntermediateTexturesCompatibleForFSR(uint32_t a_displayEyeWidth, uint32_t a_displayEyeHeight) const;
	bool AreActiveVRIntermediateTexturesCompatible(
		UpscaleMethod a_upscaleMethod,
		uint32_t a_inputWidth,
		uint32_t a_inputHeight,
		uint32_t a_outputWidth,
		uint32_t a_outputHeight,
		ID3D11Resource* a_colorSource,
		ID3D11Resource* a_motionVectorSource,
		ID3D11Resource* a_reactiveSource,
		ID3D11Resource* a_transparencySource,
		uint32_t a_contractGeneration,
		const UpscalingTextures::VRInputSourceDescriptions* a_sourceDescriptions = nullptr) const;
	bool AreExistingVRSubmitVendorResourcesCompatible(
		UpscaleMethod a_upscaleMethod,
		const VRExistingVendorProviderSnapshot& a_provider,
		uint32_t a_inputWidth,
		uint32_t a_inputHeight,
		uint32_t a_outputWidth,
		uint32_t a_outputHeight,
		ID3D11Resource* a_colorSource,
		ID3D11Resource* a_motionVectorSource,
		ID3D11Resource* a_reactiveSource,
		ID3D11Resource* a_transparencySource,
		uint32_t a_contractGeneration) const;
	/// Return true only after both validated eye copies have been queued.
	[[nodiscard]] bool FinalizePerEyeOutputs(ID3D11Resource* colorDst, uint32_t eyeWidthIn, uint32_t eyeHeightIn,
		uint32_t eyeWidthOut, uint32_t eyeHeightOut, const UpscalingTextures::TextureSourceDescription* destination = nullptr);
	/// Publish a completed eye pair to the existing desktop mirror consumer.
	bool UpdateVRSubmitDesktopMirror(uint32_t eyeIndex, uint32_t currentFrame, uint64_t compositorCycleToken,
		ID3D11Texture2D* sourceTexture, const D3D11_TEXTURE2D_DESC& sourceDesc, uint32_t eyeWidthOut, uint32_t eyeHeightOut);
	bool BlitVRRenderScaleDesktopMirror(ID3D11Texture2D* a_targetTexture, const D3D11_TEXTURE2D_DESC& a_targetDesc,
		uint32_t a_eyeWidth, uint32_t a_eyeHeight, Texture2D* const* a_eyeSources = nullptr,
		bool a_compositeCommittedMenuLayer = false);
	void PresentVRMenuDesktopMirror(IDXGISwapChain* a_swapChain);
	bool EnsureSubmitStageDLSSSharpenerTexture(uint32_t eyeIndex, const Texture2D& colorOutput);
	bool ApplySubmitStageDLSSSharpening(uint32_t eyeIndex, const Texture2D& sharpenInput,
		ID3D11ShaderResourceView* motionVectors, const MotionSharpening::Region& motionRegion);

	void ConfigureTAA();
	void ConfigureUpscaling(RE::BSGraphics::State* a_state);
	bool ApplyLockedFullResolutionDynamicResolutionState(RE::BSGraphics::State* a_state);
	bool ApplyDynamicResolutionState(RE::BSGraphics::State* a_state);
	void PrepareFullResolutionPostProcessing(RE::BSGraphics::State* a_state = nullptr, bool a_resetProjection = false);
	/** @brief Reports idle-fence deferral separately from retirement capacity or partial teardown. */
	VRVendorResourceResetResult ResetVRSubmitStageState(bool a_destroyDLSSResources = true, bool a_destroySharedResources = true, bool a_preserveVRIntermediateTextures = false, bool* a_readinessDeferredBeforeRelease = nullptr, uint64_t a_relatchDrainEpoch = 0);
	void RequestVRSubmitStageHistoryReset();
	bool IsSubmitStageUpscalingActive() const;
	bool IsSubmitStageDeviceLost() const;
	bool IsPerfModeRenderTargetRecreateInProgress() const;
	void RecordVRDLSSFullEyeEvaluation(uint32_t a_eyeIndex, bool a_success);
	VRInSceneOverlaySubmitPolicy::SuppressionReason GetVRInSceneOverlaySubmitSuppressionReasons() const;
	bool ShouldSuppressVRInSceneOverlaySubmit() const;
	bool IsVRProtectedFullSizeSubmitTexture(const vr::Texture_t* a_texture) const;
	enum class VRRenderScaleOriginalSubmitDisposition : uint8_t
	{
		Allow,
		Suppress,
		NativeRestoreContinuity,
		NativeRestoreInvalid
	};
	struct VRRenderScaleOriginalSubmitDecision
	{
		VRRenderScaleOriginalSubmitDisposition disposition =
			VRRenderScaleOriginalSubmitDisposition::Allow;
		uint64_t nativeRestoreGuardEpoch = 0;

		bool IsNativeRestoreGuarded() const noexcept
		{
			return disposition ==
			           VRRenderScaleOriginalSubmitDisposition::
			               NativeRestoreContinuity ||
			       disposition ==
			           VRRenderScaleOriginalSubmitDisposition::
			               NativeRestoreInvalid;
		}
		bool IsNativeRestoreContinuity() const noexcept
		{
			return disposition ==
			       VRRenderScaleOriginalSubmitDisposition::
			           NativeRestoreContinuity;
		}
		bool ShouldSuppress() const noexcept
		{
			return disposition ==
			           VRRenderScaleOriginalSubmitDisposition::Suppress ||
			       disposition ==
			           VRRenderScaleOriginalSubmitDisposition::
			               NativeRestoreInvalid;
		}
	};
	VRRenderScaleOriginalSubmitDecision
	ClassifyVRRenderScaleOriginalSubmitFallback(
		vr::EVREye a_eye,
		const vr::Texture_t* a_texture,
		const vr::VRTextureBounds_t* a_bounds) const;
	[[nodiscard]] VRRenderScaleStereoPresentationPacket
	CaptureVRRenderScaleStereoPresentationPacket(
		uint64_t a_compositorCycleToken) const;
	/** @brief Prove that a submit candidate and packet own the stable both-eye generation. */
	[[nodiscard]] bool IsVRRenderScaleStablePresentationPacketCurrent(
		const VRRenderScaleStereoPresentationPacket& a_packet,
		vr::EVREye a_eye,
		const vr::Texture_t* a_texture,
		const vr::VRTextureBounds_t* a_bounds) const;

	struct VRPostLoadCompositorKeepaliveSubmission
	{
		vr::Texture_t texture{};
		vr::VRTextureBounds_t bounds{ 0.0f, 0.0f, 1.0f, 1.0f };
		winrt::com_ptr<ID3D11Texture2D> lifetime;
		winrt::com_ptr<ID3D11UnorderedAccessView> clearedUAV;
		uint64_t token = 0;
		bool quarantine = false;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return token != 0 && texture.handle && lifetime;
		}
	};

	struct VRNativeRestoreCompositorKeepaliveSubmission
	{
		vr::Texture_t texture{};
		vr::VRTextureBounds_t bounds{ 0.0f, 0.0f, 1.0f, 1.0f };
		winrt::com_ptr<ID3D11Texture2D> lifetime;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return texture.handle && lifetime;
		}
	};

	enum class VRPostLoadCompositorKeepaliveDisposition : uint8_t
	{
		NotApplicable,
		Accepted,
		AlreadySatisfied,
		Retry,
		RejectedCanFallback,
		RejectedPeerSatisfied,
		Aborted
	};

	bool IsVRInitialLoadPresentationProtectionActive() const noexcept;
	/** Stabilizer may replace the startup default or its own buffered door request. */
	[[nodiscard]] bool CanCorrectVRStabilizerTarget(const VRRenderScaleDesiredProfile& a_request, VRUpscalingTransitionOrigin a_origin) const;
	/** Match the saved request or its authorized destination replacement. */
	[[nodiscard]] bool IsVRStartupRenderScaleRequest(uint64_t a_epoch) const noexcept;
	/** Admit only the first load's confirmed target during the persistence grace. */
	[[nodiscard]] bool CanActivateVRRenderScaleDuringStartupGrace(uint64_t a_transitionEpoch = 0) const;
	/** Read the current post-load cover message without changing recovery state. */
	[[nodiscard]] VRLoadingStatusPolicy::Snapshot GetVRLoadingStatus() const;
	uint64_t BeginVRPostLoadCompositorSubmitScope(uint64_t a_compositorCycleToken);
	void EndVRPostLoadCompositorSubmitScope(uint64_t a_scopeEpoch);
	void NotifyVRPostLoadCompositorCycleStarted(
		uint64_t a_compositorCycleToken,
		bool a_poseBoundaryAccepted);
	bool IsVRPostLoadCompositorHoldActive() const noexcept;
	bool ShouldQuarantineVRPostLoadCompositorCycle(
		uint64_t a_compositorCycleToken) const noexcept;
	bool ShouldSuppressVRPostLoadCompositorSubmit(
		vr::EVREye a_eye,
		const vr::Texture_t* a_texture,
		const vr::VRTextureBounds_t* a_bounds,
		const VRRenderScalePresentationObservation* a_presentationObservation,
		uint64_t a_compositorCycleToken,
		uint64_t& a_releaseToken,
		VRPostLoadCompositorKeepaliveSubmission& a_keepaliveSubmission);
	VRPostLoadCompositorKeepaliveDisposition CompleteVRPostLoadCompositorSubmit(
		vr::EVREye a_eye,
		vr::EVRCompositorError a_result,
		uint64_t a_releaseToken,
		uint64_t a_keepaliveToken,
		uint64_t a_compositorCycleToken,
		uint64_t a_initialLoadProtectionEpochAtSubmitEntry);
	/** Upscales one observed eye; peer work requires an exact outer producer proof. */
	bool SubmitVRUpscaledFrame(vr::EVREye a_eye, uint64_t a_compositorCycleToken, const VRSubmitInputFreshnessPolicy::SubmitBoundaryIdentity& a_submitBoundaryIdentity, bool a_vendorResumeCooldownAtCycleStart, const vr::Texture_t* a_inputTexture, const vr::VRTextureBounds_t* a_inputBounds,
		vr::Texture_t& a_outputTexture, vr::VRTextureBounds_t& a_outputBounds, VRRenderScalePresentationObservation& a_presentationObservation);
	bool PrepareVRNativeRestorePresentationObservation(
		vr::EVREye a_eye,
		uint64_t a_compositorCycleToken,
		const vr::Texture_t* a_inputTexture,
		const vr::VRTextureBounds_t* a_inputBounds,
		VRRenderScalePresentationObservation& a_presentationObservation) const;
	bool PrepareVRNativeRestoreCompositorKeepalive(
		uint64_t a_expectedGuardEpoch,
		uint64_t a_compositorCycleToken,
		const vr::Texture_t* a_candidateTexture,
		const vr::VRTextureBounds_t* a_candidateBounds,
		VRNativeRestoreCompositorKeepaliveSubmission& a_submission);
	bool IsVRNativeRestorePresentationGuardActive() const;
	uint64_t GetVRNativeRestorePresentationGuardActiveEpoch() const;
	void RecordVRNativeRestorePresentationRejection(
		uint64_t a_compositorCycleToken,
		uint64_t a_expectedGuardEpoch,
		const char* a_reason);
	void ServiceVRNativeRestorePresentationRecovery(
		uint64_t a_compositorCycleToken);
	void ClearVRNativeRestorePresentationWatchdog();
	void InvalidateVRRenderScaleStereoPresentationPacket(
		bool a_releaseResources = false);
	[[nodiscard]] bool IsVRRenderScaleStereoPresentationPacketCurrentLocked(
		const VRRenderScaleStereoPresentationPacket& a_packet,
		const VRRenderScaleHotPresentationContract& a_current) const;
	bool RecordVRNativeRestorePresentationObservationIfUnprotected(
		const VRRenderScalePresentationObservation& a_observation,
		const VRRenderScaleStereoPresentationPacket* a_packet = nullptr);
	void RecordVRRenderScalePresentationObservation(
		const VRRenderScalePresentationObservation& a_observation,
		bool a_compositorHoldLockOwned = false,
		const VRRenderScaleStereoPresentationPacket* a_packet = nullptr);
	static bool ShouldTraceVRMenuBridgeDirectDrawCandidate(UINT a_indexCount, UINT a_instanceCount,
		UINT a_startIndexLocation, INT a_baseVertexLocation, UINT a_startInstanceLocation,
		const char** a_decisionReason = nullptr);
	static bool ShouldTraceVRMenuBridgeDrawOperation(const char** a_decisionReason = nullptr);
	/** Capture the native VR UI pointer without suppressing its scene draw. */
	static bool TryCaptureVRMenuPointerDraw(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_instanceCount,
		UINT a_startIndexLocation, INT a_baseVertexLocation, UINT a_startInstanceLocation, bool a_instanced);
	static bool TraceVRMenuBridgeDrawOperation(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_instanceCount,
		UINT a_startIndexLocation, INT a_baseVertexLocation, UINT a_startInstanceLocation, uint32_t a_callerRva,
		const char** a_decisionReason = nullptr);
	static bool BeginVRMenuAccumulatorTrace(void* a_accumulator, uint32_t a_firstPass, uint32_t a_lastPass,
		uint32_t a_renderFlags, int a_groupIndex);
	static void EndVRMenuAccumulatorTrace(void* a_accumulator, uint32_t a_firstPass, uint32_t a_lastPass,
		uint32_t a_renderFlags, int a_groupIndex);
#ifdef DEVBENCH_BRIDGE_ENABLED
	static void TraceVRMenuPresentationOpenVRSubmit(const char* a_path, vr::EVREye a_eye,
		const vr::Texture_t* a_texture, const vr::VRTextureBounds_t* a_bounds, vr::EVRSubmitFlags a_flags,
		vr::EVRCompositorError a_result) noexcept;
	static void InstallVRMenuPresentationTraceD3DHooks(ID3D11DeviceContext* a_context);
#endif
	/** Install only indexed scene submission hooks, without enabling developer tracing. */
	static bool InstallAcceptedDrawD3DHooks(ID3D11DeviceContext* a_context);
	static void DisableVRMenuPresentationTraceDiagnostics() noexcept;
	bool IsVRMenuParallelBridgeDrawInProgress() const noexcept;
	enum class DynamicResolutionUpsampleStage : uint8_t
	{
		Render,
		Dispatch
	};
	bool TryReplaceVanillaDynamicResolutionUpsample(const char* a_passName, DynamicResolutionUpsampleStage a_stage);
	void Upscale();
	using VRVendorWorkGateSource = VRVendorRelatchPolicy::WorkGateSource;
	struct VRVendorWorkGateSnapshot
	{
		uint64_t state = 0;
		uint32_t stateEpoch = 0;
		uint32_t activeMask = 0;
		uint32_t effectiveLifecycleMask = 0;
		uint32_t gameEntryOwnerMask = 0;
		bool processStartup = false;
		bool mainMenu = false;
		bool loadingMenu = false;
		bool preLoadGame = false;
		bool gameLoadNotification = false;
		bool active = false;
		bool lifecycleGateRelevant = false;
		bool lifecycleMutationDeferred = false;
		bool existingVendorDispatchReady = false;
		bool postLoadResetPending = false;
		bool relatchQueued = false;
		bool relatchInProgress = false;
		bool relatchFramePending = false;
		bool relatchPostLoadSettle = false;
		bool mainMenuActive = false;
		bool loadingPresentationActive = false;
		bool raceSexPresentationActive = false;
		bool saveLoadProtectionActive = false;
		bool ordinarySavePresentationReady = false;
		bool ordinarySavePersistenceBlocked = false;
		uint64_t ordinarySaveToken = 0;
		VROrdinarySaveRecovery::Proof ordinarySaveProof;
		bool completedWorldFrame = false;
		bool recoveryPending = false;
		bool relatchPending = false;
		bool profileTransitionPending = false;
		bool gameEntryReleaseReady = false;
		uint64_t loadingTransitionSerial = 0;
		bool loadingTransitionSerialOpen = false;
		uint32_t loadingTransitionCloseFrame = 0;
		uint32_t loadingTransitionSourceCellFormID = 0;
		uint32_t loadingTransitionDestinationCellFormID = 0;
		uint32_t loadingTransitionDestinationObservationWorldFrame = 0;
		uint32_t lastResolvedWorldCellFormID = 0;
		uint32_t currentPlayerCellFormID = 0;
		uint32_t lastCompletedWorldRenderFrame = 0;
		uint32_t stabilizerPendingSyncFrame = 0;
		uint32_t stabilizerResolvedSyncFrame = 0;
		uint32_t configuredUpscaleMethod = 0;
		uint32_t configuredQualityMode = 0;
		bool configuredRenderScaleMode = false;
		uint32_t configuredDLSSPreset = 0;
	};
	void ArmVRVendorWorkGate(VRVendorWorkGateSource a_source, const char* a_reason);
	void ReleaseVRVendorWorkGate(VRVendorWorkGateSource a_source, const char* a_reason);
	bool ReleaseVRVendorWorkGateIfUnchanged(uint64_t a_expectedState, VRVendorWorkGateSource a_source, const char* a_reason);
	void ClearVRVendorWorkGates(const char* a_reason);
	bool ReleaseVRGameEntryVendorWorkGates(uint64_t a_expectedState, const char* a_reason);
	void ReleaseVRGameEntryVendorWorkGatesIfConverged();
	[[nodiscard]] VRVendorWorkGateSnapshot GetVRVendorWorkGateSnapshot(
		bool a_includeDispatchReadiness = true) const;
	[[nodiscard]] uint64_t GetVRVendorWorkGateState() const noexcept
	{
		return vrVendorWorkGateState.load(std::memory_order_acquire);
	}
	[[nodiscard]] uint64_t GetVRVendorEffectiveWorkGateState() const;
	void NotifyGamePreLoadStarted(bool a_initialProcessSaveLoad);
	void NotifyGameLoadStarted(bool a_newGame, bool a_initialProcessSaveLoad);
	void RequestPostLoadRuntimeReset();
	bool ApplyPendingPostLoadRuntimeReset(UpscaleMethod a_upscaleMethod);
	bool TryRetainFSRForCompletedSaveLoad(UpscaleMethod a_upscaleMethod, uint64_t a_recoveryEpoch);
	[[nodiscard]] bool ShouldDeferVRVendorLifecycleMutation() const;
	/** Ordinary-save recovery may only reuse resources while persistence remains guarded. */
	[[nodiscard]] bool ShouldReuseOrdinarySaveResources() const;
	/** True after an ordinary save has retained one exact, coherent stereo contract. */
	[[nodiscard]] bool CanResumeOrdinarySavePresentation() const;
	/** Validate the ordinary-save contract on the render thread before reading live resources. */
	[[nodiscard]] std::optional<VROrdinarySaveRecovery::Identity> GetOrdinarySavePresentationIdentity() const;
	/** Observe both submitted eyes against their immutable world-render producer. */
	void ObserveOrdinarySavePresentation(uint32_t a_frame, uint64_t a_cycle, uint32_t a_eye,
		const VRSubmitInputFreshnessPolicy::SubmitBoundaryIdentity& a_boundary,
		const VROrdinarySaveRecovery::Identity& a_identity, bool a_inputsReady);
	mutable std::mutex ordinarySaveRecoveryMutex;
	VROrdinarySaveRecovery::Proof ordinarySaveRecovery;
	[[nodiscard]] bool IsVRVendorLifecycleGateRelevant() const;
	[[nodiscard]] VRExistingVendorProviderSnapshot GetExistingVRVendorProviderSnapshot() const;
	[[nodiscard]] bool CanDispatchExistingVRVendorEvaluation(UpscaleMethod a_upscaleMethod) const;
	[[nodiscard]] bool CanDispatchExistingVRVendorEvaluation(
		UpscaleMethod a_upscaleMethod,
		const VRExistingVendorProviderSnapshot& a_provider) const;
	/// Check the exact resources; recovery may defer presentation permission until stereo proof.
	[[nodiscard]] bool HasTruthfulStableVRVendorResources(
		const VRRenderScaleProfileSnapshot& a_stable, bool a_requirePresentationAllowed = true) const;

	// D3D11 textures
	struct CommonVendorTextureContract
	{
		const Texture2D* wrapper = nullptr;
		ID3D11Texture2D* resource = nullptr;
		ID3D11ShaderResourceView* srv = nullptr;
		ID3D11UnorderedAccessView* uav = nullptr;
		D3D11_TEXTURE2D_DESC desc{};
	};
	struct CommonVendorResourceContract
	{
		bool valid = false;
		uint64_t generation = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		ID3D11Device* device = nullptr;
		ID3D11Texture2D* mainTexture = nullptr;
		ID3D11ShaderResourceView* mainSRV = nullptr;
		ID3D11UnorderedAccessView* mainUAV = nullptr;
		CommonVendorTextureContract reactiveMask;
		CommonVendorTextureContract transparencyMask;
		CommonVendorTextureContract motionVectors;
		CommonVendorTextureContract runtimeFsrDepth;
		CommonVendorTextureContract sharpener;
	};
	Texture2D* reactiveMaskTexture = nullptr;
	Texture2D* transparencyCompositionMaskTexture = nullptr;
	Texture2D* motionVectorCopyTexture = nullptr;
	Texture2D* runtimeFsrDepthTexture = nullptr;
	Texture2D* sharpenerTexture = nullptr;
	bool dlssUpscaleOutputInSharpenerTexture = false;
	eastl::unique_ptr<Texture2D> foveatedCenterColorIn[2];
	std::array<UpscalingTextures::FoveatedInputBundle, 2> foveatedBorrowedInputs{};
	uint64_t perEyeInputContentSerial = 0;
	uint32_t perEyeInputPreparedFrame = std::numeric_limits<uint32_t>::max();
	/** Invalidate borrowed contents before any intermediate producer writes. */
	void InvalidatePreparedEyeInputs();
	/** Select the current retained input without aliasing either owning texture container. */
	Texture2D* GetFoveatedCenterInput(uint32_t eye, UpscalingTextures::CenterInput role) const;
	bool TryBorrowFoveatedCenterInputs(uint32_t eye, uint32_t width, uint32_t height,
		uint32_t sourceFrame, uint64_t neuralGeneration, bool validateOnly);
	bool RetireStagedFoveatedInputs(uint32_t eye);
	eastl::unique_ptr<Texture2D> foveatedCenterColorOut[2];
	eastl::unique_ptr<Texture2D> foveatedCenterNeuralOut[2];
	eastl::unique_ptr<Texture2D> foveatedCenterNeuralSelected[2];
	eastl::unique_ptr<Texture2D> neuralFinalLdrColorIn[2];
	eastl::unique_ptr<Texture2D> neuralFinalLdrFramebuffer;
	eastl::unique_ptr<Texture2D> submitNeuralFloatColorIn[2];
	eastl::unique_ptr<Texture2D> submitNeuralFloatColorOut[2];
	eastl::unique_ptr<Texture2D> submitNeuralFloatStagedOut[2];
	eastl::unique_ptr<Texture2D> neuralFullResolutionDepth[2];
	eastl::unique_ptr<Texture2D> neuralFullResolutionMotionVectors[2];
	eastl::unique_ptr<Texture2D> foveatedCenterDepth[2];
	eastl::unique_ptr<Texture2D> foveatedCenterMotionVectors[2];
	eastl::unique_ptr<Texture2D> foveatedCenterReactiveMask[2];
	eastl::unique_ptr<Texture2D> foveatedCenterTransparencyMask[2];

private:
	/// The render thread commits history only after the complete eye pair succeeds.
	class PeripheryTAA
	{
	public:
		bool EnsureHistory(uint32_t outputWidthPerEye, uint32_t outputHeight, ID3D11Resource* colorSource,
			const UpscalingTextures::TextureSourceDescription* sourceDescription, const auto& regionPlan,
			auto reuseOnly, auto ensureTexture, auto onDiscard, auto onRecreate, auto onFailure);
		bool EnsureTileBuffer(uint32_t eyeIndex, uint32_t tileCapacity, auto reuseOnly, auto onFailure);
		bool BuildTiles(uint32_t eyeIndex, uint32_t outputWidth, uint32_t outputHeight, float centerScale, float taaOuterScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY, uint32_t coveragePadding, uint32_t& outTileCount, auto ensureBuffer);
		void Destroy();
		void AbandonEye(uint32_t eye);
		void ResetHistory() noexcept { peripheryTAAHistory.Reset(); }
		[[nodiscard]] bool HasHistory() const noexcept { return peripheryTAAHistory.HasHistory(); }
		[[nodiscard]] uint32_t ReadIndex() const noexcept { return peripheryTAAHistory.ReadIndex(); }
		[[nodiscard]] bool CanReuse(const VRSubmitTemporalSnapshot::Key& key) const noexcept { return peripheryTAAHistory.CanReuse(key); }
		void BeginEyeWrite(uint32_t eye) noexcept { peripheryTAAHistory.BeginEyeWrite(eye); }
		void CompleteEye(uint32_t eye, const VRSubmitTemporalSnapshot::Key& key) noexcept { peripheryTAAHistory.CompleteEye(eye, key); }
		void Commit(const VRSubmitTemporalSnapshot::Key& key) noexcept { peripheryTAAHistory.Commit(key); }
		[[nodiscard]] ID3D11ShaderResourceView* Tiles(uint32_t eye) const noexcept
		{
			return peripheryTAATileBuffer[eye] ? peripheryTAATileBuffer[eye]->srv.get() : nullptr;
		}
		void Retain(uint32_t eye, auto&& retain) const
		{
			for (uint32_t slot = 0; slot < 2; ++slot) {
				retain(peripheryTAAHistoryColor[eye][slot]);
				retain(peripheryTAAVelocityHistory[eye][slot]);
				retain(peripheryTAALockHistory[eye][slot]);
			}
		}
		struct Views
		{
			ID3D11ShaderResourceView* color;
			ID3D11ShaderResourceView* velocity;
			ID3D11ShaderResourceView* lock;
			ID3D11UnorderedAccessView* nextColor;
			ID3D11UnorderedAccessView* nextVelocity;
			ID3D11UnorderedAccessView* nextLock;
			[[nodiscard]] bool Valid() const noexcept { return color && velocity && lock && nextColor && nextVelocity && nextLock; }
		};
		[[nodiscard]] Views Borrow(uint32_t eye, uint32_t read, uint32_t write) const noexcept
		{
			if (eye >= 2 || read >= 2 || write >= 2 || read == write)
				return {};
			const auto input = [eye, read](const auto& slots) {
				return slots[eye][read] ? slots[eye][read]->srv.get() : nullptr;
			};
			const auto output = [eye, write](const auto& slots) {
				return slots[eye][write] ? slots[eye][write]->uav.get() : nullptr;
			};
			return { input(peripheryTAAHistoryColor), input(peripheryTAAVelocityHistory), input(peripheryTAALockHistory),
				output(peripheryTAAHistoryColor), output(peripheryTAAVelocityHistory), output(peripheryTAALockHistory) };
		}

	private:
		struct PeripheryTAATile
		{
			uint32_t x = 0;
			uint32_t y = 0;
		};

		struct PeripheryTAATileCacheKey
		{
			uint32_t outputWidth = 0;
			uint32_t outputHeight = 0;
			uint32_t coveragePadding = 0;
			float centerScale = 0;
			float taaOuterScale = 0;
			float centerHorizontalScale = 0;
			float centerOffsetX = 0;
			float centerOffsetY = 0;
			bool operator==(const PeripheryTAATileCacheKey&) const = default;
		};

		struct PeripheryTAATileCacheState
		{
			bool valid = false;
			bool uploaded = false;
			uint32_t tileCount = 0;
			PeripheryTAATileCacheKey key{};
			std::vector<PeripheryTAATile> tiles;
		};
		eastl::unique_ptr<Texture2D> peripheryTAAHistoryColor[2][2];
		eastl::unique_ptr<Texture2D> peripheryTAAVelocityHistory[2][2];
		eastl::unique_ptr<Texture2D> peripheryTAALockHistory[2][2];
		std::array<FoveatedRegionPlan::Rect, 2> peripheryTAAHistoryRects{};
		eastl::unique_ptr<Buffer> peripheryTAATileBuffer[2];
		uint32_t peripheryTAATileCapacity[2] = {};
		std::array<PeripheryTAATileCacheState, 2> peripheryTAATileCache{};
		VRSubmitTemporalSnapshot::CommittedHistory peripheryTAAHistory;

	} peripheryHistory;

public:
	virtual void ClearShaderCache() override;
	void ClearShaderCacheScoped() override;

	// Static instances instead of singletons
	static inline Streamline streamline;
	static inline FidelityFX fidelityFX;  ///< AMD FidelityFX runtime for FSR upscaling and frame generation
	static inline DX12SwapChain dx12SwapChain;
	static inline RCAS rcas;                ///< Standalone RCAS sharpening for DLSS
	static inline LumaSharpen lumaSharpen;  ///< Luma-only adaptive unsharp mask for DLSS

	Util::LazyShader<ID3D11PixelShader> copyDepthToSharedBufferPS;

	winrt::com_ptr<ID3D11ComputeShader> copyRawDepthRegionCS;
	winrt::com_ptr<ID3D11Buffer> copyRawDepthRegionCB;
	winrt::com_ptr<ID3D11ShaderResourceView> copyRawDepthRegionSourceSRV;

	float projectionPosScaleX = 0.0f;
	float projectionPosScaleY = 0.0f;

	float dynamicResolutionWidthRatio = 1.0f;
	float dynamicResolutionHeightRatio = 1.0f;

	bool previousVendorUpscalerSelected = false;
	bool depthUpscaleUseWideKernel = false;
	bool historyResetRequested = true;
	bool historyResetThisFrame = false;
	NeuralRendering::PreDlssInputHistory flatDlssInputHistory;
	std::atomic<uint32_t> neuralTemporalAdmissionLatch{ 0 };
	mutable std::mutex neuralCombatPauseMutex;
	mutable NeuralRendering::CombatPausePolicy neuralCombatPause;
	mutable NeuralRendering::CombatState neuralCombatState;
	uint32_t neuralInsertionPointLatchedFrame = std::numeric_limits<uint32_t>::max();
	NeuralRendering::InsertionPoint neuralInsertionPointLatched =
		NeuralRendering::kDefaultInsertionPoint;
	uint32_t neuralInsertionPointClaimFrame = std::numeric_limits<uint32_t>::max();
	NeuralStereoRouteRole neuralInsertionPointClaimRole = NeuralStereoRouteRole::Count;
	uint32_t neuralInsertionPointTransitionFrame = std::numeric_limits<uint32_t>::max();
	bool menuCameraMVsValid = false;
	uint32_t historyResetLatchedFrame = std::numeric_limits<uint32_t>::max();
	uint32_t menuCameraMVsPreparedFrame = std::numeric_limits<uint32_t>::max();
	uint32_t runtimeResolutionStateLastRefreshFrame = std::numeric_limits<uint32_t>::max();
	uint32_t resourceCheckLastCompletedFrame = std::numeric_limits<uint32_t>::max();
	UpscaleMethod resourceCheckLastCompletedMethod = UpscaleMethod::kNONE;
	uint64_t resourceCheckLastCompletedGateState = 0;
	bool resourceCheckStable = false;
	UpscaleMethod resourceCheckStableMethod = UpscaleMethod::kNONE;
	uint64_t resourceCheckStableKey = 0;
	uint64_t commonVendorResourceGeneration = 1;
	CommonVendorResourceContract commonVendorResourceContract;
	std::optional<uint64_t> commonResourceFailureRequestKey;
	std::optional<uint64_t> fsrResourceFailureRequestKey;
	bool historyResetTrackingInitialized = false;
	float2 previousHistoryScreenSize = { 0.0f, 0.0f };
	float2 previousHistoryResolutionScale = { 1.0f, 1.0f };
	float2 previousHistoryEngineRenderSize = { 0.0f, 0.0f };
	float2 previousHistoryFinalOutputSize = { 0.0f, 0.0f };
	ResolutionOwner previousHistoryResolutionOwner = ResolutionOwner::Native;
	uint32_t previousHistoryQualityMode = std::numeric_limits<uint32_t>::max();
	bool previousHistoryInWorld = false;
	bool previousHistoryInMapMenu = false;
	UpscaleMethod previousHistoryUpscaleMethod = UpscaleMethod::kNONE;
	bool previousHistoryFoveatedDispatch = false;
	float previousHistoryFoveatedCenterScale = 1.0f;
	float previousHistoryFoveatedCenterBlendFeather = 0.05f;
	float previousHistoryNeuralBlendFeather = 0.05f;
	bool previousHistoryFinalLdrNeuralLayout = false;
	bool previousHistoryFoveatedMaskVisualization = false;
	float previousHistoryFoveatedCenterHorizontalScale = 1.0f;
	float previousHistoryFoveatedBlendFalloff = 1.0f;
	std::array<float2, 2> previousHistoryFoveatedCenterOffsets = {};
	bool previousHistoryPeripheryTAA = false;
	bool previousHistoryPeripheryTAAPathActive = false;
	float previousHistoryPeripheryTAAOuterScale = 0.70f;
	float previousHistoryPeripheryTAACenterBlendFeather = 0.05f;
	bool previousHistoryFSRRuntimePathActive = false;
	bool previousHistoryFSRRuntimeFsr4Active = false;
	std::atomic<uint64_t> vrVendorWorkGateState{ 0 };
	std::atomic<bool> vrStartupMainMenuObserved{ false };
	std::atomic<bool> vrStartupMainMenuRenderStateDefined{ false };
	std::atomic<bool> vrStartupMainMenuRenderStateActive{ false };
	std::atomic<bool> vrStartupRenderScaleDirectHandoffActive{ false };
	std::atomic<bool> vrStartupRenderScaleBootSizingRecognized{ false };
	// A pre-mutation deadline with no resource-backed stable contract leaves the
	// process on the coherent startup None/native contract. Automatic replay and
	// boot relatching remain blocked; only an explicit inactive profile or a new
	// CS-menu request admitted after native/memory recovery may clear the latch.
	std::atomic<VRVendorRelatchPolicy::StartupNativeFallbackAtomicState>
		vrStartupRenderScaleNativeFallbackState{
			VRVendorRelatchPolicy::kStartupNativeFallbackInactive
		};
	std::atomic<bool> postLoadRuntimeResetPending{ false };
	std::atomic<uint64_t> nextVRRenderScalePostLoadRecoveryEpoch{ 1 };
	std::atomic<uint64_t> pendingPostLoadRuntimeResetEpoch{ 0 };
	// Exact owner publication avoids locking for the normally empty deferred path.
	std::atomic<uint64_t> deferredVRRenderScalePostLoadRecoveryEpoch{ 0 };
	std::atomic<bool> pendingDLSSHistoryReset{ false };
	/// Hold across a shader-cache request and its native-restore decision.
	[[nodiscard]] std::unique_lock<std::recursive_mutex> DeferVRRenderScaleAuthority() const
	{
		return std::unique_lock(perfModeRenderTargetRecreateQueueMutex, std::defer_lock);
	}
	[[nodiscard]] bool IsVRRelatchQueued() const noexcept { return pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire); }
	[[nodiscard]] bool HasVRNativeRestoreGuardEpoch() const noexcept { return vrNativeRestorePresentationGuardEpoch.load(std::memory_order_acquire) != 0; }
	[[nodiscard]] bool IsPostLoadRelatchQueued() const noexcept { return pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire); }
	[[nodiscard]] VRRenderScaleTransitionState ReadVRRenderScaleState() const noexcept { return vrRenderScaleTransitionState.load(std::memory_order_acquire); }

#ifdef DEVBENCH_BRIDGE_ENABLED
	struct PhysicalRecoveryStatus
	{
		uint64_t mutationEpoch;
		uint64_t startTick;
		bool emergencyConsumed;
		VRVendorRelatchPolicy::PresentationRecoveryStage stage;
		bool fallbackConsumed;
		bool emergencyRequested;
		bool terminal;
		uint64_t serializationEpoch;
	};
	[[nodiscard]] PhysicalRecoveryStatus ReadPhysicalRecoveryStatus() const noexcept;
#endif

private:
	VRRenderScaleCommonTargetOffer OfferVRRenderScaleCommonTargetResources() const;
	UpscalingDetail::VRRenderScaleOfferedResourceReachability FindVRRenderScaleOfferedResourceReachability(
		const VRRenderScaleCommonTargetOffer& a_offer) const noexcept;
	bool HasLiveVRRenderScalePoisonedOfferedResources() const noexcept;
	bool AddVRRenderScalePoisonedOfferedResources(
		const VRRenderScaleCommonTargetOffer& a_offer,
		uint64_t a_unsafeMask) noexcept;
	void TransferVRRenderScalePoisonedOfferedResourcesToRetirement(
		UpscalingDetail::VREngineTargetGenerationDelta& a_delta) noexcept;
	void InvalidateVREngineTargetOwnershipProvenance() noexcept;
	UpscalingDetail::VREngineTargetGenerationSnapshot CaptureVREngineTargetGeneration();
	void NeutralizeReleasedDeferredTargetSnapshots(
		UpscalingDetail::VREngineTargetGenerationSnapshot& a_snapshot) noexcept;
	bool ReconcileVREngineTargetGeneration(
		const UpscalingDetail::VREngineTargetGenerationSnapshot& a_snapshot,
		UpscalingDetail::VREngineTargetGenerationDelta& a_delta) noexcept;
	static void CaptureVREngineTargetGenerationPreparation(void* a_context);
	static bool ReconcileVREngineTargetGenerationCheckpoint(
		void* a_context,
		bool a_reclaimAll) noexcept;
	[[nodiscard]] bool OwnsVRRecreationCheckpoint(uint64_t recoveryEpoch, uint64_t transitionEpoch, uint64_t loadingSerial) const;

	// Requests are published under the request mutex. Physical mutation holds queue authority,
	// and controller snapshots are published under the controller mutex.
	mutable std::mutex pendingVRRenderScaleRequestMutex;
	std::optional<VRRenderScaleDesiredProfile> pendingVRRenderScaleRequest;
	// User/API requests arriving after physical mutation are preserved latest-
	// wins, but cannot supersede the mandatory recovery owner until it converges.
	std::optional<VRRenderScaleDesiredProfile> deferredVRRenderScaleRequestAfterPhysicalRecovery;
	// Normal Configure frames use this publication bit to avoid taking the
	// request mutex when there is no deferred user/API work.
	std::atomic_bool deferredVRRenderScaleRequestPending{ false };
	std::atomic<uint64_t> nextVRRenderScaleRequestID{ 1 };
	std::atomic<uint64_t> latestVRRenderScaleRequestID{ 0 };
	std::atomic<uint64_t> nextVRRenderScalePreparationOptionsGeneration{ 1 };
	std::atomic<uint64_t> attemptedVRRenderScalePreparationRequestID{ 0 };
	// Request ID is the release publication; the remaining fields prove the
	// exact device, options, shader generation, and target dimensions.
	std::atomic<uint64_t> preparedVRRenderScaleRequestID{ 0 };
	std::atomic<uint64_t> preparedVRRenderScaleTransitionEpoch{ 0 };
	std::atomic<uint64_t> preparedVRRenderScaleOptionsGeneration{ 0 };
	std::atomic<uint64_t> preparedVRRenderScaleShaderDefinesGeneration{ 0 };
	std::atomic<uintptr_t> preparedVRRenderScaleDeviceIdentity{ 0 };
	std::atomic<uint32_t> preparedVRRenderScaleQualityMode{ 0 };
	std::atomic<uint32_t> preparedVRRenderScaleRenderEyeWidth{ 0 };
	std::atomic<uint32_t> preparedVRRenderScaleRenderEyeHeight{ 0 };
	std::atomic<uint32_t> preparedVRRenderScaleDisplayEyeWidth{ 0 };
	std::atomic<uint32_t> preparedVRRenderScaleDisplayEyeHeight{ 0 };
#ifdef DEVBENCH_BRIDGE_ENABLED
	mutable std::mutex vrRenderScalePreparationTelemetryMutex;
	VRRenderScalePreparationTelemetrySnapshot
		vrRenderScalePreparationTelemetry{};
	mutable std::mutex vrRenderScaleRetryTelemetryMutex;
	VRRenderScaleRetryTelemetry::State vrRenderScaleRetryTelemetry{};
#endif
	std::atomic<uint64_t> nextVRRenderScaleTransitionEpoch{ 1 };
	mutable std::mutex vrRenderScaleTransitionControllerMutex;
	VRRenderScaleTransitionSnapshot vrRenderScaleTransitionController{};
#ifdef DEVBENCH_BRIDGE_ENABLED
	VRPresentationStretchTelemetryPolicy::State
		vrRenderScalePresentationStretchLifetimeTelemetry{};
	VRPresentationStretchTelemetryPolicy::State
		vrRenderScalePresentationStretchSessionTelemetry{};
#endif
	// Hot-path atomic mirror; mutate with StoreVRRenderScaleTransitionStateLocked.
	std::atomic<VRRenderScaleTransitionState> vrRenderScaleTransitionState{ VRRenderScaleTransitionState::Idle };
#ifdef DEVBENCH_BRIDGE_ENABLED
	mutable std::mutex vrRenderScaleStressSessionMutex;
	VRRenderScaleStressSessionSnapshot vrRenderScaleStressSession{};
	std::atomic_bool vrRenderScaleStressSessionActive{ false };
	std::atomic<uint64_t> nextVRRenderScaleStressSessionID{ 1 };
#endif
public:
	std::atomic<uint32_t> pendingVRFpsStabilizerSyncFrame{ 0 };
	std::atomic<uint32_t> vrFpsStabilizerSyncResolvedFrame{ 0 };
	mutable std::mutex vrFpsStabilizerAPIProfileAdmissionMutex;
	uint32_t vrFpsStabilizerAPIProfileAdmissionFrame = 0;
	uint64_t vrFpsStabilizerAPIProfileAdmissionSerial = 0;
	uint64_t vrFpsStabilizerAPIProfileAdmissionTickMs = 0;
	std::atomic<bool> delayedVRPerfModeBootLatchForDLSS{ false };
	std::atomic<bool> pendingDLSSReset{ false };
	std::atomic<bool> pendingFSRReset{ false };
	std::atomic<uint32_t> pendingDLSSResetGeneration{ 0 };
	std::atomic<uint32_t> pendingFSRResetGeneration{ 0 };

private:
	uint32_t vrDLSSRuntimeResourceGeneration = 0;
	uint32_t vrFSRRuntimeResourceGeneration = 0;

public:
	std::atomic<uint32_t> vrMainPassVendorDispatchCompletedFrame{ 0 };

private:
	void MarkVRFpsStabilizerDoorRelatchQueued(uint32_t minimumDelay);
	mutable std::recursive_mutex perfModeRenderTargetRecreateQueueMutex;
	struct VRRenderScaleRelatchDrainState
	{
		uint64_t epoch = 0;
		uint64_t requestID = 0;
		uint32_t sourceGeneration = 0;
		uint32_t targetGeneration = 0;
		uint64_t fsrRevision = 0;
		uint64_t dlssRevision = 0;
		uint64_t fsrTicket = 0;
		uint64_t dlssTicket = 0;
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> contextOwner;
		winrt::com_ptr<ID3D12CommandQueue> runtimeQueue;
		winrt::com_ptr<ID3D12Fence> runtimeFence;
		VRRelatchReleasePolicy::RetryHistory beforeWait{};
		VRRelatchReleasePolicy::RetryHistory afterOwnedWait{};
		uint64_t retirementSerialAtBegin = 0;
		uint64_t retirementFailureSerialAtBegin = 0;
		bool priorCleanupDebt = true;
		bool needsFSR = false;
		bool needsDLSS = false;
		bool fsrReadyObserved = false;
		bool dlssReadyObserved = false;
		bool sharedCleanupCompleted = false;
		bool waitingForProviderDrain = false;
		uint32_t retryQueuedFrame = 0;
		uint32_t beginFrame = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleRetryTelemetry::Context context{};
		uint32_t polls = 0;
#endif
	};
	VRRenderScaleRelatchDrainState vrRenderScaleRelatchDrain{};
	struct VRRenderScaleOwnedReleaseReceipt
	{
		VRRenderScaleRelatchDrainState drain{};
		bool consumed = false;
		bool sharedCleanupSatisfied = false;
		bool targetPrepared = false;
		bool memoryAdmissionSatisfied = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint64_t targetFSRRevision = 0;
		uint64_t targetDLSSRevision = 0;
		winrt::com_ptr<ID3D12Fence> targetRuntimeFence;
		winrt::com_ptr<ID3D12CommandQueue> targetRuntimeQueue;
		uint64_t ownedRetirementSerial = 0;
		std::array<VRRelatchReleasePolicy::IntermediateRetirementRecord, kVRRetiredIntermediateTextureMaxSets> intermediates{};
		uint32_t intermediateCount = 0;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		bool fsr4RuntimeEnable = false;
		VRRelatchReleasePolicy::RetryHistory publishedHistory{};
		VRRelatchReleasePolicy::EngineRetirementEvidence engine{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool preparationRecorded = false;
#endif
	};
	uint64_t vrRenderScaleOwnedReleaseRejectedEpoch = 0;
	VRRenderScaleOwnedReleaseReceipt submitStageOwnedReleaseReceipt{};
	static VRRelatchReleasePolicy::RetryHistory GetOwnedReleaseRetryHistory(const VRRenderScaleTransitionMetrics& a_metrics);
	/** Consumes only render-thread tickets under the native presentation serialization. */
	bool IsVRRenderScaleOwnedDrainConsumable() const;
	/** Revalidates historical ownership under native presentation serialization without polling. */
	bool CanUseVRRenderScaleOwnedRelease(const VRRenderScaleOwnedReleaseReceipt& a_receipt);
	void RevalidateVRRenderScaleOwnedRelease();
#ifdef DEVBENCH_BRIDGE_ENABLED
	void RecordVRRenderScaleOwnedReleaseEvent(VRRenderScaleRetryTelemetry::EventType a_type, const VRRenderScaleOwnedReleaseReceipt& a_receipt, bool a_eligible, const char* a_reason);
#endif
	std::atomic_uint64_t vrRenderScaleRelatchDrainEpoch{ 0 };
	uint64_t vrRenderScaleRelatchDrainDisabledEpoch = 0;
	uint32_t vrRenderScaleRelatchBoundaryFrame = 0;

public:
	bool RequiresVRRenderScaleRelatchFrameBoundary() const;

private:
	void ClearVRRenderScaleRelatchDrain();
	VRVendorResourceResetResult PollVRRenderScaleRelatchDrain();
#ifdef DEVBENCH_BRIDGE_ENABLED
	void RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType a_type, const char* a_reason);
#endif
	std::atomic<bool> pendingPerfModeRenderTargetRecreate{ false };
	// Queue-owned evidence that a provider-neutral recovery or explicitly unsafe
	// offered-resource identity must replace physical targets even when dimensions
	// already match. Presentation validation alone never sets this marker.
	std::atomic<bool> pendingPerfModeRenderTargetRecreateForcePhysical{ false };
	std::atomic<uint32_t> pendingPerfModeRenderTargetRecreateFrame{ 0 };
	std::atomic<uint32_t> pendingPerfModeRenderTargetRecreateDelayFrames{ 0 };
	std::atomic<uint64_t> pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial{ 0 };
	std::atomic<bool> pendingPerfModeRenderTargetRecreatePostLoadSettle{ false };
	std::atomic<uint32_t> pendingPerfModeRenderTargetRecreateOrigin{ static_cast<uint32_t>(VRUpscalingTransitionOrigin::CSMenu) };
	std::atomic<uint64_t> pendingPerfModeRenderTargetRecreateEpoch{ 0 };
	std::atomic<uint64_t> pendingPerfModeRenderTargetRecreateRecoveryEpoch{ 0 };
	std::atomic<bool> perfModeRenderTargetRecreateInProgress{ false };
	// Emergency recovery may bypass ordinary multi-frame backoff, but it may not
	// consume and mutate the same physical transition more than once per game
	// frame. This prevents re-entrant Configure/Draw service calls from turning a
	// retry into unbounded same-frame provider teardown/recreation.
	std::atomic<uint32_t> vrRenderScaleLastPhysicalAttemptFrame{ 0 };
	// Non-zero from immediately before the native target creator can mutate
	// physical resources until the replacement physical contract is coherently
	// published. It records unresolved physical mutation, not the longer
	// presentation/terminal lifetime.
	std::atomic<uint64_t> vrRenderScaleUnresolvedPhysicalMutationEpoch{ 0 };
	// Controller/presentation ownership survives coherent physical publication.
	// It blocks unrelated latest-wins requests until the exact transition reaches
	// stable presentation and owns the bounded terminal chain until retirement.
	std::atomic<uint64_t> vrRenderScalePostMutationSerializationEpoch{ 0 };
	std::atomic<uint64_t> nextVRRenderScalePostMutationChainSerial{ 1 };
	std::atomic<uint64_t> vrRenderScalePostMutationChainSerial{ 0 };
	// This clock is armed only on the zero -> non-zero boundary. Retries, recovery
	// epochs, and later LoadingMenu serials cannot renew the terminal budget.
	mutable std::mutex vrRenderScalePhysicalMutationMutex;
	std::atomic<uint64_t> vrRenderScaleUnresolvedPhysicalMutationStartTickMs{ 0 };
	std::atomic<VRVendorRelatchPolicy::PostMutationProgressPhase>
		vrRenderScalePostMutationProgressPhase{
			VRVendorRelatchPolicy::PostMutationProgressPhase::None
		};
	std::atomic<uint64_t> vrRenderScalePostMutationLastProgressTickMs{ 0 };
	// These flags belong to the complete zero -> non-zero mutation chain. A
	// recovery/controller reset cannot renew the one emergency creator attempt.
	std::atomic_bool vrRenderScalePostMutationEmergencyAttemptConsumed{ false };
	std::atomic<uint32_t> vrRenderScalePostMutationEmergencyAttemptFrame{ 0 };
	std::atomic<uint64_t> vrRenderScalePostMutationEmergencyAttemptGraceDeadlineTickMs{ 0 };
	std::atomic_bool vrRenderScaleEmergencyRecoveryRequested{ false };
	std::atomic_bool vrRenderScaleEmergencyCommitRejectionLogged{ false };
	std::atomic_bool vrRenderScaleEmergencyClaimCommitRejectionLogged{ false };
	std::atomic_bool vrRenderScaleExtendedRecoveryDeadlineLogged{ false };
	std::atomic_bool vrRenderScaleTerminalDeadlineFailOpenLogged{ false };
	std::atomic<VRVendorRelatchPolicy::PresentationRecoveryStage> vrRenderScalePresentationRecoveryStage{ VRVendorRelatchPolicy::PresentationRecoveryStage::None };
	std::atomic_bool vrRenderScaleNativeFallbackAttemptConsumed{ false };
	// Queue ownership protects admission, deadlines, and deferred notifications.
	std::atomic_bool vrRenderScalePresentationFallbackAdmissionActive{ false };
	uint64_t vrRenderScalePresentationRecoveryStartTickMs = 0;
	uint64_t vrRenderScalePresentationRecoveryMenuEpoch = 0;
	uint64_t vrRenderScalePresentationRecoveryLastMenuTickMs = 0;
	bool vrRenderScalePresentationResumeAttempted = false;
	bool deferredVRRenderScaleRelatchAfterPresentation = false;
	bool deferredVRRenderScalePostLoadResetAfterPresentation = false;
	// Exact internal native successor. It serializes ordinary requests while its
	// matching physical worker is pending/in progress; stale markers alone are not
	// treated as live work.
	std::atomic<uint64_t> vrRenderScaleProviderNeutralNativeRecoveryEpoch{ 0 };
	// One-shot owner for deliberate crash-logger-visible termination when no
	// coherent in-process presentation can be recovered.
	std::atomic_bool vrRenderScaleTerminalFailureSignaled{ false };
	std::atomic<uint64_t> vrNativeRestorePresentationGuardEpoch{ 0 };
	mutable std::mutex vrNativeRestorePresentationWatchdogMutex;
	uint64_t vrNativeRestorePresentationWatchdogEpoch = 0;
	uint64_t vrNativeRestorePresentationLastRejectedCycle = 0;
	uint64_t vrNativeRestorePresentationRecoveryCandidateCycle = 0;
	uint32_t vrNativeRestorePresentationRejectedCycles = 0;
	uint32_t vrNativeRestorePresentationLastRecoveryFrame = 0;
	uint32_t vrNativeRestorePresentationRecoveryAttempts = 0;

public:
	std::atomic<bool> perfModeAllowBootLatchCreate{ true };

private:
	std::atomic<uint32_t> vrRenderScaleNextContractGeneration{ 1 };
	std::atomic<uint32_t> pendingVRRenderScaleContractGeneration{ 0 };
	PerfModeState::BootSnapshot pendingVRRenderScaleRecoverySnapshot{};
	std::atomic<bool> vrDLSSSettingsRelatched{ false };

public:
	mutable std::atomic_bool submitStageDeviceLost{ false };
	using SubmitEyeCamera = UpscalingContracts::SubmitEyeCamera<Matrix, float4>;
	using SubmitTemporalSnapshot = VRSubmitTemporalSnapshot::Snapshot<SubmitEyeCamera>;
	struct SubmitTemporalInputs
	{
		SubmitTemporalSnapshot snapshot;
		winrt::com_ptr<ID3D11Texture2D> depth;
		winrt::com_ptr<ID3D11Texture2D> motion;
	};

private:
	/** Requires ownership of perfModeRenderTargetRecreateQueueMutex. */
	bool RequiresVRRenderScaleRelatchFrameBoundaryLocked() const;

	/// Publishes one frozen world source. The mutex also protects viewport witnesses.
	class SubmitSource
	{
	public:
		using Witness = VRVendorRelatchPolicy::WorldResolutionPlanWitness;
		void SetViewport(Witness plan);
		[[nodiscard]] Witness BeginWorld();
		void CompleteWorld(Witness observation);
		[[nodiscard]] bool Completed(uint32_t frame, VRVendorRelatchPolicy::NativeResolutionPlanKey key) const;
		void BeginCycle(uint64_t cycle) noexcept { cycle_.store(cycle, std::memory_order_release); }
		[[nodiscard]] uint64_t Cycle() const noexcept { return cycle_.load(std::memory_order_acquire); }
		void Invalidate();
		/// False requests a history reset after unlocking. Late samples preserve the current source.
		[[nodiscard]] bool Capture(const VRSubmitTemporalSnapshot::Key& key, ID3D11Texture2D* depth, ID3D11Texture2D* motion,
			const float2& jitter, const bool& historyResetThisFrame, const bool& historyResetRequested);
		[[nodiscard]] bool Match(const VRSubmitTemporalSnapshot::Key& key, ID3D11Texture2D* depth,
			ID3D11Texture2D* motion, uint32_t* producerFrame, SubmitTemporalInputs* retained) const;

	private:
		void InvalidateLocked();
		mutable std::mutex mutex_;
		SubmitTemporalInputs source_;
		Witness viewport_;
		Witness completed_;
		std::atomic_uint64_t cycle_{ 0 };
	} submitSource;
	inline static thread_local const SubmitTemporalSnapshot* submitTemporalDispatchSnapshot = nullptr;
	inline static thread_local const VRSubmitColorContract::Contract* submitColorDispatchContract = nullptr;

public:
	/** Captures the viewport plan at world-render entry and invalidates the previous completion. */
	[[nodiscard]] VRVendorRelatchPolicy::WorldResolutionPlanWitness BeginVRWorldResolutionObservation();
	/** Publishes the completed world only if it used the same viewport plan throughout. */
	void CompleteVRWorldResolutionObservation(VRVendorRelatchPolicy::WorldResolutionPlanWitness a_observation);
	/** Captures both world cameras before post-processing can replace engine constants. */
	void CaptureSubmitTemporalSnapshot();
	void InvalidateSubmitTemporalSnapshot();
	/** Only submit dispatches consume frozen inputs; ordinary rendering retains its own camera. */
	const SubmitTemporalSnapshot* GetSubmitTemporalSnapshotForDispatch() const noexcept { return submitTemporalDispatchSnapshot; }
	const VRSubmitColorContract::Contract* GetSubmitColorContractForDispatch() const noexcept { return submitColorDispatchContract; }
	/** Resolves one jitter source for vendor constants and foveated processing. */
	float2 GetJitterForDispatch() const noexcept
	{
		if (const auto* snapshot = GetSubmitTemporalSnapshotForDispatch())
			return { snapshot->scalars.jitterX, snapshot->scalars.jitterY };
		return jitter;
	}

private:
	/// Retire the inputs and presentation state together when their backing resources change.
	void ResetSubmitStageState(bool clearRapidTransitionGuard);
	uint32_t submitStagePreparedFrame = std::numeric_limits<uint32_t>::max();
	uint64_t submitStagePreparedCycle = 0;
	uint32_t submitStagePreparedGeneration = 0;
	bool submitStagePreparedFramePresentationOnly = false;
	bool submitStagePreparedFrameFoveatedRegionEncode = false;
	uint32_t submitStagePreparedEyeMask = 0;
	VRSubmitInputFreshnessPolicy::ProducerProof submitStagePreparedInputProof{};
	VRSubmitInputReusePolicy::PreparedInputs submitStageCurrentEyePreparedInputs{};
	struct SubmitStageCurrentEyeSourceOwners
	{
		winrt::com_ptr<ID3D11Texture2D> color;
		winrt::com_ptr<ID3D11Texture2D> depth;
		winrt::com_ptr<ID3D11Texture2D> motionVectors;
	};
	std::array<SubmitStageCurrentEyeSourceOwners, 2> submitStageCurrentEyeSourceOwners{};
	winrt::com_ptr<ID3D11Texture2D> submitStagePreparedColorSourceOwner;
	winrt::com_ptr<ID3D11Texture2D> submitStagePreparedDepthSourceOwner;
	winrt::com_ptr<ID3D11Texture2D> submitStagePreparedMotionVectorSourceOwner;
	uint64_t submitStageVendorAdmissionCycle = 0;
	uint32_t submitStageVendorAdmissionGeneration = 0;
	uint32_t submitStageVendorAdmissionMethod = static_cast<uint32_t>(UpscaleMethod::kNONE);
	VRSubmitColorContract::Contract submitStageVendorAdmissionColorContract{};
	bool submitStageVendorAdmissionPresentationOnly = true;
	bool submitStageVendorAdmissionExactProviderReady = false;
	bool submitStageVendorAdmissionAuthoritativeDLSSProfile = false;
	uint32_t submitStageVendorAdmissionDLSSQualityMode = 0;
	uint32_t submitStageVendorAdmissionDLSSPreset = kDLSSPresetK;
	uint32_t submitStageVendorAdmissionFrame = std::numeric_limits<uint32_t>::max();
	uint32_t submitStageVendorAdmissionEyeMask = 0;
	VRRenderScaleHotPresentationContract submitStageHotPresentationContract{};
	uint64_t submitStageVendorRelatchDeferredEpoch = 0;
	struct VendorPresentation
	{
		bool usedDLSSSharpening = false;
		bool usedMenuFinalComposite = false;
		uint64_t menuLayerGeneration = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleBackendKind vendorBackend = VRRenderScaleBackendKind::None;
		uint32_t vendorDispatchFrame = 0;
		uint64_t vendorDispatchSerial = 0;
		bool vendorRuntimeFallback = false;
#endif
	};
	struct SubmitStageVendorEyeState
	{
		bool ready = false;
		VendorPresentation presentation{};
		VRSubmitInputFreshnessPolicy::ProducerProof inputProof{};
		VRSubmitInputReusePolicy::CurrentEyeIdentity currentEyeIdentity{};
		bool usedFoveatedVendorPath = false;
		float foveatedBlendFalloff = 1.0f;
		bool temporalAdmissionAdmitted = false;
		bool retainedWorldFrame = false;
		uint64_t compositorCycle = 0;
		uint64_t neuralSettingsKey = 0;
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint32_t sourceWorldFrame = std::numeric_limits<uint32_t>::max();
		uint32_t method = static_cast<uint32_t>(UpscaleMethod::kNONE);
		uint32_t generation = 0;
		VRSubmitColorContract::Contract colorContract{};
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		UINT sourceSubresource = 0;
		uint32_t sourceBoxLeft = 0;
		uint32_t sourceBoxTop = 0;
		uint32_t sourceBoxRight = 0;
		uint32_t sourceBoxBottom = 0;
		uint32_t depthWidth = 0;
		uint32_t depthHeight = 0;
		uint32_t depthOffsetX = 0;
		uint32_t depthOffsetY = 0;
	};
	struct SubmitStageFoveatedCenterState
	{
		bool ready = false;
		bool stageTelemetryReady = false;
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint64_t compositorCycle = 0;
		uint32_t sourceWorldFrame = std::numeric_limits<uint32_t>::max();
		uint32_t method = static_cast<uint32_t>(UpscaleMethod::kNONE);
		uint32_t generation = 0;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t motionVectorWidth = 0;
		uint32_t motionVectorHeight = 0;
		uint32_t colorInputBaseOffsetX = 0;
		uint32_t depthInputBaseOffsetX = 0;
		uint32_t auxInputBaseOffsetX = 0;
		uint32_t rectInputOffsetX = 0;
		uint32_t rectInputOffsetY = 0;
		uint32_t rectOutputOffsetX = 0;
		uint32_t rectOutputOffsetY = 0;
		UINT submitSourceSubresource = 0;
		uint32_t submitSourceBoxLeft = 0;
		uint32_t submitSourceBoxTop = 0;
		uint32_t submitSourceBoxRight = 0;
		uint32_t submitSourceBoxBottom = 0;
		UpscalingDLSS::ViewportCrop dlssViewportCrop{};
		ID3D11Resource* colorIn = nullptr;
		ID3D11Resource* depthIn = nullptr;
		ID3D11Resource* motionVectorsIn = nullptr;
		ID3D11Resource* reactiveMaskIn = nullptr;
		ID3D11Resource* transparencyMaskIn = nullptr;
		ID3D11Resource* colorOut = nullptr;
		ID3D11Resource* neuralOut = nullptr;
		ID3D11Resource* neuralFloatIn = nullptr;
		ID3D11Resource* neuralFloatOut = nullptr;
		uint64_t neuralSettingsKey = 0;
		bool neuralRequested = false;
		bool neuralAttempted = false;
		bool neuralApplied = false;
		bool dlssEvaluated = false;
	};
	struct SubmitStageNeuralStereoState
	{
		bool decisionReady = false;

	private:
		bool outputsReady = false;

	public:
		bool sourceBatchEligible = false;
		bool sourceSignatureProven = false;
		bool preflightFailed = false;
		bool neuralRequested = false;
		bool neuralApplied = false;
		NeuralRendering::TemporalAdmissionResult temporalAdmission{};
		NeuralStereoFallbackReason fallbackReason = NeuralStereoFallbackReason::None;
		uint64_t compositorCycle = 0;
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint32_t generation = 0;
		uint64_t settingsKey = 0;
		ID3D11Texture2D* sourceTexture = nullptr;
		winrt::com_ptr<ID3D11Texture2D> sourceTextureOwner;
		winrt::com_ptr<ID3D11Texture2D> sourceDepthOwner;
		winrt::com_ptr<ID3D11Texture2D> sourceMotionVectorOwner;
		uint32_t preparedEyeMask = 0;
		uint32_t attemptedEyeMask = 0;
		uint32_t successfulEyeMask = 0;
		uint32_t bypassedEyeMask = 0;
		uint32_t committedEyeMask = 0;
		uint32_t dlssEyeMask = 0;
		NeuralRendering::SubmitStereoSourceProof submitSourceProof{};
		VRSubmitInputFreshnessPolicy::ProducerProof inputProof{};
		uint32_t submitThreadId = 0;
		vr::EVRSubmitFlags submitFlags = vr::Submit_Default;
		uint64_t menuQueryEpoch = 0;
		bool csOverlayOpen = false;
		bool usedMenuFinalComposite = false;
		uint64_t menuLayerGeneration = 0;
		uint32_t presentedEyeMask = 0;
		NeuralStereoRouteSnapshot publishedRoute{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::shared_ptr<const NeuralCaptureRecord> publishedCapture;
#endif
		std::array<VRRenderScalePresentationObservation, 2> publishedPresentationObservations{};
		vr::EColorSpace publishedColorSpace = vr::ColorSpace_Auto;
		D3D11_TEXTURE2D_DESC publishedSourceDesc{};
		uint32_t publishedSourceEyeWidth = 0;
		uint32_t publishedSourceEyeHeight = 0;
		bool publishedSourceUsesCombinedStereoLayout = false;
		std::array<bool, 2> publishedSourceRegionValid{};
		std::array<UINT, 2> publishedSourceSubresources{};
		std::array<D3D11_BOX, 2> publishedSourceBoxes{};
		std::array<uint32_t, 2> publishedDepthOffsetX{};
		std::array<uint32_t, 2> publishedDepthOffsetY{};
		std::array<uint32_t, 2> publishedDepthWidth{};
		std::array<uint32_t, 2> publishedDepthHeight{};

	private:
		eastl::unique_ptr<Texture2D> publishedOutputs[2];

	public:
		[[nodiscard]] bool OutputsReady() const noexcept { return outputsReady; }
		[[nodiscard]] Texture2D* Output(uint32_t eye) const noexcept { return publishedOutputs[eye].get(); }
		void InvalidateOutputs() noexcept { outputsReady = false; }
		void CommitPair(eastl::unique_ptr<Texture2D> (&outputs)[2]) noexcept
		{
			publishedOutputs[0] = std::move(outputs[0]);
			publishedOutputs[1] = std::move(outputs[1]);
			outputsReady = true;
		}
		bool mirrorConsumed = false;

		[[nodiscard]] bool IsCycleLatched() const noexcept
		{
			return compositorCycle != 0 && (outputsReady || preflightFailed);
		}
	};
	using SubmitStageRuntimeFSRStereoBatch = VRSubmitStereoBatch::State<ID3D11Resource, ID3D11Texture2D, FidelityFX::UpscaleRegionParameters
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		FidelityFX::RuntimeUpscalerDispatchSnapshot
#endif
		>;
	/** Adds retained source ownership and exact pair admission to the batch cache. */
	struct SubmitStageRuntimeFSRStereoState : SubmitStageRuntimeFSRStereoBatch
	{
		VRSubmitInputFreshnessPolicy::ProducerProof inputProof{};
		winrt::com_ptr<ID3D11Texture2D> sourceTextureOwner;
		winrt::com_ptr<ID3D11Texture2D> sourceDepthOwner;
		winrt::com_ptr<ID3D11Texture2D> sourceMotionVectorOwner;

		[[nodiscard]] bool Matches(
			const VRSubmitInputFreshnessPolicy::ProducerProof& a_inputProof,
			uint32_t a_frame, uint64_t a_compositorCycle, uint32_t a_generation,
			uint32_t a_inputWidth, uint32_t a_inputHeight,
			uint32_t a_outputWidth, uint32_t a_outputHeight,
			ID3D11Texture2D* a_sourceTexture,
			const std::array<FidelityFX::UpscaleRegionParameters, 2>& a_regions) const
		{
			return VRSubmitInputFreshnessPolicy::MatchesProducerProof(inputProof, a_inputProof) &&
			       sourceTextureOwner.get() == a_sourceTexture &&
			       sourceDepthOwner.get() == reinterpret_cast<ID3D11Texture2D*>(a_inputProof.depthSource) &&
			       sourceMotionVectorOwner.get() == reinterpret_cast<ID3D11Texture2D*>(a_inputProof.motionVectorSource) &&
			       SubmitStageRuntimeFSRStereoBatch::Matches(a_frame, a_compositorCycle, a_generation,
					   a_inputWidth, a_inputHeight, a_outputWidth, a_outputHeight, a_sourceTexture, a_regions);
		}

		void Record(
			const VRSubmitInputFreshnessPolicy::ProducerProof& a_inputProof,
			uint32_t a_frame, uint64_t a_compositorCycle, uint32_t a_generation,
			uint32_t a_inputWidth, uint32_t a_inputHeight,
			uint32_t a_outputWidth, uint32_t a_outputHeight,
			ID3D11Texture2D* a_sourceTexture,
			const std::array<FidelityFX::UpscaleRegionParameters, 2>& a_regions,
			const DispatchProof& a_dispatchProof = {})
		{
			inputProof = a_inputProof;
			sourceTextureOwner.copy_from(a_sourceTexture);
			sourceDepthOwner.copy_from(reinterpret_cast<ID3D11Texture2D*>(a_inputProof.depthSource));
			sourceMotionVectorOwner.copy_from(reinterpret_cast<ID3D11Texture2D*>(a_inputProof.motionVectorSource));
			SubmitStageRuntimeFSRStereoBatch::Record(a_frame, a_compositorCycle, a_generation,
				a_inputWidth, a_inputHeight, a_outputWidth, a_outputHeight, a_sourceTexture, a_regions, a_dispatchProof);
		}
	};
	/// Submit-thread owner of the source lease and the vendor results admitted for that source.
	class PairedSubmit
	{
	public:
		[[nodiscard]] bool Begin(uint32_t currentFrame, uint64_t cycle, uint32_t generation,
			ID3D11Texture2D* sourceTexture, const VRSubmitColorContract::Contract& color,
			const VRSubmitInputFreshnessPolicy::ProducerProof& proof, bool peerProven,
			const VRSubmitInputReusePolicy::CurrentEyeIdentity& identity,
			const std::array<SubmitStageCurrentEyeSourceOwners, 2>& sourceOwners);
		void Reset();
		void DiscardEyes() { eyes_ = {}; }
		void DiscardEye(uint32_t eye) { eyes_[eye] = {}; }
		[[nodiscard]] const SubmitStageVendorEyeState& Eye(uint32_t eye) const { return eyes_[eye]; }
		struct Publication;
		void Publish(uint32_t eye, const Publication& input, const VendorPresentation& presentation);
		void ReplayFullEye(uint32_t eye, const SubmitStageVendorEyeState& source, const VendorPresentation& presentation);

	private:
		uint32_t frame_ = std::numeric_limits<uint32_t>::max();
		uint32_t generation_ = 0;
		uint64_t cycle_ = 0;
		uint64_t producer_ = 0;
		uint32_t worldFrame_ =
			std::numeric_limits<uint32_t>::max();
		winrt::com_ptr<ID3D11Texture2D> owner_;
		VRSubmitColorContract::Contract color_{};
		std::array<SubmitStageVendorEyeState, 2> eyes_ = {};
	} pairedSubmit;
	std::array<SubmitStageFoveatedCenterState, 2> submitStageFoveatedCenterState = {};
	SubmitStageRuntimeFSRStereoState submitStageRuntimeFSRStereoState{};
	SubmitStageNeuralStereoState submitStageNeuralStereoState{};

public:
	struct MainFinalLdrNeuralState
	{
		bool ready = false;
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint32_t sourceWorldFrame = std::numeric_limits<uint32_t>::max();
		uint64_t generation = 0;
		uint64_t settingsKey = 0;
		uint32_t inputWidthPerEye = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidthPerEye = 0;
		uint32_t outputHeight = 0;
		NeuralStereoRouteSnapshot route{};
	} mainFinalLdrNeuralState{};
	// A failed or consumed preparation cannot be retried after scene/UI mutations.
	uint32_t mainFullResolutionNeuralPreparationFrame = std::numeric_limits<uint32_t>::max();
	struct NeuralGuideEmptyPreparation
	{
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint32_t sourceWorldFrame = std::numeric_limits<uint32_t>::max();
		uint64_t generation = 0;
		uint32_t emptyEyeMask = 0;
	};
	std::array<NeuralGuideEmptyPreparation, 2> neuralGuideEmptyPreparations{};
	struct MainFinalLdrPresentationState
	{
		bool hmdMaskRepairReady = false;
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		std::uintptr_t targetIdentity = 0;
		uint32_t inputWidthPerEye = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidthPerEye = 0;
		uint32_t outputHeight = 0;
	} mainFinalLdrPresentationState{};
	NeuralRendering::MainDepthPresentationProof mainFinalLdrDepthProof{};
	bool submitStageForceFullEyeVendorFallback = false;
	std::atomic<uint32_t> submitStageVendorResumeFrame{ 0 };
	std::atomic_bool submitStageVendorResumeProofDrivenRelease{ false };
	std::atomic<uint32_t> submitStageVendorResumeStableFrames{ 0 };
	std::atomic<uint32_t> submitStageVendorResumeLastStableFrame{ 0 };
	mutable std::recursive_mutex submitStageVendorResumeStableEyeMaskMutex;
	uint64_t submitStageVendorResumeStableEyeMaskCycle = 0;
	uint32_t submitStageVendorResumeStableEyeMaskFrame = 0;
	uint32_t submitStageVendorResumeStableEyeMask = 0;
	uint64_t submitStageVendorResumeStabilitySerial = 0;
	std::atomic<uint64_t> submitStageVendorResumeReleaseCandidateCycle{ 0 };
	std::atomic<uint32_t> submitStageDLSSViewportPreparationGeneration{ 0 };
	std::atomic_bool submitStageDLSSViewportPreparationPending{ false };
	std::atomic_bool submitStageDLSSViewportPreparationFailed{ false };
	std::atomic<uint32_t> submitStageFoveatedVendorRetryFrame{ 0 };
	std::atomic<uint32_t> submitStageFoveatedVendorRetryMethod{ static_cast<uint32_t>(UpscaleMethod::kNONE) };
	std::atomic<uint32_t> vrFSRRelatchDrainGeneration{ 0 };
	std::atomic_bool vrFSRRelatchDrainLogged{ false };
	std::atomic<uint32_t> vrRenderScaleRapidRelatchFrame{ 0 };
	std::atomic<uint32_t> vrRenderScaleRapidRelatchCount{ 0 };
	std::atomic<uint32_t> vrRenderScaleMemoryReliefEndFrame{ 0 };
	std::atomic<uint32_t> vrRenderScaleMemoryReliefCleanEyeMask{ 0 };
	std::atomic_bool vrRenderScaleMemoryReliefLogged{ false };
	using VRLowPeakNativeRestoreProgress =
		VRVendorRelatchPolicy::NativeRestoreProgress;
	using VRLowPeakNativeRestoreOperation =
		VRVendorRelatchPolicy::NativeRestoreOperation;
	mutable std::mutex vrLowPeakNativeRestoreProgressMutex;
	VRLowPeakNativeRestoreProgress vrLowPeakNativeRestoreProgress{};
	VRLowPeakNativeRestoreOperation vrLowPeakNativeRestoreOperation{};
	std::atomic_bool vrLowPeakNativeRestoreCleanupActive{ false };
	VRRenderScaleRelatchSignature vrRenderScaleLastRapidRelatchSignature{};
	std::atomic<uint32_t> vrDLSSRapidRenderScaleFlipFrame{ 0 };
	std::atomic<uint32_t> vrDLSSRapidRenderScaleFlipCount{ 0 };
	std::atomic<uint32_t> vrDLSSRapidTransitionGuardEndFrame{ 0 };
	std::atomic<uint32_t> vrDLSSRapidTransitionCleanEyeMask{ 0 };
	std::atomic_bool vrDLSSRapidTransitionGuardLogged{ false };

private:
	uint32_t submitStageMirrorFrame = std::numeric_limits<uint32_t>::max();
	uint64_t submitStageMirrorCycle = 0;
	std::array<bool, 2> submitStageMirrorEyeReady = {};
	ID3D11Texture2D* submitStageMirrorSourceTexture = nullptr;

public:
	std::atomic_bool vrRenderScaleResourceTrackingSyncPending{ false };
	/** Publishes readiness only after both motion and depth inputs have been copied. */
	void PrepareFrameGenerationInputs();
	/** Returns false without copying when required shaders or resources are unavailable. */
	bool CopySharedD3D12Resources();
	void PostDisplay();
	/** Reports successful interface-hook installation during startup. */
	bool HasMenuInterfaceHook() const { return menuInterfaceHookInstalled; }
	void PerformUpscaling();
	void UpscaleDepth();
	void RefreshSubmitStageUnderwaterMask();
	void RequestHistoryReset() noexcept;
	[[nodiscard]] bool RecordVRRenderScaleTransitionRequested(const VRRenderScaleDesiredProfile& a_request);
	/** @brief Validate retry health using caller-owned transition readiness without reacquiring request locks. */
	[[nodiscard]] bool CanRetryVRStartupNativeFallbackFromSnapshot(
		const VRRenderScaleTransitionSnapshot& a_controller,
		bool a_transitionReady) const;
	/** @brief Resolve the exact published request while queue, request, and controller ownership are held. */
	[[nodiscard]] bool TryResolveVRStartupNativeFallbackLocked(
		const VRRenderScaleDesiredProfile& a_request);
	bool StoreDeferredVRRenderScaleRequestLatestWinsLocked(
		const VRRenderScaleDesiredProfile& a_request);
	void SuspendVRRenderScaleControllerForDeferredRequest(
		const VRRenderScaleDesiredProfile& a_request);
	/** Sample the runtime combat state once per frame for every NR route. */
	[[nodiscard]] NeuralRendering::CombatPauseSnapshot ResolveNeuralCombatPause() const noexcept;
	[[nodiscard]] NeuralRendering::TemporalAdmissionResult BuildNeuralTemporalAdmission(
		NeuralStereoRouteRole a_role,
		bool a_menuContextActive,
		bool a_pausedContinuityAllowed = false) const noexcept;
	void ObserveNeuralTemporalAdmission(
		NeuralStereoRouteRole a_role,
		const NeuralRendering::TemporalAdmissionResult& a_admission) noexcept;
	[[nodiscard]] static NeuralStereoFallbackReason GetNeuralTemporalFallbackReason(
		const NeuralRendering::TemporalAdmissionResult& a_admission) noexcept;
	bool RecordVRRenderScaleTransitionPreparing(const VRRenderScaleDesiredProfile& a_request);
	uint64_t AllocateVRRenderScaleTransitionEpoch();
	uint64_t AllocateVRRenderScalePreparationOptionsGeneration();
	void BindVRRenderScaleRelatchEpoch(
		uint64_t a_epoch,
		uint32_t a_contractGeneration);
	bool IsVRRenderScaleTransitionEpochCurrent(uint64_t a_epoch) const;
	bool RecordVRRenderScaleRelatchPlan(const VRRenderScaleRelatchPlan& a_plan);
	void StoreVRRenderScaleTransitionStateLocked(VRRenderScaleTransitionState a_state) noexcept;
	void SetVRRenderScaleTransitionState(VRRenderScaleTransitionState a_state, const char* a_reason = nullptr);
	bool PublishVRRenderScaleTransitionApplied(
		VRUpscalingTransitionOrigin a_origin,
		bool a_requiresStabilization,
		uint64_t a_epoch,
		uint32_t a_relatchContractGeneration = 0);
	bool PublishVRRenderScaleTransitionStable(
		uint64_t a_expectedEpoch,
		uint32_t a_expectedGeneration,
		UpscaleMethod a_expectedMethod,
		bool a_compositorHoldLockOwned = false);
	void ResetVRRenderScaleTransitionController(const char* a_reason = nullptr);
	void BeginVRRenderScaleInfoTransition(uint64_t a_epoch, const char* a_reason = nullptr);
	void CompleteVRRenderScaleInfoTransition(uint64_t a_expectedEpoch, const char* a_phase, bool a_active, UpscaleMethod a_method, const float2& a_displaySize, const float2& a_renderSize);
	void ClearVRRenderScaleInfoTransition();
	void RecordVRRenderScaleRelatch(const VRRenderScaleRelatchSignature& a_signature, bool a_previousActive, UpscaleMethod a_previousMethod, VRUpscalingTransitionOrigin a_origin, uint32_t a_frame);
	void MaybeArmVRRenderScaleMemoryRelief(const VRRenderScaleRelatchSignature& a_signature, VRUpscalingTransitionOrigin a_origin, uint32_t a_frame);
	bool IsVRRenderScaleMemoryReliefActive();
	bool HasPendingVRIntermediateTextureCleanup() const;
	[[nodiscard]] VRLowPeakNativeRestoreProgress GetVRLowPeakNativeRestoreProgress() const;
	[[nodiscard]] VRLowPeakNativeRestoreOperation GetVRLowPeakNativeRestoreOperation() const;
	void ArmVRNativeRestorePresentationGuard(uint64_t a_epoch);
	bool BeginVRLowPeakNativeRestoreProgress(
		uint64_t a_epoch,
		const VRLowPeakNativeRestoreOperation& a_operation);
	bool RecordVRLowPeakNativeRestoreRetirement(uint64_t a_epoch, uint64_t a_retirementSerial);
	bool CompleteVRLowPeakNativeRestoreVendorTeardown(uint64_t a_epoch);
	bool MarkVRLowPeakNativeRestoreComplete(uint64_t a_epoch, uint64_t a_completedRetirementSerial);
	bool TryResumeVRLowPeakNativeRestoreAfterProvenRetirement(uint64_t a_expectedEpoch);
	bool AbortVRLowPeakNativeRestoreProgress(uint64_t a_expectedOwnerEpoch, uint64_t a_expectedGuardEpoch);
	void ClearOwnedVRLowPeakNativeRestoreProgress(uint64_t a_expectedEpoch);
	void ClearAllVRLowPeakNativeRestoreProgress();
	bool HasPendingVREngineTargetRetirement() const;
	bool CanAdmitVREngineTargetRetirement(uint64_t a_epoch);
	void QueueVREngineTargetRetirement(
		uint64_t a_epoch,
		bool a_supported,
		uint32_t a_capturedPointerCount,
		uint32_t a_aliasedPointerCount,
		uint32_t a_provenPointerCount,
		uint32_t a_retainedUnprovenPointerCount,
		uint32_t a_replacedPointerCount,
		uint32_t a_poisonReferenceCount,
		uint32_t a_restoredPointerCount,
		std::vector<winrt::com_ptr<IUnknown>>&& a_resources);
	bool ServiceVREngineTargetRetirement(const char* a_reason = nullptr);
	bool SampleVRRenderScaleMemory(bool a_force = false, const char* a_reason = nullptr);
	[[nodiscard]] bool MarkVRRenderScalePhysicalMutationUnresolved(
		uint64_t a_mutationEpoch);
	[[nodiscard]] VRRenderScaleCommonTargetOffer PrepareVRRenderScaleCommonTargetResidencyDrain(uint64_t a_ownerEpoch, VRRenderScaleMemoryTrimReason a_reason);
	void RecordVRRenderScaleCommonTargetResidencyDrain(uint64_t a_ownerEpoch, VRRenderScaleMemoryTrimReason a_reason, const VRRenderScaleCommonTargetOffer& a_offer);
	bool ArmVRRenderScaleMemoryTrim(uint64_t a_ownerEpoch, VRRenderScaleMemoryTrimReason a_reason);
	bool ServiceVRRenderScaleMemoryTrim(const char* a_reason = nullptr);
	bool HasPendingVRRenderScaleMemoryTrim() const;
	uint64_t BeginVRRenderScalePostLoadRecoveryLocked(
		uint64_t a_currentLoadingSerial,
		uint32_t a_frame);
	uint64_t BeginVRRenderScalePostLoadRecovery();
	void PrepareVRRenderScalePostLoadRecovery(uint64_t a_recoveryEpoch);
	bool CanAdmitVRRenderScalePostLoadRecoveryRelatch(uint64_t& a_recoveryEpoch, uint64_t a_transitionEpoch);
	void DeferVRRenderScalePostLoadRecoveryUntilStable(uint64_t a_recoveryEpoch, uint64_t a_transitionEpoch);
	void AbandonDeferredVRRenderScalePostLoadRecovery(uint64_t a_expectedRecoveryEpoch = 0, const char* a_reason = nullptr);
	void ServiceDeferredVRRenderScalePostLoadRecovery();
	void CompleteVRRenderScalePostLoadRecovery(uint64_t a_recoveryEpoch, uint64_t a_transitionEpoch);
	void RecordVRVendorRuntimeLifecycle(UpscaleMethod a_upscaleMethod, VRVendorRuntimeLifecyclePhase a_phase, uint32_t a_generation = 0, const char* a_reason = nullptr);
	void RecordVRRenderScaleTransitionRetry(VRRenderScaleRetryKind a_kind
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		const char* a_reason = "unspecified",
		std::source_location a_source = std::source_location::current()
#endif
			,
		uint64_t a_expectedEpoch = 0);
	void RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind a_kind);
	void ArchiveVRRenderScaleTransitionMetricsLocked(bool a_completed, bool a_superseded, uint32_t a_frame);
#ifdef DEVBENCH_BRIDGE_ENABLED
	void RecordVRRenderScaleCoalescedDuplicate();
	void RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType a_type, VRRenderScaleRetryKind a_retryKind = VRRenderScaleRetryKind::Other, VRRenderScaleFailureKind a_failureKind = VRRenderScaleFailureKind::None,
		const char* a_reason = "unspecified",
		std::source_location a_source = std::source_location::current());
#endif
	bool HasVRRenderScaleMemoryReliefCleanupPending() const;
	void ClearVRRenderScaleMemoryRelief();
	bool ApplyVRRenderScaleMemoryReliefTransitionCleanup(const char* a_reason = nullptr, bool a_preserveVRIntermediateTextures = false);
	void RecordVRRenderScaleFullEyeEvaluation(UpscaleMethod a_upscaleMethod, uint32_t a_eyeIndex, bool a_success);
	bool RecordVRRenderScaleFidelityObservation(UpscaleMethod a_upscaleMethod, uint32_t a_eyeIndex, bool a_success, uint32_t a_generation, uint32_t a_inputWidth, uint32_t a_inputHeight, uint32_t a_outputWidth, uint32_t a_outputHeight, bool a_evaluated, const SubmitStageRuntimeFSRStereoState* a_fsrBatch = nullptr);
	void RecordVRDLSSRenderScaleRelatch(bool a_previousActive, bool a_currentActive, UpscaleMethod a_previousMethod, UpscaleMethod a_currentMethod, VRUpscalingTransitionOrigin a_origin, uint32_t a_frame);
	bool ShouldBypassVRDLSSFoveatedForRapidTransition();
	void ClearVRDLSSRapidTransitionGuard();
	uint32_t GetEffectiveUpscalingQualityMode() const;
	uint32_t GetEffectiveDLSSQualityMode() const;
	uint32_t GetEffectiveDLSSPreset() const;
	void MarkVRUpscalingTransitionQueued(VRUpscalingTransitionOrigin a_origin = VRUpscalingTransitionOrigin::CSMenu);
	void ClearPendingVRUpscalingTransition();
	bool HasPendingVRUpscalingTransition() const;
	bool HasPendingVRRenderScaleTransition() const;
	void PreparePendingVRRenderScaleTransition(
		const VRRenderScaleDesiredProfile& a_request);
	[[nodiscard]] uint64_t GetPreparedVRRenderScaleRequestID() const;
#ifdef DEVBENCH_BRIDGE_ENABLED
	VRRenderScaleRetryTelemetry::Context CaptureVRRenderScaleRetryContext() const;
	void AppendVRRenderScaleRetryEventLocked(VRRenderScaleRetryTelemetry::Event a_event);
	void RecordVRRenderScaleRetryEvent(VRRenderScaleRetryTelemetry::Event a_event);
	void RecordVRRenderScaleViewportPreparation(
		const VRRenderScaleRetryTelemetry::ViewportObservation& a_observation,
		Streamline::DLSSViewportPreparationResult a_result, uint32_t a_generation);
	void RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType a_type,
		const char* a_reason, uint32_t a_requiredStableCycles = 0, bool a_doorHandoff = false);
	void CloseVRRenderScaleViewportWaitsLocked(const char* a_reason);
	void CloseVRRenderScaleViewportWaitLocked(
		VRRenderScaleRetryTelemetry::ViewportState& a_viewport, const char* a_reason);
	void RecordVRRenderScalePreparationEvent(
		VRRenderScalePreparationEvent a_event);
	void RecordVRRenderScalePreparationRequestQueued(
		const VRRenderScaleDesiredProfile& a_request);
	void RecordVRRenderScalePreparationCreatorEntered(
		uint64_t a_transitionEpoch);
#endif
	void QueueVRFpsStabilizerLoadSync(
		VRVendorRelatchPolicy::LoadingMenuClose a_close, std::optional<uint64_t> a_discoveryEdge = std::nullopt);
	void ApplyPendingVRFpsStabilizerLoadSync();
	bool ShouldStageVRRenderScaleTransition(bool a_renderScaleModeEnabled, uint32_t a_qualityMode) const;
	bool ShouldDeferVRUpscalingTransitionSettings() const;
	bool ShouldWaitForVRUpscalingTransitionDelay() const;
	void MarkPerfModeRenderTargetRecreateQueued(uint32_t a_delayFrames = 0);
	bool ShouldWaitForPerfModeRenderTargetRecreateDelay(
		bool a_bypassMultiFrameDelay = false) const;
	void ApplyPendingVRUpscalingTransition();
	bool ShouldResetHistoryThisFrame() const;
	void UpdateHistoryResetState(UpscaleMethod a_upscaleMethod);
	void LatchHistoryResetForCurrentFrame();
	bool IsFSRRuntimePathActive(UpscaleMethod a_upscaleMethod) const;
	bool IsFSRRuntimeFsr4PathActive(UpscaleMethod a_upscaleMethod) const;
	bool IsFoveatedVendorDispatchEnabled(UpscaleMethod a_upscaleMethod) const;
	bool IsPeripheryTAAEnabled(UpscaleMethod a_upscaleMethod) const;
	bool IsPeripheryTAAPathActive(UpscaleMethod a_upscaleMethod) const;
	float2 GetDefaultFoveatedMaskCenterOffset(uint32_t eyeIndex) const;
	float2 GetResolvedFoveatedMaskCenterOffset(uint32_t eyeIndex, bool usePeripheryTAAProfile = false) const;
	std::array<float2, 2> GetResolvedFoveatedMaskCenterOffsets(bool usePeripheryTAAProfile = false) const;
	bool GetRuntimeFoveatedRegionDimensions(uint32_t& a_inputWidthPerEye, uint32_t& a_inputHeight, uint32_t& a_outputWidthPerEye, uint32_t& a_outputHeight) const;
	bool BuildFoveatedDispatchRects(uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, bool isVR, float centerScale, float centerFeather, float centerHorizontalScale, UpscaleMethod a_upscaleMethod, bool usePeripheryTAAProfile = false, const ActiveUpscalingFoveatedProfile* sharedMaskProfile = nullptr);
	bool GetFoveatedEncodeRegions(uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, UpscaleMethod a_upscaleMethod, bool usePeripheryTAAProfile, bool usePeripheryTAAPath, std::array<FoveatedEncodeRegion, 2>& outRegions);
	bool EncodeSubmitStageVRInputs(ID3D11Resource* colorSource, ID3D11Resource* motionVectors, ID3D11Resource* depthSource, uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, bool copyDepthInput = true, bool allowFoveatedRegionEncode = false, bool* encodedFoveatedRegions = nullptr, uint32_t contractGeneration = 0, uint32_t eyeMask = 0x3u);
	bool StretchSubmitStageEyeOutput(uint32_t eyeIndex, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight);
	bool DispatchSubmitStageColorRegion(ID3D11ShaderResourceView* sourceSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t sourceTextureWidth, uint32_t sourceTextureHeight, uint32_t sourceOffsetX, uint32_t sourceOffsetY, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight, uint32_t outputOffsetX, uint32_t outputOffsetY, const char* perfLabel);
	/** Legal eye/crop extraction from a depth SRV into numeric raw R32_FLOAT depth. */
	bool CopyRawDepthRegion(ID3D11Resource* source, Texture2D& destination,
		const D3D11_BOX& sourceBox, UINT destinationX = 0, UINT destinationY = 0);
	bool EnsureFoveatedTexture(eastl::unique_ptr<Texture2D>& texture, ID3D11Resource* source, uint32_t width, uint32_t height, bool copyBindFlags, bool createSRV, bool createUAV, bool createRTV, const char* name, DXGI_FORMAT formatOverride = DXGI_FORMAT_UNKNOWN,
		const UpscalingTextures::TextureSourceDescription* sourceDescription = nullptr);
	bool PrepareSubmitNeuralFloatResources(uint32_t eyeIndex, ID3D11Resource* source, uint32_t width, uint32_t height, bool directCommit, bool validateOnly);
	ID3D11Resource* GetSubmitNeuralFloatEvaluationOutput(uint32_t eyeIndex, bool directCommit) const noexcept;
	bool CommitSubmitNeuralFloatOutput(uint32_t eyeIndex, bool directCommit,
		const NeuralRendering::ComputeSubrect& computeSubrect) noexcept;
	bool EnsureFoveatedDepthGuideSRV(Texture2D& texture, const char* name);
	void DestroySubmitStageDLSSSharpenerTextures();
	void DestroyCommonUpscalingTextures();
	void UnbindUpscalingResources();
	void AbandonFoveatedResourcesUnsafe();
	void DestroyFoveatedResources();
	bool EnsurePeripheryTAAResources(uint32_t outputWidthPerEye, uint32_t outputHeight, ID3D11Resource* colorSource,
		const UpscalingTextures::TextureSourceDescription* sourceDescription = nullptr);
	bool EnsurePeripheryTAATileBuffer(uint32_t eyeIndex, uint32_t tileCapacity);
	bool BuildPeripheryTAATileList(uint32_t eyeIndex, uint32_t outputWidth, uint32_t outputHeight, float centerScale, float taaOuterScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY, uint32_t coveragePadding, uint32_t& outTileCount);
	void DestroyPeripheryTAAResources();
	/** Returns the producer and resource contract used by both periphery history dispatch routes. */
	[[nodiscard]] VRSubmitTemporalSnapshot::Key GetPeripheryTAAHistoryKey(UpscaleMethod a_upscaleMethod, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight) const;
	/** Preserves lifecycle deferral without publishing incomplete vendor output. */
	[[nodiscard]] FidelityFX::UpscaleResult DispatchFoveatedVendorUpscaling(UpscaleMethod a_upscaleMethod, ID3D11Resource* colorTexture, ID3D11Resource* depthTexture, ID3D11Resource* motionVectors, ID3D11Resource* reactiveMask, ID3D11Resource* transparencyMask, ID3D11Resource* colorOutput = nullptr,
		const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions = nullptr);
	enum class NeuralCenterPhase : uint8_t
	{
		Disabled,
		Stage,
		Resolve,
	};
	struct NeuralCenterDispatchResult
	{
		bool requested = false;
		bool attempted = false;
		bool prepared = false;
		bool applied = false;
		bool bypassed = false;
		bool dlssEvaluated = false;
	};
	/** Preserves lifecycle deferral without publishing incomplete vendor output. */
	[[nodiscard]] FidelityFX::UpscaleResult DispatchSubmitStageFoveatedVendorEye(UpscaleMethod a_upscaleMethod, uint32_t eyeIndex, uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, bool protectPostProcessInput, ID3D11Resource* outputResource = nullptr, ID3D11UnorderedAccessView* outputUAV = nullptr, UINT submitSourceSubresource = 0, const D3D11_BOX* submitSourceBox = nullptr, NeuralCenterPhase neuralCenterPhase = NeuralCenterPhase::Disabled, bool neuralEyeApplied = false, NeuralCenterDispatchResult* neuralResult = nullptr, bool neuralDirectCommit = false, bool neuralDirectOutputMayNeedRestore = false, NeuralRendering::RendererApplyArgs* neuralBatchArgs = nullptr, uint32_t neuralSourceFrame = std::numeric_limits<uint32_t>::max(), uint64_t neuralGeneration = 0);
	struct FoveatedEyeDispatchParams
	{
		uint32_t inputWidthPerEye = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidthPerEye = 0;
		uint32_t outputHeight = 0;
		float centerScale = 1.0f;
		float centerHorizontalScale = 1.0f;
		float centerBlendFeather = 0.0f;
		bool usePeripheryTAA = false;
		bool usePeripheryTAAProfile = false;
		bool visualizeMask = false;
		bool resetPeripheryTAA = false;
		uint32_t peripheryTAAHistoryReadIndex = 0;
		uint32_t peripheryTAAHistoryWriteIndex = 0;
		ID3D11ShaderResourceView* peripherySourceSRV = nullptr;
		uint32_t peripherySourceWidth = 0;
		uint32_t peripherySourceHeight = 0;
		float peripherySourceScaleX = 1.0f;
		float peripherySourceScaleY = 1.0f;
		float peripherySourceOffsetX = 0.0f;
		float peripherySourceOffsetY = 0.0f;
		ID3D11Resource* centerColorInput = nullptr;
		ID3D11Resource* centerDepthInput = nullptr;
		ID3D11Resource* centerMotionVectorsInput = nullptr;
		ID3D11Resource* centerReactiveMaskInput = nullptr;
		ID3D11Resource* centerTransparencyMaskInput = nullptr;
		ID3D11UnorderedAccessView* outputUAV = nullptr;
		uint32_t centerColorInputBaseOffsetX = 0;
		uint32_t centerDepthInputBaseOffsetX = 0;
		uint32_t centerAuxInputBaseOffsetX = 0;
		UINT submitSourceSubresource = 0;
		D3D11_BOX submitSourceBox{};
		bool submitSourceBoxValid = false;
		bool centerAlreadyPrepared = false;
		bool neuralDirectCommit = false;
		uint32_t neuralSourceFrame = std::numeric_limits<uint32_t>::max();
		uint64_t neuralGeneration = 0;
		Streamline::DLSSViewportRole dlssViewportRole = Streamline::DLSSViewportRole::FoveatedCenter;
	};
	void ConfigureFoveatedPeripherySourceRegion(FoveatedEyeDispatchParams& params, const eastl::unique_ptr<Texture2D>& sourceTexture, uint32_t validWidth, uint32_t validHeight) const;
	FidelityFX::UpscaleResult DispatchFoveatedVendorEyeComposite(UpscaleMethod a_upscaleMethod, uint32_t eyeIndex, const FoveatedEyeDispatchParams& params, NeuralCenterDispatchResult* neuralResult = nullptr);
	FidelityFX::UpscaleResult DispatchSingleFoveatedVendorEye(UpscaleMethod a_upscaleMethod, uint32_t eyeIndex, ID3D11Resource* colorIn, ID3D11Resource* depthIn, ID3D11Resource* motionVectorsIn, ID3D11Resource* reactiveMaskIn, ID3D11Resource* transparencyMaskIn, uint32_t outputWidthPerEye, uint32_t outputHeight, uint32_t inputWidthPerEye, uint32_t inputHeight, float centerScale, float centerHorizontalScale, const float2& centerOffset, float centerFeather, uint32_t colorInputBaseOffsetX = 0, uint32_t depthInputBaseOffsetX = 0, uint32_t auxInputBaseOffsetX = 0, ID3D11UnorderedAccessView* outputUAV = nullptr, Streamline::DLSSViewportRole dlssViewportRole = Streamline::DLSSViewportRole::FoveatedCenter, UINT submitSourceSubresource = 0, const D3D11_BOX* submitSourceBox = nullptr, bool compositeCenter = true, NeuralCenterPhase neuralCenterPhase = NeuralCenterPhase::Disabled, bool neuralEyeApplied = false, NeuralCenterDispatchResult* neuralResult = nullptr, bool neuralDirectCommit = false, bool neuralDirectOutputMayNeedRestore = false, NeuralRendering::RendererApplyArgs* neuralBatchArgs = nullptr, uint32_t neuralSourceFrame = std::numeric_limits<uint32_t>::max(), uint64_t neuralGeneration = 0);
	struct CharacterCompositeInputs
	{
		ID3D11ShaderResourceView* center = nullptr;
		ID3D11ShaderResourceView* baseline = nullptr;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mask;
		NeuralRendering::ComputeSubrect maskSupport{};
		bool providerBlending = false;
	};
	/** Admits full C output replacement overlap; staged validation never allocates. */
	bool EnsureReducedResolutionNeuralSelected(uint32_t eye, ID3D11Resource* source, uint32_t width, uint32_t height, bool validateStaged = false);
	/** Allocates private C output roles before evaluation; selected outputs require renderer completion. */
	bool PrepareReducedResolutionNeuralOutputTarget(uint32_t eye, NeuralRendering::RendererApplyArgs& args, bool fuseSelection);
	/** Builds a complete low-resolution candidate before DLSS consumes either eye. */
	bool PrepareReducedResolutionNeuralOutput(uint32_t eye, const NeuralRendering::RendererApplyArgs& args);
	/** Prepares a private mono C candidate; failure leaves the original DLSS input untouched. */
	bool PrepareFlatReducedResolutionNeuralInput(ID3D11Resource* color, ID3D11Resource* depth,
		ID3D11Resource* motion, NeuralStereoRouteSnapshot& route) noexcept;
	/** Resolves immutable staged character-isolation inputs for one eye. */
	bool ResolveCharacterCompositeInputs(
		uint32_t a_eyeIndex,
		Streamline::DLSSViewportRole a_viewportRole,
		uint32_t a_frame,
		uint32_t a_sourceWorldFrame,
		uint64_t a_generation,
		uint32_t a_width,
		uint32_t a_height,
		ID3D11ShaderResourceView* a_centerOutput,
		CharacterCompositeInputs& a_result) noexcept;
	/** Resolves submit-float character isolation without requiring non-float staging. */
	bool ResolveSubmitCharacterCompositeInputs(
		uint32_t a_eyeIndex,
		uint32_t a_frame,
		uint32_t a_sourceWorldFrame,
		uint64_t a_generation,
		uint32_t a_width,
		uint32_t a_height,
		ID3D11ShaderResourceView* a_baseline,
		CharacterCompositeInputs& a_result) noexcept;
	FidelityFX::UpscaleResult DispatchFoveatedVendorCenterStereo(UpscaleMethod a_upscaleMethod, const std::array<FoveatedEyeDispatchParams, 2>& params, bool a_neuralRouteAllowed, bool& neuralPairApplied, std::array<NeuralCenterDispatchResult, 2>* neuralResults = nullptr) noexcept;
	struct FinalLdrNeuralEyeTarget
	{
		ID3D11Resource* resource = nullptr;
		ID3D11UnorderedAccessView* uav = nullptr;
		UINT subresource = 0;
		uint32_t baseOffsetX = 0;
	};
	struct FinalLdrNeuralResult
	{
		uint32_t preparedEyeMask = 0;
		uint32_t attemptedEyeMask = 0;
		uint32_t appliedEyeMask = 0;
		uint32_t committedEyeMask = 0;
		uint32_t bypassedEyeMask = 0;
		bool bypassedNoCharacters = false;
	};
	/** Effective requested insertion without mutating the render-thread frame latch. */
	NeuralRendering::InsertionPoint GetNeuralRenderingInsertionPoint() const noexcept;
	NeuralRendering::InsertionPoint GetLatchedNeuralRenderingInsertionPoint() noexcept;
	bool TryClaimNeuralRenderingRoute(NeuralStereoRouteRole a_role) noexcept;
	bool IsNeuralRenderingInsertionTransitionBlocked() const noexcept;
	/** Optional texture work must yield to renderer recovery and replacement allocations. */
	bool IsTextureStreamingTransitionActive() const noexcept;
	/** Apply a finalized pair, optionally preparing and publishing a private main framebuffer transaction. */
	bool ApplyFinalLdrNeuralStereo(
		NeuralStereoRouteRole a_role,
		const std::array<FinalLdrNeuralEyeTarget, 2>& a_targets,
		uint32_t a_inputWidthPerEye,
		uint32_t a_inputHeight,
		uint32_t a_outputWidthPerEye,
		uint32_t a_outputHeight,
		uint64_t a_generation,
		uint32_t a_neuralSourceFrame,
		FinalLdrNeuralResult& a_result,
		NeuralRendering::FramebufferTransaction* a_mainTransaction = nullptr) noexcept;
	/** Prepares current raw guides and the shared region plan for a full-resolution NR pass. */
	bool PrepareFullResolutionNeuralInputs(uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight,
		NeuralStereoRouteRole a_role, uint32_t a_sourceWorldFrame, uint64_t a_generation);
	/** Freezes full-mode guides before the engine replaces raw depth with upscaled depth. */
	void PrepareMainFullResolutionNeuralFrame() noexcept;
	void ApplyMainFinalLdrNeuralStereo() noexcept;
	void FinalizeMainFinalLdrNeuralPresentation() noexcept;
	bool DispatchFoveatedPeripheryPass(ID3D11ShaderResourceView* sourceSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t sourceWidth, uint32_t sourceHeight, uint32_t outputWidth, uint32_t outputHeight, uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight, float centerScale, float centerHorizontalScale, bool keepBindingsBound = false, float sourceScaleX = 1.0f, float sourceScaleY = 1.0f, float sourceOffsetX = 0.0f, float sourceOffsetY = 0.0f, float centerOffsetX = 0.0f, float centerOffsetY = 0.0f, bool visualizeMask = false, uint32_t eyeIndex = 0);
	/** Returns true only after issuing the history write and releasing its compute bindings. */
	[[nodiscard]] bool DispatchPeripheryTAAPass(ID3D11ShaderResourceView* currentColorSRV, ID3D11ShaderResourceView* currentDepthSRV, ID3D11ShaderResourceView* currentMotionVectorSRV,
		ID3D11ShaderResourceView* currentReactiveSRV, ID3D11ShaderResourceView* currentTransparencySRV, ID3D11ShaderResourceView* historyColorSRV,
		ID3D11ShaderResourceView* historyVelocitySRV, ID3D11ShaderResourceView* historyLockSRV, ID3D11UnorderedAccessView* outputColorUAV, ID3D11UnorderedAccessView* outputHistoryColorUAV,
		ID3D11UnorderedAccessView* outputVelocityUAV, ID3D11UnorderedAccessView* outputLockUAV, ID3D11ShaderResourceView* tileListSRV, uint32_t tileCount,
		uint32_t inputWidth, uint32_t inputHeight,
		uint32_t outputWidth, uint32_t outputHeight, const FoveatedRegionPlan::Rect& historyRect, uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight,
		const float4x4& currentViewProjInverse, const float4x4& previousViewProj, const float4& currentCameraPosAdjust, const float4& previousCameraPosAdjust,
		bool resetHistory, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY,
		float inputTextureScaleX = 1.0f, float inputTextureScaleY = 1.0f, float inputTextureOffsetX = 0.0f, float inputTextureOffsetY = 0.0f);
	/** Ends the setup preview and discards unapplied coverage edits without changing the fitted mask. */
	void EndFoveatedMaskVisualization();
	bool IsFoveatedMaskVisualizationEnabled(UpscaleMethod a_upscaleMethod) const;
	/** Composites the configured mask over the freshly copied eye image. */
	bool DispatchFoveatedMaskVisualization(uint32_t a_eyeIndex, uint32_t a_inputWidth, uint32_t a_inputHeight);
	/** Approximate per-eye fractions of the rendered image for the selected mask profile. */
	std::array<FoveatedMaskVisualization::Coverage, 2> GetFoveatedMaskCoverage() const;
	/** Draw a complete native HDR preview; false retains ordinary vendor upscaling. */
	bool TryDrawMainFoveatedMaskVisualization(bool a_allowResourceCreation);
	bool DispatchFoveatedSpatialComposite(ID3D11ShaderResourceView* peripherySRV, ID3D11ShaderResourceView* centerSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t peripherySourceWidth, uint32_t peripherySourceHeight, uint32_t outputWidth, uint32_t outputHeight, const FoveatedDispatchRect& centerRect, float peripherySourceScaleX, float peripherySourceScaleY, float peripherySourceOffsetX, float peripherySourceOffsetY, float centerScale, float centerHorizontalScale, const float2& centerOffset, float centerFeather);
	bool DispatchFoveatedBlendPass(ID3D11ShaderResourceView* centerSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t outputWidthPerEye, uint32_t outputHeight, const FoveatedDispatchRect& rect, const FoveatedRegionPlan::Rect& visibleOutput, float centerScale, float centerHorizontalScale, const float2& centerOffset, float centerFeather, uint32_t targetOffsetX = 0, ID3D11ShaderResourceView* baselineCenterSRV = nullptr, ID3D11ShaderResourceView* characterMaskSRV = nullptr, uint32_t finalLdrColorMode = 0, bool forceFullImage = false, const NeuralRendering::ComputeSubrect* characterMaskSupport = nullptr, bool providerBlending = false);

	/**
	 * @brief Resolves the DLSS output into the main render target after upscaling.
	 *
	 * Runs in HDR space before tonemapping. Applies the selected sharpening pass when enabled,
	 * otherwise copies a successfully produced intermediate without altering it.
	 */
	void ApplySharpening();

	static void TimerSleepQPC(int64_t targetQPC, int64_t frequency);

	void FrameLimiter();

	static double GetRefreshRate(HWND a_window);

	// Unified interface methods - external code should use these instead of direct access
	void LoadUpscalingSDKs();  // Loads all SDKs at once
	void SetUIBuffer();
	HANDLE GetFrameLatencyWaitableObject() const;

	// Backend interface methods
	bool IsBackendInitialized() const;
	bool CheckBackendFeatures(IDXGIAdapter* adapter);
	bool UpgradeBackendInterface(void** ppInterface);
	bool SetBackendD3DDevice(ID3D11Device* device);
	bool PostBackendDevice();

	// Module availability methods
	bool HasFrameGenModule() const;

	/** @brief Loads and resolves the unconditional Interior/Exterior CSX rows from VRFpsStabilizer.ini. */
	bool LoadVRFpsStabilizerConfig(VRFpsStabilizerConfig& a_config, std::string& a_error) const;
	/** @brief Persists the editable stabilizer profile while preserving unrelated INI content. */
	bool SaveVRFpsStabilizerConfig(const VRFpsStabilizerConfig& a_config, std::string_view a_originalIni, std::string& a_error) const;
	/** @return A synchronized snapshot of the startup or most recently reloaded profile configuration. */
	VRFpsStabilizerConfig GetVRFpsStabilizerSessionConfig() const;
	/** Refresh profile reconciliation after the external Stabilizer reload returns. */
	bool RefreshVRFpsStabilizerSessionConfig(std::string& a_error);
	/** @return True when the session configuration automatically owns save-load profile reconciliation. */
	bool IsVRFpsStabilizerSyncActive() const;

	// Proxy interface methods
	void SetProxyD3D11Device(ID3D11Device* device);
	void SetProxyD3D11DeviceContext(ID3D11DeviceContext* context);
	bool TryBeginProxyCreation() noexcept;
	void CreateProxySwapChain(
		IDXGIAdapter* adapter,
		DXGI_SWAP_CHAIN_DESC backendSwapChainDesc,
		DXGI_SWAP_CHAIN_DESC publicSwapChainDesc);
	void CreateProxyInterop();
	IDXGISwapChain* GetProxySwapChain();
	bool ResetProxyCreationState() noexcept;
	bool IsOpenCompositeUpscalingBlocked(bool a_forceRefresh = false) const;
	void ClearVRDirectUpscaledEyeOutput(uint32_t eyeIndex, ID3D11UnorderedAccessView* colorUAV, ID3D11ShaderResourceView* depthSRV,
		uint32_t depthWidthPerEye, uint32_t depthHeight, uint32_t colorWidthPerEye, uint32_t colorHeight, uint32_t colorOffsetX = 0);

private:
	/** Preserves capture wrapping through the verified VR device-creation import thunk. */
	bool InstallRenderDocDeviceCreationBridge();
	bool menuInterfaceHookInstalled = false;
	void SetNeuralExecutionContext(NeuralRendering::RendererApplyArgs& a_args,
		const UpscalingDLSS::ViewportCrop& a_dlssCrop, const std::array<uint32_t, 2>& a_colorOrigin,
		const std::array<uint32_t, 2>& a_guideOrigin) noexcept;
	/** NR's own menu warns only after a FOV + TAA fallback in this enabled session. */
	void DrawNeuralRenderingFovWarning(bool a_neuralRenderingMenu) const;
	/** Keeps runtime rejection and recovery visible while the NR master is off. */
	void DrawFovSettingsLink() const;
	void DrawNeuralRenderingMasterControl(bool a_showDiagnostics);
	void DrawNeuralRenderingCropControl(bool a_showDiagnostics);
	bool neuralRenderingReplacedFovTaa = false;
	std::once_flag upscalingSDKLoadOnce;
	std::atomic_bool frameGenerationPrepared{ false };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic<VRMainPassDispatchStage> vrMainPassDispatchLastStage{ VRMainPassDispatchStage::None };
	std::atomic_uint32_t vrMainPassDispatchLastFrame{ 0 };
	std::atomic_uint64_t vrMainPassDispatchCallCount{ 0 };
	std::atomic_uint64_t vrMainPassEncodeAttemptCount{ 0 };
	std::atomic_uint64_t vrMainPassEncodeSuccessCount{ 0 };
	std::atomic_uint64_t vrMainPassVendorResetBlockedCount{ 0 };
	std::atomic_uint64_t vrMainPassFidelityAttemptCount{ 0 };
	std::atomic_uint64_t vrMainPassFidelitySuccessCount{ 0 };
	mutable std::atomic_uint64_t vrNativeRestorePreparationRejectMask{ 0 };
	mutable std::atomic_uint32_t vrNativeRestorePreparationRejectFrame{ 0 };
	mutable std::atomic_uint64_t vrNativeRestorePreparationRejectCycle{ 0 };
	std::atomic<VRNativeRestoreCommitDiagnosticOutcome> vrNativeRestoreCommitOutcome{
		VRNativeRestoreCommitDiagnosticOutcome::NotAttempted
	};
	std::atomic_uint32_t vrNativeRestoreCommitFrame{ 0 };
	std::atomic_uint64_t vrNativeRestoreCommitCycle{ 0 };
	std::atomic_uint64_t vrNativeRestoreCommitAttemptCount{ 0 };
	std::atomic_uint64_t vrNativeRestoreCommitSuccessCount{ 0 };
	void RecordVRMainPassDispatchStage(VRMainPassDispatchStage a_stage, uint32_t a_frame) noexcept;
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
	static constexpr std::size_t kNeuralPassTelemetryFrameCount = 4;
	static constexpr std::size_t kNeuralRouteCount =
		static_cast<std::size_t>(NeuralStereoRouteRole::Count);
	static constexpr std::size_t kNeuralEyeCount = 2;
	static constexpr std::size_t kNeuralPhysicalPassCount =
		static_cast<std::size_t>(NeuralPhysicalPass::Count);
	struct NeuralPassTelemetryFrame
	{
		bool valid = false;
		uint32_t frame = 0;
		std::array<std::array<std::array<uint32_t, kNeuralPhysicalPassCount>, kNeuralEyeCount>, kNeuralRouteCount> attempts{};
		std::array<std::array<std::array<uint32_t, kNeuralPhysicalPassCount>, kNeuralEyeCount>, kNeuralRouteCount> successes{};
	};
	[[nodiscard]] NeuralPassTelemetryFrame GetNeuralPassTelemetry(
		uint32_t a_frame) const noexcept;
	void PublishNeuralSubmitCycleSnapshot(uint64_t a_compositorCycle, uint32_t a_frame) noexcept;
	void PopulateNeuralRoutePassTelemetry(NeuralStereoRouteSnapshot& a_snapshot) const noexcept;
	void PublishNeuralStereoRouteSnapshot(const NeuralStereoRouteSnapshot& a_snapshot) noexcept;
	mutable std::mutex neuralPassTelemetryMutex;
	UpscalingTelemetry::FrameTelemetryRing<
		NeuralPassTelemetryFrame,
		kNeuralPassTelemetryFrameCount>
		neuralPassTelemetryFrames;
	mutable std::mutex neuralStereoRouteSnapshotMutex;
	mutable std::mutex neuralCaptureMutex;
	std::array<NeuralCaptureRecord, 2> neuralCaptureBeginnings{};
	NeuralCaptureRecord neuralCaptureCamera{};
	std::array<std::shared_ptr<const NeuralCaptureRecord>, 2> neuralCaptureRecords{};
	struct NeuralCapturePublicationKey
	{
		uint64_t transaction = 0, publication = 0;
		bool operator==(const NeuralCapturePublicationKey&) const = default;
	};
	mutable Util::CaptureRetention<NeuralCapturePublicationKey, std::shared_ptr<const NeuralCaptureRecord>> neuralExecutionRetention;
	std::uint64_t neuralCaptureConfigurationEpoch = 0;
	Settings neuralCaptureConfigurationSettings{};
	uint64_t neuralCaptureConfigurationColorRevision = 0;
	std::atomic_uint64_t neuralCaptureEvidenceFailures{ 0 };
	void BeginNeuralCaptureFrame(NeuralStereoRouteRole a_role, uint32_t a_frame, uint64_t a_cycle = 0) noexcept;
	void SetNeuralCaptureExecutionContext(NeuralRendering::RendererApplyArgs& a_args,
		const UpscalingDLSS::ViewportCrop& a_dlssCrop, const std::array<uint32_t, 2>& a_colorOrigin,
		const std::array<uint32_t, 2>& a_guideOrigin) noexcept;
	Util::PassTimingHandle CaptureNeuralStage(NeuralStereoRouteRole a_role, uint32_t a_eye,
		uint32_t a_frame, uint32_t a_sourceWorldFrame, uint64_t a_generation, const char* a_name,
		std::optional<uint64_t> a_dirtyPixels = {}, std::optional<uint64_t> a_copiedLogicalBytes = {}) noexcept;
	void RecordNeuralStageWork(const Util::PassTimingHandle& a_capture, uint64_t a_pixels,
		std::optional<uint64_t> a_copiedLogicalBytes = {}) noexcept;
	void RecordNeuralCaptureRoute(const NeuralStereoRouteSnapshot& a_route) noexcept;
	void PinNeuralCapturePresentation(VRRenderScalePresentationObservation& a_observation, ID3D11Texture2D* a_output) const noexcept;
	static nlohmann::json SerializeNeuralCaptureRecord(const NeuralCaptureRecord& a_record);
	NeuralSubmitCycleSnapshot latestNeuralSubmitCycleSnapshot{};
	uint64_t neuralStereoRouteSnapshotSequence = 0;
	std::array<NeuralStereoRouteSnapshot, 2> neuralStereoRouteSnapshots{
		NeuralStereoRouteSnapshot{ .role = NeuralStereoRouteRole::Main },
		NeuralStereoRouteSnapshot {.role = NeuralStereoRouteRole::Submit }
	};
#else
	void BeginNeuralCaptureFrame(NeuralStereoRouteRole, uint32_t, uint64_t = 0) noexcept {}
	Util::PassTimingHandle CaptureNeuralStage(NeuralStereoRouteRole, uint32_t,
		uint32_t, uint32_t, uint64_t, const char*,
		std::optional<uint64_t> = {}, std::optional<uint64_t> = {}) noexcept { return {}; }
	void RecordNeuralStageWork(const Util::PassTimingHandle&, uint64_t,
		std::optional<uint64_t> = {}) noexcept {}
	void PinNeuralCapturePresentation(VRRenderScalePresentationObservation&, ID3D11Texture2D*) const noexcept {}
	void PublishNeuralSubmitCycleSnapshot(uint64_t, uint32_t) noexcept {}
	void PublishNeuralStereoRouteSnapshot(const NeuralStereoRouteSnapshot&) noexcept {}
#endif
	struct NeuralSubmitPairBoundaryState
	{
		uint64_t token = 0;
		uint64_t compositorCycle = 0;
		uint32_t frame = 0;
		uint32_t threadId = 0;
		uintptr_t sourceIdentity = 0;
		vr::EVRSubmitFlags flags = vr::Submit_Default;
		bool active = false;
	};
	mutable std::mutex neuralSubmitPairBoundaryMutex;
	NeuralSubmitPairBoundaryState neuralSubmitPairBoundaryState{};
	uint64_t neuralSubmitPairBoundarySequence = 0;

	enum class VRPostLoadCompositorHoldState : uint32_t
	{
		Idle,
		Armed,
		Holding,
		ReleaseScheduled,
		Completed
	};

	enum class VRPostLoadCompositorHoldRoute : uint32_t
	{
		None,
		MainMenuLoad,
		InGameLoad,
		RenderTransition
	};

	struct VRPostLoadHMDMaskRepairEvidence
	{
		std::atomic<uint64_t> eyeMaskState{ 0 };
		std::array<std::atomic<uintptr_t>, 2> textureIdentity{};
		std::array<std::atomic<uint32_t>, 2> method{};
		std::array<std::atomic<uint32_t>, 2> generation{};
	};

	void InitializeVRFpsStabilizerSessionConfig() const;
	mutable std::once_flag vrFpsStabilizerSessionConfigOnce;
	mutable std::mutex vrFpsStabilizerSessionConfigMutex;
	mutable VRFpsStabilizerConfig vrFpsStabilizerSessionConfig{};
	struct VRRenderScaleRuntimeOptionsSnapshot
	{
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		bool fsr4RuntimeEnabled = false;
	};
	std::optional<VRRenderScaleProfileSnapshot> GetStableVRRenderScaleRuntimeProfile() const;
	std::optional<VRRenderScaleProfileSnapshot> GetGuardedNativeStabilizationProfile() const;
	static VRVendorRelatchPolicy::NativeResolutionPlanKey GetNativeResolutionPlanKey(
		const std::optional<VRRenderScaleProfileSnapshot>& a_guardedNative) noexcept;
	void RefreshRuntimeResolutionState(const std::optional<VRRenderScaleProfileSnapshot>& a_guardedNative);
	void RefreshRuntimeResolutionPlan(const std::optional<VRRenderScaleProfileSnapshot>& a_guardedNative);
	std::optional<VRRenderScaleRuntimeOptionsSnapshot> GetVRRenderScaleRuntimeOptions() const;
	std::atomic<bool> vrRenderScaleStableRuntimeProfileAuthoritative{ false };
	std::atomic<uint32_t> vrRenderScaleLastOutOfMemoryFailureFrame{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackStartFrame{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackLastFrame{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackRecoveryFrame{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackMethod{ static_cast<uint32_t>(UpscaleMethod::kNONE) };
	std::atomic<uint32_t> submitStageBoundsFallbackGeneration{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackActualWidth{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackActualHeight{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackExpectedWidth{ 0 };
	std::atomic<uint32_t> submitStageBoundsFallbackExpectedHeight{ 0 };
	std::atomic_bool vrInitialLoadPresentationProtectionActive{ false };
	std::atomic<uint32_t> vrPostLoadCompositorHoldState{
		static_cast<uint32_t>(VRPostLoadCompositorHoldState::Idle)
	};
	std::atomic<uint32_t> vrPostLoadCompositorHoldRoute{
		static_cast<uint32_t>(VRPostLoadCompositorHoldRoute::None)
	};
	std::atomic<uint64_t> vrPostLoadCompositorHoldLoadingSerial{ 0 };
	// A hard presentation deadline requests cancellation only while the queued
	// replacement is still pre-mutation. Hold epoch is the authoritative owner;
	// LoadingMenu serial can legitimately be zero when PreLoadGame arms first.
	std::atomic<uint64_t> vrPostLoadCompositorDeadlineFallbackHoldEpoch{ 0 };
	std::atomic<uint64_t> vrPostLoadCompositorDeadlineFallbackLoadingSerial{ 0 };
	std::atomic<uint64_t> vrPostLoadCompositorDeadlineFallbackStartTickMs{ 0 };
	// Exact one-shot successor used only when the hard deadline cannot truthfully
	// retain the previous physical contract. Transition epoch is the publication
	// token; the payload is immutable while that token is nonzero and is fully
	// overwritten before any later publisher releases a new token. Creator entry
	// transfers liveness to the post-mutation serialization watchdog.
	std::atomic_bool vrRenderScalePreMutationNativeFallbackAdmissionActive{ false };
	std::atomic<uint64_t> vrRenderScalePreMutationNativeFallbackHoldEpoch{ 0 };
	std::atomic<uint64_t> vrRenderScalePreMutationNativeFallbackLoadingSerial{ 0 };
	std::atomic<uint64_t> vrRenderScalePreMutationNativeFallbackRecoveryEpoch{ 0 };
	std::atomic<uint64_t> vrRenderScalePreMutationNativeFallbackStartTickMs{ 0 };
	std::atomic<uint64_t> vrRenderScalePreMutationNativeFallbackTransitionEpoch{ 0 };
	std::atomic_bool vrPostLoadCompositorHoldLoadingMenuClosed{ false };
	std::atomic<uint32_t> vrPostLoadCompositorHoldStartFrame{ 0 };
	std::atomic<uint64_t> vrPostLoadCompositorHoldStartTickMs{ 0 };
	std::atomic<uint32_t> vrPostLoadCompositorHoldReleaseFrame{ 0 };
	std::atomic<uint32_t> vrPostLoadCompositorHoldReleaseMethod{
		static_cast<uint32_t>(UpscaleMethod::kNONE)
	};
	std::atomic<uint32_t> vrPostLoadCompositorHoldReleaseGeneration{ 0 };
	std::atomic_bool vrPostLoadCompositorHoldReleaseSubmitStage{ false };
	// Exact mutation owner captured when a coherent stereo release is scheduled.
	// An older accepted pair must never clear a newer physical mutation chain.
	std::atomic<uint64_t> vrPostLoadCompositorHoldReleaseMutationEpoch{ 0 };
	std::atomic<uint32_t> vrPostLoadCompositorHoldCandidateMethod{
		static_cast<uint32_t>(UpscaleMethod::kNONE)
	};
	std::atomic<uint32_t> vrPostLoadCompositorHoldCandidateGeneration{ 0 };
	std::atomic_bool vrPostLoadCompositorHoldCandidateSubmitStage{ false };
	std::array<std::atomic<uintptr_t>, 2> vrPostLoadCompositorHoldCandidateTextureIdentity{};
	std::atomic<uint32_t> vrPostLoadCompositorHoldCandidateTextureFormat{
		static_cast<uint32_t>(DXGI_FORMAT_UNKNOWN)
	};
	std::atomic<uint32_t> vrPostLoadCompositorHoldCandidateColorSpace{
		static_cast<uint32_t>(vr::ColorSpace_Auto)
	};
	std::atomic<uint64_t> vrPostLoadCompositorHoldCandidateEyeMaskState{ 0 };
	std::atomic<uint32_t> vrPostLoadCompositorHoldCandidateStableFrame{ 0 };
	std::atomic<uint32_t> vrPostLoadCompositorHoldCandidateStableFrameCount{ 0 };
	VRPostLoadHMDMaskRepairEvidence vrPostLoadCompositorHoldFixedRepair{};
	VRPostLoadHMDMaskRepairEvidence vrPostLoadCompositorHoldSubmitRepair{};
	uint64_t vrPostLoadCompositorKeepaliveOccupiedCycleToken = 0;
	uint32_t vrPostLoadCompositorKeepaliveOccupiedEyeMask = 0;
	uint32_t vrPostLoadCompositorReleaseOccupiedEyeMask = 0;
	uint32_t vrPostLoadCompositorUnknownOccupiedEyeMask = 0;
	std::array<uint64_t, 2> vrPostLoadCompositorReleaseOccupiedEpoch{};
	uint32_t vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask = 0;
	uint32_t vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask = 0;
	std::atomic<uint64_t> vrPostLoadCompositorQuarantinedCycleToken{ 0 };
	std::atomic_bool vrPostLoadCompositorPrePoseCycleQuarantined{ false };
	std::atomic<uint64_t> vrPostLoadCompositorQuarantineDeadlineTickMs{ 0 };
	std::atomic_bool vrPostLoadCompositorCycleDrainPending{ false };
	uint64_t vrPostLoadCompositorInFlightCycleToken = 0;
	uint32_t vrPostLoadCompositorInFlightSubmitCount = 0;
	std::atomic<uint64_t> vrPostLoadCompositorHoldReleaseAttemptEyeMaskState{ 0 };
	std::atomic<uint64_t> vrPostLoadCompositorHoldReleasedEyeMaskState{ 0 };
	std::atomic<uint64_t> vrPostLoadCompositorHoldEpoch{ 0 };
	bool vrInitialSaveLoadHold = false;  // Protected by vrPostLoadCompositorHoldMutex.
	std::atomic<uint64_t> vrStartupRenderScaleActivationEpoch{ 0 };
	struct ReleasedStartupMask
	{
		uint64_t transitionEpoch = 0;
		uint64_t loadingSerial = 0;
		uint32_t generation = 0;
	};
	ReleasedStartupMask vrReleasedStartupMask;  // Protected by vrPostLoadCompositorHoldMutex.
	VRVendorRelatchPolicy::StartupDestination vrStartupDestination;
	void ObserveVRStartupDestination();
	[[nodiscard]] bool IsVRStartupWorldReady(uint64_t a_epoch, uint64_t a_loadingSerial) const;
	[[nodiscard]] bool IsVRStartupActivationSafe(uint64_t a_epoch) const;
	[[nodiscard]] bool CanContinueVRStartupSubmitMasks() const;
	[[nodiscard]] uint64_t GetVRStartupActivationBudgetMs(uint64_t a_transitionEpoch) const noexcept;
	std::atomic<uint64_t> vrPostLoadCompositorHoldAwaitingSyncEpoch{ 0 };
	// The game-owned black FaderMenu remains at the first fade-in frame until
	// the compositor has accepted one coherent stereo destination pair. Unlike
	// the keepalive texture, this pauses Skyrim's fade clock so the normal
	// fade-in is not consumed behind CSX's render-transition protection.
	std::atomic<uint64_t> vrPostLoadFaderHoldEpoch{ 0 };
	// Bind the UI-clock hold to the same LoadingMenu owner as the compositor
	// cover. A zero serial is retained only for the startup path which can arm
	// before LoadingMenu has published its first serial.
	std::atomic<uint64_t> vrPostLoadFaderHoldLoadingSerial{ 0 };
	std::atomic<uint32_t> vrPostLoadFaderFrozenCurrentTime{
		std::numeric_limits<uint32_t>::max()
	};
	std::atomic<uint32_t> vrPostLoadFaderCurrentTimeOffset{ 0 };
	winrt::com_ptr<ID3D11Texture2D> vrPostLoadCompositorKeepaliveTexture;
	winrt::com_ptr<ID3D11Device> vrPostLoadCompositorKeepaliveDevice;
	std::atomic<bool> vrPostLoadRecoveryLivenessCueActive{ false };
	std::atomic<uint64_t> vrPostLoadRecoveryLivenessCueActivationCount{ 0 };
	std::atomic<uint64_t> vrPostLoadRecoveryLivenessCueLastActivationTickMs{ 0 };
	std::atomic<uint64_t> vrPostLoadRecoveryLivenessCueLastActivationHoldEpoch{ 0 };
	std::atomic<uint64_t> vrPostLoadRecoveryLivenessCueLastActivationCycleToken{ 0 };
	std::atomic<uint32_t> vrPostLoadRecoveryLivenessCueLastActivationColorSpace{
		static_cast<uint32_t>(vr::ColorSpace_Auto)
	};
	uint64_t vrPostLoadRecoveryLivenessCueCachedHoldEpoch = 0;
	uint64_t vrPostLoadRecoveryLivenessCueCachedCycleToken = 0;
	bool vrPostLoadRecoveryLivenessCueCachedActive = false;
	float vrPostLoadRecoveryLivenessCueCachedLinearIntensity = 0.0f;
	mutable std::mutex vrPostLoadCompositorHoldMutex;
	std::mutex vrPostLoadCompositorRepairMutex;

	void ArmSubmitStageVendorResumeCooldown(uint32_t a_currentFrame, bool a_proofDrivenRelease = false, const VRRenderScaleOwnedReleaseReceipt* a_ownedRelease = nullptr);
	void ClearSubmitStageVendorResumeCooldown();
	void ClearSubmitStageVendorResumeStability();
	[[nodiscard]] VRPostLoadCompositorHoldRoute ResolveVRPostLoadCompositorHoldRoute(
		bool a_initialProcessSaveLoad) const;
	bool ArmVRPostLoadCompositorHold(
		bool a_awaitingStabilizerSync = false,
		bool a_beginLoadProtection = false,
		VRPostLoadCompositorHoldRoute a_route =
			VRPostLoadCompositorHoldRoute::None,
		uint64_t a_loadingSerial = 0,
		uint64_t a_expectedIdleEpoch = 0);
	void ArmVRRenderTransitionCompositorCover(
		uint64_t a_loadingSerial,
		const char* a_reason);
	[[nodiscard]] bool IsVRPostLoadCompositorHoldOwnedByLoadingSerial(
		uint64_t a_loadingSerial) const noexcept;
	void NotifyVRPostLoadCompositorLoadingMenuOpened(uint64_t a_loadingSerial);
	void NotifyVRPostLoadCompositorLoadingMenuClosed(
		uint64_t a_loadingSerial, std::optional<uint32_t> a_closeFrame = std::nullopt);
	void CompleteVRLoadingMenuCloseOutsideLocks(VRVendorRelatchPolicy::LoadingMenuClose a_close);
	[[nodiscard]] static uint64_t GetVRPostLoadCompositorHoldSoftDeadlineMilliseconds(
		VRPostLoadCompositorHoldRoute a_route) noexcept;
	[[nodiscard]] static uint64_t GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(
		VRPostLoadCompositorHoldRoute a_route) noexcept;
	void ObserveVRFaderMessage(const RE::UIMessage& a_message);
	[[nodiscard]] bool ShouldFreezeVRLoadingFadeInLocked();
	[[nodiscard]] uint32_t ResolveVRLoadingFadeCurrentTime(
		uint32_t a_currentTime,
		bool& a_freezeAdvance);
	void ResetVRLoadingFadeClockLocked();
	void ReleaseVRLoadingFadeInHoldLocked(const char* a_reason);
	void ResetVRPostLoadCompositorHold();
	/// Reset presentation protection while the compositor-hold mutex is owned.
	void ResetVRPostLoadPresentationProtectionLocked();
	void ResetVRPostLoadCompositorHoldLocked(
		VRPostLoadCompositorHoldState a_finalState =
			VRPostLoadCompositorHoldState::Idle);
	void QuarantineVRPostLoadCompositorCycleLocked(uint64_t a_compositorCycleToken);
	void FinishVRInitialLoadPresentationProtectionLocked(
		bool a_preservePublishedQuarantine = false);
	void FinishVRInitialLoadPresentationProtectionPhysicalLocked(
		bool a_preservePublishedQuarantine = false);
	bool PrepareVRPostLoadCompositorKeepaliveLocked(
		const vr::Texture_t* a_candidateTexture,
		const vr::VRTextureBounds_t* a_candidateBounds,
		uint64_t a_compositorCycleToken,
		VRPostLoadCompositorKeepaliveSubmission& a_submission);
	bool PrepareVRCompositorKeepaliveSubmissionLocked(
		const vr::Texture_t* a_candidateTexture,
		const vr::VRTextureBounds_t* a_candidateBounds,
		uint64_t a_compositorCycleToken,
		vr::Texture_t& a_texture,
		vr::VRTextureBounds_t& a_bounds,
		winrt::com_ptr<ID3D11Texture2D>& a_lifetime,
		winrt::com_ptr<ID3D11UnorderedAccessView>* a_clearedUAV = nullptr);
	bool ClearVRCompositorCandidateKeepaliveLocked(
		ID3D11Texture2D* a_candidateTexture,
		vr::EColorSpace a_colorSpace,
		uint64_t a_compositorCycleToken,
		winrt::com_ptr<ID3D11UnorderedAccessView>* a_clearedUAV);
	bool TryRepairVRPostLoadFixedCompositorCandidate(
		ID3D11Texture2D* a_candidateTexture,
		const D3D11_TEXTURE2D_DESC& a_candidateDesc,
		UpscaleMethod a_runtimeMethod,
		uint32_t a_currentFrame,
		uint32_t a_expectedRenderWidth,
		uint32_t a_expectedRenderHeight);
	bool DispatchHMDMaskClear(ID3D11UnorderedAccessView* colorUAV, ID3D11ShaderResourceView* depthSRV,
		uint32_t depthWidth, uint32_t depthHeight, uint32_t colorWidth, uint32_t colorHeight,
		uint32_t depthOffsetX, uint32_t colorOffsetX, uint32_t depthOffsetY = 0, uint32_t colorOffsetY = 0,
		bool a_verifyBindings = false, bool a_finalDispatch = false);
	void TryPromoteVRRenderScaleSubmitStageContract(uint32_t a_currentFrame, uint64_t a_compositorCycleToken, uint32_t a_eyeIndex, bool a_stableCandidate, UpscaleMethod a_upscaleMethod, uint32_t a_generation, uint32_t a_inputWidth, uint32_t a_inputHeight, uint32_t a_outputWidth, uint32_t a_outputHeight, bool a_stabilizerDoorHandoff);
	void ServiceSubmitStageVendorResumePromotion(uint64_t a_compositorCycleToken);
	void RecordSubmitStageBoundsFallback(UpscaleMethod a_upscaleMethod, uint32_t a_currentFrame, uint32_t a_generation, uint32_t a_actualWidth, uint32_t a_actualHeight, uint32_t a_expectedWidth, uint32_t a_expectedHeight);
	void ClearSubmitStageBoundsFallbackWatchdog();
	void ServiceSubmitStageBoundsFallbackWatchdog(bool a_forceRecovery = false);
	void ArmSubmitStageFoveatedVendorRetryBackoff(uint32_t a_currentFrame, UpscaleMethod a_upscaleMethod) noexcept;
	void ClearSubmitStageFoveatedVendorRetryBackoff();
	void ClearVRFSRRelatchDrainGuard();
	bool ClearVRRenderScalePhysicalMutation(uint64_t a_expectedMutationEpoch = 0);
	bool ClearVRRenderScalePhysicalMutationLocked(
		uint64_t a_expectedMutationEpoch);
	bool ClearVRRenderScalePostMutationSerializationLocked(
		uint64_t a_expectedSerializationEpoch);
	bool TryRetireVRRenderScalePostMutationSerialization(
		uint64_t a_expectedSerializationEpoch = 0);
	bool TryRetireVRRenderScalePostMutationSerializationLocked(
		uint64_t a_expectedSerializationEpoch = 0);
	bool TransferVRRenderScalePostMutationOwner(
		uint64_t a_expectedSourceEpoch,
		uint64_t a_destinationEpoch,
		uint64_t a_expectedRecoveryEpoch);
	bool RecordVRRenderScalePostMutationProgress(
		uint64_t a_expectedSerializationEpoch,
		VRVendorRelatchPolicy::PostMutationProgressPhase a_phase);
	[[nodiscard]] VRRenderScalePhysicalMutationSnapshot GetVRRenderScalePhysicalMutationSnapshot() const;
	bool TryClaimVRRenderScalePostMutationEmergencyAttempt(
		uint64_t a_expectedMutationEpoch,
		uint64_t a_expectedRecoveryEpoch);
	bool TryArmVRRenderScalePostMutationPresentationGrace(
		uint64_t a_expectedMutationEpoch,
		bool a_replaceResumeGrace = false);
	void ServiceVRRenderScalePostMutationWatchdog(const char* a_context);
	bool ShouldDeferVRRenderScalePresentationSuccessor() const;
	bool IsVRRenderScalePostMutationAttemptConsumed(uint64_t a_candidateEpoch) const;
	void DeferVRRenderScalePresentationRelatch(bool a_postLoadReset);
	void ServiceVRRenderScalePresentationRecovery(uint64_t a_epoch, const char* a_context);
	/// Resume under the recreation-queue and compositor-hold mutexes.
	bool TryResumeVRRenderScalePresentationLocked(uint64_t a_epoch);
	void LogVRRenderScalePresentationStall(uint64_t a_epoch, const char* a_action, const char* a_context) const;
	void ServiceDeferredVRRenderScaleRequestAfterPhysicalRecovery();
	void SignalVRRenderScaleTerminalFailure(
		HRESULT a_result,
		HRESULT a_deviceReason,
		uint64_t a_mutationEpoch,
		const char* a_cause,
		const char* a_context,
		bool a_claimCurrentOwner = false,
		uint64_t a_expectedChainSerial = 0,
		uint64_t a_expectedChainStartTickMs = 0,
		bool a_forceTerminationOnRejectedClaim = false);
	[[noreturn]] void ForceVRRenderScaleTerminalFailure(
		HRESULT a_result,
		HRESULT a_deviceReason,
		uint64_t a_mutationEpoch,
		const char* a_cause,
		const char* a_context);
	/** Reports confirmed primary-device loss before render-thread evidence is cleared; never resumes submission. */
	[[noreturn]] void TerminateVRSubmitStageDeviceLoss(HRESULT a_result, HRESULT a_deviceReason, const char* a_context);
	void MarkSubmitStageDeviceLost(HRESULT a_result, const char* a_context);
	bool MarkSubmitStageDeviceLostIfNeeded(const std::exception& a_exception, const char* a_context);
	bool MarkSubmitStageDeviceLostIfDeviceRemoved(const char* a_context);
	bool HandleFSRLifecycleDeviceLoss(FidelityFX::LifecycleResult a_result, const char* a_context);
	VRVendorResourceResetResult HandleVRDLSSResourceTeardownResult(Streamline::DLSSResourceTeardownResult a_result, uint32_t a_generation, const char* a_lifecycleReason, const char* a_deviceLostContext);
	void ScheduleVRIntermediateTextureCleanup();
	void ServiceVRIntermediateTextureCleanup(bool a_forceFence = false);
	/** @brief Reports readiness deferral only before this call releases provider or shared resources. */
	VRVendorResourceResetResult ResetVRVendorRuntimeResources(bool a_destroyDLSSResources, bool a_destroyPeripheryTAAResources, bool a_destroyFSRResources = true, bool a_waitForFSRIdleTeardown = false, bool a_fsrTeardownAlreadyReady = false, bool a_destroySharedResources = true, bool a_preserveVRIntermediateTextures = false, bool a_includePendingFSRReset = true, bool* a_readinessDeferredBeforeRelease = nullptr, uint64_t a_relatchDrainEpoch = 0);
	VRVendorResourceResetResult RecreateVendorRuntimeResources(UpscaleMethod a_upscaleMethod, bool a_recreateTemporalResources);
	VRRenderScaleHotPresentationContract CaptureVRRenderScaleHotPresentationContractLocked(
		uint64_t a_compositorCycleToken,
		uint32_t a_frame) const;
	VRRenderScaleHotPresentationContract GetSubmitStageHotPresentationContract(
		uint64_t a_compositorCycleToken,
		uint32_t a_frame);
	void InvalidateCommonVendorResourceContract();
	void PublishCommonVendorResourceContract(UpscaleMethod a_upscaleMethod);
	bool IsCommonVendorResourceContractCurrent(UpscaleMethod a_upscaleMethod) const;
	/** @brief Validates vendor inputs and optionally describes the first failing resource/check. */
	bool AreCommonVendorTexturesReady(UpscaleMethod a_upscaleMethod, std::string* a_failureReason = nullptr) const;
	bool IsVRRenderScalePhysicalContractConverged(
		UpscaleMethod a_upscaleMethod,
		uint32_t a_qualityMode,
		std::optional<bool> a_fsr4RuntimeEnable = std::nullopt) const;
	bool IsVRRenderScaleDesiredProfilePhysicallyConverged(
		const VRRenderScaleDesiredProfile& a_desiredProfile) const;
	bool ApplyPendingVendorRuntimeReset(UpscaleMethod a_upscaleMethod, const char* a_context);
	void UpdateDepthUpscaleKernelState(JitterCB& a_jitterData, bool a_enableWideKernelLogic);
	enum class HMDMaskClearPhase : uint8_t
	{
		PerEyeInput,
		PerEyeOutput,
		SubmitStageOutput,
		SubmitStageFoveatedOutput,
		SubmitStageInput
	};
	void RecordVRPostLoadHMDMaskRepair(
		HMDMaskClearPhase a_phase,
		uint32_t a_eyeIndex,
		ID3D11UnorderedAccessView* a_colorUAV,
		ID3D11ShaderResourceView* a_depthSRV,
		uint32_t a_depthWidth,
		uint32_t a_depthHeight,
		uint32_t a_colorWidth,
		uint32_t a_colorHeight,
		uint32_t a_depthOffsetX,
		uint32_t a_colorOffsetX,
		uint32_t a_depthOffsetY,
		uint32_t a_colorOffsetY,
		bool a_clearExecuted);
	bool ShouldClearHMDMaskInPhase(HMDMaskClearPhase a_phase) const;
	bool ClearHMDMaskForEye(HMDMaskClearPhase a_phase, uint32_t a_eyeIndex, ID3D11UnorderedAccessView* colorUAV, ID3D11ShaderResourceView* depthSRV,
		uint32_t depthWidth, uint32_t depthHeight, uint32_t colorWidth, uint32_t colorHeight,
		uint32_t depthOffsetX, uint32_t colorOffsetX, uint32_t depthOffsetY = 0, uint32_t colorOffsetY = 0,
		bool a_verifyBindings = false);
	struct VendorEyeDispatchParams
	{
		uint32_t eyeIndex = 0;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		float motionVectorScaleX = 1.0f;
		float motionVectorScaleY = 1.0f;
		UpscalingDLSS::ViewportCrop dlssViewportCrop{};
		ID3D11Resource* colorIn = nullptr;
		ID3D11Resource* depth = nullptr;
		ID3D11Resource* motionVectors = nullptr;
		ID3D11Resource* reactiveMask = nullptr;
		ID3D11Resource* transparencyMask = nullptr;
		ID3D11Resource* colorOut = nullptr;
		const char* label = "vendor eye dispatch";
		Streamline::DLSSViewportRole dlssViewportRole = Streamline::DLSSViewportRole::FullEye;
		bool useAuthoritativeDLSSProfile = false;
		uint32_t authoritativeDLSSQualityMode = 0;
		uint32_t authoritativeDLSSPreset = kDLSSPresetK;
	};
	/** Preserves lifecycle deferral without publishing incomplete vendor output. */
	[[nodiscard]] FidelityFX::UpscaleResult DispatchVendorEyeRegion(UpscaleMethod a_upscaleMethod, const VendorEyeDispatchParams& params);
	/** @brief Releases device-bound HMD-mask resources after device or resource failures. */
	void ResetHMDMaskClearResources();
	/** @brief Prepares HMD-mask resources, caching shader failures until shader invalidation. */
	bool EnsureHMDMaskClearResources();
	bool EnsureFoveatedDispatchShaders(bool usePeripheryTAA, bool visualizeMask, const char* context, const char* fallbackAction, DXGI_FORMAT outputFormat = DXGI_FORMAT_UNKNOWN);
	void BeginVRMenuFinalCompositeFrame(uint32_t a_frame);
	void ResetVRMenuFinalCompositeLayer();
	bool EnsureVRMenuFinalCompositeLayer(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format);
	bool PrewarmVRMenuFinalCompositeResources(DXGI_FORMAT a_layerFormat = DXGI_FORMAT_UNKNOWN);
	void BeginVRMenuDrawInterface();
	void EndVRMenuDrawInterface();
	bool BeginVRMenuSemanticEpoch(void* a_accumulator, uint32_t a_firstPass, uint32_t a_lastPass,
		uint32_t a_renderFlags, int a_groupIndex, uint32_t a_renderMode);
	void EndVRMenuSemanticEpoch(void* a_accumulator, uint32_t a_firstPass, uint32_t a_lastPass,
		uint32_t a_renderFlags, int a_groupIndex);
	bool IsVRMenuTransportContractPresent() const;
	bool IsVRMenuSemanticAdapterEligible() const;
	bool IsVRMenuSemanticBridgeOperationActive() const;
	bool IsVRMapMenuPresentationActive() const;
	bool EnsureVRMapMenuUISupersampling();
	void ReleaseVRMapMenuUISupersampling();
	void RecordVRMenuSemanticCapture(bool a_suppressed);
	void PoisonVRMenuFrameTransaction(const char* a_reason);
	void InvalidateVRMenuCommittedLayer(const char* a_reason);
	void NotifyVRMenuPresentationContextChange(const char* a_reason);
	void ConsumeVRMenuPresentationContextChange(uint32_t a_frame);
	bool AreVRMenuCaptureScopesClosed() const noexcept;
	bool SealVRMenuFrameTransaction(uint32_t a_frame);
	/** @brief Allows committed UI replay only when this frame owns captured menu work. */
	bool CanPresentVRMenuCommittedLayer(uint32_t a_frame) const;
	/** @brief Allows foveation behind isolated dialogue and on the return to gameplay. */
	bool CanContinueVRDialogueFoveation(bool a_lateMenuCompositeReady) const;
	bool EnsureVRMenuFullResolutionDepth(uint32_t a_width, uint32_t a_height);
	bool BeginVRMenuDisplayResolutionPass();
	void EndVRMenuDisplayResolutionPass();
	bool CaptureVRMapMenuLayer(uint32_t a_frame);
	void StretchVRMapMenuCopyIfNeeded();
	void ResetVRMenuDesktopEyePairState();
	bool PublishVRMenuDesktopEye(uint32_t a_eyeIndex, const Texture2D& a_outputTexture, uint32_t a_frame);
	bool IsVRMenuDesktopEyePairCompatible(const Texture2D& a_sourceTexture, uint32_t a_eyeWidth, uint32_t a_eyeHeight,
		const eastl::unique_ptr<Texture2D> (&a_eyePair)[2]) const;
	bool EnsureVRMenuDesktopEyePair(DXGI_FORMAT a_format, uint32_t a_eyeWidth, uint32_t a_eyeHeight);
	bool DrawVRMenuBridgeIntoFinalCompositeLayer(ID3D11DeviceContext* a_context, DXGI_FORMAT a_format, UINT a_indexCount,
		UINT a_instanceCount, UINT a_startIndexLocation, INT a_baseVertexLocation, UINT a_startInstanceLocation,
		uint32_t a_renderWidth, uint32_t a_renderHeight, uint32_t a_finalWidth, uint32_t a_finalHeight);
	bool TryCaptureAndSuppressVRMenuBridgeDraw(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_instanceCount,
		UINT a_startIndexLocation, INT a_baseVertexLocation, UINT a_startInstanceLocation, uint32_t a_callerRva,
		const char** a_decisionReason = nullptr);
	bool ApplyKnownGameMenuFinalComposite(uint32_t a_eyeIndex, Texture2D& a_outputTexture, uint32_t a_eyeWidth, uint32_t a_eyeHeight, uint32_t a_frame);
	static constexpr uint32_t kVRMenuTransactionMaxEpochs = 16;
	struct VRMenuFrameTransaction
	{
		enum class WorldUIOwner : uint8_t
		{
			None,
			Dialogue,
			ActivationPrompt,
			Unresolved
		};

		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint32_t planGeneration = 0;
		std::array<uint64_t, kVRMenuTransactionMaxEpochs> epochIds{};
		uint32_t epochCount = 0;
		uint32_t recognizedOperations = 0;
		uint32_t capturedOperations = 0;
		uint32_t suppressedOperations = 0;
		uint32_t mapDisplayEpochs = 0;
		uint32_t drawInterfaceDepth = 0;
		bool renderComplete = false;
		bool presentationDecisionLatched = false;
		bool presentationStarted = false;
		bool presentationMenuAttempt = false;
		bool presentationMenuTextProtectionContext = false;
		bool presentationCommunityShadersMenuOpen = false;
		WorldUIOwner worldUIOwner = WorldUIOwner::None;
		bool presentationSceneMenuPause = false;
		bool presentationDialogueContinuity = false;
		bool sealed = false;
		bool poisoned = false;
		bool menuLayerRequired = false;
		bool mapLayerRequired = false;
		bool mapLayerCapture = false;
		const char* failureReason = nullptr;

		/** A shared WORLDUI target cannot establish exclusive ownership across mixed draws. */
		void RecordWorldUIOwner(bool a_dialogue, bool a_activationPrompt, bool a_otherMenu) noexcept
		{
			const auto owner = a_otherMenu || a_dialogue == a_activationPrompt ? WorldUIOwner::Unresolved :
			                   a_dialogue                                      ? WorldUIOwner::Dialogue :
			                                                                     WorldUIOwner::ActivationPrompt;
			worldUIOwner = worldUIOwner == WorldUIOwner::None || worldUIOwner == owner ? owner : WorldUIOwner::Unresolved;
		}

		[[nodiscard]] bool OwnsPresentationWork() const noexcept
		{
			return capturedOperations != 0 ||
			       suppressedOperations != 0 ||
			       mapDisplayEpochs != 0 ||
			       mapLayerCapture;
		}
	};
	uint32_t vrMenuFinalCompositeFrame = std::numeric_limits<uint32_t>::max();
	eastl::unique_ptr<Texture2D> vrMenuFinalCompositeLayer;
	eastl::unique_ptr<Texture2D> vrMenuCommittedCompositeLayer;
	VRMenuPointerOverlay vrMenuPointerOverlay;
	VRMenuShaders vrMenuShaders;
	void ServiceVRMenuShaders();
	void ClearUpscalingShaderCache();
	const void* vrMenuPointerGeometry = nullptr;
	uint32_t vrMenuPointerPresentationFrame = std::numeric_limits<uint32_t>::max();
	bool vrMenuPointerPresentationVisible = false;
	bool vrMenuPointerCaptureFailed = false;
	bool CaptureVRMenuPointerOverlay(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_instanceCount,
		UINT a_startIndex, INT a_baseVertex, UINT a_startInstance, bool a_instanced);
	ID3D11ShaderResourceView* GetCurrentVRMenuPointerOverlay(uint32_t a_frame);
	winrt::com_ptr<ID3D11Texture2D> vrMenuFullResolutionDepth;
	winrt::com_ptr<ID3D11DepthStencilView> vrMenuFullResolutionDSV;
	std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> vrMenuFullResolutionDepthViews{};
	std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> vrMenuFullResolutionReadOnlyDepthViews{};
	uint32_t vrMenuFinalCompositeLayerWidth = 0;
	uint32_t vrMenuFinalCompositeLayerHeight = 0;
	DXGI_FORMAT vrMenuFinalCompositeLayerFormat = DXGI_FORMAT_UNKNOWN;
	uint32_t vrMenuFullResolutionDepthWidth = 0;
	uint32_t vrMenuFullResolutionDepthHeight = 0;
	std::uintptr_t vrMenuFullResolutionDepthSourceIdentity = 0;
	uint32_t vrMenuFullResolutionDepthClearedFrame = std::numeric_limits<uint32_t>::max();
	uint32_t vrMenuFinalCompositeLayerClearedFrame = std::numeric_limits<uint32_t>::max();
	uint32_t vrMenuFinalCompositeLayerDrawCount = 0;
	uint64_t vrMenuNextSemanticEpochId = 1;
	uint64_t vrMenuCommittedLayerGeneration = 0;
	uint32_t vrMenuCommittedLayerPlanGeneration = 0;
	uint32_t vrMenuCommittedLayerFrame = std::numeric_limits<uint32_t>::max();
	uint32_t vrMenuCommittedLayerOperationCount = 0;
	bool vrMenuCommittedLayerValid = false;
	bool vrMenuCommittedLayerOpaque = false;
	uint32_t vrMenuDrawInterfaceDepth = 0;
	VRMenuFrameTransaction vrMenuFrameTransaction{};
	std::atomic<uint64_t> vrMenuPresentationContextChangeSequence{ 0 };
	uint64_t vrMenuPresentationContextChangeConsumedSequence = 0;
	uint32_t vrMenuAdapterPreflightFailureFrame = std::numeric_limits<uint32_t>::max();
	bool vrMenuParallelBridgeDrawInProgress = false;
	eastl::unique_ptr<Texture2D> vrMapMenuUISupersampleColor;
	winrt::com_ptr<ID3D11Texture2D> vrMapMenuUISupersampleDepth;
	std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> vrMapMenuUISupersampleDepthViews{};
	std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> vrMapMenuUISupersampleReadOnlyDepthViews{};
	winrt::com_ptr<ID3D11ShaderResourceView> vrMapMenuUISupersampleDepthSRV;
	winrt::com_ptr<ID3D11ShaderResourceView> vrMapMenuUISupersampleStencilSRV;
	ID3D11Texture2D* vrMapMenuSavedHUDTexture = nullptr;
	ID3D11Texture2D* vrMapMenuSavedHUDTextureCopy = nullptr;
	ID3D11RenderTargetView* vrMapMenuSavedHUDRTV = nullptr;
	ID3D11ShaderResourceView* vrMapMenuSavedHUDSRV = nullptr;
	ID3D11ShaderResourceView* vrMapMenuSavedHUDSRVCopy = nullptr;
	ID3D11UnorderedAccessView* vrMapMenuSavedHUDUAV = nullptr;
	ID3D11Texture2D* vrMapMenuSavedHUDDepthTexture = nullptr;
	std::array<ID3D11DepthStencilView*, 8> vrMapMenuSavedHUDDepthViews{};
	std::array<ID3D11DepthStencilView*, 8> vrMapMenuSavedHUDReadOnlyDepthViews{};
	ID3D11ShaderResourceView* vrMapMenuSavedHUDDepthSRV = nullptr;
	ID3D11ShaderResourceView* vrMapMenuSavedHUDStencilSRV = nullptr;
	uint32_t vrMapMenuUINativeWidth = 0;
	uint32_t vrMapMenuUINativeHeight = 0;
	uint32_t vrMapMenuUISupersampleWidth = 0;
	uint32_t vrMapMenuUISupersampleHeight = 0;
	bool vrMapMenuUISupersamplingActive = false;
	eastl::unique_ptr<Texture2D> vrMenuDesktopEyePair[2];
	eastl::unique_ptr<Texture2D> vrMenuDesktopRetainedEyePair[2];
	uint64_t vrMenuDesktopPairGeneration = 0;
	uint32_t vrMenuDesktopPairFrame = std::numeric_limits<uint32_t>::max();
	uint32_t vrMenuDesktopPairPlanGeneration = 0;
	uint32_t vrMenuDesktopPairReadyMask = 0;
	bool vrMenuDesktopPairPendingPresent = false;
	uint32_t vrMenuDesktopRetainedPairPlanGeneration = 0;
	bool vrMenuDesktopRetainedPairValid = false;

	struct VRMapMenuCopyRenderHook
	{
		static void thunk(void* a_imageSpaceShader, RE::BSTriShape* a_shape, RE::ImageSpaceEffectParam* a_param);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct VRMapMenuPostDisplayHook
	{
		static void thunk(RE::MapMenu* a_menu);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct OpenCompositeUpscalingBlocker
	{
		bool active = false;
		std::string settingName;
		std::string configPath;
	};

	OpenCompositeUpscalingBlocker GetOpenCompositeUpscalingBlocker(bool a_forceRefresh = false) const;
	bool ApplyOpenCompositeUpscalingBlocker(bool a_forceRefresh = false);
	bool EnsureVRRenderScaleProviderNeutralNativeRecovery(
		const char* a_reason,
		bool a_allowSuccessor);
	/// Admit recovery while the recreation-queue and compositor-hold mutexes are owned.
	bool EnsureVRRenderScaleProviderNeutralNativeRecoveryLocked(
		const char* a_reason,
		bool a_allowSuccessor);
	[[nodiscard]] bool HasLiveVRRenderScaleProviderNeutralRecoveryWorker() const;
	bool PromoteVRRenderScalePreMutationToNativeRecovery(
		uint64_t a_expectedHoldEpoch,
		uint64_t a_expectedLoadingSerial,
		uint64_t a_supersededTransitionEpoch,
		uint64_t a_supersededRecoveryEpoch,
		const char* a_reason);
	void ClearVRRenderScalePreMutationNativeFallback(
		uint64_t a_expectedTransitionEpoch = 0);
	void ServiceVRRenderScalePreMutationNativeFallbackWatchdog(
		const char* a_context);

	bool openCompositeUpscalingBackendSkipLogged = false;
	bool renderDocUpscalingBackendSkipLogged = false;

	struct Main_UpdateJitter
	{
		static void thunk(RE::BSGraphics::State* a_state);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct MenuManagerDrawInterfaceStartHook
	{
		static void thunk(int64_t a1);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Main_PostProcessing
	{
		static void thunk(RE::ImageSpaceManager* a_this, uint32_t a3, RE::RENDER_TARGET a_target, void* a_4, bool a_5);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct SetScissorRect
	{
		static void thunk(RE::BSGraphics::Renderer* This, int a_left, int a_top, int a_right, int a_bottom);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Main_RenderPrecipitation
	{
		static void thunk();
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSFaceGenManager_UpdatePendingCustomizationTextures
	{
		static void thunk();
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct RaceSexMenu_ChangeName
	{
		static void thunk(RE::RaceSexMenu* a_this, const char* a_name);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct FaderMenuProcessMessageHook
	{
		static RE::UI_MESSAGE_RESULTS thunk(
			RE::FaderMenu* a_menu,
			RE::UIMessage& a_message);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct FaderMenuAdvanceMovieHook
	{
		static void thunk(
			RE::FaderMenu* a_menu,
			float a_interval,
			uint32_t a_currentTime);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		virtual RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;
		static bool Register();
	};
};

/** Persist the normalized settings through JSON argument-dependent lookup. */
void to_json(nlohmann::json&, const Upscaling::Settings&);
/** Validate and migrate a complete settings document before publication. */
void from_json(const nlohmann::json&, Upscaling::Settings&);
