#pragma once

#include "Diagnostics/AsyncShaderDetail.h"
#include "Diagnostics/CubemapDetail.h"
#include "Diagnostics/CullingDetail.h"
#include "Diagnostics/GrassUploadDetail.h"
#include "Diagnostics/InitialBatchesDetail.h"
#include "Diagnostics/ProfilerJournalWriter.h"
#include "Diagnostics/RuntimeDetail.h"
#include "Diagnostics/SkylightingDetail.h"
#include "Profiler.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string_view>
#include <thread>

namespace CSX::ProfilerRecording
{
	inline constexpr double kMinimumThresholdMs = 0.1;
	inline constexpr double kMaximumThresholdMs = 100.0;
	inline constexpr double kDefaultJumpMs = 3.0;
	inline constexpr double kDefaultCapMs = 11.6;
	struct JumpObservation;
	/** Serialize an unavailable baseline or comparison as null. */
	nlohmann::json DetectionJson(const JumpObservation& observation);
	struct FrameContext
	{
		uint32_t frame = 0, cell = 0;
		int64_t qpc = 0;
		uint64_t nativeIndexGaps = 0, nativeUnavailableFrames = 0, engineEligibilityUnknown = 0, worldDetailSkipped = 0;
		double intervalMs = 0;
		bool loading = false, paused = false, menuOpen = false, compiling = false, nativeOverrun = false, engineOverrun = false, flatExpected = false;
		std::array<float, 3> position{};
		// Native timing observations retain their own identities; mirror frames are not HMD frames.
		nlohmann::json native = nullptr;
		nlohmann::json engine = nullptr;
		nlohmann::json externalGpu = nullptr;
		InitialBatchesDetail::Frame initialBatches;
		CubemapDetail::Frame cubemap;
		SkylightingDetail::Frame skylighting;
		std::shared_ptr<const CullingDetail::Frame> culling;
		std::shared_ptr<const GrassUploadDetail::Frame> grassUploads;
		std::shared_ptr<const RuntimeDetail::Frame> runtimeDetail;
	};

	struct Settings
	{
		double cpuJumpMs = kDefaultJumpMs;
		double gpuJumpMs = kDefaultJumpMs;
		bool enableCaps = false;
		double cpuCapMs = kDefaultCapMs;
		double gpuCapMs = kDefaultCapMs;
		bool advanced = false;
		bool worldDetail = false;
		double frameCpuJumpMs = kDefaultJumpMs, frameGpuJumpMs = kDefaultJumpMs;
		double engineCpuJumpMs = kDefaultJumpMs, csxCpuJumpMs = kDefaultJumpMs, csxGpuJumpMs = kDefaultJumpMs;
		double FrameCpuJump() const { return advanced ? frameCpuJumpMs : cpuJumpMs; }
		double FrameGpuJump() const { return advanced ? frameGpuJumpMs : gpuJumpMs; }
		double EngineCpuJump() const { return advanced ? engineCpuJumpMs : cpuJumpMs; }
		double CsxCpuJump() const { return advanced ? csxCpuJumpMs : cpuJumpMs; }
		double CsxGpuJump() const { return advanced ? csxGpuJumpMs : gpuJumpMs; }
		bool operator==(const Settings&) const = default;
	};

	/** Explicitly started, bounded incident journal using the existing profiler publications. */
	class Recorder final : public Profiler::FrameObserver
	{
	public:
		using Json = nlohmann::json;
		using ContextReader = std::function<FrameContext(uint32_t)>;
		using ReportWriter = std::function<void(const std::filesystem::path&, std::string_view)>;
		explicit Recorder(Journal::StorageLimits limits = {}, Journal::Writer::SpaceReader spaceReader = {}) : journal(limits, std::move(spaceReader)) {}
		~Recorder() override;
		bool Start(const std::filesystem::path& path, Settings settings, Json header, ContextReader reader, std::function<void()> initializeWorker = {}, ReportWriter writeReport = {});
		bool WantsCapture() const noexcept override { return recording.load(std::memory_order_acquire); }
		bool Finished() const noexcept override { return done.load(std::memory_order_acquire); }
		void Boundary(uint32_t frame) noexcept override;
		void Cpu(uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool complete) noexcept override;
		void Resolved(uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool cpuComplete, bool gpuComplete) noexcept override;
		void FlatTiming(const Util::FlatFrameTiming::Sample& sample, uint64_t epoch, bool accepted, bool update) noexcept override;
		void ExternalGpu(uint64_t epoch, std::string_view name, uint32_t frame, float milliseconds) noexcept override;
		void Stop(const char* reason) noexcept override;
		/** Stops and joins the writer before engine/DLL teardown; does not access graphics state. */
		void Shutdown() noexcept;
		Json Status() const;

	private:
		struct Pass
		{
			std::string name;
			float cpu = 0, gpu = 0;
			bool hasCpu = false, hasGpu = false;
		};
		enum class Kind
		{
			Boundary,
			Cpu,
			Resolved,
			Flat,
			ExternalGpu
		};
		struct Packet
		{
			Kind kind = Kind::Boundary;
			uint32_t frame = 0;
			FrameContext context;
			Util::FlatFrameTiming::Sample flat;
			uint64_t flatEpoch = 0;
			bool flatAccepted = false, flatUpdate = false;
			Profiler::ExternalGpuSample externalGpu;
			uint64_t completion = 0;
			std::vector<Pass> passes;
			bool cpuComplete = false, gpuComplete = false;
		};
		void Submit(Packet packet) noexcept;
		void SubmitTimers(Kind kind, uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool cpu, bool gpu) noexcept;
		void Run(std::stop_token stop, Json header) noexcept;
		void GenerateReport(std::stop_token stop) noexcept;
		void Fail(const char* reason) noexcept;
		void Write(const Json& record);
		Json Footer(const char* reason, uint64_t unclassifiedUpdates = 0) const;

		std::atomic_bool recording{ false }, done{ true }, accepting{ false }, stopRequested{ false }, journalFinalized{ false };
		std::atomic<uint64_t> dropped{ 0 }, unmatchedTimings{ 0 }, frames{ 0 }, incidents{ 0 };
		std::atomic<uint64_t> externalGpuObserved{ 0 }, externalGpuDropped{ 0 };
		std::atomic<uint32_t> reportsCompleted{ 0 };
		std::atomic<uint64_t> incompleteCpu{ 0 }, incompleteGpu{ 0 }, incompleteFlatCpu{ 0 }, incompleteFlatGpu{ 0 };
		std::atomic<uint64_t> nativeIndexGaps{ 0 }, nativeUnavailableFrames{ 0 }, engineEligibilityUnknown{ 0 };
		std::shared_ptr<AsyncShaderDetail::Signal> signal = std::make_shared<AsyncShaderDetail::Signal>();
		std::mutex& mutex = signal->mutex;
		std::condition_variable_any& wake = signal->wake;
		std::atomic<std::shared_ptr<AsyncShaderDetail::Session>> shaderSession;
		std::mutex lifecycleMutex;
		std::deque<Packet> queue;
		std::array<char, 256> failure{}, finishReason{};
		std::array<char, 256> reportError{};
		const char* reportState = "not_requested";
		std::filesystem::path path;
		std::filesystem::path reportPath;
		Settings settings;
		ContextReader contextReader;
		std::function<void()> initializeWorker;
		ReportWriter reportWriter;
		Journal::Writer journal;
		bool storageStopped = false;
		std::jthread worker;
	};
}
