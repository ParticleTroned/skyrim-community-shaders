#pragma once

// Independent key oracle: normalization stays frozen even when production policy changes.
namespace NeuralSettingsKeyReference
{
	uint64_t HashResourceCheckValue(uint64_t a_hash, uint64_t a_value)
	{
		return a_hash ^ (a_value + 0x9E3779B97F4A7C15ull + (a_hash << 6) + (a_hash >> 2));
	}

	uint64_t QuantizeResourceCheckFloat(float a_value)
	{
		return std::isfinite(a_value) ? static_cast<uint64_t>(static_cast<int64_t>(std::llround(a_value * 100000.0f))) : 0ull;
	}

	uint64_t BuildNeuralRenderingSettingsKey(const Upscaling::Settings& requestedSettings, bool includeCropMode = true)
	{
		auto a_settings = requestedSettings;
		a_settings.neuralRenderingMode = a_settings.neuralRenderingMode == 2u ? 2u : 0u;
		const float coverage = std::isfinite(a_settings.foveatedCenterArea) ?
		                           std::clamp(a_settings.foveatedCenterArea, 0.25f, 1.0f) :
		                           1.0f;
		const bool masked = globals::game::isVR && a_settings.foveatedVendorDispatch && coverage < 0.999f;
		a_settings.neuralRenderingFovOnly = masked;
		a_settings.neuralRenderingRenderscaleFov = masked;
		uint64_t hash = 0xCBF29CE484222325ull;
		auto add = [&](uint64_t a_value) {
			hash = HashResourceCheckValue(hash, a_value);
		};
		auto addFloat = [&](float a_value) {
			add(QuantizeResourceCheckFloat(a_value));
		};

		add(a_settings.neuralRenderingMode);
		add(a_settings.neuralRenderingFovOnly);
		add(a_settings.neuralRenderingRenderscaleFov);
		const bool enabled = a_settings.neuralRenderingEnabled;
		add(enabled);
		if (!enabled)
			return hash;

		const auto mode = NeuralRendering::ClampRenderingMode(a_settings.neuralRenderingMode);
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
		if (!foveatedRequested && !NeuralRendering::RequiresFoveatedMask(mode, a_settings.neuralRenderingFovOnly, globals::game::isVR, a_settings.neuralRenderingRenderscaleFov))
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
