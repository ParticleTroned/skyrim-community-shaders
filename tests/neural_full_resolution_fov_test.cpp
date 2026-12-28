struct float2
{
	float x = 0.0f, y = 0.0f;
};
using uint = unsigned;

#include "Features/Upscaling/FoveatedMaskCalibration.h"
#include "Features/Upscaling/Foveation/RegionCache.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"

#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>

namespace globals::game
{
	bool isVR = true;
}
bool NeuralRendering::Runtime::IsInstalled() noexcept { return true; }
const NeuralRendering::DriverSupport& NeuralRendering::Runtime::GetDriverSupport() noexcept
{
	static const DriverSupport support{ kMinimumNvidiaDriverRelease };
	return support;
}
namespace globals
{
	struct State
	{
		bool pendingPostLoadRuntimeReset = false;
	} storage;
	State* state = &storage;
}
struct FoveatedHeadsetSnapshot;
std::optional<FoveatedHeadsetSnapshot> GetFoveatedHeadsetGeometry(bool includeVisibleBounds = true);
bool loadingMenu = false, mainMenu = false, menuPresentation = false, loadingProtection = false;
bool IsLoadingMenuContextActive() { return loadingMenu; }
bool IsMainMenuContextActive() { return mainMenu; }
bool IsVRMenuPresentationContextActive() { return menuPresentation; }

namespace globals::features
{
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
		kDLSS,
		kFSR
	};
	struct Settings
	{
		bool foveatedVendorDispatch = true;
		FoveatedMaskCalibration::Reference foveatedCalibrationReference;
		FoveatedMaskCalibration::SetupConfirmation foveatedMaskSetup;
		float foveatedAutomaticMaskScaling = 100;
		bool operator==(const Settings&) const = default;
		bool neuralRenderingEnabled = true, neuralRenderingFovOnly = true;
		bool neuralRenderingRenderscaleFov = false;
		bool foveatedPeripheryMaskVisualization = false, periphery_taa_enable = false;
		uint neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::FullResolution);
		uint neuralRenderingInsertionPoint = static_cast<uint>(NeuralRendering::InsertionPoint::FinalLdrPreUi);
		float foveatedCenterArea = 0.50f, periphery_taa_center_area = 0.35f, periphery_taa_outer_scale = 0.8f;
		float foveatedCenterHorizontalScale = 1.1f;
		float foveatedOuterBlendFeather = FoveatedCommon::kCenterFeather;
		bool foveatedDisableOuterFeather = true;
		float foveatedLeftEyeMaskOffsetX = 0.0f, foveatedLeftEyeMaskOffsetY = 0.0f;
		float foveatedRightEyeMaskOffsetX = 0.0f, foveatedRightEyeMaskOffsetY = 0.0f;
		float periphery_taa_center_blend_feather = 0.03f;
		float neuralRenderingBlendFeather = 0.10f;
	} settings;
	static bool IsNeuralRenderingEnabled(const Settings&) noexcept;
#include "neural_full_resolution_fov_types.h"
	bool available = true, loaded = true;
	struct
	{
		bool knownMenuContextActive = false, menuContextActive = false, loadingMenuActive = false;
	} runtimeResolutionPlan;
	FoveatedMaskCalibration::CoverageCheck GetFoveatedBinocularCoverage(const Settings&) const;
	bool ConfirmFoveatedMaskSetup(Settings&, std::string&) const;
	bool ValidateFoveatedMaskSetupContext(const Settings&, std::string&) const;
	bool PrepareFoveatedMaskCalibration(Settings&, FoveatedMaskCalibration::CaptureMode, float, std::string&) const;
	std::array<float2, 2> fovOffsets{ float2{ -0.03f, 0.02f }, float2{ 0.04f, -0.01f } };
	bool IsNeuralRenderingRequested() const { return settings.neuralRenderingEnabled; }
	auto GetNeuralRenderingMode() const { return NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode); }
	auto GetNeuralRenderingInsertionPoint() const { return NeuralRendering::ResolveInsertionPoint(GetNeuralRenderingMode(), settings.neuralRenderingInsertionPoint); }
	std::optional<NeuralRendering::InsertionPoint> latchedInsertionPoint;
	auto GetLatchedNeuralRenderingInsertionPoint() const { return latchedInsertionPoint.value_or(GetNeuralRenderingInsertionPoint()); }
	bool CanDiscardFoveatedPresentationExterior();
	UpscaleMethod method = UpscaleMethod::kDLSS;
	UpscaleMethod GetRuntimeUpscaleMethod() const { return method; }
	UpscaleMethod GetUpscaleMethod() const { return method; }
	bool IsActiveUpscalingFoveatedProfileAvailable(UpscaleMethod) const { return available; }
	bool IsPeripheryTAAEnabled(UpscaleMethod) const { return available && settings.periphery_taa_enable; }
	auto GetResolvedFoveatedMaskCenterOffsets(bool) const { return fovOffsets; }
	ActiveUpscalingFoveatedProfile GetActiveUpscalingFoveatedProfile() const;
	bool BuildFoveatedDispatchRects(uint32_t, uint32_t, uint32_t, uint32_t, bool,
		float, float, float, UpscaleMethod, bool, const ActiveUpscalingFoveatedProfile* = nullptr);
};

float ClampFoveatedCenterScale(float value) { return FoveatedCommon::ClampCenterScale(value); }
float ClampFoveatedCenterHorizontalScale(float value) { return FoveatedCommon::ClampCenterHorizontalScale(value); }
float ClampFoveatedMaskOffsetAdjustment(float value) { return std::clamp(value, FoveatedCommon::kMaskOffsetMin, FoveatedCommon::kMaskOffsetMax); }
bool SupportsFoveatedVendorDispatch(Upscaling::UpscaleMethod method) { return method != Upscaling::UpscaleMethod::kNONE; }
bool IsVRLoadingSubmitProtectionContextActive(const Upscaling&, const globals::State*) { return loadingProtection; }

#include "neural_full_resolution_fov_under_test.h"
std::optional<FoveatedHeadsetSnapshot> liveHeadset;
std::optional<FoveatedHeadsetSnapshot> GetFoveatedHeadsetGeometry(bool) { return liveHeadset; }

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

bool Equal(const FoveatedRegionPlan::Rect& left, const FoveatedRegionPlan::Rect& right)
{
	return left.minX == right.minX && left.minY == right.minY && left.maxX == right.maxX && left.maxY == right.maxY;
}

void CheckSharedPlan(Upscaling& upscaling)
{
	const auto profile = upscaling.GetActiveUpscalingFoveatedProfile();
	Require(profile.available, "Shared profile must be active");
	Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
				0.26f, 0.10f, 1.7f, upscaling.GetRuntimeUpscaleMethod(), true, &profile),
		"Shared mask planning failed");
	const auto& cache = upscaling.foveatedRectCache;
	Require(cache.Plan().IsValid(), "Both eye plans must be valid");
	Require(cache.CenterScale() == profile.sharedVisibleScale && cache.Feather() == profile.sharedVisibleFeather &&
				cache.HorizontalScale() == profile.centerHorizontalScale,
		"NR must borrow exact shared geometry and feather");
	Require(cache.OuterScale() == 0.0f, "Shared outer boundary must become the NR center mask");
	for (uint32_t eye = 0; eye < 2; ++eye) {
		const auto offset = profile.centerOffsets[eye];
		Require(cache.Plan().eyes[eye].centerOffset.x == offset.x && cache.Plan().eyes[eye].centerOffset.y == offset.y,
			"Active profile eye offsets must remain pinned");
		const auto bounds = FoveatedCommon::BuildCenteredDispatchBounds(0, 1511, 1217,
			profile.sharedVisibleScale, offset.x, offset.y, profile.sharedVisibleFeather, profile.centerHorizontalScale);
		Require(Equal(cache.Plan().eyes[eye].output,
					{ uint(bounds.minX), uint(bounds.minY), uint(bounds.maxX), uint(bounds.maxY) }),
			"Visible NR support must equal shared FOV support for each eye");
		Require(cache.Rect(eye).outputOffsetX == cache.Plan().eyes[eye].output.minX &&
					cache.Rect(eye).inputWidth == cache.Plan().eyes[eye].input.Width(),
			"Guide crop must use the common region plan");
	}
}

void CheckHeadsetSetupTransaction()
{
	using namespace FoveatedMaskCalibration;
	const Polygon rectangle{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
	liveHeadset = FoveatedHeadsetSnapshot{ .leftToRight = { 1, 0, -.19, 0, 1, 0, 0, 0, 1 }, .innerLimits = { 1, 0 }, .outlines = { rectangle, rectangle } };
	Upscaling upscaling;
	auto candidate = upscaling.settings;
	candidate.periphery_taa_enable = false;
	candidate.foveatedLeftEyeMaskOffsetX = .2f;
	candidate.foveatedRightEyeMaskOffsetY = -.2f;
	std::string error;
	Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Headset, 100, error), "Automatic headset setup must accept prior manual geometry in FOV only");
	Require(!candidate.periphery_taa_enable && candidate.foveatedCenterArea == 1 && UsesHeadsetOutline(candidate.foveatedCalibrationReference),
		"Headset setup must select a conservative FOV-only baseline and save both outlines");
	const auto baseline = candidate;
	for (const float invalidPercent : { 24.0f, 100.01f, 115.0f, 130.0f, std::numeric_limits<float>::quiet_NaN() }) {
		auto rejected = baseline;
		Require(!upscaling.PrepareFoveatedMaskCalibration(rejected, CaptureMode::Reuse, invalidPercent, error) &&
					rejected == baseline && !error.empty(),
			"Unsupported coverage requests must report failure and preserve the current calibration");
	}
	Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Reuse, 50, error), "Outer coverage must reuse the saved headset setup");
	Require(candidate.foveatedCenterArea < 1 && candidate.foveatedAutomaticMaskScaling == 50 && candidate.foveatedCalibrationReference == baseline.foveatedCalibrationReference,
		"Outer scaling must reduce coverage, update sliders and preserve the full headset reference");
	const auto applied = CaptureFoveatedMaskReference(candidate, liveHeadset->leftToRight, liveHeadset->innerLimits);
	auto fitting = candidate.foveatedCalibrationReference;
	fitting.feather = GetNormalFoveatedBlendFeather(candidate, false);
	Require(!CheckCoverage(fitting, 50, applied.outer, applied.centerScale, applied.fullImage, false).hasGap,
		"Applied slider values must retain verified full-strength headset coverage");
	const auto scaled = candidate;
	for (bool hardEdge : { false, true }) {
		for (float percent : { 50.0f, 65.0f, 80.0f, 90.0f, 95.0f }) {
			auto manual = baseline;
			manual.foveatedDisableOuterFeather = hardEdge;
			Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Reuse, percent, error),
				"Outer Coverage must establish the selected fit before manual fine-tuning");
			Require(manual.foveatedDisableOuterFeather && GetNormalFoveatedBlendFeather(manual, false) == 0.0f,
				"Automatic fitting must enforce a hard outer boundary even for a stale feathered flag");
			const auto automaticFit = manual;
			Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Manual, 100, error) && manual == automaticFit,
				"Calibration after automatic outer scaling must retain the headset reference and fit when no manual controls changed");
			manual.foveatedLeftEyeMaskOffsetY += 0.01f;
			auto outer = CaptureFoveatedMaskReference(manual, liveHeadset->leftToRight, liveHeadset->innerLimits);
			outer.feather = GetNormalFoveatedBlendFeather(manual, false);
			Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Manual, 100, error) &&
						manual.foveatedAutomaticMaskScaling == percent && manual.foveatedCalibrationReference.coveragePercent == percent &&
						!UsesHeadsetOutline(manual.foveatedCalibrationReference),
				"Calibrate Masks must retain the selected Outer Coverage percentage");
			const auto fitted = CaptureFoveatedMaskReference(manual, liveHeadset->leftToRight, liveHeadset->innerLimits);
			Require(!CheckCoverage(outer, 100, fitted.outer, fitted.centerScale, fitted.fullImage, false).hasGap,
				"Manual recalibration must preserve the current outer contour without scaling it a second time");
			const auto calibrated = manual;
			Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Reuse, percent, error) && manual == calibrated,
				"Reapplying the retained percentage must reproduce the calibrated fit");
			for (unsigned repeat = 0; repeat < 3; ++repeat)
				Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Manual, percent, error) && manual == calibrated,
					"Calibrating an unchanged fit must not progressively expand or reposition the masks");
			const float otherPercent = percent == 50.0f ? 55.0f : percent - 5;
			Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Reuse, otherPercent, error) &&
						upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Reuse, percent, error) &&
						manual.foveatedAutomaticMaskScaling == percent && manual.foveatedCalibrationReference == calibrated.foveatedCalibrationReference &&
						CaptureFoveatedMaskReference(manual, liveHeadset->leftToRight, liveHeadset->innerLimits) == fitted,
				"Outer Coverage must scale from and return to the same calibrated outer geometry and percentage");
			Require(upscaling.PrepareFoveatedMaskCalibration(manual, CaptureMode::Headset, percent, error) &&
						manual.foveatedAutomaticMaskScaling == 100 && manual.foveatedCalibrationReference == baseline.foveatedCalibrationReference &&
						CaptureFoveatedMaskReference(manual, liveHeadset->leftToRight, liveHeadset->innerLimits) == CaptureFoveatedMaskReference(baseline, liveHeadset->leftToRight, liveHeadset->innerLimits),
				"Automatic Headset Setup must deliberately restore the headset baseline at 100 percent");
		}
	}
	Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Reuse, 100, error) && candidate == baseline,
		"Returning to 100 percent must restore every fitted baseline control exactly");
	for (bool hardEdge : { false, true }) {
		candidate = scaled;
		candidate.periphery_taa_enable = true;
		candidate.foveatedDisableOuterFeather = hardEdge;
		const auto locked = candidate;
		Require(!upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Reuse, 65, error) && candidate == locked,
			"Outer coverage must remain locked in TAA mode even with a stale feathered flag");
	}
	candidate = scaled;
	liveHeadset->outlines[0][0].y = .01;
	Require(!upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Reuse, 70, error) && candidate == scaled,
		"Changed headset outline must invalidate reuse even when projection and nasal extent are unchanged");
	Require(!upscaling.ConfirmFoveatedMaskSetup(candidate, error) && candidate == scaled && !error.empty(),
		"Valid headset optics with stale calibration must require recalibration instead of manual fallback");
	Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Headset, 100, error) &&
				candidate.foveatedCalibrationReference.headsetOutlines == liveHeadset->outlines && error.empty(),
		"Fresh headset setup must replace a stale saved outline");
	Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Reuse, 70, error),
		"Outer Coverage must work after replacing a stale saved reference");
	liveHeadset->outlines[0][0].y = 0;
	candidate = scaled;
	for (unsigned condition = 0; condition < 10; ++condition) {
		globals::game::isVR = condition != 0;
		upscaling.loaded = condition != 1;
		loadingMenu = condition == 2;
		globals::storage.pendingPostLoadRuntimeReset = condition == 3;
		upscaling.method = condition == 4 ? Upscaling::UpscaleMethod::kNONE : Upscaling::UpscaleMethod::kDLSS;
		mainMenu = condition == 5;
		candidate.foveatedVendorDispatch = condition != 6;
		loadingProtection = condition == 7;
		globals::state = condition == 8 ? nullptr : &globals::storage;
		if (condition == 9)
			liveHeadset.reset();
		const auto rejected = candidate;
		Require(!upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Headset, 100, error) && candidate == rejected && !error.empty(),
			"Unavailable runtime, loading or missing optics must leave all mask settings untouched");
		if (condition != 9)
			Require(!upscaling.ConfirmFoveatedMaskSetup(candidate, error) && candidate == rejected,
				"Manual confirmation must retain the calibration runtime and loaded-scene guards");
		if (condition == 9)
			Require(error.find("valid viewing angles for both eyes") != std::string::npos &&
						error.find("manually in FOV only") != std::string::npos && error.find("X/Y sliders") != std::string::npos &&
						error.find("Mask setup finished, then Save settings") != std::string::npos,
				"Missing headset data must explain the failure and direct users to manual FOV setup");
	}
	globals::game::isVR = upscaling.loaded = true;
	globals::state = &globals::storage;
	loadingMenu = mainMenu = menuPresentation = loadingProtection = globals::storage.pendingPostLoadRuntimeReset = false;
	auto expected = scaled;
	expected.foveatedMaskSetup = CaptureSetupConfirmation(expected);
	Require(upscaling.ConfirmFoveatedMaskSetup(candidate, error) && candidate == expected && error.empty() &&
				!upscaling.GetFoveatedBinocularCoverage(candidate).available,
		"Missing headset optics must allow explicit acceptance without changing the fit or inventing a coverage result");
	liveHeadset = FoveatedHeadsetSnapshot{ .leftToRight = { 1, 0, -.19, 0, 1, 0, 0, 0, 1 }, .innerLimits = { 1, 0 }, .outlines = { rectangle, rectangle } };
	menuPresentation = true;
	for (unsigned staleFlag = 0; staleFlag < 4; ++staleFlag) {
		upscaling.runtimeResolutionPlan = { staleFlag == 0, staleFlag == 1, staleFlag == 2 };
		candidate = scaled;
		Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Headset, 100, error) && candidate == baseline && error.empty(),
			"An in-game menu or stale plan must not block headset setup in a loaded scene");
		Require(upscaling.PrepareFoveatedMaskCalibration(candidate, CaptureMode::Reuse, 50, error) && candidate == scaled,
			"An in-game menu or stale plan must not block Outer Coverage");
		Require(upscaling.ConfirmFoveatedMaskSetup(candidate, error) && HasFovOnlySetup(candidate),
			"An in-game menu or stale plan must not block confirmation after live setup");
	}
}

void CheckRegionCacheInputs()
{
	FoveatedRegionCache cache;
	std::array<float2, 2> offsets{};
	auto resolve = [&](uint32_t width, bool stereo, float feather = 0.05f) {
		return cache.Resolve(width, 811, 1511, 1217, stereo, 0.6f, feather, 1.0f, 0.0f, offsets);
	};
	Require(!cache.MatchesExtent(0, 0, 0, 0), "Empty cache must never match");
	Require(resolve(1007, true) && cache.Rect(1).inputWidth, "Valid stereo input must populate both eyes");
	offsets[1].x = std::numeric_limits<float>::quiet_NaN();
	Require(!resolve(1007, true) && !cache.Plan().IsValid() && !cache.Rect(0).inputWidth,
		"Invalid second eye must invalidate both cached regions");
	Require(resolve(1007, false) && !cache.Rect(1).inputWidth, "Mono needs only the first eye");
	offsets[1].x = FoveatedCommon::kMaskOffsetMax;
	Require(resolve(1007, true), "Calibration boundary must be usable");
	offsets[1].x += 0.0000005f;
	Require(!resolve(1007, true), "Close out-of-range offsets must not reuse a plan");
	offsets = {};
	Require(!resolve(0, true) && !resolve(16385, true), "Invalid texture extent accepted");
	Require(!resolve(1007, true, std::numeric_limits<float>::max()), "Unbounded feather accepted");
	Require(resolve(1007, true) && cache.Plan().IsValid(), "Valid input must recover after rejection");
}

void CheckLegacyTaaDispatch()
{
	using namespace FoveatedMaskCalibration;
	globals::game::isVR = true;
	for (const auto method : { Upscaling::UpscaleMethod::kDLSS, Upscaling::UpscaleMethod::kFSR })
		for (const float fov : { 0.8f, 1.0f })
			for (const float center : { 0.25f, 0.3f, 0.65f })
				for (const float feather : { 0.0f, 0.03f, 0.1f }) {
					Upscaling upscaling;
					upscaling.method = method;
					auto& settings = upscaling.settings;
					settings.neuralRenderingEnabled = false;
					settings.periphery_taa_enable = true;
					settings.foveatedCenterArea = fov;
					settings.periphery_taa_center_area = center;
					settings.periphery_taa_outer_scale = 0.9f;
					settings.periphery_taa_center_blend_feather = feather;
					settings.foveatedDisableOuterFeather = false;
					settings.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(settings, false);
					InheritFovOnlyBoundary(settings);
					const auto profile = upscaling.GetActiveUpscalingFoveatedProfile();
					Require(profile.vendorCenterScale == center && profile.sharedVisibleScale == 0.9f &&
								profile.sharedVisibleFeather == 0.0f,
						"Legacy vendor and shared-effect masks must retain their independent sizes with a hard outer boundary");
					Require(GetNormalFoveatedBlendFeather(settings, true) == feather,
						"Legacy centre feather, including zero, must retain its prior support");
					Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true, profile.vendorCenterScale,
								GetNormalFoveatedBlendFeather(settings, true), profile.centerHorizontalScale, method, true),
						"Legacy vendor dispatch planning failed");
					for (uint eye = 0; eye < 2; ++eye) {
						const auto offset = upscaling.fovOffsets[eye];
						const auto expected = FoveatedCommon::BuildCenteredDispatchBounds(0, 1511, 1217,
							center, offset.x, offset.y, feather, settings.foveatedCenterHorizontalScale);
						Require(Equal(upscaling.foveatedRectCache.Plan().eyes[eye].output,
									{ uint(expected.minX), uint(expected.minY), uint(expected.maxX), uint(expected.maxY) }),
							"Legacy DLSS/FSR crop must use the small inner region, not the larger dormant FOV-only mask");
					}
				}
}

void CheckLegacyTaaBinocularCoverage()
{
	using namespace FoveatedMaskCalibration;
	const Polygon rectangle{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
	liveHeadset = FoveatedHeadsetSnapshot{ .leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, .innerLimits = { .8f, .2f }, .outlines = { rectangle, rectangle } };
	Upscaling upscaling;
	auto candidate = upscaling.settings;
	candidate.neuralRenderingEnabled = false;
	candidate.periphery_taa_enable = true;
	candidate.foveatedCenterArea = .8f;
	candidate.periphery_taa_center_area = .3f;
	candidate.periphery_taa_outer_scale = .5f;
	candidate.foveatedCenterHorizontalScale = 1.2f;
	candidate.foveatedLeftEyeMaskOffsetX = .03f;
	candidate.foveatedRightEyeMaskOffsetX = -.03f;
	candidate.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(candidate, false);
	Require(HasLegacyTaaProfile(candidate), "The legacy diagnostic fixture must have valid independent geometry");
	const auto current = CaptureFoveatedMaskReference(candidate, liveHeadset->leftToRight, liveHeadset->innerLimits, true);
	Require(current.peripheryTaa && current.outer.scale == .5f && current.centerScale == .3f &&
				std::abs(current.outer.centers[0] - .5f) < 1e-6f && std::abs(current.outer.centers[2] - .5f) < 1e-6f,
		"Legacy diagnostics must use the active ring's outer scale and vendor-centred horizontal expansion");
	const auto dormantFov = CaptureFoveatedMaskReference(candidate, liveHeadset->leftToRight, liveHeadset->innerLimits);
	Require(CheckCoverage(dormantFov, 100, { .3f, 1.2f, dormantFov.outer.centers }, .5f, false, true, kManualContourTolerance).hasGap,
		"The regression fixture must expose the false gap caused by checking the larger dormant FOV-only mask");
	const auto retained = candidate;
	const auto coverage = upscaling.GetFoveatedBinocularCoverage(candidate);
	Require(coverage.available && !coverage.hasGap && candidate == retained && upscaling.settings != candidate,
		"Legacy coverage must verify the candidate ring without borrowing live settings or modifying its geometry");
	candidate.foveatedCalibrationReference = dormantFov;
	candidate.foveatedCalibrationReference.leftToRight[2] = .1;
	const auto withDormantReference = upscaling.GetFoveatedBinocularCoverage(candidate);
	Require(withDormantReference.available && !withDormantReference.hasGap,
		"An unrelated FOV-only reference must not invalidate an independent legacy TAA diagnostic");
	candidate.periphery_taa_outer_scale = .3f;
	candidate.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(candidate, false);
	const auto gap = upscaling.GetFoveatedBinocularCoverage(candidate);
	Require(gap.available && gap.hasGap,
		"Legacy diagnostics must still report a real nasal gap when the active ring cannot cover the required shared view");
}

void CheckPresentationExteriorEligibility()
{
	Upscaling upscaling;
	upscaling.settings.neuralRenderingEnabled = false;
	const auto buildPlan = [&](float centerScale, bool useTaa = false, bool stereo = true) {
		Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, stereo,
				centerScale, 0.0f, 1.1f, Upscaling::UpscaleMethod::kDLSS, useTaa),
			"Presentation exterior fixture needs a valid resolved plan");
	};
	buildPlan(.6f);
	Require(upscaling.CanDiscardFoveatedPresentationExterior(), "Fitted FOV-only output may discard its exterior");
	upscaling.settings.foveatedVendorDispatch = false;
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Disabled FOV must preserve full output");
	upscaling.settings.foveatedVendorDispatch = true;
	upscaling.settings.foveatedPeripheryMaskVisualization = true;
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Mask previews must retain their exterior");
	upscaling.settings.foveatedPeripheryMaskVisualization = false;
	globals::game::isVR = false;
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Flat output must preserve its exterior");
	globals::game::isVR = true;
	upscaling.foveatedRectCache.Reset();
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Missing resolved geometry cannot prove disposable exterior");
	buildPlan(.6f, false, false);
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Mono geometry cannot prove disposable stereo exterior");
	buildPlan(1.0f);
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Full-eye FOV-only coverage must retain every corner");

	upscaling.settings.foveatedCenterArea = 1.0f;
	upscaling.settings.periphery_taa_outer_scale = 1.0f;
	buildPlan(.35f, true);
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Full-eye outer TAA coverage must not be narrowed to the vendor center");
	upscaling.settings.periphery_taa_outer_scale = .8f;
	buildPlan(.35f, true);
	Require(upscaling.CanDiscardFoveatedPresentationExterior(), "A legacy fitted TAA outer mask must use its resolved coverage");

	upscaling.settings.neuralRenderingEnabled = true;
	upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::ReducedResolution);
	NeuralRendering::NormalizeRenderingCoverage(upscaling.settings, true);
	Require(upscaling.settings.foveatedVendorDispatch && !upscaling.settings.neuralRenderingRenderscaleFov,
		"Full-image reduced NR must be exercised with the raw FOV flag still enabled");
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Unmasked NR must reject a retained fitted plan");
	buildPlan(.35f, true);
	Require(upscaling.foveatedRectCache.Plan().eyes[0].output.CoversExtent(1511, 1217) &&
			!upscaling.CanDiscardFoveatedPresentationExterior(),
		"Full-image reduced NR must preserve every corner after plan resolution");
	upscaling.settings.foveatedCenterArea = .6f;
	NeuralRendering::NormalizeRenderingCoverage(upscaling.settings, true);
	buildPlan(.6f);
	Require(upscaling.CanDiscardFoveatedPresentationExterior(), "Reduced NR with a fitted visible mask may discard exterior");
	upscaling.latchedInsertionPoint = NeuralRendering::InsertionPoint::FinalLdrPreUi;
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Latched final-LDR NR must preserve filter inputs");
	upscaling.latchedInsertionPoint.reset();
	upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::FullResolution);
	Require(!upscaling.CanDiscardFoveatedPresentationExterior(), "Requested final-LDR NR must preserve filter inputs");
}

int main()
{
	try {
		CheckRegionCacheInputs();
		CheckLegacyTaaDispatch();
		CheckLegacyTaaBinocularCoverage();
		CheckHeadsetSetupTransaction();
		CheckPresentationExteriorEligibility();
		Upscaling upscaling;
		const auto baseline = upscaling.GetActiveUpscalingFoveatedProfile();
		for (const bool savedHardEdge : { false, true })
			for (float feather : { 0.0f, 0.001f, 0.01f, 0.0100005f, 0.05f, 0.10f }) {
				upscaling.settings.foveatedDisableOuterFeather = savedHardEdge;
				upscaling.settings.foveatedOuterBlendFeather = feather;
				Require(GetNormalFoveatedBlendFeather(upscaling.settings, false) == 0.0f,
					"Remembered outer-fade settings must never restore runtime feathering");
				Require(GetNormalFoveatedBlendFeather(upscaling.settings, true) == upscaling.settings.periphery_taa_center_blend_feather,
					"Remembered outer-fade settings must preserve the inner TAA transition");
				CheckSharedPlan(upscaling);
				Require(upscaling.foveatedRectCache.Feather() == 0.0f,
					"Final-LDR NR must not expand the shared hard boundary");
			}
		upscaling.settings.foveatedOuterBlendFeather = 0.05f;
		upscaling.settings.foveatedDisableOuterFeather = true;
		Require(GetNormalFoveatedBlendFeather(upscaling.settings, false) == 0.0f &&
					GetNormalFoveatedBlendFeather(upscaling.settings, true) == 0.03f,
			"Disabling the outer fade must preserve an inner FOV-to-TAA transition");
		for (bool taa : { false, true }) {
			upscaling.settings.periphery_taa_enable = taa;
			CheckSharedPlan(upscaling);
			Require(upscaling.foveatedRectCache.Feather() == 0.0f,
				"Both shared profiles must plan an exact hard outer boundary");
		}
		const FoveatedMaskCalibration::Projection identity{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		const auto reference = CaptureFoveatedMaskReference(upscaling.settings, identity);
		Require(reference.outer.scale == upscaling.settings.foveatedCenterArea && reference.feather == 0.05f,
			"Hard-edge capture must use the full-strength core while preserving configured-fade compatibility");
		auto fittingReference = reference;
		fittingReference.feather = GetNormalFoveatedBlendFeather(upscaling.settings, false);
		for (float percent : { 70.0f, 85.0f, 100.0f }) {
			const auto fit = FoveatedMaskCalibration::Solve(fittingReference, percent);
			Require(fit.has_value(), "Saved hard-edge references must support automatic scaling");
			const auto coverage = FoveatedMaskCalibration::CheckCoverage(reference, percent, fit->geometry,
				fit->geometry.scale, fit->fullImage, false);
			Require(coverage.available && !coverage.hasGap, "A scaled hard-edge fit must retain complete full-strength coverage");
		}
		upscaling.settings.periphery_taa_enable = false;
		upscaling.settings.foveatedDisableOuterFeather = false;
		upscaling.settings.foveatedOuterBlendFeather = 0.01f;
		const auto featheredReference = CaptureFoveatedMaskReference(upscaling.settings, identity, { .953f, .047f });
		Require(featheredReference.outer.scale == upscaling.settings.foveatedCenterArea &&
					featheredReference.innerLimits == std::array<float, 2>{ .953f, .047f },
			"Feathered capture must retain the full-strength core separately from outer fade and headset nasal limits");
		const auto narrow = upscaling.GetActiveUpscalingFoveatedProfile();
		Require(narrow.sharedVisibleFeather == 0.0f && narrow.sharedVisibleScale == baseline.sharedVisibleScale,
			"Changing remembered feather metadata must preserve the hard boundary and full-strength geometry");
		upscaling.settings.foveatedOuterBlendFeather = FoveatedCommon::kCenterFeather;

		CheckSharedPlan(upscaling);
		const auto fullMasked = upscaling.foveatedRectCache.Plan();
		upscaling.method = Upscaling::UpscaleMethod::kFSR;
		upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::Foveated);
		for (const bool fullFovPreference : { false, true }) {
			upscaling.settings.neuralRenderingFovOnly = fullFovPreference;
			Require(NeuralRendering::UsesSharedFinalLdrFovMask(upscaling.GetNeuralRenderingMode(), fullFovPreference, true),
				"FSR Foveated must select the shared mask independently of the Full mode preference");
			CheckSharedPlan(upscaling);
			for (uint eye = 0; eye < 2; ++eye)
				Require(Equal(fullMasked.eyes[eye].input, upscaling.foveatedRectCache.Plan().eyes[eye].input) &&
							Equal(fullMasked.eyes[eye].output, upscaling.foveatedRectCache.Plan().eyes[eye].output),
					"FSR Foveated and Full plus FOV must use identical eye crops");
		}
		upscaling.method = Upscaling::UpscaleMethod::kDLSS;
		upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::FullResolution);
		upscaling.settings.neuralRenderingFovOnly = true;
		const auto centerOnly = upscaling.foveatedRectCache.Plan();
		upscaling.settings.periphery_taa_enable = true;
		const auto profile = upscaling.GetActiveUpscalingFoveatedProfile();
		Require(profile.vendorCenterScale == 0.35f && profile.sharedVisibleScale == upscaling.settings.foveatedCenterArea && profile.usesPeripheryTAAOuterMask,
			"FOV+TAA must preserve the FOV-only visible boundary independently of the vendor centre");
		CheckSharedPlan(upscaling);
		Require(Equal(centerOnly.eyes[0].output, upscaling.foveatedRectCache.Plan().eyes[0].output),
			"Switching to TAA must preserve the inherited visible guide crop");
		const auto taaPlan = upscaling.foveatedRectCache.Plan();
		upscaling.settings.neuralRenderingBlendFeather = 0.0f;
		upscaling.settings.periphery_taa_center_blend_feather = 0.10f;
		CheckSharedPlan(upscaling);
		Require(Equal(taaPlan.eyes[1].output, upscaling.foveatedRectCache.Plan().eyes[1].output),
			"Independent NR/vendor feathers cannot alter the shared mask");
		upscaling.fovOffsets[1].x -= 0.03f;
		CheckSharedPlan(upscaling);
		Require(!Equal(taaPlan.eyes[1].output, upscaling.foveatedRectCache.Plan().eyes[1].output),
			"Eye offset changes must invalidate prepared geometry");
		upscaling.settings.foveatedCenterArea = 1.0f;
		upscaling.settings.periphery_taa_outer_scale = 1.0f;
		const auto fullSharedProfile = upscaling.GetActiveUpscalingFoveatedProfile();
		Require(fullSharedProfile.available && fullSharedProfile.vendorCenterScale < 0.999f &&
					fullSharedProfile.sharedVisibleScale == 1.0f,
			"Full shared coverage can retain an active vendor center");
		Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
					0.35f, 0.10f, 1.1f, Upscaling::UpscaleMethod::kDLSS, true, &fullSharedProfile),
			"Full shared coverage must be supported");
		for (uint32_t eye = 0; eye < 2; ++eye) {
			Require(upscaling.foveatedRectCache.Plan().eyes[eye].output.CoversExtent(1511, 1217) &&
						upscaling.foveatedRectCache.CenterOffset(eye).x == 0.0f &&
						upscaling.foveatedRectCache.CenterOffset(eye).y == 0.0f,
				"Inactive shared foveation must include both full eyes, including corners");
		}
		upscaling.available = false;
		const auto unavailable = upscaling.GetActiveUpscalingFoveatedProfile();
		Require(!upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
					0.5f, 0.1f, 1.0f, Upscaling::UpscaleMethod::kDLSS, false, &unavailable),
			"Unavailable shared mask must fail closed");
		Require(!upscaling.foveatedRectCache.Plan().IsValid(), "Unavailable mask retained a dispatch plan");
		upscaling.settings.neuralRenderingFovOnly = false;
		Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
					0.3f, 0.1f, 1.4f, Upscaling::UpscaleMethod::kDLSS, true),
			"Unrestricted full NR must remain available without FOV");
		Require(upscaling.foveatedRectCache.Plan().eyes[0].output.CoversExtent(1511, 1217) &&
					upscaling.foveatedRectCache.Plan().eyes[1].output.CoversExtent(1511, 1217),
			"Full NR must cover both complete eyes");
		upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::Foveated);
		upscaling.settings.neuralRenderingBlendFeather = 0.08f;
		Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
					0.5f, GetNormalFoveatedBlendFeather(upscaling.settings, false), 1.0f, Upscaling::UpscaleMethod::kDLSS, false),
			"Existing vendor planning must remain available");
		Require(upscaling.foveatedRectCache.Feather() == 0.0f,
			"Ordinary foveated reconstruction must not expand the hard boundary for NR");
		upscaling.settings.neuralRenderingInsertionPoint = static_cast<uint>(NeuralRendering::InsertionPoint::UpscaledCenter);
		Require(UsesFinalLdrNeuralBlend(upscaling.settings),
			"Legacy early placement must retain final-LDR support for Foveated");
		// Match support widths when comparing crop geometry across different placements.
		upscaling.settings.neuralRenderingBlendFeather = 0.02f;
		for (const float scale : { 0.26f, 0.60f, 0.95f }) {
			for (const float offset : { -0.25f, 0.0f, 0.25f }) {
				upscaling.fovOffsets = { float2{ offset, -offset }, float2{ -offset, offset } };
				upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::Foveated);
				Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
							scale, 0.02f, 1.1f, Upscaling::UpscaleMethod::kDLSS, false),
					"Foveated reference plan failed");
				const auto referencePlan = upscaling.foveatedRectCache;
				upscaling.settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::ReducedResolution);
				for (const bool savedRestriction : { false, true }) {
					upscaling.settings.neuralRenderingFovOnly = savedRestriction;
					upscaling.settings.neuralRenderingRenderscaleFov = true;
					Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
								scale, 0.02f, 1.1f, Upscaling::UpscaleMethod::kDLSS, false),
						"Renderscale FOV plan failed");
					const auto& actual = upscaling.foveatedRectCache;
					Require(actual.CenterScale() == referencePlan.CenterScale() && actual.Feather() == referencePlan.Feather(),
						"Renderscale and Foveated must share mask scale and support feather");
					for (uint eye = 0; eye < 2; ++eye) {
						Require(Equal(actual.Plan().eyes[eye].input, referencePlan.Plan().eyes[eye].input) &&
									Equal(actual.Plan().eyes[eye].output, referencePlan.Plan().eyes[eye].output),
							"Renderscale must preserve Foveated input/output coverage at odd dimensions and screen edges");
						Require(actual.CenterOffset(eye).x == referencePlan.CenterOffset(eye).x &&
									actual.CenterOffset(eye).y == referencePlan.CenterOffset(eye).y,
							"Renderscale must retain independent eye offsets");
					}
					upscaling.settings.neuralRenderingRenderscaleFov = false;
					Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, true,
								scale, 0.02f, 1.1f, Upscaling::UpscaleMethod::kDLSS, false),
						"Disabling renderscale FOV must restore full-eye planning");
					for (const auto& eye : upscaling.foveatedRectCache.Plan().eyes) {
						Require(eye.input.CoversExtent(1007, 811) && eye.output.CoversExtent(1511, 1217) &&
									eye.centerOffset.x == 0.0f && eye.centerOffset.y == 0.0f,
							"Unmasked renderscale must include every input/output pixel despite saved masks and offsets");
					}
				}
			}
		}
		globals::game::isVR = false;
		upscaling.settings.neuralRenderingFovOnly = true;
		upscaling.settings.neuralRenderingRenderscaleFov = true;
		Require(upscaling.BuildFoveatedDispatchRects(1007, 811, 1511, 1217, false,
					0.6f, 0.02f, 1.1f, Upscaling::UpscaleMethod::kDLSS, false) &&
					upscaling.foveatedRectCache.Plan().eyes[0].input.CoversExtent(1007, 811) &&
					upscaling.foveatedRectCache.Plan().eyes[0].output.CoversExtent(1511, 1217),
			"Flat renderscale NR must retain complete mono coverage");
		std::cout << "Shared FOV geometry and presentation exterior eligibility passed, including 18 VR renderscale on/off comparisons and flat coverage\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
