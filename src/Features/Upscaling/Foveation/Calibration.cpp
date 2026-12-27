#include "Features/FoveatedCommon.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/FoveatedHeadsetGeometry.h"
#include "Menu.h"
#include "RE/B/BSOpenVR.h"
#include "State.h"
#include "Utils/Game.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	struct FoveatedHeadsetSnapshot
	{
		FoveatedMaskCalibration::Projection leftToRight;
		std::array<float, 2> innerLimits;
		std::array<FoveatedMaskCalibration::Polygon, 2> outlines;

		bool Matches(const FoveatedMaskCalibration::Reference& reference) const
		{
			return FoveatedMaskCalibration::MatchesProjection(reference.leftToRight, leftToRight) && reference.innerLimits == innerLimits &&
			       (!FoveatedMaskCalibration::UsesHeadsetOutline(reference) || reference.headsetOutlines == outlines);
		}
	};

	std::optional<FoveatedHeadsetSnapshot> GetFoveatedHeadsetGeometry(bool a_includeVisibleBounds = true)
	{
		if (!globals::game::isVR)
			return std::nullopt;
		auto* openvr = RE::BSOpenVR::GetSingleton();
		if (!openvr || !openvr->vrSystem)
			return std::nullopt;
		std::array<std::array<float, 4>, 2> tangents{};
		std::array<FoveatedMaskCalibration::Projection, 2> rotations{};
		for (unsigned eye = 0; eye < 2; ++eye) {
			const auto vrEye = eye == 0 ? vr::Eye_Left : vr::Eye_Right;
			auto& t = tangents[eye];
			openvr->vrSystem->GetProjectionRaw(vrEye, &t[0], &t[1], &t[2], &t[3]);
			const auto eyeToHead = openvr->vrSystem->GetEyeToHeadTransform(vrEye);
			for (unsigned row = 0; row < 3; ++row)
				for (unsigned column = 0; column < 3; ++column)
					rotations[eye][row * 3 + column] = eyeToHead.m[row][column];
		}
		const auto projection = ::FoveatedHeadsetGeometry::BuildProjection(tangents, rotations);
		if (!projection)
			return std::nullopt;
		FoveatedHeadsetSnapshot geometry{ .leftToRight = *projection, .innerLimits = { 1.0f, 0.0f } };
		// Preview projection needs optics only; mesh capture belongs to coverage checks.
		if (!a_includeVisibleBounds)
			return geometry;
		geometry.outlines.fill(*::FoveatedHeadsetGeometry::VisibleOutline<vr::HmdVector2_t>(nullptr, 0));
		for (unsigned eye = 0; eye < 2; ++eye) {
			const auto vrEye = eye == 0 ? vr::Eye_Left : vr::Eye_Right;
			const auto captureBounds = [&](const vr::HiddenAreaMesh_t& mesh, uint32_t verticesPerElement) {
				if (!mesh.unTriangleCount || mesh.unTriangleCount > ::FoveatedHeadsetGeometry::kMaximumMeshVertices / verticesPerElement)
					return false;
				const auto vertices = mesh.unTriangleCount * verticesPerElement;
				const auto limit = ::FoveatedHeadsetGeometry::InnerLimit(mesh.pVertexData, vertices, eye);
				const auto outline = ::FoveatedHeadsetGeometry::VisibleOutline(mesh.pVertexData, vertices);
				if (!limit || !outline)
					return false;
				geometry.innerLimits[eye] = *limit;
				geometry.outlines[eye] = *outline;
				return true;
			};
			// Visibility meshes are optional; retain full-eye bounds if neither mesh is usable.
			if (!captureBounds(openvr->vrSystem->GetHiddenAreaMesh(vrEye, vr::k_eHiddenAreaMesh_LineLoop), 1))
				captureBounds(openvr->vrSystem->GetHiddenAreaMesh(vrEye, vr::k_eHiddenAreaMesh_Inverse), 3);
		}
		return geometry;
	}

	Matrix GetFoveatedEyeClipProjection(uint32_t eyeIndex)
	{
		const auto geometry = GetFoveatedHeadsetGeometry(false);
		const auto projection = geometry && eyeIndex < 2 ?
		                            (eyeIndex == 0 ? std::optional{ geometry->leftToRight } : FoveatedMaskCalibration::Inverse(geometry->leftToRight)) :
		                            std::nullopt;
		return ::FoveatedHeadsetGeometry::ToClipProjection<Matrix>(projection.value_or(FoveatedMaskCalibration::Projection{}));
	}
}

std::array<FoveatedMaskVisualization::Coverage, 2> Upscaling::GetFoveatedMaskCoverage() const
{
	const bool taa = settings.periphery_taa_enable;
	const auto profile = GetFoveatedMaskProfileParams(settings, taa);
	const auto offsets = GetResolvedFoveatedMaskCenterOffsets(taa);
	const float feather = GetNormalFoveatedBlendFeather(settings, taa);
	const float outerScale = ClampPeripheryTAAOuterScaleForCenter(settings.periphery_taa_outer_scale, profile.centerScale);
	std::array<FoveatedMaskVisualization::Coverage, 2> result{};
	for (uint32_t eye = 0; eye < result.size(); ++eye)
		result[eye] = FoveatedMaskVisualization::MeasureCoverage(profile.centerScale, feather, profile.centerHorizontalScale,
			offsets[eye].x, offsets[eye].y, taa, outerScale);
	return result;
}

namespace
{
	FoveatedMaskCalibration::Reference CaptureFoveatedMaskReference(const Upscaling::Settings& candidate,
		const FoveatedMaskCalibration::Projection& projection, std::array<float, 2> innerLimits = { 1.0f, 0.0f }, bool independentLegacyTaa = false)
	{
		using namespace FoveatedMaskCalibration;
		const auto profile = GetFoveatedMaskProfileParams(candidate, independentLegacyTaa);
		Reference reference;
		reference.version = kReferenceVersion;
		reference.peripheryTaa = independentLegacyTaa;
		reference.centerScale = profile.centerScale;
		reference.feather = independentLegacyTaa ? GetNormalFoveatedBlendFeather(candidate, true) :
		                                           FoveatedCommon::GetOuterFeather(candidate.foveatedOuterBlendFeather);
		reference.fullImage = !FoveatedCommon::IsActiveCoverage(profile.centerScale);
		reference.outer.scale = independentLegacyTaa ? ClampPeripheryTAAOuterScaleForCenter(candidate.periphery_taa_outer_scale, profile.centerScale) : profile.centerScale;
		reference.innerLimits = innerLimits;
		reference.outer.horizontalScale = profile.centerHorizontalScale;
		reference.outer.centers = {
			0.5f + FoveatedCommon::ResolveMaskOffsetX(profile.leftOffsetX, profile.centerScale, profile.centerHorizontalScale, false, true),
			0.5f + profile.leftOffsetY,
			0.5f + FoveatedCommon::ResolveMaskOffsetX(profile.rightOffsetX, profile.centerScale, profile.centerHorizontalScale, true, true),
			0.5f + profile.rightOffsetY
		};
		reference.leftToRight = projection;
		return reference;
	}

	void ApplyFoveatedMaskGeometry(Upscaling::Settings& candidate, const FoveatedMaskCalibration::Geometry& geometry)
	{
		candidate.foveatedCenterArea = geometry.scale;
		candidate.foveatedCenterHorizontalScale = geometry.horizontalScale;
		const float expansion = geometry.scale * 0.5f * (geometry.horizontalScale - 1.0f);
		candidate.foveatedLeftEyeMaskOffsetX = ClampFoveatedMaskOffsetAdjustment(geometry.centers[0] - 0.5f + expansion);
		candidate.foveatedLeftEyeMaskOffsetY = ClampFoveatedMaskOffsetAdjustment(geometry.centers[1] - 0.5f);
		candidate.foveatedRightEyeMaskOffsetX = ClampFoveatedMaskOffsetAdjustment(geometry.centers[2] - 0.5f - expansion);
		candidate.foveatedRightEyeMaskOffsetY = ClampFoveatedMaskOffsetAdjustment(geometry.centers[3] - 0.5f);
	}
}

FoveatedMaskCalibration::CoverageCheck Upscaling::GetFoveatedBinocularCoverage(const Settings& a_settings) const
{
	using namespace FoveatedMaskCalibration;
	if (!globals::game::isVR || !loaded || !globals::state || !a_settings.foveatedVendorDispatch ||
		!SupportsFoveatedVendorDispatch(GetUpscaleMethod()) || globals::state->pendingPostLoadRuntimeReset ||
		IsLoadingMenuContextActive() || IsMainMenuContextActive())
		return {};
	const auto headset = GetFoveatedHeadsetGeometry();
	if (!headset)
		return {};
	const auto& projection = headset->leftToRight;
	const bool peripheryTaa = a_settings.periphery_taa_enable && !IsNeuralRenderingEnabled(a_settings);
	const bool independentLegacyTaa = peripheryTaa && UsesIndependentLegacyTaaProfile(a_settings);
	const auto current = CaptureFoveatedMaskReference(a_settings, projection, headset->innerLimits, independentLegacyTaa);
	// An independent legacy ring owns its outline and expands centres about the vendor scale.
	// A saved FOV-only reference describes neither that boundary nor those eye centres.
	const bool saved = !independentLegacyTaa && MatchesProfile(a_settings.foveatedCalibrationReference, false, a_settings.foveatedCenterArea, current.feather);
	if (saved && !headset->Matches(a_settings.foveatedCalibrationReference))
		return {};
	auto reference = saved ? a_settings.foveatedCalibrationReference : current;
	const float percent = saved ? a_settings.foveatedAutomaticMaskScaling : 100.0f;
	const float centerScale = GetFoveatedMaskProfileParams(a_settings, peripheryTaa).centerScale;
	Geometry geometry{ centerScale, current.outer.horizontalScale, current.outer.centers };
	const float visibleScale = peripheryTaa ?
	                               std::max(centerScale + 2.0f * GetNormalFoveatedBlendFeather(a_settings, true), a_settings.periphery_taa_outer_scale) :
	                               centerScale;
	// Manual diagnostics tolerate circumscribed contour approximation; calibrated fits remain strict.
	return CheckCoverage(reference, percent, geometry, visibleScale, !FoveatedCommon::IsActiveCoverage(centerScale), true, saved ? 0.0f : kManualContourTolerance);
}

bool Upscaling::ValidateFoveatedMaskSetupContext(const Settings& a_settings, std::string& a_error) const
{
	a_error.clear();
	if (!globals::game::isVR || !loaded || !globals::state || !a_settings.foveatedVendorDispatch ||
		!SupportsFoveatedVendorDispatch(GetUpscaleMethod())) {
		a_error = "Calibration requires enabled VR FOV with DLSS or FSR.";
		return false;
	}
	// Headset optics remain valid while an in-game menu is open; loading must finish first.
	if (globals::state->pendingPostLoadRuntimeReset || IsMainMenuContextActive() || IsLoadingMenuContextActive() ||
		IsVRLoadingSubmitProtectionContextActive(*this, globals::state)) {
		a_error = "Calibration requires a loaded scene. Wait for loading to finish and try again.";
		return false;
	}
	return true;
}

bool Upscaling::ConfirmFoveatedMaskSetup(Settings& a_candidate, std::string& a_error) const
{
	if (!ValidateFoveatedMaskSetupContext(a_candidate, a_error))
		return false;
	if (a_candidate.periphery_taa_enable || !FoveatedCommon::IsActiveCoverage(a_candidate.foveatedCenterArea)) {
		a_error = "Fit a smaller visible mask in FOV only before finishing setup.";
		return false;
	}
	const auto coverage = GetFoveatedBinocularCoverage(a_candidate);
	if (!coverage.available && GetFoveatedHeadsetGeometry(false)) {
		a_error = "Shared-view coverage could not be verified. Run Automatic Headset Setup or Calibrate Masks, then check again.";
		return false;
	}
	if (coverage.available && coverage.hasGap) {
		a_error = "Shared-view gap detected. Calibrate Masks and check the fit again.";
		return false;
	}
	auto confirmed = a_candidate;
	confirmed.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(confirmed);
	if (!FoveatedMaskCalibration::HasFovOnlySetup(confirmed)) {
		a_error = "Mask settings are invalid. Repeat setup in FOV only.";
		return false;
	}
	a_candidate = std::move(confirmed);
	return true;
}

bool Upscaling::PrepareFoveatedMaskCalibration(Settings& a_candidate, FoveatedMaskCalibration::CaptureMode a_captureMode, float a_percent, std::string& a_error) const
{
	using namespace FoveatedMaskCalibration;
	if (!ValidateFoveatedMaskSetupContext(a_candidate, a_error))
		return false;
	const auto headset = GetFoveatedHeadsetGeometry();
	if (!headset) {
		a_error = "Automatic setup is unavailable because the VR runtime has not provided valid viewing angles for both eyes. Set up masks manually in FOV only using size, R/L expansion and each eye's X/Y sliders. Check each eye separately, then with both eyes open. When both eyes look clear, click Mask setup finished, then Save settings.";
		return false;
	}
	const auto& projection = headset->leftToRight;
	if (a_captureMode == CaptureMode::Headset)
		a_percent = 100.0f;
	else if (a_captureMode == CaptureMode::Manual)
		a_percent = a_candidate.foveatedAutomaticMaskScaling;
	auto reference = a_candidate.foveatedCalibrationReference;
	if (a_candidate.periphery_taa_enable) {
		a_error = "Select FOV only before calibrating the visible boundary.";
		return false;
	}
	const float feather = GetNormalFoveatedBlendFeather(a_candidate, false);
	std::optional<Solution> solution;
	if (a_captureMode == CaptureMode::Manual &&
		MatchesProfile(reference, false, a_candidate.foveatedCenterArea, FoveatedCommon::GetOuterFeather(a_candidate.foveatedOuterBlendFeather)) &&
		headset->Matches(reference)) {
		auto fittingReference = reference;
		fittingReference.feather = feather;
		solution = Solve(fittingReference, a_percent);
		if (solution) {
			auto previousFit = a_candidate;
			ApplyFoveatedMaskGeometry(previousFit, solution->geometry);
			// Recapturing an unchanged fit would accumulate contour approximation and coverage margins.
			if (CaptureFoveatedMaskReference(previousFit, projection, headset->innerLimits).outer !=
				CaptureFoveatedMaskReference(a_candidate, projection, headset->innerLimits).outer)
				solution.reset();
		}
	}
	if (a_captureMode != CaptureMode::Reuse && !solution) {
		reference = CaptureFoveatedMaskReference(a_candidate, projection, headset->innerLimits);
		reference.coveragePercent = a_percent;
		if (a_captureMode == CaptureMode::Headset) {
			reference.outer = {};
			reference.centerScale = 1.0f;
			reference.fullImage = false;
			reference.headsetOutlines = headset->outlines;
		}
	} else if (a_captureMode == CaptureMode::Reuse) {
		if (!MatchesProfile(reference, false, a_candidate.foveatedCenterArea, FoveatedCommon::GetOuterFeather(a_candidate.foveatedOuterBlendFeather))) {
			a_error = "Use Automatic Headset Setup or calibrate a manual FOV-only fit first.";
			return false;
		}
		if (!headset->Matches(reference)) {
			a_error = "Headset geometry changed. Run headset setup or calibrate the outer edges again.";
			return false;
		}
	}
	auto fittingReference = reference;
	fittingReference.feather = feather;
	if (!solution)
		solution = Solve(fittingReference, a_percent);
	if (!solution) {
		a_error = "No safe fit within the current controls. Check the FOV-only outer edges.";
		return false;
	}
	auto fitted = a_candidate;
	fitted.foveatedMaskSetup = {};
	ApplyFoveatedMaskGeometry(fitted, solution->geometry);
	const auto applied = CaptureFoveatedMaskReference(fitted, projection, headset->innerLimits);
	const auto coverage = CheckCoverage(fittingReference, a_percent, applied.outer, applied.centerScale, applied.fullImage, false);
	if (!coverage.available || coverage.hasGap) {
		a_error = "FOV coverage could not be verified; previous calibration retained.";
		return false;
	}
	fitted.foveatedCalibrationReference = reference;
	fitted.foveatedAutomaticMaskScaling = a_percent;
	InheritFovOnlyBoundary(fitted);
	a_candidate = std::move(fitted);
	return true;
}
