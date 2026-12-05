#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define TRACY_SUPPORT
#define DEVBENCH_BRIDGE_ENABLED
#define NVPERF_ENABLED

namespace
{
	bool connected = false, nvActive = false, crashActive = false, toolLoaded = false;
	unsigned nvBegins = 0, nvEnds = 0, tracyBegins = 0, tracyEnds = 0, crashBegins = 0, crashEnds = 0, warnings = 0;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

namespace REX::W32
{
	struct ID3DUserDefinedAnnotation
	{
		bool active = false;
		unsigned begins = 0, ends = 0, markers = 0, polls = 0;
		std::wstring lastName;
		bool GetStatus()
		{
			++polls;
			return active;
		}
		void BeginEvent(const wchar_t* name)
		{
			++begins;
			lastName = name;
		}
		void EndEvent() { ++ends; }
		void SetMarker(const wchar_t*) { ++markers; }
	};

	// Fake backend ownership lets replacement tests observe the retained interface.
	template <class T>
	struct ComPtr
	{
		std::shared_ptr<T> value;
		T* Get() const { return value.get(); }
		T* operator->() const { return Get(); }
	};
}

namespace logger
{
	void warn(const char*) { ++warnings; }
}

bool GetModuleHandleW(const wchar_t*) { return toolLoaded; }
using TracyCZoneCtx = uint64_t;
#define TracyIsConnected connected
uint64_t ___tracy_alloc_srcloc_name(uint32_t, const char*, size_t, const char*, size_t, const char*, size_t, uint32_t) { return 1; }
TracyCZoneCtx ___tracy_emit_zone_begin_alloc(uint64_t, bool) { return ++tracyBegins; }
void TracyCZoneEnd(TracyCZoneCtx) { ++tracyEnds; }

namespace NvPerf
{
	bool RangesActive() { return nvActive; }
	void PushRange(std::string_view) { ++nvBegins; }
	void PopRange() { ++nvEnds; }
}

namespace CSX::Diagnostics::GpuCrash
{
	bool IsEnabled() { return crashActive; }
	uint64_t BeginPass(std::string_view) { return ++crashBegins; }
	void EndPass(uint64_t token)
	{
		if (token)
			++crashEnds;
	}
}

class State
{
public:
#include "perf_event_api_under_test.h"
#include "perf_event_private_under_test.h"

	bool frameAnnotations = false, drawAnnotationsActive = false;
	REX::W32::ComPtr<REX::W32::ID3DUserDefinedAnnotation> pPerf;
	void RefreshDrawAnnotations();
};

#include "perf_event_scopes_under_test.h"

#include "perf_event_methods_under_test.h"

struct CountedValue
{
	unsigned* formats;
};

template <>
struct std::formatter<CountedValue> : std::formatter<int>
{
	auto format(const CountedValue& value, std::format_context& context) const
	{
		++*value.formats;
		return std::formatter<int>::format(7, context);
	}
};

int main()
{
	State state;
	auto annotation = std::make_shared<REX::W32::ID3DUserDefinedAnnotation>();
	state.pPerf.value = annotation;
	state.frameAnnotations = true;
	state.RefreshDrawAnnotations();
	unsigned formats = 0;
	state.BeginPerfEvent("unused {}", CountedValue{ &formats });
	state.EndPerfEvent();
	state.SetPerfMarker("unused {}", CountedValue{ &formats });
	Require(!formats && !annotation->begins && !annotation->markers, "Inactive events formatted or emitted");
	Require(!state.AnnotateDraws() && !state.DrawEventsConsumed(), "Inactive detailed hooks admitted labels");

	for (unsigned outer = 0; outer < 16; ++outer) {
		for (unsigned inner = 0; inner < 16; ++inner) {
			const auto select = [&](unsigned mask) {
				annotation->active = (mask & 1) != 0;
				nvActive = (mask & 2) != 0;
				connected = (mask & 4) != 0;
				crashActive = (mask & 8) != 0;
				state.RefreshDrawAnnotations();
			};
			select(outer);
			state.BeginPerfEvent("outer");
			select(inner);
			state.BeginPerfEvent("inner");
			select(15 ^ inner);
			state.EndPerfEvent();
			select(15 ^ outer);
			state.EndPerfEvent();
			Require(annotation->begins == annotation->ends && nvBegins == nvEnds &&
						tracyBegins == tracyEnds && crashBegins == crashEnds,
				"Consumer change mispaired nested scopes");
		}
	}

	nvActive = connected = crashActive = false;
	annotation->active = true;
	state.RefreshDrawAnnotations();
	const auto polls = annotation->polls;
	state.BeginDrawEvent("draw");
	state.BeginPerfEvent("retained {}", CountedValue{ &formats });
	Require(formats == 1 && annotation->lastName == L"retained 7", "Active label was not formatted once");
	auto replacement = std::make_shared<REX::W32::ID3DUserDefinedAnnotation>();
	state.pPerf.value = replacement;
	state.RefreshDrawAnnotations();
	state.EndPerfEvent();
	state.EndDrawEvent();
	Require(annotation->begins == annotation->ends && !replacement->ends, "Resource replacement changed the scope owner");
	Require(annotation->polls == polls, "Draw scopes polled annotation status");

	state.frameAnnotations = false;
	nvActive = true;
	state.RefreshDrawAnnotations();
	Require(state.drawAnnotationsActive && state.AnnotateDraws(), "Nsight-only capture lost installed ranges");
	state.BeginDrawEvent("nvperf only");
	state.EndDrawEvent();
	Require(!replacement->begins && nvBegins == nvEnds, "Nsight-only scope emitted D3D events");
	nvActive = false;
	connected = true;
	state.frameAnnotations = true;
	state.RefreshDrawAnnotations();
	Require(state.AnnotateDraws() && !state.drawAnnotationsActive, "Tracy enabled high-frequency draw annotations");
	state.EndPerfEvent();
	state.EndDrawEvent();
	Require(warnings == 2, "Unmatched ends were not rejected");
}
