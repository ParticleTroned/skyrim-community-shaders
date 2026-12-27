#include "Deferred.h"
#include "Diagnostics/PerformanceCostExperiments.h"
#include "Features/FoveatedCommon.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/CompositeOutputFormat.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/Neural.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"
#include "Features/Upscaling/NeuralRendering/ComputeStateGuard.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/Upscaling/NeuralRendering/ModelResolution.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Features/Upscaling/NvidiaComIdentity.h"
#include "Features/Upscaling/TextureExtent.h"
#include "GpuPass.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/GpuMemoryBudget.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	NeuralRendering::Tuning BuildNeuralRenderingTuning(const Upscaling::Settings& settings) noexcept
	{
		return {
			.networkPreset = NeuralRendering::Runtime::Instance().GetNetworkPreset(settings.neuralRenderingNetwork),
			.intensity = settings.neuralRenderingIntensity,
			.localToneStrength = settings.neuralRenderingLocalTone,
			.localStructureStrength = settings.neuralRenderingLocalStructure,
			.skinStructureStrength = settings.neuralRenderingSkinStructure,
			.style = settings.neuralRenderingStyle,
			.useAutoMask = settings.neuralRenderingAutoMask,
			.uiCorrection = settings.neuralRenderingUICorrection,
			.singleSubrectScale = settings.neuralRenderingSingleSubrectScale,
		};
	}

	NeuralRendering::CharacterSettings BuildConfiguredCharacterSettings(const Upscaling::Settings& a_settings) noexcept
	{
		auto policy = NeuralRendering::GetUpscalingCharacterSettings(a_settings);
#ifdef DEVBENCH_BRIDGE_ENABLED
		policy.experimentalCurrentContext = a_settings.neuralCharacterCurrentContextEnabled;
		policy.experimentalGpuMaskSupport = a_settings.neuralCharacterGpuMaskSupportEnabled;
#endif
		NeuralRendering::SanitizeCharacterSettings(policy);
		policy.enabled = policy.enabled && a_settings.neuralRenderingEnabled;
		policy.sceneStrengthsEnabled = policy.sceneStrengthsEnabled && a_settings.neuralRenderingEnabled;
		return NeuralRendering::ResolveCharacterScopeSettings(policy);
	}

	NeuralRendering::CharacterSettings BuildCharacterSettings(
		const Upscaling::Settings& a_settings,
		std::uint32_t a_sourceFrame) noexcept
	{
		const auto policy = BuildConfiguredCharacterSettings(a_settings);
		const auto frame = a_sourceFrame != std::numeric_limits<std::uint32_t>::max() ?
		                       a_sourceFrame :
		                   globals::state ? globals::state->frameCount :
		                                    a_sourceFrame;
		return NeuralRendering::CharacterRendering::Instance().ResolveCategorySettings(frame, policy);
	}

	bool UsesCharacterVisualIsolation(
		const Upscaling::Settings& a_settings, std::uint32_t a_sourceWorldFrame) noexcept
	{
		return Upscaling::IsNeuralRenderingEnabled(a_settings) &&
		       a_settings.neuralCharacterVisualIsolationEnabled &&
		       NeuralRendering::IsCharacterMaskActive(BuildCharacterSettings(a_settings, a_sourceWorldFrame));
	}

	NeuralRendering::CharacterPreparedSelection GetPreparedCharacterSelection(
		const Upscaling::Settings& a_settings,
		std::uint32_t a_featureSlot,
		std::uint32_t a_frameId,
		std::uint32_t a_sourceWorldFrame,
		std::uint64_t a_generation,
		std::uint32_t a_width,
		std::uint32_t a_height) noexcept
	{
		return UsesCharacterVisualIsolation(a_settings, a_sourceWorldFrame) ?
		           NeuralRendering::CharacterRendering::Instance()
		               .GetPreparedSelection(
						   a_featureSlot, a_frameId, a_sourceWorldFrame,
						   a_generation, a_width, a_height) :
		           NeuralRendering::CharacterPreparedSelection{};
	}

	NeuralRendering::CharacterMaskPrepareArgs BuildCharacterMaskPrepareArgs(
		const Upscaling::Settings& a_settings, std::uint32_t a_eyeIndex,
		std::uint32_t a_sourceWorldFrame, const NeuralRendering::RendererApplyArgs& a_args)
	{
		return {
			.device = a_args.device,
			.context = a_args.context,
			.depthGuide = a_args.depthGuideSRV,
			.eyeIndex = a_eyeIndex,
			.featureSlot = a_args.featureSlot,
			.frameId = a_args.frameId,
			.sourceWorldFrame = a_sourceWorldFrame,
			.generation = a_args.generation,
			.outputWidth = a_args.outputWidth,
			.outputHeight = a_args.outputHeight,
			.cropConfigurationKey = BuildNeuralRenderingSettingsKey(a_settings, false),
			.viewportCrop = a_args.viewportCrop,
			.settings = BuildCharacterSettings(a_settings, a_sourceWorldFrame),
			.outputIsJittered = NeuralRendering::RunsBeforeDlss(NeuralRendering::ResolvePipelineArrangement(
				NeuralRendering::ClampRenderingMode(a_settings.neuralRenderingMode))),
			.fuseSceneSelection = a_args.modelResolutionPercent < NeuralRendering::kMaximumModelResolutionPercent || a_args.peripheralCompressionPercent != 0,
		};
	}

	bool BindPreparedActorBlending(NeuralRendering::RendererApplyArgs& args)
	{
		const bool requested = args.providerBlending;
		args.controlMask.Reset();
		args.actorSelection.Reset();
		args.sceneCategorySelection.reset();
		args.actorSelectionSupport = {};
		args.controlMaskWidth = args.controlMaskHeight = 0;
		args.providerBlending = false;
		if (!args.characterVisualIsolation)
			return !requested;
		const auto selection = NeuralRendering::CharacterRendering::Instance().GetPreparedSelection(
			args.featureSlot, args.frameId, args.sourceWorldFrame, args.generation, args.outputWidth, args.outputHeight);
		if ((!selection.mask && !selection.sceneCategories) || (requested && !selection.providerBlending))
			return false;
		// Packed coverage uses the source selection independently of native provider blending.
		args.actorSelection = selection.mask;
		args.sceneCategorySelection = selection.sceneCategories;
		args.actorSelectionSupport = selection.maskSupport;
		if (!requested)
			return true;
		selection.mask->GetResource(&args.controlMask);
		args.controlMaskWidth = args.outputWidth;
		args.controlMaskHeight = args.outputHeight;
		args.providerBlending = true;
		return true;
	}

	bool PrepareCharacterSelectionMask(
		const Upscaling::Settings& a_settings,
		std::uint32_t a_eyeIndex,
		std::uint32_t a_sourceWorldFrame,
		bool& a_requiresEvaluation,
		NeuralRendering::RendererApplyArgs& a_args) noexcept
	{
		a_requiresEvaluation = true;
		a_args.controlMask = nullptr;
		a_args.actorSelection.Reset();
		a_args.sceneCategorySelection.reset();
		a_args.providerBlending = false;
		a_args.controlMaskWidth = 0;
		a_args.controlMaskHeight = 0;
		a_args.computeSubrect = {};
		a_args.roi.reset();
		a_args.packedCrops = {};
		a_args.packedCropsEnabled = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		a_args.packedCropPlanning = {};
#endif
		a_args.characterVisualIsolation = false;
		a_args.sceneCharacterStrengths = false;
		const auto characterSettings = BuildCharacterSettings(a_settings, a_sourceWorldFrame);
		if (!Upscaling::IsNeuralRenderingEnabled(a_settings) || !a_settings.neuralCharacterVisualIsolationEnabled ||
			!NeuralRendering::IsCharacterMaskActive(characterSettings)) {
			a_args.tuning.useAutoMask = true;
			return true;
		}

		// Both strength paths preserve the provider's automatic mask. Actor
		// protection is bound separately after the source-matched mask is final.
		a_args.tuning.useAutoMask = true;
		if (!globals::game::renderer)
			return false;
		NeuralRendering::CharacterMaskPrepareResult result{};
		const auto prepareArgs = BuildCharacterMaskPrepareArgs(
			a_settings, a_eyeIndex, a_sourceWorldFrame, a_args);
		if (!NeuralRendering::CharacterRendering::Instance().PrepareMask(
				prepareArgs, result) ||
			!result.prepared) {
			return false;
		}

		if (!globals::game::isVR && !NeuralRendering::CharacterRendering::Instance().FinalizePreparedMasks(
										std::span(&prepareArgs, 1), std::span(&result, 1)))
			return false;
		a_requiresEvaluation = result.requiresEvaluation;
		a_args.characterEvidence = result.evidence;
		a_args.computeSubrect = result.computeSubrect;
		a_args.roi = result.roi;
		a_args.packedCrops = result.packedCrops;
		a_args.packedCropsEnabled = characterSettings.packedCrops &&
		                            characterSettings.cropMode == static_cast<std::uint32_t>(NeuralRendering::CharacterCropMode::Cropped);
#ifdef DEVBENCH_BRIDGE_ENABLED
		a_args.packedCropPlanning = result.packedCropPlanning;
#endif
		a_args.reset = a_args.reset || result.resetHistory;
		a_args.characterVisualIsolation = true;
		a_args.sceneCharacterStrengths = NeuralRendering::UsesSceneCharacterStrengths(characterSettings);
		a_args.providerBlending = characterSettings.providerBlending;
		if (a_requiresEvaluation && !a_args.computeSubrect.Fits(
										a_args.outputWidth, a_args.outputHeight)) {
			return false;
		}
		return true;
	}

	// The staged image contains produced output only inside this source-matched rectangle.
	bool CopyNeuralOutputSubrect(
		ID3D11DeviceContext* a_context, ID3D11Resource* a_destination,
		ID3D11Resource* a_source, std::uint32_t a_width, std::uint32_t a_height,
		const NeuralRendering::ComputeSubrect& a_subrect) noexcept
	{
		if (!a_context || !a_destination || !a_source || !a_subrect.Fits(a_width, a_height))
			return false;
		const D3D11_BOX sourceBox{
			a_subrect.baseX,
			a_subrect.baseY,
			0u,
			a_subrect.baseX + a_subrect.width,
			a_subrect.baseY + a_subrect.height,
			1u,
		};
		a_context->CopySubresourceRegion(
			a_destination, 0, a_subrect.baseX, a_subrect.baseY, 0, a_source, 0, &sourceBox);
		return true;
	}
}

bool Upscaling::PrepareSubmitNeuralFloatResources(
	uint32_t eyeIndex,
	ID3D11Resource* source,
	uint32_t width,
	uint32_t height,
	bool directCommit,
	bool validateOnly,
	const UpscalingTextures::TextureSourceDescription* sourceDescription)
{
	if (eyeIndex >= 2 || !source || !width || !height)
		return false;

	constexpr DXGI_FORMAT neuralFormat = DXGI_FORMAT_R11G11B10_FLOAT;
	if (!validateOnly) {
		if (!UpscalingTextures::ValidExtent(width, height))
			return false;
		UpscalingTextures::TextureSourceDescription localDescription;
		if (!sourceDescription || !sourceDescription->Matches(source)) {
			if (!localDescription.Capture(source))
				return false;
			sourceDescription = &localDescription;
		}
		static constexpr std::array inputNames{ "NeuralRendering::SubmitFloatColorInLeft", "NeuralRendering::SubmitFloatColorInRight" };
		static constexpr std::array outputNames{ "NeuralRendering::SubmitFloatColorOutLeft", "NeuralRendering::SubmitFloatColorOutRight" };
		static constexpr std::array stagedNames{ "NeuralRendering::SubmitFloatStagedOutLeft", "NeuralRendering::SubmitFloatStagedOutRight" };
		if (!EnsureFoveatedTexture(
				submitNeuralFloatColorIn[eyeIndex], source, width, height,
				false, true, true, false,
				inputNames[eyeIndex],
				neuralFormat, sourceDescription) ||
			!EnsureFoveatedTexture(
				submitNeuralFloatColorOut[eyeIndex], source, width, height,
				false, true, false, false,
				outputNames[eyeIndex],
				neuralFormat, sourceDescription) ||
			(!directCommit && !EnsureFoveatedTexture(
								  submitNeuralFloatStagedOut[eyeIndex], source, width, height,
								  false, false, false, false,
								  stagedNames[eyeIndex],
								  neuralFormat, sourceDescription))) {
			return false;
		}
	}

	const auto matches = [width, height](
							 const eastl::unique_ptr<Texture2D>& texture,
							 bool requireSRV,
							 bool requireUAV) {
		return texture && texture->resource &&
		       texture->desc.Width == width && texture->desc.Height == height &&
		       texture->desc.Format == neuralFormat &&
		       (!requireSRV || texture->srv) &&
		       (!requireUAV || texture->uav);
	};
	return matches(submitNeuralFloatColorIn[eyeIndex], true, true) &&
	       matches(submitNeuralFloatColorOut[eyeIndex], true, false) &&
	       (directCommit ||
			   matches(submitNeuralFloatStagedOut[eyeIndex], false, false));
}

ID3D11Resource* Upscaling::GetSubmitNeuralFloatEvaluationOutput(
	uint32_t eyeIndex,
	bool directCommit) const noexcept
{
	if (eyeIndex >= 2)
		return nullptr;
	const auto& output = directCommit ?
	                         submitNeuralFloatColorOut[eyeIndex] :
	                         submitNeuralFloatStagedOut[eyeIndex];
	return output && output->resource ? output->resource.get() : nullptr;
}

bool Upscaling::CommitSubmitNeuralFloatOutput(
	uint32_t eyeIndex,
	bool directCommit,
	const NeuralRendering::ComputeSubrect& computeSubrect) noexcept
{
	if (eyeIndex >= 2 || !submitNeuralFloatColorOut[eyeIndex] ||
		!submitNeuralFloatColorOut[eyeIndex]->resource ||
		!computeSubrect.Fits(
			submitNeuralFloatColorOut[eyeIndex]->desc.Width,
			submitNeuralFloatColorOut[eyeIndex]->desc.Height)) {
		return false;
	}
	if (directCommit)
		return true;
	if (!globals::d3d::context || !submitNeuralFloatStagedOut[eyeIndex] ||
		!submitNeuralFloatStagedOut[eyeIndex]->resource ||
		!computeSubrect.Fits(
			submitNeuralFloatStagedOut[eyeIndex]->desc.Width,
			submitNeuralFloatStagedOut[eyeIndex]->desc.Height)) {
		return false;
	}
	return CopyNeuralOutputSubrect(
		globals::d3d::context, submitNeuralFloatColorOut[eyeIndex]->resource.get(),
		submitNeuralFloatStagedOut[eyeIndex]->resource.get(),
		submitNeuralFloatColorOut[eyeIndex]->desc.Width,
		submitNeuralFloatColorOut[eyeIndex]->desc.Height,
		computeSubrect);
}

bool Upscaling::EnsureReducedResolutionNeuralSelected(uint32_t eye, ID3D11Resource* source, uint32_t width, uint32_t height, bool validateStaged,
	const UpscalingTextures::TextureSourceDescription* sourceDescription)
{
	if (eye >= 2 || !source || !width || !height ||
		width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
		return false;
	UpscalingTextures::TextureSourceDescription localDescription;
	if (!sourceDescription || !sourceDescription->Matches(source)) {
		if (!localDescription.Capture(source))
			return false;
		sourceDescription = &localDescription;
	}
	const auto& sourceDesc = sourceDescription->Desc();
	auto& selected = foveatedCenterNeuralSelected[eye];
	if (selected && selected->resource && selected->srv && selected->uav &&
		selected->desc.Width == width && selected->desc.Height == height && selected->desc.Format == sourceDesc.Format)
		return true;
	if (validateStaged || ShouldReuseOrdinarySaveResources())
		return false;
	auto* device = globals::d3d::device;
	const auto bytes = NeuralRendering::LogicalTextureBytes(sourceDesc.Format, width, height);
	if (!device || !bytes || !*bytes)
		return false;
	auto reservation = NeuralRendering::Renderer::Instance().ReserveOutputAllocation(device, *bytes);
	if (!reservation)
		return false;
	const char* name = eye == 0 ? "NeuralRendering::ReducedSelectedLeft" : "NeuralRendering::ReducedSelectedRight";
	if (!EnsureFoveatedTexture(selected, source, width, height, false, true, true, false, name, DXGI_FORMAT_UNKNOWN, sourceDescription))
		return false;
	Util::GpuMemoryBudget::Get().Sample(device, 0, true);
	return true;
}

bool Upscaling::PrepareReducedResolutionNeuralOutputTarget(uint32_t eye, NeuralRendering::RendererApplyArgs& args, bool fuseSelection)
{
	auto* centerColor = GetFoveatedCenterInput(eye, UpscalingTextures::CenterInput::Color);
	if (eye >= 2 || args.renderingMode != NeuralRendering::RenderingMode::ReducedResolution ||
		!centerColor || !centerColor->srv ||
		!CSX::NvidiaComIdentity::IsSame(args.colorInput, centerColor->resource.get()) ||
		args.colorWidth != args.outputWidth || args.colorHeight != args.outputHeight ||
		!args.computeSubrect.Fits(args.outputWidth, args.outputHeight))
		return false;
	const auto selection = args.characterVisualIsolation ? GetPreparedCharacterSelection(settings, args.featureSlot,
															   args.frameId, args.sourceWorldFrame, args.generation, args.outputWidth, args.outputHeight) :
	                                                       NeuralRendering::CharacterPreparedSelection{};
	if (args.characterVisualIsolation && !selection.mask && !selection.sceneCategories)
		return false;
	fuseSelection = fuseSelection || selection.sceneCategories.has_value();
	auto& selected = foveatedCenterNeuralSelected[eye];
	if (!EnsureReducedResolutionNeuralSelected(eye, args.colorInput, args.outputWidth, args.outputHeight))
		return false;
	args.modelOutputSelection.reset();
	if (fuseSelection) {
		args.colorOutput = selected->resource.get();
		NeuralRendering::ModelOutputSelection output;
		output.destination = selected->uav.get();
		output.mask = selection.mask;
		output.maskSupport = selection.maskSupport;
		output.providerBlending = selection.providerBlending;
		output.sceneCategories = selection.sceneCategories;
		args.modelOutputSelection = std::move(output);
		foveatedCenterNeuralOut[eye].reset();
		return true;
	}
	auto& output = foveatedCenterNeuralOut[eye];
	const char* outputName = eye == 0 ? "NeuralRendering::ReducedOutputLeft" : "NeuralRendering::ReducedOutputRight";
	if (!EnsureFoveatedTexture(output, args.colorInput, args.outputWidth, args.outputHeight,
			false, true, false, false, outputName))
		return false;
	args.colorOutput = output->resource.get();
	return true;
}

bool Upscaling::PrepareReducedResolutionNeuralOutput(uint32_t eye, const NeuralRendering::RendererApplyArgs& args)
{
	auto* centerColor = GetFoveatedCenterInput(eye, UpscalingTextures::CenterInput::Color);
	auto* context = globals::d3d::context;
	if (!context || eye >= 2 || !centerColor || !centerColor->srv ||
		!foveatedCenterNeuralOut[eye] || !foveatedCenterNeuralOut[eye]->srv ||
		args.colorWidth != args.outputWidth || args.colorHeight != args.outputHeight)
		return false;
	if (!args.computeSubrect.Fits(args.outputWidth, args.outputHeight))
		return false;
	const auto dispatchedPixels = args.computeSubrect.Area();
	const auto selection = args.characterVisualIsolation ? GetPreparedCharacterSelection(settings, args.featureSlot,
															   args.frameId, args.sourceWorldFrame, args.generation, args.outputWidth, args.outputHeight) :
	                                                       NeuralRendering::CharacterPreparedSelection{};
	const auto& mask = selection.mask;
	if (args.characterVisualIsolation && !mask)
		return false;
	auto& selected = foveatedCenterNeuralSelected[eye];
	if (!EnsureReducedResolutionNeuralSelected(eye, args.colorInput, args.outputWidth, args.outputHeight))
		return false;
	NeuralRendering::ComputeStateGuard<3> stateGuard(context);
	winrt::com_ptr<ID3D11SamplerState> previousSampler;
	context->CSGetSamplers(0, 1, previousSampler.put());
	auto restoreSampler = ScopeExit([&]() { auto* sampler = previousSampler.get(); context->CSSetSamplers(0, 1, &sampler); });
	const auto capture = CaptureNeuralStage(args.featureSlot < 2 ? NeuralStereoRouteRole::Main : NeuralStereoRouteRole::Submit,
		eye, args.frameId, args.sourceWorldFrame, args.generation, "pre_upscale_selection");
	CS_GPU_PASS_CAPTURE("NeuralRendering::ReducedCharacterSelection", capture);
	// Full-image selection writes every texel and reads its baseline from the source SRV.
	const bool copyBaseline = dispatchedPixels != static_cast<uint64_t>(args.outputWidth) * args.outputHeight;
	if (copyBaseline)
		context->CopyResource(selected->resource.get(), args.colorInput);
	FoveatedDispatchRect rect{};
	rect.inputWidth = rect.outputWidth = args.outputWidth;
	rect.inputHeight = rect.outputHeight = args.outputHeight;
	const auto& region = args.computeSubrect;
	const FoveatedRegionPlan::Rect visible{ region.baseX, region.baseY, region.baseX + region.width, region.baseY + region.height };
	if (!DispatchFoveatedBlendPass(foveatedCenterNeuralOut[eye]->srv.get(), selected->uav.get(),
			args.outputWidth, args.outputHeight, rect, visible, 1.0f, 1.0f, float2{ 0.0f, 0.0f }, 0.0f, 0,
			mask ? centerColor->srv.get() : nullptr, mask.Get(), 0u, true, mask ? &selection.maskSupport : nullptr, selection.providerBlending))
		return false;
	RecordNeuralStageWork(capture, dispatchedPixels,
		copyBaseline ? NeuralRendering::LogicalTextureBytes(selected->desc.Format, selected->desc.Width, selected->desc.Height) : 0u);
	return true;
}

bool Upscaling::ResolveCharacterCompositeInputs(
	uint32_t a_eyeIndex,
	Streamline::DLSSViewportRole a_viewportRole,
	uint32_t a_frame,
	uint32_t a_sourceWorldFrame,
	uint64_t a_generation,
	uint32_t a_width,
	uint32_t a_height,
	ID3D11ShaderResourceView* a_centerOutput,
	CharacterCompositeInputs& a_result) noexcept
{
	a_result = {};
	if (a_eyeIndex >= std::size(foveatedCenterNeuralOut) || !a_centerOutput ||
		!a_width || !a_height ||
		!foveatedCenterNeuralOut[a_eyeIndex] ||
		!foveatedCenterNeuralOut[a_eyeIndex]->srv) {
		return false;
	}

	const uint32_t featureSlot = a_eyeIndex +
	                             (a_viewportRole ==
											 Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ?
										 2u :
										 0u);
	auto selection = NeuralRendering::CharacterRendering::Instance()
	                     .GetPreparedSelection(
							 featureSlot, a_frame, a_sourceWorldFrame,
							 a_generation, a_width, a_height);
	a_result.mask = std::move(selection.mask);
	a_result.maskSupport = selection.maskSupport;
	a_result.providerBlending = selection.providerBlending;
	if (!a_result.mask)
		return false;

	a_result.center = foveatedCenterNeuralOut[a_eyeIndex]->srv.get();
	a_result.baseline = a_centerOutput;
	return true;
}

bool Upscaling::ResolveSubmitCharacterCompositeInputs(
	uint32_t a_eyeIndex,
	uint32_t a_frame,
	uint32_t a_sourceWorldFrame,
	uint64_t a_generation,
	uint32_t a_width,
	uint32_t a_height,
	ID3D11ShaderResourceView* a_baseline,
	CharacterCompositeInputs& a_result) noexcept
{
	a_result = {};
	if (a_eyeIndex >= std::size(submitNeuralFloatColorOut) || !a_baseline ||
		!a_width || !a_height || !submitNeuralFloatColorOut[a_eyeIndex] ||
		!submitNeuralFloatColorOut[a_eyeIndex]->resource ||
		!submitNeuralFloatColorOut[a_eyeIndex]->srv) {
		return false;
	}
	auto selection = GetPreparedCharacterSelection(
		settings, a_eyeIndex + 2u, a_frame, a_sourceWorldFrame,
		a_generation, a_width, a_height);
	a_result.mask = std::move(selection.mask);
	a_result.maskSupport = selection.maskSupport;
	a_result.providerBlending = selection.providerBlending;
	if (!a_result.mask)
		return false;
	a_result.center = submitNeuralFloatColorOut[a_eyeIndex]->srv.get();
	a_result.baseline = a_baseline;
	return true;
}

namespace UpscalingDetail
{
	uint32_t BuildNeuralCenterEyeMask(
		const std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		bool Upscaling::NeuralCenterDispatchResult::* a_member) noexcept
	{
		uint32_t mask = 0;
		for (uint32_t eye = 0; eye < a_results.size(); ++eye) {
			if (a_results[eye].*a_member)
				mask |= 1u << eye;
		}
		return mask;
	}

	bool FinalizePreparedNeuralStereoInputs(
		Upscaling& a_upscaling,
		std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		std::array<NeuralRendering::RendererApplyArgs, 2>& a_batchArgs,
		uint64_t* a_settingsKey = nullptr)
	{
		if (BuildNeuralCenterEyeMask(a_results, &Upscaling::NeuralCenterDispatchResult::prepared) != (globals::game::isVR ? 0b11u : 0b01u))
			return true;
		if (a_batchArgs[0].characterVisualIsolation || a_batchArgs[1].characterVisualIsolation) {
			if (!a_batchArgs[0].characterVisualIsolation || (globals::game::isVR && !a_batchArgs[1].characterVisualIsolation))
				return false;
			std::array<NeuralRendering::CharacterMaskPrepareArgs, 2> prepareArgs{};
			std::array<NeuralRendering::CharacterMaskPrepareResult, 2> maskResults{};
			for (std::uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye)
				prepareArgs[eye] = BuildCharacterMaskPrepareArgs(a_upscaling.settings, eye,
					a_batchArgs[eye].sourceWorldFrame, a_batchArgs[eye]);
			if (!NeuralRendering::CharacterRendering::Instance().FinalizePreparedMasks(
					std::span(prepareArgs).first(globals::game::isVR ? 2u : 1u),
					std::span(maskResults).first(globals::game::isVR ? 2u : 1u)))
				return false;
			for (std::uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
				a_batchArgs[eye].computeSubrect = maskResults[eye].computeSubrect;
				a_batchArgs[eye].roi = maskResults[eye].roi;
				a_batchArgs[eye].packedCrops = maskResults[eye].packedCrops;
#ifdef DEVBENCH_BRIDGE_ENABLED
				a_batchArgs[eye].packedCropPlanning = maskResults[eye].packedCropPlanning;
#endif
				a_batchArgs[eye].reset = a_batchArgs[eye].reset || maskResults[eye].resetHistory;
				a_batchArgs[eye].characterEvidence = maskResults[eye].evidence;
				a_results[eye].bypassed = !maskResults[eye].requiresEvaluation;
				if (!a_results[eye].bypassed && !BindPreparedActorBlending(a_batchArgs[eye]))
					return false;
			}
			if (globals::game::isVR && !a_results[0].bypassed && !a_results[1].bypassed) {
				const bool reset = a_batchArgs[0].reset || a_batchArgs[1].reset;
				a_batchArgs[0].reset = a_batchArgs[1].reset = reset;
			}
			if (a_settingsKey)
				*a_settingsKey = prepareArgs[0].cropConfigurationKey;
		}
		// Validate both eye plans before converting the regions inference will read.
		// Final-LDR conversion follows rollback setup in its caller.
		for (std::uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
			const auto& args = a_batchArgs[eye];
			if (a_results[eye].bypassed || args.insertionPoint != NeuralRendering::InsertionPoint::UpscaledCenter)
				continue;
			const auto& destination = a_upscaling.submitNeuralFloatColorIn[eye];
			if (!destination || args.colorInput != destination->resource.get())
				continue;
			const auto& source = a_upscaling.foveatedCenterColorOut[eye];
			const auto region = NeuralRendering::MapComputeSubrect(args.computeSubrect,
				args.outputWidth, args.outputHeight, args.colorWidth, args.colorHeight);
			CS_GPU_DETAIL_PASS("NeuralRendering::InputPreparation", args.executionContext.inputPreparation);
			if (!source || !source->srv || !destination->uav ||
				!region.Fits(args.colorWidth, args.colorHeight) ||
				!a_upscaling.DispatchSubmitStageColorRegion(source->srv.get(), destination->uav.get(),
					source->desc.Width, source->desc.Height,
					region.baseX, region.baseY, region.width, region.height,
					region.width, region.height, region.baseX, region.baseY,
					"DLSS NR Submit Float Input"))
				return false;
		}
		return true;
	}

	void ResolveAbortedCharacterFeature18Preparations(
		const std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		const std::array<NeuralRendering::RendererApplyArgs, 2>& a_args) noexcept
	{
		for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
			if (!a_results[eye].prepared || a_args[eye].featureSlot >= 32u)
				continue;
			NeuralRendering::CharacterRendering::Instance()
				.ResolveFeature18Disposition(
					a_args[eye].frameId,
					a_args[eye].sourceWorldFrame,
					a_args[eye].generation,
					1u << a_args[eye].featureSlot,
					0u,
					0u,
					0u);
		}
	}

	bool PrepareNeuralStereoOutputTargets(
		Upscaling& a_upscaling,
		std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		std::array<NeuralRendering::RendererApplyArgs, 2>& a_batchArgs,
		NeuralRendering::PipelineArrangement a_arrangement)
	{
		const uint32_t evaluationEyeMask =
			BuildNeuralCenterEyeMask(a_results, &Upscaling::NeuralCenterDispatchResult::prepared) &
			~BuildNeuralCenterEyeMask(a_results, &Upscaling::NeuralCenterDispatchResult::bypassed) & 0b11u;
		if (evaluationEyeMask && NeuralRendering::RunsBeforeDlss(a_arrangement)) {
			bool fuseSelection = false, pressureResolutionEnabled = false;
			for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
				if (evaluationEyeMask & (1u << eye)) {
					fuseSelection = fuseSelection || NeuralRendering::ModelResolution::Required(a_batchArgs[eye]);
					pressureResolutionEnabled |= a_batchArgs[eye].pressureResolutionEnabled;
				}
			}
			fuseSelection = fuseSelection || (pressureResolutionEnabled &&
												 NeuralRendering::Renderer::Instance().ModelResolutionCeiling() < NeuralRendering::kMaximumModelResolutionPercent);
			for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
				if ((evaluationEyeMask & (1u << eye)) && !a_upscaling.PrepareReducedResolutionNeuralOutputTarget(eye, a_batchArgs[eye], fuseSelection)) {
					return false;
				}
			}
		}
		return true;
	}

	NeuralStereoEvaluationSummary EvaluateFinalizedNeuralStereo(
		Upscaling& a_upscaling,
		std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		const std::array<NeuralRendering::RendererApplyArgs, 2>& a_batchArgs,
		bool a_batchedStereo,
		Upscaling::NeuralStereoRouteRole a_routeRole,
		NeuralRendering::PipelineArrangement a_arrangement)
	{
		NeuralStereoEvaluationSummary summary{
			.preparedEyeMask = BuildNeuralCenterEyeMask(
				a_results, &Upscaling::NeuralCenterDispatchResult::prepared),
			.successfulEyeMask = BuildNeuralCenterEyeMask(
				a_results, &Upscaling::NeuralCenterDispatchResult::applied),
		};
		summary.bypassedEyeMask = BuildNeuralCenterEyeMask(
			a_results, &Upscaling::NeuralCenterDispatchResult::bypassed);
		const uint32_t evaluationEyeMask =
			summary.preparedEyeMask & ~summary.bypassedEyeMask & 0b11u;
		std::array<bool, 2> evaluatedEyes{};
		std::array<bool, 2> successfulEyes{};

		if (summary.preparedEyeMask == (globals::game::isVR ? 0b11u : 0b01u) && evaluationEyeMask == 0) {
			summary.pairBypassed = true;
		} else if (summary.preparedEyeMask == (globals::game::isVR ? 0b11u : 0b01u)) {
			NeuralRendering::RendererApplyOutcome outcome{};
			bool applied = false;
			if (evaluationEyeMask == 0b11u) {
				applied = a_batchedStereo ?
				              NeuralRendering::Renderer::Instance().ApplyStereo(
								  a_batchArgs, &outcome) :
				              NeuralRendering::Renderer::Instance().ApplySequentialStereo(
								  a_batchArgs, &outcome);
			} else {
				const uint32_t eye = evaluationEyeMask == 0b01u ? 0u : 1u;
				applied = NeuralRendering::Renderer::Instance().Apply(
					a_batchArgs[eye], &outcome);
			}
			if (outcome.spatialHistoryReset)
				a_upscaling.RequestHistoryReset();
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (outcome.reconstructionHistoryReset)
				a_upscaling.RequestHistoryReset();
#endif
			for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
				const bool attempted =
					outcome.WasEvaluationAttempted(a_batchArgs[eye].featureSlot);
				const bool succeeded =
					outcome.WasEvaluationSuccessful(a_batchArgs[eye].featureSlot);
				a_results[eye].attempted =
					a_results[eye].attempted || attempted;
				evaluatedEyes[eye] = attempted;
				a_upscaling.RecordNeuralPassTelemetry(
					a_routeRole,
					eye,
					Upscaling::NeuralPhysicalPass::Feature18,
					attempted,
					succeeded,
					a_batchArgs[eye].frameId);
			}
			if (applied && NeuralRendering::RunsBeforeDlss(a_arrangement)) {
				for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
					if ((evaluationEyeMask & (1u << eye)) == 0)
						continue;
					const auto& args = a_batchArgs[eye];
					const bool selected = args.modelOutputSelection ? outcome.WasOutputSelected(args.featureSlot) :
					                                                  a_upscaling.PrepareReducedResolutionNeuralOutput(eye, args);
					if (!selected) {
						applied = false;
						a_upscaling.RequestHistoryReset();
						break;
					}
				}
			}
			if (applied) {
				for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
					if ((evaluationEyeMask & (1u << eye)) == 0)
						continue;
					a_results[eye].applied = true;
					a_results[eye].bypassed = false;
					evaluatedEyes[eye] = true;
					successfulEyes[eye] = true;
				}
				summary.successfulEyeMask = evaluationEyeMask;
			} else if (outcome.evaluationAttemptedFeatureSlotMask != 0 && !outcome.startupDeferred) {
				a_upscaling.RequestHistoryReset();
			}
		} else if (summary.preparedEyeMask != 0) {
			a_upscaling.RequestHistoryReset();
		}
		for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
			if (!a_results[eye].prepared || a_batchArgs[eye].featureSlot >= 32u)
				continue;
			NeuralRendering::CharacterRendering::Instance()
				.ResolveFeature18Disposition(
					a_batchArgs[eye].frameId,
					a_batchArgs[eye].sourceWorldFrame,
					a_batchArgs[eye].generation,
					1u << a_batchArgs[eye].featureSlot,
					evaluatedEyes[eye] ?
						1u << a_batchArgs[eye].featureSlot :
						0u,
					successfulEyes[eye] ?
						1u << a_batchArgs[eye].featureSlot :
						0u,
					(summary.bypassedEyeMask & (1u << eye)) != 0 ?
						1u << a_batchArgs[eye].featureSlot :
						0u);
		}

		summary.pairApplied = summary.preparedEyeMask == (globals::game::isVR ? 0b11u : 0b01u) &&
		                      NeuralRendering::IsCompleteNeuralImageResult(summary.successfulEyeMask, summary.bypassedEyeMask, globals::game::isVR);
		if (summary.successfulEyeMask != 0 && !summary.pairApplied)
			a_upscaling.RequestHistoryReset();
		return summary;
	}

	NeuralStereoEvaluationSummary EvaluatePreparedNeuralStereo(
		Upscaling& a_upscaling,
		std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		std::array<NeuralRendering::RendererApplyArgs, 2>& a_batchArgs,
		bool a_batchedStereo,
		Upscaling::NeuralStereoRouteRole a_routeRole)
	{
		if (!FinalizePreparedNeuralStereoInputs(a_upscaling, a_results, a_batchArgs)) {
			a_upscaling.RequestHistoryReset();
			return {};
		}
		const auto arrangement = a_upscaling.GetNeuralRenderingArrangement();
		if (!PrepareNeuralStereoOutputTargets(a_upscaling, a_results, a_batchArgs, arrangement)) {
			a_upscaling.RequestHistoryReset();
			return {};
		}
		return EvaluateFinalizedNeuralStereo(a_upscaling, a_results, a_batchArgs, a_batchedStereo, a_routeRole, arrangement);
	}

	class FinalizedFinalLdrNeuralInputs
	{
	public:
		/** Freezes one validated eye set, its source identity, policy and inference regions. */
		static std::optional<FinalizedFinalLdrNeuralInputs> Create(
			Upscaling& a_upscaling,
			std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
			std::array<NeuralRendering::RendererApplyArgs, 2>& a_args,
			bool a_batchedStereo, Upscaling::NeuralStereoRouteRole a_role)
		{
			const uint32_t expectedEyeMask = globals::game::isVR ? 0b11u : 0b01u;
			if (BuildNeuralCenterEyeMask(a_results, &Upscaling::NeuralCenterDispatchResult::prepared) != expectedEyeMask)
				return std::nullopt;
			for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
				if (a_args[eye].insertionPoint != NeuralRendering::InsertionPoint::FinalLdrPreUi)
					return std::nullopt;
			}
			auto settingsKey = a_args[0].characterVisualIsolation || a_args[1].characterVisualIsolation ?
			                       std::optional<uint64_t>{ 0 } :
			                       std::nullopt;
			if (!FinalizePreparedNeuralStereoInputs(a_upscaling, a_results, a_args, settingsKey ? &*settingsKey : nullptr))
				return std::nullopt;
			const auto arrangement = a_upscaling.GetNeuralRenderingArrangement();
			if (!PrepareNeuralStereoOutputTargets(a_upscaling, a_results, a_args, arrangement)) {
				a_upscaling.RequestHistoryReset();
				return std::nullopt;
			}
			return FinalizedFinalLdrNeuralInputs(a_upscaling, a_results, std::move(a_args),
				a_batchedStereo, a_role, expectedEyeMask, settingsKey, arrangement);
		}

		FinalizedFinalLdrNeuralInputs(const FinalizedFinalLdrNeuralInputs&) = delete;
		FinalizedFinalLdrNeuralInputs& operator=(const FinalizedFinalLdrNeuralInputs&) = delete;
		FinalizedFinalLdrNeuralInputs(FinalizedFinalLdrNeuralInputs&&) = default;
		FinalizedFinalLdrNeuralInputs& operator=(FinalizedFinalLdrNeuralInputs&&) = default;

		/** The rollback, conversion and evaluation consumers share these immutable arguments. */
		[[nodiscard]] const auto& Args() const { return args_; }
		/** Uses the empty-region decisions frozen during finalisation. */
		[[nodiscard]] bool WillEvaluate() const { return bypassedEyeMask_ != expectedEyeMask_; }
		/** Participating eyes are frozen with the finalized compute rectangles. */
		[[nodiscard]] uint32_t ActiveEyeMask() const { return expectedEyeMask_ & ~bypassedEyeMask_; }

		/** Consumes this operation's validated plan without repeating character finalisation. */
		NeuralStereoEvaluationSummary Evaluate()
		{
			// Moving the retained device/context transfers this plan's evaluation authority.
			if (std::exchange(evaluated_, true) ||
				!deviceOwner_ || !contextOwner_ ||
				(globals::game::isVR ? 0b11u : 0b01u) != expectedEyeMask_ ||
				!globals::state || globals::state->frameCount != args_[0].frameId ||
				globals::d3d::device != args_[0].device || globals::d3d::context != args_[0].context ||
				(settingsKey_ && (BuildNeuralRenderingSettingsKey(upscaling_->settings, false) != *settingsKey_ ||
									 upscaling_->settings.neuralCharacterCropMode != characterCropMode_)) ||
				BuildNeuralCenterEyeMask(*results_, &Upscaling::NeuralCenterDispatchResult::prepared) != expectedEyeMask_ ||
				BuildNeuralCenterEyeMask(*results_, &Upscaling::NeuralCenterDispatchResult::bypassed) != bypassedEyeMask_) {
				upscaling_->RequestHistoryReset();
				return {};
			}
			return EvaluateFinalizedNeuralStereo(*upscaling_, *results_, args_, batchedStereo_, role_, arrangement_);
		}

	private:
		FinalizedFinalLdrNeuralInputs(Upscaling& a_upscaling,
			std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
			std::array<NeuralRendering::RendererApplyArgs, 2>&& a_args,
			bool a_batchedStereo, Upscaling::NeuralStereoRouteRole a_role,
			uint32_t a_expectedEyeMask, std::optional<uint64_t> a_settingsKey,
			NeuralRendering::PipelineArrangement a_arrangement) :
			upscaling_(&a_upscaling), results_(&a_results), args_(std::move(a_args)),
			settingsKey_(a_settingsKey), characterCropMode_(a_upscaling.settings.neuralCharacterCropMode),
			expectedEyeMask_(a_expectedEyeMask),
			bypassedEyeMask_(BuildNeuralCenterEyeMask(a_results, &Upscaling::NeuralCenterDispatchResult::bypassed)),
			batchedStereo_(a_batchedStereo), role_(a_role), arrangement_(a_arrangement)
		{
			deviceOwner_.copy_from(args_[0].device);
			contextOwner_.copy_from(args_[0].context);
			for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
				resourceOwners_[eye][0].copy_from(args_[eye].colorInput);
				resourceOwners_[eye][1].copy_from(args_[eye].depthGuide);
				resourceOwners_[eye][2].copy_from(args_[eye].motionVectors);
				resourceOwners_[eye][3].copy_from(args_[eye].colorOutput);
				depthViewOwners_[eye].copy_from(args_[eye].depthGuideSRV);
			}
		}

		Upscaling* upscaling_;
		std::array<Upscaling::NeuralCenterDispatchResult, 2>* results_;
		std::array<NeuralRendering::RendererApplyArgs, 2> args_;
		winrt::com_ptr<ID3D11Device> deviceOwner_;
		winrt::com_ptr<ID3D11DeviceContext> contextOwner_;
		std::array<std::array<winrt::com_ptr<ID3D11Resource>, 4>, 2> resourceOwners_;
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 2> depthViewOwners_;
		// Mask preparation excludes crop mode from its key, so retain that control separately.
		std::optional<uint64_t> settingsKey_;
		uint32_t characterCropMode_;
		uint32_t expectedEyeMask_, bypassedEyeMask_;
		bool batchedStereo_;
		Upscaling::NeuralStereoRouteRole role_;
		NeuralRendering::PipelineArrangement arrangement_;
		bool evaluated_ = false;
	};
}

bool Upscaling::PrepareFlatReducedResolutionNeuralInput(ID3D11Resource* color, ID3D11Resource* depth,
	ID3D11Resource* motion, NeuralStereoRouteSnapshot& route) noexcept
{
	route = {};
	if (globals::game::isVR || !globals::state || !IsNeuralRenderingRequested() ||
		GetNeuralRenderingMode() != NeuralRendering::RenderingMode::ReducedResolution)
		return false;
	route.valid = route.requested = true;
	route.role = NeuralStereoRouteRole::Main;
	route.frame = globals::state->frameCount;
	route.generation = std::max<uint64_t>(vrDLSSRuntimeResourceGeneration, 1u);
	route.arrangement = static_cast<uint32_t>(NeuralRendering::PipelineArrangement::NeuralThenDlss);
	route.insertionPoint = static_cast<uint32_t>(NeuralRendering::InsertionPoint::UpscaledCenter);
	route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
	route.fallbackReason = NeuralStereoFallbackReason::StereoPreflightFailed;
	std::array<NeuralCenterDispatchResult, 2> results{};
	std::array<NeuralRendering::RendererApplyArgs, 2> batchArgs{};
	bool dispositionsResolved = false;
	const auto resolveAborted = ScopeExit([&]() {
		if (!dispositionsResolved)
			ResolveAbortedCharacterFeature18Preparations(results, batchArgs);
	});
	try {
		BeginNeuralCaptureFrame(NeuralStereoRouteRole::Main, route.frame);
		route.hardMenuBlocked = IsNeuralRenderingHardMenuBlocked(*this, globals::state);
		route.menuContinuityAllowed = !route.hardMenuBlocked;
		route.temporalAdmission = BuildNeuralTemporalAdmission(route.role, route.hardMenuBlocked, route.menuContinuityAllowed);
		ObserveNeuralTemporalAdmission(route.role, route.temporalAdmission);
		if (!route.temporalAdmission.admitted || route.temporalAdmission.sourceWorldFrame != route.frame) {
			route.fallbackReason = !route.temporalAdmission.admitted ?
			                           GetNeuralTemporalFallbackReason(route.temporalAdmission) :
			                           NeuralStereoFallbackReason::TemporalSourceStale;
			return false;
		}
		route.frameGenerationActive = IsNeuralRenderingFrameGenerationBlocked();
		route.frameGenerationGatePassed = !route.frameGenerationActive;
		if (route.frameGenerationActive) {
			route.fallbackReason = NeuralStereoFallbackReason::FrameGeneration;
			return false;
		}
		if (!TryClaimNeuralRenderingRoute(route.role)) {
			route.fallbackReason = NeuralStereoFallbackReason::RouteIneligible;
			return false;
		}
		auto* context = globals::d3d::context;
		uint32_t width = 0, height = 0, displayWidth = 0, displayHeight = 0;
		if (!context || !globals::d3d::device || !globals::deferred || !globals::deferred->linearSampler ||
			!foveatedCenterBlendCB || !GetRuntimeFoveatedRegionDimensions(width, height, displayWidth, displayHeight) ||
			!width || !height || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
			return false;
		DXGI_FORMAT colorFormat = DXGI_FORMAT_UNKNOWN;
		for (auto* source : { color, depth, motion }) {
			D3D11_TEXTURE2D_DESC desc{};
			if (!TryGetTexture2DDesc(source, desc) || width > desc.Width || height > desc.Height ||
				desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1)
				return false;
			if (source == color)
				colorFormat = desc.Format;
		}
		// Private staging isolates active source pixels from spare engine allocation capacity.
		if (!GetFoveatedCenterBlendCS(colorFormat) ||
			!EnsureFoveatedTexture(foveatedCenterColorIn[0], color, width, height,
				false, true, false, false, "NeuralRendering::ReducedColorMono") ||
			!EnsureReducedResolutionNeuralSelected(0, color, width, height) ||
			!EnsureFoveatedTexture(foveatedCenterDepth[0], depth, width, height,
				false, true, true, false, "NeuralRendering::ReducedDepthMono", DXGI_FORMAT_R32_FLOAT) ||
			!EnsureFoveatedTexture(foveatedCenterMotionVectors[0], motion, width, height,
				false, true, false, false, "NeuralRendering::ReducedMotionMono"))
			return false;
		NeuralRendering::ComputeStateGuard<4, 4> stateGuard(context);
		const auto capture = CaptureNeuralStage(route.role, 0u, route.frame,
			route.temporalAdmission.sourceWorldFrame, route.generation, "reduced_mono_input_preparation");
		{
			CS_GPU_PASS_CAPTURE("NeuralRendering::PrepareReducedMonoInputs", capture);
			const D3D11_BOX sourceBox{ 0u, 0u, 0u, width, height, 1u };
			if (!CopyRawDepthRegion(depth, *foveatedCenterDepth[0], sourceBox))
				return false;
			context->CopySubresourceRegion(foveatedCenterColorIn[0]->resource.get(), 0, 0, 0, 0, color, 0, &sourceBox);
			context->CopySubresourceRegion(foveatedCenterMotionVectors[0]->resource.get(), 0, 0, 0, 0, motion, 0, &sourceBox);
			const auto colorBytes = NeuralRendering::LogicalTextureBytes(foveatedCenterColorIn[0]->desc.Format, width, height);
			const auto depthBytes = NeuralRendering::LogicalTextureBytes(foveatedCenterDepth[0]->desc.Format, width, height);
			const auto motionBytes = NeuralRendering::LogicalTextureBytes(foveatedCenterMotionVectors[0]->desc.Format, width, height);
			const auto copiedBytes = colorBytes && depthBytes && motionBytes ?
			                             std::optional<uint64_t>(*colorBytes + *depthBytes + *motionBytes) :
			                             std::nullopt;
			RecordNeuralStageWork(capture, uint64_t(width) * height, copiedBytes);
		}
		auto& args = batchArgs[0];
		args.device = globals::d3d::device;
		args.context = context;
		args.featureSlot = 0;
		args.frameId = route.frame;
		args.sourceWorldFrame = route.temporalAdmission.sourceWorldFrame;
		args.generation = route.generation;
		args.insertionPoint = NeuralRendering::InsertionPoint::UpscaledCenter;
		args.colorInput = foveatedCenterColorIn[0]->resource.get();
		args.colorOutput = foveatedCenterNeuralSelected[0]->resource.get();
		args.depthGuide = foveatedCenterDepth[0]->resource.get();
		args.depthGuideSRV = foveatedCenterDepth[0]->srv.get();
		const auto* depthSnapshot = GetSubmitTemporalSnapshotForDispatch();
		args.depthConvention = depthSnapshot ? depthSnapshot->key.depthConvention : globals::features::reverseZ.GetConvention();
		args.depthGeneration = depthSnapshot ? depthSnapshot->key.depthGeneration : globals::features::reverseZ.GetGeneration();
		args.motionVectors = foveatedCenterMotionVectors[0]->resource.get();
		args.colorWidth = args.guideWidth = args.outputWidth = width;
		args.colorHeight = args.guideHeight = args.outputHeight = height;
		args.viewportCrop = { .fullInput = { width, height }, .input = { 0, 0, width, height }, .fullOutput = { width, height }, .output = { 0, 0, width, height } };
		auto dlssCrop = args.viewportCrop;
		dlssCrop.fullOutput = { displayWidth, displayHeight };
		dlssCrop.output = { 0, 0, displayWidth, displayHeight };
		SetNeuralExecutionContext(args, dlssCrop, { 0, 0 }, { 0, 0 });
		args.featureUpscaling = false;
		args.reset = true;  // Route C leaves temporal reconstruction to ordinary DLSS.
		args.tuning = BuildNeuralRenderingTuning(settings);
		args.tuning.depthInverted = args.depthConvention == Depth::Convention::Reversed;
		bool requiresEvaluation = true;
		if (!PrepareCharacterSelectionMask(settings, 0, args.sourceWorldFrame, requiresEvaluation, args))
			return false;
		if (requiresEvaluation && !args.computeSubrect.IsValid())
			args.computeSubrect = NeuralRendering::BuildCenteredComputeSubrect(width, height, args.tuning.singleSubrectScale);
		results[0].requested = results[0].prepared = true;
		results[0].bypassed = !requiresEvaluation;
		route.eligible = route.sourceBatchEligible = route.sourceSignatureProven = true;
		const auto hdr = GetDLSSColorResourceHDR(color);
		route.colorBuffersHDRKnown = hdr.has_value();
		route.colorBuffersHDR = hdr.value_or(false);
		const auto summary = EvaluatePreparedNeuralStereo(*this, results, batchArgs, false, route.role);
		dispositionsResolved = summary.preparedEyeMask == 1u;
		route.preparedEyeMask = summary.preparedEyeMask;
		route.attemptedEyeMask = results[0].attempted ? 1u : 0u;
		route.appliedEyeMask = summary.successfulEyeMask;
		route.bypassedEyeMask = summary.bypassedEyeMask;
		route.fallbackReason = summary.pairApplied || summary.pairBypassed ?
		                           NeuralStereoFallbackReason::None :
		                           NeuralStereoFallbackReason::NeuralEvaluationFailed;
		return summary.pairApplied;
	} catch (const std::exception& error) {
		static bool loggedFailure = false;
		LogWarnOnce(loggedFailure, "[NeuralRendering] Mono pre-DLSS preparation failed; preserving the original DLSS input", error);
	} catch (...) {
		static bool loggedFailure = false;
		LogWarnOnce(loggedFailure, "[NeuralRendering] Mono pre-DLSS preparation failed; preserving the original DLSS input");
	}
	RequestHistoryReset();
	return false;
}

bool Upscaling::ApplyFinalLdrNeuralStereo(
	NeuralStereoRouteRole a_role,
	const std::array<FinalLdrNeuralEyeTarget, 2>& a_targets,
	uint32_t a_inputWidthPerEye,
	uint32_t a_inputHeight,
	uint32_t a_outputWidthPerEye,
	uint32_t a_outputHeight,
	uint64_t a_generation,
	uint32_t a_neuralSourceFrame,
	FinalLdrNeuralResult& a_result,
	NeuralRendering::FramebufferTransaction* a_mainTransaction) noexcept
{
	a_result = {};
	const uint32_t eyeCount = globals::game::isVR ? 2u : 1u;
	if (!globals::state || !globals::d3d::device ||
		!globals::d3d::context || !globals::deferred ||
		GetLatchedNeuralRenderingInsertionPoint() !=
			NeuralRendering::InsertionPoint::FinalLdrPreUi ||
		IsNeuralRenderingInsertionTransitionBlocked() ||
		!IsNeuralRenderingRequested() ||
		IsNeuralRenderingFrameGenerationBlocked() ||
		!TryClaimNeuralRenderingRoute(a_role)) {
		return false;
	}
	auto* context = globals::d3d::context;
	std::array<D3D11_TEXTURE2D_DESC, 2> targetDescs{};
	std::array<D3D11_UNORDERED_ACCESS_VIEW_DESC, 2> targetUavDescs{};
	D3D11_FEATURE_DATA_FORMAT_SUPPORT2 formatSupport{};
	HRESULT formatSupportResult = S_OK;
	enum class LateStage : uint32_t
	{
		Preflight,
		Shader,
		Target,
		Formats,
		TypedUav,
		Resources,
		InputConversion,
		Evaluation,
		OutputCommit,
		Blend
	};
	constexpr std::array stageNames{ "preflight", "shader", "target_contract", "eye_formats", "typed_uav", "resources", "input_conversion", "evaluation", "output_commit", "blend" };
	LateStage lateStage = LateStage::Preflight;
	uint32_t lateEye = 2u;
	bool lateSucceeded = false;
	auto reportFailure = ScopeExit([&]() noexcept {
		if (lateSucceeded || a_result.bypassedNoCharacters)
			return;
		static std::array<std::atomic_uint32_t, 2> reported{};
		const uint32_t role = a_role == NeuralStereoRouteRole::Main ? 0u : 1u;
		const uint32_t stage = static_cast<uint32_t>(lateStage);
		if ((reported[role].fetch_or(1u << stage, std::memory_order_relaxed) & (1u << stage)) != 0)
			return;
		try {
			logger::warn(
				"[DLSSNR] Final-LDR failed role={} stage={} eye={} frame={} sourceFrame={} expected={}x{} targetFormats={}/{} uavFormats={}/{} targetDimensions={}x{}/{}x{} typedHRESULT=0x{:08X} typedSupport=0x{:X}; preserving normal DLSS",
				role == 0u ? "main" : "submit", stageNames[stage], lateEye < 2u ? (lateEye == 0u ? "left" : "right") : "pair",
				globals::state->frameCount, a_neuralSourceFrame, a_outputWidthPerEye, a_outputHeight,
				static_cast<uint32_t>(targetDescs[0].Format), static_cast<uint32_t>(targetDescs[1].Format),
				static_cast<uint32_t>(targetUavDescs[0].Format), static_cast<uint32_t>(targetUavDescs[1].Format),
				targetDescs[0].Width, targetDescs[0].Height, targetDescs[1].Width, targetDescs[1].Height,
				static_cast<uint32_t>(formatSupportResult), formatSupport.OutFormatSupport2);
		} catch (...) {}
	});
	if (!a_generation ||
		!a_inputWidthPerEye || !a_inputHeight || !a_outputWidthPerEye ||
		!a_outputHeight || !foveatedRectCache.Plan().IsValid() ||
		!foveatedRectCache.MatchesExtent(a_inputWidthPerEye, a_inputHeight, a_outputWidthPerEye, a_outputHeight) ||
		!foveatedCenterBlendCB ||
		!globals::deferred->linearSampler) {
		return false;
	}
	const bool fullResolution = NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR);
	auto& depthGuides = fullResolution ? neuralFullResolutionDepth : foveatedCenterDepth;
	auto& motionGuides = fullResolution ? neuralFullResolutionMotionVectors : foveatedCenterMotionVectors;

	lateStage = LateStage::Target;
	for (uint32_t eye = 0; eye < eyeCount; ++eye) {
		lateEye = eye;
		const auto& target = a_targets[eye];
		const auto& rect = foveatedRectCache.Rect(eye);
		winrt::com_ptr<ID3D11Resource> targetUavResource;
		if (target.uav) {
			target.uav->GetResource(targetUavResource.put());
			target.uav->GetDesc(&targetUavDescs[eye]);
		}
		if (!target.resource || !target.uav ||
			!targetUavResource ||
			GetCOMIdentityAddress(targetUavResource.get()) !=
				GetCOMIdentityAddress(target.resource) ||
			targetUavDescs[eye].Format == DXGI_FORMAT_UNKNOWN ||
			targetUavDescs[eye].ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D ||
			targetUavDescs[eye].Texture2D.MipSlice != target.subresource ||
			!TryGetTexture2DDesc(target.resource, targetDescs[eye]) ||
			targetDescs[eye].SampleDesc.Count != 1 ||
			target.subresource >=
				targetDescs[eye].MipLevels * targetDescs[eye].ArraySize ||
			!rect.inputWidth || !rect.inputHeight || !rect.outputWidth ||
			!rect.outputHeight ||
			rect.inputOffsetX + rect.inputWidth > a_inputWidthPerEye ||
			rect.inputOffsetY + rect.inputHeight > a_inputHeight ||
			rect.outputOffsetX + rect.outputWidth > a_outputWidthPerEye ||
			rect.outputOffsetY + rect.outputHeight > a_outputHeight ||
			target.baseOffsetX > targetDescs[eye].Width ||
			a_outputWidthPerEye >
				targetDescs[eye].Width - target.baseOffsetX ||
			a_outputHeight > targetDescs[eye].Height ||
			!depthGuides[eye] ||
			!depthGuides[eye]->resource ||
			depthGuides[eye]->desc.Width != rect.inputWidth ||
			depthGuides[eye]->desc.Height != rect.inputHeight ||
			!motionGuides[eye] ||
			!motionGuides[eye]->resource ||
			motionGuides[eye]->desc.Width != rect.inputWidth ||
			motionGuides[eye]->desc.Height != rect.inputHeight) {
			return false;
		}
	}
	lateStage = LateStage::Formats;
	lateEye = 2u;
	if (eyeCount == 2u && (targetDescs[0].Format != targetDescs[1].Format ||
							  targetUavDescs[0].Format != targetUavDescs[1].Format)) {
		return false;
	}
	lateStage = LateStage::Shader;
	try {
		if (!GetFoveatedCenterBlendCS(targetUavDescs[0].Format))
			return false;
	} catch (const std::exception& e) {
		static bool loggedLateBlendShaderFailure = false;
		LogWarnOnceFmt(loggedLateBlendShaderFailure,
			"[DLSSNR] Final-LDR blend shader is unavailable; preserving normal DLSS: {}", e.what());
		return false;
	} catch (...) {
		static bool loggedLateBlendShaderFailure = false;
		LogWarnOnceFmt(loggedLateBlendShaderFailure,
			"[DLSSNR] Final-LDR blend shader is unavailable; preserving normal DLSS");
		return false;
	}
	// Bound the model to the destination's representable range before feathering,
	// not only at the UAV store. Float targets retain their original range.
	const uint32_t finalLdrColorMode = UpscalingComposite::GetOutputType(targetUavDescs[0].Format) == UpscalingComposite::OutputType::Unorm ? 2u : 1u;
	lateStage = LateStage::TypedUav;
	formatSupport.InFormat = targetUavDescs[0].Format;
	constexpr UINT requiredUavFormatSupport =
		D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD |
		D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE;
	formatSupportResult = globals::d3d::device->CheckFeatureSupport(
		D3D11_FEATURE_FORMAT_SUPPORT2, &formatSupport, sizeof(formatSupport));
	if (FAILED(formatSupportResult) ||
		(formatSupport.OutFormatSupport2 & requiredUavFormatSupport) !=
			requiredUavFormatSupport) {
		return false;
	}

	std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT>
		previousRTVs{};
	ID3D11DepthStencilView* previousDSV = nullptr;
	ID3D11ComputeShader* previousCS = nullptr;
	std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES>
		previousCSClassInstances{};
	UINT previousCSClassInstanceCount = static_cast<UINT>(
		previousCSClassInstances.size());
	ID3D11Buffer* previousCSCB = nullptr;
	ID3D11ShaderResourceView* previousCSSRV = nullptr;
	ID3D11UnorderedAccessView* previousCSUAV = nullptr;
	ID3D11SamplerState* previousCSSampler = nullptr;
	context->OMGetRenderTargets(
		static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), &previousDSV);
	context->CSGetShader(
		&previousCS, previousCSClassInstances.data(),
		&previousCSClassInstanceCount);
	context->CSGetConstantBuffers(0, 1, &previousCSCB);
	context->CSGetShaderResources(0, 1, &previousCSSRV);
	context->CSGetUnorderedAccessViews(0, 1, &previousCSUAV);
	context->CSGetSamplers(0, 1, &previousCSSampler);
	auto restoreState = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRV = nullptr;
		ID3D11UnorderedAccessView* nullUAV = nullptr;
		context->CSSetShaderResources(0, 1, &nullSRV);
		context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
		context->CSSetShader(
			previousCS, previousCSClassInstances.data(),
			previousCSClassInstanceCount);
		context->CSSetConstantBuffers(0, 1, &previousCSCB);
		context->CSSetShaderResources(0, 1, &previousCSSRV);
		context->CSSetUnorderedAccessViews(0, 1, &previousCSUAV, nullptr);
		context->CSSetSamplers(0, 1, &previousCSSampler);
		context->OMSetRenderTargets(
			static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), previousDSV);
		for (auto* view : previousRTVs) {
			if (view)
				view->Release();
		}
		if (previousDSV)
			previousDSV->Release();
		if (previousCS)
			previousCS->Release();
		for (UINT index = 0; index < previousCSClassInstanceCount; ++index) {
			if (previousCSClassInstances[index])
				previousCSClassInstances[index]->Release();
		}
		if (previousCSCB)
			previousCSCB->Release();
		if (previousCSSRV)
			previousCSSRV->Release();
		if (previousCSUAV)
			previousCSUAV->Release();
		if (previousCSSampler)
			previousCSSampler->Release();
	});
	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	context->CSSetShaderResources(0, 1, &nullSRV);
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	context->OMSetRenderTargets(0, nullptr, nullptr);
	std::array<NeuralRendering::ComputeSubrect, 2> rollbackSubrects{};
	const auto restoreCommittedCenters = [&]() noexcept {
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			if ((a_result.committedEyeMask & (1u << eye)) == 0 ||
				!neuralFinalLdrColorIn[eye] ||
				!neuralFinalLdrColorIn[eye]->resource ||
				!rollbackSubrects[eye].IsValid()) {
				continue;
			}
			const auto& rect = foveatedRectCache.Rect(eye);
			const auto& computeSubrect = rollbackSubrects[eye];
			const D3D11_BOX originalCenterBox{
				computeSubrect.baseX,
				computeSubrect.baseY,
				0u,
				computeSubrect.baseX + computeSubrect.width,
				computeSubrect.baseY + computeSubrect.height,
				1u
			};
			context->CopySubresourceRegion(
				a_targets[eye].resource, a_targets[eye].subresource,
				a_targets[eye].baseOffsetX + rect.outputOffsetX +
					computeSubrect.baseX,
				rect.outputOffsetY + computeSubrect.baseY, 0u,
				neuralFinalLdrColorIn[eye]->resource.get(), 0u,
				&originalCenterBox);
		}
		a_result.committedEyeMask = 0;
	};

	lateStage = LateStage::Resources;
	try {
		CS_GPU_PASS("Upscaling::NeuralFinalLdrPreUi");
		std::array<NeuralCenterDispatchResult, 2> neuralResults{};
		std::array<NeuralRendering::RendererApplyArgs, 2> neuralArgs{};
		std::optional<FinalizedFinalLdrNeuralInputs> finalizedInputs;
		auto resolveAbortedCharacterPreparations = ScopeExit([&]() noexcept {
			ResolveAbortedCharacterFeature18Preparations(
				neuralResults, finalizedInputs ? finalizedInputs->Args() : neuralArgs);
		});
		const bool directCommit = settings.neuralRenderingDirectCommit;
		const bool isolateCharacterOutput =
			UsesCharacterVisualIsolation(settings);
		// Both late routes use the same Feature 18 float contract. Keep a
		// target-format copy only as the exact composite/rollback baseline.
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			lateEye = eye;
			const auto& target = a_targets[eye];
			const auto& rect = foveatedRectCache.Rect(eye);
			const auto& eyePlan = foveatedRectCache.Plan().eyes[eye];
			const char* inputName = eye == 0 ? "NeuralRendering::FinalLdrColorInLeft" : "NeuralRendering::FinalLdrColorInRight";
			const char* depthName = eye == 0 ? "Upscale_FoveatedCenter_Depth_Left" : "Upscale_FoveatedCenter_Depth_Right";
			if (!eyePlan.IsValid() ||
				!EnsureFoveatedTexture(
					neuralFinalLdrColorIn[eye], target.resource,
					rect.outputWidth, rect.outputHeight, false, true, false, false,
					inputName,
					targetUavDescs[eye].Format) ||
				!PrepareSubmitNeuralFloatResources(
					eye, target.resource, rect.outputWidth, rect.outputHeight,
					directCommit, false) ||
				!EnsureFoveatedDepthGuideSRV(
					*depthGuides[eye],
					depthName)) {
				return false;
			}
			auto& args = neuralArgs[eye];
			args.device = globals::d3d::device;
			args.context = context;
			args.featureSlot = eye +
			                   (a_role == NeuralStereoRouteRole::Submit ? 2u : 0u);
			args.frameId = globals::state->frameCount;
			args.sourceWorldFrame = a_neuralSourceFrame;
			args.generation = a_generation;
			args.insertionPoint =
				NeuralRendering::InsertionPoint::FinalLdrPreUi;
			args.colorInput = submitNeuralFloatColorIn[eye]->resource.get();
			args.depthGuide = depthGuides[eye]->resource.get();
			const auto& emptyGuides = neuralGuideEmptyPreparations[a_role == NeuralStereoRouteRole::Submit ? 1u : 0u];
			const bool skippedGuides = emptyGuides.frame <= args.frameId &&
			                           emptyGuides.sourceWorldFrame == args.sourceWorldFrame &&
			                           emptyGuides.generation == args.generation &&
			                           (emptyGuides.emptyEyeMask & (1u << eye)) != 0;
			args.depthGuideSRV = skippedGuides ? nullptr : depthGuides[eye]->srv.get();
			const auto* depthSnapshot = GetSubmitTemporalSnapshotForDispatch();
			args.depthConvention = depthSnapshot ? depthSnapshot->key.depthConvention : globals::features::reverseZ.GetConvention();
			args.depthGeneration = depthSnapshot ? depthSnapshot->key.depthGeneration : globals::features::reverseZ.GetGeneration();
			args.motionVectors = motionGuides[eye]->resource.get();
			args.colorOutput = GetSubmitNeuralFloatEvaluationOutput(eye, directCommit);
			args.colorWidth = rect.outputWidth;
			args.colorHeight = rect.outputHeight;
			args.guideWidth = rect.inputWidth;
			args.guideHeight = rect.inputHeight;
			args.outputWidth = rect.outputWidth;
			args.outputHeight = rect.outputHeight;
			args.viewportCrop = {
				.fullInput = { a_inputWidthPerEye, a_inputHeight },
				.input = {
					rect.inputOffsetX,
					rect.inputOffsetY,
					rect.inputOffsetX + rect.inputWidth,
					rect.inputOffsetY + rect.inputHeight,
				},
				.fullOutput = { a_outputWidthPerEye, a_outputHeight },
				.output = {
					rect.outputOffsetX,
					rect.outputOffsetY,
					rect.outputOffsetX + rect.outputWidth,
					rect.outputOffsetY + rect.outputHeight,
				},
			};
			SetNeuralExecutionContext(args, args.viewportCrop,
				{ target.baseOffsetX + rect.outputOffsetX, rect.outputOffsetY },
				{ eye * a_inputWidthPerEye + rect.inputOffsetX, rect.inputOffsetY });
			const auto featureUpscaling =
				NeuralRendering::ResolveFeatureUpscaling(
					args.guideWidth, args.guideHeight,
					args.outputWidth, args.outputHeight);
			if (!featureUpscaling)
				return false;
			args.featureUpscaling = *featureUpscaling;
			args.reset = ShouldResetHistoryThisFrame();
			args.tuning = BuildNeuralRenderingTuning(settings);
			args.tuning.depthInverted = args.depthConvention == Depth::Convention::Reversed;
			bool characterEvaluationRequired = true;
			if (!PrepareCharacterSelectionMask(
					settings, eye, a_neuralSourceFrame,
					characterEvaluationRequired, args)) {
				return false;
			}
			if (characterEvaluationRequired && !args.computeSubrect.IsValid()) {
				args.computeSubrect = NeuralRendering::BuildCenteredComputeSubrect(
					args.outputWidth, args.outputHeight,
					args.tuning.singleSubrectScale);
			}
			neuralResults[eye].requested = true;
			neuralResults[eye].prepared = true;
			neuralResults[eye].bypassed = !characterEvaluationRequired;
		}
		lateStage = LateStage::Evaluation;
		lateEye = 2u;
		finalizedInputs = FinalizedFinalLdrNeuralInputs::Create(*this, neuralResults, neuralArgs,
			settings.neuralRenderingBatchedStereo, a_role);
		if (!finalizedInputs)
			return false;
		const auto& finalizedArgs = finalizedInputs->Args();
		for (std::uint32_t eye = 0; eye < eyeCount; ++eye)
			rollbackSubrects[eye] = finalizedArgs[eye].computeSubrect;
		if (!finalizedInputs->WillEvaluate()) {
			const auto evaluation = finalizedInputs->Evaluate();
			a_result.preparedEyeMask = evaluation.preparedEyeMask;
			a_result.bypassedEyeMask = evaluation.bypassedEyeMask;
			a_result.bypassedNoCharacters = evaluation.pairBypassed;
			return false;
		}
		if (a_mainTransaction) {
			std::array<NeuralRendering::FramebufferTransaction::EyeRegion, 2> regions{};
			for (uint32_t eye = 0; eye < eyeCount; ++eye) {
				const auto& target = a_targets[eye];
				const auto& rect = foveatedRectCache.Rect(eye);
				regions[eye] = { target.resource, target.subresource, target.baseOffsetX,
					{ rect.outputOffsetX, rect.outputOffsetY, rect.outputWidth, rect.outputHeight },
					finalizedArgs[eye].computeSubrect };
			}
			if (a_role != NeuralStereoRouteRole::Main ||
				!a_mainTransaction->PrepareRegions(regions, finalizedInputs->ActiveEyeMask(),
					eyeCount, a_outputWidthPerEye, a_outputHeight)) {
				RequestHistoryReset();
				return false;
			}
		}
		lateStage = LateStage::InputConversion;
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			lateEye = eye;
			if (neuralResults[eye].bypassed)
				continue;
			const auto& target = a_targets[eye];
			const auto& rect = foveatedRectCache.Rect(eye);
			const auto& computeSubrect = finalizedArgs[eye].computeSubrect;
			if (!computeSubrect.Fits(rect.outputWidth, rect.outputHeight))
				return false;
			CS_GPU_DETAIL_PASS("NeuralRendering::InputPreparation", finalizedArgs[eye].executionContext.inputPreparation);
			const D3D11_BOX sourceBox{
				target.baseOffsetX + rect.outputOffsetX + computeSubrect.baseX,
				rect.outputOffsetY + computeSubrect.baseY,
				0u,
				target.baseOffsetX + rect.outputOffsetX + computeSubrect.baseX +
					computeSubrect.width,
				rect.outputOffsetY + computeSubrect.baseY + computeSubrect.height,
				1u
			};
			context->CopySubresourceRegion(
				neuralFinalLdrColorIn[eye]->resource.get(), 0,
				computeSubrect.baseX, computeSubrect.baseY, 0,
				target.resource, target.subresource, &sourceBox);
			if (!neuralFinalLdrColorIn[eye]->srv ||
				!submitNeuralFloatColorIn[eye] ||
				!submitNeuralFloatColorIn[eye]->uav ||
				!DispatchSubmitStageColorRegion(
					neuralFinalLdrColorIn[eye]->srv.get(),
					submitNeuralFloatColorIn[eye]->uav.get(),
					rect.outputWidth, rect.outputHeight,
					computeSubrect.baseX, computeSubrect.baseY,
					computeSubrect.width, computeSubrect.height,
					computeSubrect.width, computeSubrect.height,
					computeSubrect.baseX, computeSubrect.baseY,
					"DLSS NR Final LDR Float Input")) {
				return false;
			}
		}

		lateStage = LateStage::Evaluation;
		lateEye = 2u;
		const auto evaluation = finalizedInputs->Evaluate();
		a_result.preparedEyeMask = evaluation.preparedEyeMask;
		a_result.attemptedEyeMask = BuildNeuralCenterEyeMask(
			neuralResults, &NeuralCenterDispatchResult::attempted);
		a_result.appliedEyeMask = BuildNeuralCenterEyeMask(
			neuralResults, &NeuralCenterDispatchResult::applied);
		a_result.bypassedEyeMask = evaluation.bypassedEyeMask;
		a_result.bypassedNoCharacters = evaluation.pairBypassed;
		if (evaluation.pairBypassed)
			return false;
		if (!evaluation.pairApplied)
			return false;

		lateStage = LateStage::OutputCommit;
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			lateEye = eye;
			if (neuralResults[eye].bypassed)
				continue;
			if (!CommitSubmitNeuralFloatOutput(
					eye, directCommit, finalizedArgs[eye].computeSubrect)) {
				return false;
			}
		}
		lateStage = LateStage::Blend;
		std::array<ID3D11ShaderResourceView*, 2> baselineCenterSRVs{};
		std::array<NeuralRendering::CharacterPreparedSelection, 2> characterSelections{};
		if (isolateCharacterOutput) {
			for (uint32_t eye = 0; eye < eyeCount; ++eye) {
				lateEye = eye;
				if (neuralResults[eye].bypassed)
					continue;
				const auto& rect = foveatedRectCache.Rect(eye);
				const uint32_t featureSlot = eye +
				                             (a_role == NeuralStereoRouteRole::Submit ? 2u : 0u);
				characterSelections[eye] = GetPreparedCharacterSelection(
					settings, featureSlot, globals::state->frameCount,
					a_neuralSourceFrame, a_generation,
					rect.outputWidth, rect.outputHeight);
				if (!neuralFinalLdrColorIn[eye] ||
					!neuralFinalLdrColorIn[eye]->srv ||
					!characterSelections[eye].mask) {
					a_result.appliedEyeMask = 0;
					RequestHistoryReset();
					return false;
				}
				baselineCenterSRVs[eye] =
					neuralFinalLdrColorIn[eye]->srv.get();
			}
		}
		const bool sharedFullResolutionFovMask =
			NeuralRendering::UsesSharedFinalLdrFovMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR);
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			lateEye = eye;
			if (neuralResults[eye].bypassed) {
				a_result.committedEyeMask |= 1u << eye;
				continue;
			}
			const auto& rect = foveatedRectCache.Rect(eye);
			auto blendVisibleOutput =
				foveatedRectCache.Plan().eyes[eye].output;
			blendVisibleOutput = RestrictVisibleOutputToComputeSubrect(
				blendVisibleOutput, rect, finalizedArgs[eye].computeSubrect);
			if (!blendVisibleOutput.IsValid()) {
				restoreCommittedCenters();
				RequestHistoryReset();
				return false;
			}
			a_result.committedEyeMask |= 1u << eye;
			RecordNeuralPassTelemetry(
				a_role,
				eye,
				NeuralPhysicalPass::LateNeuralBlend,
				true,
				false,
				globals::state->frameCount);
			const auto capture = CaptureNeuralStage(a_role, eye, globals::state->frameCount,
				a_neuralSourceFrame, a_generation, "composite");
			const bool blended = [&]() {
				CS_GPU_DETAIL_PASS("NeuralRendering::CapturedComposite", capture);
				return DispatchFoveatedBlendPass(
					submitNeuralFloatColorOut[eye]->srv.get(),
					a_targets[eye].uav,
					a_outputWidthPerEye, a_outputHeight, rect,
					blendVisibleOutput,
					foveatedRectCache.CenterScale(),
					foveatedRectCache.HorizontalScale(),
					foveatedRectCache.Plan().eyes[eye].centerOffset,
					sharedFullResolutionFovMask ?
						foveatedRectCache.Feather() :
						ClampFoveatedBlendFeather(settings.neuralRenderingBlendFeather),
					a_targets[eye].baseOffsetX,
					baselineCenterSRVs[eye],
					characterSelections[eye].mask.Get(),
					finalLdrColorMode,
					sharedFullResolutionFovMask && !FoveatedCommon::IsActiveCoverage(foveatedRectCache.CenterScale()),
					characterSelections[eye].mask ? &characterSelections[eye].maskSupport : nullptr, characterSelections[eye].providerBlending);
			}();
			if (!blended) {
				restoreCommittedCenters();
				RequestHistoryReset();
				return false;
			}
			RecordNeuralStageWork(capture, static_cast<uint64_t>(blendVisibleOutput.Width()) * blendVisibleOutput.Height());
			RecordNeuralPassTelemetry(
				a_role,
				eye,
				NeuralPhysicalPass::LateNeuralBlend,
				false,
				true,
				globals::state->frameCount);
		}
		lateSucceeded = (a_result.committedEyeMask | a_result.bypassedEyeMask) == NeuralRendering::RequiredEyeMask(globals::game::isVR);
		if (lateSucceeded && a_mainTransaction) {
			// Publish before the enclosing guard restores potentially conflicting compute views.
			context->CSSetShaderResources(0, 1, &nullSRV);
			context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
			lateSucceeded = a_mainTransaction->Commit(true);
		}
		return lateSucceeded;
	} catch (const std::exception& e) {
		restoreCommittedCenters();
		static bool loggedLateNeuralException = false;
		LogWarnOnceFmt(
			loggedLateNeuralException,
			"[DLSSNR] Final-LDR stereo transaction threw; preserving normal DLSS: {}",
			e.what());
		RequestHistoryReset();
		return false;
	} catch (...) {
		restoreCommittedCenters();
		static bool loggedLateNeuralException = false;
		LogWarnOnceFmt(
			loggedLateNeuralException,
			"[DLSSNR] Final-LDR stereo transaction threw; preserving normal DLSS");
		RequestHistoryReset();
		return false;
	}
}

bool Upscaling::PrepareFullResolutionNeuralInputs(uint32_t inputWidthPerEye, uint32_t inputHeight,
	uint32_t outputWidthPerEye, uint32_t outputHeight, NeuralStereoRouteRole role, uint32_t sourceWorldFrame, uint64_t generation)
{
	auto& emptyGuides = neuralGuideEmptyPreparations[role == NeuralStereoRouteRole::Submit ? 1u : 0u];
	emptyGuides = {};
	auto* renderer = globals::game::renderer;
	auto* context = globals::d3d::context;
	if (!IsNeuralRenderingRequested() || !renderer || !context || !foveatedCenterBlendCB)
		return false;
	auto* depth = REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture);
	auto* motion = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture);
	D3D11_TEXTURE2D_DESC depthDesc{}, motionDesc{};
	const uint32_t eyeCount = globals::game::isVR ? 2u : 1u;
	if (!depth || !motion || !TryGetTexture2DDesc(depth, depthDesc) || !TryGetTexture2DDesc(motion, motionDesc) ||
		!inputWidthPerEye || !inputHeight || inputWidthPerEye > depthDesc.Width / eyeCount ||
		inputHeight > depthDesc.Height || inputWidthPerEye > motionDesc.Width / eyeCount ||
		inputHeight > motionDesc.Height || motionDesc.SampleDesc.Count != 1 || motionDesc.ArraySize != 1)
		return false;
	const auto profile = GetFoveatedMaskProfileParams(settings, false);
	const bool useSharedFovMask = NeuralRendering::UsesSharedFinalLdrFovMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR);
	const auto sharedMaskProfile = useSharedFovMask ?
	                                   GetActiveUpscalingFoveatedProfile() :
	                                   ActiveUpscalingFoveatedProfile{};
	if (!BuildFoveatedDispatchRects(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight,
			globals::game::isVR, profile.centerScale, settings.neuralRenderingBlendFeather,
			profile.centerHorizontalScale, GetRuntimeUpscaleMethod(), false,
			useSharedFovMask ? &sharedMaskProfile : nullptr))
		return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::optional<NeuralRendering::ComputeStateGuard<1>> referenceStateGuard;
	if (CSX::Diagnostics::PerformanceCosts::ReferenceEnabled(CSX::Diagnostics::PerformanceCosts::Point::NeuralPreparation))
		referenceStateGuard.emplace(context);
#endif
	uint32_t emptyEyeMask = 0;
	for (uint32_t eye = 0; eye < eyeCount; ++eye) {
		const auto& rect = foveatedRectCache.Rect(eye);
		const char* depthName = eye == 0 ? "NeuralRendering::FullResolutionDepth_Left" : "NeuralRendering::FullResolutionDepth_Right";
		const char* motionName = eye == 0 ? "NeuralRendering::FullResolutionMotionVectors_Left" : "NeuralRendering::FullResolutionMotionVectors_Right";
		if (!EnsureFoveatedTexture(neuralFullResolutionDepth[eye], depth, rect.inputWidth, rect.inputHeight,
				false, true, true, false, depthName, DXGI_FORMAT_R32_FLOAT) ||
			!EnsureFoveatedTexture(neuralFullResolutionMotionVectors[eye], motion, rect.inputWidth, rect.inputHeight,
				false, true, false, false, motionName))
			return false;
		if (UsesCharacterVisualIsolation(settings)) {
			NeuralRendering::RendererApplyArgs planArgs{};
			planArgs.frameId = globals::state->frameCount;
			planArgs.sourceWorldFrame = sourceWorldFrame;
			planArgs.generation = generation;
			planArgs.outputWidth = rect.outputWidth;
			planArgs.outputHeight = rect.outputHeight;
			planArgs.viewportCrop = {
				.fullInput = { inputWidthPerEye, inputHeight },
				.input = { rect.inputOffsetX, rect.inputOffsetY, rect.inputOffsetX + rect.inputWidth, rect.inputOffsetY + rect.inputHeight },
				.fullOutput = { outputWidthPerEye, outputHeight },
				.output = { rect.outputOffsetX, rect.outputOffsetY, rect.outputOffsetX + rect.outputWidth, rect.outputOffsetY + rect.outputHeight },
			};
			if (NeuralRendering::CharacterRendering::Instance().IsCurrentSelectionEmpty(
					BuildCharacterMaskPrepareArgs(settings, eye, sourceWorldFrame, planArgs)))
				emptyEyeMask |= 1u << eye;
		}
	}
	const auto copyGuides = [&]() {
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::optional<NeuralRendering::ComputeStateGuard<1>> stateGuard;
		if (!referenceStateGuard)
			stateGuard.emplace(context);
#else
		NeuralRendering::ComputeStateGuard<1> stateGuard(context);
#endif
		const auto capture = CaptureNeuralStage(role, 2u, globals::state->frameCount,
			sourceWorldFrame, generation, "full_resolution_guide_preparation");
		CS_GPU_PASS_CAPTURE("NeuralRendering::PrepareFullResolutionGuides", capture);
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			if (emptyEyeMask & (1u << eye))
				continue;
			const auto& rect = foveatedRectCache.Rect(eye);
			const D3D11_BOX sourceBox{ eye * inputWidthPerEye + rect.inputOffsetX, rect.inputOffsetY, 0,
				eye * inputWidthPerEye + rect.inputOffsetX + rect.inputWidth, rect.inputOffsetY + rect.inputHeight, 1 };
			if (!CopyRawDepthRegion(depth, *neuralFullResolutionDepth[eye], sourceBox))
				return false;
			context->CopySubresourceRegion(neuralFullResolutionMotionVectors[eye]->resource.get(), 0, 0, 0, 0,
				motion, 0, &sourceBox);
		}
		return true;
	};
	if (emptyEyeMask != (1u << eyeCount) - 1u && !copyGuides())
		return false;
	emptyGuides = { globals::state->frameCount, sourceWorldFrame, generation, emptyEyeMask };
	return true;
}

void Upscaling::PrepareMainFullResolutionNeuralFrame() noexcept
{
	if (!globals::state || !IsNeuralRenderingRequested() ||
		!NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR) ||
		IsPresentationUpscalingActive())
		return;
	if (mainFullResolutionNeuralPreparationFrame == globals::state->frameCount)
		return;
	mainFullResolutionNeuralPreparationFrame = globals::state->frameCount;
	mainFinalLdrNeuralState = {};
	NeuralStereoRouteSnapshot route{};
	route.valid = true;
	route.role = NeuralStereoRouteRole::Main;
	route.frame = globals::state->frameCount;
	route.generation = std::max<uint64_t>(GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR ?
											  vrFSRRuntimeResourceGeneration :
											  vrDLSSRuntimeResourceGeneration,
		1u);
	route.insertionPoint = static_cast<uint32_t>(NeuralRendering::InsertionPoint::FinalLdrPreUi);
	route.requested = true;
	const auto publishPreparationFallback = [&](NeuralStereoFallbackReason reason) noexcept {
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = reason;
		PublishNeuralStereoRouteSnapshot(route);
	};
	try {
		route.arrangement = static_cast<uint32_t>(GetNeuralRenderingArrangement());
		const bool menuBlocked = IsNeuralRenderingHardMenuBlocked(*this, globals::state);
		const auto admission = BuildNeuralTemporalAdmission(NeuralStereoRouteRole::Main, menuBlocked, !menuBlocked);
		ObserveNeuralTemporalAdmission(NeuralStereoRouteRole::Main, admission);
		BeginNeuralCaptureFrame(NeuralStereoRouteRole::Main, globals::state->frameCount);
		route.hardMenuBlocked = menuBlocked;
		route.menuContinuityAllowed = !menuBlocked;
		route.temporalAdmission = admission;
		route.frameGenerationActive = IsNeuralRenderingFrameGenerationBlocked();
		route.frameGenerationGatePassed = !route.frameGenerationActive;
		if (!admission.admitted || admission.sourceWorldFrame != globals::state->frameCount) {
			publishPreparationFallback(!admission.admitted ? GetNeuralTemporalFallbackReason(admission) :
															 NeuralStereoFallbackReason::TemporalSourceStale);
			return;
		}
		if (IsNeuralRenderingInsertionTransitionBlocked()) {
			publishPreparationFallback(NeuralStereoFallbackReason::RouteIneligible);
			return;
		}
		if (route.frameGenerationActive) {
			publishPreparationFallback(NeuralStereoFallbackReason::FrameGeneration);
			return;
		}
		uint32_t inputWidth = 0, inputHeight = 0, outputWidth = 0, outputHeight = 0;
		if (!GetRuntimeFoveatedRegionDimensions(inputWidth, inputHeight, outputWidth, outputHeight) ||
			!PrepareFullResolutionNeuralInputs(inputWidth, inputHeight, outputWidth, outputHeight,
				NeuralStereoRouteRole::Main, admission.sourceWorldFrame, route.generation)) {
			publishPreparationFallback(NeuralStereoFallbackReason::StereoPreflightFailed);
			return;
		}
		route.eligible = route.sourceBatchEligible = route.sourceSignatureProven = true;
		mainFinalLdrNeuralState = { true, globals::state->frameCount, NeuralRendering::GetTemporalSourceFrame(admission),
			route.generation, BuildNeuralRenderingSettingsKey(settings), inputWidth, inputHeight, outputWidth, outputHeight, route };
	} catch (const std::exception& error) {
		static bool loggedPreparationFailure = false;
		LogWarnOnce(loggedPreparationFailure, "[NeuralRendering] Full-resolution guide preparation failed", error);
		RequestHistoryReset();
		publishPreparationFallback(NeuralStereoFallbackReason::StereoPreflightFailed);
		return;
	} catch (...) {
		RequestHistoryReset();
		publishPreparationFallback(NeuralStereoFallbackReason::StereoPreflightFailed);
		return;
	}
}

void Upscaling::ApplyMainFinalLdrNeuralStereo() noexcept
{
	if (!globals::state || !IsNeuralRenderingRequested() || !mainFinalLdrNeuralState.ready)
		return;

	const MainFinalLdrNeuralState pending = mainFinalLdrNeuralState;
	mainFinalLdrNeuralState = {};
	mainFinalLdrPresentationState = {};
	if (pending.frame != globals::state->frameCount ||
		pending.settingsKey != BuildNeuralRenderingSettingsKey(settings)) {
		return;
	}

	auto route = pending.route;
	const bool hardMenuBlocked =
		IsNeuralRenderingHardMenuBlocked(*this, globals::state);
	const auto temporalAdmission = BuildNeuralTemporalAdmission(
		NeuralStereoRouteRole::Main,
		hardMenuBlocked,
		!hardMenuBlocked);
	const uint32_t neuralSourceFrame =
		NeuralRendering::GetTemporalSourceFrame(temporalAdmission);
	ObserveNeuralTemporalAdmission(
		NeuralStereoRouteRole::Main, temporalAdmission);
	route.hardMenuBlocked = hardMenuBlocked;
	route.lateMenuCompositeReady = false;
	route.csOverlayOpen = IsCommunityShadersMenuOpen();
	route.menuContinuityAllowed = !hardMenuBlocked;
	route.temporalAdmission = temporalAdmission;
	if (pending.sourceWorldFrame != neuralSourceFrame) {
		RequestHistoryReset();
		route.pairComplete = false;
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = !temporalAdmission.admitted ?
		                           GetNeuralTemporalFallbackReason(temporalAdmission) :
		                           NeuralStereoFallbackReason::TemporalSourceStale;
		PublishNeuralStereoRouteSnapshot(route);
		return;
	}
	const bool routeStillEligible =
		IsNeuralRenderingRequested() &&
		(NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR) ||
			(GetRuntimeUpscaleMethod() == UpscaleMethod::kDLSS && IsFoveatedVendorDispatchEnabled(UpscaleMethod::kDLSS))) &&
		!settings.foveatedPeripheryMaskVisualization &&
		!IsPresentationUpscalingActive() && temporalAdmission.admitted &&
		!IsNeuralRenderingFrameGenerationBlocked() &&
		GetLatchedNeuralRenderingInsertionPoint() ==
			NeuralRendering::InsertionPoint::FinalLdrPreUi &&
		!IsNeuralRenderingInsertionTransitionBlocked();
	if (!routeStillEligible) {
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = !temporalAdmission.admitted ?
		                           GetNeuralTemporalFallbackReason(temporalAdmission) :
		                           NeuralStereoFallbackReason::RouteIneligible;
		PublishNeuralStereoRouteSnapshot(route);
		return;
	}

	auto* renderer = globals::game::renderer;
	if (!renderer) {
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = NeuralStereoFallbackReason::StereoPreflightFailed;
		PublishNeuralStereoRouteSnapshot(route);
		return;
	}
	auto& finalTarget = renderer->GetRuntimeData().renderTargets
	                        [globals::game::isVR ? RE::RENDER_TARGETS::kVR_FRAMEBUFFER : RE::RENDER_TARGETS::kFRAMEBUFFER];
	winrt::com_ptr<ID3D11Texture2D> finalTextureOwner;
	ID3D11Texture2D* finalTexture = REX::W32::AsReal(finalTarget.texture);
	if (!finalTexture && finalTarget.RTV) {
		winrt::com_ptr<ID3D11Resource> resource;
		REX::W32::AsReal(finalTarget.RTV)->GetResource(resource.put());
		if (resource && SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(finalTextureOwner.put()))))
			finalTexture = finalTextureOwner.get();
	}
	D3D11_TEXTURE2D_DESC targetDesc{};
	const auto outputLayout = ResolveVRSideBySideStereoLayout(
		pending.outputWidthPerEye, pending.outputHeight);
	const bool targetDescribed = finalTexture && TryGetTexture2DDesc(finalTexture, targetDesc);
	const bool targetReady =
		targetDescribed && outputLayout.IsValid() &&
		targetDesc.Width == pending.outputWidthPerEye * (globals::game::isVR ? 2u : 1u) &&
		targetDesc.Height == outputLayout.height &&
		targetDesc.ArraySize == 1u && targetDesc.MipLevels == 1u &&
		targetDesc.SampleDesc.Count == 1u;
	if (!targetReady) {
		static std::atomic_bool reported{ false };
		if (!reported.exchange(true, std::memory_order_relaxed)) {
			try {
				logger::warn("[DLSSNR] Final-LDR failed role=main stage=framebuffer_target frame={} expected={}x{} actual={}x{} format={} texture={} uav={} arrays={} mips={} samples={}; preserving normal DLSS",
					pending.frame, outputLayout.width, outputLayout.height, targetDesc.Width, targetDesc.Height,
					static_cast<uint32_t>(targetDesc.Format), finalTexture != nullptr, finalTarget.UAV != nullptr,
					targetDesc.ArraySize, targetDesc.MipLevels, targetDesc.SampleDesc.Count);
			} catch (...) {}
		}
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = NeuralStereoFallbackReason::StereoPreflightFailed;
		PublishNeuralStereoRouteSnapshot(route);
		return;
	}
	const auto finalColorBuffersHDR = GetDLSSColorResourceHDR(finalTexture);
	route.colorBuffersHDRKnown = finalColorBuffersHDR.has_value();
	route.colorBuffersHDR = finalColorBuffersHDR.value_or(false);

	bool scratchReady = false;
	try {
		scratchReady = EnsureFoveatedTexture(neuralFinalLdrFramebuffer, finalTexture,
			targetDesc.Width, targetDesc.Height, false, true, true, false,
			"NeuralRendering::FinalLdrFramebuffer");
	} catch (...) {
		RequestHistoryReset();
	}
	if (!scratchReady) {
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = NeuralStereoFallbackReason::StereoPreflightFailed;
		PublishNeuralStereoRouteSnapshot(route);
		return;
	}
	NeuralRendering::FramebufferTransaction transaction(globals::d3d::context,
		finalTexture, neuralFinalLdrFramebuffer->resource.get(),
		NeuralRendering::FramebufferTransaction::Preparation::DeferredRegions);
	if (!transaction.IsValid()) {
		route.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		route.fallbackReason = NeuralStereoFallbackReason::StereoPreflightFailed;
		PublishNeuralStereoRouteSnapshot(route);
		return;
	}

	std::array<FinalLdrNeuralEyeTarget, 2> targets{
		FinalLdrNeuralEyeTarget{
			.resource = neuralFinalLdrFramebuffer->resource.get(),
			.uav = neuralFinalLdrFramebuffer->uav.get(),
			.subresource = 0,
			.baseOffsetX = 0,
		},
		FinalLdrNeuralEyeTarget{
			.resource = neuralFinalLdrFramebuffer->resource.get(),
			.uav = neuralFinalLdrFramebuffer->uav.get(),
			.subresource = 0,
			.baseOffsetX = pending.outputWidthPerEye,
		},
	};
	FinalLdrNeuralResult result{};
	const bool applied = ApplyFinalLdrNeuralStereo(
		NeuralStereoRouteRole::Main, targets,
		pending.inputWidthPerEye, pending.inputHeight,
		pending.outputWidthPerEye, pending.outputHeight,
		pending.generation, neuralSourceFrame, result, &transaction);
	route.preparedEyeMask = result.preparedEyeMask;
	route.attemptedEyeMask = result.attemptedEyeMask;
	route.appliedEyeMask = result.appliedEyeMask;
	route.bypassedEyeMask = result.bypassedEyeMask;
	route.committedEyeMask = result.appliedEyeMask & result.committedEyeMask;
	route.pairComplete = true;
	route.disposition = applied ?
	                        NeuralStereoPairDisposition::NeuralPair :
	                        NeuralStereoPairDisposition::NormalDLSSPair;
	route.fallbackReason = applied ?
	                           NeuralStereoFallbackReason::None :
	                           (result.bypassedNoCharacters ?
									   NeuralStereoFallbackReason::None :
									   (result.preparedEyeMask == 0 ?
											   NeuralStereoFallbackReason::StereoPreflightFailed :
											   NeuralStereoFallbackReason::NeuralEvaluationFailed));

	if (applied) {
		mainFinalLdrPresentationState = {
			.hmdMaskRepairReady = globals::game::isVR,
			.frame = pending.frame,
			.targetIdentity = GetCOMIdentityAddress(finalTexture),
			.inputWidthPerEye = pending.inputWidthPerEye,
			.inputHeight = pending.inputHeight,
			.outputWidthPerEye = pending.outputWidthPerEye,
			.outputHeight = pending.outputHeight,
		};
	}

	PublishNeuralStereoRouteSnapshot(route);
	static bool loggedFinalLdrMainSuccess = false;
	if (applied && !loggedFinalLdrMainSuccess) {
		try {
			logger::info(
				"[DLSSNR][Stereo] Main final-LDR pre-UI transaction committed for both eyes");
		} catch (...) {
			// Logging must not unwind through the render hook.
		}
		loggedFinalLdrMainSuccess = true;
	}
}

void Upscaling::FinalizeMainFinalLdrNeuralPresentation() noexcept
{
	if (!mainFinalLdrPresentationState.hmdMaskRepairReady ||
		vrMenuDrawInterfaceDepth != 0 || !globals::state) {
		return;
	}

	const MainFinalLdrPresentationState pending =
		mainFinalLdrPresentationState;
	mainFinalLdrPresentationState = {};
	if (pending.frame != globals::state->frameCount)
		return;

	try {
		auto* renderer = globals::game::renderer;
		if (!renderer)
			return;

		auto& finalTarget = renderer->GetRuntimeData().renderTargets
		                        [RE::RENDER_TARGETS::kVR_FRAMEBUFFER];
		D3D11_TEXTURE2D_DESC targetDesc{};
		const auto outputLayout = ResolveVRSideBySideStereoLayout(
			pending.outputWidthPerEye, pending.outputHeight);
		if (!REX::W32::AsReal(finalTarget.texture) || !neuralFinalLdrFramebuffer ||
			!outputLayout.IsValid() ||
			GetCOMIdentityAddress(REX::W32::AsReal(finalTarget.texture)) != pending.targetIdentity ||
			!TryGetTexture2DDesc(REX::W32::AsReal(finalTarget.texture), targetDesc) ||
			targetDesc.Width != outputLayout.width ||
			targetDesc.Height != outputLayout.height ||
			targetDesc.ArraySize != 1 || targetDesc.MipLevels != 1 ||
			targetDesc.SampleDesc.Count != 1) {
			return;
		}

		auto& depth = renderer->GetDepthStencilData().depthStencils
		                  [RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		D3D11_TEXTURE2D_DESC depthDesc{};
		winrt::com_ptr<ID3D11Resource> depthSrvResource;
		if (REX::W32::AsReal(depth.depthSRV))
			REX::W32::AsReal(depth.depthSRV)->GetResource(depthSrvResource.put());
		if (!REX::W32::AsReal(depth.texture) || !REX::W32::AsReal(depth.depthSRV) || !depthSrvResource ||
			GetCOMIdentityAddress(depthSrvResource.get()) !=
				GetCOMIdentityAddress(REX::W32::AsReal(depth.texture)) ||
			!mainFinalLdrDepthProof.SupportsOutputLayout(
				pending.inputWidthPerEye, pending.inputHeight,
				pending.outputWidthPerEye, pending.outputHeight,
				pending.frame, GetCOMIdentityAddress(REX::W32::AsReal(depth.texture)), globals::features::reverseZ.GetConvention(), globals::features::reverseZ.GetGeneration()) ||
			!TryGetTexture2DDesc(REX::W32::AsReal(depth.texture), depthDesc) ||
			depthDesc.Width != outputLayout.width ||
			depthDesc.Height != outputLayout.height ||
			depthDesc.ArraySize != 1 || depthDesc.MipLevels != 1 ||
			depthDesc.SampleDesc.Count != 1) {
			return;
		}

		auto* context = globals::d3d::context;
		if (!context)
			return;
		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT>
			previousRTVs{};
		ID3D11DepthStencilView* previousDSV = nullptr;
		ID3D11ComputeShader* previousCS = nullptr;
		std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES>
			previousClassInstances{};
		UINT previousClassInstanceCount = static_cast<UINT>(
			previousClassInstances.size());
		ID3D11ShaderResourceView* previousSRV = nullptr;
		ID3D11UnorderedAccessView* previousUAV = nullptr;
		ID3D11Buffer* previousCB = nullptr;
		context->OMGetRenderTargets(
			static_cast<UINT>(previousRTVs.size()), previousRTVs.data(),
			&previousDSV);
		context->CSGetShader(
			&previousCS, previousClassInstances.data(),
			&previousClassInstanceCount);
		context->CSGetShaderResources(0, 1, &previousSRV);
		context->CSGetUnorderedAccessViews(0, 1, &previousUAV);
		context->CSGetConstantBuffers(0, 1, &previousCB);
		auto restoreComputeState = ScopeExit([&]() {
			ID3D11ShaderResourceView* nullSRV = nullptr;
			ID3D11UnorderedAccessView* nullUAV = nullptr;
			ID3D11Buffer* nullCB = nullptr;
			context->CSSetShaderResources(0, 1, &nullSRV);
			context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
			context->CSSetConstantBuffers(0, 1, &nullCB);
			context->CSSetShader(
				previousCS, previousClassInstances.data(),
				previousClassInstanceCount);
			context->CSSetShaderResources(0, 1, &previousSRV);
			context->CSSetUnorderedAccessViews(0, 1, &previousUAV, nullptr);
			context->CSSetConstantBuffers(0, 1, &previousCB);
			context->OMSetRenderTargets(
				static_cast<UINT>(previousRTVs.size()), previousRTVs.data(),
				previousDSV);
			for (auto* view : previousRTVs) {
				if (view)
					view->Release();
			}
			if (previousDSV)
				previousDSV->Release();
			if (previousCS)
				previousCS->Release();
			for (UINT index = 0; index < previousClassInstanceCount; ++index) {
				if (previousClassInstances[index])
					previousClassInstances[index]->Release();
			}
			if (previousSRV)
				previousSRV->Release();
			if (previousUAV)
				previousUAV->Release();
			if (previousCB)
				previousCB->Release();
		});
		context->OMSetRenderTargets(0, nullptr, nullptr);
		NeuralRendering::FramebufferTransaction transaction(context, REX::W32::AsReal(finalTarget.texture),
			neuralFinalLdrFramebuffer->resource.get());
		if (!transaction.IsValid())
			return;

		bool hmdMaskPairCleared = true;
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const bool eyeCleared = ClearHMDMaskForEye(
				HMDMaskClearPhase::PerEyeOutput, eye, neuralFinalLdrFramebuffer->uav.get(),
				REX::W32::AsReal(depth.depthSRV), pending.outputWidthPerEye,
				pending.outputHeight, pending.outputWidthPerEye,
				pending.outputHeight, outputLayout.eyes[eye].minX,
				outputLayout.eyes[eye].minX, 0u, 0u, true);
			hmdMaskPairCleared = hmdMaskPairCleared && eyeCleared;
		}
		ID3D11UnorderedAccessView* unboundOutput = nullptr;
		context->CSSetUnorderedAccessViews(0, 1, &unboundOutput, nullptr);
		(void)transaction.Commit(hmdMaskPairCleared);
		if (!hmdMaskPairCleared) {
			static bool loggedFinalLdrMaskFailure = false;
			LogWarnOnceFmt(
				loggedFinalLdrMaskFailure,
				"[DLSSNR] Final-LDR post-UI HMD mask repair did not complete for both eyes");
			RequestHistoryReset();
		}
	} catch (const std::exception& e) {
		static bool loggedFinalLdrPresentationFailure = false;
		LogWarnOnceFmt(
			loggedFinalLdrPresentationFailure,
			"[DLSSNR] Final-LDR post-UI HMD mask repair threw; skipping the repair: {}",
			e.what());
	} catch (...) {
		static bool loggedFinalLdrPresentationFailure = false;
		LogWarnOnceFmt(
			loggedFinalLdrPresentationFailure,
			"[DLSSNR] Final-LDR post-UI HMD mask repair threw; skipping the repair");
	}
}
