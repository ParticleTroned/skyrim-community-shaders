#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include <algorithm>
#include <cstdint>
#include <limits>

namespace UpscalingDetail
{
	NeuralRendering::Tuning BuildNeuralRenderingTuning(const Upscaling::Settings& settings) noexcept;

	NeuralRendering::CharacterSettings BuildConfiguredCharacterSettings(const Upscaling::Settings& a_settings) noexcept;

	NeuralRendering::CharacterSettings BuildCharacterSettings(
		const Upscaling::Settings& a_settings,
		std::uint32_t a_sourceFrame = std::numeric_limits<std::uint32_t>::max()) noexcept;

	bool UsesCharacterVisualIsolation(
		const Upscaling::Settings& a_settings, std::uint32_t a_sourceWorldFrame = std::numeric_limits<std::uint32_t>::max()) noexcept;

	template <class CenterRect>
	FoveatedRegionPlan::Rect RestrictVisibleOutputToComputeSubrect(
		const FoveatedRegionPlan::Rect& a_visibleOutput,
		const CenterRect& a_centerRect,
		const NeuralRendering::ComputeSubrect& a_computeSubrect) noexcept
	{
		if (!a_visibleOutput.IsValid() ||
			!a_computeSubrect.Fits(
				a_centerRect.outputWidth, a_centerRect.outputHeight)) {
			return {};
		}
		const FoveatedRegionPlan::Rect computeOutput{
			a_centerRect.outputOffsetX + a_computeSubrect.baseX,
			a_centerRect.outputOffsetY + a_computeSubrect.baseY,
			a_centerRect.outputOffsetX + a_computeSubrect.baseX +
				a_computeSubrect.width,
			a_centerRect.outputOffsetY + a_computeSubrect.baseY +
				a_computeSubrect.height,
		};
		return {
			.minX = std::max(a_visibleOutput.minX, computeOutput.minX),
			.minY = std::max(a_visibleOutput.minY, computeOutput.minY),
			.maxX = std::min(a_visibleOutput.maxX, computeOutput.maxX),
			.maxY = std::min(a_visibleOutput.maxY, computeOutput.maxY),
		};
	}

	bool BindPreparedActorBlending(NeuralRendering::RendererApplyArgs& args);

	bool PrepareCharacterSelectionMask(
		const Upscaling::Settings& a_settings,
		std::uint32_t a_eyeIndex,
		std::uint32_t a_sourceWorldFrame,
		bool& a_requiresEvaluation,
		NeuralRendering::RendererApplyArgs& a_args) noexcept;

	bool CopyNeuralOutputSubrect(
		ID3D11DeviceContext* a_context, ID3D11Resource* a_destination,
		ID3D11Resource* a_source, std::uint32_t a_width, std::uint32_t a_height,
		const NeuralRendering::ComputeSubrect& a_subrect) noexcept;

	uint64_t BuildNeuralRenderingSettingsKey(const Upscaling::Settings& a_settings, bool includeCropMode = true);
	struct NeuralStereoEvaluationSummary
	{
		uint32_t preparedEyeMask = 0;
		uint32_t successfulEyeMask = 0;
		uint32_t bypassedEyeMask = 0;
		bool pairApplied = false;
		bool pairBypassed = false;
	};

	uint32_t BuildNeuralCenterEyeMask(
		const std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		bool Upscaling::NeuralCenterDispatchResult::* a_member) noexcept;

	void ResolveAbortedCharacterFeature18Preparations(
		const std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		const std::array<NeuralRendering::RendererApplyArgs, 2>& a_args) noexcept;

	NeuralStereoEvaluationSummary EvaluatePreparedNeuralStereo(
		Upscaling& a_upscaling,
		std::array<Upscaling::NeuralCenterDispatchResult, 2>& a_results,
		std::array<NeuralRendering::RendererApplyArgs, 2>& a_batchArgs,
		bool a_batchedStereo,
		Upscaling::NeuralStereoRouteRole a_routeRole);

}
