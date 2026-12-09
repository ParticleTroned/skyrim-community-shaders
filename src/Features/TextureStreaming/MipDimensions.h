#pragma once

#include "Policy.h"
#include <DirectXTex.h>
#include <d3d11.h>

namespace StreamingTextures
{
	/** Retain a larger mip when a compressed top mip would have invalid block dimensions. */
	inline std::uint32_t SafeMipDrop(const D3D11_TEXTURE2D_DESC& full, std::uint32_t requested)
	{
		if (!full.Width || !full.Height || !full.MipLevels)
			return 0;
		auto drop = std::min({ requested, TextureStreamingPolicy::MaximumDrop, full.MipLevels - 1 });
		if (DirectX::IsCompressed(full.Format))
			while (drop && (std::max(1u, full.Width >> drop) % 4 || std::max(1u, full.Height >> drop) % 4))
				--drop;
		return drop;
	}
	/** Apply the size cap with the format alignment used by runtime replacements. */
	inline std::uint32_t CappedMipDrop(const D3D11_TEXTURE2D_DESC& full, std::uint32_t cap)
	{
		return SafeMipDrop(full, TextureStreamingPolicy::CappedDrop(full.Width, full.Height, full.MipLevels, cap));
	}
}
