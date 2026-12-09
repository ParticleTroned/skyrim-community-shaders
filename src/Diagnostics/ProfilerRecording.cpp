#include "Diagnostics/ProfilerRecording.h"
#include "Utils/Statistics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace CSX::ProfilerRecording
{
	namespace
	{
		constexpr size_t kMaximumQueue = 1024, kPendingFrames = 64, kPreFrames = 120, kPostFrames = 60;
		constexpr size_t kBaselineFrames = 60, kMinimumBaselineSamples = 10;
		constexpr uint64_t kMaximumBytes = 256 * 1024 * 1024;
		using Json = nlohmann::json;
		Json Value(double value, bool valid) { return valid && std::isfinite(value) ? Json(value) : Json(nullptr); }
		template <size_t N>
		void Copy(std::array<char, N>& target, const char* source) noexcept
		{
			target.fill(0);
			if (source)
				std::copy_n(source, std::min(std::char_traits<char>::length(source), N - 1), target.begin());
		}
		struct Frame
		{
			uint64_t ordinal = 0;
			FrameContext context;
			Json cpu = Json::object(), gpu = Json::object();
			bool cpuReceived = false, resolved = false, cpuComplete = false, gpuComplete = false;
		};
		Json Deltas(const Frame& frame, const std::deque<Json>& baseline)
		{
			Json result = Json::array();
			for (const auto* domain : { "cpu", "gpu" }) {
				const auto& current = std::string_view(domain) == "cpu" ? frame.cpu : frame.gpu;
				for (const auto& [name, value] : current.items()) {
					if (!value.is_number())
						continue;
					double sum = 0;
					unsigned count = 0;
					for (const auto& previous : baseline) {
						const auto& timings = previous.at(domain);
						if (timings.contains(name) && timings[name].is_number()) {
							sum += timings[name].get<double>();
							++count;
						}
					}
					if (count >= kMinimumBaselineSamples)
						result.push_back({ { "pass", name }, { "domain", domain }, { "ms", value },
							{ "baselineMs", sum / count }, { "deltaMs", value.get<double>() - sum / count }, { "baselineSamples", count } });
				}
			}
			std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) { return left.at("deltaMs").template get<double>() > right.at("deltaMs").template get<double>(); });
			return result;
		}
	}

	Recorder::~Recorder()
	{
		Shutdown();
	}

	void Recorder::Shutdown() noexcept
	{
		std::lock_guard lifecycleLock(lifecycleMutex);
		Stop("shutdown");
		worker.request_stop();
		wake.notify_all();
		if (worker.joinable())
			worker.join();
	}

	bool Recorder::Start(const std::filesystem::path& destination, Settings options, Json header, ContextReader reader, std::function<void()> initializer)
	{
		std::lock_guard lifecycleLock(lifecycleMutex);
		if (!Finished() || !reader || !std::isfinite(options.budgetMs) || options.budgetMs < 2 || options.budgetMs > 100 ||
			!std::isfinite(options.marginMs) || options.marginMs < 0 || options.marginMs > kMaximumMarginMs)
			return false;
		if (worker.joinable())
			worker.join();
		{
			std::lock_guard lock(mutex);
			failure.fill(0);
			finishReason.fill(0);
			queue.clear();
			path = destination;
		}
		try {
			journalFinalized = false;
			incompleteCpu = incompleteGpu = 0;
			dropped = frames = incidents = bytes = 0;
			output.clear();
			output.exceptions(std::ios::failbit | std::ios::badbit);
			output.open(destination, std::ios::out | std::ios::binary | std::ios::noreplace);
			settings = options;
			contextReader = std::move(reader);
			initializeWorker = std::move(initializer);
			stopRequested = false;
			done = false;
			recording = true;
			accepting = true;
			worker = std::jthread([this, header = std::move(header)](std::stop_token stop) mutable { Run(stop, std::move(header)); });
			return true;
		} catch (const std::exception& error) {
			Fail(error.what());
			accepting = false;
			output.exceptions(std::ios::goodbit);
			if (output.is_open())
				output.close();
			done = true;
			return false;
		}
	}

	void Recorder::Fail(const char* reason) noexcept
	{
		recording = false;
		stopRequested = true;
		std::lock_guard lock(mutex);
		Copy(failure, reason);
		wake.notify_all();
	}

	void Recorder::Stop(const char* reason) noexcept
	{
		recording = false;
		if (!stopRequested.exchange(true)) {
			std::lock_guard lock(mutex);
			Copy(finishReason, reason);
		}
		wake.notify_all();
	}

	void Recorder::Submit(Packet packet) noexcept
	{
		if (!accepting.load(std::memory_order_acquire))
			return;
		try {
			std::lock_guard lock(mutex);
			if (queue.size() == kMaximumQueue) {
				++dropped;
				return;
			}
			if (!accepting.load(std::memory_order_acquire))
				return;
			queue.push_back(std::move(packet));
			wake.notify_one();
		} catch (const std::exception& error) {
			Fail(error.what());
		} catch (...) {
			Fail("Cannot queue profiler recording data");
		}
	}

	void Recorder::Boundary(uint32_t frame) noexcept
	{
		if (!WantsCapture())
			return;
		try {
			Packet packet;
			packet.frame = frame;
			packet.context = contextReader(frame);
			packet.context.frame = frame;
			Submit(std::move(packet));
		} catch (const std::exception& error) {
			Fail(error.what());
		} catch (...) {
			Fail("Cannot read recording frame context");
		}
	}

	void Recorder::SubmitTimers(Kind kind, uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool cpu, bool gpu) noexcept
	{
		if (!accepting.load(std::memory_order_acquire))
			return;
		try {
			Packet packet;
			packet.kind = kind;
			packet.frame = frame;
			packet.cpuComplete = cpu;
			packet.gpuComplete = gpu;
			packet.passes.reserve(timers.size());
			for (const auto& timer : timers) {
				if (timer.hasCpu && !Util::ProfilerTiming::IsValidSample(timer.cpuTimeMs))
					packet.cpuComplete = false;
				if (timer.hasGpu && !Util::ProfilerTiming::IsValidSample(timer.gpuTimeMs))
					packet.gpuComplete = false;
				packet.passes.push_back({ timer.name, timer.cpuTimeMs, timer.gpuTimeMs,
					cpu && timer.hasCpu, gpu && timer.hasGpu });
			}
			for (auto& pass : packet.passes) {
				pass.hasCpu &= packet.cpuComplete;
				pass.hasGpu &= packet.gpuComplete;
			}
			Submit(std::move(packet));
		} catch (const std::exception& error) {
			Fail(error.what());
		} catch (...) {
			Fail("Cannot copy recording pass timings");
		}
	}

	void Recorder::Cpu(uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool complete) noexcept
	{
		SubmitTimers(Kind::Cpu, frame, timers, complete, false);
	}
	void Recorder::Resolved(uint32_t frame, const std::vector<Profiler::TimerResult>& timers, bool cpu, bool gpu) noexcept
	{
		SubmitTimers(Kind::Resolved, frame, timers, cpu, gpu);
	}

	void Recorder::Write(const Json& record)
	{
		const auto line = record.dump(-1, ' ', false, Json::error_handler_t::replace) + '\n';
		if (bytes.load() + line.size() > kMaximumBytes)
			throw std::runtime_error("Recording reached the 256 MiB file limit");
		output.write(line.data(), static_cast<std::streamsize>(line.size()));
		bytes += line.size();
	}

	void Recorder::Run(std::stop_token stop, Json header) noexcept
	{
		try {
			if (initializeWorker)
				initializeWorker();
			header.update({ { "kind", "start" }, { "schema", "csx-profiler-incidents-v1" },
				{ "budgetMs", settings.budgetMs }, { "marginMs", settings.marginMs }, { "maximumBytes", kMaximumBytes },
				{ "detectWithinBudgetJumps", settings.detectWithinBudgetJumps },
				{ "intervalBaseline", "Median of up to 60 preceding eligible within-budget frames; requires 10 samples. A within-budget jump must exceed this median by marginMs. The baseline adapts to sustained changes." },
				{ "semantics", "Engine frame-boundary interval and instrumented D3D11 GPU/CPU pass self times. CPU includes waits. Native timing observations have independent frame IDs; no exact engine/HMD mapping is inferred. externalGpu retains latest published NR queue samples with their source IDs; snapshots can repeat or miss intermediate samples and overlap D3D11 work, so are excluded from totals and pass deltas. Pass deltas are correlations, not proof of root cause." } });
			Write(header);
			std::deque<Frame> pending;
			std::deque<Json> history, baseline;
			std::deque<double> intervals;
			uint64_t ordinal = 0, lastWritten = 0;
			size_t tail = 0;
			auto finish = std::chrono::steady_clock::time_point::max();
			const auto emit = [&](Frame frame) {
				++frames;
				if (!frame.cpuReceived || !frame.cpuComplete)
					++incompleteCpu;
				if (!frame.resolved || !frame.gpuComplete)
					++incompleteGpu;
				const bool eligible = !frame.context.loading && !frame.context.paused && !frame.context.menuOpen;
				const bool intervalValid = std::isfinite(frame.context.intervalMs) && frame.context.intervalMs > 0;
				double cpu = 0, gpu = 0;
				for (const auto& value : frame.cpu)
					if (value.is_number())
						cpu += value.get<double>();
				for (const auto& value : frame.gpu)
					if (value.is_number())
						gpu += value.get<double>();
				const bool engineOverrun = eligible && ((intervalValid && frame.context.intervalMs > settings.budgetMs + settings.marginMs) ||
														   (frame.cpuComplete && cpu > settings.budgetMs + settings.marginMs) || (frame.gpuComplete && gpu > settings.budgetMs + settings.marginMs));
				const bool overrun = engineOverrun || (eligible && frame.context.nativeOverrun);
				const bool hasIntervalBaseline = settings.detectWithinBudgetJumps && intervals.size() >= kMinimumBaselineSamples;
				const double intervalBaseline = hasIntervalBaseline ? Util::Median(std::vector<double>(intervals.begin(), intervals.end())) : 0;
				const bool withinBudgetJump = settings.detectWithinBudgetJumps && eligible && intervalValid && hasIntervalBaseline &&
				                              frame.context.intervalMs <= settings.budgetMs && frame.context.intervalMs > intervalBaseline + settings.marginMs;
				const bool detected = overrun || withinBudgetJump;
				Json record{ { "kind", "frame" }, { "ordinal", frame.ordinal }, { "engineFrame", frame.context.frame }, { "qpc", frame.context.qpc },
					{ "intervalMs", Value(frame.context.intervalMs, intervalValid) }, { "eligible", eligible }, { "overrun", overrun },
					{ "detected", detected }, { "withinBudgetJump", withinBudgetJump },
					{ "intervalBaselineMs", Value(intervalBaseline, hasIntervalBaseline) },
					{ "intervalIncreaseMs", Value(frame.context.intervalMs - intervalBaseline, intervalValid && hasIntervalBaseline) },
					{ "engineOverrun", engineOverrun }, { "nativeOverrun", frame.context.nativeOverrun },
					{ "cpuComplete", frame.cpuReceived && frame.cpuComplete }, { "gpuComplete", frame.resolved && frame.gpuComplete },
					{ "cpuSelfMs", Value(cpu, frame.cpuReceived && frame.cpuComplete) }, { "gpuSelfMs", Value(gpu, frame.resolved && frame.gpuComplete) },
					{ "cpu", frame.cpu }, { "gpu", frame.gpu }, { "cell", frame.context.cell }, { "position", frame.context.position },
					{ "loading", frame.context.loading }, { "paused", frame.context.paused }, { "menuOpen", frame.context.menuOpen },
					{ "shaderCompiling", frame.context.compiling }, { "native", frame.context.native }, { "externalGpu", frame.context.externalGpu } };
				if (detected) {
					if (!tail)
						++incidents;
					record["incident"] = incidents.load();
					record["passDeltas"] = engineOverrun || withinBudgetJump ? Deltas(frame, baseline) : Json::array();
					for (const auto& previous : history) {
						if (previous.at("ordinal").get<uint64_t>() > lastWritten) {
							Write(previous);
							lastWritten = previous.at("ordinal").get<uint64_t>();
						}
					}
					tail = kPostFrames + 1;
				}
				if (tail) {
					Write(record);
					lastWritten = frame.ordinal;
					--tail;
				}
				if (eligible && !detected && frame.cpuComplete && frame.gpuComplete) {
					baseline.push_back({ { "cpu", frame.cpu }, { "gpu", frame.gpu } });
					if (baseline.size() > kBaselineFrames)
						baseline.pop_front();
				}
				if (settings.detectWithinBudgetJumps && eligible && intervalValid && frame.context.intervalMs <= settings.budgetMs) {
					intervals.push_back(frame.context.intervalMs);
					if (intervals.size() > kBaselineFrames)
						intervals.pop_front();
				}
				if (!eligible) {
					baseline.clear();
					intervals.clear();
				}
				history.push_back(std::move(record));
				if (history.size() > kPreFrames)
					history.pop_front();
			};
			for (;;) {
				std::deque<Packet> batch;
				bool finishing = false;
				{
					std::unique_lock lock(mutex);
					if (stopRequested.load() && finish == std::chrono::steady_clock::time_point::max())
						finish = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
					wake.wait_until(lock, stop, finish, [&] { return !queue.empty() || (stopRequested.load() && finish == std::chrono::steady_clock::time_point::max()); });
					finishing = stop.stop_requested() || std::chrono::steady_clock::now() >= finish;
					if (finishing)
						accepting.store(false, std::memory_order_release);
					batch.swap(queue);
				}
				for (auto& packet : batch) {
					if (packet.kind == Kind::Boundary) {
						pending.push_back({ .ordinal = ++ordinal, .context = std::move(packet.context) });
					} else {
						const auto found = std::find_if(pending.begin(), pending.end(), [&](const auto& frame) { return frame.context.frame == packet.frame; });
						if (found == pending.end())
							continue;
						if (packet.kind == Kind::Cpu) {
							found->cpuReceived = true;
							found->cpuComplete = packet.cpuComplete;
							for (const auto& pass : packet.passes) found->cpu[pass.name] = Value(pass.cpu, pass.hasCpu);
						} else {
							found->resolved = true;
							found->gpuComplete = packet.gpuComplete;
							for (const auto& pass : packet.passes) found->gpu[pass.name] = Value(pass.gpu, pass.hasGpu);
						}
					}
					while (!pending.empty() && ((pending.front().resolved && pending.front().cpuReceived) || pending.size() > kPendingFrames)) {
						emit(std::move(pending.front()));
						pending.pop_front();
					}
				}
				if (finishing)
					break;
			}
			for (auto& frame : pending) emit(std::move(frame));
			Write({ { "kind", "stop" }, { "frames", frames.load() }, { "incidents", incidents.load() },
				{ "incompleteCpuFrames", incompleteCpu.load() }, { "incompleteGpuFrames", incompleteGpu.load() },
				{ "droppedPackets", dropped.load() }, { "reason", Status().at("finishReason") }, { "failure", Status().at("failure") } });
			output.flush();
			output.close();
			journalFinalized = true;
		} catch (const std::exception& error) {
			Fail(error.what());
		} catch (...) {
			Fail("Unknown profiler recording worker failure");
		}
		output.exceptions(std::ios::goodbit);
		if (output.is_open())
			output.close();
		recording = false;
		accepting = false;
		{
			std::lock_guard lock(mutex);
			dropped += queue.size();
			queue.clear();
		}
		done.store(true, std::memory_order_release);
	}

	Recorder::Json Recorder::Status() const
	{
		std::lock_guard lock(mutex);
		return { { "recording", WantsCapture() }, { "workerDone", Finished() }, { "finalized", journalFinalized.load() }, { "path", path.string() },
			{ "frames", frames.load() }, { "incidents", incidents.load() }, { "bytes", bytes.load() }, { "droppedPackets", dropped.load() },
			{ "incompleteCpuFrames", incompleteCpu.load() }, { "incompleteGpuFrames", incompleteGpu.load() },
			{ "failure", failure[0] ? Json(failure.data()) : Json(nullptr) }, { "finishReason", finishReason.data() } };
	}
}
