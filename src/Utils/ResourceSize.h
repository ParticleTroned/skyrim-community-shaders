#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include <cstdint>
#	include <d3d11.h>
#	include <optional>

namespace Util
{
	/** @brief Logical mip/array/sample payload, excluding driver alignment and residency; unknown is nullopt. */
	std::optional<uint64_t> ResourcePayloadBytes(const D3D11_TEXTURE1D_DESC& desc);
	std::optional<uint64_t> ResourcePayloadBytes(const D3D11_TEXTURE2D_DESC& desc);
	std::optional<uint64_t> ResourcePayloadBytes(const D3D11_TEXTURE3D_DESC& desc);
	/** @brief Inspect a borrowed live resource's descriptor without mapping or retaining the resource. */
	std::optional<uint64_t> ResourcePayloadBytes(ID3D11Resource* resource);
}

#endif
