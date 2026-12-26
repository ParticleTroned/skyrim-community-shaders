#include "Features/FoveatedCommon.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/Neural.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/ModelResolution.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Menu.h"
#include "State.h"
#include "Utils/Game.h"
#include <atomic>
#include <cstdint>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	uint64_t BuildNeuralRenderingSettingsKey(const Upscaling::Settings& a_settings, bool includeCropMode)
	{
		struct RenderingCoverage
		{
			uint neuralRenderingMode;
			bool neuralRenderingFovOnly;
			bool neuralRenderingRenderscaleFov;
			bool foveatedVendorDispatch;
			float foveatedCenterArea;
		} coverage{
			a_settings.neuralRenderingMode,
			a_settings.neuralRenderingFovOnly,
			a_settings.neuralRenderingRenderscaleFov,
			a_settings.foveatedVendorDispatch,
			a_settings.foveatedCenterArea
		};
		NeuralRendering::NormalizeRenderingCoverage(coverage, globals::game::isVR);
		uint64_t hash = 0xCBF29CE484222325ull;
		auto add = [&](uint64_t a_value) {
			hash = HashResourceCheckValue(hash, a_value);
		};
		auto addFloat = [&](float a_value) {
			add(QuantizeResourceCheckFloat(a_value));
		};

		add(coverage.neuralRenderingMode);
		add(coverage.neuralRenderingFovOnly);
		add(coverage.neuralRenderingRenderscaleFov);
		const bool enabled = a_settings.neuralRenderingEnabled;
		add(enabled);
		if (!enabled)
			return hash;

		const auto mode = NeuralRendering::ClampRenderingMode(coverage.neuralRenderingMode);
		const auto insertionPoint = NeuralRendering::ResolveInsertionPoint(
			mode, a_settings.neuralRenderingInsertionPoint);
		add(static_cast<uint64_t>(insertionPoint));
		add(a_settings.neuralRenderingBatchedStereo);
		add(a_settings.neuralRenderingDirectCommit);
		add(NeuralRendering::EffectiveModelResolutionPercent(mode, a_settings.neuralRenderingModelResolutionPercent));
		add(a_settings.neuralRenderingGuidedReconstruction);
		add(a_settings.neuralRenderingConfidenceRejectionPercent);
#ifdef DEVBENCH_BRIDGE_ENABLED
		add(a_settings.neuralReconstructionTuning.shadowTransferPercent);
		add(a_settings.neuralReconstructionTuning.footprintSubdivisions);
		add(a_settings.neuralReconstructionTuning.perChannelClamping);
		add(a_settings.neuralReconstructionTuning.depthSampleMotion);
#endif
		add(a_settings.neuralRenderingPeripheralCompressionPercent);
		add(a_settings.neuralRenderingFaceDetailProtectionPercent);
		add(a_settings.neuralRenderingPauseInCombat);
		add(a_settings.neuralRenderingPressureResolutionEnabled);
		add(a_settings.neuralRenderingCentralAreaPercent);
		if (a_settings.neuralRenderingCentralAreaPercent < NeuralRendering::kMaximumCentralAreaPercent)
			add(a_settings.neuralRenderingCentralFeatherPixels);
		add(a_settings.neuralRenderingPreset);
		addFloat(a_settings.neuralRenderingIntensity);
		addFloat(a_settings.neuralRenderingLocalTone);
		addFloat(a_settings.neuralRenderingLocalStructure);
		addFloat(a_settings.neuralRenderingSkinStructure);
		add(a_settings.neuralRenderingStyle);
		add(a_settings.neuralRenderingNetwork);
		add(a_settings.neuralRenderingAutoMask);
		add(a_settings.neuralRenderingUICorrection);
		addFloat(a_settings.neuralRenderingSingleSubrectScale);
		add(a_settings.neuralCharacterRenderingEnabled);
		add(a_settings.neuralCharacterSceneStrengthsEnabled && !a_settings.neuralCharacterRenderingEnabled);
		if (a_settings.neuralCharacterRenderingEnabled || a_settings.neuralCharacterSceneStrengthsEnabled) {
			add(a_settings.neuralCharacterVisualIsolationEnabled);
			add(a_settings.neuralCharacterFacesEnabled);
			add(a_settings.neuralCharacterSkinEnabled);
			add(a_settings.neuralCharacterHairEnabled);
			add(a_settings.neuralCharacterHumansEnabled);
			add(a_settings.neuralCharacterOtherHumanoidsEnabled);
			add(a_settings.neuralCharacterCreaturesEnabled);
			add(a_settings.neuralCharacterAnimalsEnabled);
			add(a_settings.neuralCharacterOtherActorsEnabled);
			add(a_settings.neuralCharacterProviderBlending);
			add(a_settings.neuralCharacterArmorEnabled);
			add(a_settings.neuralCharacterWeaponsEnabled);
			addFloat(a_settings.neuralCharacterFaceStrength);
			addFloat(a_settings.neuralCharacterSkinStrength);
			addFloat(a_settings.neuralCharacterHairStrength);
			addFloat(a_settings.neuralCharacterArmorStrength);
			addFloat(a_settings.neuralCharacterWeaponsStrength);
			if (a_settings.neuralCharacterRenderingEnabled) {
				add(a_settings.neuralCharacterPackedCrops);
				addFloat(a_settings.neuralCharacterMaximumDistanceMeters);
				add(a_settings.neuralCharacterAdaptiveRoiSelectionEnabled);
				addFloat(a_settings.neuralCharacterFocusScale);
#ifdef DEVBENCH_BRIDGE_ENABLED
				add(a_settings.neuralCharacterCurrentContextEnabled);
				add(a_settings.neuralCharacterGpuMaskSupportEnabled);
#endif
				add(a_settings.neuralCharacterMinimumFacePixelSize);
				if (includeCropMode)
					add(a_settings.neuralCharacterCropMode);
				addFloat(a_settings.neuralCharacterRoiMargin);
				add(a_settings.neuralCharacterRoiHoldFrames);
				add(a_settings.neuralCharacterDepthAwareFeatherEnabled);
				add(a_settings.neuralCharacterVisibilityDepthTestEnabled);
				add(a_settings.neuralCharacterFeatherRadius);
				addFloat(a_settings.neuralCharacterDepthThreshold);
			}
			add(a_settings.neuralCharacterMaskTestMode);
		}
		if (insertionPoint == NeuralRendering::InsertionPoint::FinalLdrPreUi) {
			addFloat(ClampFoveatedBlendFeather(
				a_settings.neuralRenderingBlendFeather));
		}

		const auto addMaskGeometry = [&]() {
			addFloat(ClampFoveatedCenterHorizontalScale(
				a_settings.foveatedCenterHorizontalScale));
			addFloat(ClampFoveatedMaskOffsetAdjustment(
				a_settings.foveatedLeftEyeMaskOffsetX));
			addFloat(ClampFoveatedMaskOffsetAdjustment(
				a_settings.foveatedLeftEyeMaskOffsetY));
			addFloat(ClampFoveatedMaskOffsetAdjustment(
				a_settings.foveatedRightEyeMaskOffsetX));
			addFloat(ClampFoveatedMaskOffsetAdjustment(
				a_settings.foveatedRightEyeMaskOffsetY));
		};
		const bool centralUsesMaskGeometry = globals::game::isVR &&
		                                     a_settings.neuralRenderingCentralAreaPercent < NeuralRendering::kMaximumCentralAreaPercent;
		if (centralUsesMaskGeometry) {
			addMaskGeometry();
			addFloat(ClampFoveatedCenterScale(a_settings.foveatedCenterArea));
		}
		const bool foveatedRequested = globals::game::isVR && a_settings.foveatedVendorDispatch &&
		                               FoveatedCommon::IsActiveCoverage(a_settings.foveatedCenterArea);
		add(foveatedRequested);
		if (!foveatedRequested && !NeuralRendering::RequiresFoveatedMask(mode, coverage.neuralRenderingFovOnly, globals::game::isVR, coverage.neuralRenderingRenderscaleFov))
			return hash;

		addFloat(FoveatedBlendPolicy::EffectiveFalloff(
			globals::game::isVR && a_settings.foveatedBlendCurveEnabled, a_settings.foveatedBlendFalloff));
		const bool visualizeMask =
			a_settings.foveatedPeripheryMaskVisualization;
		add(visualizeMask);
		add(a_settings.foveatedDisableOuterFeather);

		if (!centralUsesMaskGeometry)
			addMaskGeometry();
		const bool peripheryTAARequested = a_settings.periphery_taa_enable;
		add(peripheryTAARequested);
		if (peripheryTAARequested) {
			addFloat(ClampFoveatedCenterScale(a_settings.foveatedCenterArea));
			const float centerArea = ClampFoveatedCenterScale(
				a_settings.periphery_taa_center_area);
			addFloat(centerArea);
			addFloat(ClampPeripheryTAACenterBlendFeather(
				a_settings.periphery_taa_center_blend_feather));
			addFloat(ClampPeripheryTAAOuterScaleForCenter(
				a_settings.periphery_taa_outer_scale,
				centerArea));
		} else {
			addFloat(ClampFoveatedCenterScale(a_settings.foveatedCenterArea));
			addFloat(ClampFoveatedBlendFeather(a_settings.foveatedOuterBlendFeather));
		}
		return hash;
	}
}

bool Upscaling::IsNeuralRenderingEnabled(const Settings& a_settings) noexcept
{
	return a_settings.neuralRenderingEnabled && NeuralRendering::Runtime::IsInstalled() &&
	       globals::features::upscaling.IsNeuralRenderingHardwareSupported() &&
	       !NeuralRendering::Runtime::GetDriverSupport().RequiresUpdate();
}

bool Upscaling::ApplyNeuralRenderingFovConstraint(Settings& a_settings) noexcept
{
	if (!IsNeuralRenderingEnabled(a_settings) || !a_settings.periphery_taa_enable)
		return false;
	a_settings.periphery_taa_enable = false;
	return true;
}

bool Upscaling::ApplyNeuralRenderingPreset(
	Settings& a_settings,
	uint32_t a_preset) noexcept
{
	if (a_preset > 4u)
		return false;

	a_settings.neuralRenderingPreset = a_preset;
	switch (a_preset) {
	case 1:
		a_settings.neuralRenderingIntensity = 1.0f;
		a_settings.neuralRenderingLocalTone = 1.0f;
		a_settings.neuralRenderingLocalStructure = 1.0f;
		a_settings.neuralRenderingSkinStructure = 1.0f;
		break;
	case 2:
		a_settings.neuralRenderingIntensity = 1.35f;
		a_settings.neuralRenderingLocalTone = 0.9f;
		a_settings.neuralRenderingLocalStructure = 1.6f;
		a_settings.neuralRenderingSkinStructure = 1.15f;
		break;
	case 3:
		a_settings.neuralRenderingIntensity = 0.8f;
		a_settings.neuralRenderingLocalTone = 0.75f;
		a_settings.neuralRenderingLocalStructure = 0.9f;
		a_settings.neuralRenderingSkinStructure = 0.9f;
		break;
	case 4:
		a_settings.neuralRenderingIntensity = 1.75f;
		a_settings.neuralRenderingLocalTone = 1.25f;
		a_settings.neuralRenderingLocalStructure = 1.5f;
		a_settings.neuralRenderingSkinStructure = 1.3f;
		break;
	default:
		break;
	}
	NeuralRendering::Runtime::Instance().GetTuningLimits(a_settings.neuralRenderingNetwork).Sanitize(a_settings);
	return true;
}

bool Upscaling::HasSameNeuralRenderingSettingsKey(
	const Settings& a_left,
	const Settings& a_right) noexcept
{
	return BuildNeuralRenderingSettingsKey(a_left) ==
	       BuildNeuralRenderingSettingsKey(a_right);
}

json Upscaling::GetNeuralRenderingConfiguration() const
{
	return NeuralRendering::RenderingSettings(settings);
}

bool Upscaling::ApplyNeuralRenderingConfiguration(const json& a_configuration, std::string& a_error)
{
	try {
		if (!a_configuration.is_object())
			throw std::invalid_argument("Neural Rendering configuration must be an object");
		json merged = settings;
		for (const auto& [name, value] : a_configuration.items()) {
			if (!name.starts_with("neural") || !merged.contains(name))
				throw std::invalid_argument("Unknown Neural Rendering setting: " + name);
			merged[name] = value;
		}
		auto candidate = merged.get<Settings>();
		if (candidate.neuralRenderingEnabled && !settings.neuralRenderingEnabled && NeuralRendering::Runtime::GetDriverSupport().RequiresUpdate())
			throw std::invalid_argument(NeuralRendering::Runtime::GetDriverSupport().Message());

		candidate.foveatedPeripheryMaskVisualization = settings.foveatedPeripheryMaskVisualization;
		candidate.neuralCharacterDebugView = settings.neuralCharacterDebugView;
		candidate.neuralCharacterMaskTestMode = settings.neuralCharacterMaskTestMode;
#ifdef DEVBENCH_BRIDGE_ENABLED
		candidate.neuralCharacterCurrentContextEnabled = settings.neuralCharacterCurrentContextEnabled;
		candidate.neuralCharacterGpuMaskSupportEnabled = settings.neuralCharacterGpuMaskSupportEnabled;
#endif
		if (candidate.neuralRenderingMode > 2u || !candidate.neuralRenderingAutoMask || candidate.neuralRenderingUICorrection)
			throw std::invalid_argument("Unsupported Neural Rendering mode or provider mask contract");
		if (candidate.neuralRenderingEnabled && !NeuralRendering::IsRenderingConfigurationSupported(
													IsVRRuntimeActive(), NeuralRendering::ConfiguredRenderingMode(candidate.neuralRenderingMode)))
			throw std::invalid_argument("Neural Rendering mode is unsupported for this runtime");
		SanitizeUpscalingSettings(candidate);
		const json sanitized = candidate;
		NeuralRendering::ValidateRenderingSettingsNormalization(a_configuration, sanitized, NeuralRendering::Runtime::Instance().GetTuningLimits(candidate.neuralRenderingNetwork));
		const auto previous = settings;
		settings = std::move(candidate);
		if (!HandleNeuralRenderingSettingsTransition(previous, "Neural Rendering feature configuration")) {
			settings = previous;
			a_error = "Neural Rendering backend could not retire; previous settings retained and rendering remains unavailable";
			return false;
		}
		InvalidateFrameScopedUpscalingState();
		a_error.clear();
		return true;
	} catch (const std::exception& error) {
		a_error = error.what();
		return false;
	}
}

bool Upscaling::ResetNeuralRenderingConfiguration()
{
	auto defaults = Settings{};

	const auto configuration = NeuralRendering::RenderingSettings(defaults);
	std::string error;
	const bool applied = ApplyNeuralRenderingConfiguration(configuration, error);
	if (applied) {
		settings.neuralCharacterDebugView = static_cast<uint>(NeuralRendering::CharacterDebugView::Off);
		settings.neuralCharacterMaskTestMode = static_cast<uint>(NeuralRendering::CharacterMaskTestMode::Authored);
#ifdef DEVBENCH_BRIDGE_ENABLED
		settings.neuralCharacterCurrentContextEnabled = false;
		settings.neuralCharacterGpuMaskSupportEnabled = false;
#endif
	} else {
		logger::error("[NeuralRendering] Could not restore defaults: {}", error);
	}
	return applied;
}

void Upscaling::SetNeuralRenderingFeatureAvailable(bool a_available)
{
	if (neuralRenderingFeatureAvailable == a_available)
		return;
	neuralRenderingFeatureAvailable = a_available;
	RequestHistoryReset();
	mainFinalLdrNeuralState = {};
	if (!a_available) {
		NeuralRendering::CharacterRendering::Instance().Invalidate();
		if (!NeuralRendering::Renderer::Instance().Reset())
			logger::error("[NeuralRendering] Feature unload could not retire the backend");
	}
}

bool Upscaling::IsNeuralRenderingFrameGenerationBlocked() const noexcept
{
	return (!globals::game::isVR && settings.frameGenerationMode != 0) ||
	       IsFrameGenerationDx12PathActive();
}

bool Upscaling::IsNeuralRenderingHardwareSupported() const noexcept
{
	return fidelityFX.IsNvidiaAdapterDetected();
}

bool Upscaling::IsNeuralRenderingEnabled() const noexcept
{
	return neuralRenderingFeatureAvailable && IsNeuralRenderingEnabled(settings);
}

bool Upscaling::IsNeuralRenderingRenderScaleRequired() const noexcept
{
	return IsNeuralRenderingEnabled() &&
	       GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution;
}

bool Upscaling::IsNeuralRenderingUpscalingAvailable() const noexcept
{
	return IsNeuralRenderingUpscalingAvailable(GetNeuralRenderingMode());
}

const char* Upscaling::GetNeuralRenderingUpscalingProfileBlocker(NeuralRendering::RenderingMode a_mode, UpscaleMethod a_method, uint32_t a_qualityMode, bool a_renderScaleMode) const noexcept
{
	if (a_method < UpscaleMethod::kNONE || a_method > UpscaleMethod::kDLSS)
		return "unsupported upscaling";
	if (a_mode == NeuralRendering::RenderingMode::FullResolution)
		return nullptr;
	if (a_method == UpscaleMethod::kFSR)
		return a_mode == NeuralRendering::RenderingMode::Foveated ? nullptr :
		       IsRenderScaleQualityMode(a_qualityMode)            ? "FSR" :
		                                                            "Native AA";
	switch (a_method) {
	case UpscaleMethod::kNONE:
		return "None";
	case UpscaleMethod::kTAA:
		return "TAA";
	case UpscaleMethod::kDLSS:
		if (a_mode == NeuralRendering::RenderingMode::Foveated)
			return nullptr;
		if (a_mode != NeuralRendering::RenderingMode::ReducedResolution)
			return "unsupported NR mode";
		if (!IsRenderScaleQualityMode(a_qualityMode))
			return "DLAA";
		return globals::game::isVR && !a_renderScaleMode ? "Render Scale off" : nullptr;
	default:
		return "unsupported upscaling";
	}
}

bool Upscaling::IsNeuralRenderingUpscalingProfileAllowed(UpscaleMethod a_method, uint32_t a_qualityMode, bool a_renderScaleMode) const noexcept
{
	return !IsNeuralRenderingEnabled() ||
	       !GetNeuralRenderingUpscalingProfileBlocker(GetNeuralRenderingMode(), a_method, a_qualityMode, a_renderScaleMode);
}

bool Upscaling::IsNeuralRenderingUpscalingAvailable(NeuralRendering::RenderingMode a_mode) const noexcept
{
	const bool reduced = a_mode == NeuralRendering::RenderingMode::ReducedResolution;
	const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	if (GetNeuralRenderingUpscalingProfileBlocker(a_mode, desiredProfile.method,
			desiredProfile.qualityMode, desiredProfile.renderScaleModeEnabled))
		return false;
	return !GetNeuralRenderingUpscalingProfileBlocker(a_mode, reduced ? GetRuntimeUpscaleMethod() : GetUpscaleMethod(),
			   reduced ? GetRuntimeQualityMode() : GetEffectiveUpscalingQualityMode(), GetVRRenderScaleModeRequested()) &&
	       (a_mode != NeuralRendering::RenderingMode::ReducedResolution || !globals::game::isVR ||
			   (IsVRRenderScaleModeLatched() && IsVRRenderScaleModeActive()));
}

bool Upscaling::IsNeuralRenderingRequested() const noexcept
{
	return IsNeuralRenderingEnabled() &&
	       NeuralRendering::IsRenderingConfigurationSupported(globals::game::isVR, GetNeuralRenderingMode()) &&
	       IsNeuralRenderingUpscalingAvailable() &&
	       !GetNeuralRenderingUpscalingProfileBlocker(GetNeuralRenderingMode(), GetRuntimeUpscaleMethod(), GetRuntimeQualityMode(), GetVRRenderScaleModeRequested()) &&
	       (!NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov) ||
			   IsNeuralRenderingFovConfigurationAvailable());
}

NeuralRendering::RenderingMode Upscaling::GetNeuralRenderingMode() const noexcept
{
	return NeuralRendering::ConfiguredRenderingMode(settings.neuralRenderingMode);
}

NeuralRendering::PipelineArrangement Upscaling::GetNeuralRenderingArrangement() const noexcept
{
	return NeuralRendering::ResolvePipelineArrangement(GetNeuralRenderingMode());
}

bool Upscaling::ToggleNeuralRendering(std::string* a_error)
{
	if (a_error)
		a_error->clear();
	if (!settings.neuralRenderingEnabled && !IsNeuralRenderingHardwareSupported()) {
		if (a_error)
			*a_error = NeuralRendering::Runtime::kUnsupportedHardwareNotice;
		return false;
	}
	if (!settings.neuralRenderingEnabled && NeuralRendering::Runtime::GetDriverSupport().RequiresUpdate()) {
		if (a_error)
			*a_error = NeuralRendering::Runtime::GetDriverSupport().Message();
		return false;
	}
	if (!neuralRenderingFeatureAvailable || !NeuralRendering::Runtime::IsInstalled()) {
		if (a_error)
			*a_error = !neuralRenderingFeatureAvailable ? "Neural Rendering feature is unavailable" : NeuralRendering::Runtime::kMissingRuntimeNotice;
		return false;
	}
	if (!settings.neuralRenderingEnabled && !IsNeuralRenderingUpscalingAvailable()) {
		if (a_error)
			*a_error = GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution ? "NR Before DLSS requires scaled DLSS and, in VR, active Render Scale" : "NR is incompatible with the selected upscaling method";
		return false;
	}
	const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
	if (!settings.neuralRenderingEnabled && (status.failureLatched || status.quarantined)) {
		if (a_error)
			*a_error = status.quarantined ? "Neural Rendering is quarantined; restart required" : "Neural Rendering failure is latched; reset required";
		return false;
	}
	auto configuration = GetNeuralRenderingConfiguration();
	configuration["neuralRenderingEnabled"] = !settings.neuralRenderingEnabled;
	std::string error;
	if (!ApplyNeuralRenderingConfiguration(configuration, error)) {
		logger::warn("[NeuralRendering] Toggle rejected: {}", error);
		if (a_error)
			*a_error = std::move(error);
		return false;
	}
	if (globals::menu)
		globals::menu->RequestSettingsDirtyCheck();
	return true;
}

bool Upscaling::HandleNeuralRenderingSettingsTransition(
	const Settings& a_previousSettings,
	const char* a_reason,
	bool* a_backendResetSucceeded)
{
	if (a_backendResetSucceeded)
		*a_backendResetSucceeded = false;
	NeuralRendering::NormalizeRenderingCoverage(settings, globals::game::isVR);
	const bool fovChanged = ApplyNeuralRenderingFovConstraint(settings);
	const auto acceptTransition = [&]() {
		neuralRenderingReplacedFovTaa = IsNeuralRenderingEnabled(settings) &&
		                                (neuralRenderingReplacedFovTaa || a_previousSettings.periphery_taa_enable);
		return true;
	};

	if (!fovChanged && HasSameNeuralRenderingSettingsKey(a_previousSettings, settings)) {
		return acceptTransition();
	}

	const auto previousInsertionPoint = NeuralRendering::ResolveInsertionPoint(
		NeuralRendering::ClampRenderingMode(a_previousSettings.neuralRenderingMode));
	const auto currentInsertionPoint = NeuralRendering::ResolveInsertionPoint(
		NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode));
	const bool insertionPointChanged =
		previousInsertionPoint != currentInsertionPoint ||
		a_previousSettings.neuralRenderingMode != settings.neuralRenderingMode ||
		a_previousSettings.neuralRenderingFovOnly != settings.neuralRenderingFovOnly ||
		a_previousSettings.neuralRenderingRenderscaleFov != settings.neuralRenderingRenderscaleFov;

	RequestHistoryReset();
	InvalidateFrameScopedUpscalingState();
	mainFinalLdrNeuralState = {};
	mainFinalLdrPresentationState = {};
	if (insertionPointChanged) {
		neuralInsertionPointTransitionFrame = globals::state ?
		                                          globals::state->frameCount :
		                                          std::numeric_limits<uint32_t>::max();
	}
	auto& neuralRenderer = NeuralRendering::Renderer::Instance();
	if (!NeuralRendering::RequiresBackendRetirement(
			a_previousSettings.neuralRenderingEnabled != settings.neuralRenderingEnabled,
			insertionPointChanged,
			previousInsertionPoint != currentInsertionPoint ||
				a_previousSettings.neuralCharacterProviderBlending != settings.neuralCharacterProviderBlending,
			neuralRenderer.IsFailureLatched() || neuralRenderer.IsQuarantined())) {
		return acceptTransition();
	}

	NeuralRendering::CharacterRendering::Instance().Invalidate();
	neuralTemporalAdmissionLatch.store(0, std::memory_order_release);
	const bool resetSucceeded = neuralRenderer.Reset(false, NeuralRendering::BackendRetirementPolicy::RetainHealthyBackend);
	if (a_backendResetSucceeded)
		*a_backendResetSucceeded = resetSucceeded;
	if (!resetSucceeded) {
		logger::error(
			"[DLSSNR] Backend retirement failed during {}; NR remains fail-closed",
			a_reason ? a_reason : "settings transition");
	}
	// Failed retirement retains unsafe resources, but must never force NR back on.
	return (resetSucceeded || !settings.neuralRenderingEnabled) && acceptTransition();
}

NeuralRendering::InsertionPoint Upscaling::GetNeuralRenderingInsertionPoint() const noexcept
{
	return NeuralRendering::ResolveInsertionPoint(GetNeuralRenderingMode(), settings.neuralRenderingInsertionPoint);
}

NeuralRendering::InsertionPoint
Upscaling::GetLatchedNeuralRenderingInsertionPoint() noexcept
{
	const uint32_t frame = globals::state ?
	                           globals::state->frameCount :
	                           std::numeric_limits<uint32_t>::max();
	if (neuralInsertionPointLatchedFrame != frame) {
		neuralInsertionPointLatchedFrame = frame;
		neuralInsertionPointLatched = GetNeuralRenderingInsertionPoint();
	}
	return neuralInsertionPointLatched;
}

bool Upscaling::IsNeuralRenderingInsertionTransitionBlocked() const noexcept
{
	return globals::state &&
	       neuralInsertionPointTransitionFrame == globals::state->frameCount;
}

bool Upscaling::TryClaimNeuralRenderingRoute(
	NeuralStereoRouteRole a_role) noexcept
{
	if (!IsNeuralRenderingEnabled())
		return false;

	if (!globals::state || a_role == NeuralStereoRouteRole::Count ||
		IsNeuralRenderingInsertionTransitionBlocked()) {
		return false;
	}

	const uint32_t frame = globals::state->frameCount;
	if (neuralInsertionPointClaimFrame != frame) {
		neuralInsertionPointClaimFrame = frame;
		neuralInsertionPointClaimRole = NeuralStereoRouteRole::Count;
	}
	if (neuralInsertionPointClaimRole != NeuralStereoRouteRole::Count &&
		neuralInsertionPointClaimRole != a_role) {
		return false;
	}

	neuralInsertionPointClaimRole = a_role;
	return true;
}
