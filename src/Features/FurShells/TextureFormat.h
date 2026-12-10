#pragma once

#include <dxgiformat.h>

namespace FurRendering
{
	/** Identifies shell masks whose strand coverage is stored in red instead of alpha. */
	constexpr bool IsSingleChannelShellFormat(DXGI_FORMAT format)
	{
		switch (format) {
		case DXGI_FORMAT_BC4_UNORM:
		case DXGI_FORMAT_BC4_SNORM:
		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R16_UNORM:
			return true;
		default:
			return false;
		}
	}
}
