#pragma once

#include "Diagnostics/ShaderPreparationDetail.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

namespace CSX::ProfilerRecording::AsyncShaderDetail
{
	inline constexpr std::size_t kMaximumEvents = 1024, kMaximumJobs = 1024;
	inline constexpr std::size_t kMaximumMetadataBytes = 64 * 1024, kMaximumQueuedBytes = 2 * 1024 * 1024;
	/** Shared wake ownership prevents dangling notifications during recorder shutdown. */
	struct Signal
	{
		std::mutex mutex;
		std::condition_variable_any wake;
	};
	struct Event
	{
		std::uint64_t id{}, task{}, generation{}, captureGeneration{};
		std::int64_t qpc{}, queuedQpc{};
		std::uint32_t thread{};
		const char* origin = "queuedCompiler";
		const char* state = "queued";
		bool queueObserved = false, hasPreparation = false;
		RuntimeDetail::ShaderPreparation preparation;
	};
	/** One bounded recording epoch; no engine objects or recorder callbacks cross worker lifetimes. */
	class Session
	{
		std::shared_ptr<Signal> signal;
		std::deque<Event> events;
		std::size_t metadataBytes{};
		std::atomic_bool active{ true }, pending{}, full{};
		std::uint64_t nextId{}, admitted{}, finished{}, dropped{}, rejected{};
		bool AtCapacity() const noexcept { return admitted - finished >= kMaximumJobs || events.size() >= kMaximumEvents; }
		void RefreshCapacity() noexcept { full.store(AtCapacity(), std::memory_order_release); }

		bool Append(Event event) noexcept
		{
			const auto bytes = RuntimeDetail::ShaderMetadataBytes(event.preparation);
			if (events.size() >= kMaximumEvents || bytes > kMaximumQueuedBytes - metadataBytes) {
				++dropped;
				return false;
			}
			try {
				events.push_back(std::move(event));
				metadataBytes += bytes;
				pending.store(true, std::memory_order_release);
				signal->wake.notify_one();
				return true;
			} catch (...) {
				++dropped;
				return false;
			}
		}

	public:
		explicit Session(std::shared_ptr<Signal> notification) : signal(std::move(notification)) {}
		bool Live() const noexcept { return RuntimeDetail::Enabled() && active.load(std::memory_order_acquire); }
		bool Pending() const noexcept { return pending.load(std::memory_order_acquire); }
		/** Recheck saturated admission under the writer lock before spending clocks or allocations. */
		bool RejectIfFull() noexcept
		{
			if (!full.load(std::memory_order_acquire))
				return false;
			std::lock_guard lock(signal->mutex);
			if (!Live())
				return true;
			if (AtCapacity()) {
				++rejected;
				return true;
			}
			RefreshCapacity();
			return false;
		}
		std::uint64_t Admit(Event event) noexcept
		{
			std::lock_guard lock(signal->mutex);
			if (!Live() || event.captureGeneration != RuntimeDetail::Buffer::generation.load(std::memory_order_acquire))
				return 0;
			if (admitted - finished >= kMaximumJobs) {
				++rejected;
				return 0;
			}
			event.id = ++nextId;
			if (!Append(std::move(event))) {
				++rejected;
				return 0;
			}
			++admitted;
			RefreshCapacity();
			return nextId;
		}
		void Publish(Event event, bool terminal = false) noexcept
		{
			std::lock_guard lock(signal->mutex);
			if (!Live() || event.captureGeneration != RuntimeDetail::Buffer::generation.load(std::memory_order_acquire))
				return;
			finished += terminal;
			Append(std::move(event));
			RefreshCapacity();
		}
		void AllocationFailed() noexcept
		{
			std::lock_guard lock(signal->mutex);
			if (Live())
				++rejected;
		}
		void Close() noexcept
		{
			std::lock_guard lock(signal->mutex);
			active.store(false, std::memory_order_release);
			signal->wake.notify_one();
		}
		/** Only the journal writer drains; producers never perform serialization or file I/O. */
		std::deque<Event> Drain()
		{
			std::deque<Event> batch;
			std::lock_guard lock(signal->mutex);
			batch.swap(events);
			metadataBytes = 0;
			RefreshCapacity();
			pending.store(false, std::memory_order_release);
			return batch;
		}
		struct Totals
		{
			std::uint64_t jobs, terminal, unfinished, droppedEvents, rejectedJobs;
		};
		Totals Counters() const noexcept
		{
			std::lock_guard lock(signal->mutex);
			return { admitted, finished, admitted - finished, dropped, rejected };
		}
	};
	inline std::atomic<std::shared_ptr<Session>> current;
	inline void Stop(const std::shared_ptr<Session>& session) noexcept
	{
		if (!session)
			return;
		session->Close();
		auto expected = session;
		current.compare_exchange_strong(expected, {}, std::memory_order_acq_rel);
	}
	inline void Stamp(Event& event) noexcept
	{
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		event.qpc = now.QuadPart;
		event.thread = GetCurrentThreadId();
	}
	/** Copies of a queued task share cancellation ownership without changing scheduler identity. */
	class Job
	{
		std::weak_ptr<Session> owner;
		Event identity;
		std::atomic_bool terminal{};
		Event MakeEvent(const char* state) const noexcept
		{
			return { .id = identity.id, .task = identity.task, .generation = identity.generation, .captureGeneration = identity.captureGeneration, .queuedQpc = identity.queuedQpc, .origin = identity.origin, .state = state, .queueObserved = identity.queueObserved };
		}

	public:
		Job(const std::shared_ptr<Session>& session, Event event) : owner(session), identity(std::move(event)) {}
		~Job() { End("cancelled"); }
		bool Live() const noexcept
		{
			if (!RuntimeDetail::Enabled() || identity.captureGeneration != RuntimeDetail::Buffer::generation.load(std::memory_order_acquire))
				return false;
			const auto session = owner.lock();
			return session && session->Live() && !terminal.load(std::memory_order_relaxed);
		}
		/** Inactive admission stops before shared-pointer loads, clocks, allocation and locking. */
		static std::shared_ptr<Job> Create(const char* origin, std::uint64_t task = 0, std::uint64_t generation = 0,
			std::int64_t queuedQpc = 0, bool queueObserved = false) noexcept
		{
			if (!RuntimeDetail::Enabled())
				return {};
			auto session = current.load(std::memory_order_acquire);
			if (!session || !session->Live() || session->RejectIfFull())
				return {};
			try {
				Event event{ .task = task, .generation = generation, .captureGeneration = RuntimeDetail::Buffer::generation.load(std::memory_order_acquire), .queuedQpc = queuedQpc, .origin = origin, .state = queueObserved ? "queued" : "observed", .queueObserved = queueObserved };
				Stamp(event);
				auto job = std::make_shared<Job>(session, event);
				job->identity.id = session->Admit(std::move(event));
				return job->identity.id ? job : nullptr;
			} catch (...) {
				session->AllocationFailed();
				return {};
			}
		}
		void Emit(const char* state, RuntimeDetail::ShaderPreparation preparation = {}, bool hasPreparation = false) noexcept
		{
			if (!Live())
				return;
			if (auto session = owner.lock()) {
				auto event = MakeEvent(state);
				event.hasPreparation = hasPreparation;
				event.preparation = std::move(preparation);
				Stamp(event);
				session->Publish(std::move(event));
			}
		}
		void End(const char* state, RuntimeDetail::ShaderPreparation preparation = {}, bool hasPreparation = false) noexcept
		{
			if (!identity.id || !Live() || terminal.exchange(true, std::memory_order_relaxed))
				return;
			if (auto session = owner.lock()) {
				auto event = MakeEvent(state);
				event.hasPreparation = hasPreparation;
				event.preparation = std::move(preparation);
				Stamp(event);
				session->Publish(std::move(event), true);
			}
		}
	};
	/** Worker wall time is journaled independently of render-frame totals and never becomes a stutter trigger. */
	template <class Clock>
	class BasicScope
	{
		std::shared_ptr<Job> job;
		RuntimeDetail::ShaderPreparation observation;
		std::optional<double> elapsed;
		using Timer = RuntimeDetail::BasicCpuPhaseTimer<Clock>;
		Timer timer;
		BasicScope* previous{};
		bool bound = false, cancelled = false;
		static inline thread_local BasicScope* active{};
		struct PhaseTimer
		{
			const BasicScope& scope;
			Timer timer;
			~PhaseTimer()
			{
				if (!scope.Live())
					timer.Cancel();
			}
		};
		void InputsFailed() noexcept
		{
			observation.metadataFailed = true;
			RuntimeDetail::ShaderPreparation metadata;
			metadata.metadataFailed = true;
			job->Emit("inputs", std::move(metadata), true);
		}

	public:
		explicit BasicScope(std::shared_ptr<Job> input) noexcept : job(std::move(input)), timer(job && job->Live() ? &elapsed : nullptr)
		{
			if (Live()) {
				previous = active;
				active = this;
				bound = true;
				job->Emit("started");
			}
		}
		BasicScope(const BasicScope&) = delete;
		BasicScope& operator=(const BasicScope&) = delete;
		~BasicScope()
		{
			if (bound)
				active = previous;
			if (!Live()) {
				timer.Cancel();
				return;
			}
			timer.Finish();
			observation.elapsedMs = elapsed.value_or(0.0);
			job->End(cancelled ? "cancelled" : observation.succeeded ? "completed" :
																	   "failed",
				std::move(observation), true);
		}
		bool Live() const noexcept { return job && job->Live(); }
		static BasicScope* Current() noexcept
		{
			if (!RuntimeDetail::Enabled())
				return nullptr;
			return active && active->Live() ? active : nullptr;
		}
		/** Capture before the compiler call so a recording stopped mid-compile still identifies its inputs. */
		void Inputs(const Util::StandaloneShaderRequest& request) noexcept
		{
			if (!Live())
				return;
			RuntimeDetail::ShaderPreparation metadata;
			metadata.flags = request.flags;
			if (!RuntimeDetail::CaptureShaderMetadata(metadata, request, kMaximumMetadataBytes))
				metadata.metadataFailed = true;
			observation.metadataFailed = metadata.metadataFailed;
			job->Emit("inputs", std::move(metadata), true);
		}
		/** Build the borrowed request only after admission, isolating diagnostic path allocation failures. */
		void InputsFrom(const std::wstring& source, std::span<const D3D_SHADER_MACRO> macros, const char* profile, std::uint32_t flags) noexcept
		{
			if (!Live())
				return;
			if (source.size() > kMaximumMetadataBytes) {
				InputsFailed();
				return;
			}
			try {
				Inputs({ .source = source, .macros = macros, .profile = profile, .flags = flags });
			} catch (...) {
				InputsFailed();
			}
		}
		template <class Function>
		static decltype(auto) Measure(BasicScope* scope, RuntimeDetail::ShaderPreparationPhase phase, Function&& function)
		{
			if (!scope || !scope->Live())
				return std::forward<Function>(function)();
			if (phase == RuntimeDetail::ShaderPreparationPhase::Compiler)
				++scope->observation.compilerCalls;
			else
				++scope->observation.consumerCalls;
			PhaseTimer phaseTimer{ *scope, Timer(&scope->observation.cpuMs[static_cast<std::size_t>(phase)], true) };
			return std::forward<Function>(function)();
		}
		void BytecodeSource(const char* source) noexcept { observation.bytecodeSource = source; }
		void ConsumerRejected() noexcept { ++observation.consumerRejections; }
		bool Finish(bool succeeded, bool wasCancelled = false) noexcept
		{
			observation.completed = true;
			observation.succeeded = succeeded && !wasCancelled;
			cancelled = wasCancelled;
			return succeeded;
		}
	};
	using Scope = BasicScope<std::chrono::steady_clock>;
}
