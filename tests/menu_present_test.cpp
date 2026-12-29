#include <dxgi.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>

namespace
{
	unsigned effects = 0;
	unsigned presentCalls = 0;
	unsigned presentFailures = 0;
	HRESULT loggedFailure = S_OK;
	UINT forwardedFlags = 0;
	UINT forwardedInterval = 0;
	IDXGISwapChain* forwardedChain = nullptr;
	HRESULT presentResult = S_OK;
	bool diagnostics = false;
	std::string renderOrder;
	unsigned failureLogs = 0, failureFlushes = 0, deviceReasonQueries = 0;
}
struct Upscaling
{
	struct VRRenderScaleTransitionSnapshot
	{
		int state = 0;
		uint64_t targetEpoch = 0, revision = 0;
	};
	static const char* GetVRRenderScaleTransitionStateName(int) { return "Idle"; }
};
namespace logger
{
	template <class... Args>
	void info(const char*, Args&&...)
	{
		++failureLogs;
	}
}
namespace spdlog
{
	struct Logger
	{
		void flush() { ++failureFlushes; }
	};
	Logger* default_logger()
	{
		static Logger logger;
		return &logger;
	}
}
namespace globals
{
	struct State
	{
		uint32_t frameCount = 0;
		int tracyCtx = 0;
		void Reset()
		{
			renderOrder += "reset;";
			++effects;
			++frameCount;
		}
	} stateValue;
	State* state = &stateValue;
	struct Menu
	{
		void DrawOverlay()
		{
			++effects;
			renderOrder += "overlay;";
		}
	} menuValue;
	Menu* menu = &menuValue;
	namespace d3d
	{
		void* context = nullptr;
		struct Device
		{
			HRESULT GetDeviceRemovedReason()
			{
				++deviceReasonQueries;
				return S_OK;
			}
		} deviceValue;
		Device* device = &deviceValue;
	}
	namespace features
	{
		struct
		{
			void UpdateRenderTargetCapture()
			{
				++effects;
				renderOrder += "render-targets;";
			}
		} performanceOverlay;
		struct
		{
			Upscaling::VRRenderScaleTransitionSnapshot GetVRRenderScaleTransitionSnapshot() { return {}; }
			void PresentVRMenuDesktopMirror(IDXGISwapChain*)
			{
				++effects;
				renderOrder += "mirror;";
			}
		} upscaling;
		struct
		{
			void OnBeforePresent(IDXGISwapChain*)
			{
				++effects;
				renderOrder += "capture;";
			}
			void DrawPostCaptureIndicator()
			{
				++effects;
				renderOrder += "indicator;";
			}
		} screenshotFeature;
	}
}
namespace CSX::Api
{
	void AdvanceAcceptedDrawFrame(void*)
	{
		++effects;
		renderOrder += "accepted;";
	}
}
namespace REL
{
	template <class Function>
	struct Relocation
	{
		Function* target = nullptr;
		template <class... Args>
		auto operator()(Args... args)
		{
			return target(args...);
		}
	};
}
bool ShouldRecordCSFramePhaseDiag()
{
	++effects;
	return diagnostics;
}
uint64_t ReadFrameDiagCounterTicks()
{
	++effects;
	return 1;
}
double ConvertFrameDiagTicksToMilliseconds(uint64_t)
{
	++effects;
	return 1;
}
void FlushCSFrameHookPhaseDiag(uint32_t, double) { ++effects; }
void TracyD3D11Collect(int)
{
	++effects;
	renderOrder += "collect;";
}
void LogFrameIntervalSpikeIfNeeded(uint64_t, uint64_t, uint64_t, uint64_t, HRESULT) { ++effects; }

struct PresentFailureLogger
{
#include "menu_present_failure_under_test.h"
};

struct IDXGISwapChain_Present
{
	static void LogFirstPresentFailure(HRESULT result)
	{
		++presentFailures;
		loggedFailure = result;
		PresentFailureLogger::LogFirstPresentFailure(result);
	}

#include "menu_present_under_test.h"
};

int main()
{
	IDXGISwapChain_Present::func.target = [](IDXGISwapChain* chain, UINT interval, UINT flags) -> HRESULT {
		++presentCalls;
		renderOrder += "present;";
		forwardedChain = chain;
		forwardedInterval = interval;
		forwardedFlags = flags;
		return presentResult;
	};
	bool passed = true;
	for (bool diag : { false, true }) {
		diagnostics = diag;
		for (UINT flags : { UINT(DXGI_PRESENT_TEST), UINT(DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_WAIT), UINT(0) }) {
			for (HRESULT result : { S_OK, DXGI_STATUS_OCCLUDED, E_FAIL }) {
				effects = presentCalls = 0;
				presentFailures = 0;
				loggedFailure = S_OK;
				renderOrder.clear();
				globals::stateValue.frameCount = 0;
				presentResult = result;
				auto* chain = reinterpret_cast<IDXGISwapChain*>(uintptr_t(1));
				const auto actual = IDXGISwapChain_Present::thunk(chain, 2, flags);
				constexpr auto expectedOrder = "mirror;reset;accepted;overlay;render-targets;capture;indicator;present;collect;";
				if (actual != result || presentCalls != 1 || forwardedChain != chain || forwardedFlags != flags || forwardedInterval != 2 ||
					presentFailures != unsigned(FAILED(result)) || (FAILED(result) && loggedFailure != result) ||
					renderOrder != expectedOrder || effects == 0 || globals::stateValue.frameCount != 1) {
					std::printf("FAIL: Present diag=%d flags=%u result=%ld effects=%u\n", diag, flags, result, effects);
					passed = false;
				}
			}
		}
	}
	passed = passed && failureLogs == 1 && failureFlushes == 1 && deviceReasonQueries == 1;
	return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
