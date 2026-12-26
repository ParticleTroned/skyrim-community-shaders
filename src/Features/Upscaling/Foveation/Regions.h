#pragma once

#include <cstdint>

namespace UpscalingContracts
{
	struct FoveatedDispatchRect
	{
		uint32_t outputOffsetX = 0;
		uint32_t outputOffsetY = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t inputOffsetX = 0;
		uint32_t inputOffsetY = 0;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
	};

	struct FoveatedEncodeRegion
	{
		uint32_t minX = 0;
		uint32_t minY = 0;
		uint32_t maxX = 0;
		uint32_t maxY = 0;
		bool valid = false;
	};
}
