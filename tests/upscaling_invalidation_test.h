std::array<uint64_t, 3> InvalidationKeys(const Upscaling& upscaling)
{
	return { BuildUpscalingResourceMutationSettingsKey(upscaling.settings),
		BuildResourceCheckStableKey(upscaling, upscaling.runtimeMethod),
		BuildFSRResourceLifecycleRequestKey(upscaling, upscaling.runtimeMethod) };
}

void CheckUpscalingInvalidation()
{
	using Method = Upscaling::UpscaleMethod;
	using Mode = NeuralRendering::RenderingMode;
	Upscaling::fidelityFX = {};
	providerInstalled = true;
	for (const bool vr : { false, true })
		for (const auto method : { Method::kDLSS, Method::kFSR })
			for (const bool taa : { false, true })
				for (const bool enabled : { false, true })
					for (const auto mode : { Mode::FullResolution, Mode::ReducedResolution }) {
						if (taa && enabled)
							continue;
						globals::game::isVR = vr;
						Upscaling upscaling;
						upscaling.runtimeMethod = method;
						auto& settings = upscaling.settings;
						settings.foveatedVendorDispatch = true;
						settings.periphery_taa_enable = taa;
						settings.periphery_taa_outer_scale = settings.foveatedCenterArea;
						settings.neuralRenderingEnabled = enabled;
						settings.neuralRenderingMode = static_cast<uint>(mode);
						NeuralRendering::NormalizeRenderingCoverage(settings, vr);
						settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(settings);
						const auto keys = InvalidationKeys(upscaling);
						upscaling.UpdateHistoryResetState(method);
						Require(upscaling.historyResets == 1, "History must initialize exactly once");
						for (auto member : { &Upscaling::Settings::foveatedOuterBlendFeather,
								 &Upscaling::Settings::neuralRenderingBlendFeather }) {
							settings.*member = 0.02f;
							settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(settings);
							Require(InvalidationKeys(upscaling) == keys, "Saved outer-feather metadata must not change resource or recovery identity");
							upscaling.UpdateHistoryResetState(method);
							Require(upscaling.historyResets == 1, "Saved outer-feather metadata must not reset temporal history");
						}
						settings.foveatedDisableOuterFeather = false;
						Require(InvalidationKeys(upscaling) == keys, "The retired outer toggle must not change effective resource identity");
						upscaling.UpdateHistoryResetState(method);
						Require(upscaling.historyResets == 1, "The retired outer toggle must not reset hard-mask history");
						settings.foveatedBlendCurveEnabled = true;
						settings.foveatedBlendFalloff = 2.0f;
						Require(InvalidationKeys(upscaling) == keys, "Blend curves do not change resource dimensions");
						upscaling.UpdateHistoryResetState(method);
						Require(upscaling.historyResets == (vr && taa ? 2u : 1u),
							"Only an active inner TAA transition may reset history for its blend curve");
					}

	globals::game::isVR = true;
	for (const auto method : { Method::kDLSS, Method::kFSR }) {
		Upscaling upscaling;
		upscaling.runtimeMethod = method;
		auto& settings = upscaling.settings;
		settings.neuralRenderingEnabled = false;
		settings.foveatedVendorDispatch = true;
		settings.periphery_taa_enable = true;
		settings.periphery_taa_outer_scale = settings.foveatedCenterArea;
		settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(settings);
		upscaling.UpdateHistoryResetState(method);
		for (auto member : { &Upscaling::Settings::periphery_taa_center_blend_feather,
				 &Upscaling::Settings::periphery_taa_center_area }) {
			const auto before = InvalidationKeys(upscaling);
			const auto resets = upscaling.historyResets;
			settings.*member += 0.02f;
			const auto after = InvalidationKeys(upscaling);
			for (size_t i = 0; i < before.size(); ++i)
				Require(before[i] != after[i], "Active TAA inner support must remain in resource and recovery identity");
			upscaling.UpdateHistoryResetState(method);
			Require(upscaling.historyResets == resets + 1, "Active TAA inner support must reset temporal history");
		}
		settings.periphery_taa_outer_scale = 0.8f;
		settings.foveatedMaskSetup.finished = false;
		settings.foveatedMaskSetup.legacyTaa = FoveatedMaskCalibration::CaptureLegacyTaaProfile(settings, false);
		upscaling.UpdateHistoryResetState(method);
		const auto legacyKeys = InvalidationKeys(upscaling);
		const auto legacyResets = upscaling.historyResets;
		settings.periphery_taa_outer_scale = 0.9f;
		settings.foveatedMaskSetup.legacyTaa = FoveatedMaskCalibration::CaptureLegacyTaaProfile(settings, false);
		const auto changedLegacyKeys = InvalidationKeys(upscaling);
		for (size_t i = 0; i < legacyKeys.size(); ++i)
			Require(legacyKeys[i] != changedLegacyKeys[i], "Independent legacy TAA ring geometry must retain its resource identity");
		upscaling.UpdateHistoryResetState(method);
		Require(upscaling.historyResets == legacyResets + 1, "Independent legacy ring changes must reset history");

		settings.periphery_taa_enable = false;
		settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(settings);
		upscaling.UpdateHistoryResetState(method);
		for (auto member : { &Upscaling::Settings::foveatedCenterArea,
				 &Upscaling::Settings::foveatedCenterHorizontalScale,
				 &Upscaling::Settings::foveatedLeftEyeMaskOffsetX,
				 &Upscaling::Settings::foveatedRightEyeMaskOffsetY }) {
			const auto before = InvalidationKeys(upscaling);
			const auto resets = upscaling.historyResets;
			settings.*member += 0.02f;
			const auto after = InvalidationKeys(upscaling);
			for (size_t i = 0; i < before.size(); ++i)
				Require(before[i] != after[i], "Hard FOV geometry must retain resource and recovery invalidation");
			upscaling.UpdateHistoryResetState(method);
			Require(upscaling.historyResets == resets + 1, "Hard FOV geometry must reset history");
		}
		const auto beforePreview = InvalidationKeys(upscaling);
		const auto resets = upscaling.historyResets;
		settings.foveatedPeripheryMaskVisualization = true;
		Require(InvalidationKeys(upscaling)[0] != beforePreview[0], "Preview must invalidate the mutation key");
		upscaling.UpdateHistoryResetState(method);
		Require(upscaling.historyResets == resets + 1, "Preview transitions must reset history");
	}

	Upscaling upscaling;
	auto& settings = upscaling.settings;
	settings.foveatedVendorDispatch = true;
	settings.neuralRenderingMode = static_cast<uint>(Mode::FullResolution);
	NeuralRendering::NormalizeRenderingCoverage(settings, true);
	upscaling.UpdateHistoryResetState(Method::kDLSS);
	const auto finalLdrKey = BuildUpscalingResourceMutationSettingsKey(settings);
	settings.neuralRenderingMode = static_cast<uint>(Mode::ReducedResolution);
	NeuralRendering::NormalizeRenderingCoverage(settings, true);
	Require(BuildUpscalingResourceMutationSettingsKey(settings) != finalLdrKey, "NR insertion changes must retain resource mutation identity");
	upscaling.UpdateHistoryResetState(Method::kDLSS);
	Require(upscaling.historyResets == 2, "Leaving final-LDR NR must retain its temporal reset");
	const auto recovery = BuildFSRResourceLifecycleRequestKey(upscaling, Method::kFSR);
	++upscaling.contractGeneration;
	Require(BuildFSRResourceLifecycleRequestKey(upscaling, Method::kFSR) != recovery, "Vendor contract changes must retain recovery identity");
}
