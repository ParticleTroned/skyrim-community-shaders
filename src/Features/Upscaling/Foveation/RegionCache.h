#pragma once

#include "../FoveatedRegionPlan.h"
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
		const bool cacheDirty =
			inputWidthPerEye_ != inputWidthPerEye ||
			inputHeight_ != inputHeight ||
			outputWidthPerEye_ != outputWidthPerEye ||
			outputHeight_ != outputHeight ||
			isVR_ != isVR ||
			std::abs(centerScale_ - centerScale) > 1e-6f ||
			centerFeather_ != centerFeather ||
			std::abs(centerHorizontalScale_ - centerHorizontalScale) > 1e-6f ||
			std::abs(peripheryTAAOuterScale_ - taaOuterScale) > 1e-6f ||
			std::abs(centerOffsets_[0].x - centerOffsets[0].x) > 1e-6f ||
			std::abs(centerOffsets_[0].y - centerOffsets[0].y) > 1e-6f ||
			(isVR && (std::abs(centerOffsets_[1].x - centerOffsets[1].x) > 1e-6f ||
						 std::abs(centerOffsets_[1].y - centerOffsets[1].y) > 1e-6f));

		if (!cacheDirty)
			return true;

		inputWidthPerEye_ = inputWidthPerEye;
		inputHeight_ = inputHeight;
		outputWidthPerEye_ = outputWidthPerEye;
		outputHeight_ = outputHeight;
		isVR_ = isVR;
		centerScale_ = centerScale;
		centerFeather_ = centerFeather;
		centerHorizontalScale_ = centerHorizontalScale;
		peripheryTAAOuterScale_ = taaOuterScale;
		centerOffsets_ = centerOffsets;
		rects_ = {};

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

		auto copyEyeRect = [&](uint32_t eyeIndex) {
			const auto& eye = plan_.eyes[eyeIndex];
			if (!eye.IsValid())
				return;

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

		return true;
	}

	void Reset() noexcept { *this = {}; }
	[[nodiscard]] bool MatchesExtent(uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight) const noexcept
	{
		return inputWidthPerEye_ == inputWidth && inputHeight_ == inputHeight &&
		       outputWidthPerEye_ == outputWidth && outputHeight_ == outputHeight;
	}
	[[nodiscard]] const UpscalingContracts::FoveatedDispatchRect& Rect(uint32_t eye) const noexcept { return rects_[eye]; }
	[[nodiscard]] const float2& CenterOffset(uint32_t eye) const noexcept { return centerOffsets_[eye]; }
	[[nodiscard]] float CenterScale() const noexcept { return centerScale_; }
	[[nodiscard]] float Feather() const noexcept { return centerFeather_; }
	[[nodiscard]] float HorizontalScale() const noexcept { return centerHorizontalScale_; }
	[[nodiscard]] bool IsStereo() const noexcept { return isVR_; }
	[[nodiscard]] float OuterScale() const noexcept { return peripheryTAAOuterScale_; }
	[[nodiscard]] const FoveatedRegionPlan& Plan() const noexcept { return plan_; }

private:
	uint inputWidthPerEye_ = 0;
	uint inputHeight_ = 0;
	uint outputWidthPerEye_ = 0;
	uint outputHeight_ = 0;
	bool isVR_ = false;
	float centerScale_ = -1.0f;
	float centerFeather_ = -1.0f;
	float centerHorizontalScale_ = 1.0f;
	float peripheryTAAOuterScale_ = 0.0f;
	std::array<float2, 2> centerOffsets_{};
	std::array<UpscalingContracts::FoveatedDispatchRect, 2> rects_{};
	FoveatedRegionPlan plan_{};
};
