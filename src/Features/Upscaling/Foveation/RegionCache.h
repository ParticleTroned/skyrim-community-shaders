#pragma once

#include "../FoveatedRegionPlan.h"
#include "../TextureExtent.h"
#include "Regions.h"
#include <array>
#include <cmath>
#include <cstdint>

/// Render-thread geometry keyed by the resolved mask and target dimensions.
class FoveatedRegionCache
{
public:
	/// Reuse the last plan while the dispatch inputs match.
	bool Resolve(uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye,
		uint32_t outputHeight, bool isVR, float centerScale, float centerFeather,
		float centerHorizontalScale, float taaOuterScale, const std::array<float2, 2>& centerOffsets)
	{
		const auto sameOffset = [&](uint32_t eye) {
			return CenterOffset(eye).x == centerOffsets[eye].x && CenterOffset(eye).y == centerOffsets[eye].y;
		};
		if (MatchesExtent(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight) &&
			IsStereo() == isVR && CenterScale() == centerScale && Feather() == centerFeather &&
			HorizontalScale() == centerHorizontalScale && OuterScale() == taaOuterScale &&
			sameOffset(0) && (!isVR || sameOffset(1)))
			return true;

		if (!UpscalingTextures::ValidExtent(inputWidthPerEye, inputHeight) ||
			!UpscalingTextures::ValidExtent(outputWidthPerEye, outputHeight) ||
			!std::isfinite(centerScale) || !std::isfinite(centerHorizontalScale) ||
			!(centerFeather >= 0.0f && centerFeather <= FoveatedCommon::kMaximumFeather) || !std::isfinite(taaOuterScale) ||
			!FoveatedRegionPlan::IsValidMaskOffset(centerOffsets[0]) || (isVR && !FoveatedRegionPlan::IsValidMaskOffset(centerOffsets[1]))) {
			Reset();
			return false;
		}

		plan_ = FoveatedRegionPlan::Build(
			inputWidthPerEye,
			inputHeight,
			outputWidthPerEye,
			outputHeight,
			isVR,
			centerScale,
			centerFeather,
			centerHorizontalScale,
			centerOffsets,
			0u,
			taaOuterScale);

		if (!plan_.IsValid()) {
			Reset();
			return false;
		}

		auto copyEyeRect = [&](uint32_t eyeIndex) {
			const auto& eye = plan_.eyes[eyeIndex];

			auto& rect = rects_[eyeIndex];
			rect.outputOffsetX = eye.output.minX;
			rect.outputOffsetY = eye.output.minY;
			rect.outputWidth = eye.output.Width();
			rect.outputHeight = eye.output.Height();
			rect.inputOffsetX = eye.input.minX;
			rect.inputOffsetY = eye.input.minY;
			rect.inputWidth = eye.input.Width();
			rect.inputHeight = eye.input.Height();
		};

		copyEyeRect(0);
		if (isVR)
			copyEyeRect(1);
		else
			rects_[1] = {};

		return true;
	}

	void Reset() noexcept { *this = {}; }
	[[nodiscard]] bool MatchesExtent(uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight) const noexcept
	{
		return plan_.inputWidthPerEye != 0 && plan_.inputWidthPerEye == inputWidth && plan_.inputHeight == inputHeight &&
		       plan_.outputWidthPerEye == outputWidth && plan_.outputHeight == outputHeight;
	}
	[[nodiscard]] const UpscalingContracts::FoveatedDispatchRect& Rect(uint32_t eye) const noexcept { return rects_[eye]; }
	[[nodiscard]] const float2& CenterOffset(uint32_t eye) const noexcept { return plan_.eyes[eye].centerOffset; }
	[[nodiscard]] float CenterScale() const noexcept { return plan_.centerScale; }
	[[nodiscard]] float Feather() const noexcept { return plan_.centerFeather; }
	[[nodiscard]] float HorizontalScale() const noexcept { return plan_.centerHorizontalScale; }
	[[nodiscard]] bool IsStereo() const noexcept { return plan_.isVR; }
	[[nodiscard]] float OuterScale() const noexcept { return plan_.peripheryTAAOuterScale; }
	[[nodiscard]] const FoveatedRegionPlan& Plan() const noexcept { return plan_; }

private:
	std::array<UpscalingContracts::FoveatedDispatchRect, 2> rects_{};
	FoveatedRegionPlan plan_{};
};
