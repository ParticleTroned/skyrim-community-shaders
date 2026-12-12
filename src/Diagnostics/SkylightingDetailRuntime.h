#pragma once

#include "Diagnostics/SkylightingDetail.h"
#include "GpuPass.h"

namespace CSX::ProfilerRecording::SkylightingDetail
{
	/** Optional subdivision; the engine operation always runs, including when the budget is exhausted. */
	template <Stage stage, bool detailed, class Function>
	void Run(const std::shared_ptr<Capture>& capture, Function&& function)
	{
		if constexpr (detailed) {
			if (capture) {
				capture->entered[stage] = true;
				if (WorldDetail::IsActiveOnOwnerThread() && WorldDetail::Admit(capture->frame)) {
					capture->admitted[stage] = true;
					CS_GPU_DETAIL_PASS(kStageNames[stage], capture->timings[stage]);
					function();
					return;
				}
			}
		}
		function();
	}
}
