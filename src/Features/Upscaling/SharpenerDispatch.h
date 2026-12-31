#pragma once

#include "../../Buffer.h"
#include "../../Globals.h"
#include "../../GpuPass.h"
#include "../../Profiler.h"
#include "../../Utils/D3D.h"
#include "MotionSharpeningPolicy.h"
#include "SharpenerBindings.h"

#include <cstddef>
#include <cstdint>
#include <d3d11_4.h>

namespace UpscalingSharpener
{
	inline bool TryGetOutputDimensions(
		ID3D11UnorderedAccessView* outputUAV,
		uint32_t& outputWidth,
		uint32_t& outputHeight)
	{
		outputWidth = 0;
		outputHeight = 0;

		D3D11_TEXTURE2D_DESC textureDesc{};
		if (!Util::GetTexture2DDesc(outputUAV, textureDesc) ||
			!textureDesc.Width || !textureDesc.Height || !textureDesc.MipLevels) {
			return false;
		}

		D3D11_UNORDERED_ACCESS_VIEW_DESC viewDesc{};
		outputUAV->GetDesc(&viewDesc);

		// The shaders declare RWTexture2D, so other UAV dimensions are invalid.
		if (viewDesc.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D)
			return false;

		const uint32_t mipSlice = viewDesc.Texture2D.MipSlice;
		if (mipSlice >= textureDesc.MipLevels)
			return false;

		outputWidth = textureDesc.Width >> mipSlice;
		outputHeight = textureDesc.Height >> mipSlice;
		if (!outputWidth)
			outputWidth = 1;
		if (!outputHeight)
			outputHeight = 1;
		return true;
	}

	enum class Pass
	{
		RCAS,
		LumaSharpen
	};

	/** Fixed RCAS and Luma share one layout; zero split denotes a single image. */
	struct FixedConfig
	{
		float sharpness = 0.0f;
		float limit = MotionSharpening::kLumaDetailLimit;
		uint32_t outputSplitX = 0;
		float pad = 0.0f;
		MotionSharpening::FoveatedOutputSupport foveated{};
	};
	static_assert(sizeof(FixedConfig) == 48);
	static_assert(offsetof(FixedConfig, foveated) == 16);

	/** Dispatch dimensions must be validated against the output view by the caller. */
	template <class Config>
	inline bool DispatchComputePass(
		ID3D11ComputeShader* computeShader,
		ConstantBuffer* configCB,
		const Config& config,
		ID3D11ShaderResourceView* inputSRV,
		ID3D11UnorderedAccessView* outputUAV,
		Pass pass,
		uint32_t outputWidth,
		uint32_t outputHeight,
		ID3D11ShaderResourceView* motionSRV = nullptr)
	{
		auto context = globals::d3d::context;
		if (!context || !computeShader || !configCB || !inputSRV || !outputUAV || !outputWidth || !outputHeight)
			return false;

		configCB->Update(config);
		auto bufferArray = configCB->CB();

		context->CSSetShader(computeShader, nullptr, 0);
		context->CSSetConstantBuffers(0, 1, &bufferArray);

		const UINT srvCount = motionSRV ? 2u : 1u;
		BindComputeViews(context, inputSRV, outputUAV, motionSRV);

		const uint32_t dispatchX = (outputWidth + 7) / 8;
		const uint32_t dispatchY = (outputHeight + 7) / 8;
		{
			CS_GPU_PASS_SELECT(pass == Pass::RCAS, "Upscaling::RCAS", "Upscaling::LumaSharpen");
			context->Dispatch(dispatchX, dispatchY, 1);
		}

		ID3D11ShaderResourceView* nullSRVs[] = { nullptr, nullptr };
		context->CSSetShaderResources(0, srvCount, nullSRVs);

		ID3D11UnorderedAccessView* nullUAVs[] = { nullptr };
		context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);

		context->CSSetShader(nullptr, nullptr, 0);

		return true;
	}

	/** Fixed passes keep explicit eye ownership even when adaptive inputs are unavailable. */
	inline bool DispatchFixedComputePass(ID3D11ComputeShader* computeShader, ConstantBuffer* configCB,
		FixedConfig config, ID3D11ShaderResourceView* inputSRV, ID3D11UnorderedAccessView* outputUAV,
		Pass pass, std::span<const MotionSharpening::Region> regions)
	{
		uint32_t width = 0, height = 0;
		if (!TryGetOutputDimensions(outputUAV, width, height) ||
			(!regions.empty() && !MotionSharpening::CoversOutput(regions, width, height)))
			return false;
		config.outputSplitX = regions.size() == 2 ? regions[1].output.x : 0;
		config.foveated = regions.size() == 1 ? regions[0].foveated : MotionSharpening::FoveatedOutputSupport{};
		return DispatchComputePass(computeShader, configCB, config, inputSRV, outputUAV, pass, width, height);
	}
}
