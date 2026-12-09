#pragma once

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
#include <thread>

namespace CSX::ProfilerRecording
{
	inline constexpr double kMaximumMarginMs = 5.0;
	struct FrameContext
	{
		uint32_t frame = 0, cell = 0;
		int64_t qpc = 0;
		double intervalMs = 0;
		bool loading = false, paused = false, menuOpen = false, compiling = false, nativeOverrun = false;
		std::array<float, 3> position{};
		// Native timing observations retain their own identities; mirror frames are not HMD frames.
		nlohmann::json native = nullptr;
		nlohmann::json externalGpu = nullptr;
	};

	struct Settings
	{
		double budgetMs = 1000.0 / 90.0;
		double marginMs = 0.5;
		bool detectWithinBudgetJumps = false;
	};

	/** Explicitly started, bounded incident journal using the existing profiler publications. */
	class Recorder final : public Profiler::FrameObserver
	{
	public:
		using Json = nlohmann::json;
		using ContextReader = std::function<FrameContext(uint32_t)>;
		~Recorder() override;
		bool Start(const std::filesystem::path& path, Settings settings, Json header, ContextReader reader, std::function<void()> initializeWorker = {});
		bool WantsCapture() const noexcept override { return recording.load(std::memory_order_acquire); }
		bool Finished() const noexcept override { return done.load(std::memory_order_acquire); }
		void Boundary(uint32_t frame) noexcept override;
		void Cpu(uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool complete) noexcept override;
		void Resolved(uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool cpuComplete, bool gpuComplete) noexcept override;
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
			Resolved
		};
		struct Packet
		{
			Kind kind = Kind::Boundary;
			uint32_t frame = 0;
			FrameContext context;
			std::vector<Pass> passes;
			bool cpuComplete = false, gpuComplete = false;
		};
		void Submit(Packet packet) noexcept;
		void SubmitTimers(Kind kind, uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool cpu, bool gpu) noexcept;
		void Run(std::stop_token stop, Json header) noexcept;
		void Fail(const char* reason) noexcept;
		void Write(const Json& record);

		std::atomic_bool recording{ false }, done{ true }, accepting{ false }, stopRequested{ false }, journalFinalized{ false };
		std::atomic<uint64_t> dropped{ 0 }, frames{ 0 }, incidents{ 0 }, bytes{ 0 };
		std::atomic<uint64_t> incompleteCpu{ 0 }, incompleteGpu{ 0 };
		mutable std::mutex mutex;
		std::mutex lifecycleMutex;
		std::condition_variable_any wake;
		std::deque<Packet> queue;
		std::array<char, 256> failure{}, finishReason{};
		std::filesystem::path path;
		Settings settings;
		ContextReader contextReader;
		std::function<void()> initializeWorker;
		std::ofstream output;
		std::jthread worker;
	};
}
