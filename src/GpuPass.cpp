#include "GpuPass.h"

#include "Globals.h"
#include "Profiler.h"
#include "State.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
# include "RenderMap/Runtime.h"
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/GpuCrashDiagnostics.h"
#endif

#ifdef TRACY_ENABLE
ScopedGpuPass::ScopedGpuPass(const tracy::SourceLocationData* a_sourceLocation, std::string_view a_name, const Util::PassTimingHandle& a_capture, bool a_detailOnly) :
	detailOnly(a_detailOnly)
{
#	ifdef DEVBENCH_BRIDGE_ENABLED
	crashDiagnosticPass = CSX::Diagnostics::GpuCrash::BeginPass(a_name);
#	endif
	// RenderMap may provide the detail-only timing handle below.
#	ifdef DEVBENCH_BRIDGE_ENABLED
	stutterScope.emplace(a_name);
#	endif
	auto* profiler = globals::profiler;
	auto* state = globals::state;
	auto timingCapture = a_capture;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (CSX::RenderMap::GetRuntime().IsCapturing()) {
		if (timingCapture)
			CSX::RenderMap::GetRuntime().RegisterGpuTiming(a_name, timingCapture);
		else
			timingCapture = CSX::RenderMap::GetRuntime().BeginGpuTiming(a_name);
	}
#endif
	if (detailOnly && !timingCapture)
		return;
	if (profiler)
		profilerActive = detailOnly ? profiler->BeginDetailPass(a_name, timingCapture) : profiler->BeginPass(a_name, false, timingCapture);
	else
		Profiler::MarkCaptureUnavailable(timingCapture, "profiler_uninitialized", detailOnly);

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
	// RenderMap may provide the detail-only timing handle below.
#ifdef DEVBENCH_BRIDGE_ENABLED
	stutterScope.emplace(a_name);
#endif
	auto* profiler = globals::profiler;
	auto* state = globals::state;
	auto timingCapture = a_capture;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (CSX::RenderMap::GetRuntime().IsCapturing()) {
		if (timingCapture)
			CSX::RenderMap::GetRuntime().RegisterGpuTiming(a_name, timingCapture);
		else
			timingCapture = CSX::RenderMap::GetRuntime().BeginGpuTiming(a_name);
	}
#endif
	if (profiler)
		profilerActive = detailOnly ? profiler->BeginDetailPass(a_name, timingCapture) : profiler->BeginPass(a_name, false, timingCapture);
	else
		Profiler::MarkCaptureUnavailable(timingCapture, "profiler_uninitialized", detailOnly);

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
