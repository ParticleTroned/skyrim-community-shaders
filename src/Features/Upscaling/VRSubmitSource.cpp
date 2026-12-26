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

void Upscaling::SubmitSource::InvalidateLocked()
{
	source_.snapshot.Invalidate();
	source_.depth = nullptr;
	source_.motion = nullptr;
}

void Upscaling::SubmitSource::Invalidate()
{
	const std::lock_guard lock(mutex_);
	InvalidateLocked();
}

void Upscaling::SubmitSource::SetViewport(Witness plan)
{
	const std::lock_guard lock(mutex_);
	viewport_ = plan;
}

Upscaling::SubmitSource::Witness Upscaling::SubmitSource::BeginWorld()
{
	const std::lock_guard lock(mutex_);
	completed_ = {};
	return viewport_;
}

void Upscaling::SubmitSource::CompleteWorld(Witness observation)
{
	const std::lock_guard lock(mutex_);
	if (observation == viewport_ && observation.Matches(globals::state->frameCount, observation.nativePlan))
		completed_ = observation;
}

bool Upscaling::SubmitSource::Completed(uint32_t frame, VRVendorRelatchPolicy::NativeResolutionPlanKey key) const
{
	const std::lock_guard lock(mutex_);
	return completed_.Matches(frame, key);
}

bool Upscaling::SubmitSource::Match(const VRSubmitTemporalSnapshot::Key& key, ID3D11Texture2D* depth,
	ID3D11Texture2D* motion, uint32_t* producerFrame, SubmitTemporalInputs* retained) const
{
	const std::lock_guard lock(mutex_);
	if (producerFrame)
		*producerFrame = source_.snapshot.key.frame;
	if (!source_.snapshot.MatchesForDispatch(key) || source_.depth.get() != depth || source_.motion.get() != motion)
		return false;
	if (retained)
		*retained = source_;
	return true;
}

void Upscaling::InvalidateSubmitTemporalSnapshot()
{
	submitSource.Invalidate();
}

VRVendorRelatchPolicy::WorldResolutionPlanWitness Upscaling::BeginVRWorldResolutionObservation()
{
	return submitSource.BeginWorld();
}

void Upscaling::CompleteVRWorldResolutionObservation(VRVendorRelatchPolicy::WorldResolutionPlanWitness a_observation)
{
	submitSource.CompleteWorld(a_observation);
}

bool Upscaling::SubmitSource::Capture(const VRSubmitTemporalSnapshot::Key& key, ID3D11Texture2D* depth, ID3D11Texture2D* motion,
	const float2& jitter, const bool& historyResetThisFrame, const bool& historyResetRequested)
{
	std::lock_guard lock(mutex_);
	if (source_.snapshot.valid && VRSubmitTemporalSnapshot::IsSameProducer(source_.snapshot.key, key)) {
		if (!source_.snapshot.Matches(key) || source_.depth.get() != depth || source_.motion.get() != motion) {
			InvalidateLocked();
			return false;
		}
		return true;
	}
	const auto* retainedCameras = source_.snapshot.PreviousCamerasFor(key);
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
	// A stale producer is rejected without replacing the newer snapshot or its texture owners.
	const bool published = source_.snapshot.Publish(key, scalars, eyes);
	if (!published && source_.snapshot.valid)
		return true;
	if (!published || !validCameras || !depth || !motion) {
		InvalidateLocked();
		return false;
	}
	source_.depth.copy_from(depth);
	source_.motion.copy_from(motion);
	return true;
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
		.compositorCycle = submitSource.Cycle(),
		.depthConvention = globals::features::reverseZ.GetConvention(),
		.depthGeneration = globals::features::reverseZ.GetGeneration(),
	};
	auto* depth = REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture);
	auto* motion = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture);
	if (!submitSource.Capture(key, depth, motion, jitter, historyResetThisFrame, historyResetRequested))
		RequestHistoryReset();
}
