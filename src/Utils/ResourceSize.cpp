#include "ResourceSize.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include <DirectXTex.h>
#	include <algorithm>
#	include <bit>
#	include <limits>

namespace Util
{
	namespace
	{
		std::optional<uint64_t> MipPayload(DXGI_FORMAT format, uint32_t width, uint32_t height,
			uint32_t depth, uint32_t mips, uint32_t arrays, uint32_t samples)
		{
			const uint32_t fullChain = std::bit_width(std::max({ width, height, depth }));
			if (!width || !height || !depth || !arrays || arrays > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION ||
				!std::has_single_bit(samples) || samples > D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT ||
				mips > fullChain || mips > D3D11_REQ_MIP_LEVELS)
				return std::nullopt;
			mips = mips ? mips : fullChain;
			if (samples > 1 && mips != 1)
				return std::nullopt;
			uint64_t bytes = 0;
			constexpr auto maximum = std::numeric_limits<uint64_t>::max();
			for (uint32_t mip = 0; mip < mips; ++mip) {
				size_t rowPitch = 0, slicePitch = 0;
				if (FAILED(DirectX::ComputePitch(format, width, height, rowPitch, slicePitch)) ||
					!slicePitch || slicePitch > (maximum - bytes) / depth)
					return std::nullopt;
				bytes += uint64_t(slicePitch) * depth;
				width = std::max(width >> 1, 1u);
				height = std::max(height >> 1, 1u);
				depth = std::max(depth >> 1, 1u);
			}
			const uint64_t copies = uint64_t(arrays) * samples;
			return bytes <= maximum / copies ? std::optional{ bytes * copies } : std::nullopt;
		}
	}

	std::optional<uint64_t> ResourcePayloadBytes(const D3D11_TEXTURE1D_DESC& desc)
	{
		if (desc.Width > D3D11_REQ_TEXTURE1D_U_DIMENSION)
			return std::nullopt;
		return MipPayload(desc.Format, desc.Width, 1, 1, desc.MipLevels, desc.ArraySize, 1);
	}

	std::optional<uint64_t> ResourcePayloadBytes(const D3D11_TEXTURE2D_DESC& desc)
	{
		if (desc.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || desc.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
			return std::nullopt;
		return MipPayload(desc.Format, desc.Width, desc.Height, 1, desc.MipLevels, desc.ArraySize, desc.SampleDesc.Count);
	}

	std::optional<uint64_t> ResourcePayloadBytes(const D3D11_TEXTURE3D_DESC& desc)
	{
		if (desc.Width > D3D11_REQ_TEXTURE3D_U_V_OR_W_DIMENSION || desc.Height > D3D11_REQ_TEXTURE3D_U_V_OR_W_DIMENSION ||
			desc.Depth > D3D11_REQ_TEXTURE3D_U_V_OR_W_DIMENSION)
			return std::nullopt;
		return MipPayload(desc.Format, desc.Width, desc.Height, desc.Depth, desc.MipLevels, 1, 1);
	}

	std::optional<uint64_t> ResourcePayloadBytes(ID3D11Resource* resource)
	{
		if (!resource)
			return std::nullopt;
		D3D11_RESOURCE_DIMENSION dimension{};
		resource->GetType(&dimension);
		switch (dimension) {
		case D3D11_RESOURCE_DIMENSION_BUFFER:
			{
				D3D11_BUFFER_DESC desc{};
				static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
				return desc.ByteWidth ? std::optional<uint64_t>{ desc.ByteWidth } : std::nullopt;
			}
		case D3D11_RESOURCE_DIMENSION_TEXTURE1D:
			{
				D3D11_TEXTURE1D_DESC desc{};
				static_cast<ID3D11Texture1D*>(resource)->GetDesc(&desc);
				return ResourcePayloadBytes(desc);
			}
		case D3D11_RESOURCE_DIMENSION_TEXTURE2D:
			{
				D3D11_TEXTURE2D_DESC desc{};
				static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
				return ResourcePayloadBytes(desc);
			}
		case D3D11_RESOURCE_DIMENSION_TEXTURE3D:
			{
				D3D11_TEXTURE3D_DESC desc{};
				static_cast<ID3D11Texture3D*>(resource)->GetDesc(&desc);
				return ResourcePayloadBytes(desc);
			}
		default:
			return std::nullopt;
		}
	}
}

#endif
