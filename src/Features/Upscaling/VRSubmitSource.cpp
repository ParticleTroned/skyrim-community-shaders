#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>

using namespace UpscalingDetail;

void Upscaling::InvalidateSubmitTemporalSnapshot()
{
	std::lock_guard lock(submitTemporalInputsMutex);
	submitTemporalInputs.snapshot.Invalidate();
	submitTemporalInputs.depth = nullptr;
	submitTemporalInputs.motion = nullptr;
}

VRVendorRelatchPolicy::WorldResolutionPlanWitness Upscaling::BeginVRWorldResolutionObservation()
{
	const std::scoped_lock lock(submitTemporalInputsMutex);
	vrCompletedWorldResolutionPlan = {};
	return vrViewportResolutionPlan;
}

void Upscaling::CompleteVRWorldResolutionObservation(
	VRVendorRelatchPolicy::WorldResolutionPlanWitness a_observation)
{
	const std::scoped_lock lock(submitTemporalInputsMutex);
	if (a_observation == vrViewportResolutionPlan &&
		a_observation.Matches(globals::state->frameCount, a_observation.nativePlan)) {
		vrCompletedWorldResolutionPlan = a_observation;
	}
}

void Upscaling::CaptureSubmitTemporalSnapshot()
{
	auto* state = globals::state;
	auto* renderer = globals::game::renderer;
	if (!globals::game::isVR || !state || !renderer || !IsPresentationUpscalingActive())
		return;
	if (state->lastWorldRenderFrame != state->frameCount)
		return;

	EnsureRuntimeResolutionStateCurrent();
	const auto& plan = GetRuntimeResolutionPlan();
	if (!IsVendorUpscalingMethod(plan.upscaleMethod))
		return;
	const bool renderScaleMode = plan.owner == ResolutionOwner::VRRenderScaleMode;
	const auto renderSize = renderScaleMode ? plan.engineRenderSize : Util::ConvertToDynamic(state->screenSize, true);
	const auto outputSize = renderScaleMode ? plan.finalOutputSize : state->screenSize;
	const VRSubmitTemporalSnapshot::Key key{
		.frame = state->frameCount,
		.generation = GetVRVendorEvaluationContractGeneration(plan.upscaleMethod),
		.method = static_cast<uint32_t>(plan.upscaleMethod),
		.inputWidth = ClampPositiveDimension(renderSize.x) / 2u,
		.inputHeight = ClampPositiveDimension(renderSize.y),
		.outputWidth = ClampPositiveDimension(outputSize.x) / 2u,
		.outputHeight = ClampPositiveDimension(outputSize.y),
		.compositorCycle = submitTemporalCompositorCycle.load(std::memory_order_acquire),
		.depthConvention = globals::features::reverseZ.GetConvention(),
		.depthGeneration = globals::features::reverseZ.GetGeneration(),
	};
	auto* depth = REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture);
	auto* motion = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture);
	std::lock_guard lock(submitTemporalInputsMutex);
	if (submitTemporalInputs.snapshot.valid && VRSubmitTemporalSnapshot::IsSameProducer(submitTemporalInputs.snapshot.key, key)) {
		if (!submitTemporalInputs.snapshot.Matches(key) || submitTemporalInputs.depth.get() != depth || submitTemporalInputs.motion.get() != motion) {
			submitTemporalInputs.snapshot.Invalidate();
			submitTemporalInputs.depth = nullptr;
			submitTemporalInputs.motion = nullptr;
			RequestHistoryReset();
		}
		return;
	}
	const auto* retainedCameras = submitTemporalInputs.snapshot.PreviousCamerasFor(key);
	const bool captureHistoryReset = VRSubmitTemporalSnapshot::ResolveHistoryReset(
		historyResetThisFrame, false, historyResetRequested);
	const VRSubmitTemporalSnapshot::Scalars scalars{
		.jitterX = jitter.x,
		.jitterY = jitter.y,
		.cameraNear = *globals::game::cameraNear,
		.cameraFar = *globals::game::cameraFar,
		.verticalFov = Util::GetVerticalFOVRad(),
		.frameTimeMilliseconds = *globals::game::deltaTime * 1000.0f,
		.historyReset = captureHistoryReset,
		.depthConvention = globals::features::reverseZ.GetConvention(),
	};
	std::array<SubmitEyeCamera, 2> eyes{};
	const auto& camera = globals::game::frameBufferCached;
	const auto validMatrix = [](const Matrix& a_matrix) {
		for (const auto& row : a_matrix.m) {
			for (float value : row) {
				if (!std::isfinite(value))
					return false;
			}
		}
		const float determinant = a_matrix.Determinant();
		return std::isfinite(determinant) && determinant != 0.0f;
	};
	bool validCameras = true;
	for (uint32_t eye = 0; eye < eyes.size(); ++eye) {
		eyes[eye] = {
			.viewInverse = camera.GetCameraViewInverse(eye),
			.projectionUnjittered = camera.GetCameraProjUnjittered(eye),
			.viewProjectionUnjittered = camera.GetCameraViewProjUnjittered(eye),
			.previousViewProjectionUnjittered = camera.GetCameraPreviousViewProjUnjittered(eye),
			.position = camera.GetCameraPosAdjust(eye),
			.previousPosition = camera.GetCameraPreviousPosAdjust(eye),
		};
		const auto& captured = eyes[eye];
		const bool currentCameraValid =
			validMatrix(captured.viewInverse) && validMatrix(captured.projectionUnjittered) &&
			validMatrix(captured.viewProjectionUnjittered) &&
			std::isfinite(captured.position.x) && std::isfinite(captured.position.y) && std::isfinite(captured.position.z);
		const bool previousCameraValid =
			validMatrix(captured.previousViewProjectionUnjittered) &&
			std::isfinite(captured.previousPosition.x) && std::isfinite(captured.previousPosition.y) && std::isfinite(captured.previousPosition.z);
		const auto* retainedEye = retainedCameras ? &(*retainedCameras)[eye] : nullptr;
		validCameras = validCameras && VRSubmitTemporalSnapshot::PrepareCameraHistoryForPublication(
										   eyes[eye], captureHistoryReset, currentCameraValid, previousCameraValid, retainedEye);
	}
	if (!submitTemporalInputs.snapshot.Publish(key, scalars, eyes) || !validCameras || !depth || !motion) {
		submitTemporalInputs.snapshot.Invalidate();
		submitTemporalInputs.depth = nullptr;
		submitTemporalInputs.motion = nullptr;
		RequestHistoryReset();
		return;
	}
	submitTemporalInputs.depth.copy_from(depth);
	submitTemporalInputs.motion.copy_from(motion);
}
