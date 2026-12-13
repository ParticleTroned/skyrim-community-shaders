#include "GpuPass.h"

#include "Globals.h"
#include "Profiler.h"
#include "State.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/GpuCrashDiagnostics.h"
#endif

namespace
{
	bool BeginProfilerPass(std::string_view name, const Util::PassTimingHandle& capture, bool detailOnly)
	{
		auto* profiler = globals::profiler;
		// Inactive ordinary passes must not enter capture bookkeeping.
		if (profiler && (profiler->IsEnabled() || capture))
			return detailOnly ? profiler->BeginDetailPass(name, capture) : profiler->BeginPass(name, false, capture);
		if (!profiler && capture)
			Profiler::MarkCaptureUnavailable(capture, "profiler_uninitialized", detailOnly);
		return false;
	}
}

#ifdef TRACY_ENABLE
ScopedGpuPass::ScopedGpuPass(const tracy::SourceLocationData* a_sourceLocation, std::string_view a_name, const Util::PassTimingHandle& a_capture, bool a_detailOnly) :
	detailOnly(a_detailOnly)
{
#	ifdef DEVBENCH_BRIDGE_ENABLED
	crashDiagnosticPass = CSX::Diagnostics::GpuCrash::BeginPass(a_name);
#	endif
	if (detailOnly && !a_capture)
		return;
#	ifdef DEVBENCH_BRIDGE_ENABLED
	stutterScope.emplace(a_name);
#	endif
	auto* state = globals::state;

	profilerActive = BeginProfilerPass(a_name, a_capture, detailOnly);

	if (TracyIsConnected) {
		cpuZone.emplace(a_sourceLocation, -1, true);
		if (state && state->tracyCtx)
			gpuZone.emplace(state->tracyCtx, a_sourceLocation, true);
	}

	if (state && state->DrawEventsConsumed()) {
		state->BeginDrawEvent(a_name);
		annotationOpen = true;
	}
}
#endif

ScopedGpuPass::ScopedGpuPass(std::string_view a_name, const Util::PassTimingHandle& a_capture, bool a_detailOnly) :
	detailOnly(a_detailOnly)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	crashDiagnosticPass = CSX::Diagnostics::GpuCrash::BeginPass(a_name);
#endif
	if (detailOnly && !a_capture)
		return;
#ifdef DEVBENCH_BRIDGE_ENABLED
	stutterScope.emplace(a_name);
#endif
	auto* state = globals::state;

	profilerActive = BeginProfilerPass(a_name, a_capture, detailOnly);

#ifdef TRACY_ENABLE
	if (TracyIsConnected) {
		cpuZone.emplace(
			uint32_t(0),
			"GpuPass", sizeof("GpuPass") - 1,
			"ScopedGpuPass", sizeof("ScopedGpuPass") - 1,
			a_name.data(), a_name.size(),
			uint32_t(0), -1, true);

		if (state && state->tracyCtx) {
			gpuZone.emplace(state->tracyCtx,
				uint32_t(0),
				"GpuPass", sizeof("GpuPass") - 1,
				"ScopedGpuPass", sizeof("ScopedGpuPass") - 1,
				a_name.data(), a_name.size(),
				0, true);
		}
	}
#endif

	if (state && state->DrawEventsConsumed()) {
		state->BeginDrawEvent(a_name);
		annotationOpen = true;
	}
}

ScopedGpuPass::~ScopedGpuPass()
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::Diagnostics::GpuCrash::EndPass(crashDiagnosticPass);
#endif
	auto* state = globals::state;

	if (annotationOpen && state)
		state->EndDrawEvent();

#ifdef TRACY_ENABLE
	gpuZone.reset();
	cpuZone.reset();
#endif

	if (profilerActive && globals::profiler) {
		if (detailOnly)
			globals::profiler->EndDetailPass();
		else
			globals::profiler->EndPass(false);
	}
}
