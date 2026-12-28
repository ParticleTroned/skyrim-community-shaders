#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Deferred.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/Neural.h"
#include "Features/Upscaling/Detail/ProviderSelection.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoadProbe.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRProof.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/Foveation/ExteriorPolicy.h"
#include "Features/Upscaling/MotionSharpeningSettings.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR/StabilizerIntegration.h"
#include "GpuPass.h"
#include "Menu.h"
#include "RE/M/MapMenu.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/NormalizedCoordinates.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	using SubmitFreshnessEyeIdentities =
		std::array<VRSubmitInputReusePolicy::CurrentEyeIdentity, 2>;
	thread_local const SubmitFreshnessEyeIdentities* g_submitFreshnessVendorInputs = nullptr;
	thread_local SubmitFreshnessEyeIdentities g_previousSubmitFreshnessVendorInputs{};

	void RecordSubmitFreshnessVendorAttempt(uint32_t a_eye, Upscaling::UpscaleMethod a_method) noexcept
	{
		if (!g_submitFreshnessVendorInputs || a_eye >= 2)
			return;
		using Work = VRRenderScaleDevBenchBridge::SubmitFreshnessWork;
		VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
			Work::VendorEyeAttempts, static_cast<uint32_t>(a_method));
		const auto& current = (*g_submitFreshnessVendorInputs)[a_eye];
		auto& previous = g_previousSubmitFreshnessVendorInputs[a_eye];
		if (VRSubmitInputReusePolicy::MatchesCurrentEyeIdentity(previous, current)) {
			VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
				Work::VendorEyeRetries, static_cast<uint32_t>(a_method));
		}
		previous = current;
	}
#endif

	VRStereoLayout ResolveVRSideBySideStereoLayout(uint32_t eyeWidth, uint32_t eyeHeight)
	{
		VRStereoLayout layout{};
		if (!eyeWidth || !eyeHeight)
			return layout;

		const uint64_t stereoWidth = static_cast<uint64_t>(eyeWidth) * 2u;
		if (stereoWidth > std::numeric_limits<uint32_t>::max())
			return layout;

		layout.width = static_cast<uint32_t>(stereoWidth);
		layout.height = eyeHeight;
		layout.eyes[0] = { 0u, 0u, eyeWidth, eyeHeight };
		layout.eyes[1] = { eyeWidth, 0u, eyeWidth, eyeHeight };
		return layout;
	}

	bool TextureContainsVREyeRegion(uint32_t textureWidth, uint32_t textureHeight, const VRStereoEyeRegion& region)
	{
		return region.IsValid() && textureWidth >= region.MaxX() && textureHeight >= region.MaxY();
	}

	struct VRSubmitSourceRegion
	{
		D3D11_BOX box{};
		UINT subresource = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t depthOffsetX = 0;
		uint32_t depthOffsetY = 0;
		uint32_t depthWidth = 0;
		uint32_t depthHeight = 0;
		bool valid = false;
		bool matchesExpectedSize = false;
		bool fromOpenVRBounds = false;
	};

	uint32_t GetD3DBoxWidth(const D3D11_BOX& box)
	{
		return box.right > box.left ? box.right - box.left : 0u;
	}

	uint32_t GetD3DBoxHeight(const D3D11_BOX& box)
	{
		return box.bottom > box.top ? box.bottom - box.top : 0u;
	}

	bool TryGetNormalizedVRBounds(const vr::VRTextureBounds_t* inputBounds, float& minU, float& minV, float& maxU, float& maxV)
	{
		if (!inputBounds ||
			!std::isfinite(inputBounds->uMin) ||
			!std::isfinite(inputBounds->uMax) ||
			!std::isfinite(inputBounds->vMin) ||
			!std::isfinite(inputBounds->vMax)) {
			return false;
		}

		minU = std::min(inputBounds->uMin, inputBounds->uMax);
		maxU = std::max(inputBounds->uMin, inputBounds->uMax);
		minV = std::min(inputBounds->vMin, inputBounds->vMax);
		maxV = std::max(inputBounds->vMin, inputBounds->vMax);
		return true;
	}

	bool InputBoundsUseCombinedStereoSpace(const vr::VRTextureBounds_t* inputBounds, uint32_t eyeIndex)
	{
		float minU = 0.0f;
		float minV = 0.0f;
		float maxU = 0.0f;
		float maxV = 0.0f;
		if (!TryGetNormalizedVRBounds(inputBounds, minU, minV, maxU, maxV)) {
			return false;
		}
		(void)minV;
		(void)maxV;
		constexpr float halfEyeEpsilon = 0.001f;
		if (eyeIndex == 0u)
			return maxU <= 0.5f + halfEyeEpsilon;

		return minU >= 0.5f - halfEyeEpsilon;
	}

	bool InputBoundsMatchCombinedStereoEye(
		const vr::VRTextureBounds_t* a_inputBounds,
		uint32_t a_eyeIndex)
	{
		float minU = 0.0f;
		float minV = 0.0f;
		float maxU = 0.0f;
		float maxV = 0.0f;
		if (!TryGetNormalizedVRBounds(a_inputBounds, minU, minV, maxU, maxV))
			return false;

		constexpr float epsilon = 0.001f;
		const float expectedMinU = a_eyeIndex == 0u ? 0.0f : 0.5f;
		const float expectedMaxU = a_eyeIndex == 0u ? 0.5f : 1.0f;
		return std::abs(minU - expectedMinU) <= epsilon &&
		       std::abs(maxU - expectedMaxU) <= epsilon &&
		       std::abs(minV) <= epsilon &&
		       std::abs(maxV - 1.0f) <= epsilon;
	}

	bool InputBoundsCoverFullTexture(const vr::VRTextureBounds_t* inputBounds)
	{
		float minU = 0.0f;
		float minV = 0.0f;
		float maxU = 0.0f;
		float maxV = 0.0f;
		if (!TryGetNormalizedVRBounds(inputBounds, minU, minV, maxU, maxV)) {
			return false;
		}

		constexpr float fullBoundsEpsilon = 0.001f;
		return minU <= fullBoundsEpsilon &&
		       minV <= fullBoundsEpsilon &&
		       maxU >= 1.0f - fullBoundsEpsilon &&
		       maxV >= 1.0f - fullBoundsEpsilon;
	}

	bool InputBoundsMatchFullTexture(const vr::VRTextureBounds_t* a_inputBounds)
	{
		float minU = 0.0f;
		float minV = 0.0f;
		float maxU = 0.0f;
		float maxV = 0.0f;
		if (!TryGetNormalizedVRBounds(a_inputBounds, minU, minV, maxU, maxV))
			return false;

		constexpr float epsilon = 0.001f;
		return std::abs(minU) <= epsilon &&
		       std::abs(minV) <= epsilon &&
		       std::abs(maxU - 1.0f) <= epsilon &&
		       std::abs(maxV - 1.0f) <= epsilon;
	}

	VRSubmitSourceRegion ResolveVRSubmitSourceRegion(
		const D3D11_TEXTURE2D_DESC& sourceDesc,
		uint32_t eyeIndex,
		uint32_t expectedEyeWidth,
		uint32_t expectedEyeHeight,
		const VRStereoLayout& sourceStereoLayout,
		bool sourceUsesCombinedStereoLayout,
		bool inputBoundsUseCombinedStereoSpace,
		const vr::VRTextureBounds_t* inputBounds)
	{
		VRSubmitSourceRegion region{};
		if (!sourceDesc.Width || !sourceDesc.Height || !expectedEyeWidth || !expectedEyeHeight)
			return region;

		const uint32_t baseDepthOffsetX = sourceStereoLayout.eyes[eyeIndex].minX;
		region.depthWidth = expectedEyeWidth;
		region.depthHeight = expectedEyeHeight;
		region.depthOffsetX = baseDepthOffsetX;

		if (sourceDesc.ArraySize > 1) {
			const UINT arraySlice = std::min<UINT>(eyeIndex, sourceDesc.ArraySize - 1);
			region.subresource = D3D11CalcSubresource(0, arraySlice, sourceDesc.MipLevels);
		}

		const bool ignoreFullCombinedStereoBounds =
			sourceUsesCombinedStereoLayout &&
			!inputBoundsUseCombinedStereoSpace &&
			InputBoundsCoverFullTexture(inputBounds);

		if (inputBounds && !ignoreFullCombinedStereoBounds) {
			float minU = 0.0f;
			float minV = 0.0f;
			float maxU = 0.0f;
			float maxV = 0.0f;
			if (!TryGetNormalizedVRBounds(inputBounds, minU, minV, maxU, maxV)) {
				return region;
			}
			const uint32_t left = Util::NormalizedCoordinates::ResolvePixelBoundary(minU, sourceDesc.Width);
			const uint32_t top = Util::NormalizedCoordinates::ResolvePixelBoundary(minV, sourceDesc.Height);
			const uint32_t right = Util::NormalizedCoordinates::ResolvePixelBoundary(maxU, sourceDesc.Width);
			const uint32_t bottom = Util::NormalizedCoordinates::ResolvePixelBoundary(maxV, sourceDesc.Height);
			region.box = {
				left,
				top,
				0,
				right,
				bottom,
				1
			};
			region.fromOpenVRBounds = true;
			if (inputBoundsUseCombinedStereoSpace) {
				const uint32_t depthLeft = Util::NormalizedCoordinates::ResolvePixelBoundary(minU, sourceStereoLayout.width);
				const uint32_t depthTop = Util::NormalizedCoordinates::ResolvePixelBoundary(minV, sourceStereoLayout.height);
				const uint32_t depthRight = Util::NormalizedCoordinates::ResolvePixelBoundary(maxU, sourceStereoLayout.width);
				const uint32_t depthBottom = Util::NormalizedCoordinates::ResolvePixelBoundary(maxV, sourceStereoLayout.height);
				region.depthOffsetX = depthLeft;
				region.depthOffsetY = depthTop;
				region.depthWidth = depthRight > depthLeft ? depthRight - depthLeft : 0u;
				region.depthHeight = depthBottom > depthTop ? depthBottom - depthTop : 0u;
			} else {
				const uint32_t depthLeft = Util::NormalizedCoordinates::ResolvePixelBoundary(minU, expectedEyeWidth);
				const uint32_t depthTop = Util::NormalizedCoordinates::ResolvePixelBoundary(minV, expectedEyeHeight);
				const uint32_t depthRight = Util::NormalizedCoordinates::ResolvePixelBoundary(maxU, expectedEyeWidth);
				const uint32_t depthBottom = Util::NormalizedCoordinates::ResolvePixelBoundary(maxV, expectedEyeHeight);
				region.depthOffsetX = baseDepthOffsetX + depthLeft;
				region.depthOffsetY = depthTop;
				region.depthWidth = depthRight > depthLeft ? depthRight - depthLeft : 0u;
				region.depthHeight = depthBottom > depthTop ? depthBottom - depthTop : 0u;
			}
		} else if (sourceUsesCombinedStereoLayout) {
			region.box = sourceStereoLayout.eyes[eyeIndex].ToClampedD3DBox(sourceDesc.Width, sourceDesc.Height);
			region.depthOffsetX = sourceStereoLayout.eyes[eyeIndex].minX;
		} else {
			region.box = { 0, 0, 0, std::min(expectedEyeWidth, sourceDesc.Width), std::min(expectedEyeHeight, sourceDesc.Height), 1 };
		}

		region.width = GetD3DBoxWidth(region.box);
		region.height = GetD3DBoxHeight(region.box);
		region.valid = region.width != 0 && region.height != 0 && region.depthWidth != 0 && region.depthHeight != 0;
		region.matchesExpectedSize = region.width == expectedEyeWidth && region.height == expectedEyeHeight;
		return region;
	}

	bool SameVRSubmitSourceRegionSignature(
		const VRSubmitSourceRegion& a_left,
		const VRSubmitSourceRegion& a_right)
	{
		return a_left.valid && a_right.valid &&
		       a_left.subresource == a_right.subresource &&
		       a_left.box.left == a_right.box.left &&
		       a_left.box.top == a_right.box.top &&
		       a_left.box.front == a_right.box.front &&
		       a_left.box.right == a_right.box.right &&
		       a_left.box.bottom == a_right.box.bottom &&
		       a_left.box.back == a_right.box.back &&
		       a_left.depthOffsetX == a_right.depthOffsetX &&
		       a_left.depthOffsetY == a_right.depthOffsetY &&
		       a_left.depthWidth == a_right.depthWidth &&
		       a_left.depthHeight == a_right.depthHeight;
	}

	struct VRBoundsInfo
	{
		float uMin = -1.0f;
		float vMin = -1.0f;
		float uMax = -1.0f;
		float vMax = -1.0f;
	};

	VRBoundsInfo BuildVRBoundsInfo(const vr::VRTextureBounds_t* a_bounds)
	{
		VRBoundsInfo info{};
		if (!a_bounds)
			return info;

		info.uMin = a_bounds->uMin;
		info.vMin = a_bounds->vMin;
		info.uMax = a_bounds->uMax;
		info.vMax = a_bounds->vMax;
		return info;
	}
}

// These views are borrowed only while publishing a completed vendor output.
struct Upscaling::PairedSubmit::Publication
{
	const VRSubmitSourceRegion& region;
	const VRSubmitInputFreshnessPolicy::ProducerProof& proof;
	const NeuralRendering::TemporalAdmissionResult& admission;
	const VRSubmitColorContract::Contract& color;
	uint32_t frame;
	uint64_t cycle;
	uint32_t generation;
	UpscaleMethod method;
	uint64_t neuralSettingsKey;
	uint32_t inputWidth;
	uint32_t inputHeight;
	uint32_t outputWidth;
	uint32_t outputHeight;
	bool foveated;
	const VRSubmitInputReusePolicy::CurrentEyeIdentity* identity = nullptr;
	float blendFalloff = FoveatedBlendPolicy::NeutralFalloff;
};

void Upscaling::PairedSubmit::Publish(uint32_t eye, const Publication& input, const VendorPresentation& presentation)
{
	auto& eyeState = eyes_[eye];
	eyeState.inputProof = input.proof;
	eyeState.currentEyeIdentity = input.identity ? *input.identity : VRSubmitInputReusePolicy::CurrentEyeIdentity{};
	eyeState.colorContract = input.color;
	eyeState.temporalAdmissionAdmitted = input.admission.admitted;
	eyeState.retainedWorldFrame = input.admission.retainedWorldFrame;
	eyeState.sourceWorldFrame = input.admission.sourceWorldFrame;
	eyeState.frame = input.frame;
	eyeState.compositorCycle = input.cycle;
	eyeState.generation = input.generation;
	eyeState.method = static_cast<uint32_t>(input.method);
	eyeState.neuralSettingsKey = input.neuralSettingsKey;
	eyeState.usedFoveatedVendorPath = input.foveated;
	eyeState.foveatedBlendFalloff = input.blendFalloff;
	eyeState.presentation = presentation;
	eyeState.inputWidth = input.inputWidth;
	eyeState.inputHeight = input.inputHeight;
	eyeState.outputWidth = input.outputWidth;
	eyeState.outputHeight = input.outputHeight;
	const auto& region = input.region;
	eyeState.sourceSubresource = region.subresource;
	eyeState.sourceBoxLeft = region.box.left;
	eyeState.sourceBoxTop = region.box.top;
	eyeState.sourceBoxRight = region.box.right;
	eyeState.sourceBoxBottom = region.box.bottom;
	eyeState.depthWidth = region.depthWidth;
	eyeState.depthHeight = region.depthHeight;
	eyeState.depthOffsetX = region.depthOffsetX;
	eyeState.depthOffsetY = region.depthOffsetY;
	eyeState.ready = true;
}

void Upscaling::PairedSubmit::ReplayFullEye(uint32_t eye, const SubmitStageVendorEyeState& source, const VendorPresentation& presentation)
{
	auto& replay = eyes_[eye];
	replay = source;
	replay.usedFoveatedVendorPath = false;
	replay.foveatedBlendFalloff = FoveatedBlendPolicy::NeutralFalloff;
	replay.presentation = presentation;
}

bool Upscaling::SubmitVRUpscaledFrame(vr::EVREye a_eye, uint64_t a_compositorCycleToken, const VRSubmitInputFreshnessPolicy::SubmitBoundaryIdentity& a_submitBoundaryIdentity, bool a_vendorResumeCooldownAtCycleStart, const vr::Texture_t* a_inputTexture, const vr::VRTextureBounds_t* a_inputBounds,
	vr::Texture_t& a_outputTexture, vr::VRTextureBounds_t& a_outputBounds, VRRenderScalePresentationObservation& a_presentationObservation)
{
	InvalidatePreparedEyeInputs();
	const uint64_t a_expectedSubmitPairBoundaryToken = a_submitBoundaryIdentity.scopeToken;
	const uint64_t a_matchedSubmitPairBoundaryToken = a_submitBoundaryIdentity.matchedToken;
	const auto a_submitFlags = static_cast<vr::EVRSubmitFlags>(a_submitBoundaryIdentity.submitFlags);
	bool ordinarySaveOutputReady = false;
	bool ordinarySaveInputsReady = false;
	uint32_t ordinarySaveProducerFrame = 0;
	VROrdinarySaveRecovery::Identity ordinarySaveIdentity{};
	const auto finishOrdinarySave = ScopeExit([&]() {
		if (globals::state && globals::state->IsSaveLoadSafeModeActive()) {
			ObserveOrdinarySavePresentation(ordinarySaveProducerFrame, a_compositorCycleToken,
				static_cast<uint32_t>(a_eye), a_submitBoundaryIdentity, ordinarySaveIdentity,
				ordinarySaveInputsReady && ordinarySaveOutputReady);
		}
	});
	a_presentationObservation = {};
	if (a_eye != vr::Eye_Left && a_eye != vr::Eye_Right)
		return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto previousProbeSubmitContext =
		vrLoadPresentationHAMProbeSubmitContext;
	vrLoadPresentationHAMProbeSubmitContext = {
		.compositorCycleToken = a_compositorCycleToken,
		.requestedEyeIndex = a_eye == vr::Eye_Right ? 1u : 0u,
	};
	const auto restoreProbeSubmitContext = ScopeExit([&]() noexcept {
		vrLoadPresentationHAMProbeSubmitContext = previousProbeSubmitContext;
	});
#endif
	if (IsSubmitStageDeviceLost())
		return false;

	auto state = globals::state;
	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	if (!state || !renderer || !context)
		return false;
	const uint32_t eyeIndex = a_eye == vr::Eye_Right ? 1u : 0u;
	const uint32_t currentFrame = state->frameCount;
	const bool neuralSubmitConfigured = IsNeuralRenderingRequested();
	const uint32_t currentSubmitThreadId = GetCurrentThreadId();
	if (neuralSubmitConfigured)
		BeginNeuralCaptureFrame(NeuralStereoRouteRole::Submit, currentFrame, a_compositorCycleToken);
	const auto neuralInsertionPoint = neuralSubmitConfigured ?
	                                      GetLatchedNeuralRenderingInsertionPoint() :
	                                      NeuralRendering::kDefaultInsertionPoint;
	const auto requiresNeuralMenuLayer = [&]() {
		// Empty close tails need no isolation. Gameplay prompts require a late
		// layer only where the render-scale transport can actually supply one.
		return IsKnownGameMenuContextActive() ||
		       (IsVRMenuTransportContractPresent() && IsVRActivationPromptContextActive()) ||
		       (vrMenuFrameTransaction.frame == currentFrame &&
				   (vrMenuFrameTransaction.menuLayerRequired ||
					   vrMenuFrameTransaction.mapLayerRequired ||
					   vrMenuFrameTransaction.recognizedOperations != 0 ||
					   vrMenuFrameTransaction.OwnsPresentationWork()));
	};
	const bool csOverlayOpen = IsCommunityShadersMenuOpen();
	const bool hardMenuBlocked = neuralSubmitConfigured &&
	                             (IsMainMenuContextActive() ||
									 IsVRLoadingPresentationContextActive(state) ||
									 IsSaveLoadTransitionContextActive() ||
									 IsVRLoadingSubmitProtectionContextActive(*this, state));
	const uint64_t neuralMenuQueryEpoch = neuralSubmitConfigured ?
	                                          GetVRLoadingState().MenuQueryEpoch() :
	                                          0;
	const bool replayLateMenuCompositeReady =
		neuralSubmitConfigured &&
		submitStageNeuralStereoState.usedMenuFinalComposite &&
		CanPresentVRMenuCommittedLayer(currentFrame) &&
		vrMenuCommittedLayerGeneration ==
			submitStageNeuralStereoState.menuLayerGeneration;
	const uint64_t replayMenuLayerGeneration =
		replayLateMenuCompositeReady ? vrMenuCommittedLayerGeneration : 0;
	const bool replayMenuContinuityAllowed =
		neuralSubmitConfigured &&
		NeuralRendering::ResolveMenuContinuityAllowed(
			hardMenuBlocked,
			requiresNeuralMenuLayer(),
			replayLateMenuCompositeReady);
	auto neuralTemporalAdmission = neuralSubmitConfigured ? BuildNeuralTemporalAdmission(
																NeuralStereoRouteRole::Submit,
																hardMenuBlocked,
																replayMenuContinuityAllowed) :
	                                                        NeuralRendering::TemporalAdmissionResult{};
	bool routeLateMenuCompositeReady = replayLateMenuCompositeReady;
	bool routeMenuContinuityAllowed = replayMenuContinuityAllowed;
	if (neuralSubmitConfigured)
		PublishNeuralSubmitCycleSnapshot(a_compositorCycleToken, currentFrame);
	if (!a_inputTexture || !a_inputTexture->handle ||
		a_inputTexture->eType != vr::TextureType_DirectX) {
		return false;
	}

	if (submitStageNeuralStereoState.decisionReady &&
		(!neuralSubmitConfigured || submitStageNeuralStereoState.compositorCycle != a_compositorCycleToken)) {
		submitStageNeuralStereoState = {};
	}
	const bool replayLatchedNeuralCycle =
		neuralSubmitConfigured &&
		a_compositorCycleToken != 0 &&
		submitStageNeuralStereoState.IsCycleLatched() &&
		submitStageNeuralStereoState.compositorCycle == a_compositorCycleToken;

	EnsureRuntimeResolutionStateCurrent();
	const auto& resolutionPlan = GetRuntimeResolutionPlan();
	const auto upscaleMethod = resolutionPlan.upscaleMethod;
	if (!IsVendorUpscalingMethod(upscaleMethod))
		return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const uint64_t previousDLSSDevBenchCompositorCycle =
		streamline.SetDLSSDevBenchCompositorCycleContext(a_compositorCycleToken);
	const auto restoreDLSSDevBenchCompositorCycle = ScopeExit([&]() noexcept {
		streamline.SetDLSSDevBenchCompositorCycleContext(
			previousDLSSDevBenchCompositorCycle);
	});
#endif
	const auto upscaleMethodName = magic_enum::enum_name(upscaleMethod);
	const auto transitionSnapshot = GetSubmitStageHotPresentationContract(
		a_compositorCycleToken,
		currentFrame);
	const auto& activeContract = perfMode.GetBootSnapshot();
	const auto* publishedProvider =
		transitionSnapshot.applied.valid &&
				transitionSnapshot.applied.method == upscaleMethod ?
			std::addressof(transitionSnapshot.applied) :
		transitionSnapshot.stable.valid &&
				transitionSnapshot.stable.method == upscaleMethod ?
			std::addressof(transitionSnapshot.stable) :
			nullptr;
	const bool activeRenderScaleContractMatches =
		IsVRRenderScaleModeLatched() &&
		activeContract.valid &&
		activeContract.active &&
		activeContract.method == upscaleMethod;
	const uint32_t activeContractGeneration =
		VRVendorRelatchPolicy::SelectVendorEvaluationGeneration({
			.renderScaleActive = activeRenderScaleContractMatches,
			.publishedProviderMatches =
				publishedProvider &&
				IsVendorUpscalingMethod(publishedProvider->method),
			.renderScaleGeneration = activeContract.generation,
			.publishedProviderGeneration =
				publishedProvider ? publishedProvider->contractGeneration : 0u,
		});
	const uint64_t activeTransitionEpoch =
		transitionSnapshot.applied.valid &&
				transitionSnapshot.applied.contractGeneration == activeContractGeneration ?
			transitionSnapshot.applied.transitionEpoch :
		transitionSnapshot.stable.valid &&
				transitionSnapshot.stable.contractGeneration == activeContractGeneration ?
			transitionSnapshot.stable.transitionEpoch :
			0u;

	const bool fullResolutionNeural = neuralSubmitConfigured &&
	                                  NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), upscaleMethod == UpscaleMethod::kFSR);
	const bool neuralSubmitFrameGenerationActive =
		neuralSubmitConfigured && IsNeuralRenderingFrameGenerationBlocked();
	bool neuralSubmitBaseEligible = false;
	NeuralStereoFallbackReason neuralSubmitAdmissionFallbackReason =
		NeuralStereoFallbackReason::SubmitPresentationGate;
	bool neuralSubmitRoutePublishedThisCall = false;
	bool neuralSubmitRequested = false;
	bool neuralSubmitSourceBatchEligible = false;
	bool neuralSubmitSourceSignatureProven = false;
	std::optional<bool> neuralSubmitColorBuffersHDR;
	auto publishUnreportedNeuralSubmitRoute = ScopeExit([&]() noexcept {
		if (!neuralSubmitConfigured || neuralSubmitRoutePublishedThisCall)
			return;

		try {
			auto fallbackReason = neuralSubmitAdmissionFallbackReason;
			if (!neuralSubmitConfigured)
				fallbackReason = NeuralStereoFallbackReason::NeuralDisabled;
			else if (upscaleMethod != UpscaleMethod::kDLSS && !fullResolutionNeural)
				fallbackReason = NeuralStereoFallbackReason::MethodIneligible;
			else if (!neuralTemporalAdmission.admitted)
				fallbackReason =
					GetNeuralTemporalFallbackReason(neuralTemporalAdmission);
			else if (settings.foveatedPeripheryMaskVisualization)
				fallbackReason = NeuralStereoFallbackReason::MaskVisualization;
			else if (neuralSubmitFrameGenerationActive)
				fallbackReason = NeuralStereoFallbackReason::FrameGeneration;
			else if (IsSubmitStageDeviceLost())
				fallbackReason = NeuralStereoFallbackReason::SubmitDeviceUnavailable;

			const bool notRequested =
				fallbackReason == NeuralStereoFallbackReason::NeuralDisabled ||
				fallbackReason == NeuralStereoFallbackReason::MethodIneligible ||
				fallbackReason == NeuralStereoFallbackReason::MenuContext ||
				fallbackReason == NeuralStereoFallbackReason::SubmitPresentationGate;
			const bool normalDlssExpected =
				fallbackReason == NeuralStereoFallbackReason::MaskVisualization ||
				fallbackReason == NeuralStereoFallbackReason::FrameGeneration ||
				fallbackReason == NeuralStereoFallbackReason::GamePaused ||
				fallbackReason == NeuralStereoFallbackReason::TemporalSourceStale;
			PublishNeuralStereoRouteSnapshot({
				.valid = true,
				.role = NeuralStereoRouteRole::Submit,
				.compositorCycle = a_compositorCycleToken,
				.frame = currentFrame,
				.generation = activeContractGeneration,
				.arrangement = static_cast<uint32_t>(GetNeuralRenderingArrangement()),
				.insertionPoint = static_cast<uint32_t>(neuralInsertionPoint),
				.requested = neuralSubmitConfigured,
				.eligible = neuralSubmitBaseEligible,
				.sourceBatchEligible = neuralSubmitSourceBatchEligible,
				.sourceSignatureProven = neuralSubmitSourceSignatureProven,
				.pairComplete = false,
				.colorBuffersHDRKnown = neuralSubmitColorBuffersHDR.has_value(),
				.colorBuffersHDR = neuralSubmitColorBuffersHDR.value_or(false),
				.hdrRequired = false,
				.frameGenerationActive = neuralSubmitFrameGenerationActive,
				.frameGenerationGatePassed = !neuralSubmitFrameGenerationActive,
				.hardMenuBlocked = hardMenuBlocked,
				.lateMenuCompositeReady = routeLateMenuCompositeReady,
				.csOverlayOpen = csOverlayOpen,
				.menuContinuityAllowed = routeMenuContinuityAllowed,
				.temporalAdmission = neuralTemporalAdmission,
				.disposition = notRequested ?
			                       NeuralStereoPairDisposition::NotRequested :
			                   normalDlssExpected ?
			                       NeuralStereoPairDisposition::NormalDLSSPair :
			                       NeuralStereoPairDisposition::FallbackRequired,
				.fallbackReason = fallbackReason,
			});
		} catch (...) {
			// Submit diagnostics must not affect the compositor fallback path.
		}
	});
	if (IsSubmitStageDeviceLost()) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitDeviceUnavailable;
		return false;
	}
	if (!IsVendorUpscalingMethod(upscaleMethod))
		return false;
	const bool presentationUpscalingActive = IsPresentationUpscalingActive();
	const bool vrRenderScaleMode = resolutionPlan.owner == ResolutionOwner::VRRenderScaleMode;
	const bool mainMenuPresentationContext = IsMainMenuContextActive();
	const bool loadingMenuPresentationContext = IsLoadingMenuContextActive();
	const bool loadingSubmitProtectionContext = IsVRLoadingSubmitProtectionContextActive(*this, state);
	const bool directMenuPresentationFallbackActive =
		vrRenderScaleMode &&
		(mainMenuPresentationContext || loadingMenuPresentationContext || loadingSubmitProtectionContext);
	if (!presentationUpscalingActive && !directMenuPresentationFallbackActive)
		return false;

	auto* sourceTexture = static_cast<ID3D11Texture2D*>(a_inputTexture->handle);
	D3D11_TEXTURE2D_DESC sourceDesc{};
	sourceTexture->GetDesc(&sourceDesc);
	if (neuralSubmitConfigured)
		neuralSubmitColorBuffersHDR = GetDLSSColorResourceHDR(sourceTexture);
	const auto sourceColorContract = ResolveVRSubmitColorContract(sourceDesc.Format, a_inputTexture->eColorSpace);
	if (!IsSupportedVRSubmitPresentationContract(sourceDesc.Format, a_inputTexture->eColorSpace)) {
		static std::atomic_bool loggedUnsupportedPresentationContract{ false };
		if (!loggedUnsupportedPresentationContract.exchange(true, std::memory_order_relaxed)) {
			logger::warn(
				"[VRRenderScale] Submit-stage upscaling skipped for unsupported presentation contract; using the original OpenVR submission. format={} colorSpace={}",
				static_cast<uint32_t>(sourceDesc.Format),
				static_cast<uint32_t>(a_inputTexture->eColorSpace));
		}
		return false;
	}
	if (sourceDesc.SampleDesc.Count != 1) {
		static bool loggedMSAA = false;
		if (!loggedMSAA) {
			logger::warn("[Upscaling] Submit-stage {} skipped because the submitted texture is MSAA.", upscaleMethodName);
			loggedMSAA = true;
		}
		return false;
	}

	BeginVRMenuFinalCompositeFrame(currentFrame);
	if (vrRenderScaleMode &&
		vrMenuFrameTransaction.frame == currentFrame &&
		vrMenuFrameTransaction.presentationDecisionLatched) {
		// Both eyes retain the first decision; only failures of owned UI work
		// can block the vendor path after that decision.
		if (vrMenuFrameTransaction.poisoned && vrMenuFrameTransaction.OwnsPresentationWork()) {
			neuralSubmitAdmissionFallbackReason =
				NeuralStereoFallbackReason::SubmitPresentationGate;
			return false;
		}
	} else if (vrRenderScaleMode && vrMenuFrameTransaction.frame == currentFrame) {
		const bool transactionScopesClosed = AreVRMenuCaptureScopesClosed();
		if (!vrMenuFrameTransaction.poisoned && transactionScopesClosed) {
			if (vrMenuFrameTransaction.mapLayerRequired &&
				!vrMenuFrameTransaction.mapLayerCapture &&
				vrMenuFrameTransaction.mapDisplayEpochs != 0 &&
				!CaptureVRMapMenuLayer(currentFrame)) {
				PoisonVRMenuFrameTransaction("map-layer-capture-failed-before-submit");
			}
			if (!vrMenuFrameTransaction.poisoned &&
				vrMenuFrameTransaction.capturedOperations != 0) {
				// Ordinary/RaceSex consumers and Map's mixed mode-24 epochs finish
				// before the compositor submit. DrawInterface runs later to produce
				// source content for the next consumer frame, so it is not the
				// publication boundary for the current transaction.
				vrMenuFrameTransaction.renderComplete = true;
			}
		}

		// Only captured/suppressed work transfers presentation ownership. A
		// required or poisoned zero-work transaction must leave the active vendor
		// path authoritative instead of turning a diagnostic failure into a blank
		// OpenVR submission.
		const bool transactionExpected = vrMenuFrameTransaction.OwnsPresentationWork();
		const bool requiredLayerMissing =
			(vrMenuFrameTransaction.menuLayerRequired || vrMenuFrameTransaction.mapLayerRequired) &&
			vrMenuFrameTransaction.capturedOperations == 0;
		if (transactionExpected) {
			if (requiredLayerMissing)
				PoisonVRMenuFrameTransaction("required-menu-layer-missing-before-submit");
			else if (!transactionScopesClosed)
				PoisonVRMenuFrameTransaction("menu-render-scope-open-at-submit");
			else if (!vrMenuFrameTransaction.renderComplete)
				PoisonVRMenuFrameTransaction("menu-transaction-incomplete-at-submit");

			if (vrMenuFrameTransaction.poisoned) {
				vrMenuFrameTransaction.presentationDecisionLatched = true;
				vrMenuFrameTransaction.presentationMenuAttempt = true;
				vrMenuFrameTransaction.presentationStarted = true;
				return false;
			}
		}
		if (vrMenuFrameTransaction.capturedOperations != 0 && !SealVRMenuFrameTransaction(currentFrame)) {
			vrMenuFrameTransaction.presentationDecisionLatched = true;
			vrMenuFrameTransaction.presentationMenuAttempt = true;
			vrMenuFrameTransaction.presentationStarted = true;
			return false;
		}
	}
	if (IsVRNativeLayoutSubmitProtectedRenderTargetTexture(sourceTexture))
		return false;

	const bool presentationRenderTarget = IsVRPresentationRenderTargetTexture(sourceTexture);
	const bool currentMenuPresentationContext = IsVRMenuPresentationContextActive();
	const bool directMenuPresentationContext =
		mainMenuPresentationContext ||
		loadingMenuPresentationContext || loadingSubmitProtectionContext;
	const bool submitPresentationContext =
		directMenuPresentationContext ||
		presentationRenderTarget;
	const bool communityShadersMenuOpen = IsCommunityShadersMenuOpen();
	const bool foveatedMaskVisualizationPreview =
		IsFoveatedMaskVisualizationEnabled(upscaleMethod) && !submitPresentationContext;
	const bool liveSceneMenuPause =
		globals::game::isVR &&
		(currentMenuPresentationContext || communityShadersMenuOpen);
	const bool menuTextProtectionContext =
		liveSceneMenuPause ||
		resolutionPlan.knownMenuContextActive ||
		resolutionPlan.menuContextActive ||
		IsVRActivationPromptContextActive();
	const bool menuDecisionAlreadyLatched =
		vrMenuFrameTransaction.frame == currentFrame && vrMenuFrameTransaction.presentationDecisionLatched;
	bool lateMenuCompositeReady =
		vrRenderScaleMode &&
		!presentationRenderTarget &&
		(menuDecisionAlreadyLatched ? vrMenuFrameTransaction.presentationMenuTextProtectionContext : menuTextProtectionContext) &&
		CanPresentVRMenuCommittedLayer(currentFrame);
	uint64_t submitStageMenuLayerGeneration =
		lateMenuCompositeReady ? vrMenuCommittedLayerGeneration : 0;
	const bool menuContinuityAllowed =
		neuralSubmitConfigured &&
		NeuralRendering::ResolveMenuContinuityAllowed(
			hardMenuBlocked,
			requiresNeuralMenuLayer(),
			lateMenuCompositeReady);
	const NeuralRendering::TemporalAdmissionInputs submitTemporalMenuPolicy{
		.menuContextActive = hardMenuBlocked,
		.pausedContinuityAllowed = menuContinuityAllowed,
	};
	neuralTemporalAdmission = neuralSubmitConfigured ? BuildNeuralTemporalAdmission(
														   NeuralStereoRouteRole::Submit,
														   submitTemporalMenuPolicy.menuContextActive,
														   submitTemporalMenuPolicy.pausedContinuityAllowed) :
	                                                   NeuralRendering::TemporalAdmissionResult{};
	if (neuralSubmitConfigured)
		ObserveNeuralTemporalAdmission(
			NeuralStereoRouteRole::Submit, neuralTemporalAdmission);
	routeLateMenuCompositeReady = lateMenuCompositeReady;
	routeMenuContinuityAllowed = menuContinuityAllowed;
	neuralSubmitBaseEligible =
		neuralSubmitConfigured &&
		(upscaleMethod == UpscaleMethod::kDLSS || fullResolutionNeural) &&
		neuralTemporalAdmission.admitted &&
		menuContinuityAllowed &&
		!settings.foveatedPeripheryMaskVisualization &&
		!neuralSubmitFrameGenerationActive &&
		!IsNeuralRenderingInsertionTransitionBlocked();
	bool menuPresentationAttempt = false;
	bool menuPresentationSucceeded = false;
	if (vrRenderScaleMode && vrMenuFrameTransaction.frame == currentFrame) {
		menuPresentationAttempt =
			VRVendorRelatchPolicy::ResolveMenuPresentationAttempt(
				vrMenuFrameTransaction.presentationDecisionLatched,
				vrMenuFrameTransaction.presentationMenuAttempt,
				vrMenuFrameTransaction.sealed,
				vrMenuFrameTransaction.OwnsPresentationWork());
		if (!vrMenuFrameTransaction.presentationDecisionLatched) {
			vrMenuFrameTransaction.presentationDecisionLatched = true;
			vrMenuFrameTransaction.presentationMenuAttempt =
				menuPresentationAttempt;
			vrMenuFrameTransaction.presentationMenuTextProtectionContext =
				menuTextProtectionContext;
			vrMenuFrameTransaction.presentationCommunityShadersMenuOpen =
				communityShadersMenuOpen;
			vrMenuFrameTransaction.presentationSceneMenuPause = liveSceneMenuPause;
		}
		if (menuPresentationAttempt &&
			!vrMenuFrameTransaction.presentationStarted) {
			vrMenuFrameTransaction.presentationStarted = true;
		}
	}
	auto poisonFailedMenuPresentation = ScopeExit([&]() {
		if (menuPresentationAttempt && !menuPresentationSucceeded)
			PoisonVRMenuFrameTransaction("menu-eye-presentation-failed");
	});

	const auto screenSize = state->screenSize;
	uint32_t eyeWidthOut = 0;
	uint32_t eyeHeightOut = 0;
	uint32_t eyeWidthIn = 0;
	uint32_t eyeHeightIn = 0;
	Texture2D* presentationEyeOutputs[2]{};
	if (vrRenderScaleMode) {
		eyeWidthOut = std::max<uint32_t>(1u, ClampPositiveDimension(resolutionPlan.finalOutputSize.x) / 2u);
		eyeHeightOut = ClampPositiveDimension(resolutionPlan.finalOutputSize.y);
		eyeWidthIn = std::max<uint32_t>(1u, ClampPositiveDimension(resolutionPlan.engineRenderSize.x) / 2u);
		eyeHeightIn = ClampPositiveDimension(resolutionPlan.engineRenderSize.y);
	} else {
		const auto dynamicRenderSize = Util::ConvertToDynamic(screenSize, true);
		eyeWidthOut = static_cast<uint32_t>(screenSize.x / 2.0f);
		eyeHeightOut = static_cast<uint32_t>(screenSize.y);
		eyeWidthIn = static_cast<uint32_t>(dynamicRenderSize.x / 2.0f);
		eyeHeightIn = static_cast<uint32_t>(dynamicRenderSize.y);
	}
	if (!eyeWidthIn || !eyeHeightIn || !eyeWidthOut || !eyeHeightOut) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitSourceContractRejected;
		return false;
	}
	const auto outputStereoLayout = ResolveVRSideBySideStereoLayout(eyeWidthOut, eyeHeightOut);
	if (!outputStereoLayout.IsValid()) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitSourceContractRejected;
		return false;
	}
	const bool presentationSourceHasFullArrayEye =
		presentationRenderTarget &&
		sourceDesc.ArraySize > 1 &&
		sourceDesc.Width >= eyeWidthOut &&
		sourceDesc.Height >= eyeHeightOut;
	const bool presentationSourceHasFullCombinedStereo =
		presentationRenderTarget &&
		sourceDesc.ArraySize == 1 &&
		TextureContainsVREyeRegion(sourceDesc.Width, sourceDesc.Height, outputStereoLayout.eyes[1]);
	const bool presentationSourceHasFullSingleEye =
		presentationRenderTarget &&
		sourceDesc.ArraySize == 1 &&
		sourceDesc.Width >= eyeWidthOut &&
		sourceDesc.Height >= eyeHeightOut &&
		!presentationSourceHasFullCombinedStereo;
	const bool presentationSourceHasFullOutputSize =
		presentationSourceHasFullArrayEye ||
		presentationSourceHasFullCombinedStereo ||
		presentationSourceHasFullSingleEye;
	const uint32_t sourceEyeWidthIn = presentationSourceHasFullOutputSize ? eyeWidthOut : eyeWidthIn;
	const uint32_t sourceEyeHeightIn = presentationSourceHasFullOutputSize ? eyeHeightOut : eyeHeightIn;
	if (!sourceEyeWidthIn || !sourceEyeHeightIn) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitSourceContractRejected;
		return false;
	}
	const auto sourceStereoLayout = ResolveVRSideBySideStereoLayout(sourceEyeWidthIn, sourceEyeHeightIn);
	if (!sourceStereoLayout.IsValid()) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitSourceContractRejected;
		return false;
	}
	const bool sourceUsesCombinedStereoLayout =
		sourceDesc.ArraySize == 1 &&
		TextureContainsVREyeRegion(sourceDesc.Width, sourceDesc.Height, sourceStereoLayout.eyes[1]);
	const bool inputBoundsUseCombinedStereoSpace =
		sourceUsesCombinedStereoLayout &&
		InputBoundsUseCombinedStereoSpace(a_inputBounds, eyeIndex);
	const auto sourceRegion = ResolveVRSubmitSourceRegion(
		sourceDesc,
		eyeIndex,
		sourceEyeWidthIn,
		sourceEyeHeightIn,
		sourceStereoLayout,
		sourceUsesCombinedStereoLayout,
		inputBoundsUseCombinedStereoSpace,
		a_inputBounds);
	const auto makePresentationObservation = [&](uint32_t a_eyeIndex, VRRenderScalePresentationPath a_path,
												 uint32_t a_inputWidth, uint32_t a_inputHeight,
												 uint32_t a_expectedInputWidth, uint32_t a_expectedInputHeight,
												 bool a_loadingOrMenuContext, bool a_transitionCooldown) {
		VRRenderScalePresentationObservation observation{};
		observation.valid = true;
		observation.path = a_path;
		observation.eyeIndex = a_eyeIndex;
		observation.frame = std::max(currentFrame, 1u);
		observation.compositorCycleToken = a_compositorCycleToken;
		observation.transitionEpoch = activeTransitionEpoch;
		observation.contractGeneration = activeContractGeneration;
		observation.method = upscaleMethod;
		observation.inputWidth = a_inputWidth;
		observation.inputHeight = a_inputHeight;
		observation.expectedInputWidth = a_expectedInputWidth;
		observation.expectedInputHeight = a_expectedInputHeight;
		observation.outputWidth = eyeWidthOut;
		observation.outputHeight = eyeHeightOut;
		observation.loadingOrMenuContext = a_loadingOrMenuContext;
		observation.transitionCooldown = a_transitionCooldown;
		return observation;
	};
	const auto setPresentationObservation = [&](VRRenderScalePresentationPath a_path,
												uint32_t a_inputWidth, uint32_t a_inputHeight,
												uint32_t a_expectedInputWidth, uint32_t a_expectedInputHeight,
												bool a_loadingOrMenuContext, bool a_transitionCooldown) {
		a_presentationObservation = makePresentationObservation(eyeIndex, a_path,
			a_inputWidth, a_inputHeight, a_expectedInputWidth, a_expectedInputHeight,
			a_loadingOrMenuContext, a_transitionCooldown);
	};
	const auto stampRetainedNeuralObservation = [&]() {
		a_presentationObservation.retainedNeuralPair = true;
		a_presentationObservation.retainedNeuralCompositorCycleToken = a_compositorCycleToken;
		a_presentationObservation.retainedNeuralSettingsKey = submitStageNeuralStereoState.settingsKey;
		a_presentationObservation.retainedNeuralSubmitSourceProof = submitStageNeuralStereoState.submitSourceProof;
	};
	const SubmitStageRuntimeFSRStereoState* submitStageFSRBatch = nullptr;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto captureSubmitStageVendorDispatchEvidence =
		[&](VendorPresentation& output) {
			output.vendorBackend = VRRenderScaleBackendKind::None;
			output.vendorDispatchFrame = 0;
			output.vendorDispatchSerial = 0;
			output.vendorRuntimeFallback = false;
			if (upscaleMethod == UpscaleMethod::kDLSS) {
				if (!streamline.IsDLSSRuntimeReady() ||
					!streamline.HasCompleteVRDLSSViewportResources()) {
					return;
				}
				output.vendorBackend = VRRenderScaleBackendKind::DLSS;
				const auto* temporalSnapshot = GetSubmitTemporalSnapshotForDispatch();
				output.vendorDispatchFrame = std::max(temporalSnapshot ? temporalSnapshot->key.frame : currentFrame, 1u);
				return;
			}
			if (upscaleMethod != UpscaleMethod::kFSR)
				return;

			const auto dispatch =
				submitStageFSRBatch ? submitStageFSRBatch->dispatchProof : fidelityFX.GetRuntimeUpscalerDispatchSnapshotForRenderThread();
			const auto backend =
				GetVRRenderScaleBackendFromFSRDispatchPath(dispatch.path);
			if (!VRSubmitStereoBatch::IsValidDispatchProof(dispatch) ||
				(submitStageFSRBatch ? !submitStageFSRBatch->HasValidDispatchProof() : dispatch.frame != std::max(currentFrame, 1u)) ||
				backend == VRRenderScaleBackendKind::None ||
				!fidelityFX.IsRuntimeUpscalerDispatchProofUsable(dispatch.path)) {
				return;
			}

			output.vendorBackend = backend;
			output.vendorDispatchFrame = dispatch.frame;
			output.vendorDispatchSerial = dispatch.serial;
			output.vendorRuntimeFallback =
				dispatch.path ==
				FidelityFX::RuntimeUpscalerFramePath::kHostFsr31Fallback;
		};
	const auto applySubmitStageVendorDispatchEvidence =
		[&](const VendorPresentation& output) {
			a_presentationObservation.vendorBackend = VRRenderScaleBackendKind::None;
			a_presentationObservation.vendorDispatchFrame = 0;
			a_presentationObservation.vendorDispatchSerial = 0;
			a_presentationObservation.vendorRuntimeFallback = false;
			if (output.vendorBackend == VRRenderScaleBackendKind::DLSS) {
				if (!streamline.IsDLSSRuntimeReady() ||
					!streamline.HasCompleteVRDLSSViewportResources()) {
					return;
				}
			} else if (upscaleMethod == UpscaleMethod::kFSR) {
				const auto dispatchPath =
					output.vendorRuntimeFallback ?
						FidelityFX::RuntimeUpscalerFramePath::kHostFsr31Fallback :
					output.vendorBackend == VRRenderScaleBackendKind::FSR4Runtime ?
						FidelityFX::RuntimeUpscalerFramePath::kRuntimeFsr4 :
					output.vendorBackend == VRRenderScaleBackendKind::FSRRuntime ?
						FidelityFX::RuntimeUpscalerFramePath::kRuntimeFsr31 :
					output.vendorBackend == VRRenderScaleBackendKind::FSRHost ?
						FidelityFX::RuntimeUpscalerFramePath::kHostFsr31 :
						FidelityFX::RuntimeUpscalerFramePath::kInactive;
				if (!fidelityFX.IsRuntimeUpscalerDispatchProofUsable(dispatchPath))
					return;
			} else {
				return;
			}
			a_presentationObservation.vendorBackend = output.vendorBackend;
			a_presentationObservation.vendorDispatchFrame =
				output.vendorDispatchFrame;
			a_presentationObservation.vendorDispatchSerial =
				output.vendorDispatchSerial;
			a_presentationObservation.vendorRuntimeFallback =
				output.vendorRuntimeFallback;
		};
#endif
	const auto setVendorPresentationObservation =
		[&]([[maybe_unused]] const SubmitStageVendorEyeState& a_eyeState) {
			setPresentationObservation(
				VRRenderScalePresentationPath::VendorEvaluated,
				eyeWidthIn,
				eyeHeightIn,
				eyeWidthIn,
				eyeHeightIn,
				false,
				false);
#ifdef DEVBENCH_BRIDGE_ENABLED
			applySubmitStageVendorDispatchEvidence(a_eyeState.presentation);
#endif
		};
	if (!sourceRegion.valid) {
		if (vrRenderScaleMode) {
			setPresentationObservation(
				VRRenderScalePresentationPath::BoundsMismatchOriginalFallback,
				sourceRegion.width,
				sourceRegion.height,
				sourceEyeWidthIn,
				sourceEyeHeightIn,
				submitPresentationContext || currentMenuPresentationContext || resolutionPlan.knownMenuContextActive || resolutionPlan.menuContextActive,
				false);
		}
		static bool loggedInvalidSourceRegion = false;
		if (!loggedInvalidSourceRegion) {
			const auto inputBounds = BuildVRBoundsInfo(a_inputBounds);
			logger::warn(
				"[Upscaling] Submit-stage {} skipped because the submit source region is empty or invalid. eye={} source={}x{} bounds=({:.4f},{:.4f})->({:.4f},{:.4f}) expected={}x{}",
				upscaleMethodName,
				eyeIndex,
				sourceDesc.Width,
				sourceDesc.Height,
				inputBounds.uMin,
				inputBounds.vMin,
				inputBounds.uMax,
				inputBounds.vMax,
				sourceEyeWidthIn,
				sourceEyeHeightIn);
			loggedInvalidSourceRegion = true;
		}
		return false;
	}
	const bool submitBoundsMismatch = vrRenderScaleMode && !sourceRegion.matchesExpectedSize;
	if (submitBoundsMismatch) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitSourceContractRejected;
		setPresentationObservation(
			VRRenderScalePresentationPath::BoundsMismatchOriginalFallback,
			sourceRegion.width,
			sourceRegion.height,
			sourceEyeWidthIn,
			sourceEyeHeightIn,
			submitPresentationContext || currentMenuPresentationContext || resolutionPlan.knownMenuContextActive || resolutionPlan.menuContextActive,
			false);
		const bool startupOrMenuProtectionContext = IsVRLoadingPresentationContextActive(state);
		const bool submitBoundsGameplayMismatch =
			!submitPresentationContext &&
			!currentMenuPresentationContext &&
			!liveSceneMenuPause &&
			!resolutionPlan.knownMenuContextActive &&
			!resolutionPlan.menuContextActive &&
			!resolutionPlan.loadingMenuActive &&
			!startupOrMenuProtectionContext;
		if (submitBoundsGameplayMismatch) {
			const uint32_t memoryReliefEndFrame = vrRenderScaleMemoryReliefEndFrame.load(std::memory_order_acquire);
			const uint32_t dlssRapidGuardEndFrame = vrDLSSRapidTransitionGuardEndFrame.load(std::memory_order_acquire);
			const bool rapidTransitionPressureActive =
				(memoryReliefEndFrame != 0 && currentFrame <= memoryReliefEndFrame) ||
				(dlssRapidGuardEndFrame != 0 && currentFrame <= dlssRapidGuardEndFrame);
			const bool displaySizedSubmitDuringPressure =
				sourceRegion.width == eyeWidthOut &&
				sourceRegion.height == eyeHeightOut &&
				sourceEyeWidthIn == eyeWidthIn &&
				sourceEyeHeightIn == eyeHeightIn &&
				(eyeWidthOut != eyeWidthIn || eyeHeightOut != eyeHeightIn) &&
				rapidTransitionPressureActive;
			RecordSubmitStageBoundsFallback(
				upscaleMethod,
				currentFrame,
				activeContractGeneration,
				sourceRegion.width,
				sourceRegion.height,
				sourceEyeWidthIn,
				sourceEyeHeightIn);
			ServiceSubmitStageBoundsFallbackWatchdog(
				VRVendorRelatchPolicy::ShouldForceSubmitBoundsRecovery({
					.displaySizedSubmitDuringPressure = displaySizedSubmitDuringPressure,
					.startupDirectHandoffActive =
						vrStartupRenderScaleDirectHandoffActive.load(
							std::memory_order_acquire),
				}));
		} else {
			ClearSubmitStageBoundsFallbackWatchdog();
		}
		ClearSubmitStageVendorResumeStability();

		static std::atomic_bool loggedGameplayBoundsBypass{ false };
		static std::atomic_bool loggedPresentationBoundsBypass{ false };
		auto* loggedBoundsBypass = submitBoundsGameplayMismatch ? &loggedGameplayBoundsBypass : &loggedPresentationBoundsBypass;
		if (!loggedBoundsBypass->exchange(true, std::memory_order_relaxed)) {
			logger::warn(
				"[VRRenderScale] Submit-stage {} bypassed render-scale presentation for non-standard {} submit bounds. eye={} source={}x{} actual={}x{} expected={}x{} openVRBounds={}",
				upscaleMethodName,
				submitBoundsGameplayMismatch ? "gameplay" : "presentation",
				eyeIndex,
				sourceDesc.Width,
				sourceDesc.Height,
				sourceRegion.width,
				sourceRegion.height,
				sourceEyeWidthIn,
				sourceEyeHeightIn,
				BoolText(sourceRegion.fromOpenVRBounds));
		}
		return false;
	}
	const bool transitionProtectionActive = IsVRTransitionPresentationProtectionActive(*this, state);
	const bool stabilizerDoorHandoffPresentationReady =
		!presentationRenderTarget &&
		IsAppliedVRFpsStabilizerDoorHandoffReadyForPresentation(
			*this,
			transitionSnapshot,
			upscaleMethod,
			activeContractGeneration);
	bool transitionPresentationCooldown = false;
	const uint32_t vendorResumeFrame = submitStageVendorResumeFrame.load(std::memory_order_acquire);
	if (vrRenderScaleMode &&
		(a_vendorResumeCooldownAtCycleStart || vendorResumeFrame != 0)) {
		transitionPresentationCooldown = true;
	}
	if (vrRenderScaleMode && activeContract.valid && !activeContract.submitStageVendorAllowed)
		transitionPresentationCooldown = true;
	const bool presentationContextRequiresStretch =
		vrRenderScaleMode &&
		(submitPresentationContext &&
			!stabilizerDoorHandoffPresentationReady);
	auto computePresentationOnly = [&]() {
		// The resolved PostLoadSync contract owns gameplay presentation even when
		// a derived loading/menu flag outlives the door. Real menus are excluded by
		// IsAppliedVRFpsStabilizerDoorHandoffReadyForPresentation.
		return vrRenderScaleMode &&
		       (transitionPresentationCooldown ||
				   presentationContextRequiresStretch);
	};
	// Before an inactive post-load activation, OpenVR continues receiving Skyrim's
	// accepted full-resolution submit. Once the Render Scale contract is active, this
	// presentation-only path uses the existing full-resolution stretch until the
	// vendor contract is promotable. Do not replay a separately captured startup
	// surface here: a valid D3D texture can still contain a transient HAM frame.
	bool presentationOnly = computePresentationOnly();
	bool vendorLifecycleMutationDeferred = ShouldDeferVRVendorLifecycleMutation();
	VRExistingVendorProviderSnapshot existingVendorProvider{};
	bool exactExistingProviderReady = false;
	if (vendorLifecycleMutationDeferred) {
		existingVendorProvider = GetExistingVRVendorProviderSnapshot();
		const uint32_t existingProviderGeneration =
			existingVendorProvider.valid ?
				existingVendorProvider.contractGeneration :
				activeContractGeneration;
		exactExistingProviderReady =
			CanDispatchExistingVRVendorEvaluation(
				upscaleMethod,
				existingVendorProvider) &&
			AreExistingVRSubmitVendorResourcesCompatible(
				upscaleMethod,
				existingVendorProvider,
				sourceEyeWidthIn,
				sourceEyeHeightIn,
				eyeWidthOut,
				eyeHeightOut,
				sourceTexture,
				REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture),
				reactiveMaskTexture ? reactiveMaskTexture->resource.get() : nullptr,
				transparencyCompositionMaskTexture ? transparencyCompositionMaskTexture->resource.get() : nullptr,
				existingProviderGeneration);
	}
	const auto deferredDispatchAction =
		VRVendorRelatchPolicy::SelectDeferredDispatchAction({
			.mutationDeferred = vendorLifecycleMutationDeferred,
			.physicalMutationStarted =
				perfModeRenderTargetRecreateInProgress.load(
					std::memory_order_acquire) ||
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_acquire) != 0,
			.hardFailure = IsSubmitStageDeviceLost(),
			.exactProviderReady = exactExistingProviderReady,
			// Completed outputs are frame-scoped and mutable; none currently has
			// the cross-frame ownership proof required by this disposition.
			.completedOutputReady = false,
		});
	if (deferredDispatchAction ==
			VRVendorRelatchPolicy::DeferredDispatchAction::FailClosed ||
		deferredDispatchAction ==
			VRVendorRelatchPolicy::DeferredDispatchAction::ReuseCompletedOutput) {
		// No completed submit-stage output currently has cross-frame immutable
		// ownership. Keep that policy outcome fail-closed until one does.
		return false;
	}
	if (deferredDispatchAction ==
			VRVendorRelatchPolicy::DeferredDispatchAction::EvaluateExisting &&
		vendorLifecycleMutationDeferred && exactExistingProviderReady) {
		// Replacement admission does not own presentation before creator entry.
		// Preserve only real menu/loading fallback requirements here.
		presentationOnly = presentationContextRequiresStretch;
	} else if (deferredDispatchAction ==
			   VRVendorRelatchPolicy::DeferredDispatchAction::PresentationStretch) {
		presentationOnly = true;
	}
	bool useAuthoritativeDLSSProfile =
		vendorLifecycleMutationDeferred &&
		existingVendorProvider.valid &&
		existingVendorProvider.method == UpscaleMethod::kDLSS;
	uint32_t authoritativeDLSSQualityMode =
		useAuthoritativeDLSSProfile ? existingVendorProvider.qualityMode : 0u;
	uint32_t authoritativeDLSSPreset =
		useAuthoritativeDLSSProfile ? existingVendorProvider.dlssPreset : kDLSSPresetK;
	if (!VRSubmitColorContract::IsVendorSupported(sourceColorContract)) {
		presentationOnly = true;
		RequestHistoryReset();
	}
	if (foveatedMaskVisualizationPreview) {
		presentationOnly = true;
		RequestHistoryReset();
	}
	if (a_compositorCycleToken != 0) {
		const uint32_t methodValue = static_cast<uint32_t>(upscaleMethod);
		if (submitStageVendorAdmissionCycle != a_compositorCycleToken) {
			submitStageVendorAdmissionCycle = a_compositorCycleToken;
			submitStageVendorAdmissionGeneration = activeContractGeneration;
			submitStageVendorAdmissionMethod = methodValue;
			submitStageVendorAdmissionColorContract = sourceColorContract;
			submitStageVendorAdmissionPresentationOnly = presentationOnly;
			submitStageVendorAdmissionExactProviderReady =
				vendorLifecycleMutationDeferred &&
				exactExistingProviderReady;
			submitStageVendorAdmissionAuthoritativeDLSSProfile =
				useAuthoritativeDLSSProfile;
			submitStageVendorAdmissionDLSSQualityMode =
				authoritativeDLSSQualityMode;
			submitStageVendorAdmissionDLSSPreset =
				authoritativeDLSSPreset;
			submitStageVendorAdmissionFrame = currentFrame;
			submitStageVendorAdmissionEyeMask = 0;
		} else {
			// Both eyes in one compositor cycle must use the same provider or the
			// same fallback, even if a loading edge arrives between submissions.
			// The token is authoritative: never establish a second admission when
			// a physical method/generation unexpectedly changes between its eyes.
			if (submitStageVendorAdmissionColorContract != sourceColorContract ||
				!VRVendorRelatchPolicy::IsSameStereoDispatchContract(
					submitStageVendorAdmissionGeneration,
					activeContractGeneration,
					submitStageVendorAdmissionMethod,
					methodValue)) {
				// A compositor cycle cannot span physical generations. The first eye
				// has already committed its identity, so fail the peer eye closed.
				RequestHistoryReset();
				submitStageVendorAdmissionExactProviderReady = false;
				return false;
			}
			presentationOnly = submitStageVendorAdmissionPresentationOnly;
			useAuthoritativeDLSSProfile =
				submitStageVendorAdmissionAuthoritativeDLSSProfile;
			if (submitStageVendorAdmissionExactProviderReady) {
				vendorLifecycleMutationDeferred = true;
				exactExistingProviderReady = true;
			}
			authoritativeDLSSQualityMode =
				submitStageVendorAdmissionDLSSQualityMode;
			authoritativeDLSSPreset =
				submitStageVendorAdmissionDLSSPreset;
		}
	} else {
		submitStageVendorAdmissionFrame = currentFrame;
	}
	// Revoked save proof must downgrade cached admission for the remaining eye and retries.
	if (ShouldReuseOrdinarySaveResources() && !CanResumeOrdinarySavePresentation()) {
		presentationOnly = true;
		if (a_compositorCycleToken != 0)
			submitStageVendorAdmissionPresentationOnly = true;
	}
	if (vrRenderScaleRelatchDrainEpoch.load(std::memory_order_acquire) != 0) {
		presentationOnly = true;
		exactExistingProviderReady = false;
		vendorLifecycleMutationDeferred = true;
	}
	const bool admittedExistingVendorProvider =
		vendorLifecycleMutationDeferred &&
		exactExistingProviderReady;
	const auto applyAuthoritativeDLSSProfile =
		[&](VendorEyeDispatchParams& a_params) {
			if (!useAuthoritativeDLSSProfile)
				return;

			a_params.useAuthoritativeDLSSProfile = true;
			a_params.authoritativeDLSSQualityMode =
				authoritativeDLSSQualityMode;
			a_params.authoritativeDLSSPreset = authoritativeDLSSPreset;
		};
	const bool trackSubmitAdmissionEye = a_compositorCycleToken != 0;
	auto recordSubmitAdmissionEye = ScopeExit([&]() {
		if (trackSubmitAdmissionEye &&
			submitStageVendorAdmissionCycle == a_compositorCycleToken) {
			submitStageVendorAdmissionEyeMask |= 1u << eyeIndex;
		}
	});
	if (IsSubmitStageDeviceLost())
		return false;
	neuralSubmitAdmissionFallbackReason =
		NeuralStereoFallbackReason::SubmitResourcePreparationFailed;
	const uint64_t neuralSettingsKey = neuralSubmitConfigured ? BuildNeuralRenderingSettingsKey(settings) : 0;
	const bool frozenNeuralStereoPairForCycle =
		neuralSubmitConfigured &&
		a_compositorCycleToken != 0 &&
		submitStageNeuralStereoState.OutputsReady() &&
		submitStageNeuralStereoState.compositorCycle == a_compositorCycleToken &&
		submitStageNeuralStereoState.Output(0) &&
		submitStageNeuralStereoState.Output(0)->resource &&
		submitStageNeuralStereoState.Output(1) &&
		submitStageNeuralStereoState.Output(1)->resource;
	const bool terminalNeuralStereoFailureForCycle =
		neuralSubmitConfigured &&
		a_compositorCycleToken != 0 &&
		submitStageNeuralStereoState.decisionReady &&
		submitStageNeuralStereoState.preflightFailed &&
		submitStageNeuralStereoState.compositorCycle == a_compositorCycleToken;
	const bool frozenNeuralStereoDecisionForCycle =
		frozenNeuralStereoPairForCycle || terminalNeuralStereoFailureForCycle;
	if (frozenNeuralStereoDecisionForCycle)
		neuralSubmitRoutePublishedThisCall = true;
	if (terminalNeuralStereoFailureForCycle)
		presentationOnly = true;

	auto& motionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	const bool sourceContainsBothEyes =
		sourceUsesCombinedStereoLayout || sourceDesc.ArraySize > 1;
	std::array<VRSubmitSourceRegion, 2> canonicalSourceRegions{};
	for (uint32_t stereoEye = 0; stereoEye < canonicalSourceRegions.size(); ++stereoEye) {
		canonicalSourceRegions[stereoEye] = ResolveVRSubmitSourceRegion(
			sourceDesc,
			stereoEye,
			sourceEyeWidthIn,
			sourceEyeHeightIn,
			sourceStereoLayout,
			sourceUsesCombinedStereoLayout,
			false,
			nullptr);
	}
	const auto sourceRegionsMatch = [](
										const VRSubmitSourceRegion& a_left,
										const VRSubmitSourceRegion& a_right) {
		return a_left.valid && a_right.valid &&
		       a_left.matchesExpectedSize && a_right.matchesExpectedSize &&
		       a_left.subresource == a_right.subresource &&
		       a_left.box.left == a_right.box.left &&
		       a_left.box.top == a_right.box.top &&
		       a_left.box.right == a_right.box.right &&
		       a_left.box.bottom == a_right.box.bottom &&
		       a_left.depthWidth == a_right.depthWidth &&
		       a_left.depthHeight == a_right.depthHeight &&
		       a_left.depthOffsetX == a_right.depthOffsetX &&
		       a_left.depthOffsetY == a_right.depthOffsetY;
	};
	const bool submitSourceSignatureProven =
		sourceContainsBothEyes &&
		canonicalSourceRegions[0].valid &&
		canonicalSourceRegions[0].matchesExpectedSize &&
		canonicalSourceRegions[1].valid &&
		canonicalSourceRegions[1].matchesExpectedSize &&
		sourceRegionsMatch(sourceRegion, canonicalSourceRegions[eyeIndex]);
	const auto buildProofRegion = [](const VRSubmitSourceRegion& a_region) {
		return VRSubmitInputFreshnessPolicy::EyeRegion{
			.subresource = a_region.subresource,
			.left = a_region.box.left,
			.top = a_region.box.top,
			.right = a_region.box.right,
			.bottom = a_region.box.bottom,
			.depthWidth = a_region.depthWidth,
			.depthHeight = a_region.depthHeight,
			.depthOffsetX = a_region.depthOffsetX,
			.depthOffsetY = a_region.depthOffsetY,
		};
	};
	VRSubmitInputFreshnessPolicy::ProducerAdmission submitInputAdmission{
		.compositorCycle = a_compositorCycleToken,
		.matchedOuterBoundaryToken = a_submitBoundaryIdentity.matchedToken,
		.submitFrame = currentFrame,
		.lastWorldRenderFrame = state->lastWorldRenderFrame,
		.lastCompletedWorldRenderFrame =
			state->lastCompletedWorldRenderFrame,
		.method = static_cast<uint32_t>(upscaleMethod),
		.generation = activeContractGeneration,
		.producedEyeMask = submitSourceSignatureProven ? 0x3u :
		                                                 (1u << eyeIndex),
		.colorSource = reinterpret_cast<uintptr_t>(sourceTexture),
		.depthSource = reinterpret_cast<uintptr_t>(depth.texture),
		.motionVectorSource =
			reinterpret_cast<uintptr_t>(motionVector.texture),
		.sourceWidth = sourceDesc.Width,
		.sourceHeight = sourceDesc.Height,
		.sourceMipLevels = sourceDesc.MipLevels,
		.sourceArraySize = sourceDesc.ArraySize,
		.sourceFormat = static_cast<uint32_t>(sourceDesc.Format),
		.sourceSampleCount = sourceDesc.SampleDesc.Count,
		.colorSpace = static_cast<uint32_t>(a_inputTexture->eColorSpace),
		.sourceContainsBothEyes = sourceContainsBothEyes,
		.sourceSignatureProven = submitSourceSignatureProven,
	};
	submitInputAdmission.eyes[0] = buildProofRegion(canonicalSourceRegions[0]);
	submitInputAdmission.eyes[1] = buildProofRegion(canonicalSourceRegions[1]);
	const auto submitInputProof =
		VRSubmitInputFreshnessPolicy::ResolveProducerProof(
			submitInputAdmission);
	const bool peerInputFreshnessProven =
		VRSubmitInputFreshnessPolicy::CanConsumePeerInputs(
			submitInputProof, eyeIndex);
	neuralSubmitSourceSignatureProven = submitSourceSignatureProven && peerInputFreshnessProven;
	if (replayLatchedNeuralCycle) {
		neuralSubmitRoutePublishedThisCall = true;
		if (presentationOnly || !peerInputFreshnessProven ||
			!VRSubmitInputFreshnessPolicy::MatchesProducerProof(
				submitStageNeuralStereoState.inputProof, submitInputProof) ||
			submitStageNeuralStereoState.sourceDepthOwner.get() != REX::W32::AsReal(depth.texture) ||
			submitStageNeuralStereoState.sourceMotionVectorOwner.get() != REX::W32::AsReal(motionVector.texture))
			return false;
		ObserveNeuralTemporalAdmission(
			NeuralStereoRouteRole::Submit, neuralTemporalAdmission);
		if (submitStageNeuralStereoState.OutputsReady()) {
			auto* replaySourceTexture =
				static_cast<ID3D11Texture2D*>(a_inputTexture->handle);
			D3D11_TEXTURE2D_DESC replaySourceDesc{};
			replaySourceTexture->GetDesc(&replaySourceDesc);
			const uint32_t replayGeneration = activeContractGeneration;
			const auto& latchedSourceDesc =
				submitStageNeuralStereoState.publishedSourceDesc;
			const bool sourceDescMatches =
				replaySourceDesc.Width == latchedSourceDesc.Width &&
				replaySourceDesc.Height == latchedSourceDesc.Height &&
				replaySourceDesc.MipLevels == latchedSourceDesc.MipLevels &&
				replaySourceDesc.ArraySize == latchedSourceDesc.ArraySize &&
				replaySourceDesc.Format == latchedSourceDesc.Format &&
				replaySourceDesc.SampleDesc.Count == latchedSourceDesc.SampleDesc.Count &&
				replaySourceDesc.SampleDesc.Quality == latchedSourceDesc.SampleDesc.Quality &&
				replaySourceDesc.Usage == latchedSourceDesc.Usage &&
				replaySourceDesc.BindFlags == latchedSourceDesc.BindFlags &&
				replaySourceDesc.CPUAccessFlags == latchedSourceDesc.CPUAccessFlags &&
				replaySourceDesc.MiscFlags == latchedSourceDesc.MiscFlags;
			bool sourceRegionMatches = false;
			const auto replaySourceLayout = ResolveVRSideBySideStereoLayout(
				submitStageNeuralStereoState.publishedSourceEyeWidth,
				submitStageNeuralStereoState.publishedSourceEyeHeight);
			if (replaySourceLayout.IsValid()) {
				const bool replayBoundsUseCombinedStereoSpace =
					submitStageNeuralStereoState.publishedSourceUsesCombinedStereoLayout &&
					InputBoundsUseCombinedStereoSpace(a_inputBounds, eyeIndex);
				const auto replaySourceRegion = ResolveVRSubmitSourceRegion(
					replaySourceDesc,
					eyeIndex,
					submitStageNeuralStereoState.publishedSourceEyeWidth,
					submitStageNeuralStereoState.publishedSourceEyeHeight,
					replaySourceLayout,
					submitStageNeuralStereoState.publishedSourceUsesCombinedStereoLayout,
					replayBoundsUseCombinedStereoSpace,
					a_inputBounds);
				const auto& latchedBox =
					submitStageNeuralStereoState.publishedSourceBoxes[eyeIndex];
				sourceRegionMatches =
					submitStageNeuralStereoState.publishedSourceRegionValid[eyeIndex] &&
					replaySourceRegion.valid &&
					replaySourceRegion.matchesExpectedSize &&
					replaySourceRegion.subresource ==
						submitStageNeuralStereoState.publishedSourceSubresources[eyeIndex] &&
					replaySourceRegion.box.left == latchedBox.left &&
					replaySourceRegion.box.top == latchedBox.top &&
					replaySourceRegion.box.front == latchedBox.front &&
					replaySourceRegion.box.right == latchedBox.right &&
					replaySourceRegion.box.bottom == latchedBox.bottom &&
					replaySourceRegion.box.back == latchedBox.back &&
					replaySourceRegion.depthOffsetX ==
						submitStageNeuralStereoState.publishedDepthOffsetX[eyeIndex] &&
					replaySourceRegion.depthOffsetY ==
						submitStageNeuralStereoState.publishedDepthOffsetY[eyeIndex] &&
					replaySourceRegion.depthWidth ==
						submitStageNeuralStereoState.publishedDepthWidth[eyeIndex] &&
					replaySourceRegion.depthHeight ==
						submitStageNeuralStereoState.publishedDepthHeight[eyeIndex];
			}
			const bool cachedPairSourceSignatureMismatch =
				submitStageNeuralStereoState.sourceTexture != replaySourceTexture ||
				submitStageNeuralStereoState.sourceTextureOwner.get() !=
					replaySourceTexture ||
				!sourceDescMatches ||
				!sourceRegionMatches ||
				a_inputTexture->eColorSpace !=
					submitStageNeuralStereoState.publishedColorSpace;
			const bool cachedPairContextMismatch =
				submitStageNeuralStereoState.frame != currentFrame ||
				submitStageNeuralStereoState.temporalAdmission.admitted !=
					neuralTemporalAdmission.admitted ||
				submitStageNeuralStereoState.temporalAdmission.retainedWorldFrame !=
					neuralTemporalAdmission.retainedWorldFrame ||
				submitStageNeuralStereoState.temporalAdmission.sourceWorldFrame !=
					neuralTemporalAdmission.sourceWorldFrame ||
				submitStageNeuralStereoState.generation != replayGeneration ||
				submitStageNeuralStereoState.settingsKey !=
					neuralSettingsKey ||
				submitStageNeuralStereoState.submitThreadId !=
					currentSubmitThreadId ||
				submitStageNeuralStereoState.submitFlags != a_submitFlags;
			if (cachedPairSourceSignatureMismatch)
				submitStageNeuralStereoState.sourceSignatureProven = false;
			const auto replaySubmitSourceProof =
				NeuralRendering::ResolveSubmitStereoSourceProof(
					a_compositorCycleToken,
					a_expectedSubmitPairBoundaryToken,
					a_matchedSubmitPairBoundaryToken,
					submitStageNeuralStereoState.publishedSourceUsesCombinedStereoLayout,
					replaySourceDesc.ArraySize,
					submitStageNeuralStereoState.sourceSignatureProven &&
						!cachedPairSourceSignatureMismatch);
			const bool cachedPairMenuContextMismatch =
				submitStageNeuralStereoState.menuQueryEpoch !=
					neuralMenuQueryEpoch ||
				submitStageNeuralStereoState.csOverlayOpen != csOverlayOpen ||
				submitStageNeuralStereoState.usedMenuFinalComposite !=
					replayLateMenuCompositeReady ||
				submitStageNeuralStereoState.menuLayerGeneration !=
					replayMenuLayerGeneration;
			const bool cachedPairContextMatches =
				!cachedPairSourceSignatureMismatch &&
				!cachedPairContextMismatch &&
				!cachedPairMenuContextMismatch &&
				replayMenuContinuityAllowed &&
				neuralTemporalAdmission.admitted &&
				NeuralRendering::MatchesSubmitStereoSourceProof(
					submitStageNeuralStereoState.submitSourceProof,
					replaySubmitSourceProof);
			const auto cachedPairReuse =
				NeuralRendering::ResolveCachedStereoPairReuse(
					cachedPairContextMatches,
					submitStageNeuralStereoState.frame == currentFrame,
					submitStageNeuralStereoState.presentedEyeMask,
					eyeIndex);
			if (cachedPairReuse != NeuralRendering::CachedStereoPairReuse::Reuse)
				RequestHistoryReset();
			if (cachedPairReuse ==
				NeuralRendering::CachedStereoPairReuse::BypassPresentedEye) {
				// Preserve the immutable pair so its missing peer can finish this cycle.
				return false;
			}
			if (cachedPairReuse == NeuralRendering::CachedStereoPairReuse::Reject) {
				const auto fallbackReason = !neuralTemporalAdmission.admitted ?
				                                GetNeuralTemporalFallbackReason(
													neuralTemporalAdmission) :
				                            !replaySubmitSourceProof.IsValid() ?
				                                NeuralStereoFallbackReason::SourceBatchUnavailable :
				                                NeuralStereoFallbackReason::CachedPairSignatureMismatch;
				// Retain resource ownership until cycle retirement, but never present a
				// pair after its source, settings, frame, or menu contract changed.
				submitStageNeuralStereoState.InvalidateOutputs();
				submitStageNeuralStereoState.preflightFailed = true;
				submitStageNeuralStereoState.sourceBatchEligible = false;
				submitStageNeuralStereoState.neuralApplied = false;
				submitStageNeuralStereoState.preparedEyeMask = 0;
				submitStageNeuralStereoState.attemptedEyeMask = 0;
				submitStageNeuralStereoState.successfulEyeMask = 0;
				submitStageNeuralStereoState.bypassedEyeMask = 0;
				submitStageNeuralStereoState.committedEyeMask = 0;
				submitStageNeuralStereoState.dlssEyeMask = 0;
				submitStageNeuralStereoState.fallbackReason = fallbackReason;
				submitStageNeuralStereoState.publishedRoute.sourceSignatureProven =
					submitStageNeuralStereoState.sourceSignatureProven;
				submitStageNeuralStereoState.publishedRoute.temporalAdmission =
					neuralTemporalAdmission;
				submitStageNeuralStereoState.publishedRoute.eligible = false;
				submitStageNeuralStereoState.publishedRoute.sourceBatchEligible = false;
				submitStageNeuralStereoState.publishedRoute.pairComplete = false;
				submitStageNeuralStereoState.publishedRoute.disposition =
					NeuralStereoPairDisposition::FallbackRequired;
				submitStageNeuralStereoState.publishedRoute.fallbackReason = fallbackReason;
				submitStageNeuralStereoState.publishedRoute.preparedEyeMask = 0;
				submitStageNeuralStereoState.publishedRoute.attemptedEyeMask = 0;
				submitStageNeuralStereoState.publishedRoute.appliedEyeMask = 0;
				submitStageNeuralStereoState.publishedRoute.bypassedEyeMask = 0;
				submitStageNeuralStereoState.publishedRoute.committedEyeMask = 0;
				submitStageNeuralStereoState.publishedRoute.dlssEyeMask = 0;
				RequestHistoryReset();
			}
		}

		auto route = submitStageNeuralStereoState.publishedRoute;
		if (!route.valid) {
			route.valid = true;
			route.role = NeuralStereoRouteRole::Submit;
			route.generation = submitStageNeuralStereoState.generation;
			route.arrangement = static_cast<uint32_t>(GetNeuralRenderingArrangement());
			route.insertionPoint = static_cast<uint32_t>(neuralInsertionPoint);
			route.requested = submitStageNeuralStereoState.neuralRequested;
			route.eligible =
				submitStageNeuralStereoState.neuralRequested &&
				submitStageNeuralStereoState.temporalAdmission.admitted;
			route.sourceBatchEligible = submitStageNeuralStereoState.sourceBatchEligible;
			route.sourceSignatureProven = submitStageNeuralStereoState.sourceSignatureProven;
			route.temporalAdmission =
				submitStageNeuralStereoState.temporalAdmission;
			route.disposition = submitStageNeuralStereoState.OutputsReady() ?
			                        (submitStageNeuralStereoState.neuralApplied ?
											NeuralStereoPairDisposition::NeuralPair :
											NeuralStereoPairDisposition::NormalDLSSPair) :
			                        NeuralStereoPairDisposition::FallbackRequired;
			route.fallbackReason = submitStageNeuralStereoState.fallbackReason;
			route.preparedEyeMask = submitStageNeuralStereoState.preparedEyeMask;
			route.attemptedEyeMask = submitStageNeuralStereoState.attemptedEyeMask;
			route.appliedEyeMask = submitStageNeuralStereoState.successfulEyeMask;
			route.bypassedEyeMask = submitStageNeuralStereoState.bypassedEyeMask;
			route.committedEyeMask = submitStageNeuralStereoState.committedEyeMask;
			route.dlssEyeMask = submitStageNeuralStereoState.dlssEyeMask;
		}
		route.hardMenuBlocked = hardMenuBlocked;
		route.lateMenuCompositeReady = routeLateMenuCompositeReady;
		route.csOverlayOpen = csOverlayOpen;
		route.menuContinuityAllowed = routeMenuContinuityAllowed;
		route.sequence = 0;
		route.compositorCycle = a_compositorCycleToken;
		route.frame = currentFrame;
		route.pairComplete = submitStageNeuralStereoState.OutputsReady();
		submitStageNeuralStereoState.publishedRoute = route;
		PublishNeuralStereoRouteSnapshot(route);

		if (!submitStageNeuralStereoState.OutputsReady())
			return false;

		auto* retainedOutput =
			submitStageNeuralStereoState.Output(eyeIndex);
		if (!retainedOutput || !retainedOutput->resource)
			return false;

		a_outputTexture = *a_inputTexture;
		a_outputTexture.handle = retainedOutput->resource.get();
		a_outputTexture.eType = vr::TextureType_DirectX;
		a_outputTexture.eColorSpace =
			submitStageNeuralStereoState.publishedColorSpace;
		a_outputBounds = { 0.0f, 0.0f, 1.0f, 1.0f };
		a_presentationObservation =
			submitStageNeuralStereoState.publishedPresentationObservations[eyeIndex];
		a_presentationObservation.frame = std::max(currentFrame, 1u);
		a_presentationObservation.compositorCycleToken = a_compositorCycleToken;
		a_presentationObservation.eyeIndex = eyeIndex;
		a_presentationObservation.outputWidth = retainedOutput->desc.Width;
		a_presentationObservation.outputHeight = retainedOutput->desc.Height;
		a_presentationObservation.retainedNeuralPair = true;
		a_presentationObservation.retainedNeuralCompositorCycleToken =
			a_compositorCycleToken;
		a_presentationObservation.retainedNeuralSettingsKey =
			submitStageNeuralStereoState.settingsKey;
		a_presentationObservation.retainedNeuralSubmitSourceProof =
			submitStageNeuralStereoState.submitSourceProof;
		PinNeuralCapturePresentation(a_presentationObservation, static_cast<ID3D11Texture2D*>(a_outputTexture.handle));
		if (vrRenderScaleMode &&
			!UpdateVRSubmitDesktopMirror(eyeIndex, currentFrame, a_compositorCycleToken,
				sourceTexture, sourceDesc, eyeWidthOut, eyeHeightOut))
			return false;
		menuPresentationSucceeded = menuPresentationAttempt;
		ordinarySaveOutputReady = true;
		return true;
	}

	const auto currentEyeInputIdentity =
		VRSubmitInputReusePolicy::ResolveCurrentEyeIdentity(
			submitInputAdmission, a_submitBoundaryIdentity, eyeIndex,
			buildProofRegion(sourceRegion));
#ifdef DEVBENCH_BRIDGE_ENABLED
	VRRenderScaleDevBenchBridge::RecordSubmitInputRejection(
		VRSubmitInputFreshnessPolicy::ResolveProducerRejection(submitInputAdmission),
		static_cast<uint32_t>(upscaleMethod));
	SubmitFreshnessEyeIdentities submitFreshnessVendorInputs{};
	submitFreshnessVendorInputs[eyeIndex] = currentEyeInputIdentity;
	if (peerInputFreshnessProven) {
		const uint32_t peerEye = eyeIndex ^ 1u;
		submitFreshnessVendorInputs[peerEye] =
			VRSubmitInputReusePolicy::ResolveCurrentEyeIdentity(
				submitInputAdmission, a_submitBoundaryIdentity, peerEye,
				buildProofRegion(canonicalSourceRegions[peerEye]));
	}
	const auto* previousSubmitFreshnessVendorInputs = g_submitFreshnessVendorInputs;
	g_submitFreshnessVendorInputs = &submitFreshnessVendorInputs;
	const auto restoreSubmitFreshnessVendorInputs = ScopeExit([&]() noexcept {
		g_submitFreshnessVendorInputs = previousSubmitFreshnessVendorInputs;
	});
#endif
	if (pairedSubmit.Begin(currentFrame, a_compositorCycleToken, activeContractGeneration, sourceTexture,
			sourceColorContract, submitInputProof, peerInputFreshnessProven, currentEyeInputIdentity,
			submitStageCurrentEyeSourceOwners)) {
		submitStageFoveatedCenterState = {};
		submitStageRuntimeFSRStereoState = {};
		submitStageForceFullEyeVendorFallback = false;
	}

	if (state->IsSaveLoadSafeModeActive()) {
		const VRSubmitTemporalSnapshot::Key key{
			.frame = currentFrame,
			.generation = activeContractGeneration,
			.method = static_cast<uint32_t>(upscaleMethod),
			.inputWidth = eyeWidthIn,
			.inputHeight = eyeHeightIn,
			.outputWidth = eyeWidthOut,
			.outputHeight = eyeHeightOut,
			.compositorCycle = a_compositorCycleToken,
			.depthConvention = globals::features::reverseZ.GetConvention(),
			.depthGeneration = globals::features::reverseZ.GetGeneration(),
		};
		uint32_t producerFrame = 0;
		const bool temporalReady = submitSource.Match(key, REX::W32::AsReal(depth.texture),
			REX::W32::AsReal(motionVector.texture), &producerFrame, nullptr);
		const auto identity = GetOrdinarySavePresentationIdentity();
		ordinarySaveIdentity = identity.value_or(VROrdinarySaveRecovery::Identity{});
		ordinarySaveProducerFrame = producerFrame;
		ordinarySaveInputsReady = identity && identity->generation == activeContractGeneration &&
		                          identity->method == static_cast<uint32_t>(upscaleMethod) &&
		                          temporalReady && sourceRegion.matchesExpectedSize && !presentationRenderTarget &&
		                          (peerInputFreshnessProven || currentEyeInputIdentity.IsValid());
	}
	const bool dlssRapidTransitionBypass =
		upscaleMethod == UpscaleMethod::kDLSS &&
		ShouldBypassVRDLSSFoveatedForRapidTransition();
	const bool memoryReliefFoveatedBypass = IsVRRenderScaleMemoryReliefActive();
	const bool transitionFoveatedBypass = ShouldBypassVRFoveatedVendorDispatchForTransition(*this, state);
	const bool foveatedTransitionBypass =
		transitionFoveatedBypass ||
		dlssRapidTransitionBypass ||
		memoryReliefFoveatedBypass;
	if (transitionPresentationCooldown &&
		a_vendorResumeCooldownAtCycleStart) {
		// A missing completion event still requires ordinary grace. Only the initial saved
		// profile can qualify early, with exact serialized destination and stereo evidence.
		const bool maskRepairSafetyContextActive =
			IsVRTransitionMaskRepairSafetyContextActive(state);
		const bool physicalContractConverged =
			IsVRRenderScalePhysicalContractConverged(
				upscaleMethod,
				activeContract.qualityMode);
		const uint64_t serializationEpoch =
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire);
		const VRVendorRelatchPolicy::SerializedPresentationReadiness
			serializedPresentationReadiness{
				.compositorHoldActive = IsVRPostLoadCompositorHoldActive(),
				.unresolvedPhysicalMutation =
					vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
						std::memory_order_acquire) != 0,
				.serializationOwnsAppliedContract =
					serializationEpoch != 0 &&
					transitionSnapshot.applied.valid &&
					serializationEpoch ==
						transitionSnapshot.applied.transitionEpoch,
				.exactAppliedContract =
					IsVRRenderScalePhysicalVendorContractExact(
						transitionSnapshot,
						activeContract,
						upscaleMethod),
				.completedDestinationWorldFrame =
					HasCompletedVRWorldFrameAfterLatestLoad(state) &&
					state->lastWorldRenderFrame == currentFrame &&
					state->lastCompletedWorldRenderFrame == currentFrame,
				.engineSaveLoadActivityActive =
					state->IsEngineSaveLoadActivityActive(),
				.statePostLoadResetPending = state->pendingPostLoadRuntimeReset,
				.upscalingPostLoadResetPending =
					postLoadRuntimeResetPending.load(std::memory_order_acquire),
				.renderTargetRecreatePending =
					pendingPerfModeRenderTargetRecreate.load(
						std::memory_order_acquire),
				.renderTargetRecreateInProgress =
					perfModeRenderTargetRecreateInProgress.load(
						std::memory_order_acquire),
				.vendorRuntimeResetPending =
					HasPendingVRVendorRuntimeReset(*this, upscaleMethod),
				.physicalContractConverged = physicalContractConverged,
				.serializationLoadingSerial =
					transitionSnapshot.postLoadRecoveryLoadingSerial,
				.compositorHoldLoadingSerial =
					vrPostLoadCompositorHoldLoadingSerial.load(
						std::memory_order_acquire),
				.currentLoadingSerial =
					GetVRLoadingState().Serial(),
			};
		const bool saveLoadSafeModeActive =
			state->IsSaveLoadSafeModeActive();
		const bool saveLoadCompletionGraceArmed =
			state->saveLoadSafeModeEndFrame.load(
				std::memory_order_acquire) != 0;
		if (VRVendorRelatchPolicy::CanArmSerializedSaveLoadCompletionGrace(
				serializedPresentationReadiness,
				saveLoadSafeModeActive,
				saveLoadCompletionGraceArmed)) {
			state->ExtendSaveLoadSafeMode(
				currentFrame,
				State::kSaveLoadSafeModeGraceFrames);
			logger::debug(
				"[VRRenderScale] Armed the normal save/load completion grace from exact serialized destination convergence. epoch={} frame={}.",
				serializationEpoch,
				currentFrame);
		}
		const bool serializedPresentationHandoffReady =
			VRVendorRelatchPolicy::CanQualifySerializedPresentationPromotion(
				serializedPresentationReadiness,
				state->IsSaveLoadSafeModeActive() &&
					!CanActivateVRRenderScaleDuringStartupGrace(serializationEpoch),
				vendorLifecycleMutationDeferred);
		const bool protectedPresentationHandoffReady =
			stabilizerDoorHandoffPresentationReady ||
			serializedPresentationHandoffReady;
		const bool cooldownStableCandidate =
			vrRenderScaleMode &&
			(!IsKnownGameMenuContextActive() || stabilizerDoorHandoffPresentationReady) &&
			(!submitPresentationContext || stabilizerDoorHandoffPresentationReady) &&
			!presentationRenderTarget &&
			(!resolutionPlan.knownMenuContextActive || stabilizerDoorHandoffPresentationReady) &&
			(!resolutionPlan.menuContextActive || stabilizerDoorHandoffPresentationReady) &&
			(!resolutionPlan.loadingMenuActive || stabilizerDoorHandoffPresentationReady) &&
			sourceRegion.matchesExpectedSize &&
			!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) &&
			!perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) &&
			!HasPendingVRVendorRuntimeReset(*this, upscaleMethod) &&
			physicalContractConverged &&
			(!transitionProtectionActive || CanResumeOrdinarySavePresentation() || protectedPresentationHandoffReady) &&
			(!maskRepairSafetyContextActive || protectedPresentationHandoffReady) &&
			(!transitionFoveatedBypass || protectedPresentationHandoffReady) &&
			motionVector.texture &&
			depth.texture;
		TryPromoteVRRenderScaleSubmitStageContract(
			currentFrame,
			a_compositorCycleToken,
			eyeIndex,
			cooldownStableCandidate,
			upscaleMethod,
			activeContractGeneration,
			sourceRegion.width,
			sourceRegion.height,
			eyeWidthOut,
			eyeHeightOut,
			stabilizerDoorHandoffPresentationReady);
	}

	if (!presentationOnly && !vendorLifecycleMutationDeferred &&
		!EnsureResourcesCurrent(upscaleMethod)) {
		// Resource admission is authoritative. Falling through after a failed or
		// deferred ensure would dispatch against a partial provider.
		presentationOnly = true;
		if (a_compositorCycleToken != 0 &&
			submitStageVendorAdmissionCycle == a_compositorCycleToken) {
			submitStageVendorAdmissionPresentationOnly = true;
		}
	}
	if (IsSubmitStageDeviceLost())
		return false;

	bool foveatedFailureBackoffActive = false;
	const uint32_t foveatedRetryFrame = submitStageFoveatedVendorRetryFrame.load(std::memory_order_acquire);
	const auto foveatedRetryMethod = static_cast<UpscaleMethod>(submitStageFoveatedVendorRetryMethod.load(std::memory_order_acquire));
	if (foveatedRetryFrame != 0) {
		if (currentFrame >= foveatedRetryFrame) {
			ClearSubmitStageFoveatedVendorRetryBackoff();
		} else if (foveatedRetryMethod == upscaleMethod) {
			foveatedFailureBackoffActive = true;
		}
	}

	// Both eyes must agree on menu policy even when the UI worker publishes a new event mid-pair.
	const bool useLatchedMenuPolicy = !neuralSubmitConfigured && vrRenderScaleMode &&
	                                  vrMenuFrameTransaction.frame == currentFrame && vrMenuFrameTransaction.presentationDecisionLatched;
	const bool sceneFeatureMenuPauseContext =
		useLatchedMenuPolicy ? vrMenuFrameTransaction.presentationSceneMenuPause : liveSceneMenuPause;
	const bool neuralMenuContinuityDispatch = sceneFeatureMenuPauseContext &&
	                                          peerInputFreshnessProven && neuralSubmitBaseEligible && menuContinuityAllowed;
	const bool foveationEligible = !fullResolutionNeural && !presentationOnly && !vendorLifecycleMutationDeferred &&
	                               !foveatedTransitionBypass && !foveatedFailureBackoffActive;
	bool dialogueContinuityDispatch = false;
	if (useLatchedMenuPolicy && sceneFeatureMenuPauseContext && foveationEligible &&
		peerInputFreshnessProven && !submitPresentationContext && (!menuPresentationAttempt || lateMenuCompositeReady)) {
		dialogueContinuityDispatch = menuDecisionAlreadyLatched ?
		                                 vrMenuFrameTransaction.presentationDialogueContinuity :
		                                 resolutionPlan.foveatedActive && !vrMenuFrameTransaction.presentationCommunityShadersMenuOpen &&
		                                     CanContinueVRDialogueFoveation(lateMenuCompositeReady);
	}
	const bool foveatedRequested =
		foveationEligible && (!sceneFeatureMenuPauseContext || neuralMenuContinuityDispatch || dialogueContinuityDispatch) &&
		IsFoveatedVendorDispatchEnabled(upscaleMethod);
	// The peer may reject unsafe inputs but cannot enable a path the first eye declined.
	if (dialogueContinuityDispatch && !menuDecisionAlreadyLatched)
		vrMenuFrameTransaction.presentationDialogueContinuity = foveatedRequested;

	const bool submitStageFoveatedPeripheryTAAPathActive =
		foveatedRequested &&
		IsPeripheryTAAPathActive(upscaleMethod);
	const bool submitStageNeedsRawDepthInput =
		upscaleMethod == UpscaleMethod::kDLSS ||
		submitStageFoveatedPeripheryTAAPathActive;

	const uint32_t requiredPreparedEyeMask =
		peerInputFreshnessProven ? 0x3u : (1u << eyeIndex);
	const auto& currentEyeSourceOwners = submitStageCurrentEyeSourceOwners[eyeIndex];
	const bool currentEyePreparedInputsMatch =
		!presentationOnly && !peerInputFreshnessProven &&
		submitStageCurrentEyePreparedInputs.Matches(currentEyeInputIdentity) &&
		currentEyeSourceOwners.color.get() == sourceTexture &&
		currentEyeSourceOwners.depth.get() == REX::W32::AsReal(depth.texture) &&
		currentEyeSourceOwners.motionVectors.get() == REX::W32::AsReal(motionVector.texture);
	const bool preparedInputProofMatches =
		VRSubmitInputFreshnessPolicy::MatchesProducerProof(
			submitStagePreparedInputProof, submitInputProof) &&
		submitStagePreparedColorSourceOwner.get() == sourceTexture &&
		submitStagePreparedDepthSourceOwner.get() == REX::W32::AsReal(depth.texture) &&
		submitStagePreparedMotionVectorSourceOwner.get() == REX::W32::AsReal(motionVector.texture);
	const bool submitStagePreparedThisFrame = currentEyePreparedInputsMatch || (VRSubmitTemporalSnapshot::MatchesProducer(submitStagePreparedFrame, submitStagePreparedCycle, currentFrame, a_compositorCycleToken) &&
																				   submitStagePreparedGeneration == activeContractGeneration &&
																				   ((presentationOnly && submitStagePreparedFramePresentationOnly) ||
																					   (!presentationOnly && !submitStagePreparedFramePresentationOnly &&
																						   preparedInputProofMatches &&
																						   (submitStagePreparedEyeMask & requiredPreparedEyeMask) ==
																							   requiredPreparedEyeMask)));
	if (currentEyePreparedInputsMatch) {
		submitStagePreparedFrameFoveatedRegionEncode =
			submitStageCurrentEyePreparedInputs.foveatedRegionEncode[eyeIndex];
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
			VRRenderScaleDevBenchBridge::SubmitFreshnessWork::FallbackPreparedHits,
			static_cast<uint32_t>(upscaleMethod));
#endif
	}
	const auto recordPreparedInputs = [&](bool encodedFoveatedRegions) {
		submitStagePreparedFrame = currentFrame;
		submitStagePreparedCycle = a_compositorCycleToken;
		submitStagePreparedGeneration = activeContractGeneration;
		submitStagePreparedFramePresentationOnly = false;
		submitStagePreparedFrameFoveatedRegionEncode = encodedFoveatedRegions;
		submitStagePreparedEyeMask = requiredPreparedEyeMask;
		submitStagePreparedInputProof = submitInputProof;
		if (!peerInputFreshnessProven && currentEyeInputIdentity.IsValid()) {
			submitStageCurrentEyePreparedInputs.Record(currentEyeInputIdentity, encodedFoveatedRegions);
			auto& owners = submitStageCurrentEyeSourceOwners[eyeIndex];
			owners.color.copy_from(sourceTexture);
			owners.depth.copy_from(REX::W32::AsReal(depth.texture));
			owners.motionVectors.copy_from(REX::W32::AsReal(motionVector.texture));
		}
		if (submitInputProof.IsValid()) {
			submitStagePreparedColorSourceOwner.copy_from(sourceTexture);
			submitStagePreparedDepthSourceOwner.copy_from(REX::W32::AsReal(depth.texture));
			submitStagePreparedMotionVectorSourceOwner.copy_from(
				REX::W32::AsReal(motionVector.texture));
		} else {
			submitStagePreparedColorSourceOwner = nullptr;
			submitStagePreparedDepthSourceOwner = nullptr;
			submitStagePreparedMotionVectorSourceOwner = nullptr;
		}
	};
	if (!submitStagePreparedThisFrame && !presentationOnly) {
		if (!vendorLifecycleMutationDeferred &&
			!ApplyPendingVendorRuntimeReset(upscaleMethod, "submit-stage ")) {
			if (IsSubmitStageDeviceLost())
				return false;

			return false;
		}
		if (IsSubmitStageDeviceLost())
			return false;

		if (HasPendingVRVendorRuntimeReset(*this, upscaleMethod) &&
			!admittedExistingVendorProvider)
			return false;

		if (historyResetLatchedFrame != currentFrame)
			UpdateHistoryResetState(upscaleMethod);
		LatchHistoryResetForCurrentFrame();
	} else {
		const bool vendorResetPending = HasPendingVRVendorRuntimeReset(*this, upscaleMethod);
		if (vendorResetPending &&
			!presentationOnly &&
			!admittedExistingVendorProvider)
			return false;
	}

	if (!presentationOnly && (!motionVector.texture || !depth.texture))
		return false;

	SubmitTemporalInputs temporalInputs;
	if (!presentationOnly) {
		const VRSubmitTemporalSnapshot::Key temporalKey{
			.frame = currentFrame,
			.generation = activeContractGeneration,
			.method = static_cast<uint32_t>(upscaleMethod),
			.inputWidth = eyeWidthIn,
			.inputHeight = eyeHeightIn,
			.outputWidth = eyeWidthOut,
			.outputHeight = eyeHeightOut,
			.compositorCycle = a_compositorCycleToken,
			.depthConvention = globals::features::reverseZ.GetConvention(),
			.depthGeneration = globals::features::reverseZ.GetGeneration(),
		};
		if (!submitSource.Match(temporalKey, REX::W32::AsReal(depth.texture),
				REX::W32::AsReal(motionVector.texture), nullptr, &temporalInputs) ||
			!temporalInputs.snapshot.valid) {
			// Missing producer evidence cannot be reconstructed from a later menu camera.
			presentationOnly = true;
			RequestHistoryReset();
			if (a_compositorCycleToken != 0 && submitStageVendorAdmissionCycle == a_compositorCycleToken)
				submitStageVendorAdmissionPresentationOnly = true;
		}
	}
	const auto* previousTemporalInputs = submitTemporalDispatchSnapshot;
	const auto* previousColorContract = submitColorDispatchContract;
	submitTemporalDispatchSnapshot = temporalInputs.snapshot.valid ? &temporalInputs.snapshot : nullptr;
	submitColorDispatchContract = &sourceColorContract;
	const auto restoreSubmitInputs = ScopeExit([&]() noexcept {
		submitTemporalDispatchSnapshot = previousTemporalInputs;
		submitColorDispatchContract = previousColorContract;
	});
	const bool shouldUseFoveatedVendorThisEye =
		!presentationOnly && foveatedRequested &&
		!submitStageForceFullEyeVendorFallback;

	const uint32_t presentationInputWidth = sourceEyeWidthIn;
	const uint32_t presentationInputHeight = sourceEyeHeightIn;

	if (presentationOnly) {
		const char* presentationContext = "Menu/loading presentation";
		try {
			if (!EnsureVRPresentationTextures(presentationInputWidth, presentationInputHeight, eyeWidthOut, eyeHeightOut, sourceTexture)) {
				logger::warn("[VRRenderScale] {} failed to create presentation textures.", presentationContext);
				return false;
			}
		} catch (const std::exception& e) {
			logger::warn("[VRRenderScale] {} failed to create presentation textures: {}", presentationContext, e.what());
			MarkSubmitStageDeviceLostIfNeeded(e, presentationContext);
			return false;
		} catch (...) {
			logger::warn("[VRRenderScale] {} failed to create presentation textures.", presentationContext);
			MarkSubmitStageDeviceLostIfDeviceRemoved(presentationContext);
			return false;
		}

		submitStagePreparedFrame = currentFrame;
		submitStagePreparedCycle = a_compositorCycleToken;
		submitStagePreparedGeneration = activeContractGeneration;
		submitStagePreparedFramePresentationOnly = true;
		submitStagePreparedFrameFoveatedRegionEncode = false;
		submitStagePreparedEyeMask = 0;
		submitStagePreparedInputProof = {};
		submitStageCurrentEyePreparedInputs = {};
		submitStageCurrentEyeSourceOwners = {};
		submitStagePreparedColorSourceOwner = nullptr;
		submitStagePreparedDepthSourceOwner = nullptr;
		submitStagePreparedMotionVectorSourceOwner = nullptr;
	} else if (!submitStagePreparedThisFrame || submitStagePreparedFramePresentationOnly) {
		bool encodedFoveatedRegions = false;
		if (!EncodeSubmitStageVRInputs(sourceTexture, REX::W32::AsReal(motionVector.texture), REX::W32::AsReal(depth.texture), eyeWidthIn, eyeHeightIn, eyeWidthOut, eyeHeightOut, submitStageNeedsRawDepthInput, foveatedRequested, &encodedFoveatedRegions, activeContractGeneration, requiredPreparedEyeMask)) {
			if (IsSubmitStageDeviceLost())
				return false;
			return false;
		}

		recordPreparedInputs(encodedFoveatedRegions);
	}

	if (!vrIntermediateColorIn[eyeIndex] || !vrIntermediateColorIn[eyeIndex]->resource ||
		!vrIntermediateColorOut[eyeIndex] || !vrIntermediateColorOut[eyeIndex]->resource) {
		return false;
	}
	if (!presentationOnly &&
		(!vrIntermediateMotionVectors[eyeIndex] || !vrIntermediateMotionVectors[eyeIndex]->resource ||
			!vrIntermediateDepth[eyeIndex] || !vrIntermediateDepth[eyeIndex]->resource ||
			(upscaleMethod == UpscaleMethod::kFSR && (!vrIntermediateLinearDepth[eyeIndex] || !vrIntermediateLinearDepth[eyeIndex]->resource)) ||
			!vrIntermediateReactiveMask[eyeIndex] || !vrIntermediateReactiveMask[eyeIndex]->resource ||
			!vrIntermediateTransparencyMask[eyeIndex] || !vrIntermediateTransparencyMask[eyeIndex]->resource)) {
		return false;
	}

	const auto clearSubmittedEyeHMDMask = [&]() {
		if (presentationRenderTarget)
			return;
		if (!depth.depthSRV || !vrIntermediateColorOut[eyeIndex] || !vrIntermediateColorOut[eyeIndex]->uav)
			return;

		ClearHMDMaskForEye(
			HMDMaskClearPhase::SubmitStageOutput,
			eyeIndex,
			vrIntermediateColorOut[eyeIndex]->uav.get(),
			REX::W32::AsReal(depth.depthSRV),
			sourceRegion.depthWidth,
			sourceRegion.depthHeight,
			eyeWidthOut,
			eyeHeightOut,
			sourceRegion.depthOffsetX,
			0u,
			sourceRegion.depthOffsetY);
	};

	const UINT sourceSubresource = sourceRegion.subresource;
	const D3D11_BOX colorBox = sourceRegion.box;

	if (!sourceRegion.matchesExpectedSize) {
		static bool loggedBadBounds = false;
		if (!loggedBadBounds) {
			logger::warn(
				"[Upscaling] Submit-stage {} skipped because submit bounds do not contain the expected render area. eye={} source={}x{} box=({},{})->({},{}) actual={}x{} expected={}x{}",
				upscaleMethodName,
				eyeIndex,
				sourceDesc.Width,
				sourceDesc.Height,
				colorBox.left,
				colorBox.top,
				colorBox.right,
				colorBox.bottom,
				sourceRegion.width,
				sourceRegion.height,
				sourceEyeWidthIn,
				sourceEyeHeightIn);
			loggedBadBounds = true;
		}
		return false;
	}

	const bool submitDLSSSharpeningRequested =
		upscaleMethod == UpscaleMethod::kDLSS &&
		!vendorLifecycleMutationDeferred &&
		ShouldApplyDLSSSharpening();
	const bool presentationTransactionLocked =
		vrMenuFrameTransaction.frame == currentFrame &&
		vrMenuFrameTransaction.presentationDecisionLatched;
	const bool effectiveMenuTextProtectionContext =
		presentationTransactionLocked ?
			vrMenuFrameTransaction.presentationMenuTextProtectionContext :
			menuTextProtectionContext;
	const bool submitStageMenuFinalCompositeRequested =
		vrRenderScaleMode &&
		!presentationRenderTarget &&
		effectiveMenuTextProtectionContext &&
		CanPresentVRMenuCommittedLayer(currentFrame);
	// Resource preparation may retire a committed UI layer; it cannot retain NR admission.
	if (lateMenuCompositeReady != submitStageMenuFinalCompositeRequested)
		neuralSubmitBaseEligible = false;
	lateMenuCompositeReady = submitStageMenuFinalCompositeRequested;
	submitStageMenuLayerGeneration = lateMenuCompositeReady ? vrMenuCommittedLayerGeneration : 0;
	routeLateMenuCompositeReady = lateMenuCompositeReady;
	if (menuPresentationAttempt && !submitStageMenuFinalCompositeRequested)
		return false;
	bool submitDLSSSharpening = false;
	Texture2D* vendorColorOutput = vrIntermediateColorOut[eyeIndex].get();
	if (!presentationOnly) {
		submitDLSSSharpening = submitDLSSSharpeningRequested;
		if (submitDLSSSharpening) {
			static bool loggedSharpenerOutputFailure[2] = {};
			if (!EnsureSubmitStageDLSSSharpenerTexture(eyeIndex, *vrIntermediateColorOut[eyeIndex])) {
				LogWarnOnceFmt(
					loggedSharpenerOutputFailure[eyeIndex],
					"[Upscaling] Submit-stage DLSS sharpening skipped for eye {} because the intermediate output is unavailable.",
					eyeIndex);
				submitDLSSSharpening = false;
			} else {
				vendorColorOutput = submitStageDLSSSharpenerTexture[eyeIndex].get();
			}
		}
		if (!vendorColorOutput || !vendorColorOutput->resource || !vendorColorOutput->uav)
			return false;
	}
	const bool runtimeFSRStereoRequested =
		peerInputFreshnessProven &&
		upscaleMethod == UpscaleMethod::kFSR &&
		!fidelityFX.IsRuntimeUpscalerFailureLatched() &&
		(fidelityFX.ShouldRequestRuntimeFsr4() ||
			fidelityFX.ShouldUseRuntimeUpscalerForFSR());
	std::array<FidelityFX::UpscaleRegionParameters, 2> runtimeFSRStereoRegions{};
	const auto refreshRuntimeFSRStereoRegions = [&]() {
		runtimeFSRStereoRegions = {};
		if (!runtimeFSRStereoRequested)
			return false;
		for (uint32_t stereoEye = 0;
			stereoEye < runtimeFSRStereoRegions.size(); ++stereoEye) {
			if (!vrIntermediateColorIn[stereoEye] ||
				!vrIntermediateColorIn[stereoEye]->resource ||
				!vrIntermediateLinearDepth[stereoEye] ||
				!vrIntermediateLinearDepth[stereoEye]->resource ||
				!vrIntermediateMotionVectors[stereoEye] ||
				!vrIntermediateMotionVectors[stereoEye]->resource ||
				!vrIntermediateReactiveMask[stereoEye] ||
				!vrIntermediateReactiveMask[stereoEye]->resource ||
				!vrIntermediateTransparencyMask[stereoEye] ||
				!vrIntermediateTransparencyMask[stereoEye]->resource ||
				!vrIntermediateColorOut[stereoEye] ||
				!vrIntermediateColorOut[stereoEye]->resource) {
				return false;
			}

			runtimeFSRStereoRegions[stereoEye] = {
				stereoEye,
				vrIntermediateColorIn[stereoEye]->resource.get(),
				vrIntermediateLinearDepth[stereoEye]->resource.get(),
				vrIntermediateMotionVectors[stereoEye]->resource.get(),
				vrIntermediateReactiveMask[stereoEye]->resource.get(),
				vrIntermediateTransparencyMask[stereoEye]->resource.get(),
				vrIntermediateColorOut[stereoEye]->resource.get(),
				eyeWidthIn,
				eyeHeightIn,
				eyeWidthOut,
				eyeHeightOut,
				static_cast<float>(eyeWidthIn),
				static_cast<float>(eyeHeightIn),
				settings.sharpnessFSR
			};
		}
		return true;
	};
	bool runtimeFSRStereoResourcesReady =
		refreshRuntimeFSRStereoRegions();
	const bool reuseRuntimeFSRStereoOutput =
		runtimeFSRStereoResourcesReady &&
		submitStageRuntimeFSRStereoState.Matches(
			submitInputProof,
			currentFrame,
			a_compositorCycleToken,
			activeContractGeneration,
			eyeWidthIn,
			eyeHeightIn,
			eyeWidthOut,
			eyeHeightOut,
			sourceTexture,
			runtimeFSRStereoRegions);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (reuseRuntimeFSRStereoOutput) {
		RecordVRRenderScaleGPUPerformanceCounter(
			VRRenderScaleGPUPerformanceCounter::RuntimeFSRStereoBatchReuses);
	}
#endif

	const bool expectedFoveatedVendorPath = shouldUseFoveatedVendorThisEye;
	const auto& cachedEyeState = pairedSubmit.Eye(eyeIndex);
	const auto vendorEyeStateMatchesCurrentContract =
		[&](const SubmitStageVendorEyeState& a_eyeState) {
			return a_eyeState.ready &&
		           a_eyeState.frame == currentFrame &&
		           a_eyeState.compositorCycle == a_compositorCycleToken &&
		           a_eyeState.sourceWorldFrame ==
		               neuralTemporalAdmission.sourceWorldFrame &&
		           a_eyeState.temporalAdmissionAdmitted ==
		               neuralTemporalAdmission.admitted &&
		           a_eyeState.retainedWorldFrame ==
		               neuralTemporalAdmission.retainedWorldFrame &&
		           a_eyeState.neuralSettingsKey == neuralSettingsKey &&
		           a_eyeState.method == static_cast<uint32_t>(upscaleMethod) &&
		           a_eyeState.generation == activeContractGeneration &&
		           a_eyeState.colorContract == sourceColorContract &&
		           a_eyeState.inputWidth == eyeWidthIn &&
		           a_eyeState.inputHeight == eyeHeightIn &&
		           a_eyeState.outputWidth == eyeWidthOut &&
		           a_eyeState.outputHeight == eyeHeightOut;
		};
	// OpenVR can submit the same eye twice in one frame; reuse the finalized
	// vendor output when the submit signature is identical.
	const bool canReuseSubmitStageEyeOutput =
		!presentationOnly &&
		vendorEyeStateMatchesCurrentContract(cachedEyeState) &&
		(VRSubmitInputFreshnessPolicy::MatchesProducerProof(
			 cachedEyeState.inputProof, submitInputProof) ||
			(currentEyePreparedInputsMatch && !cachedEyeState.inputProof.IsValid() &&
				VRSubmitInputReusePolicy::MatchesCurrentEyeIdentity(
					cachedEyeState.currentEyeIdentity, currentEyeInputIdentity))) &&
		cachedEyeState.usedFoveatedVendorPath == expectedFoveatedVendorPath &&
		(!expectedFoveatedVendorPath || cachedEyeState.foveatedBlendFalloff == GetFoveatedBlendFalloff()) &&
		cachedEyeState.presentation.usedDLSSSharpening == submitDLSSSharpening &&
		cachedEyeState.presentation.usedMenuFinalComposite == submitStageMenuFinalCompositeRequested &&
		cachedEyeState.presentation.menuLayerGeneration == submitStageMenuLayerGeneration &&
		cachedEyeState.sourceSubresource == sourceSubresource &&
		cachedEyeState.sourceBoxLeft == colorBox.left &&
		cachedEyeState.sourceBoxTop == colorBox.top &&
		cachedEyeState.sourceBoxRight == colorBox.right &&
		cachedEyeState.sourceBoxBottom == colorBox.bottom &&
		cachedEyeState.depthWidth == sourceRegion.depthWidth &&
		cachedEyeState.depthHeight == sourceRegion.depthHeight &&
		cachedEyeState.depthOffsetX == sourceRegion.depthOffsetX &&
		cachedEyeState.depthOffsetY == sourceRegion.depthOffsetY &&
		vrIntermediateColorOut[eyeIndex] &&
		vrIntermediateColorOut[eyeIndex]->resource;
	if (canReuseSubmitStageEyeOutput) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!peerInputFreshnessProven) {
			VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
				VRRenderScaleDevBenchBridge::SubmitFreshnessWork::FallbackOutputHits,
				static_cast<uint32_t>(upscaleMethod));
		}
#endif
		a_outputTexture = *a_inputTexture;
		a_outputTexture.handle = vrIntermediateColorOut[eyeIndex]->resource.get();
		a_outputTexture.eType = vr::TextureType_DirectX;
		a_outputBounds = { 0.0f, 0.0f, 1.0f, 1.0f };
		menuPresentationSucceeded = menuPresentationAttempt;
		setVendorPresentationObservation(cachedEyeState);
		ordinarySaveOutputReady = true;
		return true;
	}

	if (!reuseRuntimeFSRStereoOutput) {
		context->CopySubresourceRegion(vrIntermediateColorIn[eyeIndex]->resource.get(), 0, 0, 0, 0, sourceTexture, sourceSubresource, &colorBox);
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
			VRRenderScaleDevBenchBridge::SubmitFreshnessWork::ColorCopyEyes,
			static_cast<uint32_t>(upscaleMethod));
#endif
		submitStageRuntimeFSRStereoState = {};
		if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage source copy"))
			return false;
	}

	// Stabilization needs a masked input before a vendor pair can prove its output.
	// The private input clear never counts as compositor release evidence.
	const auto canClearStartupInput = [&](uint32_t targetEyeIndex, const VRSubmitSourceRegion& region) {
		if (!vrRenderScaleMode || transitionPresentationCooldown || presentationRenderTarget ||
			!IsVRStartupRenderScaleRequest(activeTransitionEpoch) ||
			vrIntermediateTextureGeneration != activeContractGeneration ||
			!(peerInputFreshnessProven || (targetEyeIndex == eyeIndex && currentEyeInputIdentity.IsValid())))
			return false;

		const auto proof = ValidateVRSubmitStageMaskRepairContract(
			*this, state, targetEyeIndex, vrIntermediateColorIn[targetEyeIndex]->uav.get(),
			REX::W32::AsReal(depth.depthSRV), region.depthWidth, region.depthHeight,
			eyeWidthIn, eyeHeightIn, region.depthOffsetX, 0u, region.depthOffsetY, 0u,
			VRSubmitMaskSurface::Input);
		return proof && proof->method == upscaleMethod && proof->generation == activeContractGeneration;
	};
	const auto sanitizeSubmitStageInputEye = [&](uint32_t targetEyeIndex,
												 const VRSubmitSourceRegion& targetSourceRegion) {
		const bool ordinaryClear = ShouldClearHMDMaskInPhase(HMDMaskClearPhase::SubmitStageInput);
		bool inputMaskCleared = false;
		if (depth.depthSRV && targetEyeIndex < 2u &&
			vrIntermediateColorIn[targetEyeIndex] &&
			vrIntermediateColorIn[targetEyeIndex]->uav &&
			(ordinaryClear || canClearStartupInput(targetEyeIndex, targetSourceRegion))) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
				VRRenderScaleDevBenchBridge::SubmitFreshnessWork::InputSanitizationEyes,
				static_cast<uint32_t>(upscaleMethod));
#endif
			inputMaskCleared = DispatchHMDMaskClear(
				vrIntermediateColorIn[targetEyeIndex]->uav.get(),
				REX::W32::AsReal(depth.depthSRV),
				targetSourceRegion.depthWidth,
				targetSourceRegion.depthHeight,
				eyeWidthIn,
				eyeHeightIn,
				targetSourceRegion.depthOffsetX,
				0u,
				targetSourceRegion.depthOffsetY,
				0u,
				!ordinaryClear,
				false);
		}
		if (!inputMaskCleared) {
			static bool loggedSubmitStageInputMaskFailure[2] = {};
			LogWarnOnceFmt(
				loggedSubmitStageInputMaskFailure[std::min(targetEyeIndex, 1u)],
				"[Upscaling][HAM] Submit-stage input sanitization was unavailable for eye {}; using the original compositor submission.",
				targetEyeIndex);
			return false;
		}
		return !MarkSubmitStageDeviceLostIfDeviceRemoved(
			"submit-stage HMD mask input sanitization");
	};
	if (!presentationOnly && !reuseRuntimeFSRStereoOutput) {
		if (!sanitizeSubmitStageInputEye(eyeIndex, sourceRegion))
			return false;
	}

	const auto prepareSubmitStageColorInput = [&](uint32_t targetEyeIndex, const VRSubmitSourceRegion& targetRegion) {
		if (!peerInputFreshnessProven || targetEyeIndex >= 2 ||
			!targetRegion.valid || !targetRegion.matchesExpectedSize ||
			!vrIntermediateColorIn[targetEyeIndex] || !vrIntermediateColorIn[targetEyeIndex]->resource)
			return false;
		context->CopySubresourceRegion(vrIntermediateColorIn[targetEyeIndex]->resource.get(),
			0, 0, 0, 0, sourceTexture, targetRegion.subresource, &targetRegion.box);
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
			VRRenderScaleDevBenchBridge::SubmitFreshnessWork::ColorCopyEyes,
			static_cast<uint32_t>(upscaleMethod));
#endif
		return !MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage peer source copy") &&
		       sanitizeSubmitStageInputEye(targetEyeIndex, targetRegion);
	};

	const auto presentStretchOutput = [&](uint32_t inputWidth, uint32_t inputHeight, VRRenderScalePresentationPath a_path) {
		if (foveatedMaskVisualizationPreview) {
			pairedSubmit.DiscardEyes();
			submitStageRuntimeFSRStereoState = {};
			submitStageFoveatedCenterState = {};
		}
		const bool maskDrawn = foveatedMaskVisualizationPreview && DispatchFoveatedMaskVisualization(eyeIndex, inputWidth, inputHeight);
		if ((!maskDrawn && !StretchSubmitStageEyeOutput(eyeIndex, inputWidth, inputHeight, eyeWidthOut, eyeHeightOut)) ||
			!vrIntermediateColorOut[eyeIndex] || !vrIntermediateColorOut[eyeIndex]->resource) {
			return false;
		}
		if (IsSubmitStageDeviceLost())
			return false;

		clearSubmittedEyeHMDMask();
		if (IsSubmitStageDeviceLost())
			return false;
		if (submitStageMenuFinalCompositeRequested &&
			!ApplyKnownGameMenuFinalComposite(
				eyeIndex,
				*vrIntermediateColorOut[eyeIndex],
				eyeWidthOut,
				eyeHeightOut,
				currentFrame)) {
			PoisonVRMenuFrameTransaction("stretch-menu-composite-failed");
			return false;
		}

		a_outputTexture = *a_inputTexture;
		a_outputTexture.handle = vrIntermediateColorOut[eyeIndex]->resource.get();
		a_outputTexture.eType = vr::TextureType_DirectX;
		a_outputBounds = { 0.0f, 0.0f, 1.0f, 1.0f };
		menuPresentationSucceeded = menuPresentationAttempt;
		setPresentationObservation(
			a_path,
			inputWidth,
			inputHeight,
			eyeWidthIn,
			eyeHeightIn,
			submitPresentationContext || currentMenuPresentationContext || resolutionPlan.knownMenuContextActive || resolutionPlan.menuContextActive,
			transitionPresentationCooldown);
		if (a_path == VRRenderScalePresentationPath::PresentationStretch) {
			a_presentationObservation.stretchReason =
				(a_vendorResumeCooldownAtCycleStart || vendorResumeFrame != 0) ?
					VRPresentationStretchTelemetryPolicy::StretchReason::VendorCooldown :
				deferredDispatchAction == VRVendorRelatchPolicy::DeferredDispatchAction::PresentationStretch ?
					VRPresentationStretchTelemetryPolicy::StretchReason::DeferredRetry :
				a_presentationObservation.loadingOrMenuContext ?
					VRPresentationStretchTelemetryPolicy::StretchReason::LoadingOrMenu :
					VRPresentationStretchTelemetryPolicy::StretchReason::Unattributed;
		}
		if (maskDrawn && vrRenderScaleMode &&
			!UpdateVRSubmitDesktopMirror(eyeIndex, currentFrame, a_compositorCycleToken, sourceTexture, sourceDesc, eyeWidthOut, eyeHeightOut))
			return false;
		ordinarySaveOutputReady = !foveatedMaskVisualizationPreview;
		return true;
	};

	auto presentDeferredVendorOutput = [&]() {
		UnbindUpscalingResources();
		// Source-cache invalidation can hide an earlier eye's history advance.
		RequestHistoryReset();
		if (a_compositorCycleToken != 0) {
			// Intermediate replacement can clear admission during the current submit.
			if (submitStageVendorAdmissionCycle == 0) {
				submitStageVendorAdmissionCycle = a_compositorCycleToken;
				submitStageVendorAdmissionGeneration = activeContractGeneration;
				submitStageVendorAdmissionMethod = static_cast<uint32_t>(upscaleMethod);
				submitStageVendorAdmissionColorContract = sourceColorContract;
				submitStageVendorAdmissionFrame = currentFrame;
				submitStageVendorAdmissionEyeMask = 0;
			}
			if (submitStageVendorAdmissionCycle != a_compositorCycleToken ||
				submitStageVendorAdmissionColorContract != sourceColorContract ||
				!VRVendorRelatchPolicy::IsSameStereoDispatchContract(
					submitStageVendorAdmissionGeneration,
					activeContractGeneration,
					submitStageVendorAdmissionMethod,
					static_cast<uint32_t>(upscaleMethod))) {
				return false;
			}
			submitStageVendorAdmissionPresentationOnly = true;
			submitStageVendorAdmissionExactProviderReady = false;
			submitStageVendorAdmissionAuthoritativeDLSSProfile = false;
			submitStageVendorAdmissionDLSSQualityMode = 0;
			submitStageVendorAdmissionDLSSPreset = kDLSSPresetK;
		}
		return presentStretchOutput(
			eyeWidthIn, eyeHeightIn, VRRenderScalePresentationPath::PresentationStretch);
	};

	auto finalizeSubmitStageEyeOutput = [&](uint32_t targetEyeIndex, Texture2D& targetVendorColorOutput, bool targetSubmitDLSSSharpening,
											bool actualFoveatedOutput,
											uint32_t clearDepthWidth, uint32_t clearDepthHeight, uint32_t clearDepthOffsetX, uint32_t clearDepthOffsetY) -> bool {
		if (targetSubmitDLSSSharpening) {
			// Raw engine motion covers the full eye even when vendor inputs encode only foveated crops.
			MotionSharpening::Region motionRegion{
				.output = { 0, 0, eyeWidthOut, eyeHeightOut },
				.source = { clearDepthOffsetX, clearDepthOffsetY, clearDepthWidth, clearDepthHeight },
				.sourceEye = { targetEyeIndex * eyeWidthIn, 0, eyeWidthIn, eyeHeightIn },
			};
			const auto& regionPlan = foveatedRectCache.Plan();
			if (actualFoveatedOutput && CanDiscardFoveatedPresentationExterior() && targetEyeIndex < 2 &&
				regionPlan.IsValid() && regionPlan.isVR &&
				foveatedRectCache.MatchesExtent(eyeWidthIn, eyeHeightIn, eyeWidthOut, eyeHeightOut)) {
				const bool hasOuterTAA = regionPlan.peripheryTAAOuterScale > 0.0f;
				const FoveatedExterior::Mask mask{
					.scale = hasOuterTAA ? regionPlan.peripheryTAAOuterScale : regionPlan.centerScale,
					.feather = hasOuterTAA ? 0.0f : regionPlan.centerFeather,
					.horizontalScale = regionPlan.centerHorizontalScale,
					.offset = regionPlan.eyes[targetEyeIndex].centerOffset,
				};
				if (mask.IsValid()) {
					motionRegion.foveated.geometry = { mask.scale, mask.feather, mask.horizontalScale, 1.0f };
					motionRegion.foveated.support = { mask.offset.x, mask.offset.y,
						static_cast<float>(FoveatedExterior::kOutputSupportPadding) / eyeWidthOut,
						static_cast<float>(FoveatedExterior::kOutputSupportPadding) / eyeHeightOut };
				}
			}
			const bool currentMotion = submitInputProof.IsValid() && !ShouldResetHistoryThisFrame() &&
			                           !resolutionPlan.menuContextActive && !resolutionPlan.loadingMenuActive && !presentationRenderTarget;
			if (!ApplySubmitStageDLSSSharpening(targetEyeIndex, targetVendorColorOutput,
					currentMotion ? REX::W32::AsReal(motionVector.SRV) : nullptr, motionRegion)) {
				if (IsSubmitStageDeviceLost())
					return false;
				context->CopyResource(vrIntermediateColorOut[targetEyeIndex]->resource.get(), targetVendorColorOutput.resource.get());
				if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage DLSS sharpening fallback copy"))
					return false;
			}
			if (IsSubmitStageDeviceLost())
				return false;
		}
		return true;
	};

	auto finalizeSubmitStagePresentationEyeOutput = [&](uint32_t targetEyeIndex,
														uint32_t clearDepthWidth, uint32_t clearDepthHeight, uint32_t clearDepthOffsetX, uint32_t clearDepthOffsetY) -> bool {
		if (submitStageMenuFinalCompositeRequested) {
			if (!ApplyKnownGameMenuFinalComposite(
					targetEyeIndex,
					*vrIntermediateColorOut[targetEyeIndex],
					eyeWidthOut,
					eyeHeightOut,
					currentFrame)) {
				PoisonVRMenuFrameTransaction("final-menu-composite-failed");
				return false;
			}
		}

		if (!presentationRenderTarget &&
			depth.depthSRV &&
			clearDepthWidth &&
			clearDepthHeight &&
			vrIntermediateColorOut[targetEyeIndex] &&
			vrIntermediateColorOut[targetEyeIndex]->uav) {
			ClearHMDMaskForEye(
				HMDMaskClearPhase::SubmitStageOutput,
				targetEyeIndex,
				vrIntermediateColorOut[targetEyeIndex]->uav.get(),
				REX::W32::AsReal(depth.depthSRV),
				clearDepthWidth,
				clearDepthHeight,
				eyeWidthOut,
				eyeHeightOut,
				clearDepthOffsetX,
				0u,
				clearDepthOffsetY);
			if (IsSubmitStageDeviceLost())
				return false;
		}

		return true;
	};

	const auto vendorPresentation = [&](bool sharpened) {
		VendorPresentation output{
			.usedDLSSSharpening = sharpened,
			.usedMenuFinalComposite = submitStageMenuFinalCompositeRequested,
			.menuLayerGeneration = submitStageMenuLayerGeneration,
		};
#ifdef DEVBENCH_BRIDGE_ENABLED
		captureSubmitStageVendorDispatchEvidence(output);
#endif
		return output;
	};
	const auto vendorPublication = [&](const VRSubmitSourceRegion& region, bool foveated) {
		return PairedSubmit::Publication{
			.region = region,
			.proof = submitInputProof,
			.admission = neuralTemporalAdmission,
			.color = sourceColorContract,
			.frame = currentFrame,
			.cycle = a_compositorCycleToken,
			.generation = activeContractGeneration,
			.method = upscaleMethod,
			.neuralSettingsKey = neuralSettingsKey,
			.inputWidth = eyeWidthIn,
			.inputHeight = eyeHeightIn,
			.outputWidth = eyeWidthOut,
			.outputHeight = eyeHeightOut,
			.foveated = foveated,
			.blendFalloff = foveated ? GetFoveatedBlendFalloff() : FoveatedBlendPolicy::NeutralFalloff,
		};
	};

	auto replayStoredFullEyeVendorOutput = [&](uint32_t targetEyeIndex,
											   bool preferDLSSSharpening,
											   const SubmitStageVendorEyeState& targetEyeState) -> FidelityFX::UpscaleResult {
		if (!vrIntermediateColorIn[targetEyeIndex] || !vrIntermediateColorIn[targetEyeIndex]->resource ||
			!vrIntermediateColorOut[targetEyeIndex] || !vrIntermediateColorOut[targetEyeIndex]->resource ||
			!vrIntermediateColorOut[targetEyeIndex]->uav ||
			!vrIntermediateDepth[targetEyeIndex] || !vrIntermediateDepth[targetEyeIndex]->resource ||
			!vrIntermediateMotionVectors[targetEyeIndex] || !vrIntermediateMotionVectors[targetEyeIndex]->resource ||
			!vrIntermediateReactiveMask[targetEyeIndex] || !vrIntermediateReactiveMask[targetEyeIndex]->resource ||
			!vrIntermediateTransparencyMask[targetEyeIndex] || !vrIntermediateTransparencyMask[targetEyeIndex]->resource ||
			(upscaleMethod == UpscaleMethod::kFSR &&
				(!vrIntermediateLinearDepth[targetEyeIndex] || !vrIntermediateLinearDepth[targetEyeIndex]->resource))) {
			return FidelityFX::UpscaleResult::Failed;
		}

		Texture2D* replayVendorColorOutput = vrIntermediateColorOut[targetEyeIndex].get();
		bool replaySubmitDLSSSharpening = preferDLSSSharpening;
		static bool loggedReplaySharpenerOutputFailure[2] = {};
		if (replaySubmitDLSSSharpening) {
			if (!EnsureSubmitStageDLSSSharpenerTexture(targetEyeIndex, *vrIntermediateColorOut[targetEyeIndex])) {
				LogWarnOnceFmt(
					loggedReplaySharpenerOutputFailure[targetEyeIndex],
					"[Upscaling] Submit-stage DLSS replay sharpening skipped for eye {} because the intermediate output is unavailable.",
					targetEyeIndex);
				replaySubmitDLSSSharpening = false;
			} else {
				replayVendorColorOutput = submitStageDLSSSharpenerTexture[targetEyeIndex].get();
			}
		}
		if (!replayVendorColorOutput || !replayVendorColorOutput->resource || !replayVendorColorOutput->uav)
			return FidelityFX::UpscaleResult::Failed;

		static bool loggedReplayFullEyeSubmitException[2] = {};
		try {
			VendorEyeDispatchParams vendorParams{};
			vendorParams.eyeIndex = targetEyeIndex;
			vendorParams.inputWidth = eyeWidthIn;
			vendorParams.inputHeight = eyeHeightIn;
			vendorParams.outputWidth = eyeWidthOut;
			vendorParams.outputHeight = eyeHeightOut;
			vendorParams.motionVectorScaleX = static_cast<float>(eyeWidthIn);
			vendorParams.motionVectorScaleY = static_cast<float>(eyeHeightIn);
			vendorParams.colorIn = vrIntermediateColorIn[targetEyeIndex]->resource.get();
			vendorParams.depth = upscaleMethod == UpscaleMethod::kFSR ?
			                         vrIntermediateLinearDepth[targetEyeIndex]->resource.get() :
			                         vrIntermediateDepth[targetEyeIndex]->resource.get();
			vendorParams.motionVectors = vrIntermediateMotionVectors[targetEyeIndex]->resource.get();
			vendorParams.reactiveMask = vrIntermediateReactiveMask[targetEyeIndex]->resource.get();
			vendorParams.transparencyMask = vrIntermediateTransparencyMask[targetEyeIndex]->resource.get();
			vendorParams.colorOut = replayVendorColorOutput->resource.get();
			vendorParams.label = "submit-stage full-eye replay";
			applyAuthoritativeDLSSProfile(vendorParams);
			{
				CS_GPU_PASS("Upscaling::SubmitStageUpscale");
				const auto dispatchResult = DispatchVendorEyeRegion(upscaleMethod, vendorParams);
				if (dispatchResult != FidelityFX::UpscaleResult::Ready)
					return dispatchResult;
			}
		} catch (const std::exception& e) {
			UnbindUpscalingResources();
			if (MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage full-eye replay"))
				return FidelityFX::UpscaleResult::Failed;
			LogWarnOnceFmt(
				loggedReplayFullEyeSubmitException[targetEyeIndex],
				"[Upscaling] Submit-stage full-eye {} replay threw for eye {}; keeping the earlier eye output for this frame: {}",
				upscaleMethodName,
				targetEyeIndex,
				e.what());
			return FidelityFX::UpscaleResult::Failed;
		} catch (...) {
			UnbindUpscalingResources();
			if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage full-eye replay"))
				return FidelityFX::UpscaleResult::Failed;
			LogWarnOnceFmt(
				loggedReplayFullEyeSubmitException[targetEyeIndex],
				"[Upscaling] Submit-stage full-eye {} replay threw for eye {}; keeping the earlier eye output for this frame",
				upscaleMethodName,
				targetEyeIndex);
			return FidelityFX::UpscaleResult::Failed;
		}

		if (!finalizeSubmitStageEyeOutput(
				targetEyeIndex,
				*replayVendorColorOutput,
				replaySubmitDLSSSharpening,
				false,
				targetEyeState.depthWidth,
				targetEyeState.depthHeight,
				targetEyeState.depthOffsetX,
				targetEyeState.depthOffsetY) ||
			!finalizeSubmitStagePresentationEyeOutput(
				targetEyeIndex, targetEyeState.depthWidth, targetEyeState.depthHeight,
				targetEyeState.depthOffsetX, targetEyeState.depthOffsetY)) {
			return FidelityFX::UpscaleResult::Failed;
		}

		pairedSubmit.ReplayFullEye(targetEyeIndex, targetEyeState, vendorPresentation(replaySubmitDLSSSharpening));
		return FidelityFX::UpscaleResult::Ready;
	};

	if (presentationOnly) {
		neuralSubmitAdmissionFallbackReason =
			NeuralStereoFallbackReason::SubmitPresentationGate;
		return presentStretchOutput(
			presentationInputWidth,
			presentationInputHeight,
			VRRenderScalePresentationPath::PresentationStretch);
	}

	neuralSubmitAdmissionFallbackReason =
		NeuralStereoFallbackReason::SubmitVendorDispatchFailed;
	if (upscaleMethod == UpscaleMethod::kDLSS)
		streamline.ClearLastDLSSFailureState();

	// A completed stereo batch has already advanced both FSR histories.
	bool vendorSucceeded = reuseRuntimeFSRStereoOutput;
	bool foveatedOutputReady = false;
	if (reuseRuntimeFSRStereoOutput)
		submitStageFSRBatch = &submitStageRuntimeFSRStereoState;
	bool submitNeuralStereoBatchAttempted = false;
	bool submitNeuralStereoBatchFinalized = false;
	const bool neuralSubmitRouteCandidate =
		(shouldUseFoveatedVendorThisEye || fullResolutionNeural) &&
		neuralSubmitBaseEligible;
	const bool neuralSubmitRouteClaimed =
		neuralSubmitRouteCandidate &&
		TryClaimNeuralRenderingRoute(NeuralStereoRouteRole::Submit);
	neuralSubmitRequested =
		neuralSubmitRouteCandidate && neuralSubmitRouteClaimed;
	const auto neuralSubmitSourceProof = neuralSubmitRequested ?
	                                         NeuralRendering::ResolveSubmitStereoSourceProof(
												 a_compositorCycleToken,
												 a_expectedSubmitPairBoundaryToken,
												 a_matchedSubmitPairBoundaryToken,
												 sourceUsesCombinedStereoLayout,
												 sourceDesc.ArraySize,
												 neuralSubmitSourceSignatureProven) :
	                                         NeuralRendering::SubmitStereoSourceProof{};
	neuralSubmitSourceBatchEligible =
		neuralSubmitRequested &&
		peerInputFreshnessProven &&
		neuralSubmitSourceProof.IsValid();
	const bool neuralStereoDecisionChanged =
		neuralSubmitConfigured &&
		!frozenNeuralStereoDecisionForCycle &&
		(!submitStageNeuralStereoState.decisionReady ||
			submitStageNeuralStereoState.compositorCycle != a_compositorCycleToken ||
			submitStageNeuralStereoState.frame != currentFrame ||
			submitStageNeuralStereoState.temporalAdmission.admitted !=
				neuralTemporalAdmission.admitted ||
			submitStageNeuralStereoState.temporalAdmission.retainedWorldFrame !=
				neuralTemporalAdmission.retainedWorldFrame ||
			submitStageNeuralStereoState.temporalAdmission.sourceWorldFrame !=
				neuralTemporalAdmission.sourceWorldFrame ||
			submitStageNeuralStereoState.generation != activeContractGeneration ||
			submitStageNeuralStereoState.settingsKey != neuralSettingsKey ||
			submitStageNeuralStereoState.submitSourceProof.kind !=
				neuralSubmitSourceProof.kind ||
			submitStageNeuralStereoState.submitSourceProof.value !=
				neuralSubmitSourceProof.value ||
			submitStageNeuralStereoState.submitThreadId != currentSubmitThreadId ||
			submitStageNeuralStereoState.submitFlags != a_submitFlags ||
			submitStageNeuralStereoState.menuQueryEpoch != neuralMenuQueryEpoch ||
			submitStageNeuralStereoState.csOverlayOpen != csOverlayOpen ||
			submitStageNeuralStereoState.usedMenuFinalComposite != lateMenuCompositeReady ||
			submitStageNeuralStereoState.menuLayerGeneration != submitStageMenuLayerGeneration ||
			submitStageNeuralStereoState.sourceTexture != sourceTexture);
	if (neuralStereoDecisionChanged) {
		// Center inputs are content-keyed by this source/cycle proof.
		submitStageFoveatedCenterState = {};
		submitStageNeuralStereoState = {};
		submitStageNeuralStereoState.decisionReady = true;
		submitStageNeuralStereoState.sourceBatchEligible = neuralSubmitSourceBatchEligible;
		submitStageNeuralStereoState.sourceSignatureProven = neuralSubmitSourceSignatureProven;
		submitStageNeuralStereoState.neuralRequested = neuralSubmitRequested;
		submitStageNeuralStereoState.temporalAdmission =
			neuralTemporalAdmission;
		submitStageNeuralStereoState.compositorCycle = a_compositorCycleToken;
		submitStageNeuralStereoState.frame = currentFrame;
		submitStageNeuralStereoState.generation = activeContractGeneration;
		submitStageNeuralStereoState.settingsKey = neuralSettingsKey;
		submitStageNeuralStereoState.submitSourceProof = neuralSubmitSourceProof;
		submitStageNeuralStereoState.inputProof = submitInputProof;
		submitStageNeuralStereoState.sourceDepthOwner.copy_from(REX::W32::AsReal(depth.texture));
		submitStageNeuralStereoState.sourceMotionVectorOwner.copy_from(REX::W32::AsReal(motionVector.texture));
		submitStageNeuralStereoState.submitThreadId = currentSubmitThreadId;
		submitStageNeuralStereoState.submitFlags = a_submitFlags;
		submitStageNeuralStereoState.menuQueryEpoch = neuralMenuQueryEpoch;
		submitStageNeuralStereoState.csOverlayOpen = csOverlayOpen;
		submitStageNeuralStereoState.usedMenuFinalComposite = lateMenuCompositeReady;
		submitStageNeuralStereoState.menuLayerGeneration = submitStageMenuLayerGeneration;
		submitStageNeuralStereoState.sourceTexture = sourceTexture;
		submitStageNeuralStereoState.sourceTextureOwner.copy_from(sourceTexture);
	}
	const uint32_t neuralSourceWorldFrame =
		submitStageNeuralStereoState.temporalAdmission.sourceWorldFrame;
	NeuralStereoFallbackReason neuralSubmitFallbackReason = NeuralStereoFallbackReason::None;
	if (!neuralSubmitConfigured)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::NeuralDisabled;
	else if (upscaleMethod != UpscaleMethod::kDLSS && !fullResolutionNeural)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::MethodIneligible;
	else if (!neuralTemporalAdmission.admitted)
		neuralSubmitFallbackReason =
			GetNeuralTemporalFallbackReason(neuralTemporalAdmission);
	else if (settings.foveatedPeripheryMaskVisualization)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::MaskVisualization;
	else if (neuralSubmitFrameGenerationActive)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::FrameGeneration;
	else if (!shouldUseFoveatedVendorThisEye && !fullResolutionNeural)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::RouteIneligible;
	else if (!neuralSubmitRouteClaimed)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::RouteIneligible;
	else if (!neuralSubmitSourceSignatureProven)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::SourceSignatureUnproven;
	else if (!neuralSubmitSourceProof.IsValid() ||
			 !neuralSubmitSourceBatchEligible)
		neuralSubmitFallbackReason = NeuralStereoFallbackReason::SourceBatchUnavailable;
	if (neuralStereoDecisionChanged)
		submitStageNeuralStereoState.fallbackReason = neuralSubmitFallbackReason;
	const auto publishSubmitNeuralRoute = [&](
											  NeuralStereoPairDisposition a_disposition,
											  NeuralStereoFallbackReason a_fallbackReason,
											  bool a_pairComplete) noexcept {
		if (!neuralSubmitConfigured)
			return;
		neuralSubmitRoutePublishedThisCall = true;
		NeuralStereoRouteSnapshot route{
			.valid = true,
			.role = NeuralStereoRouteRole::Submit,
			.compositorCycle = a_compositorCycleToken,
			.frame = currentFrame,
			.generation = activeContractGeneration,
			.arrangement = static_cast<uint32_t>(GetNeuralRenderingArrangement()),
			.insertionPoint = static_cast<uint32_t>(neuralInsertionPoint),
			.requested = neuralSubmitConfigured,
			.eligible = submitStageNeuralStereoState.neuralRequested,
			.sourceBatchEligible = submitStageNeuralStereoState.sourceBatchEligible,
			.sourceSignatureProven = submitStageNeuralStereoState.sourceSignatureProven,
			.pairComplete = a_pairComplete,
			.colorBuffersHDRKnown = neuralSubmitColorBuffersHDR.has_value(),
			.colorBuffersHDR = neuralSubmitColorBuffersHDR.value_or(false),
			.hdrRequired = false,
			.frameGenerationActive = neuralSubmitFrameGenerationActive,
			.frameGenerationGatePassed = !neuralSubmitFrameGenerationActive,
			.hardMenuBlocked = hardMenuBlocked,
			.lateMenuCompositeReady = lateMenuCompositeReady,
			.csOverlayOpen = csOverlayOpen,
			.menuContinuityAllowed = menuContinuityAllowed,
			.temporalAdmission = submitStageNeuralStereoState.temporalAdmission,
			.disposition = a_disposition,
			.fallbackReason = a_fallbackReason,
			.preparedEyeMask = submitStageNeuralStereoState.preparedEyeMask,
			.attemptedEyeMask = submitStageNeuralStereoState.attemptedEyeMask,
			.appliedEyeMask = submitStageNeuralStereoState.successfulEyeMask,
			.bypassedEyeMask = submitStageNeuralStereoState.bypassedEyeMask,
			.committedEyeMask = submitStageNeuralStereoState.committedEyeMask,
			.dlssEyeMask = submitStageNeuralStereoState.dlssEyeMask,
		};
		submitStageNeuralStereoState.publishedRoute = route;
		PublishNeuralStereoRouteSnapshot(route);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_pairComplete && NeuralRendering::Color::Registry::Instance().CaptureEvidenceEnabled()) {
			std::scoped_lock captureLock(neuralCaptureMutex);
			submitStageNeuralStereoState.publishedCapture = neuralCaptureRecords[1];
		}
#endif
	};
	if (neuralStereoDecisionChanged && !neuralSubmitSourceBatchEligible) {
		const auto disposition =
			neuralSubmitConfigured && (upscaleMethod == UpscaleMethod::kDLSS || fullResolutionNeural) ?
				NeuralStereoPairDisposition::NormalDLSSPair :
				NeuralStereoPairDisposition::NotRequested;
		publishSubmitNeuralRoute(disposition, neuralSubmitFallbackReason, false);
	}

	if (neuralSubmitRequested && !neuralSubmitSourceBatchEligible) {
		static bool loggedNeuralStereoSourceFallback = false;
		LogWarnOnceFmt(
			loggedNeuralStereoSourceFallback,
			"[DLSSNR][Stereo] Submit-stage NR disabled because a coherent two-eye source/cycle proof is unavailable; normal DLSS remains active (cycle={}, expectedBoundary={}, matchedBoundary={}, sourceProof={}, combined={}, array={}, signatureProven={})",
			a_compositorCycleToken,
			a_expectedSubmitPairBoundaryToken,
			a_matchedSubmitPairBoundaryToken,
			NeuralRendering::GetSubmitStereoSourceProofName(
				neuralSubmitSourceProof.kind),
			sourceUsesCombinedStereoLayout,
			sourceDesc.ArraySize,
			neuralSubmitSourceSignatureProven);
	}
	if (neuralSubmitRequested &&
		neuralSubmitSourceProof.kind ==
			NeuralRendering::SubmitStereoSourceProofKind::CombinedTextureCycle) {
		static bool loggedCombinedTextureCycleProof = false;
		if (!loggedCombinedTextureCycleProof) {
			loggedCombinedTextureCycleProof = true;
			logger::info(
				"[DLSSNR][Stereo] Submit-stage stereo source admitted with sourceProof={} (cycle={}, expectedBoundary={}, matchedBoundary={})",
				NeuralRendering::GetSubmitStereoSourceProofName(
					neuralSubmitSourceProof.kind),
				a_compositorCycleToken,
				a_expectedSubmitPairBoundaryToken,
				a_matchedSubmitPairBoundaryToken);
		}
	}

	if (neuralSubmitSourceBatchEligible &&
		submitStageNeuralStereoState.sourceBatchEligible &&
		!submitStageNeuralStereoState.preflightFailed &&
		!submitStageNeuralStereoState.OutputsReady()) {
		const auto unbindStereoTransaction = [&]() noexcept {
			try {
				UnbindUpscalingResources();
			} catch (...) {
			}
		};
		const auto resolveStereoTransactionException = [&]() noexcept {
			RequestHistoryReset();
			const bool pairCommitted =
				submitStageNeuralStereoState.OutputsReady() &&
				submitStageNeuralStereoState.Output(0) &&
				submitStageNeuralStereoState.Output(0)->resource &&
				submitStageNeuralStereoState.Output(1) &&
				submitStageNeuralStereoState.Output(1)->resource;
			if (pairCommitted) {
				submitDLSSSharpening = false;
				vendorColorOutput =
					submitStageNeuralStereoState.Output(eyeIndex);
				vendorSucceeded = true;
				submitNeuralStereoBatchFinalized = true;
				publishSubmitNeuralRoute(
					submitStageNeuralStereoState.neuralApplied ?
						NeuralStereoPairDisposition::NeuralPair :
						NeuralStereoPairDisposition::NormalDLSSPair,
					submitStageNeuralStereoState.neuralApplied ?
						NeuralStereoFallbackReason::None :
						submitStageNeuralStereoState.fallbackReason,
					true);
				return;
			}

			pairedSubmit.DiscardEyes();
			submitStageFoveatedCenterState = {};
			submitStageNeuralStereoState.preflightFailed = true;
			submitStageNeuralStereoState.fallbackReason =
				NeuralStereoFallbackReason::StereoDispatchFailed;
			publishSubmitNeuralRoute(
				NeuralStereoPairDisposition::FallbackRequired,
				NeuralStereoFallbackReason::StereoDispatchFailed,
				false);
			submitStageForceFullEyeVendorFallback = true;
			ArmSubmitStageFoveatedVendorRetryBackoff(currentFrame, upscaleMethod);
		};
		try {
			const uint32_t otherEyeIndex = eyeIndex ^ 1u;
			const auto otherSourceRegion = ResolveVRSubmitSourceRegion(
				sourceDesc,
				otherEyeIndex,
				sourceEyeWidthIn,
				sourceEyeHeightIn,
				sourceStereoLayout,
				sourceUsesCombinedStereoLayout,
				false,
				nullptr);
			std::array<VRSubmitSourceRegion, 2> stereoSourceRegions{};
			stereoSourceRegions[eyeIndex] = sourceRegion;
			stereoSourceRegions[otherEyeIndex] = otherSourceRegion;
			bool stereoBatchSucceeded =
				otherSourceRegion.valid &&
				otherSourceRegion.matchesExpectedSize &&
				prepareSubmitStageColorInput(otherEyeIndex, otherSourceRegion);

			bool pairSharpening = submitDLSSSharpeningRequested;
			std::array<Texture2D*, 2> stereoVendorOutputs{
				vrIntermediateColorOut[0].get(),
				vrIntermediateColorOut[1].get()
			};
			if (stereoBatchSucceeded && pairSharpening) {
				for (uint32_t stereoEye = 0; stereoEye < stereoVendorOutputs.size(); ++stereoEye) {
					if (!vrIntermediateColorOut[stereoEye] ||
						!EnsureSubmitStageDLSSSharpenerTexture(stereoEye, *vrIntermediateColorOut[stereoEye])) {
						pairSharpening = false;
						break;
					}
				}
			}
			if (!pairSharpening) {
				stereoVendorOutputs = {
					vrIntermediateColorOut[0].get(),
					vrIntermediateColorOut[1].get()
				};
			} else {
				stereoVendorOutputs = {
					submitStageDLSSSharpenerTexture[0].get(),
					submitStageDLSSSharpenerTexture[1].get()
				};
			}
			for (auto* output : stereoVendorOutputs) {
				stereoBatchSucceeded = stereoBatchSucceeded &&
				                       output && output->resource && output->uav;
			}
			if (!stereoBatchSucceeded) {
				pairedSubmit.DiscardEyes();
				submitStageFoveatedCenterState = {};
				submitStageNeuralStereoState.preflightFailed = true;
				submitStageNeuralStereoState.fallbackReason =
					NeuralStereoFallbackReason::StereoPreflightFailed;
				publishSubmitNeuralRoute(
					NeuralStereoPairDisposition::FallbackRequired,
					NeuralStereoFallbackReason::StereoPreflightFailed,
					false);
			}

			std::array<NeuralCenterDispatchResult, 2> neuralResults{};
			std::array<NeuralRendering::RendererApplyArgs, 2> neuralBatchArgs{};
			auto resolveAbortedCharacterPreparations = ScopeExit([&]() noexcept {
				ResolveAbortedCharacterFeature18Preparations(
					neuralResults, neuralBatchArgs);
			});
			const bool batchedStereo = settings.neuralRenderingBatchedStereo;
			const bool directCommit = settings.neuralRenderingDirectCommit;
			const bool finalLdrInsertion =
				neuralInsertionPoint ==
				NeuralRendering::InsertionPoint::FinalLdrPreUi;
			if (stereoBatchSucceeded) {
				submitNeuralStereoBatchAttempted = true;
				for (uint32_t stereoEye = 0; stereoEye < neuralResults.size(); ++stereoEye) {
					const auto& region = stereoSourceRegions[stereoEye];
					if (fullResolutionNeural) {
						VendorEyeDispatchParams params{};
						params.eyeIndex = stereoEye;
						params.inputWidth = eyeWidthIn;
						params.inputHeight = eyeHeightIn;
						params.outputWidth = eyeWidthOut;
						params.outputHeight = eyeHeightOut;
						params.motionVectorScaleX = static_cast<float>(eyeWidthIn);
						params.motionVectorScaleY = static_cast<float>(eyeHeightIn);
						params.colorIn = vrIntermediateColorIn[stereoEye]->resource.get();
						params.depth = upscaleMethod == UpscaleMethod::kFSR ?
						                   vrIntermediateLinearDepth[stereoEye]->resource.get() :
						                   vrIntermediateDepth[stereoEye]->resource.get();
						params.motionVectors = vrIntermediateMotionVectors[stereoEye]->resource.get();
						params.reactiveMask = vrIntermediateReactiveMask[stereoEye]->resource.get();
						params.transparencyMask = vrIntermediateTransparencyMask[stereoEye]->resource.get();
						params.colorOut = stereoVendorOutputs[stereoEye]->resource.get();
						params.label = "submit-stage full-resolution neural base";
						applyAuthoritativeDLSSProfile(params);
						CS_GPU_PASS("Upscaling::SubmitStageUpscale");
						const auto result = DispatchVendorEyeRegion(upscaleMethod, params);
						if (result == FidelityFX::UpscaleResult::Deferred)
							return presentDeferredVendorOutput();
						if (result != FidelityFX::UpscaleResult::Ready) {
							stereoBatchSucceeded = false;
							break;
						}
						neuralResults[stereoEye].dlssEvaluated = upscaleMethod == UpscaleMethod::kDLSS;
						continue;
					}
					const auto neuralVendorResult = DispatchSubmitStageFoveatedVendorEye(
						upscaleMethod,
						stereoEye,
						eyeWidthIn,
						eyeHeightIn,
						eyeWidthOut,
						eyeHeightOut,
						pairSharpening,
						stereoVendorOutputs[stereoEye]->resource.get(),
						stereoVendorOutputs[stereoEye]->uav.get(),
						region.subresource,
						&region.box,
						finalLdrInsertion ?
							NeuralCenterPhase::Disabled :
							NeuralCenterPhase::Stage,
						false,
						&neuralResults[stereoEye],
						directCommit,
						false,
						&neuralBatchArgs[stereoEye],
						neuralSourceWorldFrame,
						activeContractGeneration);
					if (neuralVendorResult == FidelityFX::UpscaleResult::Deferred)
						return presentDeferredVendorOutput();
					if (neuralVendorResult != FidelityFX::UpscaleResult::Ready) {
						stereoBatchSucceeded = false;
						break;
					}
				}
			}

			uint32_t preparedEyeMask = 0;
			bool neuralPairApplied = false;
			bool neuralPairBypassed = false;
			NeuralStereoFallbackReason neuralPairFallbackReason =
				NeuralStereoFallbackReason::NeuralEvaluationFailed;
			std::array<NeuralCenterDispatchResult, 2> resolveResults{};
			if (stereoBatchSucceeded && !finalLdrInsertion) {
				const auto neuralEvaluation = EvaluatePreparedNeuralStereo(
					*this,
					neuralResults,
					neuralBatchArgs,
					batchedStereo,
					NeuralStereoRouteRole::Submit);
				preparedEyeMask = neuralEvaluation.preparedEyeMask;
				neuralPairApplied = neuralEvaluation.pairApplied;
				neuralPairBypassed = neuralEvaluation.pairBypassed;
				if (neuralPairBypassed)
					neuralPairFallbackReason = NeuralStereoFallbackReason::None;
				for (uint32_t stereoEye = 0; stereoEye < neuralResults.size(); ++stereoEye) {
					const uint32_t eyeBit = 1u << stereoEye;
					const auto& region = stereoSourceRegions[stereoEye];
					const auto neuralVendorResult = DispatchSubmitStageFoveatedVendorEye(
						upscaleMethod,
						stereoEye,
						eyeWidthIn,
						eyeHeightIn,
						eyeWidthOut,
						eyeHeightOut,
						pairSharpening,
						stereoVendorOutputs[stereoEye]->resource.get(),
						stereoVendorOutputs[stereoEye]->uav.get(),
						region.subresource,
						&region.box,
						NeuralCenterPhase::Resolve,
						(neuralEvaluation.successfulEyeMask & eyeBit) != 0,
						&resolveResults[stereoEye],
						directCommit,
						directCommit &&
							BuildNeuralCenterEyeMask(
								neuralResults,
								&NeuralCenterDispatchResult::attempted) != 0,
						batchedStereo ?
							&neuralBatchArgs[stereoEye] :
							nullptr,
						neuralSourceWorldFrame,
						activeContractGeneration);
					if (neuralVendorResult == FidelityFX::UpscaleResult::Deferred)
						return presentDeferredVendorOutput();
					if (neuralVendorResult != FidelityFX::UpscaleResult::Ready) {
						stereoBatchSucceeded = false;
						break;
					}
					neuralResults[stereoEye].requested =
						neuralResults[stereoEye].requested || resolveResults[stereoEye].requested;
					neuralResults[stereoEye].attempted =
						neuralResults[stereoEye].attempted || resolveResults[stereoEye].attempted;
					neuralResults[stereoEye].prepared =
						neuralResults[stereoEye].prepared || resolveResults[stereoEye].prepared;
					neuralResults[stereoEye].applied =
						resolveResults[stereoEye].applied;
					neuralResults[stereoEye].bypassed =
						(neuralEvaluation.bypassedEyeMask & eyeBit) != 0;
					neuralResults[stereoEye].dlssEvaluated =
						neuralResults[stereoEye].dlssEvaluated || resolveResults[stereoEye].dlssEvaluated;
				}
			}
			if (stereoBatchSucceeded) {
				for (uint32_t stereoEye = 0; stereoEye < neuralResults.size(); ++stereoEye) {
					const auto& region = stereoSourceRegions[stereoEye];
					if (!finalizeSubmitStageEyeOutput(
							stereoEye, *stereoVendorOutputs[stereoEye], pairSharpening, !fullResolutionNeural,
							region.depthWidth, region.depthHeight, region.depthOffsetX, region.depthOffsetY)) {
						stereoBatchSucceeded = false;
						break;
					}
				}
			}
			const bool lateNeuralGuidesReady = !fullResolutionNeural ||
			                                   (stereoBatchSucceeded && PrepareFullResolutionNeuralInputs(
																			eyeWidthIn, eyeHeightIn, eyeWidthOut, eyeHeightOut,
																			NeuralStereoRouteRole::Submit, neuralSourceWorldFrame,
																			std::max<uint64_t>(activeContractGeneration, 1u)));
			if (!lateNeuralGuidesReady)
				neuralPairFallbackReason = NeuralStereoFallbackReason::StereoPreflightFailed;
			if (stereoBatchSucceeded && finalLdrInsertion && lateNeuralGuidesReady) {
				std::array<FinalLdrNeuralEyeTarget, 2> lateTargets{};
				for (uint32_t stereoEye = 0; stereoEye < lateTargets.size(); ++stereoEye) {
					lateTargets[stereoEye] = {
						.resource = vrIntermediateColorOut[stereoEye]->resource.get(),
						.uav = vrIntermediateColorOut[stereoEye]->uav.get(),
						.subresource = 0,
						.baseOffsetX = 0,
					};
					neuralResults[stereoEye].requested = true;
				}
				FinalLdrNeuralResult lateResult{};
				neuralPairApplied = ApplyFinalLdrNeuralStereo(
					NeuralStereoRouteRole::Submit, lateTargets,
					eyeWidthIn, eyeHeightIn, eyeWidthOut, eyeHeightOut,
					std::max<uint64_t>(activeContractGeneration, 1u),
					neuralSourceWorldFrame,
					lateResult);
				preparedEyeMask = lateResult.preparedEyeMask;
				neuralPairBypassed = lateResult.bypassedNoCharacters;
				if (neuralPairBypassed)
					neuralPairFallbackReason = NeuralStereoFallbackReason::None;
				if (!neuralPairApplied && lateResult.preparedEyeMask == 0) {
					neuralPairFallbackReason =
						NeuralStereoFallbackReason::StereoPreflightFailed;
				}
				for (uint32_t stereoEye = 0; stereoEye < neuralResults.size(); ++stereoEye) {
					const uint32_t eyeBit = 1u << stereoEye;
					neuralResults[stereoEye].prepared =
						(lateResult.preparedEyeMask & eyeBit) != 0;
					neuralResults[stereoEye].attempted =
						(lateResult.attemptedEyeMask & eyeBit) != 0;
					neuralResults[stereoEye].applied =
						(lateResult.appliedEyeMask & eyeBit) != 0 &&
						(lateResult.committedEyeMask & eyeBit) != 0;
					neuralResults[stereoEye].bypassed =
						(lateResult.bypassedEyeMask & eyeBit) != 0;
				}
			}
			if (stereoBatchSucceeded) {
				for (uint32_t stereoEye = 0; stereoEye < neuralResults.size(); ++stereoEye) {
					const auto& region = stereoSourceRegions[stereoEye];
					if (!finalizeSubmitStagePresentationEyeOutput(
							stereoEye, region.depthWidth, region.depthHeight,
							region.depthOffsetX, region.depthOffsetY)) {
						stereoBatchSucceeded = false;
						break;
					}
				}
			}

			const uint32_t successfulEyeMask = BuildNeuralCenterEyeMask(
				neuralResults, &NeuralCenterDispatchResult::applied);
			const uint32_t bypassedEyeMask = BuildNeuralCenterEyeMask(
				neuralResults, &NeuralCenterDispatchResult::bypassed);
			neuralPairApplied = neuralPairApplied &&
			                    NeuralRendering::IsCompleteNeuralStereoResult(
									successfulEyeMask, bypassedEyeMask);
			const uint32_t attemptedEyeMask = BuildNeuralCenterEyeMask(
				neuralResults, &NeuralCenterDispatchResult::attempted);
			const uint32_t dlssEyeMask = BuildNeuralCenterEyeMask(
				neuralResults, &NeuralCenterDispatchResult::dlssEvaluated);
			submitStageNeuralStereoState.preparedEyeMask = preparedEyeMask;
			submitStageNeuralStereoState.attemptedEyeMask = attemptedEyeMask;
			submitStageNeuralStereoState.successfulEyeMask = successfulEyeMask;
			submitStageNeuralStereoState.bypassedEyeMask = bypassedEyeMask;
			submitStageNeuralStereoState.dlssEyeMask = dlssEyeMask;
			submitStageNeuralStereoState.neuralApplied = neuralPairApplied;
			eastl::unique_ptr<Texture2D> retainedOutputs[2];
			if (stereoBatchSucceeded) {
				const auto retainOutput = [](Texture2D* a_source) {
					if (!a_source || !a_source->resource || !a_source->srv || !a_source->uav)
						return eastl::unique_ptr<Texture2D>{};

					auto* resource = a_source->resource.get();
					resource->AddRef();
					auto* retained = new (std::nothrow) Texture2D(resource);
					if (!retained) {
						resource->Release();
						return eastl::unique_ptr<Texture2D>{};
					}
					retained->srv = a_source->srv;
					retained->uav = a_source->uav;
					retained->rtv = a_source->rtv;
					retained->dsv = a_source->dsv;
					return eastl::unique_ptr<Texture2D>{ retained };
				};
				for (uint32_t stereoEye = 0; stereoEye < 2; ++stereoEye) {
					retainedOutputs[stereoEye] =
						retainOutput(vrIntermediateColorOut[stereoEye].get());
					if (!retainedOutputs[stereoEye]) {
						stereoBatchSucceeded = false;
						break;
					}
				}
			}
			if (stereoBatchSucceeded) {
				submitStageNeuralStereoState.publishedColorSpace =
					a_inputTexture->eColorSpace;
				submitStageNeuralStereoState.publishedSourceDesc = sourceDesc;
				submitStageNeuralStereoState.publishedSourceEyeWidth = sourceEyeWidthIn;
				submitStageNeuralStereoState.publishedSourceEyeHeight = sourceEyeHeightIn;
				submitStageNeuralStereoState.publishedSourceUsesCombinedStereoLayout =
					sourceUsesCombinedStereoLayout;
				for (uint32_t stereoEye = 0; stereoEye < 2; ++stereoEye) {
					const auto& publishedRegion = stereoSourceRegions[stereoEye];
					submitStageNeuralStereoState.publishedSourceRegionValid[stereoEye] =
						publishedRegion.valid && publishedRegion.matchesExpectedSize;
					submitStageNeuralStereoState.publishedSourceSubresources[stereoEye] =
						publishedRegion.subresource;
					submitStageNeuralStereoState.publishedSourceBoxes[stereoEye] =
						publishedRegion.box;
					submitStageNeuralStereoState.publishedDepthOffsetX[stereoEye] =
						publishedRegion.depthOffsetX;
					submitStageNeuralStereoState.publishedDepthOffsetY[stereoEye] =
						publishedRegion.depthOffsetY;
					submitStageNeuralStereoState.publishedDepthWidth[stereoEye] =
						publishedRegion.depthWidth;
					submitStageNeuralStereoState.publishedDepthHeight[stereoEye] =
						publishedRegion.depthHeight;
					submitStageNeuralStereoState.publishedPresentationObservations[stereoEye] =
						makePresentationObservation(
							stereoEye,
							VRRenderScalePresentationPath::VendorEvaluated,
							eyeWidthIn,
							eyeHeightIn,
							eyeWidthIn,
							eyeHeightIn,
							false,
							false);
				}
				for (uint32_t stereoEye = 0; stereoEye < neuralResults.size(); ++stereoEye) {
					const auto& region = stereoSourceRegions[stereoEye];
					const auto presentation = vendorPresentation(pairSharpening);
					pairedSubmit.Publish(stereoEye, vendorPublication(region, !fullResolutionNeural), presentation);
#ifdef DEVBENCH_BRIDGE_ENABLED
					auto& observation = submitStageNeuralStereoState.publishedPresentationObservations[stereoEye];
					observation.vendorBackend = presentation.vendorBackend;
					observation.vendorDispatchFrame = presentation.vendorDispatchFrame;
					observation.vendorDispatchSerial = presentation.vendorDispatchSerial;
					observation.vendorRuntimeFallback = presentation.vendorRuntimeFallback;
#endif
					RecordVRRenderScaleFidelityObservation(
						upscaleMethod,
						stereoEye,
						true,
						activeContractGeneration,
						eyeWidthIn,
						eyeHeightIn,
						eyeWidthOut,
						eyeHeightOut,
						true);
				}
				submitStageNeuralStereoState.mirrorConsumed = false;
				submitStageNeuralStereoState.committedEyeMask =
					neuralPairApplied ? successfulEyeMask : 0u;
				submitStageNeuralStereoState.fallbackReason = neuralPairApplied ?
				                                                  NeuralStereoFallbackReason::None :
				                                                  neuralPairFallbackReason;
				// This is the irreversible cycle commit. Later telemetry is best-effort
				// and must never downgrade the retained pair to Original.
				submitStageNeuralStereoState.CommitPair(retainedOutputs);
				submitDLSSSharpening = pairSharpening;
				vendorColorOutput = stereoVendorOutputs[eyeIndex];
				vendorSucceeded = true;
				submitNeuralStereoBatchFinalized = true;
				publishSubmitNeuralRoute(
					neuralPairApplied ?
						NeuralStereoPairDisposition::NeuralPair :
						NeuralStereoPairDisposition::NormalDLSSPair,
					neuralPairApplied ?
						NeuralStereoFallbackReason::None :
						neuralPairFallbackReason,
					true);
				static bool loggedNeuralStereoSuccess = false;
				if (!loggedNeuralStereoSuccess) {
					loggedNeuralStereoSuccess = true;
					logger::info(
						"[DLSSNR][Stereo] Submit-stage two-eye transaction ready: arrangement={}, insertionPoint={}, neuralApplied={}, preparedMask=0x{:X}, attemptedMask=0x{:X}, successMask=0x{:X}",
						NeuralRendering::GetPipelineArrangementName(),
						NeuralRendering::GetInsertionPointName(neuralInsertionPoint),
						neuralPairApplied,
						preparedEyeMask,
						attemptedEyeMask,
						successfulEyeMask);
				}
			} else if (submitNeuralStereoBatchAttempted) {
				pairedSubmit.DiscardEyes();
				submitStageFoveatedCenterState = {};
				submitStageNeuralStereoState.preflightFailed = true;
				submitStageNeuralStereoState.fallbackReason =
					NeuralStereoFallbackReason::StereoDispatchFailed;
				publishSubmitNeuralRoute(
					NeuralStereoPairDisposition::FallbackRequired,
					NeuralStereoFallbackReason::StereoDispatchFailed,
					false);
				submitStageForceFullEyeVendorFallback = true;
				RequestHistoryReset();
				ArmSubmitStageFoveatedVendorRetryBackoff(currentFrame, upscaleMethod);
			}
		} catch (const std::exception& e) {
			unbindStereoTransaction();
			bool deviceRemoved = false;
			try {
				deviceRemoved = MarkSubmitStageDeviceLostIfNeeded(
					e,
					"submit-stage neural stereo transaction");
			} catch (...) {
			}
			resolveStereoTransactionException();
			if (!deviceRemoved) {
				static bool loggedNeuralStereoTransactionException = false;
				try {
					LogWarnOnceFmt(
						loggedNeuralStereoTransactionException,
						"[DLSSNR][Stereo] Submit-stage two-eye transaction threw; using the cycle-owned fallback: {}",
						e.what());
				} catch (...) {
				}
			}
		} catch (...) {
			unbindStereoTransaction();
			bool deviceRemoved = false;
			try {
				deviceRemoved = MarkSubmitStageDeviceLostIfDeviceRemoved(
					"submit-stage neural stereo transaction");
			} catch (...) {
			}
			resolveStereoTransactionException();
			if (!deviceRemoved) {
				static bool loggedNeuralStereoTransactionException = false;
				try {
					LogWarnOnceFmt(
						loggedNeuralStereoTransactionException,
						"[DLSSNR][Stereo] Submit-stage two-eye transaction threw; using the cycle-owned fallback");
				} catch (...) {
				}
			}
		}
	}
	if (submitStageNeuralStereoState.preflightFailed && !vendorSucceeded) {
		// No source-independent two-eye stretch pair exists here. Commit Original
		// for the whole cycle instead of allowing first-eye stretch/peer-original.
		return false;
	}

	if (shouldUseFoveatedVendorThisEye &&
		!submitNeuralStereoBatchAttempted &&
		!vendorSucceeded) {
		static bool loggedFoveatedSubmitException[2] = {};
		try {
			{
				CS_GPU_PASS("Upscaling::SubmitStageUpscale");
				const auto foveatedResult = DispatchSubmitStageFoveatedVendorEye(
					upscaleMethod,
					eyeIndex,
					eyeWidthIn,
					eyeHeightIn,
					eyeWidthOut,
					eyeHeightOut,
					submitDLSSSharpening,
					vendorColorOutput->resource.get(),
					vendorColorOutput->uav.get(),
					sourceSubresource,
					&colorBox);
				if (foveatedResult == FidelityFX::UpscaleResult::Deferred)
					return presentDeferredVendorOutput();
				vendorSucceeded = foveatedResult == FidelityFX::UpscaleResult::Ready;
			}
		} catch (const std::exception& e) {
			UnbindUpscalingResources();
			if (MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage foveated vendor dispatch"))
				return false;
			LogWarnOnceFmt(
				loggedFoveatedSubmitException[eyeIndex],
				"[Upscaling] Submit-stage foveated {} threw for eye {}; using fallback path: {}",
				upscaleMethodName,
				eyeIndex,
				e.what());
			vendorSucceeded = false;
		} catch (...) {
			UnbindUpscalingResources();
			if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage foveated vendor dispatch"))
				return false;
			LogWarnOnceFmt(
				loggedFoveatedSubmitException[eyeIndex],
				"[Upscaling] Submit-stage foveated {} threw for eye {}; using fallback path",
				upscaleMethodName,
				eyeIndex);
			vendorSucceeded = false;
		}
		if (!vendorSucceeded && MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage foveated vendor dispatch"))
			return false;
		foveatedOutputReady = vendorSucceeded;
		if (!vendorSucceeded) {
			submitStageForceFullEyeVendorFallback = true;
			RequestHistoryReset();
			ArmSubmitStageFoveatedVendorRetryBackoff(currentFrame, upscaleMethod);
			if (globals::state && globals::state->IsDeveloperMode()) {
				static uint32_t loggedFoveatedFallbackDiagCount[2] = {};
				static uint32_t loggedFoveatedFallbackDiagFrame[2] = {};
				const uint32_t boundedEyeIndex = std::min(eyeIndex, 1u);
				const bool logFoveatedFallbackDiag =
					loggedFoveatedFallbackDiagCount[boundedEyeIndex] < 12u ||
					(loggedFoveatedFallbackDiagFrame[boundedEyeIndex] != 0 &&
						currentFrame - loggedFoveatedFallbackDiagFrame[boundedEyeIndex] >= 300u);
				++loggedFoveatedFallbackDiagCount[boundedEyeIndex];
				if (logFoveatedFallbackDiag) {
					loggedFoveatedFallbackDiagFrame[boundedEyeIndex] = currentFrame;
					logger::debug(
						"[Upscaling][VendorDiag] Submit-stage foveated vendor fallback armed. method={} eye={} frame={} retryFrame={} input={}x{} output={}x{} source={}x{} array={} fmt={} sourceRegion={}x{} box=({},{})->({},{}) expected={}x{} presentationOnly={} transitionBypass={} menuPause={} maskPreview={} backoffWasActive={} preparedFoveatedEncode={} forceFullEyeFallback={} submitBoundsFallback={} sourceCombined={} boundsCombined={}",
						upscaleMethodName,
						eyeIndex,
						currentFrame,
						currentFrame + kVRSubmitStageFoveatedFailureRetryFrames,
						eyeWidthIn,
						eyeHeightIn,
						eyeWidthOut,
						eyeHeightOut,
						sourceDesc.Width,
						sourceDesc.Height,
						sourceDesc.ArraySize,
						magic_enum::enum_name(sourceDesc.Format),
						sourceRegion.width,
						sourceRegion.height,
						sourceRegion.box.left,
						sourceRegion.box.top,
						sourceRegion.box.right,
						sourceRegion.box.bottom,
						sourceEyeWidthIn,
						sourceEyeHeightIn,
						presentationOnly,
						foveatedTransitionBypass,
						sceneFeatureMenuPauseContext,
						foveatedMaskVisualizationPreview,
						foveatedFailureBackoffActive,
						submitStagePreparedFrameFoveatedRegionEncode,
						submitStageForceFullEyeVendorFallback,
						false,
						sourceUsesCombinedStereoLayout,
						inputBoundsUseCombinedStereoSpace);
				}
			}
			static bool loggedFoveatedSubmitFallback[2] = {};
			if (!loggedFoveatedSubmitFallback[eyeIndex]) {
				logger::warn(
					"[Upscaling] Submit-stage foveated {} failed for eye {}; using stretch fallback for this frame and retrying foveated dispatch after a short backoff.",
					upscaleMethodName,
					eyeIndex);
				loggedFoveatedSubmitFallback[eyeIndex] = true;
			}
		}
	}

	const uint32_t otherEyeIndex = eyeIndex ^ 1u;
	bool fullEyeVendorFallbackAvailable =
		!(upscaleMethod == UpscaleMethod::kDLSS &&
			foveatedRequested &&
			submitStageForceFullEyeVendorFallback);
	// Re-encoding can invalidate the paired state. Snapshot only an admitted replay.
	std::optional<SubmitStageVendorEyeState> replayEye;
	if (!vendorSucceeded && fullEyeVendorFallbackAvailable && peerInputFreshnessProven) {
		const auto& peer = pairedSubmit.Eye(otherEyeIndex);
		if (peer.usedFoveatedVendorPath && vendorEyeStateMatchesCurrentContract(peer) &&
			VRSubmitInputFreshnessPolicy::MatchesProducerProof(peer.inputProof, submitInputProof))
			replayEye.emplace(peer);
	}

	if (!vendorSucceeded && fullEyeVendorFallbackAvailable && submitStagePreparedFrameFoveatedRegionEncode) {
		bool encodedFoveatedRegions = false;
		fullEyeVendorFallbackAvailable = EncodeSubmitStageVRInputs(
			sourceTexture,
			REX::W32::AsReal(motionVector.texture),
			REX::W32::AsReal(depth.texture),
			eyeWidthIn,
			eyeHeightIn,
			eyeWidthOut,
			eyeHeightOut,
			submitStageNeedsRawDepthInput,
			false,
			&encodedFoveatedRegions,
			activeContractGeneration,
			requiredPreparedEyeMask);
		if (IsSubmitStageDeviceLost())
			return false;

		if (fullEyeVendorFallbackAvailable) {
			recordPreparedInputs(false);
			runtimeFSRStereoResourcesReady =
				refreshRuntimeFSRStereoRegions();
		} else {
			static bool loggedFullEyeEncodeFailure[2] = {};
			if (!loggedFullEyeEncodeFailure[eyeIndex]) {
				logger::warn(
					"[Upscaling] Submit-stage full-eye {} fallback skipped for eye {} because full input encode failed after foveated dispatch fallback.",
					upscaleMethodName,
					eyeIndex);
				loggedFullEyeEncodeFailure[eyeIndex] = true;
			}
		}
	}

	if (!vendorSucceeded && fullEyeVendorFallbackAvailable) {
		bool runtimeStereoDispatchFailed = false;
		if (runtimeFSRStereoResourcesReady) {
			const auto& otherSourceRegion =
				canonicalSourceRegions[otherEyeIndex];
			// Peer input is legal only inside the exact engine pair producer scope.
			context->CopySubresourceRegion(
				vrIntermediateColorIn[otherEyeIndex]->resource.get(),
				0,
				0,
				0,
				0,
				sourceTexture,
				otherSourceRegion.subresource,
				&otherSourceRegion.box);
#ifdef DEVBENCH_BRIDGE_ENABLED
			VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
				VRRenderScaleDevBenchBridge::SubmitFreshnessWork::ColorCopyEyes,
				static_cast<uint32_t>(upscaleMethod));
#endif
			submitStageRuntimeFSRStereoState = {};
			if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage stereo source copy"))
				return false;
			const bool peerInputSanitized =
				sanitizeSubmitStageInputEye(otherEyeIndex, otherSourceRegion);
			if (!peerInputSanitized && IsSubmitStageDeviceLost())
				return false;
			if (!peerInputSanitized) {
				replayEye.reset();
				runtimeFSRStereoResourcesReady = false;
			}

			if (runtimeFSRStereoResourcesReady) {
				FidelityFX::StereoUpscaleResult stereoResult{};
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordVRRenderScaleGPUPerformanceCounter(
					VRRenderScaleGPUPerformanceCounter::RuntimeFSRStereoBatchAttempts);
#endif
				{
					CS_GPU_PASS("Upscaling::SubmitStageUpscaleStereo");
#ifdef DEVBENCH_BRIDGE_ENABLED
					RecordSubmitFreshnessVendorAttempt(0, upscaleMethod);
					RecordSubmitFreshnessVendorAttempt(1, upscaleMethod);
#endif
					stereoResult = fidelityFX.UpscaleStereoRegions(
						runtimeFSRStereoRegions, /* a_compositorSubmit = */ true);
				}
				if (stereoResult == FidelityFX::StereoUpscaleResult::Ready) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					RecordVRRenderScaleGPUPerformanceCounter(
						VRRenderScaleGPUPerformanceCounter::RuntimeFSRStereoBatchSuccesses);
#endif
					for (uint32_t stereoEye = 0;
						stereoEye < runtimeFSRStereoRegions.size(); ++stereoEye) {
						RecordVRRenderScaleFullEyeEvaluation(
							upscaleMethod, stereoEye, true);
					}

					SubmitStageRuntimeFSRStereoState::DispatchProof batchDispatchProof{};
#ifdef DEVBENCH_BRIDGE_ENABLED
					batchDispatchProof = fidelityFX.GetRuntimeUpscalerDispatchSnapshotForRenderThread();
#endif
					submitStageRuntimeFSRStereoState.Record(
						submitInputProof,
						currentFrame,
						a_compositorCycleToken,
						activeContractGeneration,
						eyeWidthIn,
						eyeHeightIn,
						eyeWidthOut,
						eyeHeightOut,
						sourceTexture,
						runtimeFSRStereoRegions,
						batchDispatchProof);
					vendorSucceeded = true;
					submitStageFSRBatch = &submitStageRuntimeFSRStereoState;

					if (replayEye) {
						if (!finalizeSubmitStageEyeOutput(
								otherEyeIndex,
								*vrIntermediateColorOut[otherEyeIndex],
								false,
								false,
								replayEye->depthWidth,
								replayEye->depthHeight,
								replayEye->depthOffsetX,
								replayEye->depthOffsetY) ||
							!finalizeSubmitStagePresentationEyeOutput(otherEyeIndex,
								replayEye->depthWidth,
								replayEye->depthHeight,
								replayEye->depthOffsetX,
								replayEye->depthOffsetY)) {
							return false;
						}
						pairedSubmit.ReplayFullEye(otherEyeIndex, *replayEye, vendorPresentation(false));
					}
				} else if (stereoResult ==
						   FidelityFX::StereoUpscaleResult::Deferred) {
					return presentDeferredVendorOutput();
				} else if (stereoResult ==
						   FidelityFX::StereoUpscaleResult::Failed) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					RecordVRRenderScaleGPUPerformanceCounter(
						VRRenderScaleGPUPerformanceCounter::RuntimeFSRStereoBatchFailures);
#endif
					for (uint32_t stereoEye = 0;
						stereoEye < runtimeFSRStereoRegions.size(); ++stereoEye) {
						RecordVRRenderScaleFullEyeEvaluation(
							upscaleMethod, stereoEye, false);
					}
					HandleFSRLifecycleDeviceLoss(
						fidelityFX.ProbeFSRDeviceStatus(),
						"FSR stereo region dispatch");
					runtimeStereoDispatchFailed = true;
				} else {
#ifdef DEVBENCH_BRIDGE_ENABLED
					RecordVRRenderScaleGPUPerformanceCounter(
						VRRenderScaleGPUPerformanceCounter::RuntimeFSRStereoBatchNotHandled);
#endif
				}
			}
		}

		if (!vendorSucceeded && !runtimeStereoDispatchFailed) {
			if (replayEye) {
				const auto replayResult = replayStoredFullEyeVendorOutput(
					otherEyeIndex, submitDLSSSharpening, *replayEye);
				if (replayResult == FidelityFX::UpscaleResult::Deferred)
					return presentDeferredVendorOutput();
				if (replayResult == FidelityFX::UpscaleResult::Failed && IsSubmitStageDeviceLost())
					return false;
			}

			static bool loggedFullEyeSubmitException[2] = {};
			try {
				VendorEyeDispatchParams vendorParams{};
				vendorParams.eyeIndex = eyeIndex;
				vendorParams.inputWidth = eyeWidthIn;
				vendorParams.inputHeight = eyeHeightIn;
				vendorParams.outputWidth = eyeWidthOut;
				vendorParams.outputHeight = eyeHeightOut;
				vendorParams.motionVectorScaleX = static_cast<float>(eyeWidthIn);
				vendorParams.motionVectorScaleY = static_cast<float>(eyeHeightIn);
				vendorParams.colorIn = vrIntermediateColorIn[eyeIndex]->resource.get();
				vendorParams.depth = upscaleMethod == UpscaleMethod::kFSR ?
				                         vrIntermediateLinearDepth[eyeIndex]->resource.get() :
				                         vrIntermediateDepth[eyeIndex]->resource.get();
				vendorParams.motionVectors = vrIntermediateMotionVectors[eyeIndex]->resource.get();
				vendorParams.reactiveMask = vrIntermediateReactiveMask[eyeIndex]->resource.get();
				vendorParams.transparencyMask = vrIntermediateTransparencyMask[eyeIndex]->resource.get();
				vendorParams.colorOut = vendorColorOutput->resource.get();
				vendorParams.label = "submit-stage full-eye";
				applyAuthoritativeDLSSProfile(vendorParams);
				{
					CS_GPU_PASS("Upscaling::SubmitStageUpscale");
					const auto dispatchResult = DispatchVendorEyeRegion(upscaleMethod, vendorParams);
					if (dispatchResult == FidelityFX::UpscaleResult::Deferred)
						return presentDeferredVendorOutput();
					vendorSucceeded = dispatchResult == FidelityFX::UpscaleResult::Ready;
				}
			} catch (const std::exception& e) {
				UnbindUpscalingResources();
				if (MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage full-eye vendor dispatch"))
					return false;
				LogWarnOnceFmt(
					loggedFullEyeSubmitException[eyeIndex],
					"[Upscaling] Submit-stage full-eye {} threw for eye {}; using stretch fallback: {}",
					upscaleMethodName,
					eyeIndex,
					e.what());
				vendorSucceeded = false;
			} catch (...) {
				UnbindUpscalingResources();
				if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage full-eye vendor dispatch"))
					return false;
				LogWarnOnceFmt(
					loggedFullEyeSubmitException[eyeIndex],
					"[Upscaling] Submit-stage full-eye {} threw for eye {}; using stretch fallback",
					upscaleMethodName,
					eyeIndex);
				vendorSucceeded = false;
			}
		}
		if (!vendorSucceeded && MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage full-eye vendor dispatch"))
			return false;
		if (!vendorSucceeded)
			UnbindUpscalingResources();
	}

	if (!vendorSucceeded) {
		if (upscaleMethod == UpscaleMethod::kDLSS &&
			submitStageNeuralStereoState.decisionReady &&
			submitStageNeuralStereoState.compositorCycle == a_compositorCycleToken &&
			submitStageNeuralStereoState.frame == currentFrame &&
			submitStageNeuralStereoState.generation == activeContractGeneration &&
			submitStageNeuralStereoState.sourceTexture == sourceTexture) {
			publishSubmitNeuralRoute(
				NeuralStereoPairDisposition::FallbackRequired,
				NeuralStereoFallbackReason::StereoDispatchFailed,
				false);
		}
		RecordVRRenderScaleFidelityObservation(
			upscaleMethod,
			eyeIndex,
			false,
			activeContractGeneration,
			eyeWidthIn,
			eyeHeightIn,
			eyeWidthOut,
			eyeHeightOut,
			true);
		static bool loggedSubmitFailure[2] = {};
		if (!loggedSubmitFailure[eyeIndex]) {
			logger::warn(
				"[Upscaling] Submit-stage {} failed for eye {}; using a full-size stretch fallback for this frame.",
				upscaleMethodName,
				eyeIndex);
			loggedSubmitFailure[eyeIndex] = true;
		}

		const bool duplicateDLSSConstantsFailure =
			upscaleMethod == UpscaleMethod::kDLSS &&
			streamline.WasLastDLSSFailureDuplicatedConstants();

		if (upscaleMethod == UpscaleMethod::kDLSS && !duplicateDLSSConstantsFailure) {
			streamline.InvalidateDLSSOptionsCache();
			streamline.ResetFrameTracking(StreamlineFrameTokenPublication::ResetScope::DispatchFailure);
		}
		if (!duplicateDLSSConstantsFailure)
			RequestHistoryReset();

		if (a_compositorCycleToken != 0 &&
			submitStageVendorAdmissionCycle == a_compositorCycleToken) {
			// A failed fallback must not reopen vendor admission for a peer eye or retry.
			submitStageVendorAdmissionPresentationOnly = true;
		}

		if (IsSubmitStageDeviceLost())
			return false;

		if (vrRenderScaleMode &&
			presentStretchOutput(eyeWidthIn, eyeHeightIn, VRRenderScalePresentationPath::VendorFailureStretch)) {
			return true;
		}

		return false;
	}

	if (!submitNeuralStereoBatchFinalized && !finalizeSubmitStageEyeOutput(
												 eyeIndex,
												 *vendorColorOutput,
												 submitDLSSSharpening,
												 foveatedOutputReady,
												 sourceRegion.depthWidth,
												 sourceRegion.depthHeight,
												 sourceRegion.depthOffsetX,
												 sourceRegion.depthOffsetY)) {
		return false;
	}

	if (!submitNeuralStereoBatchFinalized && !finalizeSubmitStagePresentationEyeOutput(
												 eyeIndex, sourceRegion.depthWidth, sourceRegion.depthHeight,
												 sourceRegion.depthOffsetX, sourceRegion.depthOffsetY))
		return false;

	auto singleEyePublication = vendorPublication(sourceRegion, shouldUseFoveatedVendorThisEye && !submitStageForceFullEyeVendorFallback);
	singleEyePublication.identity = peerInputFreshnessProven ? nullptr : &currentEyeInputIdentity;
	pairedSubmit.Publish(eyeIndex, singleEyePublication, vendorPresentation(submitDLSSSharpening));
	RecordVRRenderScaleFidelityObservation(
		upscaleMethod,
		eyeIndex,
		true,
		activeContractGeneration,
		eyeWidthIn,
		eyeHeightIn,
		eyeWidthOut,
		eyeHeightOut,
		true,
		submitStageFSRBatch);
	const bool retainedNeuralPairForPresentation =
		neuralSubmitConfigured &&
		submitStageNeuralStereoState.OutputsReady() &&
		VRSubmitInputFreshnessPolicy::MatchesProducerProof(submitStageNeuralStereoState.inputProof, submitInputProof) &&
		submitStageNeuralStereoState.compositorCycle == a_compositorCycleToken &&
		submitStageNeuralStereoState.Output(0) &&
		submitStageNeuralStereoState.Output(1);
	for (uint32_t outputEye = 0; outputEye < 2; ++outputEye)
		presentationEyeOutputs[outputEye] = retainedNeuralPairForPresentation ?
		                                        submitStageNeuralStereoState.Output(outputEye) :
		                                        vrIntermediateColorOut[outputEye].get();
	if (!presentationEyeOutputs[eyeIndex] || !presentationEyeOutputs[eyeIndex]->resource)
		return false;
	if (vrRenderScaleMode) {
		if (!UpdateVRSubmitDesktopMirror(eyeIndex, currentFrame, a_compositorCycleToken, sourceTexture, sourceDesc, eyeWidthOut, eyeHeightOut))
			return false;

		a_outputTexture = *a_inputTexture;
		a_outputTexture.handle = presentationEyeOutputs[eyeIndex]->resource.get();
		a_outputTexture.eType = vr::TextureType_DirectX;
		if (retainedNeuralPairForPresentation) {
			a_outputTexture.eColorSpace =
				submitStageNeuralStereoState.publishedColorSpace;
		}
		a_outputBounds = { 0.0f, 0.0f, 1.0f, 1.0f };
		menuPresentationSucceeded = menuPresentationAttempt;
		setVendorPresentationObservation(
			pairedSubmit.Eye(eyeIndex));
		if (retainedNeuralPairForPresentation)
			stampRetainedNeuralObservation();
		PinNeuralCapturePresentation(a_presentationObservation, static_cast<ID3D11Texture2D*>(a_outputTexture.handle));
		ordinarySaveOutputReady = true;
		return true;
	}
	UINT outputSubresource = 0;
	uint32_t outputOffsetX = 0;
	if (sourceDesc.ArraySize > 1) {
		const UINT arraySlice = std::min<UINT>(eyeIndex, sourceDesc.ArraySize - 1);
		outputSubresource = D3D11CalcSubresource(0, arraySlice, sourceDesc.MipLevels);
	} else if (sourceDesc.Width >= eyeWidthOut * 2) {
		outputOffsetX = eyeIndex * eyeWidthOut;
	}
	if (outputOffsetX + eyeWidthOut > sourceDesc.Width || eyeHeightOut > sourceDesc.Height) {
		setPresentationObservation(
			VRRenderScalePresentationPath::BoundsMismatchOriginalFallback,
			sourceRegion.width,
			sourceRegion.height,
			eyeWidthIn,
			eyeHeightIn,
			false,
			false);
		static bool loggedBadOutputBounds = false;
		if (!loggedBadOutputBounds) {
			logger::warn(
				"[Upscaling] Submit-stage {} skipped because output copy would exceed submit texture bounds. eye={} source={}x{} dst=({},0) size={}x{}",
				upscaleMethodName,
				eyeIndex,
				sourceDesc.Width,
				sourceDesc.Height,
				outputOffsetX,
				eyeWidthOut,
				eyeHeightOut);
			loggedBadOutputBounds = true;
		}
		return false;
	}

	D3D11_BOX outputBox{ 0, 0, 0, eyeWidthOut, eyeHeightOut, 1 };
	context->CopySubresourceRegion(sourceTexture, outputSubresource, outputOffsetX, 0, 0, presentationEyeOutputs[eyeIndex]->resource.get(), 0, &outputBox);
	if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage output copy"))
		return false;

	a_outputTexture = *a_inputTexture;
	a_outputTexture.eType = vr::TextureType_DirectX;
	a_outputBounds = a_inputBounds ? *a_inputBounds : vr::VRTextureBounds_t{ 0.0f, 0.0f, 1.0f, 1.0f };
	setVendorPresentationObservation(
		pairedSubmit.Eye(eyeIndex));
	if (retainedNeuralPairForPresentation)
		stampRetainedNeuralObservation();
	PinNeuralCapturePresentation(a_presentationObservation, static_cast<ID3D11Texture2D*>(a_outputTexture.handle));
	ordinarySaveOutputReady = true;
	return true;
}

bool Upscaling::TryReplaceVanillaDynamicResolutionUpsample(const char* a_passName, DynamicResolutionUpsampleStage a_stage)
{
	if (IsVRMenuDisplayResolutionPassActive())
		return false;

	auto state = globals::state;
	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	if (!globals::game::isVR ||
		!IsVendorUpscalingMethod(upscaleMethod) ||
		!IsVRRenderScaleSubmitPathEnabled() ||
		!IsSubmitStageUpscalingActive() ||
		ShouldSuppressVRInSceneOverlaySubmit() ||
		IsCommunityShadersMenuOpen()) {
		return false;
	}
	if (!state)
		return false;
	if (IsVRTransitionPresentationProtectionActive(*this, state) &&
		IsVRLoadingPresentationContextActive(state)) {
		return false;
	}

	EnsureRuntimeResolutionStateCurrent();
	const auto& resolutionPlan = GetRuntimeResolutionPlan();
	if (resolutionPlan.owner != ResolutionOwner::VRRenderScaleMode ||
		resolutionPlan.outputTarget != UpscalingOutputTarget::SubmitStageIntermediate) {
		return false;
	}

	auto context = globals::d3d::context;
	if (!context)
		return false;

	uint32_t inputWidth = ClampPositiveDimension(resolutionPlan.engineRenderSize.x);
	uint32_t inputHeight = ClampPositiveDimension(resolutionPlan.engineRenderSize.y);
	uint32_t outputWidth = ClampPositiveDimension(resolutionPlan.finalOutputSize.x);
	uint32_t outputHeight = ClampPositiveDimension(resolutionPlan.finalOutputSize.y);
	if (!inputWidth || !inputHeight) {
		const auto dynamicRenderSize = Util::ConvertToDynamic(state->screenSize);
		inputWidth = ClampPositiveDimension(dynamicRenderSize.x);
		inputHeight = ClampPositiveDimension(dynamicRenderSize.y);
	}
	if (!outputWidth || !outputHeight) {
		outputWidth = ClampPositiveDimension(state->screenSize.x);
		outputHeight = ClampPositiveDimension(state->screenSize.y);
	}
	if (!inputWidth || !inputHeight)
		return false;
	if (inputWidth >= outputWidth && inputHeight >= outputHeight)
		return false;

	ID3D11ShaderResourceView* psSourceSRV = nullptr;
	ID3D11ShaderResourceView* csSourceSRV = nullptr;
	context->PSGetShaderResources(0, 1, &psSourceSRV);
	context->CSGetShaderResources(0, 1, &csSourceSRV);

	const auto releaseSourceSRVs = [&]() {
		if (psSourceSRV)
			psSourceSRV->Release();
		if (csSourceSRV)
			csSourceSRV->Release();
	};

	ID3D11ShaderResourceView* sourceSRV = nullptr;
	ID3D11Resource* sourceResource = nullptr;
	ID3D11Texture2D* sourceTexture = nullptr;
	ID3D11ShaderResourceView* sourceCandidates[2] = {};
	if (a_stage == DynamicResolutionUpsampleStage::Dispatch) {
		sourceCandidates[0] = csSourceSRV;
		sourceCandidates[1] = psSourceSRV;
	} else {
		sourceCandidates[0] = psSourceSRV;
		sourceCandidates[1] = csSourceSRV;
	}

	const auto tryAcquireSource = [&](ID3D11ShaderResourceView* a_candidateSRV) {
		if (!a_candidateSRV)
			return false;

		ID3D11Resource* candidateResource = nullptr;
		a_candidateSRV->GetResource(&candidateResource);
		if (!candidateResource)
			return false;

		ID3D11Texture2D* candidateTexture = nullptr;
		if (FAILED(candidateResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&candidateTexture))) || !candidateTexture) {
			candidateResource->Release();
			return false;
		}

		D3D11_TEXTURE2D_DESC candidateDesc{};
		candidateTexture->GetDesc(&candidateDesc);
		if (candidateDesc.Width < inputWidth || candidateDesc.Height < inputHeight) {
			candidateTexture->Release();
			candidateResource->Release();
			return false;
		}

		sourceSRV = a_candidateSRV;
		sourceResource = candidateResource;
		sourceTexture = candidateTexture;
		return true;
	};

	for (uint32_t i = 0; i < 2 && !sourceTexture; ++i) {
		if (!sourceCandidates[i])
			continue;
		if (i == 1 && sourceCandidates[i] == sourceCandidates[0])
			continue;
		(void)tryAcquireSource(sourceCandidates[i]);
	}

	const char* passName = a_passName ? a_passName : "dynamic-resolution pass";
	if (!sourceSRV || !sourceResource || !sourceTexture) {
		static bool loggedMissingSource = false;
		if (!loggedMissingSource) {
			logger::warn(
				"[Upscaling] {} replacement could not find a suitable source SRV t0 for {}x{}; falling back to vanilla pass.",
				passName,
				inputWidth,
				inputHeight);
			loggedMissingSource = true;
		}
		releaseSourceSRVs();
		return false;
	}

	ID3D11RenderTargetView* outputRTV = nullptr;
	ID3D11DepthStencilView* outputDSV = nullptr;
	context->OMGetRenderTargets(1, &outputRTV, &outputDSV);
	if (!outputRTV) {
		sourceTexture->Release();
		sourceResource->Release();
		releaseSourceSRVs();
		return false;
	}

	ID3D11Resource* outputResource = nullptr;
	outputRTV->GetResource(&outputResource);
	ID3D11Texture2D* outputTexture = nullptr;
	if (!outputResource || FAILED(outputResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&outputTexture))) || !outputTexture) {
		if (outputResource)
			outputResource->Release();
		outputRTV->Release();
		if (outputDSV)
			outputDSV->Release();
		sourceTexture->Release();
		sourceResource->Release();
		releaseSourceSRVs();
		return false;
	}

	const auto releaseRefs = [&]() {
		outputTexture->Release();
		outputResource->Release();
		outputRTV->Release();
		if (outputDSV)
			outputDSV->Release();
		sourceTexture->Release();
		sourceResource->Release();
		releaseSourceSRVs();
	};
	const auto unbindSourceSRV = [&]() {
		ID3D11ShaderResourceView* nullSRV = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
		context->CSSetShaderResources(0, 1, &nullSRV);
	};
	const auto restoreSourceSRVs = [&]() {
		context->PSSetShaderResources(0, 1, &psSourceSRV);
		context->CSSetShaderResources(0, 1, &csSourceSRV);
	};

	// In-place/UI-target passes can carry late full-resolution HUD/interactions.
	// Let vanilla execute these to avoid submitting cropped low-res prompt frames.
	const bool inPlacePass = outputTexture == sourceTexture;
	const bool uiRenderTargetPass = IsVRPresentationRenderTargetTexture(sourceTexture) || IsVRPresentationRenderTargetTexture(outputTexture);
	const bool interactionUiContext = !IsKnownGameMenuContextActive();
	if ((inPlacePass || uiRenderTargetPass) && interactionUiContext) {
		releaseRefs();
		return false;
	}

	unbindSourceSRV();
	context->OMSetRenderTargets(0, nullptr, nullptr);

	auto copyDynamicRegionToTarget = [&](ID3D11Texture2D* a_targetTexture) {
		if (!a_targetTexture)
			return false;
		if (a_targetTexture == sourceTexture)
			return true;

		D3D11_TEXTURE2D_DESC sourceDesc{};
		D3D11_TEXTURE2D_DESC targetDesc{};
		sourceTexture->GetDesc(&sourceDesc);
		a_targetTexture->GetDesc(&targetDesc);
		if (sourceDesc.SampleDesc.Count != targetDesc.SampleDesc.Count ||
			sourceDesc.Format != targetDesc.Format ||
			inputWidth > sourceDesc.Width ||
			inputHeight > sourceDesc.Height ||
			inputWidth > targetDesc.Width ||
			inputHeight > targetDesc.Height) {
			static bool loggedCopyMismatch = false;
			if (!loggedCopyMismatch) {
				logger::warn(
					"[Upscaling] Submit-stage replacement could not copy source: input={}x{} source={}x{} fmt={} samples={} target={}x{} fmt={} samples={}",
					inputWidth,
					inputHeight,
					sourceDesc.Width,
					sourceDesc.Height,
					static_cast<uint32_t>(sourceDesc.Format),
					sourceDesc.SampleDesc.Count,
					targetDesc.Width,
					targetDesc.Height,
					static_cast<uint32_t>(targetDesc.Format),
					targetDesc.SampleDesc.Count);
				loggedCopyMismatch = true;
			}
			return false;
		}

		D3D11_BOX sourceBox{ 0, 0, 0, inputWidth, inputHeight, 1 };
		context->CopySubresourceRegion(a_targetTexture, 0, 0, 0, 0, sourceTexture, 0, &sourceBox);
		return true;
	};

	const bool copiedToOutput = copyDynamicRegionToTarget(outputTexture);
	if (copiedToOutput) {
		context->OMSetRenderTargets(1, &outputRTV, outputDSV);
		releaseRefs();
		if (globals::game::stateUpdateFlags)
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
		return true;
	}

	context->OMSetRenderTargets(1, &outputRTV, outputDSV);
	restoreSourceSRVs();
	releaseRefs();
	return false;
}

bool Upscaling::PairedSubmit::Begin(uint32_t currentFrame, uint64_t cycle, uint32_t generation,
	ID3D11Texture2D* sourceTexture, const VRSubmitColorContract::Contract& color,
	const VRSubmitInputFreshnessPolicy::ProducerProof& proof, bool peerProven,
	const VRSubmitInputReusePolicy::CurrentEyeIdentity& identity,
	const std::array<SubmitStageCurrentEyeSourceOwners, 2>& sourceOwners)
{
	if (!VRSubmitTemporalSnapshot::MatchesProducer(frame_, cycle_, currentFrame, cycle) ||
		producer_ != proof.pairProducerToken ||
		worldFrame_ != proof.sourceWorldFrame ||
		owner_.get() != sourceTexture ||
		color_ != color ||
		generation_ != generation) {
		frame_ = currentFrame;
		generation_ = generation;
		cycle_ = cycle;
		producer_ = proof.pairProducerToken;
		worldFrame_ = proof.sourceWorldFrame;
		color_ = color;
		owner_.copy_from(sourceTexture);
		for (uint32_t cachedEye = 0; cachedEye < 2; ++cachedEye) {
			auto& cached = eyes_[cachedEye];
			const auto& owners = sourceOwners[cachedEye];
			const auto& source = cached.currentEyeIdentity.source;
			const bool retainCurrentEyeOutput =
				!peerProven && cached.ready && !cached.inputProof.IsValid() &&
				VRSubmitInputReusePolicy::SharesCurrentEyeProducerScope(
					cached.currentEyeIdentity, identity) &&
				reinterpret_cast<uintptr_t>(owners.color.get()) == source.colorSource &&
				reinterpret_cast<uintptr_t>(owners.depth.get()) == source.depthSource &&
				reinterpret_cast<uintptr_t>(owners.motionVectors.get()) == source.motionVectorSource;
			if (!retainCurrentEyeOutput)
				cached = {};
		}
		return true;
	}
	return false;
}

void Upscaling::PairedSubmit::Reset()
{
	frame_ = std::numeric_limits<uint32_t>::max();
	generation_ = 0;
	cycle_ = 0;
	producer_ = 0;
	worldFrame_ =
		std::numeric_limits<uint32_t>::max();
	color_ = {};
	owner_ = nullptr;
	eyes_ = {};
}

void Upscaling::ResetSubmitStageState(bool clearRapidTransitionGuard)
{
	submitStagePreparedFrame = std::numeric_limits<uint32_t>::max();
	submitStagePreparedCycle = 0;
	submitStagePreparedGeneration = 0;
	submitStagePreparedFramePresentationOnly = false;
	submitStagePreparedFrameFoveatedRegionEncode = false;
	submitStagePreparedEyeMask = 0;
	submitStagePreparedInputProof = {};
	submitStageCurrentEyePreparedInputs = {};
	submitStageCurrentEyeSourceOwners = {};
	submitStagePreparedColorSourceOwner = nullptr;
	submitStagePreparedDepthSourceOwner = nullptr;
	submitStagePreparedMotionVectorSourceOwner = nullptr;
	submitStageVendorAdmissionCycle = 0;
	submitStageVendorAdmissionGeneration = 0;
	submitStageVendorAdmissionColorContract = {};
	submitStageVendorAdmissionMethod = static_cast<uint32_t>(UpscaleMethod::kNONE);
	submitStageVendorAdmissionPresentationOnly = true;
	submitStageVendorAdmissionExactProviderReady = false;
	submitStageVendorAdmissionAuthoritativeDLSSProfile = false;
	submitStageVendorAdmissionDLSSQualityMode = 0;
	submitStageVendorAdmissionDLSSPreset = kDLSSPresetK;
	submitStageVendorAdmissionFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorAdmissionEyeMask = 0;
	submitStageHotPresentationContract = {};
	pairedSubmit.Reset();
	submitStageFoveatedCenterState = {};
	submitStageRuntimeFSRStereoState = {};
	if (!submitStageNeuralStereoState.IsCycleLatched())
		submitStageNeuralStereoState = {};
	submitStageForceFullEyeVendorFallback = false;
	ClearSubmitStageVendorResumeCooldown();
	ClearSubmitStageBoundsFallbackWatchdog();
	ClearSubmitStageFoveatedVendorRetryBackoff();
	if (clearRapidTransitionGuard)
		ClearVRDLSSRapidTransitionGuard();
	submitStageMirrorFrame = std::numeric_limits<uint32_t>::max();
	submitStageMirrorCycle = 0;
	submitStageMirrorEyeReady = {};
	submitStageMirrorSourceTexture = nullptr;
	peripheryHistory.ResetHistory();
}
