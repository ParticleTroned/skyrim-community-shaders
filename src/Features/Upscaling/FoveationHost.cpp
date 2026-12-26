#include "Features/FoveatedCommon.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/ModelResolution.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Menu.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	float ClampFoveatedCenterScale(float value)
	{
		return FoveatedCommon::ClampCenterScale(value);
	}

	float ClampFoveatedCenterHorizontalScale(float value)
	{
		return FoveatedCommon::ClampCenterHorizontalScale(value);
	}

	float ClampFoveatedMaskOffsetAdjustment(float value)
	{
		if (!std::isfinite(value))
			return 0.0f;
		return std::clamp(value, kFoveatedMaskOffsetAdjustMin, kFoveatedMaskOffsetAdjustMax);
	}

	float ClampPeripheryTAACenterBlendFeather(float value)
	{
		return FoveatedCommon::ClampBlendFeather(value);
	}

	float ClampFoveatedBlendFeather(float value)
	{
		return ClampPeripheryTAACenterBlendFeather(value);
	}

	float GetNormalFoveatedBlendFeather(
		const Upscaling::Settings& settings,
		bool usePeripheryTAAPath)
	{
		if (!usePeripheryTAAPath)
			return FoveatedCommon::GetOuterFeather(settings.foveatedOuterBlendFeather, settings.foveatedDisableOuterFeather);
		return FoveatedMaskCalibration::GetInnerFeather(settings);
	}

	bool UsesFinalLdrNeuralBlend(const Upscaling::Settings& settings)
	{
		return Upscaling::IsNeuralRenderingEnabled(settings) &&
		       !settings.foveatedPeripheryMaskVisualization &&
		       NeuralRendering::ResolveInsertionPoint(
				   NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode)) ==
		           NeuralRendering::InsertionPoint::FinalLdrPreUi;
	}

	float GetFoveatedReconstructionSupportFeather(
		const Upscaling::Settings& settings,
		float normalBlendFeather,
		bool allowFinalLdrNeural)
	{
		const bool finalLdrNeuralRequested =
			allowFinalLdrNeural && !settings.foveatedDisableOuterFeather && UsesFinalLdrNeuralBlend(settings);
		return finalLdrNeuralRequested ?
		           std::max(
					   ClampFoveatedBlendFeather(normalBlendFeather),
					   ClampFoveatedBlendFeather(
						   settings.neuralRenderingBlendFeather)) :
		           ClampFoveatedBlendFeather(normalBlendFeather);
	}

	float ClampPeripheryTAAOuterScale(float value)
	{
		if (!std::isfinite(value))
			return 1.0f;
		return std::clamp(value, kPeripheryTAAOuterScaleMin, kPeripheryTAAOuterScaleMax);
	}

	float GetPeripheryTAAOuterScaleFloor(float centerScale)
	{
		centerScale = ClampFoveatedCenterScale(centerScale);

		// Ring circumference is owned by outer scale; center feather only affects
		// the blend between center and periphery, not the ring radius.
		const float minOuterScale = centerScale;
		return std::clamp(minOuterScale, kPeripheryTAAOuterScaleMin, kPeripheryTAAOuterScaleMax);
	}

	float ClampPeripheryTAAOuterScaleForCenter(float value, float centerScale)
	{
		const float minOuterScale = GetPeripheryTAAOuterScaleFloor(centerScale);
		return std::clamp(ClampPeripheryTAAOuterScale(value), minOuterScale, kPeripheryTAAOuterScaleMax);
	}

	float ClampFiniteUnitRange(float value, float fallback)
	{
		if (!std::isfinite(value))
			return fallback;
		return std::clamp(value, 0.0f, 1.0f);
	}

	int32_t QuantizePeripheryTAATileParam(float value)
	{
		if (!std::isfinite(value))
			value = 0.0f;
		return static_cast<int32_t>(std::lround(value * 10000.0f));
	}

	float FoveatedMaskDistanceUV(float uvX, float uvY, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY)
	{
		return FoveatedCommon::MaskDistanceUV(uvX, uvY, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY);
	}

	float FoveatedMaskDistancePixelCenter(uint32_t x, uint32_t y, uint32_t width, uint32_t height, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY)
	{
		const float invWidth = width > 0 ? 1.0f / static_cast<float>(width) : 0.0f;
		const float invHeight = height > 0 ? 1.0f / static_cast<float>(height) : 0.0f;
		return FoveatedMaskDistanceUV((static_cast<float>(x) + 0.5f) * invWidth, (static_cast<float>(y) + 0.5f) * invHeight, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY);
	}

	float FoveatedMaskTileMinDistance(uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY, uint32_t width, uint32_t height, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY)
	{
		const float invWidth = width > 0 ? 1.0f / static_cast<float>(width) : 0.0f;
		const float invHeight = height > 0 ? 1.0f / static_cast<float>(height) : 0.0f;
		const float minUvX = (static_cast<float>(minX) + 0.5f) * invWidth;
		const float minUvY = (static_cast<float>(minY) + 0.5f) * invHeight;
		const float maxUvX = (static_cast<float>(maxX - 1u) + 0.5f) * invWidth;
		const float maxUvY = (static_cast<float>(maxY - 1u) + 0.5f) * invHeight;
		const float centerUvX = std::clamp(0.5f + centerOffsetX, 0.0f, 1.0f);
		const float centerUvY = std::clamp(0.5f + centerOffsetY, 0.0f, 1.0f);
		return FoveatedMaskDistanceUV(
			std::clamp(centerUvX, minUvX, maxUvX),
			std::clamp(centerUvY, minUvY, maxUvY),
			centerScale,
			centerHorizontalScale,
			centerOffsetX,
			centerOffsetY);
	}

	float FoveatedMaskTileMaxDistance(uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY, uint32_t width, uint32_t height, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY)
	{
		const uint32_t maxPixelX = maxX - 1u;
		const uint32_t maxPixelY = maxY - 1u;
		return std::max({ FoveatedMaskDistancePixelCenter(minX, minY, width, height, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY),
			FoveatedMaskDistancePixelCenter(maxPixelX, minY, width, height, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY),
			FoveatedMaskDistancePixelCenter(minX, maxPixelY, width, height, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY),
			FoveatedMaskDistancePixelCenter(maxPixelX, maxPixelY, width, height, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY) });
	}

	void SanitizeFoveatedSettings(Upscaling::Settings& settings)
	{
		if constexpr (!NeuralRendering::kDevelopmentDiagnostics) {
			settings.neuralCharacterVisualIsolationEnabled = NeuralRendering::CharacterPolicy::kDefaultVisualIsolation;
			settings.neuralRenderingBatchedStereo = true;
			settings.neuralRenderingDirectCommit = true;
			settings.neuralRenderingSingleSubrectScale = 1.0f;
		}
		NeuralRendering::NormalizeRenderingCoverage(settings, globals::game::isVR);
		Upscaling::ApplyNeuralRenderingFovConstraint(settings);
		settings.neuralRenderingInsertionPoint = static_cast<uint>(
			NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode)));
		settings.neuralRenderingPreset = std::min(settings.neuralRenderingPreset, 4u);
		settings.neuralRenderingModelResolutionPercent = std::clamp(settings.neuralRenderingModelResolutionPercent,
			NeuralRendering::kMinimumModelResolutionPercent, NeuralRendering::kMaximumModelResolutionPercent);
		NeuralRendering::Runtime::Instance().GetTuningLimits(settings.neuralRenderingNetwork).Sanitize(settings);
		settings.neuralRenderingStyle = NeuralRendering::ClampStyle(settings.neuralRenderingStyle);
		settings.neuralRenderingNetwork = NeuralRendering::SanitizeNetworkSelection(settings.neuralRenderingNetwork);
		settings.neuralRenderingSingleSubrectScale = std::clamp(
			std::isfinite(settings.neuralRenderingSingleSubrectScale) ?
				settings.neuralRenderingSingleSubrectScale :
				1.0f,
			0.25f,
			1.0f);
		settings.neuralRenderingCentralAreaPercent = std::clamp(settings.neuralRenderingCentralAreaPercent,
			NeuralRendering::kMinimumCentralAreaPercent, NeuralRendering::kMaximumCentralAreaPercent);
		settings.neuralRenderingCentralFeatherPixels = std::min(settings.neuralRenderingCentralFeatherPixels, NeuralRendering::kMaximumCentralFeatherPixels);
		settings.neuralRenderingBlendFeather =
			ClampFoveatedBlendFeather(settings.neuralRenderingBlendFeather);
		auto characterSettings = NeuralRendering::GetUpscalingCharacterSettings(settings);
		NeuralRendering::SanitizeCharacterSettings(characterSettings);
		NeuralRendering::ApplyUpscalingCharacterSettings(settings, characterSettings);
		// Character selection is enforced by CSX's deterministic composite. Keep
		// Feature 18 on its known-working automatic-mask invocation.
		settings.neuralRenderingAutoMask = true;
		settings.neuralRenderingUICorrection = false;
		settings.foveatedBlendFalloff = FoveatedBlendPolicy::ClampFalloff(settings.foveatedBlendFalloff);
		settings.foveatedCenterArea = ClampFoveatedCenterScale(settings.foveatedCenterArea);
		settings.foveatedOuterBlendFeather = ClampFoveatedBlendFeather(settings.foveatedOuterBlendFeather);
		settings.foveatedCenterHorizontalScale = ClampFoveatedCenterHorizontalScale(settings.foveatedCenterHorizontalScale);
		settings.foveatedLeftEyeMaskOffsetX = ClampFoveatedMaskOffsetAdjustment(settings.foveatedLeftEyeMaskOffsetX);
		settings.foveatedLeftEyeMaskOffsetY = ClampFoveatedMaskOffsetAdjustment(settings.foveatedLeftEyeMaskOffsetY);
		settings.foveatedRightEyeMaskOffsetX = ClampFoveatedMaskOffsetAdjustment(settings.foveatedRightEyeMaskOffsetX);
		settings.foveatedRightEyeMaskOffsetY = ClampFoveatedMaskOffsetAdjustment(settings.foveatedRightEyeMaskOffsetY);
		if (globals::game::isVR)
			FoveatedMaskCalibration::InheritFovOnlyBoundary(settings);
		else
			settings.periphery_taa_center_area = ClampFoveatedCenterScale(settings.periphery_taa_center_area);
		NeuralRendering::NormalizeRenderingCoverage(settings, globals::game::isVR);
	}

	bool IsDefaultFoveatedMaskGeometry(const Upscaling::Settings& settings)
	{
		Upscaling::Settings defaults{};
		FoveatedMaskCalibration::InheritFovOnlyBoundary(defaults);
		auto nearlyEqual = [](float lhs, float rhs) {
			return std::abs(lhs - rhs) <= 0.0001f;
		};

		return !FoveatedMaskCalibration::IsValid(settings.foveatedCalibrationReference) &&
		       nearlyEqual(settings.foveatedCenterArea, defaults.foveatedCenterArea) &&
		       nearlyEqual(settings.foveatedCenterHorizontalScale, defaults.foveatedCenterHorizontalScale) &&
		       nearlyEqual(settings.foveatedLeftEyeMaskOffsetX, defaults.foveatedLeftEyeMaskOffsetX) &&
		       nearlyEqual(settings.foveatedLeftEyeMaskOffsetY, defaults.foveatedLeftEyeMaskOffsetY) &&
		       nearlyEqual(settings.foveatedRightEyeMaskOffsetX, defaults.foveatedRightEyeMaskOffsetX) &&
		       nearlyEqual(settings.foveatedRightEyeMaskOffsetY, defaults.foveatedRightEyeMaskOffsetY) &&
		       nearlyEqual(settings.periphery_taa_center_area, defaults.periphery_taa_center_area) &&
		       nearlyEqual(settings.periphery_taa_outer_scale, defaults.periphery_taa_outer_scale) &&
		       nearlyEqual(settings.periphery_taa_center_blend_feather, defaults.periphery_taa_center_blend_feather);
	}

	bool SupportsFoveatedVendorDispatch(Upscaling::UpscaleMethod a_upscaleMethod)
	{
		if (!globals::game::isVR)
			return false;

		switch (a_upscaleMethod) {
		case Upscaling::UpscaleMethod::kDLSS:
			return true;
		case Upscaling::UpscaleMethod::kFSR:
			return true;
		default:
			return false;
		}
	}

	bool IsFoveatedVendorDispatchRequested(const Upscaling::Settings& settings, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		return SupportsFoveatedVendorDispatch(a_upscaleMethod) && settings.foveatedVendorDispatch;
	}

	bool IsFoveatedMaskConfigured(const Upscaling::Settings& settings, Upscaling::UpscaleMethod a_upscaleMethod, bool usePeripheryTAAProfile)
	{
		return IsFoveatedVendorDispatchRequested(settings, a_upscaleMethod) &&
		       FoveatedCommon::IsActiveCoverage(GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile).centerScale);
	}

	bool ResolveFoveatedVendorDispatch(const Upscaling::Settings& settings, Upscaling::UpscaleMethod a_upscaleMethod, bool a_neuralRenderingEnabled)
	{
		if (a_neuralRenderingEnabled && a_upscaleMethod == Upscaling::UpscaleMethod::kDLSS &&
			NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode) == NeuralRendering::RenderingMode::ReducedResolution &&
			!settings.neuralRenderingRenderscaleFov)
			return globals::game::isVR;
		const bool usePeripheryTAAProfile = settings.periphery_taa_enable && !Upscaling::IsNeuralRenderingEnabled(settings);
		return IsFoveatedMaskConfigured(settings, a_upscaleMethod, usePeripheryTAAProfile);
	}
}

bool Upscaling::IsSharedFoveatedMaskActive() const
{
	if (!REL::Module::IsVR() || !loaded)
		return false;
	const auto profile = GetActiveUpscalingFoveatedProfile();
	return profile.available && FoveatedCommon::IsActiveCoverage(profile.sharedVisibleScale);
}

bool Upscaling::SetFoveatedUpscalingEnabled(bool a_enabled)
{
	if (!globals::game::isVR || !loaded || !globals::state ||
		(a_enabled && !SupportsFoveatedVendorDispatch(GetUpscaleMethod())))
		return false;
	if (settings.foveatedVendorDispatch == a_enabled)
		return true;

	const auto previousSettings = settings;
	settings.foveatedVendorDispatch = a_enabled;
	if (!HandleNeuralRenderingSettingsTransition(previousSettings, "VR FOV coverage")) {
		settings = previousSettings;
		return false;
	}
	if (a_enabled) {
		globals::features::screenSpaceShadows.bendSettings.EnableFoveated = 1u;
		globals::features::screenSpaceGI.SetFoveationEnabled(true);
	}
	InvalidateFrameScopedUpscalingState();
	if (globals::menu)
		globals::menu->RequestSettingsDirtyCheck();
	return true;
}

float Upscaling::GetFoveatedBlendFalloff() const
{
	return FoveatedBlendPolicy::EffectiveFalloff(globals::game::isVR && settings.foveatedBlendCurveEnabled, settings.foveatedBlendFalloff);
}

bool Upscaling::SetFoveatedBlendCurve(bool a_enabled, float a_falloff)
{
	if (!globals::game::isVR || !loaded || !globals::state)
		return false;
	const float falloff = FoveatedBlendPolicy::ClampFalloff(a_falloff);
	if (settings.foveatedBlendCurveEnabled == a_enabled && settings.foveatedBlendFalloff == falloff)
		return true;

	const float previousFalloff = GetFoveatedBlendFalloff();
	settings.foveatedBlendCurveEnabled = a_enabled;
	settings.foveatedBlendFalloff = falloff;
	if (previousFalloff != GetFoveatedBlendFalloff()) {
		RequestHistoryReset();
		InvalidateFrameScopedUpscalingState();
	}
	if (globals::menu)
		globals::menu->RequestSettingsDirtyCheck();
	return true;
}

bool Upscaling::IsFoveatedVendorDispatchEnabled(UpscaleMethod a_upscaleMethod) const
{
	return ResolveFoveatedVendorDispatch(settings, a_upscaleMethod, IsNeuralRenderingRequested());
}

bool Upscaling::IsFSRRuntimePathActive(UpscaleMethod a_upscaleMethod) const
{
	return a_upscaleMethod == UpscaleMethod::kFSR &&
	       !fidelityFX.IsRuntimeUpscalerFailureLatched() &&
	       fidelityFX.ShouldUseRuntimeUpscalerForFSR();
}

bool Upscaling::IsFSRRuntimeFsr4PathActive(UpscaleMethod a_upscaleMethod) const
{
	return a_upscaleMethod == UpscaleMethod::kFSR &&
	       !fidelityFX.IsRuntimeUpscalerFailureLatched() &&
	       fidelityFX.ShouldRequestRuntimeFsr4();
}

bool Upscaling::UseActiveFoveatedPeripheryTAAProfile() const
{
	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	return IsPeripheryTAAEnabled(upscaleMethod);
}

bool Upscaling::IsActiveUpscalingFoveatedProfileAvailable() const
{
	const bool usePeripheryTAAProfile = settings.periphery_taa_enable && !Upscaling::IsNeuralRenderingEnabled(settings);
	return IsFoveatedMaskConfigured(settings, GetRuntimeUpscaleMethod(), usePeripheryTAAProfile);
}

bool Upscaling::IsNeuralRenderingFovConfigurationAvailable() const
{
	return IsNeuralRenderingFovConfigurationAvailable(GetRuntimeUpscaleMethod());
}

bool Upscaling::IsNeuralRenderingFovConfigurationAvailable(UpscaleMethod a_upscaleMethod) const
{
	return loaded && IsFoveatedMaskConfigured(settings, a_upscaleMethod, false);
}

const char* Upscaling::GetFoveatedUpscalingModeName(FoveatedUpscalingMode a_mode)
{
	switch (a_mode) {
	case FoveatedUpscalingMode::CenterOnly:
		return "FOV only";
	case FoveatedUpscalingMode::PeripheralTAA:
		return "FOV + TAA";
	case FoveatedUpscalingMode::Disabled:
	default:
		return "Off";
	}
}

Upscaling::ActiveUpscalingFoveatedProfile Upscaling::GetActiveUpscalingFoveatedProfile() const
{
	ActiveUpscalingFoveatedProfile profile{};
	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	profile.available = IsActiveUpscalingFoveatedProfileAvailable();
	if (!profile.available)
		return profile;

	profile.usesPeripheryTAAOuterMask = IsPeripheryTAAEnabled(upscaleMethod);
	profile.mode = profile.usesPeripheryTAAOuterMask ? FoveatedUpscalingMode::PeripheralTAA : FoveatedUpscalingMode::CenterOnly;

	const auto maskParams = GetFoveatedMaskProfileParams(settings, profile.usesPeripheryTAAOuterMask);
	profile.vendorCenterScale = maskParams.centerScale;

	profile.sharedVisibleScale = ClampFoveatedCenterScale(settings.foveatedCenterArea);
	profile.sharedVisibleFeather = GetNormalFoveatedBlendFeather(settings, false);
	if (profile.usesPeripheryTAAOuterMask && FoveatedMaskCalibration::UsesIndependentLegacyTaaProfile(settings)) {
		profile.sharedVisibleScale = ClampPeripheryTAAOuterScaleForCenter(settings.periphery_taa_outer_scale, maskParams.centerScale);
		profile.sharedVisibleFeather = FoveatedCommon::kCenterFeather;
	}
	profile.centerHorizontalScale = maskParams.centerHorizontalScale;
	profile.centerOffsets = GetResolvedFoveatedMaskCenterOffsets(profile.usesPeripheryTAAOuterMask);
	if (!globals::game::isVR)
		profile.centerOffsets[1] = { 0.0f, 0.0f };
	return profile;
}

float Upscaling::GetActiveFoveatedSharedVisibleScale() const
{
	return GetActiveUpscalingFoveatedProfile().sharedVisibleScale;
}

float Upscaling::GetActiveFoveatedCenterHorizontalScale() const
{
	if (!globals::game::isVR)
		return 1.0f;

	return GetActiveUpscalingFoveatedProfile().centerHorizontalScale;
}

float2 Upscaling::GetDefaultFoveatedMaskCenterOffset(uint32_t eyeIndex) const
{
	(void)eyeIndex;
	return { 0.0f, 0.0f };
}

float2 Upscaling::GetResolvedFoveatedMaskCenterOffset(uint32_t eyeIndex, bool usePeripheryTAAProfile) const
{
	float2 resolved = GetDefaultFoveatedMaskCenterOffset(eyeIndex);
	const bool isLeftEye = eyeIndex == 0;
	const auto params = GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile);
	const float userAdjustX = isLeftEye ? params.leftOffsetX : params.rightOffsetX;
	const float userAdjustY = isLeftEye ? params.leftOffsetY : params.rightOffsetY;
	resolved.x += ClampFoveatedMaskOffsetAdjustment(userAdjustX);
	resolved.y += ClampFoveatedMaskOffsetAdjustment(userAdjustY);

	const bool legacyCenter = usePeripheryTAAProfile && FoveatedMaskCalibration::UsesIndependentLegacyTaaProfile(settings);
	resolved.x = FoveatedCommon::ResolveMaskOffsetX(resolved.x, legacyCenter ? params.centerScale : ClampFoveatedCenterScale(settings.foveatedCenterArea), params.centerHorizontalScale,
		!isLeftEye, globals::game::isVR);

	resolved.x = std::clamp(resolved.x, kFoveatedMaskOffsetResolvedMin, kFoveatedMaskOffsetResolvedMax);
	resolved.y = std::clamp(resolved.y, kFoveatedMaskOffsetResolvedMin, kFoveatedMaskOffsetResolvedMax);
	return resolved;
}

std::array<float2, 2> Upscaling::GetResolvedFoveatedMaskCenterOffsets(bool usePeripheryTAAProfile) const
{
	return { GetResolvedFoveatedMaskCenterOffset(0, usePeripheryTAAProfile), GetResolvedFoveatedMaskCenterOffset(1, usePeripheryTAAProfile) };
}

std::array<float2, 2> Upscaling::GetActiveResolvedFoveatedMaskCenterOffsets() const
{
	return GetActiveUpscalingFoveatedProfile().centerOffsets;
}

bool Upscaling::GetRuntimeFoveatedRegionDimensions(uint32_t& a_inputWidthPerEye, uint32_t& a_inputHeight, uint32_t& a_outputWidthPerEye, uint32_t& a_outputHeight) const
{
	a_inputWidthPerEye = 0;
	a_inputHeight = 0;
	a_outputWidthPerEye = 0;
	a_outputHeight = 0;

	if (runtimeResolutionPlan.foveatedRegion.IsValid()) {
		a_inputWidthPerEye = runtimeResolutionPlan.foveatedRegion.inputWidthPerEye;
		a_inputHeight = runtimeResolutionPlan.foveatedRegion.inputHeight;
		a_outputWidthPerEye = runtimeResolutionPlan.foveatedRegion.outputWidthPerEye;
		a_outputHeight = runtimeResolutionPlan.foveatedRegion.outputHeight;
		return a_inputWidthPerEye > 0 && a_inputHeight > 0 && a_outputWidthPerEye > 0 && a_outputHeight > 0;
	}

	auto* state = globals::state;
	if (!state)
		return false;

	float2 outputSize = runtimeResolutionPlan.finalOutputSize;
	float2 renderSize = runtimeResolutionPlan.engineRenderSize;
	if (outputSize.x <= 0.0f || outputSize.y <= 0.0f)
		outputSize = state->screenSize;
	if (renderSize.x <= 0.0f || renderSize.y <= 0.0f)
		renderSize = Util::ConvertToDynamic(outputSize);

	const uint32_t eyeDivisor = globals::game::isVR ? 2u : 1u;
	a_inputWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(renderSize.x) / eyeDivisor);
	a_inputHeight = ClampPositiveDimension(renderSize.y);
	a_outputWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(outputSize.x) / eyeDivisor);
	a_outputHeight = ClampPositiveDimension(outputSize.y);
	return true;
}

bool Upscaling::BuildFoveatedDispatchRects(uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, bool isVR, float centerScale, float centerFeather, float centerHorizontalScale, UpscaleMethod a_upscaleMethod, bool usePeripheryTAAProfile, const ActiveUpscalingFoveatedProfile* sharedMaskProfile)
{
	if (sharedMaskProfile && !sharedMaskProfile->available)
		return false;
	const bool fullImage = sharedMaskProfile ?
	                           !FoveatedCommon::IsActiveCoverage(sharedMaskProfile->sharedVisibleScale) :
	                           IsNeuralRenderingRequested() &&
	                               !NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov);
	if (fullImage) {
		centerScale = 1.0f;
		centerHorizontalScale = 1.0f;
		centerFeather = 0.0f;
		usePeripheryTAAProfile = false;
	}
	if (sharedMaskProfile && !fullImage) {
		centerScale = sharedMaskProfile->sharedVisibleScale;
		centerHorizontalScale = sharedMaskProfile->centerHorizontalScale;
		centerFeather = sharedMaskProfile->sharedVisibleFeather;
		usePeripheryTAAProfile = false;
	} else if (!sharedMaskProfile) {
		centerFeather = GetFoveatedReconstructionSupportFeather(
			settings,
			centerFeather,
			a_upscaleMethod == UpscaleMethod::kDLSS);
	}
	centerScale = ClampFoveatedCenterScale(centerScale);
	centerHorizontalScale = ClampFoveatedCenterHorizontalScale(centerHorizontalScale);
	const float taaOuterScale = usePeripheryTAAProfile ?
	                                ClampPeripheryTAAOuterScaleForCenter(
										settings.periphery_taa_outer_scale,
										centerScale) :
	                                0.0f;

	auto& cache = foveatedRectCache;
	auto centerOffsets = sharedMaskProfile ? sharedMaskProfile->centerOffsets :
	                                         GetResolvedFoveatedMaskCenterOffsets(usePeripheryTAAProfile);
	if (fullImage)
		centerOffsets = {};
	if (!isVR)
		centerOffsets[1] = { 0.0f, 0.0f };
	const bool cacheDirty =
		cache.inputWidthPerEye != inputWidthPerEye ||
		cache.inputHeight != inputHeight ||
		cache.outputWidthPerEye != outputWidthPerEye ||
		cache.outputHeight != outputHeight ||
		cache.isVR != isVR ||
		std::abs(cache.centerScale - centerScale) > 1e-6f ||
		cache.centerFeather != centerFeather ||
		std::abs(cache.centerHorizontalScale - centerHorizontalScale) > 1e-6f ||
		std::abs(cache.peripheryTAAOuterScale - taaOuterScale) > 1e-6f ||
		std::abs(cache.centerOffsets[0].x - centerOffsets[0].x) > 1e-6f ||
		std::abs(cache.centerOffsets[0].y - centerOffsets[0].y) > 1e-6f ||
		(isVR && (std::abs(cache.centerOffsets[1].x - centerOffsets[1].x) > 1e-6f ||
					 std::abs(cache.centerOffsets[1].y - centerOffsets[1].y) > 1e-6f));

	if (!cacheDirty)
		return true;

	cache.inputWidthPerEye = inputWidthPerEye;
	cache.inputHeight = inputHeight;
	cache.outputWidthPerEye = outputWidthPerEye;
	cache.outputHeight = outputHeight;
	cache.isVR = isVR;
	cache.centerScale = centerScale;
	cache.centerFeather = centerFeather;
	cache.centerHorizontalScale = centerHorizontalScale;
	cache.peripheryTAAOuterScale = taaOuterScale;
	cache.centerOffsets = centerOffsets;
	cache.rects = {};

	const auto plan = FoveatedRegionPlan::Build(
		inputWidthPerEye,
		inputHeight,
		outputWidthPerEye,
		outputHeight,
		isVR,
		centerScale,
		centerFeather,
		centerHorizontalScale,
		centerOffsets,
		0u,
		taaOuterScale);
	cache.plan = plan;

	auto copyEyeRect = [&](uint32_t eyeIndex) {
		const auto& eye = plan.eyes[eyeIndex];
		if (!eye.IsValid())
			return;

		auto& rect = cache.rects[eyeIndex];
		rect.outputOffsetX = eye.output.minX;
		rect.outputOffsetY = eye.output.minY;
		rect.outputWidth = eye.output.Width();
		rect.outputHeight = eye.output.Height();
		rect.inputOffsetX = eye.input.minX;
		rect.inputOffsetY = eye.input.minY;
		rect.inputWidth = eye.input.Width();
		rect.inputHeight = eye.input.Height();
	};

	copyEyeRect(0);
	if (isVR)
		copyEyeRect(1);

	return true;
}

bool Upscaling::GetFoveatedEncodeRegions(uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, UpscaleMethod a_upscaleMethod, bool usePeripheryTAAProfile, bool usePeripheryTAAPath, std::array<FoveatedEncodeRegion, 2>& outRegions)
{
	outRegions = {};

	const auto foveatedProfile = GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile);
	const float centerFeather = GetNormalFoveatedBlendFeather(
		settings, usePeripheryTAAPath);
	if (!BuildFoveatedDispatchRects(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight, true, foveatedProfile.centerScale, centerFeather, foveatedProfile.centerHorizontalScale, a_upscaleMethod, usePeripheryTAAProfile))
		return false;

	auto includeInputRect = [&](FoveatedEncodeRegion& region, uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY) {
		minX = std::min(minX, inputWidthPerEye);
		minY = std::min(minY, inputHeight);
		maxX = std::min(maxX, inputWidthPerEye);
		maxY = std::min(maxY, inputHeight);
		if (maxX <= minX || maxY <= minY)
			return;

		if (!region.valid) {
			region.minX = minX;
			region.minY = minY;
			region.maxX = maxX;
			region.maxY = maxY;
			region.valid = true;
		} else {
			region.minX = std::min(region.minX, minX);
			region.minY = std::min(region.minY, minY);
			region.maxX = std::max(region.maxX, maxX);
			region.maxY = std::max(region.maxY, maxY);
		}
	};

	for (uint32_t eye = 0; eye < 2; ++eye) {
		const auto& eyePlan = foveatedRectCache.plan.eyes[eye];
		if (!eyePlan.encodeInput.IsValid())
			return false;

		includeInputRect(outRegions[eye], eyePlan.encodeInput.minX, eyePlan.encodeInput.minY, eyePlan.encodeInput.maxX, eyePlan.encodeInput.maxY);
		if (!outRegions[eye].valid)
			return false;
	}

	return true;
}
