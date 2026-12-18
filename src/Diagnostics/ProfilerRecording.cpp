#include "Diagnostics/ProfilerRecording.h"
#include "Diagnostics/AsyncShaderDetailJson.h"
#include "Diagnostics/CubemapDetailJson.h"
#include "Diagnostics/CullingDetailJson.h"
#include "Diagnostics/EngineCpuAccountingJson.h"
#include "Diagnostics/EngineUpdateSampler.h"
#include "Diagnostics/FrameTimeJump.h"
#include "Diagnostics/GrassUploadDetailJson.h"
#include "Diagnostics/InitialBatchesDetailJson.h"
#include "Diagnostics/ProfilerJournal.h"
#include "Diagnostics/ProfilerReport.h"
#include "Diagnostics/RuntimeDetailJson.h"
#include "Diagnostics/SkylightingDetailJson.h"
#include "Diagnostics/WorldDetail.h"
#include "Utils/StringUtils.h"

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
		constexpr uint64_t kMaximumBytes = Journal::kMaximumBytes;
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
			Util::FlatFrameTiming::Sample flat;
			uint64_t flatEpoch = 0;
			bool flatReceived = false, flatAccepted = false;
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
					if (count >= kJumpBaselineMinimum)
						result.push_back({ { "pass", name }, { "domain", domain }, { "ms", value },
							{ "baselineMs", sum / count }, { "deltaMs", value.get<double>() - sum / count }, { "baselineSamples", count } });
				}
			}
			std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) { return left.at("deltaMs").template get<double>() > right.at("deltaMs").template get<double>(); });
			return result;
		}
	}

	nlohmann::json DetectionJson(const JumpObservation& observation)
	{
		return { { "baselineMs", observation.baselineMs ? Json(*observation.baselineMs) : Json(nullptr) },
			{ "increaseMs", observation.increaseMs ? Json(*observation.increaseMs) : Json(nullptr) },
			{ "baselineSamples", observation.baselineSamples }, { "jump", observation.jump ? Json(*observation.jump) : Json(nullptr) },
			{ "capExceeded", observation.capExceeded ? Json(*observation.capExceeded) : Json(nullptr) } };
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

	bool Recorder::Start(const std::filesystem::path& destination, Settings options, Json header, ContextReader reader, std::function<void()> initializer, ReportWriter writeReport)
	{
		std::lock_guard lifecycleLock(lifecycleMutex);
		const auto validThreshold = [](double value) { return std::isfinite(value) && value >= kMinimumThresholdMs && value <= kMaximumThresholdMs; };
		if (!Finished() || !reader || !validThreshold(options.cpuJumpMs) || !validThreshold(options.gpuJumpMs) ||
			!validThreshold(options.cpuCapMs) || !validThreshold(options.gpuCapMs) || !validThreshold(options.frameCpuJumpMs) || !validThreshold(options.frameGpuJumpMs) ||
			!validThreshold(options.engineCpuJumpMs) || !validThreshold(options.csxCpuJumpMs) || !validThreshold(options.csxGpuJumpMs))
			return false;
		if (worker.joinable())
			worker.join();
		{
			std::lock_guard lock(mutex);
			failure.fill(0);
			finishReason.fill(0);
			queue.clear();
			path = destination;
			reportPath.clear();
			reportError.fill(0);
			reportState = writeReport ? "pending" : "not_requested";
		}
		try {
			reportWriter = std::move(writeReport);
			journalFinalized = false;
			incompleteCpu = incompleteGpu = incompleteFlatCpu = incompleteFlatGpu = 0;
			nativeIndexGaps = nativeUnavailableFrames = engineEligibilityUnknown = 0;
			dropped = unmatchedTimings = frames = incidents = 0;
			externalGpuObserved = externalGpuDropped = 0;
			reportsCompleted = 0;
			storageStopped = false;
			journal.Open(destination);
			settings = options;
			contextReader = std::move(reader);
			initializeWorker = std::move(initializer);
			stopRequested = false;
			done = false;
			recording = true;
			accepting = true;
			WorldDetail::Start(settings.worldDetail);
			auto session = std::make_shared<AsyncShaderDetail::Session>(signal);
			shaderSession.store(session, std::memory_order_release);
			AsyncShaderDetail::current.store(std::move(session), std::memory_order_release);
			worker = std::jthread([this, header = std::move(header)](std::stop_token stop) mutable { Run(stop, std::move(header)); });
			return true;
		} catch (const std::exception& error) {
			Fail(error.what());
			accepting = false;
			journal.Close();
			GenerateReport({});
			done = true;
			return false;
		}
	}

	void Recorder::Fail(const char* reason) noexcept
	{
		recording = false;
		WorldDetail::enabled.store(false, std::memory_order_release);
		RuntimeDetail::Stop();
		AsyncShaderDetail::Stop(shaderSession.load(std::memory_order_acquire));
		GetEngineUpdateSampler().Stop();
		stopRequested = true;
		std::lock_guard lock(mutex);
		Copy(failure, reason);
		wake.notify_all();
	}

	void Recorder::Stop(const char* reason) noexcept
	{
		recording = false;
		WorldDetail::enabled.store(false, std::memory_order_release);
		RuntimeDetail::Stop();
		AsyncShaderDetail::Stop(shaderSession.load(std::memory_order_acquire));
		GetEngineUpdateSampler().Stop();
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

	void Recorder::ExternalGpu(uint64_t epoch, std::string_view name, uint32_t frame, float milliseconds) noexcept
	{
		if (!WantsCapture())
			return;
		try {
			std::lock_guard lock(mutex);
			if (!WantsCapture() || !accepting.load(std::memory_order_acquire))
				return;
			const auto completion = ++externalGpuObserved;
			if (queue.size() == kMaximumQueue) {
				++externalGpuDropped;
				++dropped;
				return;
			}
			Packet packet;
			packet.kind = Kind::ExternalGpu;
			packet.completion = completion;
			packet.externalGpu = { std::string(name), epoch, frame, milliseconds };
			queue.push_back(std::move(packet));
			wake.notify_one();
		} catch (...) {
			++externalGpuDropped;
			Fail("Cannot retain completed external GPU timing");
		}
	}

	void Recorder::Boundary(uint32_t frame) noexcept
	{
		if (!WantsCapture())
			return;
		if (WorldDetail::enabled.load(std::memory_order_acquire))
			WorldDetail::BindOwner();
		try {
			Packet packet;
			packet.frame = frame;
			packet.context = contextReader(frame);
			packet.context.grassUploads = GrassUploadDetail::Latest();
			if (packet.context.grassUploads && packet.context.grassUploads->frame != frame)
				packet.context.grassUploads.reset();
			packet.context.runtimeDetail = RuntimeDetail::Latest();
			if (packet.context.runtimeDetail && packet.context.runtimeDetail->frame != frame)
				packet.context.runtimeDetail.reset();
			packet.context.culling = CullingDetail::Latest();
			if (packet.context.culling && packet.context.culling->frame != frame)
				packet.context.culling.reset();
			if (settings.worldDetail) {
				packet.context.initialBatches = InitialBatchesDetail::Take(frame);
				packet.context.cubemap = CubemapDetail::Take(frame);
				packet.context.skylighting = SkylightingDetail::Take(frame);
			}
			nativeIndexGaps.store(packet.context.nativeIndexGaps, std::memory_order_relaxed);
			nativeUnavailableFrames.store(packet.context.nativeUnavailableFrames, std::memory_order_relaxed);
			engineEligibilityUnknown.store(packet.context.engineEligibilityUnknown, std::memory_order_relaxed);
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

	void Recorder::FlatTiming(const Util::FlatFrameTiming::Sample& sample, uint64_t epoch, bool accepted, bool update) noexcept
	{
		Packet packet;
		packet.kind = Kind::Flat;
		packet.frame = sample.frame;
		packet.flat = sample;
		packet.flatEpoch = epoch;
		packet.flatAccepted = accepted;
		packet.flatUpdate = update;
		Submit(std::move(packet));
	}

	void Recorder::Write(const Json& record)
	{
		if (!journal.Append(record, [this](const char* reason) { return Footer(reason); }) && !storageStopped) {
			storageStopped = true;
			const auto storage = journal.Status();
			Stop(storage.stopReason);
			if (!storage.error.empty())
				Fail(storage.error.c_str());
		}
	}

	void Recorder::Run(std::stop_token stop, Json header) noexcept
	{
		try {
			const auto session = shaderSession.load(std::memory_order_acquire);
			if (initializeWorker)
				initializeWorker();
			header.update({ { "kind", "start" }, { "schema", "csx-profiler-incidents-v3" },
				{ "cpuJumpMs", settings.cpuJumpMs }, { "gpuJumpMs", settings.gpuJumpMs }, { "enableCaps", settings.enableCaps },
				{ "cpuCapMs", settings.cpuCapMs }, { "gpuCapMs", settings.gpuCapMs }, { "advanced", settings.advanced }, { "worldDetail", settings.worldDetail },
				{ "externalGpuDetail", { { "version", 1 }, { "recordKind", "external_gpu" } } },
				{ "runtimeDetail", { { "version", 2 }, { "coverage", RuntimeDetail::Coverage } } },
				{ "asyncShaderDetail", { { "version", 1 }, { "coverage", AsyncShaderDetail::Coverage },
										   { "maximumQueuedEvents", AsyncShaderDetail::kMaximumEvents }, { "maximumTrackedJobs", AsyncShaderDetail::kMaximumJobs },
										   { "maximumInputBytes", AsyncShaderDetail::kMaximumMetadataBytes }, { "maximumQueuedInputBytes", AsyncShaderDetail::kMaximumQueuedBytes } } },
				{ "initialBatchesDetail", { { "version", 2 }, { "maximumCapturesPerFrame", InitialBatchesDetail::kMaximumCaptures }, { "maximumLongestBatches", InitialBatchesDetail::kMaximumLongestBatches }, { "coverage", InitialBatchesDetail::kCoverage } } },
				{ "cubemapDetail", { { "version", 3 }, { "maximumCapturesPerFrame", CubemapDetail::kMaximumCaptures },
									   { "maximumSceneRootsPerCapture", CubemapDetail::kMaximumSceneRoots }, { "coverage", CubemapDetail::kCoverage },
									   { "timestampIssueCpu", CubemapDetail::kTimestampIssueCoverage } } },
				{ "frameCpuJumpMs", settings.FrameCpuJump() }, { "frameGpuJumpMs", settings.FrameGpuJump() },
				{ "engineCpuJumpMs", settings.EngineCpuJump() }, { "csxCpuJumpMs", settings.CsxCpuJump() }, { "csxGpuJumpMs", settings.CsxGpuJump() }, { "maximumBytes", kMaximumBytes },
				{ "jumpBaseline", "Median of up to 60 preceding valid eligible samples per source and domain; at least 10 required. Includes detected samples and adapts to sustained changes." },
				{ "passDeltaBaseline", "Mean of available values in up to 60 preceding eligible frames, including detected frames. CPU and GPU validity are independent; at least 10 valid values per pass are required. Pass deltas describe the recorded engine frame and are correlations, not proof of cause; VR sources are not exactly frame-matched." },
				{ "mispresentationPolicy", "After 10 eligible observations, trigger when mispresentations increase by more than 0.5 above the median of up to 60 preceding observations; dropped frames trigger independently. Baseline adapts and resets on eligibility, timing gaps or unavailable history." },
				{ "skylightingDetail", { { "version", 2 }, { "maximumCapturesPerFrame", SkylightingDetail::kMaximumCaptures }, { "coverage", SkylightingDetail::kCoverage }, { "setupCpu", { { "maximumScopes", SkylightingSetupDetail::kMaximumScopes }, { "coverage", SkylightingSetupDetail::kCoverage } } } } },
				{ "engineCpuAccounting", { { "version", 1 }, { "enabled", settings.worldDetail && header.value("vr", false) }, { "coverage", kEngineCpuAccountingCoverage } } },
				{ "worldDetailPolicy", "Optional GPU-backed engine scopes only on the profiler frame-boundary thread, limited to 16 per engine frame. Scopes before the first boundary, on other threads or over budget are skipped; the count is cumulative. Scope names describe hook boundaries, not exclusive feature costs; other world work remains in SharedScene::World." },
				{ "worldDetailEffectsHookAvailable", WorldDetail::effectsHookAvailable.load(std::memory_order_relaxed) },
				{ "worldDetailScopes", { { "WorldDetail::InitialBatches", "Initial BSShaderAccumulator::RenderBatches call after StartDeferred; CPU batch breakdown in initialBatchesDetail" },
										   { "WorldDetail::BlendedDecals", "Engine blended-decals call" }, { "WorldDetail::Effects", "Engine accumulator effects call" },
										   { "WorldDetail::CubemapCapture", "Engine cubemap camera render call, including captures outside the world scope" },
										   { "WorldDetail::ShadowMasks", "Engine shadow-mask render call" },
										   { "SharedScene::World", "World render self time not covered by an instrumented nested scope" } } },
				{ "semantics", "Engine frame-boundary interval and instrumented D3D11 GPU/CPU pass self times. CPU includes waits. OpenVR and VR engine-update intervals have independent identities; no exact engine/HMD mapping is inferred. Flat Present CPU excludes the Present call; flat GPU covers the D3D11 timestamp interval. external_gpu records retain every observed completed queue contribution independently of incident selection. Sum gpuMs by pass, captureEpoch and source frame across all parts; completion IDs distinguish contributions, not frames. Queue/storage losses are explicit. Unresolved queries and completions after capture revocation are not retained; no GPU wait is added at stop. Contributions overlap D3D11 work and are excluded from totals and pass deltas. The legacy frame externalGpu array is empty. Pass deltas are correlations, not proof of root cause." } });
			journal.Begin(header);
			std::deque<Frame> pending;
			std::deque<Json> history, baseline;
			FrameTimeJump cpuJump, gpuJump, flatCpuJump, flatGpuJump;
			uint64_t lastFlatEpoch = 0;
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
				const auto cpuObservation = cpuJump.Observe(cpu, frame.cpuReceived && frame.cpuComplete, eligible, settings.CsxCpuJump(), settings.enableCaps, settings.cpuCapMs);
				const auto gpuObservation = gpuJump.Observe(gpu, frame.resolved && frame.gpuComplete, eligible, settings.CsxGpuJump(), settings.enableCaps, settings.gpuCapMs);
				if (frame.context.flatExpected && (!frame.flatReceived || !frame.flatAccepted || (lastFlatEpoch && lastFlatEpoch != frame.flatEpoch))) {
					flatCpuJump.Reset();
					flatGpuJump.Reset();
				}
				if (frame.flatReceived)
					lastFlatEpoch = frame.flatEpoch;
				const bool flatCpuValid = frame.context.flatExpected && frame.flatReceived && frame.flatAccepted && frame.flat.hasCpu;
				const bool flatGpuValid = frame.context.flatExpected && frame.flatReceived && frame.flatAccepted && frame.flat.resolved && frame.flat.hasGpu;
				if (frame.context.flatExpected && !flatCpuValid)
					++incompleteFlatCpu;
				if (frame.context.flatExpected && !flatGpuValid)
					++incompleteFlatGpu;
				const auto flatCpu = flatCpuJump.Observe(frame.flat.cpuMs, flatCpuValid, eligible, settings.FrameCpuJump(), settings.enableCaps, settings.cpuCapMs);
				const auto flatGpu = flatGpuJump.Observe(frame.flat.gpuMs, flatGpuValid, eligible, settings.FrameGpuJump(), settings.enableCaps, settings.gpuCapMs);
				const bool engineOverrun = cpuObservation.jump.value_or(false) || gpuObservation.jump.value_or(false) ||
				                           cpuObservation.capExceeded.value_or(false) || gpuObservation.capExceeded.value_or(false);
				const bool flatOverrun = flatCpu.jump.value_or(false) || flatGpu.jump.value_or(false) || flatCpu.capExceeded.value_or(false) || flatGpu.capExceeded.value_or(false);
				const bool overrun = engineOverrun || flatOverrun || (eligible && frame.context.nativeOverrun) || frame.context.engineOverrun;
				const bool detected = overrun;
				Json record{ { "kind", "frame" }, { "ordinal", frame.ordinal }, { "engineFrame", frame.context.frame }, { "qpc", frame.context.qpc },
					{ "intervalMs", Value(frame.context.intervalMs, intervalValid) }, { "eligible", eligible }, { "overrun", overrun },
					{ "detected", detected },
					{ "cpuBaselineMs", cpuObservation.baselineMs ? Json(*cpuObservation.baselineMs) : Json(nullptr) },
					{ "gpuBaselineMs", gpuObservation.baselineMs ? Json(*gpuObservation.baselineMs) : Json(nullptr) },
					{ "cpuIncreaseMs", cpuObservation.increaseMs ? Json(*cpuObservation.increaseMs) : Json(nullptr) },
					{ "gpuIncreaseMs", gpuObservation.increaseMs ? Json(*gpuObservation.increaseMs) : Json(nullptr) },
					{ "cpuBaselineSamples", cpuObservation.baselineSamples }, { "gpuBaselineSamples", gpuObservation.baselineSamples },
					{ "cpuJump", cpuObservation.jump ? Json(*cpuObservation.jump) : Json(nullptr) }, { "gpuJump", gpuObservation.jump ? Json(*gpuObservation.jump) : Json(nullptr) },
					{ "cpuCapExceeded", cpuObservation.capExceeded ? Json(*cpuObservation.capExceeded) : Json(nullptr) },
					{ "gpuCapExceeded", gpuObservation.capExceeded ? Json(*gpuObservation.capExceeded) : Json(nullptr) },
					{ "engineOverrun", engineOverrun }, { "nativeOverrun", frame.context.nativeOverrun }, { "engineUpdateOverrun", frame.context.engineOverrun },
					{ "cpuComplete", frame.cpuReceived && frame.cpuComplete }, { "gpuComplete", frame.resolved && frame.gpuComplete },
					{ "cpuSelfMs", Value(cpu, frame.cpuReceived && frame.cpuComplete) }, { "gpuSelfMs", Value(gpu, frame.resolved && frame.gpuComplete) },
					{ "cpu", frame.cpu }, { "gpu", frame.gpu }, { "cell", frame.context.cell }, { "position", frame.context.position },
					{ "loading", frame.context.loading }, { "paused", frame.context.paused }, { "menuOpen", frame.context.menuOpen },
					{ "shaderCompiling", frame.context.compiling }, { "native", frame.context.native }, { "engineUpdate", frame.context.engine }, { "externalGpu", frame.context.externalGpu } };
				record["worldDetailSkippedScopes"] = frame.context.worldDetailSkipped;
				record["culling"] = CullingDetail::ToJson(frame.context.culling);
				record["grassUploads"] = GrassUploadDetail::ToJson(frame.context.grassUploads);
				record["runtimeDetail"] = RuntimeDetail::ToJson(frame.context.runtimeDetail);
				if (settings.worldDetail) {
					record["initialBatchesDetail"] = InitialBatchesDetail::ToJson(frame.context.initialBatches, frame.context.frame);
					record["cubemapDetail"] = CubemapDetail::ToJson(frame.context.cubemap, frame.context.frame);
					record["skylightingDetail"] = SkylightingDetail::ToJson(frame.context.skylighting, frame.context.frame);
				}
				if (frame.context.flatExpected) {
					record["flat"] = { { "source", "accepted D3D11 Present interval" }, { "received", frame.flatReceived }, { "accepted", frame.flatAccepted },
						{ "epoch", frame.flatReceived ? Json(frame.flatEpoch) : Json(nullptr) }, { "presentId", frame.flatAccepted ? Json(frame.flat.presentId) : Json(nullptr) },
						{ "cpuMs", Value(frame.flat.cpuMs, flatCpuValid) }, { "gpuMs", Value(frame.flat.gpuMs, flatGpuValid) },
						{ "cpuDetection", DetectionJson(flatCpu) }, { "gpuDetection", DetectionJson(flatGpu) }, { "overrun", flatOverrun } };
				}
				const bool shaderPreparation = frame.context.runtimeDetail && frame.context.runtimeDetail->shaderPreparationCount > 0;
				if (detected) {
					if (!tail)
						++incidents;
					record["incident"] = incidents.load();
					record["passDeltas"] = Deltas(frame, baseline);
					record["passDeltaContext"] = "recorded engine frame; OpenVR and engine-update observations have independent identities";
					tail = kPostFrames + 1;
				}
				if (detected || shaderPreparation) {
					for (const auto& previous : history) {
						if (previous.at("ordinal").get<uint64_t>() > lastWritten) {
							Write(previous);
							lastWritten = previous.at("ordinal").get<uint64_t>();
						}
					}
				}
				if (tail || shaderPreparation) {
					Write(record);
					lastWritten = frame.ordinal;
					history.clear();
					if (tail)
						--tail;
				}
				if (eligible) {
					baseline.push_back({ { "cpu", frame.cpuReceived && frame.cpuComplete ? frame.cpu : Json::object() },
						{ "gpu", frame.resolved && frame.gpuComplete ? frame.gpu : Json::object() } });
					if (baseline.size() > kJumpBaselineFrames)
						baseline.pop_front();
				}
				if (!eligible)
					baseline.clear();
				if (frame.ordinal > lastWritten)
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
					wake.wait_until(lock, stop, finish, [&] { return !queue.empty() || session->Pending() || (stopRequested.load() && finish == std::chrono::steady_clock::time_point::max()); });
					finishing = stop.stop_requested() || std::chrono::steady_clock::now() >= finish;
					if (finishing)
						accepting.store(false, std::memory_order_release);
					batch.swap(queue);
				}
				for (const auto& event : session->Drain())
					Write(AsyncShaderDetail::ToJson(event));
				for (auto& packet : batch) {
					if (packet.kind == Kind::ExternalGpu) {
						const auto& sample = packet.externalGpu;
						Write({ { "kind", "external_gpu" }, { "completion", packet.completion }, { "pass", sample.name },
							{ "captureEpoch", sample.captureEpoch }, { "frame", sample.frameId }, { "gpuMs", sample.milliseconds },
							{ "aggregation", "sum_queue_contributions_per_source_frame" }, { "includedInPassTotals", false } });
						continue;
					}
					if (packet.kind == Kind::Boundary) {
						pending.push_back({ .ordinal = ++ordinal, .context = std::move(packet.context) });
					} else {
						const auto found = std::find_if(pending.begin(), pending.end(), [&](const auto& frame) { return frame.context.frame == packet.frame; });
						if (found == pending.end()) {
							++unmatchedTimings;
							continue;
						}
						if (packet.kind == Kind::Cpu) {
							found->cpuReceived = true;
							found->cpuComplete = packet.cpuComplete;
							for (const auto& pass : packet.passes) found->cpu[pass.name] = Value(pass.cpu, pass.hasCpu);
						} else if (packet.kind == Kind::Flat) {
							if ((!packet.flatUpdate && !found->flatReceived) || (packet.flatUpdate && found->flatReceived && found->flatAccepted && packet.flatAccepted &&
																					found->flatEpoch == packet.flatEpoch && found->flat.presentId == packet.flat.presentId)) {
								found->flat = packet.flat;
								found->flatEpoch = packet.flatEpoch;
								found->flatAccepted = packet.flatAccepted;
								found->flatReceived = true;
							}
						} else {
							found->resolved = true;
							found->gpuComplete = packet.gpuComplete;
							for (const auto& pass : packet.passes) found->gpu[pass.name] = Value(pass.gpu, pass.hasGpu);
						}
					}
					while (!pending.empty() && ((pending.front().resolved && pending.front().cpuReceived && (!pending.front().context.flatExpected || (pending.front().flatReceived && (!pending.front().flatAccepted || pending.front().flat.resolved)))) || pending.size() > kPendingFrames)) {
						emit(std::move(pending.front()));
						pending.pop_front();
					}
				}
				if (finishing)
					break;
			}
			session->Close();
			for (const auto& event : session->Drain())
				Write(AsyncShaderDetail::ToJson(event));
			for (auto& frame : pending) emit(std::move(frame));
			std::array<EngineUpdateSample, EngineUpdateSampler::kCapacity> remainingUpdates{};
			const auto unclassifiedUpdates = GetEngineUpdateSampler().DrainFinal(remainingUpdates);
			for (size_t i = 0; i < unclassifiedUpdates; ++i) {
				const auto& update = remainingUpdates[i];
				Write({ { "kind", "engine_update_unclassified" }, { "reason", "recording_stopped_before_context" },
					{ "startQpc", update.start }, { "endQpc", update.end }, { "startFrame", update.startFrame },
					{ "endFrame", update.endFrame }, { "threadId", update.thread }, { "cpuAccounting", EngineCpuAccountingJson(update, header.value("qpcFrequency", int64_t{ 0 })) } });
			}
			journal.Finish(Footer(Status().at("finishReason").get_ref<const std::string&>().c_str(), unclassifiedUpdates));
			journalFinalized = true;
		} catch (const std::exception& error) {
			Fail(error.what());
		} catch (...) {
			Fail("Unknown profiler recording worker failure");
		}
		journal.Close();
		recording = false;
		accepting = false;
		{
			std::lock_guard lock(mutex);
			dropped += queue.size();
			externalGpuDropped += std::count_if(queue.begin(), queue.end(), [](const auto& packet) { return packet.kind == Kind::ExternalGpu; });
			queue.clear();
		}
		GenerateReport(stop);
		done.store(true, std::memory_order_release);
	}

	Recorder::Json Recorder::Footer(const char* reason, uint64_t unclassifiedUpdates) const
	{
		const auto session = shaderSession.load(std::memory_order_acquire);
		const auto status = Status();
		return { { "asyncShaderDetail", AsyncShaderDetail::ToJson(session->Counters()) }, { "kind", "stop" }, { "frames", frames.load() }, { "incidents", incidents.load() },
			{ "externalGpuObserved", externalGpuObserved.load() }, { "externalGpuDropped", externalGpuDropped.load() },
			{ "incompleteCpuFrames", incompleteCpu.load() }, { "incompleteGpuFrames", incompleteGpu.load() },
			{ "incompleteFlatCpuFrames", incompleteFlatCpu.load() }, { "incompleteFlatGpuFrames", incompleteFlatGpu.load() },
			{ "droppedPackets", dropped.load() }, { "unmatchedTimingPackets", unmatchedTimings.load() }, { "nativeFrameIndexGaps", nativeIndexGaps.load() },
			{ "nativeUnavailableFrames", nativeUnavailableFrames.load() },
			{ "worldDetailSkippedScopes", WorldDetail::skippedScopes.load(std::memory_order_relaxed) },
			{ "worldDetailEffectsHookAvailable", WorldDetail::effectsHookAvailable.load(std::memory_order_relaxed) },
			{ "engineEligibilityUnknown", engineEligibilityUnknown.load() }, { "engineUpdateLost", GetEngineUpdateSampler().Lost() },
			{ "engineUpdateUndrained", unclassifiedUpdates }, { "reason", reason }, { "failure", status.at("failure") } };
	}

	void Recorder::GenerateReport(std::stop_token stop) noexcept
	{
		if (!reportWriter)
			return;
		try {
			const auto storage = journal.Status();
			if (!storage.completedParts)
				throw std::runtime_error("JSONL could not be finalized; HTML was not generated.");
			{
				std::lock_guard lock(mutex);
				reportState = "generating";
			}
			for (uint32_t part = 1; part <= storage.completedParts; ++part) {
				if (stop.stop_requested())
					throw std::runtime_error("HTML generation cancelled during shutdown; JSONL remains available.");
				if (!journal.AllowsReport(0))
					throw std::runtime_error("Free-space reserve prevents HTML generation; JSONL remains available.");
				try {
					std::ifstream input(Journal::PartPath(path, part), std::ios::binary);
					if (!input.is_open())
						throw std::runtime_error("Cannot read a finalized JSONL part for HTML generation.");
					const auto html = Report::Html(Report::Read(input, stop), stop);
					if (!journal.AllowsReport(html.size()))
						throw std::runtime_error("Free-space reserve prevents HTML generation; JSONL remains available.");
					auto destination = Journal::PartPath(path, part);
					destination.replace_extension(".html");
					reportWriter(destination, html);
					++reportsCompleted;
					std::lock_guard lock(mutex);
					if (reportPath.empty())
						reportPath = std::move(destination);
				} catch (const std::exception& error) {
					std::lock_guard lock(mutex);
					if (!reportError[0])
						Copy(reportError, error.what());
				}
			}
			std::lock_guard lock(mutex);
			if (!journalFinalized.load() && !reportError[0])
				Copy(reportError, "The last JSONL part is incomplete; only finalized parts have reports.");
			reportState = reportError[0] ? (reportsCompleted ? "partial" : "failed") : "ready";
		} catch (const std::exception& error) {
			std::lock_guard lock(mutex);
			Copy(reportError, error.what());
			reportState = reportsCompleted ? "partial" : "failed";
		} catch (...) {
			std::lock_guard lock(mutex);
			Copy(reportError, "Unknown HTML generation failure; JSONL remains available.");
			reportState = reportsCompleted ? "partial" : "failed";
		}
	}

	Recorder::Json Recorder::Status() const
	{
		std::lock_guard lock(mutex);
		const auto storage = journal.Status();
		const auto limits = journal.Limits();
		return { { "recording", WantsCapture() }, { "workerDone", Finished() }, { "finalized", journalFinalized.load() }, { "path", Util::PathToUtf8(path) },
			{ "externalGpuObserved", externalGpuObserved.load() }, { "externalGpuDropped", externalGpuDropped.load() },
			{ "reportState", reportState }, { "htmlReport", Util::PathToUtf8(reportPath) }, { "reportError", reportError[0] ? Json(reportError.data()) : Json(nullptr) },
			{ "frames", frames.load() }, { "incidents", incidents.load() }, { "bytes", storage.bytes }, { "part", storage.part }, { "partBytes", storage.partBytes }, { "completedParts", storage.completedParts },
			{ "currentPath", storage.part ? Util::PathToUtf8(Journal::PartPath(path, storage.part)) : std::string{} },
			{ "maximumPartBytes", limits.partBytes }, { "maximumParts", limits.parts }, { "maximumSessionBytes", limits.partBytes * limits.parts },
			{ "minimumFreeBytes", limits.minimumFreeBytes }, { "storageRejectedRecords", storage.rejectedRecords }, { "reportsCompleted", reportsCompleted.load() }, { "droppedPackets", dropped.load() }, { "unmatchedTimingPackets", unmatchedTimings.load() },
			{ "incompleteCpuFrames", incompleteCpu.load() }, { "incompleteGpuFrames", incompleteGpu.load() },
			{ "incompleteFlatCpuFrames", incompleteFlatCpu.load() }, { "incompleteFlatGpuFrames", incompleteFlatGpu.load() },
			{ "engineUpdateLost", GetEngineUpdateSampler().Lost() }, { "nativeFrameIndexGaps", nativeIndexGaps.load() },
			{ "nativeUnavailableFrames", nativeUnavailableFrames.load() },
			{ "worldDetailSkippedScopes", WorldDetail::skippedScopes.load(std::memory_order_relaxed) },
			{ "worldDetailEffectsHookAvailable", WorldDetail::effectsHookAvailable.load(std::memory_order_relaxed) },
			{ "engineEligibilityUnknown", engineEligibilityUnknown.load() }, { "failure", failure[0] ? Json(failure.data()) : Json(nullptr) }, { "finishReason", storage.stopReason ? storage.stopReason : finishReason.data() } };
	}
}
