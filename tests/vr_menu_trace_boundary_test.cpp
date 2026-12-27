#ifdef CSX_TEST_MENU_TRACE_FORENSICS
#include "vr_menu_trace_forensic_under_test.h"
#else
#include "Features/Upscaling/Detail/VRMenuTrace.h"
#endif

#include <atomic>
#include <exception>
#include <format>
#include <initializer_list>
#include <memory>
#include <source_location>
#include <stdexcept>
#include <utility>

namespace
{
	void Require(bool a_condition, std::source_location a_location = std::source_location::current())
	{
		if (!a_condition)
			throw std::runtime_error(std::format("Trace boundary check failed at line {}", a_location.line()));
	}

	bool traceActive = true;
	bool eventRetained = true;
	bool recordAllowed = true;
	uint32_t records = 0;
	uint32_t faults = 0;
	uint32_t producerBegins = 0;
	uint32_t producerFlushes = 0;
}
namespace logger
{
	template <class... Args>
	void debug(const char*, Args&&...)
	{
		++records;
	}
}
namespace globals::d3d
{
	void* context = nullptr;
}
namespace UpscalingDetail
{
	struct BridgeHigherContext
	{
		bool active = false;
	};
	thread_local BridgeHigherContext g_vrMenuBridgeHigherCallContext;
	thread_local uint32_t g_vrMenuBridgeDirectDrawDepth = 0;
	std::atomic_uint32_t g_vrMenuPresentationTraceSession{ 3 };
	std::atomic_uint32_t g_vrMenuPresentationTraceMenuMask{ 1 };
	thread_local uint32_t g_vrMenuPresentationTraceDrawInterfaceDepth = 0;
	struct Counters
	{
		std::atomic_uint32_t drawInterfaceBegins{ 0 };
		std::atomic_uint32_t drawInterfaceEnds{ 0 };
	} g_vrMenuPresentationTraceCounters;

	bool IsVRMenuPresentationTraceActiveImpl() { return traceActive; }
	bool IsVRMenuPresentationTraceEventRetained(std::string_view) { return eventRetained; }
	bool TryBeginVRMenuPresentationTraceRecord(uint32_t& a_session, uint32_t& a_frame, uint64_t& a_sequence)
	{
		a_session = g_vrMenuPresentationTraceSession.load();
		a_frame = 11;
		a_sequence = records + 1;
		return recordAllowed;
	}
	void ReportVRMenuPresentationTraceFault(std::string_view, const char* = nullptr) { ++faults; }
	void BeginVRMenuPresentationTraceProducerPass(uint32_t, uint32_t) { ++producerBegins; }
	void FlushVRMenuPresentationTraceProducerPass(std::string_view) { ++producerFlushes; }
	std::string DescribeVRMenuPresentationTraceMenuMask(uint32_t) { return "Inventory"; }
	std::string GetVRMenuPresentationTraceScopeDescription() { return "scope"; }
	std::string DescribeVRMenuPresentationTraceOutputs(void*) { return "outputs"; }

#include "vr_menu_trace_writer_under_test.h"
#include "vr_menu_trace_bridge_scope_under_test.h"
#include "vr_menu_trace_begin_under_test.h"
#include "vr_menu_trace_end_under_test.h"
}

int main()
{
	using namespace UpscalingDetail;
	for (const bool higher : { false, true }) {
		for (const uint32_t directDepth : { 0u, 1u, 2u }) {
			g_vrMenuBridgeHigherCallContext.active = higher;
			g_vrMenuBridgeDirectDrawDepth = directDepth;
			Require(AreVRMenuBridgeDrawScopesClosed() == (!higher && directDepth == 0));
		}
	}
	g_vrMenuBridgeHigherCallContext.active = false;
	g_vrMenuBridgeDirectDrawDepth = 0;
	uint32_t callbacks = 0;
	const auto details = [&]() { ++callbacks; return std::string("details"); };
	LogVRMenuPresentationTraceLazy("menu-event", details);

#ifndef CSX_TEST_MENU_TRACE_FORENSICS
	Require(!IsVRMenuPresentationTraceActive());
	Require(callbacks == 0 && records == 0 && faults == 0);
	const auto token = BeginVRMenuDrawInterfaceTrace(0);
	EndVRMenuDrawInterfaceTrace(token, 0);
	Require(!token.active && producerBegins == 0 && producerFlushes == 0);
#else
	Require(callbacks == 1 && records == 1);
	LogVRMenuPresentationTraceLazy("menu-event", [value = std::make_unique<int>(7)]() mutable {
		return std::to_string(++*value);
	});
	Require(records == 2);
	traceActive = false;
	LogVRMenuPresentationTraceLazy("menu-event", details);
	traceActive = true;
	eventRetained = false;
	LogVRMenuPresentationTraceLazy("menu-event", details);
	eventRetained = true;
	recordAllowed = false;
	LogVRMenuPresentationTraceLazy("menu-event", details);
	recordAllowed = true;
	Require(callbacks == 1 && records == 2);
	LogVRMenuPresentationTraceLazy("menu-event", []() -> std::string {
		throw std::runtime_error("builder failed");
	});
	Require(faults == 1 && records == 2);
	LogVRMenuPresentationTraceLazy("menu-event", []() -> std::string { throw 7; });
	Require(faults == 2 && records == 2);

	const auto outer = BeginVRMenuDrawInterfaceTrace(17);
	const auto inner = BeginVRMenuDrawInterfaceTrace(19);
	Require(outer.active && outer.producer && inner.active && !inner.producer);
	Require(g_vrMenuPresentationTraceDrawInterfaceDepth == 2 && producerBegins == 1);
	EndVRMenuDrawInterfaceTrace(inner, 19);
	Require(g_vrMenuPresentationTraceDrawInterfaceDepth == 1 && producerFlushes == 0);
	EndVRMenuDrawInterfaceTrace(outer, 17);
	Require(g_vrMenuPresentationTraceDrawInterfaceDepth == 0 && producerFlushes == 1);
	Require(g_vrMenuPresentationTraceCounters.drawInterfaceBegins.load() == 2);
	Require(g_vrMenuPresentationTraceCounters.drawInterfaceEnds.load() == 2);

	// An inactive or replaced session still owns the cleanup it began.
	const auto disabled = BeginVRMenuDrawInterfaceTrace(23);
	traceActive = false;
	EndVRMenuDrawInterfaceTrace(disabled, 23);
	Require(g_vrMenuPresentationTraceDrawInterfaceDepth == 0 && producerFlushes == 2);
	Require(g_vrMenuPresentationTraceCounters.drawInterfaceEnds.load() == 2);
	traceActive = true;
	const auto replaced = BeginVRMenuDrawInterfaceTrace(29);
	++g_vrMenuPresentationTraceSession;
	EndVRMenuDrawInterfaceTrace(replaced, 29);
	Require(g_vrMenuPresentationTraceDrawInterfaceDepth == 0 && producerFlushes == 3);
	Require(g_vrMenuPresentationTraceCounters.drawInterfaceEnds.load() == 2);
#endif
}
