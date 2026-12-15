#pragma once

#include "Diagnostics/InitialBatchesDetail.h"
#include "Utils/ScopedVirtualFunctionOverride.h"
#include <optional>

namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	/** Temporary shader interfaces; constructed only inside an admitted world-detail root. */
	class ShaderObservers
	{
	public:
		explicit ShaderObservers(Capture* capture) noexcept;
		~ShaderObservers();
		ShaderObservers(const ShaderObservers&) = delete;
		ShaderObservers& operator=(const ShaderObservers&) = delete;

	private:
		Capture* capture;
		bool owns = false;
		std::array<std::optional<Util::ScopedVirtualFunctionOverride>, kShaderTypes * kShaderStages> hooks;
	};
}
