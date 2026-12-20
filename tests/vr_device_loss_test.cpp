#include <Windows.h>
#include <dxgi.h>

#include <atomic>
#include <barrier>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <format>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
	std::atomic_uint writes{ 0 }, flushes{ 0 }, attempts{ 0 }, legacyHandlingCalls{ 0 };
	std::string mode, report;
	HRESULT originalResult = E_FAIL, removedReason = DXGI_ERROR_DEVICE_HUNG;
	const char* operation = "fixture input encode";
	bool throwLog = false, throwFlush = false, loggerAvailable = true;
	void Require(bool condition, const char* message)
	{
		if (!condition) {
			std::fprintf(stderr, "%s\n", message);
			::ExitProcess(1);
		}
	}
	struct Device
	{
		std::atomic_uint queries{ 0 };
		HRESULT reason = S_OK;
		HRESULT GetDeviceRemovedReason()
		{
			++queries;
			return reason;
		}
	} primaryDevice;
	struct State
	{
		uint32_t frameCount = 91;
	} state;
}

namespace globals
{
	State* state = &::state;
	namespace d3d
	{
		Device* device = &::primaryDevice;
	}
	namespace game
	{
		bool isVR = true;
	}
}

struct Upscaling
{
	struct Boot
	{
		bool valid = true, active = true;
		uint32_t method = 2, qualityMode = 4;
		bool renderScaleEnabled = true;
		float renderScale = 0.588f;
		uint32_t renderEyeWidth = 2374, renderEyeHeight = 1342;
		uint32_t displayEyeWidth = 4036, displayEyeHeight = 2284, generation = 37;
	};
	struct PerfMode
	{
		Boot boot;
		const Boot& GetBootSnapshot() const { return boot; }
	} perfMode;
	std::atomic_bool submitStageDeviceLost{ false }, vrRenderScaleTerminalFailureSignaled{ false };
	std::atomic<uint64_t> pendingPerfModeRenderTargetRecreateEpoch{ 0 }, pendingPerfModeRenderTargetRecreateRecoveryEpoch{ 0 };
	std::atomic<uint64_t> vrRenderScaleUnresolvedPhysicalMutationEpoch{ 0 }, vrRenderScalePostMutationSerializationEpoch{ 0 };
	std::atomic_bool vrInitialLoadPresentationProtectionActive{ false }, postLoadRuntimeResetPending{ true };
	std::atomic<uint32_t> vrPostLoadCompositorHoldState{ 3 };
	uint32_t submitStagePreparedFrame = 90, submitStagePreparedEyeMask = 3, submitStagePreparedGeneration = 36;
	uint32_t submitStageVendorAdmissionFrame = 91, submitStageVendorAdmissionEyeMask = 1;
	uint32_t submitStageVendorAdmissionMethod = 2, submitStageVendorAdmissionDLSSQualityMode = 4, submitStageVendorAdmissionGeneration = 37;
	[[noreturn]] void TerminateVRSubmitStageDeviceLoss(HRESULT, HRESULT, const char*);
	void MarkSubmitStageDeviceLost(HRESULT, const char*);
	bool MarkSubmitStageDeviceLostIfNeeded(const std::exception&, const char*);
	bool MarkSubmitStageDeviceLostIfDeviceRemoved(const char*);
	bool IsSubmitStageDeviceLost() const { return submitStageDeviceLost; }
	bool IsVRRenderScaleModeActive() const { return perfMode.boot.active; }
} upscaling;

namespace logger
{
	template <class... Args>
	void critical(std::format_string<Args...> pattern, Args&&... args)
	{
		++attempts;
		Require(upscaling.submitStageDeviceLost && upscaling.vrRenderScaleTerminalFailureSignaled,
			"Fatal state was not latched before reporting");
		if (throwLog)
			throw std::runtime_error("logger unavailable");
		report = std::format(pattern, std::forward<Args>(args)...);
		++writes;
		if (mode == "concurrent") {
			for (unsigned i = 0; i < 1000; ++i)
				std::this_thread::yield();
		}
	}
}

namespace spdlog
{
	namespace level
	{
		enum level_enum
		{
			critical,
			off
		};
	}
	struct Log
	{
		level::level_enum threshold = level::critical;
		bool should_log(level::level_enum severity) const { return severity >= threshold; }
		void set_level(level::level_enum severity) { threshold = severity; }
		template <class... Args>
		void critical(std::format_string<Args...> pattern, Args&&... args)
		{
			if (should_log(level::critical))
				logger::critical(pattern, std::forward<Args>(args)...);
		}
		void flush()
		{
			++flushes;
			if (throwFlush)
				throw std::runtime_error("flush unavailable");
		}
	} sink;
	Log* default_logger() { return loggerAvailable ? &sink : nullptr; }
}

// PRODUCTION_IMPLEMENTATIONS

namespace vr
{
	constexpr int VRCompositorError_RequestFailed = 1;
}

int SelectDeviceLossFallback(uint64_t postLoadReleaseToken, bool nativeRestoreGuardActive)
{
	// DEVICE_LOSS_FALLBACK
	return 0;
}

LONG WINAPI ObserveFatalException(EXCEPTION_POINTERS* exception)
{
	const auto& record = *exception->ExceptionRecord;
	Require(record.ExceptionCode == 0xE0525343u &&
				(record.ExceptionFlags & EXCEPTION_NONCONTINUABLE) != 0,
		"Incorrect diagnostic exception contract");
	if (mode == "legacy_exception") {
		Require(record.NumberParameters == 7, "Existing exception parameter count changed");
		for (ULONG i = 0; i < record.NumberParameters; ++i)
			Require(record.ExceptionInformation[i] == 81u + i, "Existing exception parameters changed");
		std::puts("Legacy terminal exception passed");
		std::fflush(stdout);
		::ExitProcess(0);
	}
	Require(record.NumberParameters == 8, "Missing device-loss exception parameters");
	Require(record.ExceptionInformation[2] == static_cast<uint32_t>(originalResult) &&
				record.ExceptionInformation[3] == static_cast<uint32_t>(removedReason),
		"Original HRESULT or removal reason was overwritten");
	Require(record.ExceptionInformation[6] == (mode == "no_frame" ? 0u : 91u) &&
				record.ExceptionInformation[7] == reinterpret_cast<ULONG_PTR>(operation),
		"Detection frame or context was lost");
	Require(record.ExceptionInformation[1] == (mode == "transition" ? 72u : 0u) &&
				record.ExceptionInformation[4] == (mode == "transition" ? 71u : 0u) &&
				record.ExceptionInformation[5] == (mode == "transition" ? 73u : 0u),
		"Transition ownership changed");
	Require(attempts == (loggerAvailable ? 1u : 0u) && writes == (throwLog || !loggerAvailable ? 0u : 1u) &&
				flushes == (throwLog || !loggerAvailable ? 0u : 1u) && legacyHandlingCalls == 0,
		"Report was duplicated, not flushed, or followed by cleanup");
	if (!throwLog && loggerAvailable) {
		for (const char* evidence : { "renderEye=2374x1342", "displayEye=4036x2284", "generation=37",
				 "preparedFrame=90", "preparedEyeMask=0x3", "preparedGeneration=36", "vendorFrame=91",
				 "vendorEyeMask=0x1", "vendorDLSSQuality=4", "postLoadReset=true", "postLoadHoldState=3" }) {
			Require(report.find(evidence) != std::string::npos, evidence);
		}
		Require(report.find(mode == "empty_context" ? "context=submit-stage work" : "context=fixture input encode") != std::string::npos,
			"Missing failure context");
	}
	std::printf("Device-loss case passed: %s\n", mode.c_str());
	std::fflush(stdout);
	::ExitProcess(0);
}

int main(int argc, char** argv)
{
	mode = argc > 1 ? argv[1] : "healthy";
	::SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
	::SetUnhandledExceptionFilter(ObserveFatalException);
	if (mode == "legacy_exception") {
		const ULONG_PTR arguments[]{ 81, 82, 83, 84, 85, 86, 87 };
		RaiseVRRenderScaleTerminalFailure(arguments);
	}
	if (mode == "healthy") {
		for (unsigned i = 0; i < 5000; ++i)
			Require(!upscaling.MarkSubmitStageDeviceLostIfDeviceRemoved(operation), "Healthy device reported lost");
		Require(primaryDevice.queries == 5000 && attempts == 0 && flushes == 0 && legacyHandlingCalls == 0,
			"Healthy frames acquired diagnostics or extra device probes");
	} else if (mode == "fallback") {
		for (unsigned bits = 0; bits < 16; ++bits) {
			upscaling.submitStageDeviceLost = (bits & 1) != 0;
			upscaling.perfMode.boot.active = (bits & 2) != 0;
			const uint64_t token = (bits & 4) != 0 ? 1u : 0u;
			const bool nativeGuard = (bits & 8) != 0;
			Require(SelectDeviceLossFallback(token, nativeGuard) == (bits == 3 ? vr::VRCompositorError_RequestFailed : 0),
				"Device-loss fallback submitted an invalid texture or changed healthy admission");
		}
	} else if (mode == "optional_provider" || mode == "missing_device") {
		if (mode == "missing_device")
			globals::d3d::device = nullptr;
		Require(!upscaling.MarkSubmitStageDeviceLostIfNeeded(std::runtime_error("optional D3D12 provider failed"), operation),
			"Optional failure poisoned the primary device");
		upscaling.MarkSubmitStageDeviceLost(E_INVALIDARG, operation);
		Require(attempts == 0 && legacyHandlingCalls == 0 && !upscaling.submitStageDeviceLost,
			"Ordinary failure became terminal");
	} else if (mode == "se" || mode == "ae") {
		globals::game::isVR = false;
		primaryDevice.reason = removedReason;
		upscaling.MarkSubmitStageDeviceLost(originalResult, operation);
		Require(attempts == 0 && legacyHandlingCalls == 1, "Flat runtime handling changed");
	} else {
		if (mode == "removed")
			removedReason = DXGI_ERROR_DEVICE_REMOVED;
		if (mode == "reset")
			removedReason = DXGI_ERROR_DEVICE_RESET;
		if (mode == "invalid_call")
			removedReason = DXGI_ERROR_INVALID_CALL;
		if (mode == "driver_error")
			removedReason = DXGI_ERROR_DRIVER_INTERNAL_ERROR;
		primaryDevice.reason = removedReason;
		if (mode == "transition") {
			upscaling.pendingPerfModeRenderTargetRecreateEpoch = 71;
			upscaling.vrRenderScalePostMutationSerializationEpoch = 72;
			upscaling.pendingPerfModeRenderTargetRecreateRecoveryEpoch = 73;
			upscaling.vrRenderScaleUnresolvedPhysicalMutationEpoch = 74;
		}
		if (mode == "no_frame")
			globals::state = nullptr;
		if (mode == "empty_context")
			operation = nullptr;
		throwLog = mode == "log_throws";
		throwFlush = mode == "flush_throws";
		loggerAvailable = mode != "no_logger";
		if (mode == "logging_off")
			spdlog::sink.threshold = spdlog::level::off;
		if (mode == "concurrent") {
			std::barrier start(16);
			std::vector<std::thread> threads;
			for (unsigned i = 0; i < 16; ++i) {
				threads.emplace_back([&]() {
					start.arrive_and_wait();
					upscaling.MarkSubmitStageDeviceLost(originalResult, operation);
				});
			}
			for (auto& thread : threads)
				thread.join();
		} else {
			upscaling.MarkSubmitStageDeviceLost(originalResult, operation);
		}
		Require(false, "Confirmed primary device loss returned to submission");
	}
	std::printf("Device-loss case passed: %s\n", mode.c_str());
}
