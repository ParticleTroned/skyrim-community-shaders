#pragma once

#include "Features/FoveatedCommon.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include <cstdint>

namespace UpscalingDetail
{
	inline constexpr float kPeripheryTAAOuterScaleMin = Upscaling::kPeripheryTAAOuterScaleMin;

	inline constexpr float kPeripheryTAAOuterScaleMax = Upscaling::kPeripheryTAAOuterScaleMax;

	inline constexpr float kFoveatedMaskOffsetAdjustMin = Upscaling::kFoveatedManualOffsetMin;

	inline constexpr float kFoveatedMaskOffsetAdjustMax = Upscaling::kFoveatedManualOffsetMax;

	inline constexpr float kFoveatedMaskOffsetResolvedMin = FoveatedCommon::kMaskOffsetMin;

	inline constexpr float kFoveatedMaskOffsetResolvedMax = FoveatedCommon::kMaskOffsetMax;

	inline constexpr const char* kFoveatedUpscalingMethodAvailabilityText = "VR FOV mask setup is available only with DLSS or FSR.";

	Matrix GetFoveatedEyeClipProjection(uint32_t eyeIndex);

	float ClampFoveatedCenterScale(float value);

	float ClampFoveatedCenterHorizontalScale(float value);

	float ClampFoveatedMaskOffsetAdjustment(float value);

	float ClampPeripheryTAACenterBlendFeather(float value);

	float ClampFoveatedBlendFeather(float value);

	float GetNormalFoveatedBlendFeather(
		const Upscaling::Settings& settings,
		bool usePeripheryTAAPath);

	bool UsesFinalLdrNeuralBlend(const Upscaling::Settings& settings);

	float ClampPeripheryTAAOuterScaleForCenter(float value, float centerScale);

	float ClampFiniteUnitRange(float value, float fallback);

	int32_t QuantizePeripheryTAATileParam(float value);

	struct FoveatedMaskProfileParams
	{
		float centerScale = 0.6f;
		float centerHorizontalScale = 1.0f;
		float leftOffsetX = 0.0f;
		float leftOffsetY = 0.0f;
		float rightOffsetX = 0.0f;
		float rightOffsetY = 0.0f;
	};

	inline FoveatedMaskProfileParams GetFoveatedMaskProfileParams(const Upscaling::Settings& settings, bool usePeripheryTAAProfile)
	{
		FoveatedMaskProfileParams params{};
		params.centerScale = ClampFoveatedCenterScale(usePeripheryTAAProfile ? settings.periphery_taa_center_area : settings.foveatedCenterArea);
		params.centerHorizontalScale = ClampFoveatedCenterHorizontalScale(settings.foveatedCenterHorizontalScale);
		params.leftOffsetX = ClampFoveatedMaskOffsetAdjustment(settings.foveatedLeftEyeMaskOffsetX);
		params.leftOffsetY = ClampFoveatedMaskOffsetAdjustment(settings.foveatedLeftEyeMaskOffsetY);
		params.rightOffsetX = ClampFoveatedMaskOffsetAdjustment(settings.foveatedRightEyeMaskOffsetX);
		params.rightOffsetY = ClampFoveatedMaskOffsetAdjustment(settings.foveatedRightEyeMaskOffsetY);
		return params;
	}

	inline float2 ResolveFoveatedMaskCenterOffset(const FoveatedMaskProfileParams& params, float visibleScale,
		uint32_t eyeIndex, bool isVR)
	{
		const bool rightEye = eyeIndex != 0;
		float2 offset{ rightEye ? params.rightOffsetX : params.leftOffsetX,
			rightEye ? params.rightOffsetY : params.leftOffsetY };
		offset.x = FoveatedCommon::ResolveMaskOffsetX(offset.x, visibleScale,
			params.centerHorizontalScale, rightEye, isVR);
		offset.x = std::clamp(offset.x, FoveatedCommon::kMaskOffsetMin, FoveatedCommon::kMaskOffsetMax);
		offset.y = std::clamp(offset.y, FoveatedCommon::kMaskOffsetMin, FoveatedCommon::kMaskOffsetMax);
		return offset;
	}

	float FoveatedMaskTileMinDistance(uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY, uint32_t width, uint32_t height, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY);

	float FoveatedMaskTileMaxDistance(uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY, uint32_t width, uint32_t height, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY);

	void SanitizeFoveatedSettings(Upscaling::Settings& settings);

	bool SupportsFoveatedVendorDispatch(Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsFoveatedVendorDispatchRequested(const Upscaling::Settings& settings, Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsFoveatedMaskConfigured(const Upscaling::Settings& settings, Upscaling::UpscaleMethod a_upscaleMethod, bool usePeripheryTAAProfile);

	bool ResolveFoveatedVendorDispatch(const Upscaling::Settings& settings, Upscaling::UpscaleMethod a_upscaleMethod, bool a_neuralRenderingEnabled);
}
