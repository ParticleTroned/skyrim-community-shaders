#pragma once

#include "Diagnostics/RuntimeDetail.h"
#include "Utils/ShaderCompiler.h"
#include "Utils/ShaderDefines.h"
#include <algorithm>

namespace CSX::ProfilerRecording::RuntimeDetail
{
	inline std::size_t ShaderMetadataBytes(const ShaderPreparation& value) noexcept
	{
		return value.source.size() + value.profile.size() + value.entryPoint.size() + value.defines.size() + value.inputContract.size();
	}
	/** Copy borrowed compiler inputs within a raw-input budget; allocation failure is explicit. */
	inline bool CaptureShaderMetadata(ShaderPreparation& observation, const Util::StandaloneShaderRequest& request, std::size_t budget) noexcept
	{
		if (!request.profile || !request.entryPoint)
			return false;
		const auto assign = [&](std::string& destination, std::string_view text) {
			if (text.size() > budget)
				return false;
			destination.assign(text);
			budget -= text.size();
			return true;
		};
		try {
			// Native path length bounds UTF-8 conversion work before any diagnostic allocation.
			if (request.source.native().size() > budget)
				return false;
			const auto path = request.source.generic_u8string();
			if (!assign(observation.source, { reinterpret_cast<const char*>(path.data()), path.size() }) ||
				!assign(observation.profile, { request.profile, strnlen(request.profile, budget + 1) }) ||
				!assign(observation.entryPoint, { request.entryPoint, strnlen(request.entryPoint, budget + 1) }) ||
				!assign(observation.inputContract, request.inputContract))
				return false;
			auto defines = Util::ShaderDefines::SerializeBounded(request.macros, budget);
			if (!defines)
				return false;
			observation.defines = std::move(*defines);
		} catch (...) {
			observation.metadataFailed = true;
		}
		return true;
	}
	/** Capture synchronous requests, retaining slowest work on overflow without charging worker time to a frame. */
	template <class Clock>
	class BasicShaderPreparationProbe
	{
		Frame& frame;
		const std::uint32_t frameNumber;
		const std::uint64_t generation;
		const Util::StandaloneShaderRequest& request;
		ShaderPreparation observation;
		std::optional<double> elapsed;
		using Timer = BasicCpuPhaseTimer<Clock>;
		Timer timer{ &elapsed };

		bool Live() const noexcept
		{
			return Enabled() && Buffer::generation.load(std::memory_order_acquire) == generation &&
			       frame.frame == frameNumber && frame.generation == generation;
		}
		struct PhaseTimer
		{
			const BasicShaderPreparationProbe& probe;
			Timer timer;
			~PhaseTimer()
			{
				if (!probe.Live())
					timer.Cancel();
			}
		};
		bool Metadata(std::size_t budget) noexcept
		{
			const bool retained = CaptureShaderMetadata(observation, request, budget);
			frame.allocationFailures += observation.metadataFailed;
			return retained;
		}
		ShaderPreparation* SlowestReplacement() noexcept
		{
			if (frame.shaderPreparations.empty())
				return nullptr;
			auto* slot = &*std::min_element(frame.shaderPreparations.begin(), frame.shaderPreparations.end(),
				[](const auto& a, const auto& b) { return a.elapsedMs < b.elapsedMs; });
			return slot->elapsedMs < observation.elapsedMs ? slot : nullptr;
		}

	public:
		/** Construct only after recorder and owner-thread admission; inputs outlive this synchronous scope. */
		BasicShaderPreparationProbe(Frame& pending, const Util::StandaloneShaderRequest& input) noexcept :
			frame(pending), frameNumber(pending.frame), generation(pending.generation), request(input)
		{
			observation.flags = input.flags;
		}
		BasicShaderPreparationProbe(const BasicShaderPreparationProbe&) = delete;
		BasicShaderPreparationProbe& operator=(const BasicShaderPreparationProbe&) = delete;
		~BasicShaderPreparationProbe()
		{
			if (!Live()) {
				timer.Cancel();
				return;
			}
			timer.Finish();
			observation.elapsedMs = elapsed.value_or(0.0);
			observation.ordinal = ++frame.shaderPreparationCount;
			frame.shaderPreparationMs += observation.elapsedMs;
			frame.shaderCompilerCalls += observation.compilerCalls;
			frame.shaderConsumerCalls += observation.consumerCalls;
			frame.shaderPreparationFailures += !observation.succeeded;
			frame.shaderCompilerMs += observation.cpuMs[0].value_or(0.0);
			frame.shaderConsumerMs += observation.cpuMs[1].value_or(0.0);
			auto* slot = frame.shaderPreparations.size() < kMaximumShaderPreparations ? nullptr : SlowestReplacement();
			if (frame.shaderPreparations.size() == kMaximumShaderPreparations && !slot)
				return;
			const auto budget = [&](const ShaderPreparation* replaced) {
				return kMaximumShaderMetadataBytes - frame.shaderMetadataBytes + (replaced ? ShaderMetadataBytes(*replaced) : 0);
			};
			if (!Metadata(budget(slot))) {
				if (slot || !(slot = SlowestReplacement()) || !Metadata(budget(slot)))
					return;
			}
			const auto retainedBytes = frame.shaderMetadataBytes - (slot ? ShaderMetadataBytes(*slot) : 0);
			const auto newBytes = ShaderMetadataBytes(observation);
			try {
				if (slot)
					*slot = std::move(observation);
				else
					frame.shaderPreparations.push_back(std::move(observation));
				frame.shaderMetadataBytes = retainedBytes + newBytes;
			} catch (...) {
				++frame.allocationFailures;
			}
		}
		/** Null probes invoke the original callback without clock reads or diagnostic storage. */
		template <class Function>
		static decltype(auto) Measure(BasicShaderPreparationProbe* probe, ShaderPreparationPhase phase, Function&& function)
		{
			if (!probe || !probe->Live())
				return std::forward<Function>(function)();
			if (phase == ShaderPreparationPhase::Compiler)
				++probe->observation.compilerCalls;
			else
				++probe->observation.consumerCalls;
			PhaseTimer phaseTimer{ *probe, Timer(&probe->observation.cpuMs[static_cast<std::size_t>(phase)], true) };
			return std::forward<Function>(function)();
		}
		void BytecodeSource(const char* source) noexcept { observation.bytecodeSource = source; }
		void ConsumerRejected() noexcept { ++observation.consumerRejections; }
		bool Finish(bool succeeded) noexcept
		{
			observation.completed = true;
			observation.succeeded = succeeded;
			return succeeded;
		}
	};
	using ShaderPreparationProbe = BasicShaderPreparationProbe<std::chrono::steady_clock>;
}
