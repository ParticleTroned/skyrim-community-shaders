#include "MenuDevBenchBridge.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Utils/Finite.h"
#	include "Api/DevBenchJson.h"

#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Api/FeatureSettingsMutation.h"
#	include "Menu/FeatureMutationTargets.h"
#	include "BuildProvenance.h"
#	include "Features/AdaptiveBalanceBloomControls.h"
#	include "Features/AdaptiveBalanceGodraySettings.h"
#	include "Features/AdaptiveBrightness.h"
#	include "Features/WaterHorizonRenderer.h"
#	include "Features/DynamicCubemaps.h"
#	include "Features/ExtendedMaterials.h"
#	include "Features/FoliageLighting.h"
#	include "Features/GrassCollision.h"
#	include "Features/GrassOptimizations.h"
#	include "Features/GrassOptimizations/GrassBucketRenderer.h"
#	include "Features/LinearLighting.h"
#	include "Features/ScreenSpaceGI.h"
#	include "Features/ScreenSpaceShadows.h"
#	include "Features/ScreenshotFeature.h"
#	include "Features/SkySync.h"
#	include "Features/TerrainVariation.h"
#	include "Features/UnifiedWater.h"
#	include "Features/Upscaling.h"
#	include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#	include "Features/VR.h"
#	include "Features/VRDepthCullingTemporal.h"
#	include "Globals.h"
#	include "Menu.h"
#	include "Menu/StartupMemoryWarning.h"
#	include "Utils/UIPreferences.h"
#	include "Features/PerformanceOverlay.h"
#	include "Menu/SettingsPage.h"
#	include "Menu/VisualsProfiles.h"
#	include "Menu/VisualsWeather.h"
#	include "Utils/WeatherFilter.h"
#	include "Presets/LookProfiles.h"
#	include "Menu/SettingsActions.h"
#	include "Menu/SettingsNavigation.h"
#	include "Menu/SettingsSearch.h"
#	include "Menu/FeatureListRenderer.h"
#	include "Menu/ExternalSettingsPage.h"
#	include "Menu/PerformanceTuningRenderer.h"
#	include "MenuDevBenchPreflightPolicy.h"
#	include "MenuDepthCullingSettingsPolicy.h"
#	include "MenuDepthOfFieldSettingsPolicy.h"
#	include "State.h"
#	include "TruePBR.h"
#	include "Utils/StringUtils.h"
#	include "Features/GrassLighting.h"

#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>

#	include <algorithm>
#	include <array>
#	include <atomic>
#	include <cmath>
#	include <cstdint>
#	include <functional>
#	include <limits>
#	include <stdexcept>
#	include <string>
#	include <string_view>

namespace
{
	using json = nlohmann::json;
	std::atomic_bool g_installAttempted{ false };
	std::atomic_bool g_registered{ false };

	json VisualsProfileUIStatus()
	{
		const auto& state = MenuUI::VisualsProfileExchange();
		const auto& folder = state.exportPicker.directory;
		return { { "mode", state.mode == 0 ? "import" : "export" },
			{ "exportFolder", Util::PathToUtf8(folder.empty() ? Presets::LookProfiles::ExportPath() : folder) },
			{ "usesDefaultFolder", folder.empty() }, { "includeVisuals", state.includeVisuals }, { "includeInterface", state.includeInterface } };
	}

	json AdaptiveBalanceDepthOfFieldStatus()
	{
		const auto& balance = globals::features::adaptiveBrightness;
		const auto scene = AdaptiveBalanceDepthOfField::GetLiveSceneSettings();
		const auto underwater = AdaptiveBalanceDepthOfField::GetLiveUnderwaterSettings();
		return {
			{ "settings", balance.settings.depthOfField },
			{ "overridesActive", AdaptiveBalanceDepthOfField::IsRuntimeEnabled() },
			{ "correctionActive", AdaptiveBalanceDepthOfField::IsCorrectionEnabled() },
			{ "sceneDataAvailable", scene.has_value() },
			{ "underwaterDataAvailable", underwater.has_value() },
			{ "scene", scene ? json(*scene) : json(nullptr) },
			{ "underwater", underwater ? json(*underwater) : json(nullptr) }
		};
	}

	json MotionSharpeningStatus()
	{
		const auto& upscaling = globals::features::upscaling;
		const auto& settings = upscaling.settings;
		const auto sharpener = upscaling.GetDLSSSharpenerMode();
		const bool luma = sharpener == Upscaling::DLSSSharpenerMode::LumaUnsharp;
		return {
			{ "enabled", settings.motionAdaptiveRCAS },
			{ "adjustment", settings.motionSharpnessAdjustment },
			{ "thresholdPixels", settings.motionSharpnessThreshold },
			{ "strengthCap", settings.motionSharpnessCap },
			{ "applicable", upscaling.GetRuntimeUpscaleMethod() == Upscaling::UpscaleMethod::kDLSS &&
								sharpener != Upscaling::DLSSSharpenerMode::Off && settings.sharpnessDLSS > 0.0f },
			{ "sharpener", sharpener == Upscaling::DLSSSharpenerMode::Off ? "off" : luma ? "luma_unsharp" :
																						   "rcas" },
			{ "lastDispatch", sharpener == Upscaling::DLSSSharpenerMode::Off ? "not_applicable" :
							  luma                                           ? Upscaling::lumaSharpen.GetMotionAdaptiveStatus() :
																			   Upscaling::rcas.GetMotionAdaptiveStatus() },
			{ "lastRCASDispatch", Upscaling::rcas.GetMotionAdaptiveStatus() },
			{ "lastLumaDispatch", Upscaling::lumaSharpen.GetMotionAdaptiveStatus() },
		};
	}

	struct CocPreflightSnapshot
	{
		MenuDevBenchPreflightPolicy::State state;
		bool stabilizerFileExists = false;
		bool stabilizerFileReadable = false;
		bool stabilizerSwitchingEnabled = false;
		bool stabilizerHasUpscalingProfile = false;
		std::string stabilizerIniName;
		std::string logLevel;
		int logLevelValue = 0;
	};

	CocPreflightSnapshot CaptureCocPreflightSnapshot()
	{
		auto* state = globals::state;
		auto& upscaling = globals::features::upscaling;
		const auto& settings = upscaling.settings;
		const auto& stabilizer = upscaling.GetVRFpsStabilizerSessionConfig();
		const auto logLevel = state ? state->GetLogLevel() : spdlog::level::off;

		return {
			.state = {
				.vr = globals::game::isVR,
				.inGame = state &&
			              !state->isMainMenuOpen &&
			              !state->isLoadingMenuOpen &&
			              RE::PlayerCharacter::GetSingleton() != nullptr,
				.stabilizerActiveForSession = upscaling.IsVRFpsStabilizerSyncActive(),
				.developerMode = state && state->IsDeveloperMode(),
				.neuralRenderingEnabled = settings.neuralRenderingEnabled,
				.foveatedVendorDispatch = settings.foveatedVendorDispatch,
				.fovOnlyCalibrated = FoveatedMaskCalibration::HasFovOnlySetup(settings),
				.foveatedCenterArea = settings.foveatedCenterArea,
				.foveatedOuterFeather = 0.0,
				.peripheryTAAEnabled = settings.periphery_taa_enable,
				.peripheryTAACenterArea = settings.periphery_taa_center_area,
				.peripheryTAAOuterScale = settings.periphery_taa_outer_scale,
			},
			.stabilizerFileExists = stabilizer.fileExists,
			.stabilizerFileReadable = stabilizer.fileReadable,
			.stabilizerSwitchingEnabled = stabilizer.upscalingSwitchingEnabled,
			.stabilizerHasUpscalingProfile = stabilizer.HasAnyUpscalingProfile(),
			.stabilizerIniName = stabilizer.path.filename().string(),
			.logLevel = std::string(magic_enum::enum_name(logLevel)),
			.logLevelValue = static_cast<int>(logLevel),
		};
	}

	json CocPreflightSnapshotJson(const CocPreflightSnapshot& a_snapshot, MenuDevBenchPreflightPolicy::Preparation a_preparation)
	{
		const auto& state = a_snapshot.state;
		return {
			{ "ready", MenuDevBenchPreflightPolicy::IsReady(state, a_preparation) },
			{ "vr", state.vr },
			{ "inGame", state.inGame },
			{ "neuralRenderingEnabled", state.neuralRenderingEnabled },
			{ "developerMode", {
								   { "active", state.developerMode },
								   { "logLevel", a_snapshot.logLevel },
								   { "logLevelValue", a_snapshot.logLevelValue },
							   } },
			{ "foveation", {
							   { "ready", MenuDevBenchPreflightPolicy::HasRequiredFoveation(state) },
							   { "foveatedVendorDispatch", state.foveatedVendorDispatch },
							   { "fovOnlyCalibrated", state.fovOnlyCalibrated },
							   { "foveatedCenterArea", state.foveatedCenterArea },
							   { "foveatedOuterFeather", state.foveatedOuterFeather },
							   { "peripheryTAAEnable", state.peripheryTAAEnabled },
							   { "peripheryTAACenterArea", state.peripheryTAACenterArea },
							   { "peripheryTAAOuterScale", state.peripheryTAAOuterScale },
						   } },
			{ "vrFpsStabilizer", {
									 { "activeForSession", state.stabilizerActiveForSession },
									 { "fileExistsAtStartup", a_snapshot.stabilizerFileExists },
									 { "fileReadableAtStartup", a_snapshot.stabilizerFileReadable },
									 { "switchingEnabledAtStartup", a_snapshot.stabilizerSwitchingEnabled },
									 { "hasUpscalingProfileAtStartup", a_snapshot.stabilizerHasUpscalingProfile },
									 { "iniName", a_snapshot.stabilizerIniName },
								 } },
		};
	}

	std::string CocPreflightBlockCode(const CocPreflightSnapshot& a_snapshot, MenuDevBenchPreflightPolicy::Preparation a_preparation)
	{
		if (!a_snapshot.state.vr)
			return "skyrim_vr_required";
		if (!a_snapshot.state.inGame)
			return "in_game_state_required";
		if (a_snapshot.state.neuralRenderingEnabled)
			return "nr_must_be_disabled_for_taa_fixture";
		if (a_preparation == MenuDevBenchPreflightPolicy::Preparation::Coc && !a_snapshot.state.stabilizerActiveForSession)
			return "vr_fps_stabilizer_required";
		if (!a_snapshot.state.fovOnlyCalibrated)
			return "fov_only_calibration_required";
		if (!MenuDevBenchPreflightPolicy::NearlyEqual(a_snapshot.state.foveatedCenterArea,
				MenuDevBenchPreflightPolicy::FovOnlyFixtureScale(a_snapshot.state.foveatedOuterFeather)))
			return "fov_only_fixture_setup_required";
		return "preflight_not_ready";
	}

	json PrepareRuntimePreflight(MenuDevBenchPreflightPolicy::Preparation a_preparation)
	{
		const auto action = a_preparation == MenuDevBenchPreflightPolicy::Preparation::Coc ? "prepare_coc" : "prepare_tuning";
		const auto before = CaptureCocPreflightSnapshot();
		if (!MenuDevBenchPreflightPolicy::CanApplyRuntimeSettings(before.state, a_preparation) || !before.state.fovOnlyCalibrated ||
			!MenuDevBenchPreflightPolicy::NearlyEqual(before.state.foveatedCenterArea,
				MenuDevBenchPreflightPolicy::FovOnlyFixtureScale(before.state.foveatedOuterFeather))) {
			return {
				{ "ok", false },
				{ "action", action },
				{ "applied", false },
				{ "changed", false },
				{ "persisted", false },
				{ "ready", false },
				{ "promptRequired", true },
				{ "errorCode", CocPreflightBlockCode(before, a_preparation) },
				{ "before", CocPreflightSnapshotJson(before, a_preparation) },
				{ "after", CocPreflightSnapshotJson(before, a_preparation) },
			};
		}

		json changes = json::array();
		if (!before.state.developerMode) {
			globals::state->SetLogLevel(spdlog::level::debug);
			changes.push_back("developer_mode");
		}

		auto& settings = globals::features::upscaling.settings;
		if (!settings.foveatedVendorDispatch) {
			settings.foveatedVendorDispatch = true;
			changes.push_back("foveated_vendor_dispatch");
		}
		if (!settings.periphery_taa_enable) {
			settings.periphery_taa_enable = true;
			changes.push_back("periphery_taa");
		}
		if (!MenuDevBenchPreflightPolicy::NearlyEqual(
				settings.periphery_taa_center_area,
				MenuDevBenchPreflightPolicy::kPeripheryTAACenterArea)) {
			settings.periphery_taa_center_area =
				static_cast<float>(MenuDevBenchPreflightPolicy::kPeripheryTAACenterArea);
			changes.push_back("periphery_taa_center_area");
		}
		if (!MenuDevBenchPreflightPolicy::NearlyEqual(
				settings.periphery_taa_outer_scale,
				MenuDevBenchPreflightPolicy::kPeripheryTAAOuterScale)) {
			settings.periphery_taa_outer_scale =
				static_cast<float>(MenuDevBenchPreflightPolicy::kPeripheryTAAOuterScale);
			changes.push_back("periphery_taa_outer_scale");
		}

		FoveatedMaskCalibration::InheritFovOnlyBoundary(settings);
		if (!changes.empty()) {
			globals::features::upscaling.InvalidateFrameScopedUpscalingState();
			globals::features::upscaling.RequestHistoryReset();
		}

		const auto after = CaptureCocPreflightSnapshot();
		const bool ready = MenuDevBenchPreflightPolicy::IsReady(after.state, a_preparation);
		json result = {
			{ "ok", ready },
			{ "action", action },
			{ "applied", true },
			{ "changed", !changes.empty() },
			{ "persisted", false },
			{ "ready", ready },
			{ "promptRequired", !ready },
			{ "changes", std::move(changes) },
			{ "before", CocPreflightSnapshotJson(before, a_preparation) },
			{ "after", CocPreflightSnapshotJson(after, a_preparation) },
		};
		if (!ready)
			result["errorCode"] = CocPreflightBlockCode(after, a_preparation);
		return result;
	}

	json InspectMenuTexture()
	{
		auto& vr = globals::features::vr;
		auto* source = vr.menuTexture.get();
		auto* device = globals::d3d::device;
		auto* context = globals::d3d::context;
		if (!source || !device || !context)
			return { { "available", false }, { "error", "menu texture or D3D11 device/context unavailable" } };

		D3D11_TEXTURE2D_DESC sourceDesc{};
		source->GetDesc(&sourceDesc);
		json output = {
			{ "available", true },
			{ "width", sourceDesc.Width },
			{ "height", sourceDesc.Height },
			{ "format", static_cast<std::uint32_t>(sourceDesc.Format) },
			{ "mipLevels", sourceDesc.MipLevels },
		};
		if (sourceDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && sourceDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
			output["error"] = "unsupported menu texture format for RGBA inspection";
			return output;
		}

		D3D11_TEXTURE2D_DESC stagingDesc = sourceDesc;
		stagingDesc.Width = sourceDesc.Width;
		stagingDesc.Height = sourceDesc.Height;
		stagingDesc.MipLevels = 1;
		stagingDesc.ArraySize = 1;
		stagingDesc.SampleDesc = { 1, 0 };
		stagingDesc.Usage = D3D11_USAGE_STAGING;
		stagingDesc.BindFlags = 0;
		stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		stagingDesc.MiscFlags = 0;

		ID3D11Texture2D* staging = nullptr;
		HRESULT hr = device->CreateTexture2D(&stagingDesc, nullptr, &staging);
		if (FAILED(hr) || !staging) {
			output["error"] = "CreateTexture2D staging failed";
			output["hresult"] = static_cast<std::uint32_t>(hr);
			return output;
		}

		context->CopySubresourceRegion(staging, 0, 0, 0, 0, source, 0, nullptr);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		hr = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
		if (FAILED(hr)) {
			staging->Release();
			output["error"] = "Map staging texture failed";
			output["hresult"] = static_cast<std::uint32_t>(hr);
			return output;
		}

		std::uint64_t alphaNonZero = 0;
		std::uint64_t alphaOpaque = 0;
		std::uint64_t rgbNonZero = 0;
		std::uint64_t alphaSum = 0;
		std::uint32_t minX = std::numeric_limits<std::uint32_t>::max();
		std::uint32_t minY = std::numeric_limits<std::uint32_t>::max();
		std::uint32_t maxX = 0;
		std::uint32_t maxY = 0;
		for (std::uint32_t y = 0; y < sourceDesc.Height; ++y) {
			const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
			for (std::uint32_t x = 0; x < sourceDesc.Width; ++x) {
				const auto* pixel = row + static_cast<std::size_t>(x) * 4;
				const auto alpha = pixel[3];
				alphaSum += alpha;
				rgbNonZero += (pixel[0] | pixel[1] | pixel[2]) != 0;
				if (alpha != 0) {
					++alphaNonZero;
					alphaOpaque += alpha == 255;
					minX = (std::min)(minX, x);
					minY = (std::min)(minY, y);
					maxX = (std::max)(maxX, x);
					maxY = (std::max)(maxY, y);
				}
			}
		}
		context->Unmap(staging, 0);
		staging->Release();

		const auto pixelCount = static_cast<std::uint64_t>(sourceDesc.Width) * sourceDesc.Height;
		output["rowPitch"] = mapped.RowPitch;
		output["pixelCount"] = pixelCount;
		output["alphaNonZero"] = alphaNonZero;
		output["alphaOpaque"] = alphaOpaque;
		output["rgbNonZero"] = rgbNonZero;
		output["meanAlpha"] = pixelCount ? static_cast<double>(alphaSum) / (255.0 * static_cast<double>(pixelCount)) : 0.0;
		if (alphaNonZero != 0)
			output["alphaBounds"] = { { "minX", minX }, { "minY", minY }, { "maxX", maxX }, { "maxY", maxY } };
		return output;
	}

	json DispatchOnMainThread(std::function<json()> a_run)
	{
		return CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), std::move(a_run));
	}

	double AdaptiveBalanceAppearanceBound(float value)
	{
		// Expose decimal slider endpoints without promoting float representation noise.
		return std::stod(std::to_string(value));
	}

	json BuildAdaptiveBalanceAppearanceSchema()
	{
		json properties = json::object();
		for (const auto& field : AdaptiveBalanceAppearance::kScalars) {
			properties[field.name] = {
				{ "type", "number" }, { "minimum", AdaptiveBalanceAppearanceBound(field.minimum) },
				{ "maximum", AdaptiveBalanceAppearanceBound(field.maximum) }, { "default", field.neutral },
				{ "description", field.label }
			};
		}
		for (const auto& field : AdaptiveBalanceAppearance::kTints) {
			properties[field.name] = {
				{ "type", "array" }, { "minItems", 3 }, { "maxItems", 3 }, { "default", { 1.0f, 1.0f, 1.0f } },
				{ "items", { { "type", "number" }, { "minimum", 0 }, { "maximum", AdaptiveBalanceAppearanceBound(field.maximum) } } },
				{ "description", field.label }
			};
		}
		return {
			{ "type", "object" }, { "minProperties", 1 }, { "additionalProperties", false },
			{ "description", "Partial Global appearance update. Requires Global lightingAdvanced; omitted fields retain their saved values. RGB tints are three finite numeric channels. eyeSpecularBrightness scales eye highlights and reflections; eyeBrightness scales all eye lighting. Both accept 0..5, default 1, and preserve non-eye materials and previews. auroraIntensity (0..5), auroraCurve (0.1..4), and auroraSaturation (0..2) grade sky objects in the aurora slot, including replacements; all default to 1 and preserve alpha. Aurora saturation 0 is monochrome; values above 1 strengthen colour. moonCurve (0.1..4, default 1) grades native moon textures while preserving alpha. moonEdgeTrim (0..5 percent per edge, default 0) clears border RGBA; 0.75 matches the upstream border cleanup. Moon controls support SE/AE/VR and scene reflections, preserve non-moon draws and previews, and do not change moonlight on surfaces. Reverse-Z sky depth ordering remains independent of Visuals." },
			{ "properties", std::move(properties) }
		};
	}

	json BuildAdaptiveBalanceGodraySchema()
	{
		json properties = json::object();
		const VolumetricLightingTuning::Profile defaults;
		for (const auto& field : VolumetricLightingTuning::kProfileFields)
			properties[field.name] = {
				{ "type", "number" }, { "minimum", 0 }, { "maximum", field.maximum },
				{ "default", defaults.*field.member }, { "description", field.label }
			};
		const json profile = {
			{ "type", "object" }, { "minProperties", 1 }, { "additionalProperties", false }, { "properties", std::move(properties) }
		};
		return {
			{ "type", "object" }, { "minProperties", 1 }, { "additionalProperties", false },
			{ "properties", { { "exterior", profile }, { "interior", profile } } },
			{ "description", "Partial exterior/interior godray base update. Omitted fields retain saved values. Profile appearance adjustments compose over these bases. All godray appearance tuning is neutral while Visuals is disabled; does not enable Volumetric Lighting." }
		};
	}

	std::string ValidateAdaptiveBalanceVisuals(const json& a_visuals)
	{
		if (!a_visuals.is_object() || a_visuals.empty())
			return "visuals must be a nonempty object";
		struct Field
		{
			std::string_view name;
			double minimum;
			double maximum;
		};
		static constexpr std::array<Field, 26> fields{ { { "skySaturation", 0.0, 2.0 },
			{ "waterHorizonHazeDegrees", 0.0, WaterHorizonRenderer::MaxHazeDegrees },
			{ "volumetricClarity", AdaptiveBalanceGodray::kClarityMin, AdaptiveBalanceGodray::kClarityMax },
			{ "moonReflectionStrength", AdaptiveBrightness::kMoonReflectionStrengthMin, AdaptiveBrightness::kMoonReflectionStrengthMax },
			{ "cloudBrightness", 0.0, 2.0 },
			{ "cloudSaturation", 0.0, 2.0 },
			{ "cloudGammaOffset", -1.0, 1.0 },
			{ "fogIntensity", 0.0, 5.0 },
			{ "sunGlareIntensity", 0.0, 5.0 },
			{ "effectBrightness", 0.0, 2.0 },
			{ "skyStaticBrightness", 0.0, 2.0 },
			{ "skyStaticTransparency", 0.0, 1.0 },
			{ "contrast", 0.5, 2.0 },
			{ "saturation", 0.0, 2.0 },
			{ "pointLightSaturation", 0.0, 2.0 },
			{ "pointLightCurve", 0.1, 4.0 },
			{ "fireIntensity", 0.0, 5.0 },
			{ "fireSaturation", 0.0, 2.0 },
			{ "fireCurve", 0.25, 4.0 },
			{ "ambient", 0.0, 5.0 },
			{ "causticsStrength", 0.0, 2.0 },
			{ "causticsTiling", 0.25, 4.0 },
			{ "causticsSpeed", 0.0, 3.0 },
			{ "causticsDispersion", 0.0, 2.0 },
			{ "parallaxStrength", 0.0, 2.0 },
			{ "parallaxQuality", 4.0, 64.0 } } };
		for (const auto& [name, value] : a_visuals.items()) {
			if (name == "imageSpaceTint") {
				if (auto error = ImageSpaceTint::ValidateUpdate(value); !error.empty())
					return error;
				continue;
			}
			if (name == "bloom") {
				if (auto error = AdaptiveBalanceBloomControls::Validate(value); !error.empty())
					return error;
				continue;
			}
			if (name == "godrays") {
				if (!value.is_object() || value.empty())
					return "godrays must be a nonempty object";
				for (const auto& [context, profile] : value.items()) {
					if ((context != "exterior" && context != "interior") || !profile.is_object() || profile.empty())
						return "Unknown or invalid godray context: " + context;
					for (const auto& [key, input] : profile.items()) {
						const auto field = std::find_if(VolumetricLightingTuning::kProfileFields.begin(), VolumetricLightingTuning::kProfileFields.end(),
							[&](const auto& entry) { return key == entry.name; });
						if (field == VolumetricLightingTuning::kProfileFields.end() || !input.is_number())
							return "Unknown or non-numeric godray field: " + key;
						const double number = input.get<double>();
						if (!std::isfinite(number) || number < 0.0 || number > field->maximum)
							return "Out-of-range or invalid godray field: " + key;
					}
				}
				continue;
			}
			if (name == "appearance") {
				if (!value.is_object() || value.empty())
					return "appearance must be a nonempty object";
				for (const auto& [appearanceName, appearanceValue] : value.items()) {
					const auto scalar = std::find_if(AdaptiveBalanceAppearance::kScalars.begin(), AdaptiveBalanceAppearance::kScalars.end(),
						[&](const auto& entry) { return appearanceName == entry.name; });
					if (scalar != AdaptiveBalanceAppearance::kScalars.end()) {
						if (!appearanceValue.is_number())
							return "Non-numeric appearance field: " + appearanceName;
						const double number = appearanceValue.get<double>();
						if (!std::isfinite(number) || number < AdaptiveBalanceAppearanceBound(scalar->minimum) || number > AdaptiveBalanceAppearanceBound(scalar->maximum))
							return "Out-of-range or invalid appearance field: " + appearanceName;
						continue;
					}
					const auto tint = std::find_if(AdaptiveBalanceAppearance::kTints.begin(), AdaptiveBalanceAppearance::kTints.end(),
						[&](const auto& entry) { return appearanceName == entry.name; });
					if (tint == AdaptiveBalanceAppearance::kTints.end() || !appearanceValue.is_array() || appearanceValue.size() != 3)
						return "Unknown or invalid appearance tint: " + appearanceName;
					for (const auto& channel : appearanceValue) {
						if (!channel.is_number())
							return "Non-numeric appearance tint channel: " + appearanceName;
						const double number = channel.get<double>();
						if (!std::isfinite(number) || number < 0.0 || number > AdaptiveBalanceAppearanceBound(tint->maximum))
							return "Out-of-range or invalid appearance tint channel: " + appearanceName;
					}
				}
				continue;
			}
			if (name == "lightingAdvanced" || name == "useAmbientEffectLighting" || name == "bloomEnabled" || name == "waterHorizonEnabled") {
				if (!value.is_boolean())
					return name + " must be boolean";
				continue;
			}
			const auto field = std::find_if(fields.begin(), fields.end(), [&](const Field& entry) { return entry.name == name; });
			if (field == fields.end() || !value.is_number())
				return "Unknown or non-numeric visuals field: " + name;
			const double number = value.get<double>();
			if (!std::isfinite(number) || number < field->minimum || number > field->maximum ||
				(name == "parallaxQuality" && !value.is_number_integer()))
				return "Out-of-range or invalid visuals field: " + name;
		}
		return {};
	}

	json AdaptiveBalanceVisualsStatus()
	{
		const auto& balance = globals::features::adaptiveBrightness;
		const auto& profile = balance.settings.globalProfile;
		const auto waterFields = [](const auto& water) -> json {
			return {
				{ "causticsStrength", water.CausticsStrength },
				{ "causticsTiling", water.CausticsTiling },
				{ "causticsSpeed", water.CausticsSpeed },
				{ "causticsDispersion", water.CausticsDispersion },
				{ "parallaxStrength", water.ParallaxStrength },
				{ "parallaxQuality", water.ParallaxQuality }
			};
		};
		auto configured = waterFields(profile.water);
		configured["skySaturation"] = profile.skySaturation;
		configured["cloudBrightness"] = profile.cloudBrightnessMult;
		configured["cloudSaturation"] = profile.cloudSaturation;
		configured["cloudGammaOffset"] = profile.cloudGammaOffset;
		configured["fogIntensity"] = profile.fogIntensity;
		configured["sunGlareIntensity"] = profile.sunGlareIntensity;
		configured["effectBrightness"] = profile.effectBrightness;
		configured["skyStaticBrightness"] = profile.skyStaticBrightness;
		configured["skyStaticTransparency"] = profile.skyStaticTransparency;
		configured["contrast"] = profile.contrast;
		configured["saturation"] = profile.saturation;
		configured["pointLightSaturation"] = profile.pointLightSaturation;
		configured["pointLightCurve"] = profile.pointLightCurve;
		configured["fireIntensity"] = profile.fireIntensity;
		configured["fireSaturation"] = profile.fireSaturation;
		configured["fireCurve"] = profile.fireCurve;
		configured["ambient"] = profile.ambientMult;
		configured["appearance"] = profile.appearance;
		configured["bloomEnabled"] = balance.settings.bloomEnabled;
		configured["waterHorizonEnabled"] = globals::features::waterHorizon.IsEnabled();
		configured["waterHorizonHazeDegrees"] = globals::features::waterHorizon.GetHazeDegrees();
		configured["bloom"] = profile.bloom;
		configured["bloomPresets"] = profile.bloomPresets;
		configured["lightingAdvanced"] = profile.advanced;
		configured["useAmbientEffectLighting"] = balance.settings.useAmbientEffectLighting;
		configured["volumetricClarity"] = balance.settings.volumetricClarity;
		configured["godrays"] = balance.settings.godrays;
		configured["moonReflectionStrength"] = balance.settings.moonReflectionStrength;
		configured["imageSpaceTint"] = balance.settings.imageSpaceTint;
		auto effective = waterFields(balance.GetEffectiveWaterAppearanceSettings());
		const auto lighting = balance.GetEffectiveSharedLightingSettings();
		effective["skySaturation"] = lighting.skySaturation;
		effective["cloudBrightness"] = lighting.cloudBrightness;
		effective["cloudSaturation"] = lighting.cloudSaturation;
		const auto& linear = globals::features::linearLighting;
		effective["cloudGamma"] = balance.GetEffectiveLinearLightingSettings(linear.settings, linear.IsRuntimeEnabled()).settings.cloudGamma;
		effective["fogIntensity"] = lighting.fogIntensity;
		effective["sunGlareIntensity"] = lighting.sunGlareIntensity;
		effective["effectBrightness"] = lighting.effectBrightness;
		effective["skyStaticBrightness"] = lighting.skyStaticBrightness;
		effective["skyStaticTransparency"] = lighting.skyStaticTransparency;
		effective["contrast"] = lighting.contrast;
		effective["saturation"] = lighting.saturation;
		effective["pointLightSaturation"] = lighting.pointLightSaturation;
		effective["pointLightCurve"] = lighting.pointLightCurve;
		effective["fireIntensity"] = lighting.fireIntensity;
		effective["fireSaturation"] = lighting.fireSaturation;
		effective["fireCurve"] = lighting.fireCurve;
		effective["ambient"] = lighting.ambientMult;
		effective["appearance"] = lighting.appearance;
		const auto bloom = balance.GetEffectiveBloomSettings();
		effective["bloomEnabled"] = bloom.Enabled != 0;
		effective["bloomIntensity"] = bloom.EnhancementIntensity;
		effective["useAmbientEffectLighting"] = balance.IsRuntimeEnabled() && balance.settings.useAmbientEffectLighting;
		effective["volumetricClarity"] = balance.GetEffectiveVolumetricClarity();
		effective["godrays"] = { { "exterior", balance.GetEffectiveGodrayProfile(false) }, { "interior", balance.GetEffectiveGodrayProfile(true) } };
		effective["moonReflectionStrength"] = balance.GetEffectiveMoonReflectionStrength();
		auto tint = balance.settings.imageSpaceTint;
		ImageSpaceTint::Sanitize(tint);
		tint.enabled = balance.IsRuntimeEnabled() && tint.enabled;
		effective["imageSpaceTint"] = tint;
		return { { "global", std::move(configured) }, { "effective", std::move(effective) } };
	}

	std::string ValidateFovBlendCurve(const json& a_args)
	{
		if (!a_args.contains("enabled") || !a_args.at("enabled").is_boolean())
			return "set_fov_blend_curve requires boolean enabled";
		if (a_args.contains("falloff")) {
			const auto& value = a_args.at("falloff");
			if (!value.is_number())
				return "falloff must be a finite number in [0.5,2]";
			const double falloff = value.get<double>();
			if (!std::isfinite(falloff) || falloff < FoveatedBlendPolicy::MinFalloff || falloff > FoveatedBlendPolicy::MaxFalloff)
				return "falloff must be a finite number in [0.5,2]";
		}
		return {};
	}

	json FovSettingsStatus()
	{
		auto& upscaling = globals::features::upscaling;
		auto& ssgi = globals::features::screenSpaceGI;
		auto& shadows = globals::features::screenSpaceShadows;
		const bool maskActive = upscaling.IsSharedFoveatedMaskActive();
		const auto ssgiFoveationStatus = ssgi.GetFoveationStatus();
		const bool curveApplicable = globals::game::isVR && upscaling.loaded && upscaling.settings.foveatedVendorDispatch &&
		                             upscaling.settings.periphery_taa_enable && FoveatedMaskCalibration::GetInnerFeather(upscaling.settings) > 0.0f &&
		                             upscaling.IsPeripheryTAAPathActive(upscaling.GetRuntimeUpscaleMethod());
		return {
			{ "enabled", upscaling.settings.foveatedVendorDispatch },
			{ "maskActive", maskActive },
			{ "blendCurve", {
								{ "enabled", upscaling.settings.foveatedBlendCurveEnabled },
								{ "falloff", upscaling.settings.foveatedBlendFalloff },
								{ "effectiveFalloff", upscaling.GetFoveatedBlendFalloff() },
								{ "applicable", curveApplicable },
							} },
			{ "ssgiSelected", ssgiFoveationStatus.requested },
			{ "ssgiAvailable", ssgiFoveationStatus.IsAvailable() },
			{ "ssgiActive", ssgiFoveationStatus.IsActive() },
			{ "ssgiBlockReason", ScreenSpaceGIFoveation::GetBlockReasonName(ssgiFoveationStatus.blockReason) },
			{ "ssgiStatus", ssgiFoveationStatus.GetDescription() },
			{ "screenSpaceShadowsSelected", shadows.bendSettings.EnableFoveated != 0 },
			{ "screenSpaceShadowsAvailable", maskActive && shadows.IsRuntimeEnabled() },
			{ "screenSpaceShadowsActive", shadows.IsFoveationActive() },
		};
	}

	std::string ValidateWandSettings(const json& a_update)
	{
		if (!a_update.is_object() || a_update.empty())
			return "wand must be a nonempty object";
		for (const auto& [name, value] : a_update.items()) {
			if (name == "enableWandPointing" || name == "showBothLasers") {
				if (!value.is_boolean())
					return name + " must be boolean";
			} else if (name == "aimPitchTrimDegrees") {
				if (!value.is_number())
					return "aimPitchTrimDegrees must be a finite number in [-90,90]";
				const double pitch = value.get<double>();
				if (!std::isfinite(pitch) || pitch < VR::Config::kMinWandAimPitchTrimDegrees ||
					pitch > VR::Config::kMaxWandAimPitchTrimDegrees)
					return "aimPitchTrimDegrees must be a finite number in [-90,90]";
			} else {
				return "Unknown wand field: " + name;
			}
		}
		return {};
	}

	json WandSettingsStatus()
	{
		const auto& vr = globals::features::vr;
		json hands = json::array();
		for (std::size_t index = 0; index < vr.wandHandStates.size(); ++index) {
			const auto& hand = vr.wandHandStates[index];
			hands.push_back({
				{ "controller", index == 0 ? "primary" : "secondary" },
				{ "physicalHand", (index == 0 ? vr.lastKnownLeftHandedMode : !vr.lastKnownLeftHandedMode) ? "left" : "right" },
				{ "controllerIndex", hand.controllerIndex },
				{ "poseValid", hand.poseValid },
				{ "poseSource", hand.poseValid ? json(hand.usingOCUPointer ? "ocu_shared_pointer" : hand.usingAimComponent ? "render_model_tip" :
																															 "raw_controller") :
												 json(nullptr) },
				{ "intersecting", hand.isIntersecting },
				{ "moved", hand.moved },
				{ "usingOCUPointer", hand.usingOCUPointer },
				{ "ocuOwnsInput", hand.ocuOwnsInput },
				{ "ocuTriggerDown", hand.ocuTriggerDown },
				{ "ocuTriggerEligible", hand.ocuTriggerEligible },
				{ "ocuTriggerSequence", hand.ocuTriggerSequence },
				{ "ocuOwnershipGeneration", hand.ocuOwnershipGeneration },
				{ "usingPresentedSurface", hand.usingPresentedSurface },
				{ "hasScreenPosition", hand.hasScreenPosition },
				{ "screenPosition", hand.hasScreenPosition ? json::array({ hand.screenPosition.x, hand.screenPosition.y }) : json(nullptr) },
				{ "uv", hand.isIntersecting ? json::array({ hand.uvCoordinates.x, hand.uvCoordinates.y }) : json(nullptr) },
				{ "rayOrigin", hand.poseValid ? json::array({ hand.rayOrigin.x, hand.rayOrigin.y, hand.rayOrigin.z }) : json(nullptr) },
				{ "rayDirection", hand.poseValid ? json::array({ hand.rayDirection.x, hand.rayDirection.y, hand.rayDirection.z }) : json(nullptr) },
			});
		}
		const auto controllerName = [](ControllerDevice a_controller) {
			return a_controller == ControllerDevice::Primary   ? "primary" :
			       a_controller == ControllerDevice::Secondary ? "secondary" :
			                                                     "none";
		};
		const auto beamColor = vr.GetWandPointerColor();
		const auto dotColor = vr.GetWandPointerDotColor();
		return {
			{ "available", globals::game::isVR && vr.IsOpenVRCompatible() },
			{ "enableWandPointing", vr.settings.EnableWandPointing },
			{ "useRuntimeDefaultMenuNavigation", vr.settings.UseRuntimeDefaultMenuNavigation },
			{ "effectiveWandPointing", globals::game::isVR && vr.CanUseWandPointing() },
			{ "aimPitchTrimDegrees", vr.settings.WandAimPitchTrimDegrees },
			{ "showBothLasers", vr.settings.ShowBothWandLasers },
			{ "ocuPointerAvailable", vr.ocuPointerAvailable },
			{ "ocuPointerValid", vr.ocuPointerValid },
			{ "ocuPointerGeneration", vr.ocuPointerGeneration },
			{ "ocuPointerFrameId", vr.ocuPointerFrameId },
			{ "ocuPointerOwnedHands", vr.ocuPointerOwnedHands },
			{ "pointerColorSpace", "srgb_straight_alpha" },
			{ "beamColor", json::array({ beamColor.x, beamColor.y, beamColor.z, beamColor.w }) },
			{ "dotColor", json::array({ dotColor.x, dotColor.y, dotColor.z, dotColor.w }) },
			{ "activeController", controllerName(vr.activeWandController) },
			{ "capturedController", controllerName(vr.capturedWandController) },
			{ "intersecting", vr.wandState.isIntersecting },
			{ "activelyDrivingCursor", vr.wandState.isActivelyDrivingCursor },
			{ "hands", std::move(hands) },
		};
	}

	json StartupMemoryStatus()
	{
		const auto snapshot = StartupMemoryWarning::GetSnapshot();
		return {
			{ "phase", std::string(magic_enum::enum_name(snapshot.phase)) },
			{ "blocking", snapshot.IsBlocking() },
			{ "acknowledged", snapshot.acknowledged },
			{ "recommendedBytes", Util::RecommendedSystemCommitBytes },
			{ "commitLimitBytes", snapshot.memory.valid ? json(snapshot.memory.commitLimitBytes) : json(nullptr) },
			{ "memoryQueryError", snapshot.memory.error },
			{ "pagefileQueryError", snapshot.pagefiles.error },
			{ "pagefileAllocatedBytes", snapshot.pagefiles.valid ? json(snapshot.pagefiles.allocatedBytes) : json(nullptr) },
			{ "additionalMiB", snapshot.advice.additionalMiB },
			{ "totalInitialMiB", snapshot.advice.totalInitialMiB ? json(*snapshot.advice.totalInitialMiB) : json(nullptr) },
		};
	}

	json BuildStatus()
	{
		auto* menu = globals::menu;
		auto& vr = globals::features::vr;
		auto& screenshot = globals::features::screenshotFeature;
		auto& dynamicCubemaps = globals::features::dynamicCubemaps;
		const auto inSceneSubmitSuppressionReasons =
			globals::features::upscaling.GetVRInSceneOverlaySubmitSuppressionReasons();
		const auto depthCullingTemporal = VRDepthCullingTemporal::GetStatus();
		auto* drawData = ImGui::GetCurrentContext() ? ImGui::GetDrawData() : nullptr;
		const auto fixedWorldPosition = vr.fixedWorldOverlayPosition.m.Translation();
		const auto effectiveAttachMode = vr.GetEffectiveMenuAttachMode();
		const auto effectiveHMDOffset = vr.GetEffectiveHMDMenuOffset();
		const json depthCullingTemporalStatus = {
			{ "installed", depthCullingTemporal.installed },
			{ "cullingEnabled", depthCullingTemporal.cullingEnabled },
			{ "telemetryEnabled", depthCullingTemporal.telemetryEnabled },
			{ "policy", VRDepthCullingTemporal::GetModeName(depthCullingTemporal.mode) },
			{ "recoveryChecks", depthCullingTemporal.recoveryChecks },
			{ "coherentEarlyExits", depthCullingTemporal.coherentEarlyExits },
			{ "submissionValidationCalls", depthCullingTemporal.submissionValidationCalls },
			{ "depthEvidenceValidationCalls", depthCullingTemporal.depthEvidenceValidationCalls },
			{ "maximumPromotedPerReadback", depthCullingTemporal.maximumPromotedPerReadback },
			{ "visibilityHistoryAvailable", depthCullingTemporal.visibilityHistoryAvailable },
			{ "visibilityHistoryEntries", depthCullingTemporal.visibilityHistoryEntries },
			{ "visibilityHistoryRetained", depthCullingTemporal.visibilityHistoryRetained },
			{ "visibilityHistoryCapacityMisses", depthCullingTemporal.visibilityHistoryCapacityMisses },
			{ "lastVisibilityHistoryRetained", depthCullingTemporal.lastVisibilityHistoryRetained },
			{ "envelopeMisses", depthCullingTemporal.envelopeMisses },
			{ "recoveryAttempts", depthCullingTemporal.recoveryAttempts },
			{ "objectsInspected", depthCullingTemporal.objectsInspected },
			{ "invalidTransforms", depthCullingTemporal.invalidTransforms },
			{ "invalidMotionEnvelopes", depthCullingTemporal.invalidMotionEnvelopes },
			{ "frustumTests", depthCullingTemporal.frustumTests },
			{ "totalEligible", depthCullingTemporal.totalEligible },
			{ "totalPromoted", depthCullingTemporal.totalPromoted },
			{ "motionExpansions", depthCullingTemporal.motionExpansions },
			{ "budgetSaturated", depthCullingTemporal.budgetSaturated },
			{ "eligibleUnpromoted", depthCullingTemporal.eligibleUnpromoted },
			{ "directEligible", depthCullingTemporal.directEligible },
			{ "expandedEligible", depthCullingTemporal.expandedEligible },
			{ "transitionPromoted", depthCullingTemporal.transitionPromoted },
			{ "lastProducerAgeFrames", depthCullingTemporal.lastProducerAgeKnown ? json(depthCullingTemporal.lastProducerAge) : json(nullptr) },
			{ "lastSubmissionReason", VRDepthCullingSubmissionPolicy::ReasonName(depthCullingTemporal.lastSubmissionReason) },
			{ "submissionReasons", [&] {
				 json counts = json::object();
				 for (std::size_t index = 0; index < depthCullingTemporal.submissionReasons.size(); ++index)
					 counts[VRDepthCullingSubmissionPolicy::ReasonName(static_cast<VRDepthCullingSubmissionPolicy::Reason>(index))] = depthCullingTemporal.submissionReasons[index];
				 return counts;
			 }() },
			{ "totalDurationNanoseconds", depthCullingTemporal.totalDurationNanoseconds },
			{ "maximumDurationNanoseconds", depthCullingTemporal.maximumDurationNanoseconds },
			{ "durationHistogramNanoseconds", {
												  { "upperBounds", [] {
													   json bounds = VRDepthCullingTelemetryPolicy::DurationUpperBoundsNanoseconds;
													   bounds.push_back(nullptr);
													   return bounds;
												   }() },
												  { "counts", depthCullingTemporal.durationHistogram },
											  } },
			{ "lastObjectCount", depthCullingTemporal.lastObjectCount },
			{ "lastEligibleCount", depthCullingTemporal.lastEligibleCount },
			{ "lastPromotedCount", depthCullingTemporal.lastPromotedCount },
		};
		return {
			{ "menuEnabled", menu && menu->IsEnabled },
			{ "startupMemory", StartupMemoryStatus() },
			{ "fov", FovSettingsStatus() },
			{ "wand", WandSettingsStatus() },
			{ "menuSessionOpen", menu && menu->IsMenuSessionOpen() },
			{ "menuLayoutUnlocked", vr.settings.UnlockMenuPositionAndSize },
			{ "menuLayoutResetPending", globals::menu && globals::menu->IsLayoutResetPending() },
			{ "desktopMenuCanvasLocked", globals::game::isVR && !vr.settings.UnlockMenuPositionAndSize },
			{ "controllerGripDragEnabled", vr.settings.UnlockMenuPositionAndSize && vr.settings.EnableDragToReposition },
			{ "performanceOverlayVisible", menu && menu->overlayVisible },
			{ "mainMenuOpen", globals::state && globals::state->isMainMenuOpen },
			{ "loadingMenuOpen", globals::state && globals::state->isLoadingMenuOpen },
			{ "openVRCompatible", vr.IsOpenVRCompatible() },
			{ "runtimeType", static_cast<int>(vr.openVRInfo.runtimeType) },
			{ "hasOverlayInterface", vr.openVRInfo.hasOverlayInterface },
			{ "shouldUseInSceneOverlay", vr.ShouldUseInSceneOverlay() },
			{ "inSceneSubmitSuppressed",
				inSceneSubmitSuppressionReasons !=
					VRInSceneOverlaySubmitPolicy::SuppressionReason::None },
			{ "inSceneSubmitSuppressionReasons", static_cast<std::uint32_t>(inSceneSubmitSuppressionReasons) },
			{ "shouldPresentOverlayInHeadset", vr.ShouldPresentOverlayInHeadset() },
			{ "attachMode", static_cast<int>(effectiveAttachMode) },
			{ "savedAttachMode", static_cast<int>(vr.settings.attachMode) },
			{ "menuOverlayPath", static_cast<int>(vr.settings.menuOverlayPath) },
			{ "menuPositioningMethod", vr.UseFixedWorldMenuPositioning() ? 1 : 0 },
			{ "savedMenuPositioningMethod", vr.settings.VRMenuPositioningMethod },
			{ "effectiveFixedWorldPositioning", vr.UseFixedWorldMenuPositioning() },
			{ "fixedWorldPositionInitialized", vr.fixedWorldOverlayPosition.initialized },
			{ "fixedWorldMenuReanchorPending", vr.fixedWorldOverlayReanchorRequested },
			{ "fixedWorldReanchorRequested", vr.fixedWorldOverlayReanchorRequested },
			{ "fixedWorldPosition", {
										{ "x", fixedWorldPosition.x },
										{ "y", fixedWorldPosition.y },
										{ "z", fixedWorldPosition.z },
									} },
			{ "menuScale", vr.GetEffectiveMenuScale() },
			{ "savedMenuScale", vr.settings.VRMenuScale },
			{ "menuDistanceMetres", -effectiveHMDOffset.z },
			{ "hmdMenuScale", vr.GetEffectiveHMDMenuScale() },
			{ "depthCullingExteriorEnabled", vr.settings.EnableDepthBufferCullingExterior },
			{ "depthCullingInteriorEnabled", vr.settings.EnableDepthBufferCullingInterior },
			{ "depthCullingExteriorMinExtent", vr.settings.MinOccludeeBoxExtentExterior },
			{ "depthCullingInteriorMinExtent", vr.settings.MinOccludeeBoxExtentInterior },
			{ "depthCullingConfiguredPolicy", VRDepthCullingTemporal::GetModeName(vr.GetDepthCullingMode()) },
			{ "depthCullingLegacyMode", vr.settings.DepthCullingLegacyMode },
			{ "adaptiveBalanceEnabled", globals::features::adaptiveBrightness.settings.enabled },
			{ "adaptiveBalanceActive", globals::features::adaptiveBrightness.IsRuntimeEnabled() },
			{ "adaptiveBalanceWeatherColorsAvailable", globals::features::adaptiveBrightness.weatherColorHookInstalled },
			{ "adaptiveBalanceVisuals", AdaptiveBalanceVisualsStatus() },
			{ "adaptiveBalanceDepthOfField", AdaptiveBalanceDepthOfFieldStatus() },
			{ "skySyncWorldspaces", globals::features::skySync.GetWorldspaceStatus() },
			{ "skySyncSunlight", { { "loaded", globals::features::skySync.loaded }, { "skySyncEnabled", globals::features::skySync.settings.Enabled }, { "dimmingEnabled", globals::features::skySync.settings.DimSunlightUnderHorizon }, { "fadeHours", globals::features::skySync.settings.HorizonFadeHours }, { "appliedFactor", globals::features::skySync.GetSunlightDimmingFactor() } } },
			{ "foliageLightingEnabled", globals::features::foliageLighting.IsEnabled() },
			{ "grassOptimizations", globals::features::grassOptimizations.GetDiagnostics() },
			{ "grassLighting", globals::features::grassLighting.CapturePerformanceSettingsState() },
			{ "grassCollision", { { "loaded", globals::features::grassCollision.loaded }, { "enabled", globals::features::grassCollision.settings.EnableGrassCollision }, { "collisionStrength", globals::features::grassCollision.GetCollisionStrength() } } },
			{ "motionAdaptiveSharpening", MotionSharpeningStatus() },
			{ "foliageLightingActive", globals::features::foliageLighting.IsRuntimeEnabled() },
			{ "terrainVariationMeshEnabled", globals::features::terrainVariation.settings.enableMeshSupport != 0 },
			{ "terrainVariationMeshActive", globals::features::terrainVariation.IsMeshSupportEnabled() },
			{ "parallaxStrength", globals::features::extendedMaterials.settings.ParallaxStrength },
			{ "terrainShadowFixEnabled", globals::features::extendedMaterials.settings.EnableTerrainShadowFix != 0 },
			{ "extendedMaterialsLoaded", globals::features::extendedMaterials.loaded },
			{ "pbrGrass", { { "requested", globals::features::truePBR.settings.GrassEnabled != 0 }, { "lightingAvailable", globals::features::truePBR.IsPBRGrassEnabled() }, { "truePbrLoaded", globals::features::truePBR.loaded }, { "truePbrEnabled", globals::features::truePBR.settings.Enabled != 0 }, { "grassLightingLoaded", globals::features::grassLighting.loaded }, { "grassLightingEnabled", globals::features::grassLighting.settings.Enabled != 0 }, { "diagnostics", globals::features::truePBR.GetGrassDiagnostics() } } },
			{ "truePbrVerboseJsonLogging", globals::features::truePBR.enableVerboseJsonLogging },
			{ "dynamicCubemaps", {
									 { "configuredResolution", dynamicCubemaps.settings.CubemapResolution },
									 { "activeResolution", dynamicCubemaps.GetActiveCubemapResolution() },
									 { "activeMipLevels", dynamicCubemaps.GetActiveCubemapMipLevels() },
									 { "restartRequired", dynamicCubemaps.IsCubemapResolutionRestartRequired() },
								 } },
			{ "depthCullingTemporal", depthCullingTemporalStatus },
			{ "menuOffsetX", effectiveHMDOffset.x },
			{ "menuOffsetY", effectiveHMDOffset.y },
			{ "menuOffsetZ", effectiveHMDOffset.z },
			{ "savedMenuOffsetX", vr.settings.VRMenuOffsetX },
			{ "savedMenuOffsetY", vr.settings.VRMenuOffsetY },
			{ "savedMenuOffsetZ", vr.settings.VRMenuOffsetZ },
			{ "menuTexture", vr.menuTexture != nullptr },
			{ "menuRenderTarget", vr.menuRTV != nullptr },
			{ "hmdOverlayHandle", vr.menuOverlayHandle != vr::k_ulOverlayHandleInvalid },
			{ "controllerOverlayHandle", vr.menuControllerOverlayHandle != vr::k_ulOverlayHandleInvalid },
			{ "submitHookInstalled", vr.inSceneResources.submitHookInstalled },
			{ "inSceneResourcesInitialized", vr.inSceneResources.initialized },
			{ "drawDataValid", drawData && drawData->Valid },
			{ "drawCommandLists", drawData ? drawData->CmdListsCount : 0 },
			{ "drawTotalVertices", drawData ? drawData->TotalVtxCount : 0 },
			{ "drawTotalIndices", drawData ? drawData->TotalIdxCount : 0 },
			{ "screenshotEnabled", screenshot.IsRuntimeEnabled() },
			{ "screenshotPending", screenshot.HasPendingCapture() },
		};
	}

	json BuildResult(const json& a_args)
	{
		const std::string action = a_args.value("action", std::string("status"));
		const auto RunOnMainThread = [&](std::function<json()> run) {
			const auto* target = MenuUI::FindFeatureMutationTarget(action, a_args);
			if (!target)
				return DispatchOnMainThread(std::move(run));
			return DispatchOnMainThread([run = std::move(run), target] {
				auto* feature = Feature::FindRegisteredFeatureByShortName(std::string(target->feature));
				if (!feature)
					return json{ { "errorCode", "feature_unavailable" }, { "error", "Feature settings are unavailable." } };
				return CSX::Api::RunFeatureControl(*feature, true, target->changesResources, run);
			});
		};
		if (action == "startup_memory_status")
			return { { "ok", true }, { "startupMemory", StartupMemoryStatus() } };
		if (action == "startup_memory_acknowledge" || action == "startup_memory_continue" || action == "startup_memory_exit") {
			if (action == "startup_memory_acknowledge" && (!a_args.contains("acknowledged") || !a_args["acknowledged"].is_boolean()))
				return { { "ok", false }, { "error", "acknowledged must be a boolean" } };
			const bool acknowledged = action == "startup_memory_acknowledge" && a_args["acknowledged"].get<bool>();
			return VRRenderScaleDevBenchBridge::RunRendererCommand([action, acknowledged]() -> json {
				const bool ok = action == "startup_memory_acknowledge" ? StartupMemoryWarning::SetAcknowledged(acknowledged) :
				                action == "startup_memory_continue"    ? StartupMemoryWarning::Continue() :
				                                                         StartupMemoryWarning::RequestExit();
				json result{ { "ok", ok }, { "action", action }, { "startupMemory", StartupMemoryStatus() } };
				if (!ok)
					result["error"] = "Startup decision rejected: warning must be pending, Continue requires acknowledgement, and Exit requires a game window.";
				return result;
			});
		}
		if (a_args.contains("surfaceOpacity") && action != "menu_opacity")
			return { { "ok", false }, { "error", "surfaceOpacity requires the menu_opacity action" } };
		if (action == "menu_opacity") {
			const bool hasPatch = a_args.contains("surfaceOpacity");
			const auto patch = hasPatch ? a_args.at("surfaceOpacity") : json::object();
			MenuUI::SurfaceOpacity candidate;
			if (hasPatch && (patch.empty() || !candidate.Apply(patch)))
				return { { "ok", false }, { "error", "surfaceOpacity must contain Header, Background or Content numbers in [0,1], or -1 to inherit the theme" } };
			return VRRenderScaleDevBenchBridge::RunRendererCommand([patch, hasPatch]() -> json {
				auto* menu = globals::menu;
				if (!menu)
					return { { "ok", false }, { "error", "CSX menu unavailable" } };
				auto& opacity = menu->GetSettings().Theme.SurfaceOpacity;
				if (hasPatch) {
					if (!opacity.Apply(patch))
						return { { "ok", false }, { "error", "Invalid surface opacity update" } };
					menu->RequestThemeDirtyCheck();
				}
				return { { "ok", true }, { "action", "menu_opacity" }, { "surfaceOpacity", opacity },
					{ "persisted", false }, { "unsavedTheme", menu->HasUnsavedTheme() } };
			});
		}
		if (action == "search_settings" || action == "reveal_setting" || action == "search_status") {
			const auto key = action == "search_settings" ? "query" : "resultId";
			if (action != "search_status" && (!a_args.contains(key) || !a_args[key].is_string()))
				return { { "ok", false }, { "error", std::string(key) + " must be a string" } };
			const auto value = action == "search_status" ? std::string{} : a_args[key].get<std::string>();
			if (value.size() > 255 || value.find('\0') != std::string::npos)
				return { { "ok", false }, { "error", "Search input must be at most 255 UTF-8 bytes without NUL" } };
			return RunOnMainThread([action, value]() -> json {
				if (!globals::menu || !globals::state)
					return { { "ok", false }, { "error", "CSX menu unavailable" } };
				json result = { { "ok", true } };
				if (action == "search_settings")
					result = MenuUI::SettingsSearch::Query(value);
				else if (action == "reveal_setting") {
					std::string error;
					const bool queued = MenuUI::SettingsSearch::Navigate(value, error);
					result = { { "ok", queued }, { "queued", queued } };
					if (!queued)
						result["error"] = error;
				}
				result["action"] = action;
				result["searchStatus"] = MenuUI::SettingsSearch::Status();
				return result;
			});
		}
		if (action == "location_sky_lighting") {
			return RunOnMainThread([request = a_args]() -> json {
				const bool mutation = request.contains("skyLighting");
				if (mutation && PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "error", "Finish or cancel the performance measurement before changing sky lighting" } };
				auto& balance = globals::features::adaptiveBrightness;
				if (!balance.loaded)
					return { { "error", "Visuals is not loaded" } };
				auto result = balance.LocationSkyLightingControls(request);
				result["action"] = "location_sky_lighting";
				if (mutation && !result.contains("error") && globals::menu)
					globals::menu->RequestSettingsDirtyCheck();
				return result;
			});
		}
		if (action == "grass_placement") {
			if (a_args.contains("locationKey") && !a_args["locationKey"].is_string())
				return { { "error", "locationKey must be a string" } };
			return RunOnMainThread([request = a_args]() -> json {
				const bool mutation = request.contains("grassPlacement");
				if (mutation && PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "error", "Finish or cancel the performance measurement before changing grass placement" } };
				auto& balance = globals::features::adaptiveBrightness;
				if (!balance.loaded)
					return { { "error", "Visuals is not loaded" } };
				auto result = balance.GrassPlacementControls(request);
				result["action"] = "grass_placement";
				if (mutation && !result.contains("error") && globals::menu)
					globals::menu->RequestSettingsDirtyCheck();
				return result;
			});
		}
		if (action == "apply_visuals_weather") {
			if (!a_args.contains("weatherKey") || !a_args["weatherKey"].is_string() ||
				!a_args.contains("weatherFilter") || !a_args["weatherFilter"].is_number_unsigned() ||
				a_args["weatherFilter"].get<uint64_t>() > Util::WeatherFilter::All ||
				!a_args.contains("allMatches") || !a_args["allMatches"].is_boolean() ||
				(a_args.contains("weatherSettings") && !a_args["weatherSettings"].is_object()))
				return { { "ok", false }, { "error", "weatherKey, weatherFilter (1..127) and allMatches are required; weatherSettings must be an object" } };
			return RunOnMainThread([key = a_args["weatherKey"].get<std::string>(), filter = a_args["weatherFilter"].get<uint32_t>(), all = a_args["allMatches"].get<bool>(), settings = a_args.value("weatherSettings", json())] {
				return MenuUI::ApplyVisualsWeather(key, filter, all, settings.is_null() ? nullptr : &settings);
			});
		}
		if (action == "adaptive_balance_locations" || action == "teleport_adaptive_balance_location") {
			if (action == "teleport_adaptive_balance_location" &&
				(!a_args.contains("locationKey") || !a_args["locationKey"].is_string() || a_args["locationKey"].get_ref<const std::string&>().empty()))
				return { { "ok", false }, { "action", action }, { "error", "locationKey must be a saved override key" } };
			const auto key = action == "teleport_adaptive_balance_location" ? a_args["locationKey"].get<std::string>() : std::string{};
			return RunOnMainThread([action, key]() -> json {
				auto& balance = globals::features::adaptiveBrightness;
				if (!balance.loaded)
					return { { "ok", false }, { "action", action }, { "error", "Visuals is unavailable" } };
				if (action == "teleport_adaptive_balance_location") {
					std::string error;
					const bool queued = balance.TeleportToLocationOverride(key, error);
					return { { "ok", queued }, { "action", action }, { "queued", queued }, { "locationKey", key }, { "error", error } };
				}
				json locations = json::array();
				const auto* blockReason = balance.GetLocationTeleportBlockReason();
				for (const auto& location : balance.settings.locationOverrides) {
					const auto* error = balance.GetLocationTeleportError(location, blockReason);
					locations.push_back({ { "key", location.key }, { "name", location.name }, { "cocCode", location.cocCode },
						{ "canTeleport", error == nullptr }, { "disabledReason", error ? error : "" } });
				}
				const auto* travelStatus = balance.locationTeleportStatus.load(std::memory_order_acquire);
				return { { "ok", true }, { "action", action }, { "locations", std::move(locations) }, { "travelStatus", travelStatus ? travelStatus : "" } };
			});
		}
		if (action == "request_dynamic_cubemap_refresh") {
			return RunOnMainThread([]() -> json {
				auto& cubemaps = globals::features::dynamicCubemaps;
				if (!cubemaps.loaded)
					return { { "error", "Dynamic Cubemaps is not loaded" }, { "errorCode", "dynamic_cubemaps_unavailable" } };
				cubemaps.RequestCaptureRefresh();
				return { { "ok", true }, { "action", "request_dynamic_cubemap_refresh" }, { "queued", true }, { "persisted", false } };
			});
		}
		if (action == "configure_grass_collision") {
			if (!a_args.contains("collisionSettings") || !a_args["collisionSettings"].is_object())
				return { { "ok", false }, { "error", "collisionSettings must be an object" }, { "action", action } };
			return RunOnMainThread([values = a_args["collisionSettings"], action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing grass collision" }, { "action", action } };
				auto& collision = globals::features::grassCollision;
				if (!collision.loaded || !globals::menu)
					return { { "ok", false }, { "error", "Grass Collision or CSX menu unavailable" }, { "action", action } };
				std::string error;
				if (!collision.Configure(values, error))
					return { { "ok", false }, { "error", error }, { "action", action } };
				globals::menu->RequestSettingsDirtyCheck();
				return { { "ok", true }, { "action", action }, { "collisionSettings", collision.CapturePerformanceSettingsState() }, { "persisted", false } };
			});
		}
		if (action == "set_grass_collision_strength") {
			const auto value = a_args.find("collisionStrength");
			if (value == a_args.end() || !value->is_number())
				return { { "ok", false }, { "error", "collisionStrength must be a finite number in [0,5]" }, { "action", action } };
			const double strength = value->get<double>();
			if (!std::isfinite(strength) || strength < GrassCollision::kMinCollisionStrength || strength > GrassCollision::kMaxCollisionStrength)
				return { { "ok", false }, { "error", "collisionStrength must be a finite number in [0,5]" }, { "action", action } };
			return RunOnMainThread([strength, action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing grass collision strength" }, { "action", action } };
				auto& collision = globals::features::grassCollision;
				if (!collision.loaded)
					return { { "ok", false }, { "error", "Grass Collision is not loaded" }, { "action", action } };
				if (!globals::menu)
					return { { "ok", false }, { "error", "CSX menu unavailable" }, { "action", action } };
				if (!collision.SetCollisionStrength(static_cast<float>(strength)))
					return { { "ok", false }, { "error", "Grass collision strength rejected" }, { "action", action } };
				globals::menu->RequestSettingsDirtyCheck();
				return { { "ok", true }, { "action", action }, { "collisionStrength", collision.GetCollisionStrength() }, { "persisted", false }, { "status", BuildStatus() } };
			});
		}
		if (action == "set_grass_culling_controls") {
			if (!a_args.contains("combinedCulling") || !a_args["combinedCulling"].is_boolean() ||
				!a_args.contains("alphaRejection") || !a_args["alphaRejection"].is_boolean())
				return { { "ok", false }, { "error", "combinedCulling and alphaRejection must both be booleans" }, { "action", action } };
			return RunOnMainThread([combined = a_args["combinedCulling"].get<bool>(), alpha = a_args["alphaRejection"].get<bool>(), action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing grass culling" }, { "action", action } };
				auto& grass = globals::features::grassOptimizations;
				if (!grass.loaded || !grass.GetRenderer().IsRenderingAvailable())
					return { { "ok", false }, { "error", "Grass Optimizations rendering is unavailable" }, { "action", action } };
				grass.GetRenderer().SetCullingControls(combined, alpha);
				return { { "ok", true }, { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			});
		}
		if (action == "set_grass_background_preparation_enabled") {
			if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean())
				return { { "ok", false }, { "error", "enabled must be a boolean" }, { "action", action } };
			return RunOnMainThread([enabled = a_args["enabled"].get<bool>(), action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing grass preparation" }, { "action", action } };
				auto& grass = globals::features::grassOptimizations;
				if (enabled && (!grass.loaded || !grass.GetRenderer().IsRenderingAvailable()))
					return { { "ok", false }, { "error", "Grass Optimizations rendering is unavailable" }, { "action", action } };
				grass.GetRenderer().SetBackgroundPreparationEnabled(enabled);
				return { { "ok", true }, { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			});
		}
		if (action == "grass_telemetry") {
			if (a_args.contains("requestTelemetry") && !a_args["requestTelemetry"].is_boolean())
				return { { "error", "requestTelemetry must be a boolean" } };
			return RunOnMainThread([request = a_args.value("requestTelemetry", true)]() -> json {
				auto& grass = globals::features::grassOptimizations;
				if (request) {
					grass.RequestTelemetry();
					globals::features::grassCollision.RequestDiagnostics();
				}
				json scene = { { "frame", globals::state ? json(globals::state->frameCountAtomic.load(std::memory_order_relaxed)) : json(nullptr) } };
				scene["csxMenuOpen"] = globals::menu && globals::menu->IsEnabled;
				if (auto ui = globals::game::ui)
					scene["gamePaused"] = ui->GameIsPaused();
				if (auto player = RE::PlayerCharacter::GetSingleton()) {
					const auto position = player->GetPosition();
					scene["position"] = { position.x, position.y, position.z };
					if (auto cell = player->GetParentCell())
						scene["cellFormId"] = cell->GetFormID();
				}
				if (auto calendar = globals::game::calendar)
					scene["gameHour"] = calendar->GetHour();
				if (auto sky = globals::game::sky; sky && sky->currentWeather)
					scene["weatherFormId"] = sky->currentWeather->GetFormID();
				return { { "ok", true }, { "action", "grass_telemetry" }, { "grassOptimizations", grass.GetDiagnostics() }, { "grassCollision", globals::features::grassCollision.GetDiagnostics() }, { "scene", std::move(scene) } };
			});
		}
		if (action == "reset_adaptive_balance_dof") {
			if (!a_args.contains("dofSection") || !a_args.at("dofSection").is_string())
				return { { "error", "dofSection must be scene or underwater" }, { "action", action } };
			const auto section = a_args.at("dofSection").get<std::string>();
			if (section != "scene" && section != "underwater")
				return { { "error", "dofSection must be scene or underwater" }, { "action", action } };
			return RunOnMainThread([section, action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "error", "Finish or cancel the performance measurement before resetting depth of field" }, { "action", action } };
				auto& balance = globals::features::adaptiveBrightness;
				if (!balance.loaded || !globals::menu)
					return { { "error", "Visuals or menu unavailable" }, { "action", action } };
				auto& target = section == "scene" ? balance.settings.depthOfField.sceneDof : balance.settings.depthOfField.underwaterDof;
				const auto live = section == "scene" ? AdaptiveBalanceDepthOfField::GetLiveSceneSettings() : AdaptiveBalanceDepthOfField::GetLiveUnderwaterSettings();
				if (!AdaptiveBalanceDepthOfField::ResetOverrideToLive(target, live))
					return { { "error", "Unlock this DOF section and ensure live image space data is available before resetting" }, { "action", action } };
				globals::menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "depthOfField", AdaptiveBalanceDepthOfFieldStatus() } };
			});
		}
		if (action == "set_adaptive_balance_dof") {
			const auto patch = a_args.value("depthOfField", json{});
			std::string error;
			if (!MenuDepthOfFieldSettingsPolicy::Validate(patch, error))
				return { { "error", error }, { "action", action } };
			return RunOnMainThread([patch, action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "error", "Finish or cancel the performance measurement before changing depth of field" }, { "action", action } };
				auto& balance = globals::features::adaptiveBrightness;
				if (!balance.loaded)
					return { { "error", "Visuals is not loaded" }, { "action", action } };
				if (!globals::menu)
					return { { "error", "CSX menu unavailable" }, { "action", action } };
				std::string error;
				if (!MenuDepthOfFieldSettingsPolicy::Apply(patch, balance.settings.depthOfField, error))
					return { { "error", error }, { "action", action } };
				globals::menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "depthOfField", AdaptiveBalanceDepthOfFieldStatus() } };
			});
		}
		if (action == "set_sky_sync_disabled_worldspaces") {
			const auto worldspaces = a_args.value("disabledWorldspaces", json{});
			return RunOnMainThread([worldspaces, action]() -> json {
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing Sky Sync exclusions" }, { "action", action } };
				auto& skySync = globals::features::skySync;
				if (!skySync.loaded || !globals::menu)
					return { { "ok", false }, { "error", "Sky Sync or CSX menu unavailable" }, { "action", action } };
				if (!skySync.SetDisabledWorldspaces(worldspaces))
					return { { "ok", false }, { "error", fmt::format("disabledWorldspaces must contain at most {} nonempty strings of at most {} bytes without control characters", SkySync::MaxDisabledWorldspaces, SkySync::MaxWorldspaceEditorIDLength) }, { "action", action } };
				globals::menu->RequestSettingsDirtyCheck();
				return { { "ok", true }, { "action", action }, { "persisted", false }, { "skySyncWorldspaces", skySync.GetWorldspaceStatus() } };
			});
		}
		if (action == "configure_grass_lighting") {
			const auto patch = a_args.value("grassLighting", json{});
			if (!patch.is_object() || patch.empty())
				return { { "error", "grassLighting must be a nonempty object" }, { "action", action } };
			for (const auto& [key, value] : patch.items()) {
				if (key == "EnableNewLightingModel") {
					if (!value.is_boolean())
						return { { "error", "EnableNewLightingModel must be boolean" }, { "action", action } };
				} else if (key == "PBRWrappedLightingAmount" || key == "SubsurfaceBalance" || key == "CanopyOcclusion" || key == "ClumpShading") {
					if (!value.is_number() || !Util::IsFinite(value.get<double>()) || value.get<double>() < 0 || value.get<double>() > 1)
						return { { "error", key + " must be finite and in [0,1]" }, { "action", action } };
				} else
					return { { "error", "Unknown grass lighting setting: " + key }, { "action", action } };
			}
			return RunOnMainThread([patch, action]() -> json {
				auto& lighting = globals::features::grassLighting;
				if (!globals::menu || !lighting.loaded)
					return { { "error", "Grass Lighting or menu unavailable" }, { "action", action } };
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "error", "Finish or cancel the performance measurement before changing grass lighting" }, { "action", action } };
				if (!globals::menu->PrepareSettingsMutation())
					return { { "error", globals::menu->GetSettingsSaveMessage() }, { "action", action } };
				auto settings = lighting.settings;
				if (patch.contains("EnableNewLightingModel"))
					settings.EnableNewLightingModel = patch["EnableNewLightingModel"].get<bool>();
				if (patch.contains("PBRWrappedLightingAmount"))
					settings.PBRWrappedLightingAmount = patch["PBRWrappedLightingAmount"].get<float>();
				if (patch.contains("SubsurfaceBalance"))
					settings.SubsurfaceBalance = patch["SubsurfaceBalance"].get<float>();
				if (patch.contains("CanopyOcclusion"))
					settings.CanopyOcclusion = patch["CanopyOcclusion"].get<float>();
				if (patch.contains("ClumpShading"))
					settings.ClumpShading = patch["ClumpShading"].get<float>();
				lighting.settings = settings;
				lighting.SanitizeSettings();
				globals::menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "grassLighting", lighting.CapturePerformanceSettingsState() } };
			});
		}
		if (action == "set_terrain_shadow_fix") {
			if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean())
				return { { "ok", false }, { "error", "enabled must be a boolean" } };
			return RunOnMainThread([enabled = a_args["enabled"].get<bool>()]() -> json {
				if (!globals::menu || !globals::state)
					return { { "ok", false }, { "error", "CSX settings are unavailable." } };
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing terrain shadows." } };
				if (!globals::menu->PrepareSettingsMutation())
					return { { "ok", false }, { "error", globals::menu->GetSettingsSaveMessage() } };
				globals::features::extendedMaterials.settings.EnableTerrainShadowFix = enabled;
				globals::menu->RequestSettingsDirtyCheck();
				return { { "ok", true }, { "terrainShadowFixEnabled", enabled }, { "saved", false } };
			});
		}
		if (action == "set_shallow_water_strength") {
			if (!a_args.contains("shallowWaterStrength") || !a_args["shallowWaterStrength"].is_number() ||
				!Util::IsFinite(a_args["shallowWaterStrength"].get<double>()) ||
				a_args["shallowWaterStrength"].get<double>() < 0.0 || a_args["shallowWaterStrength"].get<double>() > 1.0)
				return { { "ok", false }, { "error", "shallowWaterStrength must be finite and in [0,1]" } };
			return RunOnMainThread([strength = a_args["shallowWaterStrength"].get<float>()]() -> json {
				if (!globals::menu || !globals::state)
					return { { "ok", false }, { "error", "CSX settings are unavailable." } };
				if (PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance measurement before changing water." } };
				if (!globals::menu->PrepareSettingsMutation())
					return { { "ok", false }, { "error", globals::menu->GetSettingsSaveMessage() } };
				globals::features::unifiedWater.settings.ShallowWaterStrength = strength;
				globals::menu->RequestSettingsDirtyCheck();
				return { { "ok", true }, { "shallowWaterStrength", strength }, { "saved", false } };
			});
		}
		if (action == "feature_settings") {
			const auto featureName = a_args.value("feature", std::string{});
			const auto operation = a_args.value("settingsOperation", std::string{});
			if (featureName.empty() || (operation != "save" && operation != "load" && operation != "defaults"))
				return { { "ok", false }, { "error", "feature and settingsOperation (save, load or defaults) are required." } };
			return RunOnMainThread([featureName, operation]() -> json {
				if (!globals::menu || !globals::state)
					return { { "ok", false }, { "error", "CSX settings are unavailable." } };
				const auto features = Feature::GetFeatureList();
				const auto found = std::ranges::find_if(features, [&](Feature* feature) { return feature->GetShortName() == featureName; });
				if (found == features.end())
					return { { "ok", false }, { "error", "Unknown CSX feature." } };
				const auto settingsAction = operation == "save" ? MenuUI::GlobalSettingsAction::Save :
				                            operation == "load" ? MenuUI::GlobalSettingsAction::Load :
				                                                  MenuUI::GlobalSettingsAction::RestoreDefaults;
				const bool accepted = MenuUI::InvokeFeatureSettingsAction(settingsAction, *found);
				return { { "ok", accepted }, { "feature", featureName }, { "settingsOperation", operation },
					{ "saved", accepted && operation == "save" }, { "message", MenuUI::GetFeatureSettingsFeedback(*found).message } };
			});
		}
		if (action == "restore_defaults") {
			return RunOnMainThread([]() -> json {
				std::string error;
				if (!globals::state || !globals::state->RestoreDefaultSettings(error))
					return { { "error", error.empty() ? "Settings are unavailable" : error } };
				return { { "action", "restore_defaults" }, { "saved", false } };
			});
		}
		if (action == "set_sidebar_visible") {
			if (!a_args.contains("visible") || !a_args["visible"].is_boolean())
				return { { "error", "visible must be a boolean" } };
			return RunOnMainThread([visible = a_args["visible"].get<bool>()]() -> json {
				FeatureListRenderer::SetSidebarVisible(visible);
				return { { "action", "set_sidebar_visible" }, { "sidebarVisible", FeatureListRenderer::IsSidebarVisible() } };
			});
		}
		if (action == "set_visuals_profile_ui") {
			if (!a_args.contains("presetMode") || !a_args["presetMode"].is_string())
				return { { "ok", false }, { "error", "presetMode must be a string" } };
			const auto mode = a_args["presetMode"].get<std::string>();
			std::optional<std::string> exportFolder;
			if (a_args.contains("presetExportFolder")) {
				if (!a_args["presetExportFolder"].is_string())
					return { { "ok", false }, { "error", "presetExportFolder must be a string" } };
				exportFolder = a_args["presetExportFolder"].get<std::string>();
			}
			for (const auto* field : { "includeVisuals", "includeInterface" })
				if (a_args.contains(field) && !a_args[field].is_boolean())
					return { { "ok", false }, { "error", std::string(field) + " must be a boolean" } };
			namespace Presets = MenuUI::AdaptiveBalancePresets;
			if (mode != "export" && mode != "import")
				return { { "ok", false }, { "error", "Unknown profile transfer mode" } };
			return RunOnMainThread([mode, exportFolder, a_args]() -> json {
				auto& balance = globals::features::adaptiveBrightness;
				if (!globals::menu || !globals::state || !balance.loaded || !balance.IsInMenu() ||
					balance.IsHiddenFromUserView() || globals::state->IsFeatureDisabled(balance.GetShortName()))
					return { { "ok", false }, { "error", "Visuals is unavailable" } };
				if (PerformanceTuningRenderer::BlocksSettingsInteraction() ||
					(ImGui::GetCurrentContext() && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)))
					return { { "ok", false }, { "error", "Finish the active dialog or performance comparison before navigating" } };
				Presets::ExportFolder candidate;
				std::string error;
				if (exportFolder && !Presets::SetExportFolder(candidate, *exportFolder, error))
					return { { "ok", false }, { "error", error } };
				if (!MenuUI::SettingsPage::Select("AdaptiveBrightness", "presets"))
					return { { "ok", false }, { "error", "Presets navigation is unavailable" } };
				auto& exchange = MenuUI::VisualsProfileExchange();
				if (exportFolder)
					exchange.exportPicker.directory = std::move(candidate.directory);
				exchange.mode = mode == "import" ? 0 : 1;
				exchange.includeVisuals = a_args.value("includeVisuals", exchange.includeVisuals);
				exchange.includeInterface = a_args.value("includeInterface", exchange.includeInterface);
				globals::menu->SelectFeatureMenu("AdaptiveBrightness");
				globals::menu->OpenMenu();
				return { { "ok", true }, { "action", "set_visuals_profile_ui" },
					{ "visualsProfileUI", VisualsProfileUIStatus() } };
			});
		}
		if (a_args.contains("uiPreferences") && action != "ui_preferences")
			return { { "ok", false }, { "error", "uiPreferences requires the ui_preferences action" } };
		if (action == "ui_preferences") {
			const bool hasPatch = a_args.contains("uiPreferences");
			const auto patch = hasPatch ? a_args.at("uiPreferences") : json::object();
			if (hasPatch && !UIPreferences::Valid(patch))
				return { { "ok", false }, { "error", "uiPreferences must contain only the supported boolean fields" } };
			return RunOnMainThread([patch, hasPatch]() -> json {
				auto* menu = globals::menu;
				if (!menu || !globals::state)
					return { { "ok", false }, { "error", "CSX menu unavailable" } };
				const bool ok = !hasPatch || menu->SetUIPreferences(patch);
				return { { "ok", ok }, { "action", "ui_preferences" },
					{ "pending", menu->HasPendingUIPreferences() },
					{ "message", menu->GetSettingsSaveMessage() }, { "saveError", menu->IsSettingsSaveMessageError() },
					{ "uiPreferences", { { "Menu", { { "SkipConstraintWarning", menu->GetSettings().SkipConstraintWarning },
													   { "SkipClearCacheConfirmation", menu->GetSettings().SkipClearCacheConfirmation } } },
										   { "Performance Overlay", { { "ShowInOverlay", globals::features::performanceOverlay.settings.ShowInOverlay } } } } } };
			});
		}
		if (action == "set_hide_overview_tabs") {
			if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean())
				return { { "ok", false }, { "error", "enabled must be a boolean" } };
			return RunOnMainThread([enabled = a_args["enabled"].get<bool>()]() -> json {
				if (!globals::menu || !globals::state)
					return { { "ok", false }, { "error", "CSX menu unavailable" } };
				if (PerformanceTuningRenderer::BlocksSettingsInteraction() ||
					(ImGui::GetCurrentContext() && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)))
					return { { "ok", false }, { "error", "Finish the active dialog or performance comparison before changing navigation" } };
				if (!globals::menu->PrepareSettingsMutation())
					return { { "ok", false }, { "error", globals::menu->GetSettingsSaveMessage() } };
				if (globals::menu->GetSettings().HideOverviewTabs != enabled) {
					globals::menu->GetSettings().HideOverviewTabs = enabled;
					globals::menu->RequestSettingsDirtyCheck();
					MenuUI::DevBenchViewport::Invalidate();
				}
				return { { "ok", true }, { "action", "set_hide_overview_tabs" }, { "hideOverviewTabs", enabled } };
			});
		}
		if (action == "ui_status" || action == "open_feature" || action == "select_tab" || action == "scroll") {
			if ((a_args.contains("feature") && !a_args["feature"].is_string()) || (action != "set_sidebar_visible" && action != "ui_status" && !a_args.contains("feature")))
				return { { "ok", false }, { "error", "feature must be a feature short name or observed page ID" } };
			if ((a_args.contains("tab") && !a_args["tab"].is_string()) || ((action == "select_tab" || action == "scroll") && !a_args.contains("tab")))
				return { { "ok", false }, { "error", "tab must be an available tab ID from ui_status" } };
			if (action == "scroll" && (!a_args.contains("scrollRatio") || !a_args["scrollRatio"].is_number()))
				return { { "ok", false }, { "error", "scroll requires numeric scrollRatio in [0,1]" } };
			const auto ratio = action == "scroll" ? a_args["scrollRatio"].get<double>() : 0.0;
			if (!std::isfinite(ratio) || ratio < 0 || ratio > 1)
				return { { "ok", false }, { "error", "scrollRatio must be finite and in [0,1]" } };
			const auto featureName = a_args.value("feature", std::string{});
			const auto tab = a_args.value("tab", std::string("overview"));
			return RunOnMainThread([action, featureName, tab, ratio]() -> json {
				const auto location = MenuUI::SettingsNavigation::Resolve(featureName, tab);
				const std::string page(location.page), section(location.section);
				const bool relocated = page != featureName;
				if (action != "ui_status" && !MenuUI::SettingsNavigation::SectionAvailable(page, section, globals::game::isVR))
					return { { "ok", false }, { "error", "This section is available only in VR." } };
				if (action != "ui_status" && PerformanceTuningRenderer::BlocksSettingsInteraction())
					return { { "ok", false }, { "error", "Finish or cancel the performance comparison before navigating." } };
				if (action != "ui_status" && ImGui::GetCurrentContext() &&
					ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
					return { { "ok", false }, { "error", "Finish or cancel the open dialog before navigating." } };
				if (!globals::menu)
					return { { "ok", false }, { "error", "CSX menu unavailable" } };
				if (action == "scroll" && (!globals::menu->IsEnabled || !MenuUI::DevBenchViewport::Scroll(page, section, ratio)))
					return { { "ok", false }, { "error", "Open the target page and tab, then query ui_status for a fresh viewport with no pending scroll." } };
				if (action == "open_feature") {
					const auto features = FeatureListRenderer::GetMenuFeatures();
					const auto found = std::ranges::find_if(features, [&](Feature* feature) { return feature->GetShortName() == page; });
					const auto builtIn = FeatureListRenderer::GetBuiltInPageMenuEntryId(page);
					if (builtIn.empty() && (found == features.end() || !(*found)->IsInMenu() || (*found)->IsHiddenFromUserView() ||
											   (!dynamic_cast<MenuUI::ExternalSettingsPage*>(*found) && (!(*found)->loaded || globals::state->IsFeatureDisabled(page)))))
						return { { "ok", false }, { "error", "Unknown or unavailable feature" } };
					if (!(location.sectionMoved ? MenuUI::SettingsPage::Select(featureName.c_str(), tab.c_str()) : MenuUI::SettingsPage::Open(page.c_str())))
						return { { "ok", false }, { "error", "Save or discard the unsaved INI draft before opening this page." } };
					globals::menu->SelectFeatureMenu(builtIn.empty() ? page : builtIn);
					globals::menu->OpenMenu();
				} else if (action == "select_tab" && !(location.sectionMoved ? MenuUI::SettingsPage::Select(featureName.c_str(), tab.c_str()) : MenuUI::SettingsPage::Navigate(page.c_str(), section.c_str()))) {
					return { { "ok", false }, { "error", "Unavailable or disabled tab, or unsaved INI draft. Enable profiling in Performance > Profiling for feature timing views; save or discard INI drafts. Query ui_status for tab availability." } };
				}
				if (action == "select_tab" && relocated) {
					const auto builtIn = FeatureListRenderer::GetBuiltInPageMenuEntryId(page);
					globals::menu->SelectFeatureMenu(builtIn.empty() ? page : builtIn);
					globals::menu->OpenMenu();
				}

				return { { "ok", true }, { "action", action }, { "menuOpen", globals::menu->IsEnabled }, { "viewport", MenuUI::DevBenchViewport::Describe(globals::menu->IsEnabled) }, { "pages", MenuUI::SettingsPage::Describe() }, { "unsaved", globals::menu->HasUnsavedSettings() }, { "sidebarVisible", FeatureListRenderer::IsSidebarVisible() },
					{ "hideOverviewTabs", globals::menu->GetSettings().HideOverviewTabs }, { "visualsProfileUI", VisualsProfileUIStatus() } };
			});
		}

		if (action != "set_grass_collision_strength" && action != "status" && action != "open" && action != "open_vr_fov" && action != "set_fov_enabled" && action != "set_fov_blend_curve" && action != "close" && action != "screenshot" && action != "set_path" && action != "set_layout_unlocked" && action != "reset_menu_layout" && action != "set_menu_placement" && action != "set_wand_settings" && action != "texture_stats" && action != "set_depth_culling_settings" && action != "set_depth_culling_legacy_mode" && action != "set_depth_culling_telemetry_enabled" && action != "reset_depth_culling_telemetry" && action != "set_grass_optimizations_enabled" && action != "set_grass_optimizations_settings" && action != "set_grass_hiz_enabled" && action != "set_grass_optimizations_diagnostics_enabled" && action != "set_adaptive_balance_enabled" && action != "set_adaptive_balance_visuals" && action != "set_adaptive_balance_dof" && action != "set_foliage_lighting_enabled" && action != "set_terrain_variation_mesh_enabled" && action != "set_pbr_grass_enabled" && action != "set_pbr_grass_diagnostics_enabled" && action != "set_truepbr_verbose_json_logging" && action != "set_dynamic_cubemap_resolution" && action != "prepare_coc" && action != "prepare_tuning" && action != "set_motion_adaptive_sharpening" && action != "set_parallax_strength" && action != "set_sky_sync_sunlight" && action != "ui_status" && action != "open_feature" && action != "select_tab" && action != "scroll" && action != "restore_defaults" && action != "set_visuals_profile_ui") {
			return {
				{ "error", "unknown action" },
				{ "action", action },
				{ "supported", json::array({ "menu_opacity", "ui_preferences", "set_terrain_shadow_fix", "configure_grass_lighting", "location_sky_lighting", "apply_visuals_weather", "feature_settings", "set_shallow_water_strength", "status", "search_settings", "reveal_setting", "search_status", "grass_placement", "reset_adaptive_balance_dof", "configure_grass_collision", "grass_telemetry", "set_grass_collision_strength", "open", "open_vr_fov", "set_fov_enabled", "set_fov_blend_curve", "close", "screenshot", "set_path", "set_layout_unlocked", "reset_menu_layout", "set_menu_placement", "set_wand_settings", "texture_stats", "set_depth_culling_settings", "set_depth_culling_legacy_mode", "set_depth_culling_telemetry_enabled", "reset_depth_culling_telemetry", "set_adaptive_balance_enabled", "set_adaptive_balance_visuals", "set_adaptive_balance_dof", "set_foliage_lighting_enabled", "set_terrain_variation_mesh_enabled", "set_pbr_grass_enabled", "set_pbr_grass_diagnostics_enabled", "set_truepbr_verbose_json_logging", "set_dynamic_cubemap_resolution", "request_dynamic_cubemap_refresh", "prepare_coc", "prepare_tuning", "set_motion_adaptive_sharpening", "set_parallax_strength", "set_sky_sync_sunlight", "set_sky_sync_disabled_worldspaces", "set_grass_optimizations_enabled", "set_grass_optimizations_settings", "set_grass_background_preparation_enabled", "set_grass_culling_controls", "set_grass_hiz_enabled", "set_grass_optimizations_diagnostics_enabled", "ui_status", "open_feature", "select_tab", "set_sidebar_visible", "scroll", "restore_defaults", "set_visuals_profile_ui", "set_hide_overview_tabs" }) },
			};
		}
		const std::string path = a_args.value("path", std::string());
		if (action == "set_path" && path != "auto" && path != "overlay" && path != "in_scene") {
			return {
				{ "error", "set_path requires path auto, overlay, or in_scene" },
				{ "action", action },
				{ "path", path },
			};
		}
		if ((action == "set_fov_enabled" || action == "set_layout_unlocked" || action == "set_depth_culling_legacy_mode" || action == "set_depth_culling_telemetry_enabled" || action == "set_adaptive_balance_enabled" || action == "set_grass_optimizations_enabled" || action == "set_grass_hiz_enabled" || action == "set_grass_optimizations_diagnostics_enabled" || action == "set_foliage_lighting_enabled" || action == "set_terrain_variation_mesh_enabled" || action == "set_pbr_grass_enabled" || action == "set_pbr_grass_diagnostics_enabled" || action == "set_truepbr_verbose_json_logging" || action == "set_sky_sync_sunlight") &&
			(!a_args.contains("enabled") || !a_args.at("enabled").is_boolean())) {
			return {
				{ "error", action + " requires boolean enabled" },
				{ "action", action },
			};
		}
		if (action == "set_dynamic_cubemap_resolution" &&
			(!a_args.contains("resolution") || !a_args.at("resolution").is_number_integer())) {
			return {
				{ "error", "set_dynamic_cubemap_resolution requires integer resolution" },
				{ "action", action },
			};
		}
		json visuals = json::object();
		float parallaxStrength = ExtendedMaterials::Settings{}.ParallaxStrength;
		if (action == "set_parallax_strength") {
			const auto value = a_args.find("strength");
			if (value == a_args.end() || !value->is_number())
				return { { "error", "set_parallax_strength requires numeric strength in [0,2]" }, { "action", action } };
			const double strength = value->get<double>();
			if (!std::isfinite(strength) || strength < ExtendedMaterials::kMinParallaxStrength || strength > ExtendedMaterials::kMaxParallaxStrength)
				return { { "error", "strength must be finite and in [0,2]" }, { "action", action } };
			parallaxStrength = static_cast<float>(strength);
		}
		if (action == "set_adaptive_balance_visuals") {
			visuals = a_args.value("visuals", json::object());
			if (const auto error = ValidateAdaptiveBalanceVisuals(visuals); !error.empty())
				return { { "error", error }, { "action", action } };
		}
		json placement = json::object();
		if (action == "set_menu_placement") {
			placement = a_args.value("placement", json::object());
			if (!placement.is_object() || placement.empty())
				return { { "error", "placement must be a nonempty object" }, { "action", action } };
			for (const auto& [name, value] : placement.items()) {
				const bool scale = name == "scale";
				if ((!scale && name != "distanceMetres") || !value.is_number() || !std::isfinite(value.get<double>()) ||
					value.get<double>() < (scale ? VR::Config::kMinMenuScale : VR::Config::kMinMenuDistance) ||
					value.get<double>() > (scale ? VR::Config::kMaxMenuScale : VR::Config::kMaxMenuDistance))
					return { { "error", "placement accepts finite scale [1.5,2] and distanceMetres [1.5,3]" }, { "action", action } };
			}
		}
		json wandUpdate = json::object();
		if (action == "set_wand_settings") {
			wandUpdate = a_args.value("wand", json::object());
			if (const auto error = ValidateWandSettings(wandUpdate); !error.empty())
				return { { "error", error }, { "action", action } };
		}
		MenuDepthCullingSettingsPolicy::Update depthCulling;
		if (action == "set_depth_culling_settings") {
			std::string error;
			if (!MenuDepthCullingSettingsPolicy::TryParse(a_args.value("depthCulling", json::object()), depthCulling, error))
				return { { "error", error }, { "action", action } };
		}
		MotionSharpening::Settings motionSharpening{};
		if (action == "set_motion_adaptive_sharpening") {
			if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean() ||
				!a_args.contains("adjustment") || !a_args["adjustment"].is_number() ||
				!a_args.contains("thresholdPixels") || !a_args["thresholdPixels"].is_number() ||
				!a_args.contains("strengthCap") || !a_args["strengthCap"].is_number()) {
				return { { "error", "requires enabled, adjustment, thresholdPixels, and strengthCap" }, { "action", action } };
			}
			if (!MotionSharpening::TryCreateSettings(a_args["enabled"].get<bool>(), a_args["adjustment"].get<double>(),
					a_args["thresholdPixels"].get<double>(), a_args["strengthCap"].get<double>(), motionSharpening)) {
				return { { "error", "adjustment must be [-1,1], thresholdPixels [0,64], and strengthCap [0,1]; all must be finite" }, { "action", action } };
			}
		}
		if (action == "set_fov_blend_curve") {
			const auto error = ValidateFovBlendCurve(a_args);
			if (!error.empty())
				return { { "error", error }, { "action", action } };
		}
		const bool hasFalloff = action == "set_fov_blend_curve" && a_args.contains("falloff");
		const bool hasHorizonFadeHours = action == "set_sky_sync_sunlight" && a_args.contains("fadeHours");
		if (hasHorizonFadeHours && (!a_args.at("fadeHours").is_number() ||
									   !std::isfinite(a_args.at("fadeHours").get<double>()) ||
									   a_args.at("fadeHours").get<double>() < 0.0 ||
									   a_args.at("fadeHours").get<double>() > SkySync::MaxHorizonFadeHours))
			return { { "error", "fadeHours must be finite and between 0 and 1.5 game hours" }, { "action", action } };
		const float horizonFadeHours = hasHorizonFadeHours ? a_args.at("fadeHours").get<float>() : SkySync::DefaultHorizonFadeHours;
		const float falloff = hasFalloff ? a_args.at("falloff").get<float>() : FoveatedBlendPolicy::NeutralFalloff;
		const bool enabled = a_args.value("enabled", false);
		const json grassUpdate = a_args.value("grassOptimizations", json{});
		const uint32_t resolution = a_args.value("resolution", 0u);
		if (action == "set_dynamic_cubemap_resolution" &&
			resolution != DynamicCubemaps::kPerformanceCubemapResolution &&
			resolution != DynamicCubemaps::kQualityCubemapResolution) {
			return {
				{ "error", "set_dynamic_cubemap_resolution requires resolution 128 or 256" },
				{ "action", action },
				{ "resolution", resolution },
			};
		}

		return RunOnMainThread([action, path, enabled, resolution, motionSharpening, visuals, depthCulling, wandUpdate, placement, grassUpdate, hasFalloff, falloff, parallaxStrength, hasHorizonFadeHours, horizonFadeHours]() -> json {
			if (action == "set_wand_settings" && !globals::game::isVR)
				return { { "error", "Wand settings require Skyrim VR" }, { "errorCode", "skyrim_vr_required" }, { "action", action } };
			if ((action == "set_depth_culling_settings" || action == "set_depth_culling_legacy_mode") && !globals::game::isVR)
				return { { "error", "Depth-culling settings require Skyrim VR" }, { "errorCode", "skyrim_vr_required" }, { "action", action } };
			if (action == "prepare_coc")
				return PrepareRuntimePreflight(MenuDevBenchPreflightPolicy::Preparation::Coc);
			if (action == "prepare_tuning")
				return PrepareRuntimePreflight(MenuDevBenchPreflightPolicy::Preparation::Tuning);
			if (action == "set_depth_culling_telemetry_enabled") {
				VRDepthCullingTemporal::SetTelemetryEnabled(enabled);
				return { { "action", action }, { "enabled", enabled }, { "status", BuildStatus() } };
			}
			if (action == "reset_depth_culling_telemetry") {
				if (!VRDepthCullingTemporal::TryResetStatus()) {
					return {
						{ "error", "depth-culling telemetry is currently being updated" },
						{ "errorCode", "depth_culling_telemetry_busy" },
						{ "retrySafe", true },
					};
				}
				return { { "action", action }, { "reset", true }, { "status", BuildStatus() } };
			}
			auto* menu = globals::menu;
			if (!menu)
				return { { "error", "CSX menu unavailable" } };
			if (action == "set_fov_enabled") {
				if (!globals::features::upscaling.SetFoveatedUpscalingEnabled(enabled))
					return { { "error", "FOV requires loaded VR Upscaling; enabling also requires DLSS or FSR" }, { "errorCode", "vr_fov_unavailable" }, { "action", action } };
				return { { "action", action }, { "persisted", false }, { "fov", FovSettingsStatus() } };
			}
			if (action == "set_fov_blend_curve") {
				auto& upscaling = globals::features::upscaling;
				if (!upscaling.SetFoveatedBlendCurve(enabled, hasFalloff ? falloff : upscaling.settings.foveatedBlendFalloff))
					return { { "error", "FOV blend curve requires loaded VR Upscaling" }, { "errorCode", "vr_fov_unavailable" }, { "action", action } };
				return { { "action", action }, { "persisted", false }, { "fov", FovSettingsStatus() } };
			}
			if (action == "set_motion_adaptive_sharpening") {
				auto& settings = globals::features::upscaling.settings;
				settings.motionAdaptiveRCAS = motionSharpening.enabled;
				settings.motionSharpnessAdjustment = motionSharpening.adjustment;
				settings.motionSharpnessThreshold = motionSharpening.thresholdPixels;
				settings.motionSharpnessCap = motionSharpening.strengthCap;
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "motionAdaptiveSharpening", MotionSharpeningStatus() } };
			}
			json delegatedRequest = nullptr;
			if (action == "set_sky_sync_sunlight") {
				auto& skySync = globals::features::skySync;
				if (!skySync.loaded)
					return { { "error", "Sky Sync is not loaded" }, { "action", action } };
				if (!skySync.SetSunlightDimming(enabled, hasHorizonFadeHours ? horizonFadeHours : skySync.settings.HorizonFadeHours))
					return { { "error", "Invalid sunlight dimming settings" }, { "action", action } };
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			}
			if (action == "set_parallax_strength") {
				auto& materials = globals::features::extendedMaterials;
				if (!materials.loaded)
					return { { "error", "Extended Materials is not loaded" }, { "action", action } };
				materials.settings.ParallaxStrength = parallaxStrength;
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			}
			json deprecation = nullptr;
			if (action == "open_vr_fov") {
				if (!globals::features::vr.OpenFovSettings())
					return { { "error", "VR FOV settings are unavailable" }, { "errorCode", "vr_fov_unavailable" }, { "action", action } };
				menu->OpenMenu();
				return { { "action", action }, { "navigationQueued", true }, { "feature", "VR" }, { "tab", "FOV" }, { "status", BuildStatus() } };
			}
			if (action == "open") {
				menu->OpenMenu();
			} else if (action == "close") {
				menu->CloseMenu();
			} else if (action == "screenshot") {
				delegatedRequest = globals::features::screenshotFeature.RequestApiCapture("communityshaders.menu");
				deprecation = {
					{ "obsolete", true },
					{ "message", "communityshaders.menu screenshot is obsolete; migrate to communityshaders.screenshot contractMajor 1" },
					{ "replacement", {
										 { "tool", "communityshaders.screenshot" },
										 { "contractMajor", 1 },
										 { "action", "capture" },
									 } },
				};
			} else if (action == "set_path") {
				auto& vr = globals::features::vr;
				vr.HideOverlaysIfPresent();
				if (path == "overlay")
					vr.settings.menuOverlayPath = VR::Settings::MenuOverlayPath::IVROverlay;
				else if (path == "in_scene")
					vr.settings.menuOverlayPath = VR::Settings::MenuOverlayPath::InScene;
				else
					vr.settings.menuOverlayPath = VR::Settings::MenuOverlayPath::Auto;
				vr.InvalidatePresentedMenuSurfaces();
				vr.ResetMenuInputRuntimeState();
			} else if (action == "reset_menu_layout") {
				menu->RequestLayoutReset();
			} else if (action == "set_layout_unlocked") {
				globals::features::vr.SetMenuLayoutUnlocked(enabled);
			} else if (action == "set_menu_placement") {
				auto& vr = globals::features::vr;
				if (!REL::Module::IsVR() || !vr.settings.UnlockMenuPositionAndSize)
					return { { "error", "Unlock the VR menu layout before changing placement" }, { "action", action } };
				if (placement.contains("scale"))
					vr.settings.VRMenuScale = placement.at("scale").get<float>();
				if (placement.contains("distanceMetres"))
					vr.SetMenuDistance(placement.at("distanceMetres").get<float>());
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			} else if (action == "set_wand_settings") {
				auto& vr = globals::features::vr;
				const bool selectNavigation = wandUpdate.contains("enableWandPointing");
				const bool wandEnabled = wandUpdate.value("enableWandPointing", vr.settings.EnableWandPointing);
				const float pitch = wandUpdate.value("aimPitchTrimDegrees", vr.settings.WandAimPitchTrimDegrees);
				const bool bothLasers = wandUpdate.value("showBothLasers", vr.settings.ShowBothWandLasers);
				const bool changed = bothLasers != vr.settings.ShowBothWandLasers || wandEnabled != vr.settings.EnableWandPointing ||
				                     pitch != vr.settings.WandAimPitchTrimDegrees ||
				                     (selectNavigation && vr.settings.UseRuntimeDefaultMenuNavigation);
				if (changed) {
					vr.settings.ShowBothWandLasers = bothLasers;
					vr.settings.EnableWandPointing = wandEnabled;
					vr.settings.WandAimPitchTrimDegrees = pitch;
					if (selectNavigation)
						vr.settings.UseRuntimeDefaultMenuNavigation = false;
					vr.ResetMenuInputRuntimeState();
					menu->RequestSettingsDirtyCheck();
				}
				return { { "action", action }, { "changed", changed }, { "persisted", false }, { "status", BuildStatus() } };
			} else if (action == "set_depth_culling_settings") {
				MenuDepthCullingSettingsPolicy::Apply(depthCulling, globals::features::vr.settings);
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			} else if (action == "set_depth_culling_legacy_mode") {
				globals::features::vr.SetDepthCullingLegacyMode(enabled);
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "enabled", enabled },
					{ "method", VRDepthCullingTemporal::GetModeName(globals::features::vr.GetDepthCullingMode()) },
					{ "persisted", false }, { "status", BuildStatus() } };
			} else if (action == "set_adaptive_balance_enabled") {
				globals::features::adaptiveBrightness.SetEnabled(enabled);
				menu->RequestSettingsDirtyCheck();
			} else if (action == "set_adaptive_balance_visuals") {
				auto& balance = globals::features::adaptiveBrightness;
				if (!balance.loaded)
					return { { "error", "Visuals is not loaded" }, { "action", action } };
				if ((visuals.contains("waterHorizonEnabled") || visuals.contains("waterHorizonHazeDegrees")) && !globals::features::waterHorizon.loaded)
					return { { "error", "Water Horizon is not loaded. Enable it in Settings > Startup, save and restart the game." },
						{ "errorCode", "water_horizon_unavailable" }, { "action", action } };
				auto profile = balance.settings.globalProfile;
				if (visuals.contains("bloom")) {
					if (auto error = AdaptiveBalanceBloomControls::Apply(visuals.at("bloom"), profile.bloom, profile.bloomPresets); !error.empty())
						return { { "error", error }, { "action", action } };
				}
				profile.skySaturation = visuals.value("skySaturation", profile.skySaturation);
				profile.cloudBrightnessMult = visuals.value("cloudBrightness", profile.cloudBrightnessMult);
				profile.cloudSaturation = visuals.value("cloudSaturation", profile.cloudSaturation);
				profile.cloudGammaOffset = visuals.value("cloudGammaOffset", profile.cloudGammaOffset);
				profile.fogIntensity = visuals.value("fogIntensity", profile.fogIntensity);
				profile.sunGlareIntensity = visuals.value("sunGlareIntensity", profile.sunGlareIntensity);
				profile.effectBrightness = visuals.value("effectBrightness", profile.effectBrightness);
				profile.skyStaticBrightness = visuals.value("skyStaticBrightness", profile.skyStaticBrightness);
				profile.skyStaticTransparency = visuals.value("skyStaticTransparency", profile.skyStaticTransparency);
				profile.contrast = visuals.value("contrast", profile.contrast);
				profile.saturation = visuals.value("saturation", profile.saturation);
				profile.pointLightSaturation = visuals.value("pointLightSaturation", profile.pointLightSaturation);
				profile.pointLightCurve = visuals.value("pointLightCurve", profile.pointLightCurve);
				profile.fireIntensity = visuals.value("fireIntensity", profile.fireIntensity);
				profile.fireSaturation = visuals.value("fireSaturation", profile.fireSaturation);
				profile.fireCurve = visuals.value("fireCurve", profile.fireCurve);
				profile.ambientMult = visuals.value("ambient", profile.ambientMult);
				profile.advanced = visuals.value("lightingAdvanced", profile.advanced);
				profile.water.CausticsStrength = visuals.value("causticsStrength", profile.water.CausticsStrength);
				profile.water.CausticsTiling = visuals.value("causticsTiling", profile.water.CausticsTiling);
				profile.water.CausticsSpeed = visuals.value("causticsSpeed", profile.water.CausticsSpeed);
				profile.water.CausticsDispersion = visuals.value("causticsDispersion", profile.water.CausticsDispersion);
				profile.water.ParallaxStrength = visuals.value("parallaxStrength", profile.water.ParallaxStrength);
				profile.water.ParallaxQuality = visuals.value("parallaxQuality", profile.water.ParallaxQuality);
				if (visuals.contains("appearance")) {
					json appearance = profile.appearance;
					appearance.merge_patch(visuals.at("appearance"));
					profile.appearance = appearance.get<AdaptiveBalanceAppearanceSettings>();
				}
				auto godrays = balance.settings.godrays;
				if (visuals.contains("godrays")) {
					json updated = godrays;
					updated.merge_patch(visuals.at("godrays"));
					godrays = updated.get<AdaptiveBalanceGodray::Profiles>();
				}
				auto tint = balance.settings.imageSpaceTint;
				if (visuals.contains("imageSpaceTint")) {
					if (auto error = ImageSpaceTint::ApplyUpdate(visuals.at("imageSpaceTint"), tint); !error.empty())
						return { { "error", error }, { "action", action } };
				}
				balance.settings.godrays = godrays;
				balance.settings.imageSpaceTint = tint;
				balance.settings.globalProfile = profile;
				balance.settings.bloomEnabled = visuals.value("bloomEnabled", balance.settings.bloomEnabled);
				globals::features::waterHorizon.SetEnabled(visuals.value("waterHorizonEnabled", globals::features::waterHorizon.IsEnabled()));
				globals::features::waterHorizon.SetHazeDegrees(visuals.value("waterHorizonHazeDegrees", globals::features::waterHorizon.GetHazeDegrees()));
				balance.settings.useAmbientEffectLighting = visuals.value("useAmbientEffectLighting", balance.settings.useAmbientEffectLighting);
				balance.settings.volumetricClarity = visuals.value("volumetricClarity", balance.settings.volumetricClarity);
				balance.settings.moonReflectionStrength = visuals.value("moonReflectionStrength", balance.settings.moonReflectionStrength);
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			} else if (action == "set_grass_optimizations_settings" || action == "set_grass_hiz_enabled") {
				auto& grass = globals::features::grassOptimizations;
				if (!grass.loaded || !grass.IsHookInstalled())
					return { { "error", "Grass optimizations are unavailable" }, { "action", action } };
				std::string error;
				const json update = action == "set_grass_hiz_enabled" ? json{ { "EnableOcclusionCulling", enabled } } : grassUpdate;
				if (!grass.UpdateSettings(update, error))
					return { { "error", error }, { "action", action } };
				menu->RequestSettingsDirtyCheck();
				return { { "action", action }, { "persisted", false }, { "status", BuildStatus() } };
			} else if (action == "set_grass_optimizations_enabled" || action == "set_grass_optimizations_diagnostics_enabled") {
				auto& grass = globals::features::grassOptimizations;
				if (enabled && (!grass.loaded || !grass.IsHookInstalled()))
					return { { "error", "Grass draw batching is unavailable" }, { "action", action } };
				if (action == "set_grass_optimizations_enabled") {
					grass.SetEnabled(enabled);
					menu->RequestSettingsDirtyCheck();
				} else {
					grass.SetDiagnosticsEnabled(enabled);
				}
			} else if (action == "set_foliage_lighting_enabled") {
				globals::features::foliageLighting.SetEnabled(enabled);
				menu->RequestSettingsDirtyCheck();
			} else if (action == "set_terrain_variation_mesh_enabled") {
				if (enabled && !globals::features::terrainVariation.loaded)
					return { { "error", "Terrain Variation is not loaded" }, { "action", action } };
				globals::features::terrainVariation.SetMeshSupportEnabled(enabled);
				menu->RequestSettingsDirtyCheck();
			} else if (action == "set_pbr_grass_enabled") {
				auto& pbr = globals::features::truePBR;
				if (enabled && (!pbr.loaded || !globals::features::grassLighting.loaded))
					return { { "error", "PBR grass requires loaded True PBR and Grass Lighting" }, { "action", action } };
				pbr.settings.GrassEnabled = enabled ? 1u : 0u;
				menu->RequestSettingsDirtyCheck();
			} else if (action == "set_pbr_grass_diagnostics_enabled") {
				globals::features::truePBR.SetGrassDiagnosticsEnabled(enabled);
			} else if (action == "set_truepbr_verbose_json_logging") {
				globals::features::truePBR.enableVerboseJsonLogging = enabled;
			} else if (action == "set_dynamic_cubemap_resolution") {
				globals::features::dynamicCubemaps.SetCubemapResolution(resolution);
				menu->RequestSettingsDirtyCheck();
			}
			if (action == "texture_stats")
				return { { "action", action }, { "texture", InspectMenuTexture() }, { "status", BuildStatus() } };
			if (action == "set_dynamic_cubemap_resolution")
				return { { "action", action }, { "resolution", resolution }, { "persisted", false }, { "status", BuildStatus() } };
			json result = {
				{ "action", action },
				{ "path", path },
				{ "delegatedRequest", std::move(delegatedRequest) },
				{ "status", BuildStatus() },
			};
			if (!deprecation.is_null())
				result["deprecation"] = std::move(deprecation);
			return result;
		});
	}

	void ToolHandler(void*, const char* a_argsJson, void* a_sink, DevBenchAPI::WriteFn a_write) noexcept
	{
		json output;
		try {
			json args = json::object();
			if (a_argsJson && *a_argsJson)
				args = json::parse(a_argsJson);
			if (!args.is_object())
				throw std::runtime_error("arguments must be a JSON object");
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args))
				output = std::move(*mismatch);
			else
				output = BuildResult(args);
		} catch (const std::exception& e) {
			output = { { "error", "invalid request" }, { "detail", e.what() } };
		} catch (...) {
			output = { { "error", "unknown handler error" } };
		}

		BuildProvenance::AttachProducer(output);
		try {
			const std::string serialized = CSX::Api::DumpForDevBench(output);
			a_write(a_sink, serialized.c_str());
		} catch (...) {
			a_write(a_sink, R"({"error":"response serialization failed"})");
		}
	}
}

namespace MenuDevBenchBridge
{
	void Install()
	{
		if (g_installAttempted.exchange(true, std::memory_order_acq_rel))
			return;
		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench) {
			logger::info("MenuDevBenchBridge: devbench host not present; menu tool not registered");
			return;
		}

		static constexpr const char* baseDescriptor =
			R"({"description":"set_adaptive_balance_visuals accepts waterHorizonEnabled; this shared water control does not require Visuals to be enabled. status.adaptiveBalanceVisuals.configured reports waterHorizonEnabled. Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. status.depthCullingTemporal reports submissionReasons and lastSubmissionReason for the one-shot native registration handoff. lastProducerAgeFrames is unsigned modular CSX frame age of the observed stamp, diagnostic only, not an operational freshness limit; null means no producer stamp or frame counter. Missing or mismatched registrations retain native results without writes. Scene and camera identity and live per-eye frusta are checked independently of cached projections. Live frusta are compared at consecutive native readbacks because depth rendering temporarily changes the left-eye frustum; the one-use baseline is bound to camera and policy epochs. Valid camera, scene and projection discontinuities share the ranked 64-object recovery budget. Invalid depth/view evidence preserves native results. transitionPromoted counts discontinuity promotions, which are also included in totalPromoted. Compatible resource generation changes alone do not force visibility. motionExpansions counts actual calculations; directEligible and expandedEligible classify ordinary candidates, budgetSaturated counts recovery attempts above 64 eligible slots and eligibleUnpromoted includes cancelled promotions. Recovery duration covers ranked recovery, excluding native readback and submission validation. set_grass_collision_strength requires finite collisionStrength in [0,5], with 1 using the simulated response and 0 removing displacement. Stages settings without saving; takes effect on the next grass frame for the player and other actors, on SE/AE/VR with native or batched grass. It changes strength, not collision area, and does not enable Grass Collision. status.grassCollision reports availability, enablement and strength. prepare_coc and prepare_tuning require an explicitly finished FOV-only mask already matching the fixture outer scale; they preserve its confirmed geometry and never accept setup on the user's behalf. fov_only_calibration_required means Mask setup finished is required; fov_only_fixture_setup_required means the outer fit differs from the requested fixture. set_layout_unlocked only permits or prevents placement edits; locking preserves saved values and the current world anchor. fixedWorldMenuReanchorPending reports a pending recenter. Fixed-world menus recenter on opening and hold their transform while open. set_path selects auto, overlay, or in_scene. auto uses IVROverlay on SteamVR from startup, and in-scene for OpenComposite or when IVROverlay is unavailable. set_wand_settings requires a nonempty wand object with optional enableWandPointing, showBothLasers and aimPitchTrimDegrees (-90 to 90 degrees). Explicit enableWandPointing selects manual navigation; pitch alone preserves navigation mode. This VR-only action stages settings without saving, validates every field before mutation and releases held menu input only when settings change. status.wand reports saved and effective navigation, pitch, controller ownership and each hand pose/intersection. OCU sharing is selected automatically when its pointer API is available. ocuPointerAvailable identifies the API; ocuPointerValid identifies a fresh accepted snapshot. ocuPointerGeneration, ocuPointerFrameId and ocuPointerOwnedHands identify the snapshot and physical hand lease mask (bit 0 left, bit 1 right). Each hand reports physicalHand, usingOCUPointer, ocuOwnsInput, ownership-gated ocuTriggerDown, release-gated ocuTriggerEligible and physical ocuTriggerSequence and per-hand ocuOwnershipGeneration. beamColor and dotColor report the current idle/pressed straight-alpha sRGB palette shared with OCU, with inactive-hand alpha reduced when both lasers are visible; standalone pointers use the matching warm-idle and blue-pressed defaults. poseSource ocu_shared_pointer applies aimPitchTrimDegrees once in OCU after its calibration, then shares the smoothed ray without a second CSX trim or cursor filter. Invalid shared samples suppress wand interaction until recovery. poseSource render_model_tip is the runtime render-model component; raw_controller is its fallback when no shared API is available. set_sidebar_visible requires boolean visible and shows or hides the shared feature sidebar for this menu session without changing feature selection, column widths or saved settings. It overrides hover auto-hide until its preference is changed. ui_status reports sidebarVisible. Inspect and control the CSX VR menu, desktop/headset layout lock, independent exterior/interior depth-culling settings, Advanced/Legacy policy and recovery telemetry, Visuals and Foliage Lighting runtime state, TruePBR verbose JSON logging, dynamic cubemap resolution, and optional DLSS/DLAA RCAS and Luma Unsharp motion-adaptive sharpening. set_pbr_grass_enabled requires boolean enabled and stages authored PBR grass shading without saving settings or changing grass density, culling or deformation. Default false; rendering also requires enabled True PBR and Grass Lighting and a compiled grass shader pair. Uses the existing shader permutations, with no compilation triggered by this toggle. Basic grass remains available when disabled; authored PBR textures always use their full alpha texture. set_pbr_grass_diagnostics_enabled requires boolean enabled and toggles cumulative material-setup counters only. They count material binds, not instances or completed GPU draws; enabling does not reset them. Diagnostics also enable profiler scopes Grass::PBRRequested and Grass::Legacy; the former measures requested shading and may include a shader fallback. Use communityshaders.profiler with these scopes for a separate diagnostic capture and whole-frame timings with diagnostics off for performance windows. status.pbrGrass reports configuration, lighting availability and counters; availability is not proof of a completed PBR draw. These controls support SE, AE and VR. set_parallax_strength requires finite numeric strength in [0,2] and loaded Extended Materials. It stages live mesh and terrain parallax depth and self-shadow sampling, including TruePBR; 1 preserves authored depth, 0 disables depth and self-shadows while retaining terrain height blending. Water is independent. It does not enable material features or save settings. status reports parallaxStrength and extendedMaterialsLoaded. set_terrain_variation_mesh_enabled requires boolean enabled and stages mesh anti-tiling until settings are saved; enabling requires Terrain Variation to be loaded. status reports terrainVariationMeshEnabled and terrainVariationMeshActive. This control supports SE, AE and VR. set_adaptive_balance_dof stages a partial depthOfField object without saving or enabling Visuals. enabled gates manual overrides only; fixUnderwaterFogDofBlur is independent. The Visuals master gates both. sceneDof and underwaterDof accept locked, values and baseline objects; mode is 0-3, blurRadius 0-7, depth and range 0-50000, autofocus depth and range 0-10000, and blur strengths 0-1. Unknown fields, nulls, wrong types, non-finite values and out-of-range values reject the entire patch. Active performance measurements block mutation. status.adaptiveBalanceDepthOfField reports saved settings, active gates, live scene/underwater values and separate data availability. Underwater rendering uses Back mode with autofocus off; other stored values remain available for compatibility. These global settings do not inherit from profiles or locations. set_adaptive_balance_enabled requires boolean enabled and stages the Visuals master toggle until settings are saved. Off bypasses all its Global, profile, and location lighting, color, Bloom, water, wind response, and global depth-of-field adjustments while preserving engine wind and independent renderer features. status reports adaptiveBalanceEnabled and adaptiveBalanceActive. set_motion_adaptive_sharpening applies signed strength adjustment above a threshold in output pixels per frame, capped on the 0-1 sharpness scale; it requires all four settings and stages them until settings are saved. The selected fixed sharpener is used without valid current motion; status reports the selected sharpener, last dispatch result and current applicability. FSR sharpening is unchanged. The screenshot action is obsolete and retained temporarily for migration; use communityshaders.screenshot contractMajor 1 instead. set_layout_unlocked enables desktop move, resize, and docking plus headset custom placement and grip dragging. Resolution changes are staged in memory; save settings and restart to apply them. set_depth_culling_settings requires a nonempty depthCulling object with exteriorEnabled, interiorEnabled, exteriorMinExtent and/or interiorMinExtent; extents must be finite numbers in [0,1000]. Unknown fields reject the whole update. Exterior and interior controls are independent. set_depth_culling_legacy_mode selects Legacy when enabled and Advanced when disabled; both methods are available at normal logging levels; save settings to keep the selection after restart. status.depthCullingConfiguredPolicy and depthCullingTemporal.policy retain the historical machine value balanced for Advanced. Both setters require Skyrim VR and stage changes until settings are saved. The Legacy setter response retains enabled, method (balanced or legacy), persisted=false and status. Depth-culling telemetry controls affect measurements only, never culling policy. prepare_coc is a one-shot pre-assay gate: it requires in-game Skyrim VR and startup-active VR FPS Stabilizer profile sync, then enables runtime-only developer mode and the fixed FOV plus TAA 0.3/0.7 fixture without saving settings. prepare_tuning applies the same runtime-only fixture in-game without requiring VR FPS Stabilizer profile sync. prepare_coc and prepare_tuning reject enabled NR with nr_must_be_disabled_for_taa_fixture before any mutation because their fixed FOV + TAA fixture is incompatible. Both preparation actions return explicit ok: true only when their postconditions are ready, otherwise false; applied and changed separately report mutation. Neither preparation action changes cells. open_vr_fov opens the menu and queues navigation to the VR FOV tab, reveals that feature's Advanced settings, clears the feature search and expands its category without changing graphics settings. It requires loaded, enabled Skyrim VR settings. set_fov_enabled requires boolean enabled and uses the same VR FOV switch as the menu. Turning FOV on selects SSGI FOV and Screen Space Shadows FOV without enabling their parent effects; repeated enabled=true preserves individual choices. Turning FOV off keeps the child selections. Requires loaded VR Upscaling and DLSS/FSR when enabling. Does not save settings. status.fov and the setter response report selections and control availability. Every response identifies the exact producing DLL. expectedBuildId makes requests fail closed when the loaded binary is not the intended build. set_adaptive_balance_visuals accepts an optional nested visuals.appearance object for directional saturation/colour curve/tint, ambient saturation, fog colour brightness/tint, cloud opacity/tint, sky gradient intensity/curve/tint, stars grading, sky-static mist colour, non-fire particle and additive glow-sprite appearance, particle lighting influence, and godray/cloud-shadow profile adjustments. Appearance fields require Global lightingAdvanced and compose with active day/night and location layers. Neutral multipliers/curves are 1 and tint multipliers are white. godrayTint is an RGB replacement colour with godrayTintAmount default 0; it overlays existing standalone godray custom colour without changing saved Volumetric Lighting settings. Godray intensity/opacity/saturation and cloudShadowStrength multiply standalone settings within their renderer bounds. Disabled/unloaded parent features remain disabled; godray tuning requires ImageSpace pixel replacement. Particle/glow-sprite classification follows shader material flags, can include similarly authored effects, and does not change emitted point lights or radius. Existing fire controls remain separate. status.adaptiveBalanceVisuals.global.appearance and effective.appearance report saved Global and composed Visuals adjustments, before standalone godray/cloud-shadow composition. All values must be finite, RGB arrays exactly three numeric channels, and unknown nested fields reject the whole update. set_adaptive_balance_visuals stages a partial update to Global Visuals controls using a nonempty visuals object; values must be finite and within schema bounds, and unknown fields reject the whole update. It does not enable Visuals or save settings. ambient, skySaturation, pointLightSaturation, pointLightCurve, fireIntensity, fireSaturation and fireCurve are under Lighting and require that layer's detailed lighting controls; ambient scales the final vanilla or IBL ambient contribution once, independently of DALC matching; optional lightingAdvanced controls that existing switch. pointLightCurve defaults to 1, accepts [0.1,4], and adjusts general point-light colour with pow(max(inputRGB,0),curve) per component before light-space conversion, intensity and saturation; 1 bypasses the curve exactly. It composes across active Visuals layers and changes colour response, not distance falloff or light radius. pointLightSaturation defaults to 1, accepts [0,2], and adjusts general point-light color, including linear, spot, omnidirectional and particle lights, independently of Linear Lighting; 0 makes their illumination monochrome, and 1 preserves it. It composes across active Visuals layers and does not change flame textures or light radius. fireIntensity [0,5], fireSaturation [0,2] and fireCurve [0.25,4] all default to 1 and compose across active layers. They adjust visible flame intensity, saturation and color response for fire classified from additive effect-shader flags; they do not require ENB profiles or change emitted point lights. Coverage depends on material flags: differently authored fire can be missed, and non-fire effects sharing those flags can also match. contrast and saturation belong to Color, are independent of lightingAdvanced and Linear Lighting, and grade the composed scene including bloom before fades. Both default to 1; contrast uses a hue-preserving luminance curve around middle gray, and saturation 0 makes the scene monochrome. The six caustics/parallax fields belong to Water. status.adaptiveBalanceVisuals reports configured Global values and effective composed values. Water Effects and water-parallax shader features must be loaded for their respective controls to affect rendering. Cloud brightness, saturation and gamma are independent of sky controls. fogIntensity scales vanilla distance-fog opacity. useAmbientEffectLighting (boolean, default false) is a global Visuals switch independent of lightingAdvanced; it replaces weather lighting on in-world effect meshes and sky statics with ambient/IBL plus shadowed directional light. effectBrightness and skyStaticBrightness scale the corresponding weather or ambient/directional lighting; 1 preserves brightness, and the existing Effects lighting multiplier is independent. The master/runtime and performance-measurement gates bypass the ambient switch while preserving its saved value. skyStaticTransparency fades sky-static effect meshes, and sunGlareIntensity scales glare already drawn; it does not restore missing glare or weather lens flares. These eight atmosphere fields require lightingAdvanced for the Global layer, support SE/AE/VR and default to neutral except migrated cloud values inherit saved sky adjustments. status.adaptiveBalanceWeatherColorsAvailable reports whether the weather-color hook installed; on failure weather-driven effect/sky-static brightness and sky-gradient grades leave native colors unchanged. status.adaptiveBalanceVisuals.effective.cloudGamma reports the composed gamma, including the active Linear Lighting baseline and profile layers. set_fov_blend_curve requires boolean enabled and optional finite falloff in [0.5,2]. It stages the VR FOV Blend Curve checkbox and remembered exponent without enabling FOV or saving settings; omitted falloff preserves the saved value. Off or exponent 1 restores the standard inner transition. The curve affects only an active nonzero-width centre-to-TAA transition, retaining mask geometry and width. FOV-only and inactive transition edits preserve the preference without resetting history; active visual changes reset affected history. Requires loaded VR Upscaling; status.fov.blendCurve reports enabled, saved falloff, effectiveFalloff and applicability. set_sky_sync_sunlight requires boolean enabled for direct-light horizon dimming, with optional finite fadeHours in [0,1.5] game hours; omission preserves the current duration. Stages settings without saving and applies on the next sky update in SE/AE/VR. Requires loaded Sky Sync; its master Enable switch still gates the effect. status.skySyncSunlight reports availability, settings and the last applied brightness factor. Moon selection follows climate night boundaries regardless of dimming or visual sun-path offsets. set_pbr_grass_enabled requires boolean enabled and stages PBR grass shading without saving or shader recompilation; enabling requires loaded True PBR and Grass Lighting. Their parent enabled settings also gate rendering. set_pbr_grass_diagnostics_enabled requires boolean enabled and toggles DevBench-only cumulative material and draw diagnostics. set_grass_optimizations_enabled stages the master grass batching switch. Grass diagnostics expose expiredResidents for visibility-age retirement and pressureEvictions for visible-source admission; nativeVisibilityBypassed is retained as zero because native visibility is preserved for fallback. Grass status distinguishes hookInstalled from renderingAvailable; a latched rendering failure keeps native draws and makes the enabled-state performance measurement unavailable. set_grass_optimizations_settings stages a nonempty partial grassOptimizations object with schema-bounded booleans and finite numbers; unknown fields and invalid threshold ordering reject the whole transaction. Changes apply next grass frame without shader recompilation or saving. Defaults enable batching, frustum tests, density reduction and grass Hi-Z; mesh LOD stays off. Density off disables projected-size thinning. CollisionDistance defaults to 2048 units, accepts 0 through 20480 and fades optimized grass collision to zero at that radius; zero disables collision, and the Grass Collision local area still applies. Distance, fade and mesh cost controls remain independent; missing or incompatible middle/far LOD meshes retain full meshes. set_grass_hiz_enabled requires boolean enabled and changes only grass occlusion for same-build A/B. It works with Advanced and Legacy scene culling. The master grass switch is independent. status.grassOptimizations also reports representative queue counts, cullingDispatches, cullingUploadMaps, drawsUsingFrameCulling and residentCullingBytes when diagnostics are enabled. status.grassOptimizations reports settings and Hi-Z availability. set_grass_optimizations_diagnostics_enabled toggles DevBench-only capture, admission, draw rejection, persistent CPU bucket and source reuse, native visibility bypass, coarse group/instance rejection, incremental-record upload/reuse, grass Hi-Z build-failure/state and same-model compatibility counters plus asynchronous GPU eye-instance counts for frustum, density, distance, fade, Hi-Z failure reasons and each surviving LOD tier; CPU coarse counts are logical instances before per-eye GPU counts. Counters are cumulative and GPU counts may lag several frames. Use profiler pass timings alongside on/off A/B; rejected instance counts alone do not establish a performance benefit. ui_status lists observed setup pages and their visible tab IDs. VR sections are fov, fov-effects, depth-culling, stereo, layout, controls and diagnostics. The controls section groups menu navigation, pointer response and controller shortcuts. open_feature opens a visible, loaded feature overview or the VR-only VRFpsStabilizer companion page, including its inactive warning when the installed main INI or plugin is unavailable; select_tab navigates an available tab without editing settings. Feature profiling sections require Enabled on the main Profiling page; disabled Profiling cards stay visible and cannot be opened. ui_status page tabs report enabled and disabledReason. Navigation rejects open dialogs, active performance measurements and switching between Stabilizer INI editors with unsaved drafts. Stabilizer uses its own INI save actions, independently of CSX settings. open_feature also accepts the existing Home, General, Advanced, Profiling and PerformanceTuning pages. scroll requires feature, tab and scrollRatio (0=top, 1=bottom); it queues a bounded request for the fresh observed viewport only, while the menu is open and no modal or measurement is active. ui_status.viewport reports fresh, page, tab (legacy for untabbed content), scrollY, scrollMaxY, height, pending and requested/applied generations. Acceptance is not observed scrolling; verify appliedGeneration and scrollY on a later ui_status. Menu closure or queued navigation immediately invalidates observations and cancels unapplied requests; requests belong to the observed ImGui context and window and expire after two UI frames or 500ms. Fresh observations must be from the current or preceding UI frame and at most 500ms old. Viewport observation and scroll controls are compiled only in DevBench builds. restore_defaults applies installed SettingsDefault.json in memory for menu, shader and loaded-feature settings without saving; it preserves the dirty baseline and refuses during save/load or performance measurements. set_wand_settings accepts showBothLasers; both beams remain visible when they miss the menu, with exclusive drag capture. set_menu_placement requires unlocked VR layout and placement with scale [1.5,2] and/or distanceMetres [1.5,3]. Distance preserves apparent HMD window size; controller windows retain their scale. Changes are session-only until settings are saved. set_visuals_profile_ui selects the visible Visuals import/export mode using presetMode, without importing, exporting or changing settings. It changes only session UI navigation, never settings or files. The diagram uses the active theme accent with lighter export and darker import shades. full includes the base appearance and all location overrides; base includes the global layer, five base profiles, shared lighting, depth of field and timing. ui_status.visualsProfileUI reports the selected mode and collection. Import and export files still require the explicit UI action.","outputSchema":{"type":"object","properties":{"ok":{"type":"boolean","description":"For UI actions, true means accepted, not completed scrolling. For prepare_coc and prepare_tuning, true only when runtime preparation postconditions are ready; applied and changed describe mutation separately."},"menuOpen":{"type":"boolean"},"viewport":{"type":"object","description":"Latest rendered settings viewport; fresh is false after navigation, closure, a missing context or stale UI frames. appliedGeneration acknowledges issuing a scroll target; verify scrollY in a later observation.","properties":{"fresh":{"type":"boolean"},"page":{"type":"string"},"tab":{"type":"string"},"frame":{"type":"integer"},"scrollY":{"type":"number"},"scrollMaxY":{"type":"number"},"height":{"type":"number"},"pending":{"type":"boolean"},"requestedGeneration":{"type":"integer"},"appliedGeneration":{"type":"integer"}}},"wand":{"$ref":"#/$defs/wandStatus"},"status":{"type":"object","properties":{"wand":{"$ref":"#/$defs/wandStatus"},"grassCollision":{"type":"object","properties":{"loaded":{"type":"boolean"},"enabled":{"type":"boolean"},"collisionStrength":{"type":"number","minimum":0,"maximum":5}}}}},"collisionStrength":{"type":"number","minimum":0,"maximum":5},"visualsProfileUI":{"type":"object","properties":{"mode":{"type":"string","enum":["export","import"]}}}},"$defs":{"wandStatus":{"type":"object","description":"Live wand diagnostics, returned directly by status and under status by setting actions. OCU hand mask uses bit 0 for physical left and bit 1 for physical right.","properties":{"showBothLasers":{"type":"boolean","description":"Both tracked beams are shown; drag capture remains exclusive."},"ocuPointerAvailable":{"type":"boolean"},"ocuPointerValid":{"type":"boolean"},"ocuPointerGeneration":{"type":"integer","minimum":0},"ocuPointerFrameId":{"type":"integer","minimum":0},"ocuPointerOwnedHands":{"type":"integer","minimum":0,"maximum":3},"pointerColorSpace":{"type":"string","enum":["srgb_straight_alpha"]},"beamColor":{"type":"array","minItems":4,"maxItems":4,"items":{"type":"number","minimum":0,"maximum":1}},"dotColor":{"type":"array","minItems":4,"maxItems":4,"items":{"type":"number","minimum":0,"maximum":1}},"hands":{"type":"array","items":{"type":"object","properties":{"controller":{"type":"string","enum":["primary","secondary"]},"physicalHand":{"type":"string","enum":["left","right"]},"poseSource":{"type":["string","null"],"enum":["ocu_shared_pointer","render_model_tip","raw_controller",null]},"usingOCUPointer":{"type":"boolean"},"ocuOwnsInput":{"type":"boolean"},"ocuTriggerDown":{"type":"boolean"},"ocuTriggerEligible":{"type":"boolean"},"ocuTriggerSequence":{"type":"integer","minimum":0},"ocuOwnershipGeneration":{"type":"integer","minimum":0}}}}}}},"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged."},"inputSchema":{"type":"object","properties":{"visible":{"type":"boolean","description":"Show or hide the feature sidebar for set_sidebar_visible."},"action":{"type":"string","description":"screenshot is obsolete; use communityshaders.screenshot contractMajor 1 action capture","enum":["status","open","open_vr_fov","set_fov_enabled","set_fov_blend_curve","close","screenshot","set_path","set_layout_unlocked","set_wand_settings","texture_stats","set_depth_culling_settings","set_depth_culling_legacy_mode","set_depth_culling_telemetry_enabled","reset_depth_culling_telemetry","set_adaptive_balance_enabled","set_adaptive_balance_visuals","set_adaptive_balance_dof","set_foliage_lighting_enabled","set_terrain_variation_mesh_enabled","set_pbr_grass_enabled","set_pbr_grass_diagnostics_enabled","set_truepbr_verbose_json_logging","set_dynamic_cubemap_resolution","prepare_coc","prepare_tuning","set_motion_adaptive_sharpening","set_parallax_strength","set_sky_sync_sunlight","set_grass_optimizations_enabled","set_grass_optimizations_settings","set_grass_hiz_enabled","set_grass_optimizations_diagnostics_enabled","ui_status","open_feature","select_tab","set_sidebar_visible","scroll","restore_defaults","set_menu_placement","set_grass_collision_strength","set_visuals_profile_ui"],"default":"status"},"path":{"type":"string","enum":["auto","overlay","in_scene"],"description":"auto uses IVROverlay on SteamVR from startup; OpenComposite and runtimes without IVROverlay use in_scene."},"enabled":{"type":"boolean","description":"Boolean state required by a setter action. prepare_coc and prepare_tuning require an explicitly confirmed FOV-only fit matching the fixture outer boundary; they preserve that outer fit and initialize the fixed TAA centre and inner feather."},"adjustment":{"type":"number","minimum":-1,"maximum":1,"description":"Signed RCAS or Luma Unsharp sharpness adjustment in motion."},"thresholdPixels":{"type":"number","minimum":0,"maximum":64,"description":"Motion threshold in output pixels per frame."},"strengthCap":{"type":"number","minimum":0,"maximum":1,"description":"Maximum adjusted strength on the DLSS sharpness slider scale."},"resolution":{"type":"integer","enum":[128,256],"description":"Dynamic cubemap resolution staged for the next game restart."},"expectedBuildId":{"type":"string","description":"Exact 64-character CSX Build ID required for this operation."},"wand":{"type":"object","minProperties":1,"additionalProperties":false,"properties":{"enableWandPointing":{"type":"boolean"},"aimPitchTrimDegrees":{"type":"number","minimum":-90,"maximum":90,"description":"Controller pitch in degrees; standalone CSX applies it locally and shared OCU pointing applies it once in OCU before smoothing."},"showBothLasers":{"type":"boolean","default":false}}},"depthCulling":{"type":"object","minProperties":1,"additionalProperties":false,"properties":{"exteriorEnabled":{"type":"boolean"},"interiorEnabled":{"type":"boolean"},"exteriorMinExtent":{"type":"number","minimum":0,"maximum":1000},"interiorMinExtent":{"type":"number","minimum":0,"maximum":1000}}},"visuals":{"type":"object","minProperties":1,"additionalProperties":false,"properties":{"waterHorizonEnabled":{"type":"boolean","description":"Extend normal and Unified Water to the horizon. Standalone HorizonFix.dll blocks CSX startup; disable it to use the built-in horizon."},"useAmbientEffectLighting":{"type":"boolean","description":"Global ambient/IBL and directional effect lighting, default false; independent of lightingAdvanced."},"lightingAdvanced":{"type":"boolean"},"skySaturation":{"type":"number","minimum":0,"maximum":2},"contrast":{"type":"number","minimum":0.5,"maximum":2},"saturation":{"type":"number","minimum":0,"maximum":2},"pointLightSaturation":{"type":"number","minimum":0,"maximum":2,"default":1,"description":"General point-light saturation; 0 is monochrome and 1 preserves color. Requires Global lightingAdvanced; omission preserves the saved value."},"pointLightCurve":{"type":"number","minimum":0.1,"maximum":4,"default":1,"description":"General point-light colour curve applied per component to nonnegative input RGB before light-space conversion, intensity and saturation; 1 bypasses exactly. Requires Global lightingAdvanced; omission preserves the saved value. Does not change radius or distance falloff."},"fireIntensity":{"type":"number","minimum":0,"maximum":5,"default":1,"description":"Visible flame intensity for classified fire effects; 1 is neutral. Requires Global lightingAdvanced; omission preserves the saved value."},"fireSaturation":{"type":"number","minimum":0,"maximum":2,"default":1,"description":"Visible flame saturation for classified fire effects; 0 is monochrome and 1 is neutral. Requires Global lightingAdvanced; omission preserves the saved value."},"fireCurve":{"type":"number","minimum":0.25,"maximum":4,"default":1,"description":"Visible flame color response curve for classified fire effects; 1 is neutral. Requires Global lightingAdvanced; omission preserves the saved value."},"ambient":{"type":"number","minimum":0,"maximum":5},"causticsStrength":{"type":"number","minimum":0,"maximum":2},"causticsTiling":{"type":"number","minimum":0.25,"maximum":4},"causticsSpeed":{"type":"number","minimum":0,"maximum":3},"causticsDispersion":{"type":"number","minimum":0,"maximum":2},"parallaxStrength":{"type":"number","minimum":0,"maximum":2},"parallaxQuality":{"type":"integer","minimum":4,"maximum":64},"cloudBrightness":{"type":"number","minimum":0,"maximum":2},"cloudSaturation":{"type":"number","minimum":0,"maximum":2},"cloudGammaOffset":{"type":"number","minimum":-1,"maximum":1},"fogIntensity":{"type":"number","minimum":0,"maximum":5},"sunGlareIntensity":{"type":"number","minimum":0,"maximum":5},"effectBrightness":{"type":"number","minimum":0,"maximum":2},"skyStaticBrightness":{"type":"number","minimum":0,"maximum":2},"skyStaticTransparency":{"type":"number","minimum":0,"maximum":1}}},"falloff":{"type":"number","minimum":0.5,"maximum":2,"description":"Optional FOV blend exponent; 1 is neutral. Omission preserves the saved value."},"strength":{"type":"number","minimum":0,"maximum":2,"description":"Global Extended Materials parallax depth; 1 is neutral, 0 disables depth and self-shadows. Water is separate."},"fadeHours":{"type":"number","minimum":0,"maximum":1.5,"description":"Optional Sky Sync direct-light recovery/fade duration on the night side of sunset/sunrise, in game hours; omission preserves the current value."},"grassOptimizations":{"type":"object","minProperties":1,"additionalProperties":false,"properties":{"Enabled":{"type":"boolean"},"CrossCellBatching":{"type":"boolean"},"FrustumCulling":{"type":"boolean"},"DensityReduction":{"type":"boolean"},"EnableMeshLOD":{"type":"boolean"},"EnableMidLOD":{"type":"boolean"},"EnableFarLOD":{"type":"boolean"},"EnableOcclusionCulling":{"type":"boolean"},"MinPixelSize":{"type":"number","minimum":0,"maximum":64},"FullDetailPixelSize":{"type":"number","minimum":0.01,"maximum":256},"MinDensity":{"type":"number","minimum":0,"maximum":1},"MidLODPixelSize":{"type":"number","minimum":0.01,"maximum":128},"FarLODPixelSize":{"type":"number","minimum":0.01,"maximum":128},"MeshLODBandPixels":{"type":"number","minimum":0.01,"maximum":32},"OcclusionBias":{"type":"number","minimum":0,"maximum":0.05},"MeshCostBias":{"type":"number","minimum":0,"maximum":1},"CostBiasStartDistance":{"type":"number","minimum":0,"maximum":20000},"InvisibleFadeCull":{"type":"number","minimum":0,"maximum":1},"RenderDistanceOverride":{"type":"number","minimum":0,"maximum":100000},"EdgeFadeStart":{"type":"number","minimum":0,"maximum":1},"SimpleShadingPixelSize":{"type":"number","minimum":0,"maximum":32},"CollisionDistance":{"type":"number","minimum":0,"maximum":20480,"default":2048}}},"feature":{"type":"string","description":"Feature short name or VRFpsStabilizer companion page; ui_status reports observed page IDs."},"tab":{"type":"string","description":"Available section ID reported in ui_status tabs; showTab indicates top-tab visibility. Feature performance and profiling tools open from the icons at the right of the tab bar. Feature performance sections combine measurements and both profiling views. All connected features expose an independent profiling section. Its icon remains visible but disabled while profiling is off; opening it requires Enabled on the main Profiling page. ui_status tabs report enabled and disabledReason. NeuralRendering GPU mode includes separate D3D12 inference timings; CPU mode does not request GPU timestamps. Performance pages share overview, presets, streaming (Texture Streaming), timings, tuning and overlay tabs. Texture Streaming retains its feature ID, quality/categories/status sections, enable controls and feature settings footer inside the streaming tab; it is absent from the lower feature sidebar. Its existing profiling and cost-measurement eligibility and MyPerformance toggle support are unchanged. PerformancePresets hosts Performance, Balanced, Quality and MyPerformance; Performance/presets opens that destination. Preset operations are exposed by communityshaders.performance_tuning. Profiling opens live aggregate timings and runtime feature switches. PerformanceTuning uses Compare and Quick scan all features radio choices within tuning. Legacy quick_scan and compare section links select the corresponding choice. Quick scan captures timings without changing settings; Compare retains individual on/off measurements."},"scrollRatio":{"type":"number","minimum":0,"maximum":1,"description":"Normalized vertical viewport offset for scroll."},"placement":{"type":"object","minProperties":1,"additionalProperties":false,"properties":{"scale":{"type":"number","minimum":1.5,"maximum":2},"distanceMetres":{"type":"number","minimum":1.5,"maximum":3}}},"collisionStrength":{"type":"number","minimum":0,"maximum":5,"description":"Grass Collision bending multiplier. 1 uses the simulated response, 0 removes deformation. Used by set_grass_collision_strength."},"presetMode":{"type":"string","enum":["export","import"],"description":"Session-only Visuals Presets mode; does not read or write a file."}}}})";
		static const std::string descriptor = [] {
			auto document = json::parse(baseDescriptor);
			const json fovStatusSchema{
				{ "type", "object" },
				{ "properties", {
					{ "ssgiSelected", { { "type", "boolean" }, { "description", "Saved shared-mask AO request; retained when incompatible with the selected SSGI processing." } } },
					{ "ssgiAvailable", { { "type", "boolean" }, { "description", "Runtime and selected processing support shared-mask AO, independently of ssgiSelected." } } },
					{ "ssgiActive", { { "type", "boolean" }, { "description", "Shared-mask AO is selected and available; describes routing eligibility, not a successful GPU dispatch receipt." } } },
					{ "ssgiBlockReason", { { "type", "string" }, { "description", "Compatibility or availability blocker, independent of the stored FOV request; none means available." } } },
					{ "ssgiStatus", { { "type", "string" }, { "description", "User-facing effective SSGI FOV status and fallback explanation." } } },
					{ "screenSpaceShadowsSelected", { { "type", "boolean" }, { "description", "Saved shadow FOV request, retained while stereo processing requires full coverage." } } },
					{ "screenSpaceShadowsAvailable", { { "type", "boolean" }, { "description", "Shadow FOV control availability; the saved request remains editable during stereo processing." } } },
					{ "screenSpaceShadowsActive", { { "type", "boolean" }, { "description", "Effective shadow FOV eligibility; false while stereo processing requires ordinary full source and output coverage. Not a GPU dispatch receipt." } } },
				} },
			};
			document["outputSchema"]["$defs"]["fovStatus"] = fovStatusSchema;
			document["outputSchema"]["properties"]["fov"] = { { "$ref", "#/$defs/fovStatus" } };
			document["outputSchema"]["properties"]["status"]["properties"]["fov"] = { { "$ref", "#/$defs/fovStatus" } };
			document["description"] = document["description"].get<std::string>() +
			                          " FOV status preserves ssgiSelected as the shared-mask AO request. ssgiAvailable reports compatibility and runtime availability; ssgiActive also requires that request. "
			                          "ssgiBlockReason and ssgiStatus explain why regular SSGI is selected to preserve GI, temporal denoising, reduced resolution or stereo processing. "
			                          "OCU peripheral sampling retains precedence and its native fallback. These fields describe routing eligibility, not GPU completion; GI resource-profile changes retain the restart requirement. "
			                          "screenSpaceShadowsSelected preserves the FOV request and screenSpaceShadowsAvailable reports control availability. "
			                          "screenSpaceShadowsActive is false while shadow stereo processing is selected, preserving full source and output coverage for its blur and cross-eye samples.";
			document["inputSchema"]["properties"]["visuals"]["properties"]["waterHorizonEnabled"]["description"] =
				"In-game Water Horizon switch. Initial and reset default is off; omission preserves the current value. Requires WaterHorizon to be loaded this session (startup default on); otherwise the entire update is rejected with water_horizon_unavailable. Startup changes require saving and restarting; this switch applies immediately.";
			const json hazeSchema{ { "type", "number" }, { "minimum", 0.0 }, { "maximum", WaterHorizonRenderer::MaxHazeDegrees },
				{ "description", "Shared water horizon haze angular half-width in degrees. Zero (default) skips the haze draw. Requires waterHorizonEnabled; independent of the Visuals master switch. Requires WaterHorizon to be loaded this session; otherwise the entire update is rejected with water_horizon_unavailable." } };
			document["inputSchema"]["properties"]["visuals"]["properties"]["waterHorizonHazeDegrees"] = hazeSchema;
			document["description"] = document["description"].get<std::string>() + " WaterHorizon defaults to loaded at startup, while waterHorizonEnabled defaults to off. set_adaptive_balance_visuals also accepts waterHorizonHazeDegrees (0..5, default 0/off); status reports the configured value. If either horizon field is supplied while WaterHorizon is unloaded, the entire update is rejected before mutation with water_horizon_unavailable. Pending startup changes do not affect a currently loaded horizon.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("menu_opacity");
			const json opacityValue{ { "anyOf", { json{ { "type", "number" }, { "minimum", 0 }, { "maximum", 1 } }, json{ { "enum", { -1 } } } } } };
			const json opacitySchema{
				{ "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
				{ "properties", { { "Header", opacityValue }, { "Background", opacityValue }, { "Content", opacityValue } } }
			};
			document["inputSchema"]["properties"]["surfaceOpacity"] = opacitySchema;
			document["outputSchema"]["properties"]["surfaceOpacity"] = opacitySchema;
			document["outputSchema"]["properties"]["unsavedTheme"] = { { "type", "boolean" } };
			document["description"] = document["description"].get<std::string>() +
			                          " menu_opacity reads theme background-layer opacity. Optional surfaceOpacity partially updates Header, Background and Content (0 transparent, 1 opaque, -1 inherits). "
			                          "The Interface transparency sliders display the inverse as percentages. Header and Content are backing layers over Background; text and controls retain their opacity. "
			                          "Reads and changes run at a completed render-frame boundary; busy or timed-out requests do not apply late. Changes stay unsaved until Save Theme. Missing fields preserve their values; older themes retain their appearance.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("ui_preferences");
			const json preferenceSchema{
				{ "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
				{ "properties", { { "Menu", { { "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
												{ "properties", { { "SkipConstraintWarning", { { "type", "boolean" } } },
																	{ "SkipClearCacheConfirmation", { { "type", "boolean" } } } } } } },
									{ "Performance Overlay", { { "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
																 { "properties", { { "ShowInOverlay", { { "type", "boolean" } } } } } } } } }
			};
			document["inputSchema"]["properties"]["uiPreferences"] = preferenceSchema;
			document["outputSchema"]["properties"]["uiPreferences"] = preferenceSchema;
			for (const auto* key : { "pending", "saveError" })
				document["outputSchema"]["properties"][key] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["message"] = { { "type", "string" } };
			document["description"] = document["description"].get<std::string>() +
			                          " ui_preferences reads the independently saved UI flags. Optional uiPreferences patches only Menu.SkipConstraintWarning, "
			                          "Menu.SkipClearCacheConfirmation and Performance Overlay.ShowInOverlay booleans. "
			                          "Feature headers always show inline whole-game FPS, Frame, GPU and CPU in the existing body font while visible, without requesting profiler capture. "
			                          "VR timings work with profiling off: SteamVR supplies completed timing history; OpenComposite/Unleashed uses observed pose cycles and measured D3D11 application GPU timestamps, excluding the OpenXR compositor. SE/AE CPU/GPU require active profiling and are unavailable on the D3D12 frame-generation path. "
			                          "Hidden pages and closed menus do not poll for these counters; independent measurements retain their existing lifetime. "
			                          "Visible feature edits trigger passive timing feedback: significant improvements turn green and regressions magenta for five seconds. "
			                          "Feedback uses unique live samples, a one-second settling period and the tuning significance rule plus 2%/0.1 ms minimum changes; it is not a controlled cost measurement. "
			                          "Explicit changes coalesce until the UI session closes, "
			                          "or save immediately when it is already closed. This preference action saves no unrelated settings. Global and feature Save settings also work during startup compilation, using their normal complete scopes; runtime reload/default actions and native Skyrim reflection controls wait for initialization. Failed preference saves remain pending and report saveError/message; "
			                          "reopen and close the menu to retry. Measurements block changes. Saves require loaded configuration, pause during final startup initialization, and retain game save/load guards afterward. The global F10 overlay gate is unchanged. "
			                          "Read-only overlay visibility reflects the live value, including any temporary measurement override. A failed save can leave the requested value applied in memory; pending remains true until saved or explicitly reloaded.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("set_hide_overview_tabs");
			document["outputSchema"]["properties"]["hideOverviewTabs"] = { { "type", "boolean" } };
			document["description"] = document["description"].get<std::string>() +
			                          " set_hide_overview_tabs requires boolean enabled and changes the saved menu preference without writing settings to disk. "
			                          "A changed preference cancels queued scrolling and requires a fresh viewport observation. "
			                          "ui_status reports hideOverviewTabs; pages report inlineExplanation and effective showTab visibility after rendering. "
			                          "With this preference enabled, open_feature retains a session detail tab or opens the first available tab. "
			                          "Overview routes resolve to the first available detail unless cards are the only route to content; continuous single-page views keep their overview ID. "
			                          "Explanation-only pages show How it works directly, retaining feature tools. Explicit detail links remain authoritative.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("grass_placement");
			document["inputSchema"]["properties"]["action"]["enum"].push_back("location_sky_lighting");
			document["inputSchema"]["properties"]["skyLighting"] = {
				{ "type", "object" }, { "additionalProperties", false },
				{ "properties", { { "MinShadowElevation", { { "type", "number" }, { "minimum", 0 }, { "maximum", SkySync::MaxShadowElevation } } },
									{ "HorizonFadeHours", { { "type", "number" }, { "minimum", 0 }, { "maximum", SkySync::MaxHorizonFadeHours } } } } }
			};
			document["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "location_sky_lighting" } } } } }, { "required", { "action" } } } },
				{ "then", { { "required", { "locationKey" } } } } });
			document["description"] = document["description"].get<std::string>() +
			                          " location_sky_lighting inspects an existing saved locationKey from adaptive_balance_locations. "
			                          "Optional skyLighting replaces its complete sky override object: MinShadowElevation (0..45 degrees) and HorizonFadeHours (0..1.5 hours). "
			                          "Omitted fields inherit; an empty object resets both. Applies through the Visuals location rules without enabling Visuals or Sky Sync. "
			                          "HorizonFadeHours requires Sky Sync horizon dimming. Changes apply on the next scene update and remain unsaved until Save Settings. "
			                          "Active measurements and profile mutation guards block changes; invalid requests retain existing values.";
			document["outputSchema"]["properties"]["skyLighting"] = { { "type", "object" } };
			const json offsetSchema{ { "type", "number" }, { "minimum", -GrassPlacement::kMaximumOffset }, { "maximum", GrassPlacement::kMaximumOffset } };
			document["inputSchema"]["properties"]["grassPlacement"] = {
				{ "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
				{ "properties", { { "verticalOffset", offsetSchema },
									{ "modelOffsets", { { "type", "object" }, { "maxProperties", GrassPlacement::kMaximumModels }, { "additionalProperties", offsetSchema } } } } }
			};
			document["description"] = document["description"].get<std::string>() +
			                          " grass_placement inspects the global grass placement layer or an existing saved locationKey from adaptive_balance_locations. "
			                          "Optional grassPlacement patches verticalOffset and/or replaces modelOffsets, a map of up to 128 unique mesh-relative .nif paths to additive offsets. "
			                          "Offsets are finite game units in [-32,32], default zero; the effective sum is clamped to that range. Negative lowers the entire instance. "
			                          "Paths are case/slash normalized; absolute paths, traversal and normalized duplicates are rejected atomically. "
			                          "Location inheritance follows layered/replacement profiles, evaluated for the cell containing each native group's first packed instance root, independently of player location, time and weather. "
			                          "Unknown source cells or missing CPU instance records use the global layer; rotated/scaled source shapes remain unchanged. Changes apply at the next frame without saving or enabling Visuals; active measurements block mutation. "
			                          "available reports native hook/resource health; sourceScope is grass_group_cell. Both current and previous placement feed motion vectors, collision and native/batched rendering. "
			                          "Native bounds use a conservative 32-unit envelope while placement is active. This is uniform vertical translation, not terrain conformance.";
			document["outputSchema"]["properties"]["grassPlacement"] = { { "type", "object" } };

			document["inputSchema"]["properties"]["action"]["enum"].push_back("set_grass_culling_controls");
			document["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "set_grass_culling_controls" } } } } }, { "required", { "action" } } } },
				{ "then", { { "required", { "combinedCulling", "alphaRejection" } } } } });
			for (const auto* name : { "combinedCulling", "alphaRejection" })
				document["inputSchema"]["properties"][name] = { { "type", "boolean" } };
			document["inputSchema"]["properties"]["action"]["enum"].push_back("search_settings");
			document["inputSchema"]["properties"]["action"]["enum"].push_back("reveal_setting");
			document["inputSchema"]["properties"]["action"]["enum"].push_back("search_status");
			const json searchString = { { "type", "string" }, { "maxLength", 255 } };
			document["inputSchema"]["properties"]["query"] = searchString;
			document["inputSchema"]["properties"]["resultId"] = searchString;
			document["outputSchema"]["properties"]["results"] = {
				{ "type", "array" }, { "maxItems", 64 }, { "items", { { "type", "object" }, { "properties", { { "id", searchString }, { "title", searchString }, { "location", { { "type", "string" } } }, { "feature", searchString } } }, { "required", { "id", "title", "location", "feature" } } } }
			};
			document["outputSchema"]["properties"]["limit"] = { { "type", "integer" }, { "const", 64 } };
			document["outputSchema"]["properties"]["truncated"] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["searchStatus"] = { { "type", "object" }, { "properties", { { "id", searchString }, { "page", searchString }, { "state", searchString }, { "revealed", { { "type", "boolean" } } } } } };
			document["description"] = document["description"].get<std::string>() +
			                          " search_settings requires query (at most 255 UTF-8 bytes, no NUL) and returns up to 64 ranked settings/page results, including unvisited pages. It reads generated metadata without rendering UI. reveal_setting requires a returned resultId and an already open menu; it queues page/tab navigation without changing feature settings or executing buttons. Measurements, dialogs and navigation guards can reject it. Conditional controls may remain hidden. search_status returns queued, revealed, not_visible or cancelled for controls, and page_queued or page_open for pages. Queued is not proof of visibility. IDs are stable for the same control route, not across renamed controls. Search respects loaded and disabled features on SE/AE/VR.";
			auto& grassProperties = document["inputSchema"]["properties"]["grassOptimizations"]["properties"];
			const std::string grassOcclusionDescription = "Relative view-distance margin for perspective grass occlusion; 0.001 means 0.1%. Orthographic passes retain an absolute depth margin. Precision and viewport margins remain independent of the configurable bounds scale.";
			grassProperties["OcclusionBias"]["description"] = grassOcclusionDescription;
			document["description"] = document["description"].get<std::string>() +
			                          " set_grass_optimizations_settings interprets OcclusionBias as: " + grassOcclusionDescription;
			const GrassPolicy::Settings grassDefaults;
			const std::string grassTightnessDescription = "Scale only individual grass Hi-Z bounds; requires EnableOcclusionCulling. 1.0 retains full bounds; smaller values reject more grass but can hide exposed tips or cause popping. Independent of OcclusionBias; frustum, density and LOD bounds are unchanged.";
			grassProperties["OcclusionTightness"] = { { "type", "number" }, { "minimum", GrassPolicy::kMinOcclusionTightness }, { "maximum", GrassPolicy::kMaxOcclusionTightness },
				{ "default", grassDefaults.OcclusionTightness }, { "description", grassTightnessDescription } };
			document["description"] = document["description"].get<std::string>() +
			                          " set_grass_optimizations_settings also accepts OcclusionTightness (default 0.9) in grassOptimizations. Applies at the next grass frame without shader recompilation. " + grassTightnessDescription;
			grassProperties["RefineHiZ"] = { { "type", "boolean" }, { "default", grassDefaults.RefineHiZ },
				{ "description", "Finer hidden-grass checks; requires EnableOcclusionCulling. Extra depth reads may help obstructed views and cost performance in open areas." } };
			grassProperties["FarLODOptimization"] = { { "type", "boolean" }, { "default", grassDefaults.FarLODOptimization } };
			grassProperties["ProportionalDensityFade"] = { { "type", "boolean" }, { "default", grassDefaults.ProportionalDensityFade } };
			grassProperties["FarLODMinPixelSize"] = { { "type", "number" }, { "minimum", 0 }, { "maximum", 64 }, { "default", grassDefaults.FarLODMinPixelSize } };
			grassProperties["FarLODMinDensity"] = { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", grassDefaults.FarLODMinDensity } };
			grassProperties["FarLODMaxDensity"] = { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", grassDefaults.FarLODMaxDensity } };
			grassProperties["FarLODCoverageBias"] = { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 }, { "default", grassDefaults.FarLODCoverageBias } };
			document["description"] = document["description"].get<std::string>() +
			                          " set_grass_optimizations_settings also accepts FarLODOptimization, FarLODMinPixelSize, FarLODMinDensity, FarLODMaxDensity, FarLODCoverageBias and ProportionalDensityFade in grassOptimizations. Updates are atomic, session-only, unsaved and apply at the next grass frame on SE/AE/VR. FarLODOptimization requires Enabled, DensityReduction, EnableMeshLOD, EnableFarLOD and a compatible loaded _LOD1 mesh; absent/rejected _LOD1 and _LOD0 fallback retain ordinary density and size limits. Its density rises with projected size from FarLODMinDensity at FarLODMinPixelSize to FarLODMaxDensity at FarLODPixelSize, independently of native/overridden draw range. FarLODMinPixelSize must be below FarLODPixelSize when enabled; FarLODMinDensity must not exceed FarLODMaxDensity. FarLODCoverageBias blends toward the squared full-mesh/billboard bounding-radius ratio when the billboard is larger, reducing both density limits; this is an authored-bound area estimate, not measured atlas alpha or geometry trimming. Zero disables the coverage penalty. ProportionalDensityFade independently reduces the existing transition band to 15 percent of requested density for all thinned tiers; false retains the fixed 0.15 band. Both switches default off for A/B. Inspect returned settings, native fallback and LOD survivor counters through existing grass telemetry; request diagnostics separately from timing samples.";
			document["inputSchema"]["properties"]["presetExportFolder"] = {
				{ "type", "string" }, { "maxLength", MenuUI::AdaptiveBalancePresets::ExportFolder::MaxPathBytes },
				{ "description", "Optional existing absolute export folder for set_visuals_profile_ui. UTF-8; empty restores SKSE/CSX/Visuals under the runtime's My Games folder. Invalid input preserves the destination. Session only; selecting a folder writes no profile." }
			};
			auto& presetStatus = document["outputSchema"]["properties"]["visualsProfileUI"]["properties"];
			presetStatus["exportFolder"] = { { "type", "string" }, { "description", "Effective export folder; defaults to the runtime SKSE log directory's CSX/Visuals folder." } };
			presetStatus["usesDefaultFolder"] = { { "type", "boolean" } };
			for (const auto* field : { "includeVisuals", "includeInterface" }) {
				document["inputSchema"]["properties"][field] = { { "type", "boolean" }, { "description", "Optional transfer selection for set_visuals_profile_ui. Visuals defaults on; Interface & controls defaults off." } };
				presetStatus[field] = { { "type", "boolean" } };
			}
			document["inputSchema"]["properties"]["action"]["enum"].push_back("apply_visuals_weather");
			document["description"] = document["description"].get<std::string>() +
			                          " The Visuals Weather page offers Select all matching and Clear selection, shows the selected count, and places Edit and Apply & Save above the list. Group editing uses the selected weather as a template; Apply & Save All Matches copies its Visuals adjustments to the displayed category. Changing categories clears group selection. apply_visuals_weather applies the selected weather editor's current AdaptiveBrightness block to itself or all category matches, saving each weather atomically. Other features and native weather fields are preserved. Invalid source settings change nothing; a failed target stops the batch and reports matchedWeathers, savedWeathers and appliedWeathers counts, failedWeather and error. weatherRefreshed reports whether the final weather evaluation completed; a refresh exception fails the result without losing the save receipts. Categories use Weather Picker flags with OR matching; this copies to current loaded records and does not install a category rule. Use weather_api weathers for source keys and flags. Optional weatherSettings supplies a complete validated source block; omission uses an existing editor draft or the saved source block without populating the editor.";
			document["inputSchema"]["properties"]["weatherKey"] = { { "type", "string" }, { "minLength", 1 }, { "description", "Source weather's portable key; it must match weatherFilter." } };
			document["inputSchema"]["properties"]["weatherSettings"] = { { "type", "object" }, { "required", { "__enabled" } }, { "properties", { { "__enabled", { { "type", "boolean" } } } } }, { "description", "Optional complete Visuals weather block, with literal registered variable keys. Omit to use an existing editor draft or the saved source block." } };
			document["inputSchema"]["properties"]["weatherFilter"] = { { "type", "integer" }, { "minimum", 1 }, { "maximum", Util::WeatherFilter::All },
				{ "description", "Weather Picker bitmask: Pleasant=1, Cloudy=2, Rainy=4, Snow=8, Aurora=16, Aurora Sun=32, None=64, All=127." } };
			document["inputSchema"]["properties"]["allMatches"] = { { "type", "boolean" }, { "description", "False applies and saves only the source; true replaces Visuals for all matching loaded weathers." } };
			document["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "apply_visuals_weather" } } } } }, { "required", { "action" } } } },
				{ "then", { { "required", { "weatherKey", "weatherFilter", "allMatches" } } } } });
			for (const auto* count : { "matchedWeathers", "savedWeathers", "appliedWeathers" })
				document["outputSchema"]["properties"][count] = { { "type", "integer" }, { "minimum", 0 } };
			document["outputSchema"]["properties"]["weatherRefreshed"] = { { "type", "boolean" }, { "description", "Whether the final live weather evaluation completed." } };
			document["outputSchema"]["properties"]["failedWeather"] = { { "type", "string" }, { "description", "First target that failed to save or apply; already saved entries are retained." } };
			for (const auto* action : { "adaptive_balance_locations", "teleport_adaptive_balance_location" })
				document["inputSchema"]["properties"]["action"]["enum"].push_back(action);
			document["inputSchema"]["properties"]["locationKey"] = {
				{ "type", "string" }, { "minLength", 1 },
				{ "description", "Saved override key returned by adaptive_balance_locations; required for teleport_adaptive_balance_location." }
			};
			document["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "teleport_adaptive_balance_location" } } } } }, { "required", { "action" } } } },
				{ "then", { { "required", { "locationKey" } } } } });
			document["outputSchema"]["properties"]["locations"] = {
				{ "type", "array" }, { "items", { { "type", "object" }, { "properties", { { "key", { { "type", "string" } } }, { "name", { { "type", "string" } } }, { "cocCode", { { "type", "string" } } },
																							{ "canTeleport", { { "type", "boolean" } } }, { "disabledReason", { { "type", "string" } } } } } } }
			};
			document["outputSchema"]["properties"]["queued"] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["locationKey"] = { { "type", "string" } };
			document["outputSchema"]["properties"]["travelStatus"] = { { "type", "string" }, { "description", "Latest travel request state: queued, command dispatched, or a rejection/failure. Command dispatch does not establish completed travel." } };
			document["description"] = document["description"].get<std::string>() +
			                          " adaptive_balance_locations lists saved Visuals override keys, names, cocCode and travel availability, with travelStatus reporting the latest queued, dispatched or rejected request. teleport_adaptive_balance_location requires a nonempty locationKey and performs the same action as the doorway-arrow button immediately right of the saved coc value. It validates the ASCII cell EditorID and queues only that coc command on the SKSE main thread. queued=true means accepted, not completed travel; runtime and measurement gates are rechecked before execution. Travel is unavailable while a request is pending, without a loaded player cell, during save/load activity or recovery, main/loading menus, active performance measurements, or without the console/task queue. Copy remains clipboard-only. Settings are not saved or modified.";
			document["description"] = document["description"].get<std::string>() +
			                          " set_visuals_profile_ui accepts optional presetExportFolder to select an existing absolute export directory or an empty string to restore SKSE/CSX/Visuals. includeVisuals and includeInterface control the domains for import or installable mod-folder export. Selection is session-only and writes no files. Invalid paths preserve the prior destination. visualsProfileUI reports the visible mode, domains and export folder.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("set_sky_sync_disabled_worldspaces");
			const json worldspaceList = {
				{ "type", "array" }, { "maxItems", SkySync::MaxDisabledWorldspaces },
				{ "items", { { "type", "string" }, { "minLength", 1 }, { "maxLength", SkySync::MaxWorldspaceEditorIDLength }, { "pattern", "^[^\\u0000-\\u001f\\u007f]+$" } } }
			};
			document["inputSchema"]["properties"]["disabledWorldspaces"] = worldspaceList;
			document["outputSchema"]["properties"]["skySyncWorldspaces"] = {
				{ "type", "object" }, { "properties", { { "disabledWorldspaces", worldspaceList },
														  { "lastWorldspaceEditorID", { { "type", "string" } } },
														  { "lastWorldspaceDisabled", { { "type", "boolean" } } },
														  { "updatePending", { { "type", "boolean" } } } } }
			};
			document["description"] = document["description"].get<std::string>() +
			                          " set_sky_sync_disabled_worldspaces replaces the entire disabledWorldspaces array without saving or enabling Sky Sync. Accepts at most 128 nonempty editor IDs, each at most 256 UTF-8 bytes and without control characters; case-insensitive duplicates are removed. An empty array clears the exclusions. Invalid input leaves the list unchanged. Active performance measurements block mutation. Applies on the next enabled Sky Sync update on SE/AE/VR, restoring owned light and lens-flare adjustments and resetting caster state when exclusion changes. skySyncWorldspaces in status or the setter response reports the list, last evaluated worldspace and exclusion, and updatePending. In excluded realms, Sky Sync leaves lighting and weather lens flares to the game.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("request_dynamic_cubemap_refresh");
			document["description"] = document["description"].get<std::string>() +
			                          " request_dynamic_cubemap_refresh queues a render-thread history reset for both cubemap captures. It preserves settings and uses the existing high-priority update cadence. queued acknowledges the request, not completed GPU work or automatic lighting detection. Requires loaded Dynamic Cubemaps; processing waits for rendering and ready resources. Inspect DynamicCubemaps::DetectLighting and Publish profiler passes and screenshots for runtime evidence.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("reset_menu_layout");
			for (const auto* action : { "startup_memory_status", "startup_memory_acknowledge", "startup_memory_continue", "startup_memory_exit" })
				document["inputSchema"]["properties"]["action"]["enum"].push_back(action);
			document["inputSchema"]["properties"]["acknowledged"] = { { "type", "boolean" } };
			const json startupMemorySchema = {
				{ "type", "object" }, { "properties", { { "phase", { { "type", "string" }, { "enum", json::array({ "Unchecked", "Sufficient", "Unavailable", "AwaitingDecision", "Accepted", "Exiting" }) } } },
														  { "blocking", { { "type", "boolean" } } }, { "acknowledged", { { "type", "boolean" } } },
														  { "recommendedBytes", { { "type", "integer" } } },
														  { "commitLimitBytes", { { "type", json::array({ "integer", "null" }) } } },
														  { "memoryQueryError", { { "type", "integer" } } }, { "pagefileQueryError", { { "type", "integer" } } },
														  { "pagefileAllocatedBytes", { { "type", json::array({ "integer", "null" }) } } },
														  { "additionalMiB", { { "type", "integer" }, { "multipleOf", StartupMemoryPolicy::AdviceStepMiB } } },
														  { "totalInitialMiB", { { "type", json::array({ "integer", "null" }) }, { "multipleOf", StartupMemoryPolicy::AdviceStepMiB } } } } }
			};
			document["outputSchema"]["properties"]["startupMemory"] = startupMemorySchema;
			document["outputSchema"]["properties"]["status"]["properties"]["startupMemory"] = startupMemorySchema;
			document["description"] = document["description"].get<std::string>() +
			                          " startup_memory_status reads the one-time startup commit-capacity check without resampling Windows. Below 128 GiB, startup_memory_acknowledge requires an explicit acknowledged boolean; startup_memory_continue separately accepts only an acknowledged pending warning for this process. startup_memory_exit requests normal game-window shutdown while the warning is pending. Decisions are never saved or rearmed after startup; no runtime pressure warning is added. totalInitialMiB is the suggested combined initial paging-file allocation, or null when no advice is needed or the allocation sample is unavailable or inconsistent. Both additionalMiB and totalInitialMiB round advice up to 500 MiB steps for entry in Windows Virtual memory settings. Only the existing footer continues reporting memory after startup.";
			document["outputSchema"]["properties"]["status"]["properties"]["menuLayoutResetPending"] = {
				{ "type", "boolean" }, { "description", "Recovery is queued until the next overlay frame." }
			};
			document["description"] = document["description"].get<std::string>() +
			                          " reset_menu_layout queues render-thread recovery on SE, AE and VR: reopen the menu, restore window geometry, sidebar proportions, zoom and font sizing, and reset headset placement in VR. menuLayoutResetPending reports whether the next overlay frame has consumed it. Rendering settings and shader caches are unchanged; theme changes remain unsaved.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("configure_grass_collision");
			json collisionSettingsProperties = json::object();
			for (const auto& parameter : GrassCollision::parameters)
				collisionSettingsProperties[parameter.name] = { { "type", "number" }, { "minimum", parameter.minimum }, { "maximum", parameter.maximum } };
			for (const auto* name : { "EnableGrassCollision", "EnableAdvancedGrassCollision", "TrackRagdolls" })
				collisionSettingsProperties[name] = { { "type", "boolean" } };
			const json collisionSettingsSchema = { { "type", "object" }, { "additionalProperties", false }, { "properties", collisionSettingsProperties } };
			document["inputSchema"]["properties"]["collisionSettings"] = collisionSettingsSchema;
			document["outputSchema"]["properties"]["collisionSettings"] = collisionSettingsSchema;
			document["description"] = document["description"].get<std::string>() +
			                          " configure_grass_collision applies a partial collisionSettings object atomically on the main thread without saving. All fields use the documented finite ranges; unknown fields are rejected. Applies to SE/AE/VR. EnableGrassCollision is the master switch, EnableAdvancedGrassCollision selects Advanced (true) or default Basic (false) independently of GO. Basic restores the 512-square height/age bending field (2 MiB); Advanced uses 1024-square swept-capsule bend/compression and velocity/contact-height fields (32 MiB). Each cell retains one dominant lowest contact, with deterministic height, penetration and direction tie breaks; overlapping collider impulses are not accumulated. Recent recovering lower contacts reject disjoint higher contacts. After 2048 unpaused idle updates, stale history may yield to a new disjoint contact; visually inert half-float residuals retire earlier. Positive deformation alpha stores the capped inactivity counter, not opacity. Swept contact heights cover the XY contact-time interval and use a fixed field origin to avoid camera-motion drift. Vertex contact reach uses actual current/previous geometry independently of its authored wind weight. Only the selected backend allocates fields or runs its actor collection and update shader. Mode changes retire the outgoing deformation for one frame, then replace resources and start with zero incoming history. Both backends retain CollisionStrength; advanced response controls are inactive in Basic. TrackRagdolls controls dead actors, CollisionStrength scales final deformation, CollisionImpactStrength drives field impulses, SpringStrength/Damping control bend recovery, and CompressionRecovery controls compression decay. Active performance measurements block mutation. Use strength 0 for a vertex-consumption baseline while retaining field simulation, or disable the feature for total collision cost. Diagnostic replays perturb timings: measure GPU/CPU cost separately with grass_telemetry requestTelemetry=false after diagnostics settle. Disabled collision retires its final temporal history, then releases its fields and uses a cached vertex permutation without collision code or culling expansion. First use may compile that permutation; steady-state neutrality needs a matched timing comparison. grassCollision.requestedMode, activeMode, transitionPending, vertexDeformationActive, fieldResourceBytes and drawBindings.disabledShaderChecks identify the settled off path. R5 per-instance caching is not enabled by this port.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("grass_telemetry");
			document["inputSchema"]["properties"]["action"]["enum"].push_back("set_grass_background_preparation_enabled");
			document["description"] = document["description"].get<std::string>() +
			                          " set_grass_culling_controls requires boolean combinedCulling and alphaRejection; both default true and apply at the next grass frame without saving. combinedCulling=false splits the same shared inputs into one dispatch per bucket for A/B; alphaRejection=false disables conservative early cutout rejection. These diagnostic controls compile out of production. set_grass_optimizations_settings accepts boolean RefineHiZ (default false); it enables bounded finer hidden-grass sampling only with EnableOcclusionCulling. grass diagnostics include alphaRejected, hiZRefinementAttempts, hiZRefinementRejected and physical recordPoolBytes. set_grass_background_preparation_enabled requires boolean enabled for a session-only A/B override of default-on background grass CPU preparation in all builds. The override and diagnostics are DevBench-only. Applies at the next grass frame on SE/AE/VR; does not save or enable GO. A layout worker prepares changes observed at frame end for the next grass frame, sorting captured sources, forming compatible buckets and preparing record layouts. Draw-time synchronous recovery does not submit duplicate worker jobs. Native validation, GPU uploads and drawing stay on the render thread. Unchanged complete queues remain batched; changed or unfinished preparation rebuilds synchronously before draw admission without waiting for the worker. Native fallback remains available when batching cannot draw. Only current resident revisions can publish; stale queues are rejected and late results cannot replace current synchronous preparation. Disabling restores synchronous preparation without waiting for a worker. Unused completed snapshots retire at frame end, including frames without grass. Failures from obsolete revisions or toggle requests do not disable current preparation. Active performance measurements block mutation. status.grassOptimizations.backgroundPreparation reports requested enabled, render-thread active, updatePending, pending publication, failed (synchronous fallback), cumulative submitted/published/discarded jobs, rejectedBuckets and frames, renderMilliseconds (PrepareFrame plus end-of-frame submission CPU time; frames counts PrepareFrame calls) and workerMilliseconds (successful worker layout time). Sample counter deltas for same-build A/B; values do not measure GPU work or establish a speedup. No diagnostic GPU probes are requested.";
			json preparationProperties = json::object();
			document["description"] = document["description"].get<std::string>() +
			                          " The background preparation override also controls bounded early instance capture. A separate owned worker computes bounds and compact records from immutable snapshots after cached/generated attachment. Limits: 128 pending shapes, 128 group-slot visits and 1 MiB copied per frame, 64 snapshots and 8 MiB reserved input/output payload. Visible pending requests take priority; native rendering remains available until records finish. Current group identity and generation are revalidated before use. earlyCapture reports pending/ready CPU snapshots, reservedBytes (including cancelled running work until retirement), attachmentPending, attachmentHookInstalled, and failed. Ready does not imply GPU residency. Existing renderMilliseconds/workerMilliseconds measure bucket-layout preparation and exclude early capture, packing and native fallback costs. Early-capture failure latches synchronous visibility capture for the session; toggling does not clear it. No offscreen source is admitted solely by early capture.";
			for (const auto* name : { "enabled", "active", "updatePending", "pending", "failed" })
				preparationProperties[name] = { { "type", "boolean" } };
			preparationProperties["pending"]["description"] = "A worker result awaits publication or retirement; synchronous preparation may already be current.";
			preparationProperties["enabled"]["description"] = "Background preparation defaults to true in all builds; DevBench can override it for this session.";
			for (const auto* name : { "submitted", "published", "discarded", "rejectedBuckets", "frames" })
				preparationProperties[name] = { { "type", "integer" }, { "minimum", 0 } };
			preparationProperties["discarded"]["description"] = "Completed jobs retired without publication, including results superseded by synchronous preparation.";
			for (const auto* name : { "renderMilliseconds", "workerMilliseconds" })
				preparationProperties[name] = { { "type", "number" }, { "minimum", 0 } };
			json earlyCaptureProperties = { { "failed", { { "type", "boolean" } } } };
			for (const auto* name : { "attachmentPending", "attachmentHookInstalled" })
				earlyCaptureProperties[name] = { { "type", "boolean" } };
			for (const auto* name : { "pending", "ready", "reservedBytes" })
				earlyCaptureProperties[name] = { { "type", "integer" }, { "minimum", 0 } };
			preparationProperties["earlyCapture"] = { { "type", "object" }, { "properties", std::move(earlyCaptureProperties) } };
			document["outputSchema"]["properties"]["status"]["properties"]["grassOptimizations"]["properties"]["backgroundPreparation"] = {
				{ "type", "object" }, { "properties", std::move(preparationProperties) }
			};
			document["inputSchema"]["properties"]["requestTelemetry"] = {
				{ "type", "boolean" }, { "default", true },
				{ "description", "grass_telemetry only: false reads the previous publication without requesting another sample." }
			};
			document["description"] = std::string("grass_telemetry requests a lightweight render-thread GO resource snapshot (maximum 1 Hz) and returns the previous publication plus scene context. It also requests 30 frames of DevBench-only grassCollision input, shape coordinates, upload, shader-object readiness, native/batched VS b5/t100/t101/t102/t103 bindings and bound vertex shader input reflection, plus one nonblocking GPU collision-texture readback and up to sixty paired vertex-output samples, at most sixteen pending at once, rotating across draws over the window from exact native/indirect grass draws. Vertex replays use the active shader and bindings, replacing b5 with zero-strength constants for the baseline; stream output prevents rasterization. Each replay is capped at 96 indices and 128 instances. Completed vertex samples compare camera-relative current/previous world and clip-space displacement, motion-delta changes and available lighting normals, including nearby vertices; zero displacement with no nearby vertices is inconclusive. The texture reports pending/completed/failed/timed_out independently of the capture window; a completed readback proves GPU field contents, not visible bending. Read with requestTelemetry=false after the window to preserve the observations; null queue or update and drawBindings.observed=false mean those stages were not observed. dispatchIssued is CPU submission evidence, not completed GPU execution or visible bending. telemetry is null until grass renders; its frame and age identify stale data. ok acknowledges the request/read, not snapshot freshness. Work covers the last completed grass frame. The vertex probe adds bounded diagnostic GPU work while requested and must not be treated as a performance-neutral observation. It does not reset time/weather. ") + document["description"].get<std::string>();
			const json collisionCountSchema = { { "type", "integer" }, { "minimum", 0 } };
			const json collisionNumberSchema = { { "type", { "number", "null" } } };
			const auto collisionVectorSchema = [&](size_t a_size) {
				return json{ { "type", "array" }, { "minItems", a_size }, { "maxItems", a_size }, { "items", collisionNumberSchema } };
			};
			json collisionQueueProperties = {
				{ "frame", collisionCountSchema }, { "cameraPosition", collisionVectorSchema(3) },
				{ "shapeSamplesCameraRelative", { { "type", "array" }, { "maxItems", 8 },
													{ "items", { { "type", "object" }, { "properties", { { "currentAAndRadius", collisionVectorSchema(4) }, { "currentB", collisionVectorSchema(3) },
																										   { "previousA", collisionVectorSchema(3) }, { "previousB", collisionVectorSchema(3) } } } } },
													{ "description", "Up to eight camera-relative collider samples: swept capsules in Advanced, degenerate capsules representing spheres in Basic. currentAAndRadius.w is the radius." } } }
			};
			for (const char* field : { "actorCandidates", "actorRoots", "shapeVisits", "shapeBoundFailures", "radiusRejected",
					 "playerShapes", "otherActorShapes", "boundingBoxes", "collisionShapes" })
				collisionQueueProperties[field] = collisionCountSchema;
			json collisionDrawProperties = {
				{ "observed", { { "type", "boolean" } } },
				{ "firstFrame", { { "type", { "integer", "null" } } } },
				{ "lastFrame", { { "type", { "integer", "null" } } } }
			};
			for (const char* field : { "nativeChecks", "batchedChecks", "disabledShaderChecks", "residualCollisionShaderChecks", "missingConstantBuffer", "wrongConstantBuffer",
					 "missingTexture", "wrongTexture", "missingPreviousTexture", "wrongPreviousTexture", "missingContact", "wrongContact", "missingPreviousContact", "wrongPreviousContact", "collisionShaderChecks", "missingCollisionShaderInputs",
					 "unidentifiedVertexShaders", "shaderReflectionFailures" })
				collisionDrawProperties[field] = collisionCountSchema;
			json collisionTextureProperties = {
				{ "status", { { "type", "string" }, { "enum", json::array({ "pending", "completed", "failed", "timed_out", "disabled", "unavailable" }) } } }
			};
			for (const char* field : { "capturedFrame", "completedFrame", "hresult", "width", "height", "nonFiniteCells",
					 "nonzeroCells", "nearCameraNonzeroCells" })
				collisionTextureProperties[field] = collisionCountSchema;
			for (const char* field : { "worldSize", "maxBendRadians", "maxCompression", "maxNearCameraBendRadians", "maxNearCameraCompression" })
				collisionTextureProperties[field] = collisionNumberSchema;
			document["outputSchema"]["properties"]["grassCollision"] = {
				{ "type", "object" }, { "properties", { { "schemaVersion", { { "type", "integer" }, { "const", 5 } } },
														  { "requestGeneration", collisionCountSchema },
														  { "loaded", { { "type", "boolean" } } }, { "enabled", { { "type", "boolean" } } },
														  { "requestedFrame", { { "type", { "integer", "null" } } } },
														  { "captureWindowFrames", { { "type", "integer" }, { "minimum", 1 } } },
														  { "queue", { { "type", { "object", "null" } }, { "properties", std::move(collisionQueueProperties) },
																		 { "description", "Latest collision input in the requested window; null means not observed." } } },
														  { "update", { { "type", { "object", "null" } }, { "properties", { { "frame", collisionCountSchema }, { "uploadedBoundingBoxes", collisionCountSchema }, { "uploadedShapes", collisionCountSchema }, { "shaderObjectAvailable", { { "type", "boolean" } } }, { "dispatchIssued", { { "type", "boolean" } } }, { "timeDelta", collisionNumberSchema }, { "settings", collisionSettingsSchema }, { "collisionStrength", collisionNumberSchema }, { "previousCollisionStrength", collisionNumberSchema }, { "posOffset", collisionVectorSchema(2) }, { "arrayOrigin", collisionVectorSchema(2) }, { "validMargin", collisionVectorSchema(2) } } }, { "description", "Collision upload and CPU dispatch submission; null means not observed. It does not prove GPU completion." } } },
														  { "texture", { { "type", { "object", "null" } }, { "properties", std::move(collisionTextureProperties) },
																		   { "description", "One asynchronous full collision-field readback per request. Near-camera statistics cover a 512-unit square; null means not observed. Completion does not prove visible bending." } } },
														  { "drawBindings", { { "type", "object" }, { "properties", std::move(collisionDrawProperties) },
																				{ "description", "Bound resources and vertex bytecode inputs immediately before grass draws. Unidentified shaders and reflection failures remain separate from shaders missing collision inputs." } } } } }
			};
			json vertexSampleProperties = {
				{ "status", { { "type", "string" }, { "enum", json::array({ "pending", "failed", "timed_out", "output_count_mismatch", "invalid_outputs", "empty", "completed" }) } } },
				{ "pass", { { "type", "string" }, { "enum", json::array({ "depth", "color" }) } } },
				{ "drawKind", { { "type", "string" }, { "enum", json::array({ "native", "indirect" }) } } },
				{ "example", { { "type", "object" }, { "properties", { { "collisionOnWorld", collisionVectorSchema(3) }, { "collisionOffWorld", collisionVectorSchema(3) },
																		 { "collisionOnPreviousWorld", collisionVectorSchema(3) }, { "collisionOffPreviousWorld", collisionVectorSchema(3) },
																		 { "collisionOnClip", collisionVectorSchema(4) }, { "collisionOffClip", collisionVectorSchema(4) } } } } }
			};
			vertexSampleProperties["normalAvailable"] = { { "type", "boolean" } };
			vertexSampleProperties["nearVerticesWithAuthoredWeight"] = { { "type", { "integer", "null" } }, { "minimum", 0 } };
			vertexSampleProperties["argumentOffset"] = { { "type", { "integer", "null" } }, { "minimum", 0 } };
			for (const char* field : { "capturedFrame", "completedFrame", "shaderDescriptor", "hresult", "drawOrdinal", "sampledVertices",
					 "movedVertices", "nearCameraVertices", "nearCameraMovedVertices", "nonFiniteVertices" })
				vertexSampleProperties[field] = collisionCountSchema;
			for (const char* field : { "maxWorldDisplacement", "maxPreviousWorldDisplacement", "maxMotionDeltaChange", "maxNormalAngleRadians", "maxClipDisplacement", "minimumCameraDistance" })
				vertexSampleProperties[field] = collisionNumberSchema;
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["vertexProbe"] = {
				{ "type", "object" }, { "properties", { { "schemaVersion", { { "type", "integer" }, { "const", 2 } } }, { "requestGeneration", collisionCountSchema }, { "maximumPairs", collisionCountSchema }, { "maximumIndices", collisionCountSchema }, { "maximumInstances", collisionCountSchema }, { "skippedPipelines", collisionCountSchema }, { "samples", { { "type", "array" }, { "maxItems", GrassCollisionVertexProbe::kCaptureFrames * 2 }, { "items", { { "type", "object" }, { "properties", std::move(vertexSampleProperties) } } } } } } }, { "description", "Paired output of the active grass vertex shader with real and zero-strength collision constants. Query counts must match before comparison; no nearby vertices or empty samples cannot establish a bending failure." }
			};
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["vertexProbeError"] = {
				{ "type", { "string", "null" } }, { "description", "Explicit diagnostic exception; null means none recorded." }
			};
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["diagnosticsError"] = {
				{ "type", { "string", "null" } }, { "description", "Observation failure for this request; rendering continues and another request retries diagnostics." }
			};
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["settings"] = collisionSettingsSchema;
			for (const auto* name : { "requestedMode", "activeMode" })
				document["outputSchema"]["properties"]["grassCollision"]["properties"][name] = { { "type", "string" }, { "enum", { "disabled", "basic", "advanced" } } };
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["transitionPending"] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["texture"]["properties"]["fieldEncoding"] = { { "type", "string" }, { "enum", { "bend_compression", "current_previous_height_age" } } };
			for (const auto* name : { "maxBendRadians", "maxCompression", "maxNearCameraBendRadians", "maxNearCameraCompression" })
				document["outputSchema"]["properties"]["grassCollision"]["properties"]["texture"]["properties"][name]["type"] = { "number", "null" };
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["resourceFailed"] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["vertexDeformationActive"] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["grassCollision"]["properties"]["fieldResourceBytes"] = collisionCountSchema;
			auto& probeProperties = document["outputSchema"]["properties"]["grassCollision"]["properties"]["vertexProbe"]["properties"];
			probeProperties["coverage"] = { { "type", "string" }, { "enum", json::array({ "no_vertices", "no_near_vertices", "near_deformation_observed", "near_vertices_without_deformation" }) } };
			for (const auto* name : { "pendingPairs", "failedPairs", "captureWindowFrames", "maximumAttempts" })
				probeProperties[name] = collisionCountSchema;
			document["outputSchema"]["properties"]["grassOptimizations"] = {
				{ "type", "object" }, { "properties", { { "telemetrySchema", { { "type", "integer" }, { "const", 1 } } },
														  { "telemetry", { { "type", { "object", "null" } }, { "description", "Latest retained snapshot; frame identifies grass work, ageMilliseconds measures time since publication. Byte counts are buffer payloads, not GPU residency. Viewport dimensions are null when main-depth culling did not run." } } },
														  { "telemetryError", { { "type", { "string", "null" } }, { "description", "snapshot_failed retains the preceding snapshot after a sampling failure." } } },
														  { "telemetryScope", { { "type", "string" } } } } }
			};
			document["outputSchema"]["properties"]["grassOptimizations"]["properties"]["backgroundPreparation"] =
				document["outputSchema"]["properties"]["status"]["properties"]["grassOptimizations"]["properties"]["backgroundPreparation"];

			for (auto* grassSchema : { &document["outputSchema"]["properties"]["grassOptimizations"],
					 &document["outputSchema"]["properties"]["status"]["properties"]["grassOptimizations"] }) {
				for (const auto* name : { "combinedCulling", "alphaRejection" })
					(*grassSchema)["properties"][name] = { { "type", "boolean" } };
				for (const auto* name : { "alphaRejected", "hiZRefinementAttempts", "hiZRefinementRejected" })
					(*grassSchema)["properties"][name] = { { "type", "integer" }, { "minimum", 0 } };
				auto& telemetry = (*grassSchema)["properties"]["telemetry"]["properties"];
				telemetry["recordPoolBytes"] = { { "type", "integer" }, { "minimum", 0 } };
				for (const auto* name : { "combinedCulling", "alphaRejection", "refineHiZ" })
					telemetry[name] = { { "type", "boolean" }, { "description", "Control applied to this completed grass frame." } };
			}
			document["outputSchema"]["properties"]["scene"] = {
				{ "type", "object" }, { "description", "Main-thread context at the DevBench call, independently framed from the asynchronous grass and profiler samples. Unavailable scene values are omitted." }
			};
			document["inputSchema"]["properties"]["visuals"]["properties"]["appearance"] = BuildAdaptiveBalanceAppearanceSchema();
			document["inputSchema"]["properties"]["visuals"]["properties"]["imageSpaceTint"] = ImageSpaceTint::Schema();
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts imageSpaceTint {enabled, amount, color:[r,g,b]} for Visuals > Global > Colour. This replaces native TNAM tint at the HDR blend on SE/AE/VR without modifying image-space records. Amount 0 removes tint; disabled preserves the native weather/interior tint. Values stage without saving or enabling Visuals; status.adaptiveBalanceVisuals.global/effective.imageSpaceTint reports configured and runtime-gated controls.";
			document["inputSchema"]["properties"]["visuals"]["properties"]["bloom"] = AdaptiveBalanceBloomControls::Schema();
			document["inputSchema"]["properties"]["visuals"]["properties"]["bloomEnabled"] = {
				{ "type", "boolean" }, { "description", "Independently bypass bloom enhancement while retaining every layer and editable preset. Default true; Visuals must also be enabled." }
			};
			document["inputSchema"]["properties"]["action"]["enum"].push_back("reset_adaptive_balance_dof");
			document["inputSchema"]["properties"]["action"]["enum"].push_back("feature_settings");
			document["inputSchema"]["properties"]["action"]["enum"].push_back("set_shallow_water_strength");
			document["inputSchema"]["properties"]["shallowWaterStrength"] = { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 },
				{ "description", "Required for set_shallow_water_strength. 0 disables the shallow-water blend; 1 is full strength." } };
			document["description"] = document["description"].get<std::string>() +
			                          " set_shallow_water_strength stages UnifiedWater.ShallowWaterStrength without saving. The refraction-depth blend retains rounded shore/depth fades and excludes vertex-alpha-depth water. It does not search neighbouring depths or use shadows to control strength. Query the feature API settings action for UnifiedWater to read the value; feature_settings save persists it.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("set_terrain_shadow_fix");
			document["description"] = document["description"].get<std::string>() +
			                          " set_terrain_shadow_fix requires boolean enabled and stages Extended Materials > Shadows > Improved terrain parallax shadows. Default off preserves single-sample terrain shadows; on corrects depth scaling and uses up to four sun taps according to quality. It does not enable parallax shadows or save settings. status.terrainShadowFixEnabled reports the control.";
			document["inputSchema"]["properties"]["action"]["enum"].push_back("configure_grass_lighting");
			document["inputSchema"]["properties"]["grassLighting"] = {
				{ "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
				{ "properties", { { "EnableNewLightingModel", { { "type", "boolean" }, { "default", false } } },
									{ "PBRWrappedLightingAmount", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 } } },
									{ "SubsurfaceBalance", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 } } },
									{ "CanopyOcclusion", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 } } },
									{ "ClumpShading", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 } } } } }
			};
			document["description"] = document["description"].get<std::string>() +
			                          " configure_grass_lighting stages grassLighting controls without saving or enabling Grass Lighting/PBR grass. EnableNewLightingModel defaults false and selects thin-surface transmission, canopy/clump shading and authored PBR grass fuzz/emission. Other model controls accept finite values in [0,1]. Partial updates preserve unspecified controls; active performance measurements block changes. status.grassLighting reports configured values.";
			document["inputSchema"]["properties"]["settingsOperation"] = { { "type", "string" }, { "enum", { "save", "load", "defaults" } }, { "description", "Required with feature_settings and a feature short name. Save persists that feature page's settings and upgrades supported legacy SettingsUser formats on the first successful save, including MGO revisions; a verified legacy backup is retained. Other pending feature edits remain unsaved. Source preset identity remains provenance and does not reapply tier or DLSS/FSR defaults. Load restores its last saved session baseline; defaults applies its native defaults in memory. VR includes its embedded Reverse Z setting. Other features and global settings remain unchanged. Uses the same availability and ownership guards as the feature footer." } };
			document["inputSchema"]["properties"]["feature"]["description"] = "Feature short name or built-in page ID: Home, Settings, DevTools, Performance, Profiling or PerformanceTuning. Query ui_status for registered sections.";
			document["description"] = document["description"].get<std::string>() +
			                          " Performance links to TextureStreaming, Profiling, PerformanceTuning and PerformanceOverlay. PerformanceOverlay shows current keyboard and VR controller shortcuts beside its counters; Change keyboard shortcut opens Settings/hotkeys, and Change controller shortcuts opens Settings/vr_controls for assigning, changing or clearing bindings. The streaming tab sits between presets and timings and opens one continuous TextureStreaming view with texture detail, coverage and status. Its legacy quality/categories/status links resolve to overview. DevTools keeps its shared tabs visible in every tool: overview, renderdoc, shaders, shader_debug, testing (labeled Stutters), logging, and vr_diagnostics (VR-only). Each developer tool uses one continuous settings view; RenderDoc capture, storage and files are together. Legacy RenderDoc overview/capture/storage/files routes resolve to DevTools/renderdoc; DevTools diagnostics resolves to logging. Settings has at most nine tabs including Overview: hotkeys, vr_menu, vr_controls, desktop, startup, behaviour (Interface: behaviour and layout), themes (Theme: presets and colours), and fonts. vr_menu, vr_controls and desktop are VR-only. Legacy Settings layout and colours routes resolve to behaviour and themes. Legacy General, Advanced and moved VR interface routes resolve to their new hosts. Screenshot opens one continuous page with no tabs; its source/output/framing/sequence routes resolve to overview, including the scroll viewport. Live crop preview is an optional UI-only control; crop presets and values remain available when it is off. Visuals is the visible and unified-settings name for AdaptiveBrightness; its stable feature ID and shader identifiers are unchanged. Older Adaptive Balance and Adaptive Brightness settings are accepted. Tabs stay on one row without horizontal scrolling; feature performance/profiling routes use icons at the right of that row. Profiling stays disabled until enabled globally. Wetterness shore routes to surface; ScreenSpaceGI indirect routes to look. Feature headers use green for ready and magenta for off or attention, with a persistent explanation above their tabs. Shared feature controls, context and banners render inside the content below pinned tabs; only readiness notices remain in the feature header. Overview cards use compact title-and-description layouts and fit additional columns when space is short. Home opens its welcome content directly with no tabs or overview tiles. Shader-cache status and recovery controls appear first in DevTools/shaders; legacy Home/welcome resolves to Home/overview and Home/cache to DevTools/shaders. Header Save and Restore saved act on all CSX settings. The camera takes one screenshot through the existing settings-based screenshot service; shader-cache actions remain in DevTools. Existing feature toggles and navigation retain their actions.";

			document["inputSchema"]["properties"]["dofSection"] = { { "type", "string" }, { "enum", { "scene", "underwater" } } };
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts bloomEnabled and bloom (preset, reset, profile). Preset selection preserves edits per slot; reset restores only the selected slot. Appearance includes independent light-subtype, material and atmosphere saturation/gamma offsets, scene and ambient gamma, fog saturation and overall volumetric intensity/saturation. Gamma offsets add across profile layers with neutral 0 and bounds -1..1; saturation multiplies with neutral 1 and bounds 0..2. Volumetric intensity is 0..5 and scales haze and shafts together before lens flares. New appearance controls require lightingAdvanced and preserve object previews. reset_adaptive_balance_dof requires dofSection scene or underwater, an unlocked section and live data; it replaces both values and baseline with live values without persisting.";
			document["inputSchema"]["properties"]["visuals"]["properties"]["godrays"] = BuildAdaptiveBalanceGodraySchema();
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts godrays.exterior and godrays.interior partial profiles (ShaftIntensity 0..3, Opacity 0..2, Saturation 0..4, CustomColorContribution/Red/Green/Blue 0..1). These bases work without lightingAdvanced; profile appearance adjustments compose afterward. Disabling Visuals bypasses both bases, profile tuning and volumetricClarity. Volumetric Lighting owns only coverage and rendering quality. Status global.godrays reports saved bases and effective.godrays reports composed tuning before renderer availability gates.";
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts appearance.eyeSpecularBrightness and appearance.eyeBrightness in [0,5] (default 1). They scale eye highlights/reflections and overall eye lighting respectively, require Global lightingAdvanced, and remain neutral while Visuals is disabled.";
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts appearance.auroraIntensity in [0,5], appearance.auroraCurve in [0.1,4], and appearance.auroraSaturation in [0,2] (all default 1; saturation 0 is monochrome). They grade sky objects under the active aurora root, including replacement models, without changing alpha or other effects. Requires Global lightingAdvanced; neutral while Visuals is disabled and in object previews.";
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts appearance.moonCurve in [0.1,4] (default 1) and appearance.moonEdgeTrim in [0,5] percent per texture edge (default 0). Curve preserves alpha; trim clears border RGBA, with 0.75 matching upstream cleanup. Applies only to native moon textures in SE/AE/VR and scene reflections. Requires Global lightingAdvanced; neutral while Visuals is disabled and in previews. Moonlight on surfaces is independent. Reverse-Z moon-mask depth ordering is always corrected when Reverse Z is active, regardless of Visuals.";
			document["inputSchema"]["properties"]["depthOfField"] = MenuDepthOfFieldSettingsPolicy::Schema();
			const auto dofValues = document["inputSchema"]["properties"]["depthOfField"]["properties"]["sceneDof"]["properties"]["values"];
			const json liveDof = { { "oneOf", json::array({ dofValues, { { "type", "null" } } }) } };
			const json dofStatus = { { "type", "object" }, { "properties", { { "settings", MenuDepthOfFieldSettingsPolicy::Schema() },
																			   { "overridesActive", { { "type", "boolean" } } }, { "correctionActive", { { "type", "boolean" } } },
																			   { "sceneDataAvailable", { { "type", "boolean" } } }, { "underwaterDataAvailable", { { "type", "boolean" } } },
																			   { "scene", liveDof }, { "underwater", liveDof } } } };
			document["outputSchema"]["properties"]["depthOfField"] = dofStatus;
			document["outputSchema"]["properties"]["status"]["properties"]["adaptiveBalanceDepthOfField"] = dofStatus;
			json visualsStatus = {
				{ "type", "object" },
				{ "properties", { { "global", { { "type", "object" }, { "properties", json::object() } } },
									{ "effective", { { "type", "object" }, { "properties", json::object() } } } } }
			};
			for (const auto* layer : { "global", "effective" })
				visualsStatus["properties"][layer]["properties"]["imageSpaceTint"] = document["inputSchema"]["properties"]["visuals"]["properties"]["imageSpaceTint"];
			const json claritySchema = {
				{ "type", "number" }, { "minimum", AdaptiveBalanceGodray::kClarityMin }, { "maximum", AdaptiveBalanceGodray::kClarityMax },
				{ "default", AdaptiveBalanceGodray::kClarityDefault },
				{ "description", "Global Atmospheric Clarity: 0 retains broad volumetric haze, 1 removes the estimated haze independently of godray intensity, opacity, saturation and tint. Depth-aware symmetric sampling rejects foreground silhouettes and smooth ramps as shafts. Local contrast separation; broad uniform beams can also fade. Vanilla distance fog, scene textures and lens flare are unchanged. Missing or invalid scene depth preserves the original lighting. Independent of lightingAdvanced; Visuals off makes the effective value 0. Does not enable volumetric lighting. Omission preserves the saved value." }
			};
			document["inputSchema"]["properties"]["visuals"]["properties"]["volumetricClarity"] = claritySchema;
			for (const auto* layer : { "global", "effective" })
				visualsStatus["properties"][layer]["properties"]["volumetricClarity"] = claritySchema;
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts volumetricClarity in [0,1] (Atmospheric Clarity, default 0) to reduce broad haze independently of shaft tuning. All godray intensity, opacity and tint controls leave the haze contribution unchanged. Depth-aware local contrast separation protects foreground silhouettes; broad uniform beams can still fade. Missing depth preserves original lighting. Atmospheric Clarity works without lightingAdvanced.";
			const json moonReflectionSchema = {
				{ "type", "number" }, { "minimum", AdaptiveBrightness::kMoonReflectionStrengthMin }, { "maximum", AdaptiveBrightness::kMoonReflectionStrengthMax },
				{ "default", AdaptiveBrightness::kMoonReflectionStrengthDefault },
				{ "description", "Global direct moonlit specular strength for materials, wet surfaces and water. Zero removes these highlights, one preserves them, two doubles them. Blends through the active climate's dusk and dawn; neutral indoors and while Visuals is inactive. Material previews retain their lighting. Independent of lightingAdvanced, diffuse light, environment reflections and moon appearance." }
			};
			document["inputSchema"]["properties"]["visuals"]["properties"]["moonReflectionStrength"] = moonReflectionSchema;
			for (const auto* layer : { "global", "effective" })
				visualsStatus["properties"][layer]["properties"]["moonReflectionStrength"] = moonReflectionSchema;
			document["description"] = document["description"].get<std::string>() +
			                          " set_adaptive_balance_visuals accepts moonReflectionStrength in [0,2] (default 1), stages it without saving or enabling Visuals, and rejects invalid values before mutation. The global slider scales direct nighttime specular highlights on materials, wet surfaces and water using the active climate's dusk and dawn; diffuse lighting and environment reflections are independent. status.adaptiveBalanceVisuals reports configured and effective strengths.";
			visualsStatus["properties"]["configured"]["type"] = "object";
			visualsStatus["properties"]["configured"]["properties"]["waterHorizonHazeDegrees"] = hazeSchema;
			visualsStatus["properties"]["configured"]["properties"]["waterHorizonEnabled"] = { { "type", "boolean" } };
			document["outputSchema"]["properties"]["adaptiveBalanceVisuals"] = visualsStatus;
			document["outputSchema"]["properties"]["status"]["properties"]["adaptiveBalanceVisuals"] = visualsStatus;
			document["description"] = document["description"].get<std::string>() +
			                          " Advanced depth-culling validation accepts odd-width native downsample targets and fractional dynamic viewports. Coherent camera poses skip speculative discovery before its submission/depth revalidation; coherentEarlyExits counts them without changing submissionReasons. Independent native-positive visibility grace validates its own registration and scene/resource domain even for a coherent pose. recoveryChecks counts Advanced recovery entries, submissionValidationCalls counts entries past the coherence exit, and depthEvidenceValidationCalls counts actual consumer depth rechecks. maximumPromotedPerReadback is the observed high-water mark, not a clamped budget. Each recovery samples telemetry enablement once at entry; admitted samples finish before reset. Counters reset together through reset_depth_culling_telemetry; a zero maximum without recoveryAttempts is not evidence of the cap being exercised. Status fields are independently sampled atomics. Missing depth, invalid view or unsupported layout evidence preserves native visibility results. All speculative recovery, including projection changes, scene changes and camera cuts, uses the same ranked 64-object budget. Native-positive visibility grace retains exact unchanged bounds for up to eight consecutive matching readbacks. Only unmodified GPU-positive results renew grace; CPU promotions cannot renew it. Absent, expired or changed bounds and registration/domain changes retire history. Cache storage is preallocated for at most 4096 bounds; no GPU pass, wait or resource is added. visibilityHistoryRetained and lastVisibilityHistoryRetained report grace separately from speculative promotions. visibilityHistoryEntries reports current occupancy and visibilityHistoryCapacityMisses reports admission failures. The profiler timer VR::DepthCullingHistory measures its CPU work. transitionPromoted counts bounded promotions for those discontinuities. The profiler timer VR::DepthCullingProducerValidation measures post-downscale producer validation separately from native downscaling and GPU culling.";
			const json cullingValidationSchema = {
				{ "type", "object" },
				{ "properties", {
									{ "recoveryChecks", { { "type", "integer" }, { "minimum", 0 }, { "description", "Completed Advanced recovery entries, including invalid policy or pose exits; cumulative since telemetry reset." } } },
									{ "coherentEarlyExits", { { "type", "integer" }, { "minimum", 0 }, { "description", "Entries skipping speculative discovery at the coherence check; independent native-positive visibility grace may still apply." } } },
									{ "submissionValidationCalls", { { "type", "integer" }, { "minimum", 0 }, { "description", "Entries reaching submission matching after the coherence check; later guards can stop depth validation." } } },
									{ "depthEvidenceValidationCalls", { { "type", "integer" }, { "minimum", 0 }, { "description", "Consumer CaptureDepthEvidence calls; excludes producer-side captures." } } },
									{ "maximumPromotedPerReadback", { { "type", "integer" }, { "minimum", 0 }, { "description", "Maximum speculative promotions in one readback since reset; native-positive grace is reported separately. No schema cap hides budget violations." } } },
									{ "visibilityHistoryAvailable", { { "type", "boolean" }, { "description", "Fixed-capacity native visibility history was allocated successfully." } } },
									{ "visibilityHistoryEntries", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 4096 }, { "description", "Recent native-positive bounds still present in this registration; no index-based reuse." } } },
									{ "visibilityHistoryRetained", { { "type", "integer" }, { "minimum", 0 }, { "description", "Native-negative results retained by recent GPU-positive visibility, cumulative since telemetry reset." } } },
									{ "visibilityHistoryCapacityMisses", { { "type", "integer" }, { "minimum", 0 }, { "description", "Failed admissions into the preallocated native history; normally zero within supported batch sizes." } } },
									{ "lastVisibilityHistoryRetained", { { "type", "integer" }, { "minimum", 0 }, { "description", "Retentions in the most recent sampled native readback, separate from the 64 speculative slots." } } },
								} }
			};
			document["outputSchema"]["properties"]["status"]["properties"]["depthCullingTemporal"] = cullingValidationSchema;
			const std::string mutationHelp = "Rendering-setting mutations follow feature menu locks for save/load, measurements and scene ownership; they preserve the settings baseline and invalidate stale performance comparisons. Read-only inspection remains available.";
			document["description"] = document["description"].get<std::string>() + " " + mutationHelp;
			document["inputSchema"]["properties"]["action"]["description"] = mutationHelp;
			return document.dump();
		}();
		devBench->RegisterTool("communityshaders.menu", descriptor.c_str(), &ToolHandler, nullptr);
		g_registered.store(true, std::memory_order_release);
		logger::info("MenuDevBenchBridge: registered communityshaders.menu with devbench build {}", devBench->GetBuildNumber());
	}

	bool
	IsBuilt()
	{
		return true;
	}
	bool IsRegistered() { return g_registered.load(std::memory_order_acquire); }
}

#else

namespace MenuDevBenchBridge
{
	void Install() {}
	bool IsBuilt() { return false; }
	bool IsRegistered() { return false; }
}

#endif
