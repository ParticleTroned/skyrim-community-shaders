#pragma once

#include "Diagnostics/FrameDetailBuffer.h"
#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace NeuralRendering
{
	class ExecutionEvidence;
}

namespace CSX::ProfilerRecording::RuntimeDetail
{
	inline constexpr std::size_t kMaximumExecutions = 8, kMaximumShadowUploads = 4;
	enum class ShadowPhase : std::size_t
	{
		Map,
		Copy,
		Unmap,
		Bind,
		Count
	};
	inline constexpr std::array ShadowPhaseNames{ "map", "copy", "unmap", "bind" };
	struct ShadowUpload
	{
		std::uint32_t bytes{};
		std::optional<std::int32_t> mapResult;
		bool completed = false;
		std::array<std::optional<double>, static_cast<std::size_t>(ShadowPhase::Count)> cpuMs{};
	};
	inline constexpr std::size_t kMaximumShaderPreparations = 128, kMaximumShaderMetadataBytes = 256 * 1024;
	enum class ShaderPreparationPhase : std::size_t
	{
		Compiler,
		BytecodeConsumer,
		Count
	};
	inline constexpr std::array ShaderPreparationPhaseNames{ "compiler", "bytecodeConsumer" };
	struct ShaderPreparation
	{
		std::string source, profile, entryPoint, defines, inputContract;
		std::uint32_t flags{};
		std::uint64_t ordinal{}, compilerCalls{}, consumerCalls{}, consumerRejections{};
		bool completed = false, succeeded = false, metadataFailed = false;
		const char* bytecodeSource = "unavailable";
		double elapsedMs{};
		std::array<std::optional<double>, static_cast<std::size_t>(ShaderPreparationPhase::Count)> cpuMs{};
	};
	struct Frame
	{
		std::uint32_t frame{};
		std::uint64_t generation{}, otherThreadObservations{};
		std::uint32_t executionCount{}, omittedExecutions{}, allocationFailures{}, shadowUploadCount{}, omittedShadowUploads{};
		std::array<std::shared_ptr<NeuralRendering::ExecutionEvidence>, kMaximumExecutions> executions{};
		std::array<ShadowUpload, kMaximumShadowUploads> shadowUploads{};
		std::uint64_t shaderPreparationCount{}, shaderCompilerCalls{}, shaderConsumerCalls{}, shaderPreparationFailures{};
		double shaderPreparationMs{}, shaderCompilerMs{}, shaderConsumerMs{};
		std::size_t shaderMetadataBytes{};
		std::vector<ShaderPreparation> shaderPreparations;
	};
	using Buffer = FrameDetailBuffer<Frame>;
	inline std::atomic_bool sessionActive{};
	/** Attachment grants collection; stop revokes it independently of a stale frame latch. */
	inline void Start() noexcept
	{
		Buffer::SetEnabled(false);
		sessionActive.store(true, std::memory_order_release);
	}
	inline void Stop() noexcept
	{
		sessionActive.store(false, std::memory_order_release);
		Buffer::SetEnabled(false);
	}
	inline void SetEnabled(bool enabled) noexcept { Buffer::SetEnabled(enabled && sessionActive.load(std::memory_order_acquire)); }
	inline bool Enabled() noexcept { return Buffer::Enabled() && sessionActive.load(std::memory_order_acquire); }
	inline Frame* Current(std::uint32_t frame) noexcept { return Enabled() ? Buffer::Current(frame) : nullptr; }
	inline void Publish(std::uint32_t frame) noexcept
	{
		if (Enabled())
			Buffer::Publish(frame);
	}
	inline std::shared_ptr<const Frame> Latest() noexcept { return Enabled() ? Buffer::Latest() : nullptr; }

	/** Null destinations perform no clock reads; a phase includes throwing driver calls. */
	template <class Clock>
	class BasicCpuPhaseTimer
	{
		std::optional<double>* result;
		typename Clock::time_point start;
		bool accumulate;

	public:
		explicit BasicCpuPhaseTimer(std::optional<double>* destination, bool add = false) noexcept : result(destination), start(result ? Clock::now() : typename Clock::time_point{}), accumulate(add) {}
		~BasicCpuPhaseTimer() { Finish(); }
		/** Revoked observations must not read the clock when their scope unwinds. */
		void Cancel() noexcept { result = nullptr; }
		void Finish() noexcept
		{
			if (result) {
				*result = (accumulate ? result->value_or(0.0) : 0.0) + std::chrono::duration<double, std::milli>(Clock::now() - start).count();
				result = nullptr;
			}
		}
		BasicCpuPhaseTimer(const BasicCpuPhaseTimer&) = delete;
		BasicCpuPhaseTimer& operator=(const BasicCpuPhaseTimer&) = delete;
	};
	using CpuPhaseTimer = BasicCpuPhaseTimer<std::chrono::steady_clock>;

	/** The inactive specialization compiles out phase clocks and record access. */
	template <bool Detailed>
	class ShadowUploadProbe
	{
		ShadowUpload* observation = nullptr;

	public:
		ShadowUploadProbe(std::uint32_t frame, std::uint32_t bytes) noexcept
		{
			if constexpr (Detailed) {
				if (auto* pending = Current(frame)) {
					if (pending->shadowUploadCount < pending->shadowUploads.size()) {
						observation = &pending->shadowUploads[pending->shadowUploadCount++];
						observation->bytes = bytes;
					} else
						++pending->omittedShadowUploads;
				}
			}
		}
		template <class Function>
		decltype(auto) Measure(ShadowPhase phase, Function&& function)
		{
			if constexpr (Detailed) {
				CpuPhaseTimer timer(observation ? &observation->cpuMs[static_cast<std::size_t>(phase)] : nullptr);
				return std::forward<Function>(function)();
			} else
				return std::forward<Function>(function)();
		}
		void Mapped(std::int32_t result) noexcept
		{
			if constexpr (Detailed)
				if (observation)
					observation->mapResult = result;
		}
		void Finish() noexcept
		{
			if constexpr (Detailed)
				if (observation)
					observation->completed = true;
		}
	};
}
