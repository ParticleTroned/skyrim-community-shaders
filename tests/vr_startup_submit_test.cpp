#include "vr_startup_submit_fixture.h"

#include <cstdio>
#include <future>
#include <utility>

namespace
{
	using Method = Upscaling::UpscaleMethod;
	using Phase = Upscaling::HMDMaskClearPhase;
	using Hold = Upscaling::VRPostLoadCompositorHoldState;

	struct Fixture
	{
		State state;
		globals::ShaderCache shaderCache;
		FixtureRenderer renderer;
		std::array<ID3D11Texture2D, 2> inputs, outputs;
		std::array<ID3D11UnorderedAccessView, 2> inputViews, outputViews;
		ID3D11Texture2D depth;
		ID3D11ShaderResourceView depthView;
		Upscaling upscaling;
		std::array<uint64_t, 2> scopes{};
		uint64_t loadingSerial = 0;

		explicit Fixture(Method method = Method::kDLSS)
		{
			globals::state = &state;
			globals::shaderCache = &shaderCache;
			globals::game::renderer = &renderer;
			physicalMenu = otherMenu = unresolvedStabilizer = false;
			deferMask = true;
			g_vrMenuPresentationTailEndFrame = 0;
			tickMs = 200;
			loadingSerial = BeginNextLoad();
			upscaling.vrPostLoadCompositorHoldLoadingSerial = loadingSerial;
			upscaling.runtimeResolutionPlan.owner = Upscaling::ResolutionOwner::VRRenderScaleMode;
			upscaling.runtimeResolutionPlan.engineRenderSize = { 128, 48 };
			upscaling.runtimeResolutionPlan.finalOutputSize = { 256, 96 };
			upscaling.runtimeResolutionPlan.vendorMethod = true;
			auto& boot = upscaling.perfMode.boot;
			boot.valid = boot.active = boot.renderScaleEnabled = boot.perfModeEnabled = boot.submitStageVendorAllowed = true;
			boot.qualityMode = 3;
			boot.dlssPreset = 0;
			boot.renderEyeWidth = 64;
			boot.renderEyeHeight = 48;
			boot.displayEyeWidth = 128;
			boot.displayEyeHeight = 96;
			boot.generation = 9;
			upscaling.presentationContract.state = Upscaling::VRRenderScaleTransitionState::Stabilizing;
			upscaling.presentationContract.targetEpoch = 4;
			auto& profile = upscaling.presentationContract.applied;
			profile.valid = profile.active = profile.renderScaleModeEnabled = profile.perfModeEnabled = true;
			profile.transitionEpoch = 4;
			profile.contractGeneration = boot.generation;
			profile.qualityMode = boot.qualityMode;
			profile.dlssPreset = boot.dlssPreset;
			profile.renderEyeWidth = boot.renderEyeWidth;
			profile.renderEyeHeight = boot.renderEyeHeight;
			profile.displayEyeWidth = boot.displayEyeWidth;
			profile.displayEyeHeight = boot.displayEyeHeight;
			upscaling.configured = upscaling.runtimeResolutionPlan.upscaleMethod = upscaling.perfMode.boot.method =
				upscaling.presentationContract.applied.method = method;
			depth.desc = { .Width = 128, .Height = 48 };
			depthView.texture = &depth;
			renderer.depths.depthStencils[0] = { &depth, &depthView };
			for (uint32_t eye = 0; eye < 2; ++eye) {
				inputs[eye].desc = { .Width = method == Method::kFSR ? 128u : 64u, .Height = method == Method::kFSR ? 96u : 48u };
				outputs[eye].desc = { .Width = 128, .Height = 96 };
				inputViews[eye].texture = &inputs[eye];
				outputViews[eye].texture = &outputs[eye];
				auto& input = upscaling.vrIntermediateColorIn[eye];
				auto& output = upscaling.vrIntermediateColorOut[eye];
				input = std::make_unique<Texture2D>();
				output = std::make_unique<Texture2D>();
				input->resource.copy_from(&inputs[eye]);
				input->uav.copy_from(&inputViews[eye]);
				input->desc = inputs[eye].desc;
				output->resource.copy_from(&outputs[eye]);
				output->uav.copy_from(&outputViews[eye]);
				output->desc = outputs[eye].desc;
			}
		}
		static uint64_t BeginNextLoad(bool close = true)
		{
			auto& loading = GetVRLoadingState();
			const auto lease = loading.LockSerial();
			(void)loading.CloseLoad(lease, 90, 100, true);
			const auto serial = loading.BeginLoad(lease, 1, UpscalingDetail::VRLoadingState::OpenEvidence::MenuEvent);
			if (close)
				Require(loading.CloseLoad(lease, 90, 100, true) == serial, "Production loading owner rejected the fixture close");
			return serial;
		}
		void Advance()
		{
			++state.frameCount;
			state.lastWorldRenderFrame = state.lastCompletedWorldRenderFrame = state.frameCount;
			++tickMs;
		}
		void RepairOutput(uint32_t eye, bool success = true)
		{
			upscaling.RecordVRPostLoadHMDMaskRepair(Phase::SubmitStageOutput, eye,
				&outputViews[eye], &depthView, 64, 48, 128, 96, eye * 64, 0, 0, 0, success);
		}
		void PrepareEye(uint32_t eye)
		{
			Require(upscaling.SanitizeInput(eye, true, true, eye), "Exact startup source did not receive input sanitation");
			RepairOutput(eye);
		}
		void Schedule()
		{
			for (unsigned frame = 0; frame < kVRPostLoadCompositorStableStereoFrames; ++frame) {
				for (uint32_t eye = 0; eye < 2; ++eye) {
					PrepareEye(eye);
					uint64_t token = 0;
					Require(upscaling.ConsiderCandidate(eye, 20 + frame, token) && token == 0,
						"Stable candidate escaped before its scheduled stereo release");
				}
				Advance();
			}
			Require(upscaling.vrPostLoadCompositorHoldState == uint32_t(Hold::ReleaseScheduled), "Coherent repaired frames did not schedule release");
			Require(upscaling.vrReleasedStartupMask.generation == 0 && !upscaling.CanContinueVRStartupSubmitMasks(),
				"Scheduling release invented accepted stereo evidence");
		}
		uint64_t Attempt(uint32_t eye, uint64_t cycle)
		{
			scopes[eye] = upscaling.BeginVRPostLoadCompositorSubmitScope(cycle);
			PrepareEye(eye);
			uint64_t token = 0;
			Require(!upscaling.ConsiderCandidate(eye, cycle, token) && token != 0, "Proven release candidate did not receive a release token");
			return token;
		}
		void Complete(uint32_t eye, uint64_t cycle, uint64_t token, vr::EVRCompositorError result = vr::VRCompositorError_None)
		{
			const auto scope = scopes[eye] ? std::exchange(scopes[eye], 0) : upscaling.BeginVRPostLoadCompositorSubmitScope(cycle);
			(void)upscaling.CompleteVRPostLoadCompositorSubmit(static_cast<vr::EVREye>(eye), result, token, 0, cycle, scope);
			upscaling.EndVRPostLoadCompositorSubmitScope(scope);
		}
		void Release()
		{
			Schedule();
			const auto left = Attempt(0, 30);
			Complete(0, 30, left);
			Require(upscaling.vrReleasedStartupMask.generation == 0 && upscaling.IsVRInitialLoadPresentationProtectionActive(),
				"One accepted eye released startup presentation protection");
			const auto right = Attempt(1, 30);
			Complete(1, 30, right);
		}
		void FirstActiveFrame()
		{
			upscaling.presentationContract.state = Upscaling::VRRenderScaleTransitionState::Active;
			Advance();
		}
	};

	void BeginConfiguredStartup(Upscaling& u)
	{
		u.vrStartupRenderScaleActivationEpoch = 0;
		u.vrRenderScalePostMutationSerializationEpoch = 0;
		u.stabilizer = u.latched = false;
		u.presentationContract.state = Upscaling::VRRenderScaleTransitionState::Idle;
		u.configuredProfile = {
			.method = u.configured,
			.qualityMode = 3,
			.renderScaleModePreference = true,
			.renderScaleModeEnabled = true,
			.dlssPreset = 0,
			.perfModeEnabled = true,
			.fsr4RuntimeEnabled = u.configured == Method::kFSR,
		};
	}

	void CheckStartupSizing(Method method)
	{
		const auto check = [method](auto prepare, bool reduced) {
			Fixture f(method);
			auto& u = f.upscaling;
			u.perfMode.boot = {};
			prepare(u);
			u.DecideStartupRenderTargetSize(128, 96);
			Require(u.startupRenderTargetSize.IsDecided() && u.startupRenderTargetSize.IsReduced() == reduced,
				"Startup target sizing ignored provider or shader readiness");
			uint32_t width = 128, height = 96;
			if (reduced)
				Require(u.startupRenderTargetSize.TryGet(width, height) && width == 64 && height == 48,
					"Startup target size did not match the quality mode");
		};
		check([](auto&) { globals::shaderCache = nullptr; }, false);
		check([](auto&) { globals::shaderCache->requested = false; }, false);
		check([](auto& u) { u.settings.renderScaleStartupTargets = false; }, false);
		check([](auto& u) { u.perfMode.eligible = false; }, false);
		check([](auto& u) { u.lost = true; }, false);
		check([](auto& u) { u.pendingPerfModeRenderTargetRecreate = true; }, false);
		check([](auto& u) { u.perfModeRenderTargetRecreateInProgress = true; }, false);
		check([](auto& u) { u.fidelityFX.quarantined = true; }, method == Method::kDLSS);
		check([](auto&) {}, true);
	}

	void CheckPreLoadReadiness(Method method)
	{
		Fixture f(method);
		auto& u = f.upscaling;
		BeginConfiguredStartup(u);
		u.latched = true;
		u.vrPostLoadCompositorHoldState = uint32_t(Hold::Idle);
		auto& profile = u.configuredProfile;
		auto& boot = u.perfMode.boot;
		profile.qualityMode = boot.qualityMode = 5;
		u.ServiceVRPreLoadRenderScaleReadiness();
		Require(!u.requests, "Pre-load publication skipped settling");
		const auto checkBlocked = [&] {
			tickMs += VRVendorRelatchPolicy::PreLoadReadiness::kSettleMs;
			u.ServiceVRPreLoadRenderScaleReadiness();
			Require(!u.requests && !u.vrPreLoadReadiness.requests, "Blocked startup consumed a readiness attempt");
		};
		const auto reject = [&](auto& value, auto blocked) {
			const auto previous = std::exchange(value, blocked);
			checkBlocked();
			value = previous;
		};
		u.vrPostLoadCompositorHoldState = uint32_t(Hold::Holding);
		checkBlocked();
		u.vrPostLoadCompositorHoldState = uint32_t(Hold::Idle);
		u.deferredVRRenderScaleRequestPending = true;
		checkBlocked();
		u.deferredVRRenderScaleRequestPending = false;
		++tickMs;
		u.ServiceVRPreLoadRenderScaleReadiness();
		Require(!u.requests, "Blocked readiness checks retried on the next frame");
		reject(u.lost, true);
		if (method == Method::kFSR)
			reject(u.fidelityFX.quarantined, true);
		else
			u.fidelityFX.quarantined = true;
		reject(gameLoadStarted, true);
		reject(f.shaderCache.requested, false);
		reject(u.latched, false);
		reject(u.stabilizer, true);
		reject(u.pendingTransition, true);
		reject(u.presentationContract.state, Upscaling::VRRenderScaleTransitionState::Active);
		reject(boot.generation, 0u);
		reject(boot.renderEyeWidth, 66u);
		reject(profile.qualityMode, 3u);
		reject(profile.method, method == Method::kDLSS ? Method::kFSR : Method::kDLSS);
		if (method == Method::kDLSS)
			reject(profile.dlssPreset, 1u);
		u.onPublished = [](Upscaling& owner) {
			auto edit = std::async(std::launch::async, [&] {
				std::unique_lock lock(owner.perfModeRenderTargetRecreateQueueMutex, std::try_to_lock);
				return lock.owns_lock();
			});
			Require(!edit.get(), "User edits could race automatic publication");
		};
		tickMs += VRVendorRelatchPolicy::PreLoadReadiness::kSettleMs;
		u.ServiceVRPreLoadRenderScaleReadiness();
		Require(u.requests == 1 && u.pendingVRRenderScaleRequest && u.pendingVRRenderScaleRequest->method == method &&
					u.pendingVRRenderScaleRequest->qualityMode == profile.qualityMode &&
					u.pendingVRRenderScaleRequest->dlssPreset == profile.dlssPreset,
			"Pre-load readiness changed the configured vendor profile");
	}

	void CheckConfiguredStartupOwnership()
	{
		const auto reject = [](auto invalidate) {
			Fixture f;
			auto& u = f.upscaling;
			BeginConfiguredStartup(u);
			invalidate(u);
			u.BindVRInitialSaveLoadProfile();
			Require(!u.requests && !u.vrStartupRenderScaleActivationEpoch, "Startup claimed an unavailable or already owned target");
		};
		reject([](auto& u) { u.vrPostLoadCompositorHoldRoute = uint32_t(Upscaling::VRPostLoadCompositorHoldRoute::InGameLoad); });
		reject([](auto& u) { u.vrInitialLoadPresentationProtectionActive = false; });
		reject([](auto& u) { u.configuredProfile.renderScaleModeEnabled = false; });
		reject([](auto& u) { u.configuredProfile.qualityMode = 0; });
		reject([](auto& u) { u.loaded = false; });
		reject([](auto&) { globals::shaderCache->requested = false; });
		reject([](auto& u) { u.lost = true; });
		reject([](auto& u) { u.vrPostLoadCompositorHoldLoadingSerial = 0; });
		reject([](auto& u) { ++u.vrPostLoadCompositorHoldLoadingSerial; });
		reject([](auto& u) {
			u.configured = u.configuredProfile.method = Method::kFSR;
			u.fidelityFX.quarantined = true;
		});
		reject([](auto& u) { u.presentationContract.state = Upscaling::VRRenderScaleTransitionState::Applying; });
		reject([](auto& u) { u.stabilizer = true; });
		reject([](auto& u) { u.latched = true; });
		reject([](auto& u) { u.pendingPerfModeRenderTargetRecreate = true; });
		reject([](auto& u) { u.perfModeRenderTargetRecreateInProgress = true; });
		reject([](auto& u) { u.deferredVRRenderScaleRequestPending = true; });
		reject([](auto& u) {
			u.pendingVRRenderScaleRequest = u.configuredProfile;
			u.pendingVRRenderScaleRequest->pending = u.pendingVRRenderScaleRequest->directMenuEdit = true;
			u.pendingVRRenderScaleRequest->transitionEpoch = 5;
		});
		const auto interrupt = [](void (*onPublished)(Upscaling&)) {
			Fixture f;
			auto& u = f.upscaling;
			BeginConfiguredStartup(u);
			u.onPublished = onPublished;
			u.BindVRInitialSaveLoadProfile();
			Require(u.requests == 1 && !u.vrStartupRenderScaleActivationEpoch, "A superseded request retained startup admission");
		};
		interrupt([](Upscaling& u) { u.pendingVRRenderScaleRequest.reset(); });
		interrupt([](Upscaling& u) { ++u.pendingVRRenderScaleRequest->transitionEpoch; });
		interrupt([](Upscaling& u) { ++u.vrPostLoadCompositorHoldLoadingSerial; });
		interrupt([](Upscaling& u) { u.vrPostLoadCompositorHoldLoadingSerial = Fixture::BeginNextLoad(); });
		interrupt([](Upscaling& u) { u.ResetVRPostLoadCompositorHoldLocked(Hold::Idle); });

		Fixture saved;
		auto& u = saved.upscaling;
		BeginConfiguredStartup(u);
		u.vrStartupRenderScaleActivationEpoch = 8;
		u.BindVRInitialSaveLoadProfile();
		Require(!u.requests && u.IsVRStartupRenderScaleRequest(8), "A duplicate notification replaced the startup owner");
		u.vrStartupRenderScaleActivationEpoch = 0;
		u.pendingVRRenderScaleRequest = u.configuredProfile;
		u.pendingVRRenderScaleRequest->pending = true;
		u.pendingVRRenderScaleRequest->transitionEpoch = 7;
		u.BindVRInitialSaveLoadProfile();
		Require(!u.requests && u.IsVRStartupRenderScaleRequest(7), "Saved profile lost its existing startup epoch");
	}

	void CheckStartupRoundTrip(Method method, bool configured = false)
	{
		Fixture fixture(method);
		auto& u = fixture.upscaling;
		if (configured) {
			BeginConfiguredStartup(u);
			u.fidelityFX.quarantined = method == Method::kDLSS;
			u.BindVRInitialSaveLoadProfile();
			Require(u.requests == 1 && u.pendingVRRenderScaleRequest && u.IsVRStartupRenderScaleRequest(4) &&
						ShouldBlockVRRenderScaleBootLatchForPendingWork(u),
				"Configured startup did not reserve a single physical latch");
			const auto& target = *u.pendingVRRenderScaleRequest;
			Require(target.method == method && target.renderScaleModeEnabled && target.qualityMode == 3 &&
						target.dlssPreset == 0 && target.fsr4RuntimeEnabled == (method == Method::kFSR),
				"Startup changed the configured render-scale target");
			u.vrRenderScalePostMutationSerializationEpoch = target.transitionEpoch;
			u.pendingVRRenderScaleRequest.reset();
			u.latched = true;
			u.presentationContract.state = Upscaling::VRRenderScaleTransitionState::Stabilizing;
		}
		Require(u.CanActivateVRRenderScaleDuringStartupGrace(4), "Current startup epoch was not admitted");
		Require(!u.ShouldClearHMDMaskInPhase(Phase::SubmitStageInput), "Ordinary phase gate bypassed startup deferral before proof");
		Require(u.SanitizeInput(0, true, true, 0) && u.inputDeferralBypasses == 1, "Startup proof did not authorize private input sanitation");
		Require(u.lastMaskDispatch.color == &fixture.inputViews[0] && u.lastMaskDispatch.depth == &fixture.depthView &&
					u.lastMaskDispatch.inputWidth == 64 && u.lastMaskDispatch.inputHeight == 48 &&
					u.lastMaskDispatch.outputWidth == 64 && u.lastMaskDispatch.outputHeight == 48 &&
					u.lastMaskDispatch.inputX == 0 && u.lastMaskDispatch.inputY == 0 &&
					u.lastMaskDispatch.outputX == 0 && u.lastMaskDispatch.outputY == 0 && u.lastMaskDispatch.bypass,
			"Startup input dispatched the wrong resources, eye extent or offsets");
		u.RecordVRPostLoadHMDMaskRepair(Phase::SubmitStageInput, 0, &fixture.inputViews[0], &fixture.depthView,
			64, 48, 64, 48, 0, 0, 0, 0, true);
		Require(u.vrPostLoadCompositorHoldSubmitRepair.eyeMaskState == 0 && u.vrReleasedStartupMask.generation == 0,
			"Private input sanitation was counted as accepted compositor output");
		fixture.Release();
		Require(u.vrReleasedStartupMask.transitionEpoch == 4 && u.vrReleasedStartupMask.loadingSerial == fixture.loadingSerial &&
					u.vrReleasedStartupMask.generation == 9 && !u.IsVRInitialLoadPresentationProtectionActive() &&
					u.vrPostLoadCompositorHoldState == uint32_t(Hold::Idle),
			"Actual accepted stereo publication did not preserve the exact startup tuple through hold cleanup");
		Require(!u.CanContinueVRStartupSubmitMasks(), "Stabilizing state was treated as the first Active frame");
		fixture.FirstActiveFrame();
		Require(deferMask && u.CanContinueVRStartupSubmitMasks() && u.ShouldClearHMDMaskInPhase(Phase::SubmitStageInput) &&
					u.ShouldClearHMDMaskInPhase(Phase::SubmitStageOutput) && !u.ShouldClearHMDMaskInPhase(Phase::PerEyeInput) &&
					!u.ShouldClearHMDMaskInPhase(Phase::SubmitStageFoveatedOutput),
			"First Active frame did not retain only the accepted submit-stage input/output masks");
		Require(!u.CanActivateVRRenderScaleDuringStartupGrace(4) && fixture.state.saveLoad && fixture.state.worldLoad,
			"Post-release masking reopened startup activation or changed save/load persistence");
		Require(u.SanitizeInput(1, true, true, 1) && u.lastMaskDispatch.color == &fixture.inputViews[1] &&
					u.lastMaskDispatch.inputX == 64 && !u.lastMaskDispatch.bypass,
			"First Active frame did not dispatch the current right eye through the ordinary phase gate");
		tickMs = 10000;
		Require(u.CanContinueVRStartupSubmitMasks(), "Expired admission budget revoked an already accepted current stereo release");
	}

	void CheckSanitationRejections()
	{
		const auto reject = [](auto invalidate, const char* message) {
			Fixture fixture;
			invalidate(fixture);
			Require(!fixture.upscaling.SanitizeInput(0, true, true, 0) && fixture.upscaling.clearDispatches == 0, message);
			Require(fixture.upscaling.vrReleasedStartupMask.generation == 0, "Rejected input created release evidence");
		};
		reject([](auto&) { tickMs = 6600; }, "Hard-deadline input proof was accepted");
		reject([](auto&) { tickMs = 99; }, "Regressed monotonic clock admitted startup input");
		reject([](auto& f) { f.BeginNextLoad(); }, "New loading serial admitted old startup input");
		reject([](auto& f) { f.BeginNextLoad(false); }, "Open loading menu admitted startup input");
		reject([](auto&) { unresolvedStabilizer = true; }, "Unresolved Stabilizer admitted startup input");
		reject([](auto& f) { ++f.upscaling.presentationContract.targetEpoch; }, "New profile epoch admitted old startup input");
		reject([](auto& f) { ++f.upscaling.perfMode.boot.generation; }, "Replaced generation admitted old startup input");
		reject([](auto& f) { ++f.upscaling.vrIntermediateTextureGeneration; }, "Replaced intermediate textures admitted old startup input");
		reject([](auto& f) { --f.state.lastCompletedWorldRenderFrame; }, "Incomplete current world admitted startup input");
		reject([](auto& f) { ++f.state.saveLoadSafeModeEndFrame; }, "Overlapping save admitted startup input");
		reject([](auto& f) { f.upscaling.vendorReset = true; }, "Pending vendor reset admitted startup input");
		reject([](auto& f) { f.upscaling.postLoadRuntimeResetPending = true; }, "Pending load reset admitted startup input");
		reject([](auto& f) { ++f.depth.desc.Width; }, "Changed depth layout admitted startup input");
		reject([](auto& f) { f.inputViews[0].texture = &f.outputs[0]; }, "Mismatched UAV resource admitted startup input");
		Fixture fixture;
		auto& u = fixture.upscaling;
		Require(!u.SanitizeInput(0, false, false, 0) && !u.SanitizeInput(0, false, true, 1) &&
					!u.SanitizeInput(0, true, true, 2),
			"Missing current or peer producer proof admitted an input");
		Require(u.SanitizeInput(0, false, true, 0), "Proven current eye unnecessarily required peer freshness");
		u.clearSucceeds = false;
		Require(!u.SanitizeInput(0, true, true, 0) && u.vrPostLoadCompositorHoldSubmitRepair.eyeMaskState == 0,
			"Failed GPU clear produced repair evidence");
	}

	void CheckCandidateFailuresAndRepeatedEyes()
	{
		Fixture fixture;
		auto& u = fixture.upscaling;
		fixture.PrepareEye(0);
		for (unsigned repeat = 0; repeat != 4; ++repeat) {
			uint64_t token = 0;
			Require(u.ConsiderCandidate(0, 20, token) && !token, "Repeated left eye escaped the compositor hold");
		}
		Require(u.vrPostLoadCompositorHoldCandidateStableFrameCount == 0, "Repeated eye counted as a stereo frame");
		fixture.PrepareEye(1);
		fixture.RepairOutput(1, false);
		uint64_t token = 0;
		Require(u.ConsiderCandidate(1, 20, token) && u.vrPostLoadCompositorHoldCandidateStableFrameCount == 0,
			"Failed replacement output clear retained old repair evidence");
		fixture.RepairOutput(1);
		Require(u.ConsiderCandidate(1, 20, token, false) && u.vrPostLoadCompositorHoldCandidateStableFrameCount == 0,
			"Successful mask repair without vendor evaluation counted as a candidate");
		Require(u.ConsiderCandidate(1, 20, token) && u.vrPostLoadCompositorHoldCandidateStableFrameCount == 1,
			"Complete repaired pair did not count exactly one frame");
		Require(u.ConsiderCandidate(1, 20, token) && u.vrPostLoadCompositorHoldCandidateStableFrameCount == 1,
			"Repeated stereo candidate advanced frame stability twice");
	}

	void CheckRejectedAndMixedCompositorCycles()
	{
		for (auto result : { vr::VRCompositorError_AlreadySubmitted, vr::VRCompositorError_RequestFailed,
				 vr::VRCompositorError_DoNotHaveFocus, vr::VRCompositorError_InvalidTexture }) {
			Fixture fixture;
			fixture.Schedule();
			const auto token = fixture.Attempt(0, 30);
			fixture.Complete(0, 30, token, result);
			Require(fixture.upscaling.vrReleasedStartupMask.generation == 0 && !fixture.upscaling.CanContinueVRStartupSubmitMasks(),
				"Rejected/AlreadySubmitted call published an accepted startup release");
		}
		Fixture fixture;
		auto& u = fixture.upscaling;
		fixture.Schedule();
		const auto left = fixture.Attempt(0, 30);
		fixture.Complete(0, 30, left);
		fixture.Complete(0, 30, left, vr::VRCompositorError_AlreadySubmitted);
		Require(u.vrReleasedStartupMask.generation == 0 && u.vrPostLoadCompositorReleaseOccupiedEyeMask == 1,
			"Repeated accepted eye counted as its opposite peer");
		const auto right = fixture.Attempt(1, 31);
		fixture.Complete(1, 31, right);
		Require(u.vrReleasedStartupMask.generation == 0, "Eyes from different compositor cycles published stereo release");
		const auto currentLeft = fixture.Attempt(0, 31);
		fixture.Complete(0, 31, currentLeft);
		Require(u.vrReleasedStartupMask.generation == 9, "Matching later-cycle opposite eye could not complete its exact pair");
	}

	void CheckCompositorAdmissionRejections()
	{
		const auto reject = [](auto invalidate, const char* message) {
			Fixture fixture;
			auto& u = fixture.upscaling;
			fixture.PrepareEye(0);
			fixture.PrepareEye(1);
			auto observation = u.Observation(0);
			vr::Texture_t texture{ .handle = &fixture.outputs[0] };
			vr::VRTextureBounds_t bounds{};
			invalidate(fixture, observation, texture, bounds);
			uint64_t token = 0;
			Upscaling::VRPostLoadCompositorKeepaliveSubmission keepalive;
			Require(u.ShouldSuppressVRPostLoadCompositorSubmit(vr::Eye_Left, &texture, &bounds,
						&observation, 20, token, keepalive) &&
						!token && keepalive.IsValid(),
				message);
			Require(u.vrPostLoadCompositorHoldCandidateEyeMaskState == 0 && u.vrReleasedStartupMask.generation == 0,
				"Rejected compositor observation contributed candidate or accepted-release evidence");
		};
		reject([](auto&, auto& o, auto&, auto&) { o.valid = false; }, "Invalid presentation observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { o.eyeIndex = 1; }, "Opposite-eye observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { --o.frame; }, "Previous-frame observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { ++o.transitionEpoch; }, "Foreign transition observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { ++o.contractGeneration; }, "Foreign generation observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { o.method = Method::kFSR; }, "Foreign vendor observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { ++o.inputWidth; }, "Incorrect input dimensions were admitted");
		reject([](auto&, auto& o, auto&, auto&) { ++o.expectedInputWidth; }, "Incorrect expected input dimensions were admitted");
		reject([](auto&, auto& o, auto&, auto&) { ++o.outputHeight; }, "Incorrect output dimensions were admitted");
		reject([](auto&, auto& o, auto&, auto&) { o.loadingOrMenuContext = true; }, "Menu presentation observation was admitted");
		reject([](auto&, auto& o, auto&, auto&) { o.transitionCooldown = true; }, "Cooldown observation was admitted");
		reject([](auto& f, auto&, auto& t, auto&) { t.handle = &f.inputs[0]; }, "Foreign compositor texture was admitted");
		reject([](auto&, auto&, auto&, auto& b) { b.uMax = .5f; }, "Partial output bounds were admitted");
		reject([](auto&, auto&, auto&, auto& b) { b.vMin = std::numeric_limits<float>::quiet_NaN(); }, "Nonfinite output bounds were admitted");
		reject([](auto& f, auto&, auto&, auto&) { ++f.outputs[0].desc.ArraySize; }, "Array output texture was admitted");
		reject([](auto& f, auto&, auto&, auto&) { ++f.outputs[0].desc.MipLevels; }, "Mipmapped output texture was admitted");
		reject([](auto& f, auto&, auto&, auto&) { ++f.outputs[0].desc.SampleDesc.Count; }, "Multisampled output texture was admitted");
		reject([](auto& f, auto&, auto&, auto&) { ++f.upscaling.vrIntermediateColorOut[0]->desc.Format; }, "Mismatched cached output format was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.upscaling.vrIntermediateColorOut[0]->uav = nullptr; }, "Missing output view was admitted");
		reject([](auto& f, auto&, auto&, auto&) { --f.state.lastCompletedWorldRenderFrame; }, "Incomplete current world was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.state.engineIdle = false; }, "Active engine load was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.state.pendingPostLoadRuntimeReset = true; }, "Pending engine reset was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.upscaling.postLoadRuntimeResetPending = true; }, "Pending upscaling reset was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.upscaling.pendingPerfModeRenderTargetRecreate = true; }, "Queued recreation was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.upscaling.perfModeRenderTargetRecreateInProgress = true; }, "Active recreation was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.upscaling.pendingTransition = true; }, "Pending profile transition was admitted");
		reject([](auto& f, auto&, auto&, auto&) { f.upscaling.pendingVRFpsStabilizerSyncFrame = 100; }, "Pending Stabilizer synchronization was admitted");
		reject([](auto&, auto&, auto&, auto&) { unresolvedStabilizer = true; }, "Unresolved Stabilizer synchronization was admitted");
	}

	void CheckAcceptedKeepaliveBoundary()
	{
		Fixture fixture;
		auto& u = fixture.upscaling;
		const vr::VRTextureBounds_t bounds{};
		uint64_t cycle = 20;
		for (unsigned frame = 0; frame < kVRPostLoadCompositorStableStereoFrames; ++frame, ++cycle) {
			for (uint32_t eye = 0; eye < 2; ++eye) {
				const auto scope = u.BeginVRPostLoadCompositorSubmitScope(cycle);
				fixture.PrepareEye(eye);
				const auto observation = u.Observation(eye);
				const vr::Texture_t texture{ .handle = &fixture.outputs[eye] };
				Upscaling::VRPostLoadCompositorKeepaliveSubmission keepalive;
				uint64_t token = 0;
				Require(u.ShouldSuppressVRPostLoadCompositorSubmit(static_cast<vr::EVREye>(eye), &texture, &bounds,
							&observation, cycle, token, keepalive) &&
							!token && keepalive.IsValid(),
					"Stabilizing candidate did not produce its keepalive submission");
				Require(u.CompleteVRPostLoadCompositorSubmit(static_cast<vr::EVREye>(eye), vr::VRCompositorError_None,
							0, keepalive.token, cycle, scope) == Upscaling::VRPostLoadCompositorKeepaliveDisposition::Accepted,
					"Accepted keepalive was not recorded by the production completion handler");
				u.EndVRPostLoadCompositorSubmitScope(scope);
			}
			fixture.Advance();
		}
		Require(u.vrPostLoadCompositorHoldState == uint32_t(Hold::ReleaseScheduled) &&
					u.vrPostLoadCompositorKeepaliveOccupiedEyeMask == 3 && !u.vrReleasedStartupMask.generation,
			"Keepalive completion invented release evidence or lost occupied stereo");
		fixture.PrepareEye(0);
		uint64_t token = 0;
		Require(u.ConsiderCandidate(0, cycle - 1, token) && !token,
			"Vendor release entered a compositor cycle already occupied by accepted black");
		const auto left = fixture.Attempt(0, cycle);
		fixture.Complete(0, cycle, left);
		const auto right = fixture.Attempt(1, cycle);
		fixture.Complete(1, cycle, right);
		Require(u.vrReleasedStartupMask.generation == 9, "Fresh compositor cycle did not release its accepted vendor pair");

		Fixture unavailable;
		unavailable.upscaling.keepaliveSucceeds = false;
		Require(!unavailable.upscaling.ConsiderCandidate(0, 40, token, false) && !token &&
					!unavailable.upscaling.IsVRInitialLoadPresentationProtectionActive() &&
					!unavailable.upscaling.vrReleasedStartupMask.generation,
			"Missing keepalive left a no-submit hold active or published a vendor release");
	}

	void CheckSupersededRelease()
	{
		const auto reject = [](auto replace, const char* message) {
			Fixture fixture;
			fixture.Schedule();
			const auto left = fixture.Attempt(0, 30);
			fixture.Complete(0, 30, left);
			const auto right = fixture.Attempt(1, 30);
			replace(fixture);
			fixture.Complete(1, 30, right);
			Require(fixture.upscaling.vrReleasedStartupMask.generation == 0, message);
		};
		reject([](auto& f) { ++f.upscaling.vrRenderScalePostMutationSerializationEpoch; }, "New physical owner was cleared by an older accepted pair");
		reject([](auto& f) { f.upscaling.vrRenderScaleUnresolvedPhysicalMutationEpoch = 5; }, "Unresolved mutation was cleared by accepted old output");
		reject([](auto& f) {
			const auto nextSerial = f.BeginNextLoad();
			++f.upscaling.vrPostLoadCompositorHoldEpoch;
			f.upscaling.vrPostLoadCompositorHoldLoadingSerial = nextSerial;
		},
			"Old submit token published evidence for a new loading hold");
		Fixture fixture;
		fixture.Schedule();
		const auto left = fixture.Attempt(0, 30);
		fixture.Complete(0, 30, left);
		tickMs = 6600;
		Require(!fixture.upscaling.SanitizeInput(1, true, true, 1), "Expired pending release admitted a fresh vendor input");
		fixture.RepairOutput(1);
		uint64_t token = 0;
		Require(fixture.upscaling.ConsiderCandidate(1, 30, token) && token == 0 && fixture.upscaling.vrReleasedStartupMask.generation == 0,
			"Deadline expiry released an unproven opposite eye");
	}

	void CheckPostReleaseInvalidation()
	{
		const auto reject = [](auto invalidate, const char* message) {
			Fixture fixture;
			fixture.Release();
			fixture.FirstActiveFrame();
			Require(fixture.upscaling.CanContinueVRStartupSubmitMasks(), "Post-release invalidation setup failed");
			invalidate(fixture);
			Require(!fixture.upscaling.CanContinueVRStartupSubmitMasks() &&
						!fixture.upscaling.ShouldClearHMDMaskInPhase(Phase::SubmitStageInput) &&
						!fixture.upscaling.ShouldClearHMDMaskInPhase(Phase::SubmitStageOutput),
				message);
		};
		reject([](auto& f) { f.BeginNextLoad(); }, "New load reused an earlier startup release");
		reject([](auto& f) { ++f.upscaling.presentationContract.targetEpoch; }, "New profile reused an earlier startup release");
		reject([](auto& f) { ++f.upscaling.perfMode.boot.generation; }, "New generation reused an earlier startup release");
		reject([](auto& f) { ++f.upscaling.vrIntermediateTextureGeneration; }, "Replacement outputs reused an earlier startup release");
		reject([](auto& f) { f.upscaling.vrPostLoadCompositorHoldState = uint32_t(Hold::Armed); }, "Rearmed hold used post-release masking");
		reject([](auto& f) { f.upscaling.pendingPerfModeRenderTargetRecreate = true; }, "Pending relatch used post-release masking");
		reject([](auto& f) { f.upscaling.postLoadRuntimeResetPending = true; }, "Pending runtime reset used post-release masking");
		reject([](auto& f) { --f.state.lastCompletedWorldRenderFrame; }, "Unfinished first Active frame used post-release masking");
		reject([](auto& f) { ++f.state.saveLoadSafeModeEndFrame; }, "Overlapping save used post-release masking");
	}
}

int main()
{
	try {
		CheckStartupSizing(Method::kFSR);
		CheckStartupSizing(Method::kDLSS);
		CheckPreLoadReadiness(Method::kFSR);
		CheckPreLoadReadiness(Method::kDLSS);
		CheckConfiguredStartupOwnership();
		CheckStartupRoundTrip(Method::kDLSS, true);
		CheckStartupRoundTrip(Method::kFSR, true);
		CheckStartupRoundTrip(Method::kDLSS);
		CheckStartupRoundTrip(Method::kFSR);
		CheckSanitationRejections();
		CheckCandidateFailuresAndRepeatedEyes();
		CheckRejectedAndMixedCompositorCycles();
		CheckCompositorAdmissionRejections();
		CheckAcceptedKeepaliveBoundary();
		CheckSupersededRelease();
		CheckPostReleaseInvalidation();
		std::puts("Production startup admission, input proof, output repair, stereo release and first Active masks passed");
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
