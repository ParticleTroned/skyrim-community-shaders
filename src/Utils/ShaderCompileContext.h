#pragma once

#include "ShaderCompiler.h"

#include <winrt/base.h>

namespace Util
{
	/** Immutable render-thread capture; workers own the device and never consult live compiler settings. */
	struct ShaderCompileContext
	{
		winrt::com_ptr<ID3D11Device> device;
		std::vector<std::pair<std::string, std::string>> defines;
		uint32_t flags = 0;
		bool developerMode = false;
		bool reverseZ = false;
	};
}
