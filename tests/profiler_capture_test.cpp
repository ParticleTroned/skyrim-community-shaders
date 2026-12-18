#include "Diagnostics/AsyncShaderDetail.h"
#include "Diagnostics/CubemapDetail.h"
#include "Diagnostics/CubemapDetailJson.h"
#include "Diagnostics/CullingDetail.h"
#include "Diagnostics/GrassUploadDetail.h"
#include "Diagnostics/RuntimeDetail.h"
#include "GpuPass.h"
#include "Profiler.h"
#include "Utils/ResourceName.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <future>
#include <iostream>
#include <latch>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

namespace RE
{
	struct BSShader;
}
struct ID3D11VertexShader
{};
struct ID3D11HullShader
{};
struct ID3D11DomainShader
{};
#include "Features/TerrainTessellation/TerrainTessellationPipelines.h"

namespace globals
{
	Profiler* profiler = nullptr;
	struct AnnotationState
	{
		unsigned annotations = 0;
		bool DrawEventsConsumed() const { return false; }
		void BeginDrawEvent(std::string_view) { ++annotations; }
		void EndDrawEvent() { ++annotations; }
	} annotationState;
	auto* state = &annotationState;
}

#include "gpu_pass_under_test.h"

namespace
{
	std::atomic_size_t allocations{};
}

void* operator new(std::size_t size)
{
	if (void* memory = std::malloc(size ? size : 1)) {
		++allocations;
		return memory;
	}
	throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource, const char* format, ...)
	{
		if (!resource || !std::string_view(format).starts_with("Profiler::"))
			throw std::runtime_error("profiler query lacks a resource name");
	}
}

namespace
{
	using Mode = Profiler::CaptureMode;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void Near(float actual, float expected, const char* message)
	{
		Check(std::isfinite(actual) && std::abs(actual - expected) < 0.001f, message);
	}
	const Profiler::TimerResult& Find(const std::vector<Profiler::TimerResult>& results, std::string_view name)
	{
		const auto found = std::find_if(results.begin(), results.end(), [name](const auto& timer) { return timer.name == name; });
		if (found == results.end())
			throw std::runtime_error(std::string("missing timer: ") + std::string(name));
		return *found;
	}
	void Pass(Profiler& profiler, std::string_view name)
	{
		Check(profiler.BeginPass(name, false), "pass refused");
		profiler.EndPass(false);
	}
	struct Fixture
	{
		ID3D11Device device;
		ID3D11DeviceContext context;
		Profiler profiler;
		explicit Fixture(int failedQueryIndex = -1)
		{
			device.failedQueryIndex = failedQueryIndex;
			profiler.Initialize(&device, &context);
			profiler.SetUserEnabled(true);
		}
		void Arm(Mode mode)
		{
			profiler.RequestCapture(mode);
			profiler.EndFrame(0);
		}
		void Drain(uint32_t firstFrame)
		{
			for (uint32_t frame = firstFrame; frame < firstFrame + 8; ++frame)
				profiler.EndFrame(frame);
		}
	};

	void GrassUploadTiming()
	{
		namespace Grass = CSX::ProfilerRecording::GrassUploadDetail;
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		Grass::UploadProbe<true> upload(1, 4096);
		Check(f.profiler.BeginPass("GrassOptimizations::UploadRecords", false, upload.Timing()), "grass pass refused");
		upload.Submitted(4096);
		upload.Finish();
		f.profiler.EndPass(false);
		Grass::Publish(1);
		const auto retained = Grass::Latest();
		f.profiler.EndFrame(1);
		Check(retained && retained->uploads[0].timing->Read().cpuState == Util::PassTimingState::Ready &&
				  retained->uploads[0].timing->Read().gpuState == Util::PassTimingState::Pending,
			"pending GPU prevented grass CPU timing publication");
		f.context.pending = false;
		f.Drain(2);
		const auto timing = retained->uploads[0].timing->Read();
		Check(timing.capturedFrame == retained->frame && timing.gpuState == Util::PassTimingState::Ready &&
				  retained->uploads[0].submittedBytes == 4096 && !Grass::Latest(),
			"delayed grass GPU timing lost frame identity or disabled its retained evidence");
	}

	using TerrainPass = TerrainTessellationPipelines::Pass;
	constexpr std::array terrainPasses{
		std::pair{ TerrainPass::Material, "TerrainTessellation::Material" },
		std::pair{ TerrainPass::Depth, "TerrainTessellation::Depth" },
		std::pair{ TerrainPass::OffsetDepth, "TerrainTessellation::OffsetDepth" },
		std::pair{ TerrainPass::ShadowMap, "TerrainTessellation::ShadowMap" },
		std::pair{ TerrainPass::ShadowMask, "TerrainTessellation::ShadowMask" },
		std::pair{ TerrainPass::Utility, "TerrainTessellation::Utility" },
		std::pair{ TerrainPass::Decal, "TerrainTessellation::Decal" }
	};
	void TerrainDraw(TerrainPass pass, void (*duringScope)() = nullptr)
	{
		const struct
		{
			TerrainPass pass;
		} selected{ pass };
		const auto* pipeline = &selected;
#include "terrain_gpu_scope_under_test.h"
		if (duringScope)
			duringScope();
	}
	void TerrainPrepare(void (*duringScope)() = nullptr)
	{
#include "terrain_cpu_scope_under_test.h"
		if (duringScope)
			duringScope();
	}
	void CheckInactiveTerrain(Fixture& f)
	{
		const auto clock = profilerTestClock;
		const auto writes = f.context.writes, reads = f.context.reads;
		const auto queries = f.device.queryCreations;
		const auto allocated = allocations.load();
		for (unsigned call = 0; call < 10000; ++call) {
			TerrainPrepare();
			TerrainDraw(terrainPasses[call % terrainPasses.size()].first);
		}
		Check(allocations.load() == allocated, "Inactive terrain scopes allocated heap memory");
		Check(clock == profilerTestClock && writes == f.context.writes && reads == f.context.reads && queries == f.device.queryCreations,
			"Inactive terrain scopes performed clock or GPU query work");
		Check(globals::state->annotations == 0, "Inactive terrain scopes emitted annotations");
	}
	void TerrainScopeGates()
	{
		Fixture f;
		for (const bool enabled : { false, true }) {
			f.profiler.SetUserEnabled(enabled);
			for (const bool attached : { false, true }) {
				globals::profiler = attached ? &f.profiler : nullptr;
				CheckInactiveTerrain(f);
				Check(f.profiler.GetAcquiredSlots() == 0 && f.profiler.GetResults(false).empty() && globals::state->annotations == 0,
					"Inactive terrain scopes retained bookkeeping or emitted annotations");
			}
		}
		for (const auto mode : { Mode::CPU, Mode::GPU, Mode::Both }) {
			Fixture active;
			globals::profiler = &active.profiler;
			active.Arm(mode);
			const auto clock = profilerTestClock;
			const auto writes = active.context.writes;
			TerrainPrepare();
			for (const auto& [pass, name] : terrainPasses)
				TerrainDraw(pass);
			Check((profilerTestClock > clock) == (mode != Mode::GPU), "Terrain CPU gate ignored the capture mode");
			Check((active.context.writes > writes) == (mode != Mode::CPU), "Terrain GPU gate ignored the capture mode");
			active.profiler.EndFrame(1);
			active.Drain(2);
			const auto& results = active.profiler.GetResults();
			Check(results.size() == terrainPasses.size() + (mode != Mode::GPU), "Active terrain scopes did not publish their pass categories");
			for (const auto& [pass, name] : terrainPasses) {
				const auto& result = Find(results, name);
				Check(result.hasCpu == (mode != Mode::GPU) && result.hasGpu == (mode != Mode::CPU), "Terrain pass timing escaped its selected mode");
			}
			if (mode != Mode::GPU)
				Check(!Find(results, "TerrainTessellation::PrepareFrame").hasGpu, "CPU frame preparation acquired a GPU timer");
		}
		Profiler uninitialized;
		globals::profiler = &uninitialized;
		CheckInactiveTerrain(f);
		Fixture toggled;
		globals::profiler = &toggled.profiler;
		toggled.Arm(Mode::Both);
		TerrainDraw(TerrainPass::Material, [] { globals::profiler->SetUserEnabled(false); });
		CheckInactiveTerrain(toggled);
		toggled.profiler.EndFrame(1);
		toggled.Drain(2);
		Check(toggled.profiler.GetResults().empty() && !toggled.context.activeDisjointQueries,
			"Disabling profiling published cancelled terrain timing or retained an open GPU interval");
		toggled.profiler.SetUserEnabled(true);
		toggled.profiler.RequestCapture(Mode::Both);
		toggled.profiler.EndFrame(10);
		struct InterruptedScope
		{};
		try {
			TerrainDraw(TerrainPass::Depth, [] { throw InterruptedScope{}; });
		} catch (const InterruptedScope&) {}
		try {
			TerrainPrepare([] { throw InterruptedScope{}; });
		} catch (const InterruptedScope&) {}
		toggled.profiler.EndFrame(11);
		toggled.Drain(12);
		Check(Find(toggled.profiler.GetResults(), "TerrainTessellation::Depth").valid &&
				  Find(toggled.profiler.GetResults(), "TerrainTessellation::PrepareFrame").valid,
			"Re-enabled terrain scopes did not close correctly on exceptional exits");
		globals::profiler = nullptr;
	}

	void CubemapDrawObservations()
	{
		namespace Detail = CSX::ProfilerRecording::CubemapDetail;
		namespace World = CSX::ProfilerRecording::WorldDetail;
		Fixture f;
		Check(!f.profiler.HasDrawObservers(), "inactive profiler enabled draw observations");
		World::Start(true);
		World::BindOwner();
		f.Arm(Mode::Both);
		auto first = Detail::Begin(1);
		auto second = Detail::Begin(1);
		first->scopeAdmitted = second->scopeAdmitted = true;
		Check(f.profiler.SetDrawObserver(first.get()) == nullptr && f.profiler.HasDrawObservers(), "cubemap draw gate was not armed");
		Check(f.profiler.BeginPass("WorldDetail::CubemapCapture", false, first->timing), "first cubemap timer refused");
		f.profiler.ObserveDraw(6, 0, 0, false, 5);
		f.profiler.ObserveDraw(3, 0, 0, true);
		std::thread other([&] { f.profiler.ObserveDraw(3, 0, 0); });
		other.join();
		auto* previous = f.profiler.SetDrawObserver(second.get());
		Check(previous == first.get(), "nested cubemap lost its parent observer");
		Check(f.profiler.BeginPass("WorldDetail::CubemapCapture", false, second->timing), "second cubemap timer refused");
		f.profiler.ObserveDraw(3, 0, 0);
		f.profiler.EndPass(false);
		f.profiler.SetDrawObserver(previous);
		f.profiler.ObserveDraw(1, 0, 0);
		f.profiler.EndPass(false);
		f.profiler.SetDrawObserver(nullptr);
		Check(first->faceObservations[5] == 1 && first->unmappedFaceObservations == 1 && second->unmappedFaceObservations == 1,
			"face work crossed nested captures or counted compute/foreign-thread work");
		Check(!f.profiler.HasDrawObservers() && f.profiler.GetRenderTargetQueryCount() == 0, "cubemap observation retained a draw gate or allocated target queries");
		f.profiler.EndFrame(1);
		f.Drain(2);
		const auto firstTiming = first->timing->Read(), secondTiming = second->timing->Read();
		Check(firstTiming.capturedFrame == 1 && secondTiming.capturedFrame == 1 && firstTiming.captureId != secondTiming.captureId,
			"individual cubemap timing identities were merged or assigned the wrong frame");
		Check(firstTiming.cpuState == Util::PassTimingState::Ready && firstTiming.gpuState == Util::PassTimingState::Ready &&
				  secondTiming.gpuState == Util::PassTimingState::Ready,
			"cubemap CPU/GPU timings did not resolve");
		Check(first->shaderObservations[6] == 1 && first->shaderObservations[1] == 1 && first->shaderObservations[3] == 0 && second->shaderObservations[3] == 1,
			"nested, compute or foreign-thread observations contaminated a cubemap");
		Check(Detail::Take(1).count == 2, "nested captures were not retained independently");
		f.profiler.RequestRenderTargetCapture(true);
		f.profiler.EndFrame(10);
		f.profiler.SetDrawObserver(first.get());
		f.profiler.SetDrawObserver(nullptr);
		Check(f.profiler.HasDrawObservers() && f.profiler.IsRenderTargetCaptureActive(), "restoring cubemap observer disabled target profiling");
		f.profiler.RequestRenderTargetCapture(false);
		Check(!f.profiler.HasDrawObservers(), "target profiling retained the shared draw gate after stop");
		World::enabled.store(false);
	}

	void InactiveCubemapTiming()
	{
		namespace Detail = CSX::ProfilerRecording::CubemapDetail;
		namespace World = CSX::ProfilerRecording::WorldDetail;
		Fixture f;
		World::Start(false);
		const auto idle = [&] {
			const auto clocks = profilerTestCounterCalls.load();
			const auto writes = f.context.writes, reads = f.context.reads;
			const auto queries = f.device.queryCreations, requests = f.context.deviceRequests;
			const auto allocated = allocations.load();
			const auto skipped = World::skippedScopes.load();
			for (uint32_t frame = 100; frame < 1100; ++frame) {
				const auto capture = Detail::Begin(frame);
				Check(!capture, "inactive cubemap allocated retained timing");
				{
					CS_GPU_PASS_CAPTURE("WorldDetail::CubemapCapture", capture ? capture->timing : Util::PassTimingHandle{});
				}
				{
					CS_GPU_DETAIL_PASS("WorldDetail::CubemapCapture", {});
				}
				Check(Detail::Take(frame).count == 0, "inactive cubemap published retained timing");
				f.profiler.EndFrame(frame);
			}
			Check(profilerTestCounterCalls == clocks && f.context.writes == writes && f.context.reads == reads &&
					  f.device.queryCreations == queries && f.context.deviceRequests == requests && allocations == allocated &&
					  World::skippedScopes == skipped && !f.profiler.HasDrawObservers() && globals::state->annotations == 0,
				"inactive cubemap performed clock, query, allocation, observer or annotation work");
		};
		for (bool enabled : { false, true }) {
			f.profiler.SetUserEnabled(enabled);
			for (bool attached : { false, true }) {
				globals::profiler = attached ? &f.profiler : nullptr;
				idle();
			}
		}
		World::Start(true);
		World::BindOwner();
		f.Arm(Mode::Both);
		const auto capture = Detail::Begin(1);
		Check(static_cast<bool>(capture), "cubemap transition fixture failed");
		{
			CS_GPU_PASS_CAPTURE("WorldDetail::CubemapCapture", capture->timing);
		}
		f.profiler.EndFrame(1);
		Check(capture->timing->Read().timestampIssueState == Util::PassTimingState::Ready, "cubemap transition did not measure timestamps");
		World::enabled.store(false, std::memory_order_release);
		f.profiler.SetUserEnabled(false);
		f.profiler.EndFrame(2);
		idle();
		globals::profiler = nullptr;
	}

	void TimestampIssueCpu()
	{
		using State = Util::PassTimingState;
		for (bool detail : { false, true }) {
			Fixture f;
			f.Arm(Mode::Both);
			CSX::ProfilerRecording::CubemapDetail::Capture capture;
			capture.frame = 1;
			capture.scopeAdmitted = true;
			f.context.timestampIssueDelayTicks = 5;
			Check(detail ? f.profiler.BeginDetailPass("Cube", capture.timing) : f.profiler.BeginPass("Cube", false, capture.timing), "timestamp fixture refused");
			Check(capture.timing->Read().timestampIssueState == State::Pending, "open timestamp measurement not pending");
			profilerTestClock += 3;
			f.context.timestampIssueDelayTicks = 8;
			if (detail)
				f.profiler.EndDetailPass();
			else
				f.profiler.EndPass(false);
			f.context.timestampIssueDelayTicks = 0;
			const auto sample = capture.timing->Read();
			Check(sample.timestampIssueState == State::Ready && sample.gpuState == State::Pending, "timestamp CPU waited for GPU completion");
			Near(sample.timestampBeginCpuMs, 6, "opening timestamp delay lost");
			Near(sample.timestampEndCpuMs, 9, "closing timestamp delay lost");
			Near(sample.cpuInclusiveMs, 4, "timestamp calls changed the existing CPU interval");
			f.context.pending = true;
			f.profiler.EndFrame(1);
			const auto json = CSX::ProfilerRecording::CubemapDetail::TimingJson(capture);
			const auto& issue = json["timestampIssueCpu"];
			Check(issue["state"] == "ready" && issue["beginMs"] == 6 && issue["endMs"] == 9 && issue["totalMs"] == 15,
				"retained timestamp issue measurement did not serialize");
			Check(json["gpu"]["inclusiveMs"].is_null(), "pending GPU invented a duration");
			capture.frame = 2;
			const auto wrongFrame = CSX::ProfilerRecording::CubemapDetail::TimingJson(capture)["timestampIssueCpu"];
			Check(wrongFrame["totalMs"].is_null() && wrongFrame["reason"] == "frame_mismatch", "timestamp cost attached to another frame");
			capture.frame = 1;
			capture.scopeAdmitted = false;
			Check(CSX::ProfilerRecording::CubemapDetail::TimingJson(capture)["timestampIssueCpu"]["totalMs"].is_null(), "unadmitted timestamp cost serialized");
			f.context.pending = false;
			f.context.disjoint = true;
			f.Drain(2);
			Check(capture.timing->Read().gpuState == State::Failed && capture.timing->Read().timestampIssueState == State::Ready,
				"disjoint GPU discarded independent timestamp CPU evidence");
			Check(!f.context.flushingReads, "timestamp diagnostic introduced a flushing query read");
		}

		for (auto mode : { Mode::CPU, Mode::GPU, Mode::Both }) {
			Fixture f;
			f.Arm(mode);
			Pass(f.profiler, "Warmup");
			for (bool requested : { true, false, true }) {
				const auto capture = std::make_shared<Util::PassTimingCapture>(requested);
				const auto clocks = profilerTestCounterCalls.load();
				const auto writes = f.context.writes;
				Check(f.profiler.BeginPass("OptIn", false, capture), "opt-in scope refused");
				f.profiler.EndPass(false);
				const bool measured = requested && mode == Mode::Both;
				const uint64_t expectedClocks = mode == Mode::GPU ? 0 : measured ? 6 :
				                                                                   2;
				Check(profilerTestCounterCalls - clocks == expectedClocks, "unrequested timing read extra clocks");
				Check(f.context.writes - writes == (mode == Mode::CPU ? 0u : 2u), "diagnostic added GPU query commands");
				Check((capture->Read().timestampIssueState == State::Ready) == measured, "timestamp timing ignored the capture mode");
				Check(CSX::ProfilerRecording::DetailTimingJson(capture, 1, true).contains("timestampIssueCpu") == requested,
					"unrequested scopes grew timestamp diagnostic JSON");
			}
			f.profiler.EndFrame(1);
		}

		for (bool close : { false, true }) {
			Fixture f;
			f.Arm(Mode::Both);
			const auto capture = std::make_shared<Util::PassTimingCapture>(true);
			Check(f.profiler.BeginPass("Cancelled", false, capture), "cancel fixture refused");
			if (close) {
				f.profiler.EndPass(false);
				f.profiler.EndFrame(1);
			}
			f.profiler.SetUserEnabled(false);
			Check(capture->Read().timestampIssueState == (close ? State::Ready : State::Unavailable), "cancellation lost completed timing or retained an open measurement");
			const auto unwindClocks = profilerTestCounterCalls.load();
			f.profiler.EndPass(false);
			Check(profilerTestCounterCalls - unwindClocks == (close ? 0u : 1u), "cancelled scope retained timestamp diagnostic clocks");
			f.profiler.EndFrame(2);
			const auto clocks = profilerTestCounterCalls.load();
			const auto writes = f.context.writes, reads = f.context.reads;
			const auto allocated = allocations.load();
			for (uint32_t frame = 3; frame < 103; ++frame) {
				Check(!f.profiler.BeginPass("Off", false) && !f.profiler.BeginDetailPass("OffDetail", capture), "disabled diagnostic entered a scope");
				f.profiler.EndFrame(frame);
			}
			Check(profilerTestCounterCalls == clocks && f.context.writes == writes && f.context.reads == reads && allocations == allocated,
				"disabled diagnostic read clocks, touched GPU queries or allocated");
		}

		Fixture failed;
		failed.Arm(Mode::Both);
		const auto capture = std::make_shared<Util::PassTimingCapture>(true);
		profilerTestCounterFails = true;
		Check(failed.profiler.BeginPass("ClockFailure", false, capture), "clock-failure fixture refused");
		failed.profiler.EndPass(false);
		profilerTestCounterFails = false;
		failed.profiler.EndFrame(1);
		const auto issue = CSX::ProfilerRecording::DetailTimingJson(capture, 1, true)["timestampIssueCpu"];
		Check(issue["state"] == "failed" && issue["totalMs"].is_null(), "failed CPU clock fabricated timestamp timing");
	}

	void TimestampIssueCaptureReuse()
	{
		Fixture f;
		f.Arm(Mode::Both);
		const auto retained = std::make_shared<Util::PassTimingCapture>(true);
		Check(f.profiler.BeginPass("First", false, retained), "retained timestamp fixture refused");
		f.context.timestampIssueDelayTicks = 7;
		f.profiler.EndPass(false);
		f.context.timestampIssueDelayTicks = 0;
		f.profiler.EndFrame(1);
		f.Drain(2);
		const auto before = CSX::ProfilerRecording::DetailTimingJson(retained, 1, true);
		for (uint32_t frame = 20; frame < 40; ++frame) {
			f.Arm(Mode::Both);
			const auto clocks = profilerTestCounterCalls.load();
			Check(f.profiler.BeginPass("Reused", false, retained), "reused handle blocked ordinary profiling");
			f.profiler.EndPass(false);
			Check(profilerTestCounterCalls - clocks == 2, "claimed handle restarted timestamp CPU timing");
			f.profiler.EndFrame(frame);
		}
		f.Drain(40);
		Check(CSX::ProfilerRecording::DetailTimingJson(retained, 1, true) == before, "query-ring reuse overwrote retained timestamp evidence");
	}

	void DrawObserverLifetime()
	{
		using namespace CSX::ProfilerRecording;
		Fixture f;
		WorldDetail::Start(true);
		WorldDetail::BindOwner();
		f.Arm(Mode::Both);
		auto outer = CubemapDetail::Begin(1);
		auto inner = CubemapDetail::Begin(1);
		{
			const Profiler::ScopedDrawObserver observe(&f.profiler, outer.get());
			try {
				const Profiler::ScopedDrawObserver nested(&f.profiler, inner.get());
				f.profiler.ObserveDraw(3, 0, 0);
				throw std::runtime_error("test unwind");
			} catch (const std::runtime_error&) {}
			f.profiler.ObserveDraw(6, 0, 0);
			{
				const Profiler::ScopedDrawObserver omitted(&f.profiler, nullptr);
				f.profiler.ObserveDraw(1, 0, 0);
			}
			Check(outer->shaderObservations[6] == 1 && outer->shaderObservations[1] == 0 && inner->shaderObservations[3] == 1,
				"unwinding or omitted nested work contaminated parent observations");
			f.profiler.SetUserEnabled(false);
			Check(!f.profiler.HasDrawObservers(), "disabling profiling left the draw gate open during an active scope");
			f.profiler.EndFrame(1);
			f.profiler.ObserveDraw(6, 0, 0);
			Check(!f.profiler.HasDrawObservers() && outer->shaderObservations[6] == 1,
				"frame latching re-enabled a disabled observer");
		}
		Check(!f.profiler.HasDrawObservers(), "observer restoration re-enabled disabled profiling");
		WorldDetail::enabled.store(false);
	}

	struct RecordingObserver : Profiler::FrameObserver
	{
		bool active = true, finished = false;
		std::vector<uint32_t> cpuFrames, gpuFrames;
		std::vector<Profiler::ExternalGpuSample> external;
		std::vector<bool> cpuQuality, gpuQuality;
		bool WantsCapture() const noexcept override { return active; }
		bool Finished() const noexcept override { return finished; }
		void Boundary(uint32_t) noexcept override {}
		void Cpu(uint32_t frame, const std::vector<Profiler::TimerResult>&, bool valid) noexcept override
		{
			cpuFrames.push_back(frame);
			cpuQuality.push_back(valid);
		}
		void Resolved(uint32_t frame, const std::vector<Profiler::TimerResult>&, bool, bool valid) noexcept override
		{
			gpuFrames.push_back(frame);
			gpuQuality.push_back(valid);
		}
		void ExternalGpu(uint64_t epoch, std::string_view name, uint32_t frame, float ms) noexcept override
		{
			external.push_back({ std::string(name), epoch, frame, ms });
		}
		void Stop(const char*) noexcept override
		{
			active = false;
			finished = true;
		}
	};

	struct ShaderClock
	{
		using time_point = std::chrono::steady_clock::time_point;
		static inline unsigned reads = 0;
		static time_point now() noexcept
		{
			++reads;
			return {};
		}
	};
	void ShaderRecordingAdmission()
	{
		namespace Async = CSX::ProfilerRecording::AsyncShaderDetail;
		namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
		using Scope = Async::BasicScope<ShaderClock>;
		Fixture f;
		RecordingObserver observer;
		auto session = std::make_shared<Async::Session>(std::make_shared<Async::Signal>());
		Async::current.store(session);
		const auto inactive = [&] {
			const auto qpc = profilerTestClock;
			const auto phases = ShaderClock::reads;
			Check(!Async::Job::Create("standalone") && !Scope::Current(), "inactive shader diagnostics admitted work");
			{
				Scope empty(nullptr);
				Check(Scope::Measure(&empty, Detail::ShaderPreparationPhase::Compiler, [] { return 7; }) == 7, "inactive callback changed");
			}
			Check(profilerTestClock == qpc && ShaderClock::reads == phases && !session->Pending(), "inactive shader diagnostics read clocks or queued data");
		};
		f.profiler.SetUserEnabled(false);
		inactive();
		f.profiler.SetUserEnabled(true);
		f.Arm(Mode::Both);
		inactive();
		Check(f.profiler.SetFrameObserver(&observer), "shader recording attachment failed");
		f.profiler.EndFrame(1);
		{
			Scope work(Async::Job::Create("standalone"));
			Check(work.Live() && Scope::Current() == &work, "shader recording was not active with both gates enabled");
			const auto phases = ShaderClock::reads;
			Scope::Measure(&work, Detail::ShaderPreparationPhase::Compiler, [&] {
				Detail::SetEnabled(false);
				Detail::SetEnabled(true);
				Check(!work.Live() && !Scope::Current(), "old shader probe revived in a new capture generation");
			});
			Check(ShaderClock::reads == phases + 1, "revoked phase read its end clock");
			work.Finish(true);
		}
		auto events = session->Drain();
		Check(events.size() == 2 && session->Counters().unfinished == 1, "revoked work fabricated completion");
		session->Publish(std::move(events.back()), true);
		Check(!session->Pending() && session->Counters().terminal == 0, "late publication crossed capture generations");
		f.profiler.SetUserEnabled(false);
		inactive();
		f.profiler.SetUserEnabled(true);
		f.Arm(Mode::Both);
		inactive();
		Async::Stop(session);
	}

	void BackgroundRecording()
	{
		RecordingObserver observer;
		Fixture f;
		const auto idleWrites = f.context.writes, idleReads = f.context.reads;
		const auto idleClock = profilerTestClock;
		for (uint32_t frame = 0; frame < 10; ++frame) {
			Check(!f.profiler.BeginPass("Dormant", false), "disabled recording requested pass work");
			f.profiler.EndFrame(frame);
		}
		Check(f.context.writes == idleWrites && f.context.reads == idleReads, "disabled recording issued GPU queries");
		Check(profilerTestClock == idleClock, "disabled recording read the performance clock");
		Check(!CSX::ProfilerRecording::CullingDetail::Enabled() && !CSX::ProfilerRecording::CullingDetail::Latest(), "Idle profiling must not admit culling diagnostics");
		Check(!CSX::ProfilerRecording::GrassUploadDetail::Enabled() && !CSX::ProfilerRecording::GrassUploadDetail::Latest(), "Idle profiling must not admit grass diagnostics");
		Check(!CSX::ProfilerRecording::RuntimeDetail::Enabled() && !CSX::ProfilerRecording::RuntimeDetail::Latest(), "Idle profiling admitted runtime diagnostics");
		Check(f.profiler.SetFrameObserver(&observer), "recording admission failed");
		uint64_t bounded = 0;
		Check(!f.profiler.StartBoundedCapture(3, false, bounded), "bounded capture interrupted recording");
		f.profiler.EndFrame(10);
		Check(CSX::ProfilerRecording::CullingDetail::Enabled(), "Background recording must admit culling diagnostics without an open profiler table");
		Check(CSX::ProfilerRecording::GrassUploadDetail::Enabled(), "Background recording must admit grass diagnostics without an open profiler table");
		Check(CSX::ProfilerRecording::RuntimeDetail::Enabled(), "Background recording did not admit runtime diagnostics");
		for (uint32_t frame = 11; frame <= 13; ++frame) {
			Pass(f.profiler, "Recorded");
			f.profiler.EndFrame(frame);
		}
		f.context.pending = true;
		Pass(f.profiler, "Recorded");
		f.profiler.EndFrame(14);
		Check(!observer.cpuFrames.empty() && observer.cpuFrames.back() == 14, "CPU publication waited for GPU");
		Check(observer.gpuFrames.empty(), "pending GPU produced fabricated results");
		f.context.pending = false;
		observer.active = false;
		f.Drain(15);
		Check(!observer.gpuFrames.empty() && observer.gpuFrames.front() == 11, "delayed GPU lost its source frame");
		Check(observer.gpuQuality.front(), "valid GPU result was lost");
		observer.finished = true;
		f.profiler.EndFrame(24);
		Check(!f.profiler.HasFrameObserver(), "finished recording remained attached");
		const auto writes = f.context.writes, reads = f.context.reads;
		f.Drain(25);
		Check(f.context.writes == writes && f.context.reads == reads, "stopped recording retained GPU work");
		Check(!CSX::ProfilerRecording::GrassUploadDetail::Enabled() && !CSX::ProfilerRecording::GrassUploadDetail::Latest(), "Stopped recording retained grass diagnostics");
		Check(!CSX::ProfilerRecording::RuntimeDetail::Enabled() && !CSX::ProfilerRecording::RuntimeDetail::Latest(), "Stopped recording retained runtime diagnostics");
		Check(f.profiler.StartBoundedCapture(1, false, bounded), "recording did not release ownership");
		Check(!f.profiler.SetFrameObserver(&observer), "recording interrupted a bounded capture");
	}

	void RecordingQualityAndOwnership()
	{
		RecordingObserver first, second;
		Fixture f;
		Check(f.profiler.SetFrameObserver(&first), "first observer refused");
		Check(!f.profiler.SetFrameObserver(&second) && f.profiler.IsFrameObserver(&first), "another owner replaced the recorder");
		f.profiler.EndFrame(0);
		Pass(f.profiler, "Invalid::Gpu");
		f.profiler.EndFrame(1);
		f.context.disjoint = true;
		first.active = false;
		f.Drain(2);
		Check(!first.gpuQuality.empty() && !first.gpuQuality.front(), "invalid GPU timing was reported as complete");
		f.profiler.ClearTimers();
		Check(first.finished && !f.profiler.HasFrameObserver(), "history reset kept stale recording ownership");
		Check(f.profiler.SetFrameObserver(&second), "owner could not restart");
		f.profiler.SetUserEnabled(false);
		Check(second.finished && !f.profiler.HasFrameObserver(), "profiler disable left recorder active");
	}

	void RecordingCpuQuality()
	{
		RecordingObserver observer;
		Fixture f;
		Check(f.profiler.SetFrameObserver(&observer), "CPU quality observer refused");
		f.profiler.EndFrame(0);
		Check(f.profiler.BeginCpuPass("Invalid::Cpu"), "CPU scope refused");
		profilerTestClock += 2000;
		f.profiler.EndCpuPass();
		f.profiler.EndFrame(1);
		Check(!observer.cpuQuality.back(), "discarded invalid CPU duration looked complete");
		Pass(f.profiler, "Valid");
		f.profiler.EndFrame(2);
		Check(observer.cpuQuality.back(), "invalid CPU state leaked into a later frame");
		Check(f.profiler.BeginPass("Unfinished", false), "GPU-backed scope refused");
		f.profiler.EndFrame(3);
		Check(!observer.cpuQuality.back(), "unfinished GPU-backed CPU scope looked complete");
		f.profiler.Release();
	}

	void RecordingProfilerRestoration()
	{
		RecordingObserver observer, existingProfiler;
		Fixture f;
		f.profiler.SetUserEnabled(false);
		Check(!f.profiler.SetFrameObserver(&observer), "recording enabled profiling without ownership consent");
		Check(f.profiler.SetFrameObserver(&observer, true) && f.profiler.IsUserEnabled(), "recording did not activate owned profiling");
		auto* immediate = CSX::ProfilerRecording::RuntimeDetail::Current(0);
		Check(immediate != nullptr, "recording deferred shader admission until a later frame");
		immediate->shaderPreparationCount = 1;
		f.profiler.EndFrame(0);
		const auto initial = CSX::ProfilerRecording::RuntimeDetail::Latest();
		Check(initial && initial->frame == 0 && initial->shaderPreparationCount == 1,
			"first frame latch discarded shader events recorded immediately after Enable");
		Pass(f.profiler, "Owned");
		f.profiler.EndFrame(1);
		observer.active = false;
		f.Drain(2);
		observer.finished = true;
		f.profiler.EndFrame(10);
		Check(!f.profiler.IsUserEnabled() && !f.profiler.HasFrameObserver(), "recording left its owned profiling enabled");
		f.Drain(11);
		const auto clock = profilerTestClock;
		const auto reads = f.context.reads, writes = f.context.writes;
		for (uint32_t frame = 20; frame < 30; ++frame) {
			Check(!f.profiler.BeginPass("Off", false), "stopped recording captured a pass");
			f.profiler.EndFrame(frame);
		}
		Check(clock == profilerTestClock && reads == f.context.reads && writes == f.context.writes, "stopped recording retained clock/query work");
		f.profiler.SetUserEnabled(true);
		Check(f.profiler.SetFrameObserver(&existingProfiler, true), "existing profiler observer refused");
		f.profiler.EndFrame(30);
		Check(CSX::ProfilerRecording::RuntimeDetail::Enabled(), "observer did not enable runtime details");
		f.profiler.SetFrameObserver(nullptr);
		Check(!CSX::ProfilerRecording::RuntimeDetail::Enabled(), "detachment left runtime details enabled");
		Check(f.profiler.IsUserEnabled(), "recording disabled independently enabled profiling");
		f.Arm(Mode::Both);
		Check(!CSX::ProfilerRecording::RuntimeDetail::Enabled(), "ordinary profiling enabled recording-only details");
	}

	void ExternalGpuCaptureIsolation()
	{
		Fixture f;
		Check(f.profiler.GetGpuCaptureEpoch() == 0, "idle profiler enables external queries");
		f.Arm(Mode::CPU);
		Check(f.profiler.GetGpuCaptureEpoch() == 0, "CPU-only capture enables external queries");
		f.Arm(Mode::GPU);
		const auto epoch = f.profiler.GetGpuCaptureEpoch();
		Check(epoch != 0, "GPU capture lacks an external token");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 10, 1.5f), "external sample refused");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 10, 2.5f), "second-eye sample refused");
		Check(f.profiler.GetExternalGpuTimings().empty(), "unfinished stereo frame entered the displayed history");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 11, 0), "measured zero was dropped");
		auto snapshot = f.profiler.GetExternalGpuTimings();
		const auto samples = f.profiler.GetExternalGpuSamples();
		Check(samples.size() == 1 && samples[0].name == "NeuralRendering::Inference" && samples[0].captureEpoch == epoch &&
				  samples[0].frameId == 10 && samples[0].milliseconds == 4.0f,
			"latest external sample lost its value, source frame or epoch");
		Check(snapshot.size() == 1 && snapshot[0].history.count == 1, "two eyes produced two frame samples");
		Near(snapshot[0].history.lastMs, 4, "per-frame inference did not sum both eyes");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 9, 3), "older completion replaced a later frame");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 11, -1), "invalid timing entered history");
		Check(f.profiler.GetResults().empty() && f.profiler.GetTotalTimeMs() == 0, "external GPU time double-counted D3D11 totals");
		f.Arm(Mode::Both);
		Check(f.profiler.GetGpuCaptureEpoch() == epoch, "continuous GPU capture invalidated pending samples");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 12, 1), "frame advance refused");
		Check(f.profiler.GetExternalGpuTimings()[0].history.count == 2 && f.profiler.GetExternalGpuTimings()[0].history.lastMs == 0, "completed zero timing disappeared");
		Near(snapshot[0].history.lastMs, 4, "external publication mutated a retained UI snapshot");
		f.profiler.SetUserEnabled(false);
		Check(f.profiler.GetGpuCaptureEpoch() == 0 && !f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 12, 2), "disabled profiler accepted a pending readback");
		f.profiler.SetUserEnabled(true);
		f.Arm(Mode::GPU);
		const auto resumedEpoch = f.profiler.GetGpuCaptureEpoch();
		Check(resumedEpoch && resumedEpoch != epoch && f.profiler.GetExternalGpuTimings().empty(), "new capture reused stale external history");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 12, 2), "previous session contaminated resumed capture");
		f.profiler.ClearTimers();
		Check(f.profiler.GetGpuCaptureEpoch() != resumedEpoch && !f.profiler.PublishExternalGpuTiming(resumedEpoch, "NeuralRendering::Inference", 13, 2), "clear admitted old pending timings");
		f.Arm(Mode::CPU);
		Check(f.profiler.GetGpuCaptureEpoch() == 0, "GPU-to-CPU mode transition retained external acquisition");
		f.profiler.Release();
		Check(f.profiler.GetGpuCaptureEpoch() == 0 && f.profiler.GetExternalGpuTimings().empty(), "release retained external history or acquisition");
	}

	void ExternalGpuRecordingCompletions()
	{
		Fixture f;
		RecordingObserver observer;
		f.Arm(Mode::Both);
		const auto previousEpoch = f.profiler.GetGpuCaptureEpoch();
		Check(f.profiler.SetFrameObserver(&observer), "completion observer refused");
		f.Arm(Mode::Both);
		const auto epoch = f.profiler.GetGpuCaptureEpoch();
		Check(epoch != previousEpoch && !f.profiler.PublishExternalGpuTiming(previousEpoch, "Inference", 1, 1), "pre-recording readback entered journal");
		for (uint32_t frame = 1; frame <= 30; ++frame)
			Check(f.profiler.PublishExternalGpuTiming(epoch, "Inference", frame, 1), "completion refused");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "Inference", 30, 2), "same-frame contribution refused");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "Inference", 5, 3), "late sample replaced displayed latest frame");
		Check(observer.external.size() == 32 && observer.external.back().frameId == 5, "journal lost intermediate, same-frame or late completions");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "Inference", 31, 0), "completed zero refused");
		Check(observer.external.back().milliseconds == 0 && observer.external.back().captureEpoch == epoch, "completion lost zero or epoch");
		Check(!f.profiler.PublishExternalGpuTiming(epoch + 1, "Inference", 32, 1), "old epoch admitted");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "Inference", 32, -1), "invalid value admitted");
		Check(observer.external.size() == 33, "invalid completion reached journal");
		observer.active = false;
		f.profiler.PublishExternalGpuTiming(epoch, "Inference", 32, 1);
		Check(observer.external.size() == 33, "stopped recording accepted completion");
		f.profiler.SetFrameObserver(nullptr);
		f.profiler.PublishExternalGpuTiming(epoch, "Inference", 33, 1);
		Check(observer.external.size() == 33, "detached observer was called");
		f.profiler.SetUserEnabled(false);
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "Inference", 34, 1), "inactive profiler published completion");
	}
	void ExternalGpuObserverLifetime()
	{
		struct BlockingObserver final : RecordingObserver
		{
			std::latch entered{ 1 }, release{ 1 };
			std::atomic_bool completed{ false };
			bool stoppedEarly = false;
			void ExternalGpu(uint64_t, std::string_view, uint32_t, float) noexcept override
			{
				entered.count_down();
				release.wait();
				completed = true;
			}
			void Stop(const char* reason) noexcept override
			{
				stoppedEarly = !completed;
				RecordingObserver::Stop(reason);
			}
		};
		Fixture f;
		BlockingObserver observer;
		f.Arm(Mode::Both);
		Check(f.profiler.SetFrameObserver(&observer), "blocking observer refused");
		std::jthread producer([&] { f.profiler.PublishExternalGpuTiming(f.profiler.GetGpuCaptureEpoch(), "Inference", 1, 1); });
		observer.entered.wait();
		auto detached = std::async(std::launch::async, [&] { return f.profiler.SetFrameObserver(nullptr); });
		const auto waiting = detached.wait_for(std::chrono::milliseconds(20));
		observer.release.count_down();
		const auto result = detached.get();
		producer.join();
		Check(waiting == std::future_status::timeout && result && observer.finished && !observer.stoppedEarly,
			"detachment did not protect the in-flight external GPU consumer");
	}
	void RetainedEvidenceModes()
	{
		using State = Util::PassTimingState;
		for (const auto mode : { Mode::CPU, Mode::GPU, Mode::Both }) {
			Fixture f;
			f.Arm(mode);
			const auto pass = std::make_shared<Util::PassTimingCapture>();
			const auto detail = std::make_shared<Util::PassTimingCapture>();
			const auto clock = profilerTestClock;
			Check(f.profiler.BeginPass("Retained::Pass", false, pass), "retained pass refused");
			const bool detailStarted = f.profiler.BeginDetailPass("Retained::Detail", detail);
			Check(detailStarted == (mode != Mode::CPU), "detail capture ignored source selection");
			if (detailStarted)
				f.profiler.EndDetailPass();
			f.profiler.EndPass(false);
			f.profiler.EndFrame(1);
			f.Drain(2);
			for (const auto& capture : { pass, detail }) {
				const auto sample = capture->Read();
				Check(sample.cpuState == (mode == Mode::Both ? State::Ready : State::Unavailable), "CPU evidence ignored capture mode");
				Check(sample.gpuState == (mode == Mode::CPU ? State::Unavailable : State::Ready), "GPU evidence ignored capture mode");
				if (mode != Mode::CPU)
					Check(sample.capturedFrame == 1, "retained sample lost frame identity");
			}
			if (mode == Mode::GPU)
				Check(profilerTestClock == clock, "GPU-only retained capture sampled CPU clock");
		}
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		for (unsigned frame = 1; frame <= 4; ++frame) {
			const auto capture = std::make_shared<Util::PassTimingCapture>();
			Check(f.profiler.BeginPass("Fallback::Retained", false, capture), "CPU fallback refused");
			f.profiler.EndPass(false);
			f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
			if (frame == 4) {
				Check(capture->Read().gpuState == State::Unavailable, "fallback left GPU evidence pending");
				Check(capture->Read().cpuState == State::Unavailable, "fallback falsely retained a query sample");
				Check(f.profiler.GetCapturedCpuFrameCount() == frame, "fallback blocked independent CPU publication");
			}
		}
	}

	void InactiveCaptureEvidence()
	{
		namespace Grass = CSX::ProfilerRecording::GrassUploadDetail;
		Fixture f;
		for (const bool enabled : { false, true }) {
			f.profiler.SetUserEnabled(enabled);
			const auto capture = std::make_shared<Util::PassTimingCapture>();
			const auto clock = profilerTestClock;
			const auto writes = f.context.writes, reads = f.context.reads;
			Check(!f.profiler.BeginPass("Inactive", false, capture), "inactive capture entered the profiler");
			const auto sample = capture->Read();
			Check(sample.cpuState == Util::PassTimingState::Unavailable && sample.gpuState == Util::PassTimingState::Unavailable,
				"inactive capture retained pending evidence");
			Check(std::string_view(sample.cpuReason) == (enabled ? "capture_inactive" : "profiler_disabled"),
				"inactive gate lost explicit capture availability");
			Check(profilerTestClock == clock && f.context.writes == writes && f.context.reads == reads,
				"inactive evidence sampled clocks or GPU queries");
			Grass::UploadProbe<true> upload(1, 4096);
			Check(!Grass::Enabled() && !upload.Timing(), "inactive capture allocated grass timing evidence");
			Grass::Publish(1);
			Check(!Grass::Latest(), "inactive capture published grass metadata");
		}
		f.Arm(Mode::Both);
		Check(Grass::Enabled(), "active capture did not admit grass diagnostics");
		f.profiler.SetUserEnabled(false);
		Check(!Grass::Enabled() && !Grass::Latest(), "profiler disable failed to revoke grass diagnostics immediately");
		f.profiler.RequestCapture();
		f.profiler.EndFrame(2);
		Check(!Grass::Enabled(), "pending request reactivated disabled grass diagnostics");
	}

	void QueryAllocationFailure()
	{
		for (const auto mode : { Mode::CPU, Mode::GPU, Mode::Both }) {
			// Allocation order is frame query, then begin/end for each scope.
			for (int failedQuery = 0; failedQuery < 5; ++failedQuery) {
				Fixture f(failedQuery);
				f.Arm(mode);
				const auto clock = profilerTestClock;
				const bool nested = failedQuery >= 3;
				if (nested)
					Check(f.profiler.BeginPass("Parent::Healthy", false), "healthy parent refused");
				const bool acquired = f.profiler.BeginPass("Child::MissingQuery", false);
				Check(acquired == (mode != Mode::GPU), "query failure ignored capture mode");
				if (acquired)
					f.profiler.EndPass(false);
				if (nested)
					f.profiler.EndPass(false);
				f.profiler.EndFrame(1);
				if (mode == Mode::GPU) {
					Check(profilerTestClock == clock, "GPU-only query failure sampled CPU clock");
					Check(f.profiler.GetCpuPublicationCount() == 0, "GPU-only failure published CPU timing");
				} else {
					Check(f.profiler.GetCapturedCpuFrameCount() == 1 && f.profiler.GetCpuPublicationCount() == 1, "query failure delayed CPU publication");
					Near(Find(f.profiler.GetImmediateCpuResults(), "Child::MissingQuery").cpuTimeMs, 1, "query failure lost CPU fallback");
					Near(f.profiler.GetImmediateCpuTotalTimeMs(), nested ? 3.0f : 1.0f, "query failure corrupted CPU nesting");
				}
				if (mode == Mode::CPU || failedQuery == 0)
					Check(f.context.writes == 0, "unavailable GPU frame issued query writes");
				f.Drain(2);
				for (const auto& timer : f.profiler.GetResults()) {
					if (timer.name == "Child::MissingQuery")
						Check(!timer.hasGpu && !timer.activeGpu && timer.historyCount == 0, "missing query fabricated a GPU sample");
				}
				if (nested && mode != Mode::CPU)
					Check(Find(f.profiler.GetResults(), "Parent::Healthy").hasGpu, "failed child discarded healthy parent GPU timing");

				f.device.failedQueryIndex = -1;
				f.device.queryCreations = 0;
				f.profiler.Initialize(&f.device, &f.context);
				f.Arm(Mode::Both);
				Pass(f.profiler, "Recovered::Pass");
				f.profiler.EndFrame(1);
				f.Drain(2);
				const auto& recovered = Find(f.profiler.GetResults(), "Recovered::Pass");
				Check(recovered.hasCpu && recovered.hasGpu, "device reinitialization did not recover timing");
			}
		}
	}

	void CpuOnlyAndModeSwitch()
	{
		Fixture f;
		f.Arm(Mode::CPU);
		Check(f.profiler.BeginPass("Root::Outer", false), "CPU-only GPU scope refused");
		Check(f.profiler.BeginCpuPass("Root::Child"), "CPU child refused");
		profilerTestClock += 5;
		f.profiler.EndCpuPass();
		f.profiler.EndPass(false);
		f.profiler.RequestCapture(Mode::CPU);
		f.profiler.EndFrame(1);
		const auto& root = Find(f.profiler.GetImmediateCpuResults(), "Root::Outer");
		const auto& child = Find(f.profiler.GetImmediateCpuResults(), "Root::Child");
		Near(root.cpuTimeMs + child.cpuTimeMs, root.GetOutermostCpuHistorySample(0), "CPU-only nesting double counted");
		Near(child.GetOutermostCpuHistorySample(0), 0, "same feature child counted in feature total");
		Check(f.context.writes == 0 && f.profiler.GetCapturedCpuFrameCount() == 1, "CPU-only publication acquired GPU queries or lagged");
		Check(f.profiler.GetCapturedFrameCount() == 0, "paired publication did not retain its frame");
		f.profiler.RequestCapture(Mode::GPU);
		f.profiler.EndFrame(2);
		Check(!Find(f.profiler.GetImmediateCpuResults(), "Root::Outer").activeCpu, "empty CPU cycle retained activity");
		Near(f.profiler.GetImmediateCpuTotalTimeMs(), 0, "empty CPU cycle retained a total");
		const auto cpuClock = profilerTestClock;
		Pass(f.profiler, "Gpu::Only");
		Check(!f.profiler.BeginCpuPass("Cpu::Excluded"), "GPU-only mode acquired CPU timing");
		f.profiler.EndFrame(3);
		Check(profilerTestClock == cpuClock && f.context.writes != 0, "GPU-only mode read QPC or omitted GPU queries");
		Check(f.profiler.GetCapturedCpuFrameCount() == 2 && f.profiler.GetCpuPublicationCount() == 2, "GPU-only mode rewrote CPU provenance");
		f.Drain(4);
		Check(f.profiler.GetCapturedFrameCount() == 3, "GPU-only result did not drain");
		f.profiler.ClearTimers();
		f.Drain(12);
		Check(f.profiler.GetImmediateCpuResults().empty() && f.profiler.GetResults().empty(), "cleared results resurrected");
		Check(f.profiler.GetCpuPublicationCount() == 0, "clear retained CPU publication identity");
	}

	void PendingGpuDoesNotBlockCpu()
	{
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		for (uint32_t frame = 1; frame <= 9; ++frame) {
			Pass(f.profiler, frame <= 3 ? "Gpu::Queued" : "Cpu::Fallback");
			f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
			Check(f.profiler.GetCapturedCpuFrameCount() == frame && f.profiler.GetCpuPublicationCount() == frame, "pending GPU blocked CPU publication");
			Near(f.profiler.GetImmediateCpuTotalTimeMs(), 1, "CPU measurements merged across engine frames");
		}
		Check(f.profiler.GetCapturedFrameCount() == 0, "pending GPU data was published");
		Check(Find(f.profiler.GetImmediateCpuResults(), "Cpu::Fallback").cpuHistoryCount == 6, "CPU fallback history lost frames");
		const auto writes = f.context.writes;
		f.context.pending = false;
		f.Drain(10);
		Check(f.profiler.GetCapturedFrameCount() == 3 && f.context.writes == writes, "draining fabricated a GPU frame");
		Check(std::none_of(f.profiler.GetResults().begin(), f.profiler.GetResults().end(), [](const auto& timer) { return timer.name == "Cpu::Fallback"; }), "unpaired CPU frames contaminated the paired view");
	}

	void TerrainRepeatedDrawCapacity()
	{
		Fixture f;
		Check(f.device.queryCreations == Profiler::kFrameLatency * (1 + 2 * Profiler::kInitialTimers),
			"Repeated-draw capacity enlarged inactive startup query allocation");
		globals::profiler = &f.profiler;
		f.Arm(Mode::Both);
		constexpr unsigned chunks = 192;
		for (unsigned frame = 1; frame <= 2 * Profiler::kFrameLatency; ++frame) {
			const auto queryAllocations = f.context.deviceRequests;
			TerrainPrepare();
			for (const auto& [pass, name] : terrainPasses)
				for (unsigned chunk = 0; chunk < chunks; ++chunk)
					TerrainDraw(pass);
			if (frame > Profiler::kFrameLatency)
				Check(f.context.deviceRequests == queryAllocations, "Repeated terrain capture did not reuse its grown query pool");
			if (frame < 2 * Profiler::kFrameLatency)
				f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
		}
		Check(f.profiler.GetSlotRefusals() == 0 && f.profiler.GetCpuSlotRefusals() == 0,
			"Terrain chunk draws exhausted profiling capacity before later pass families");
		f.Drain(2 * Profiler::kFrameLatency + 1);
		for (const auto& [pass, name] : terrainPasses) {
			const auto& result = Find(f.profiler.GetResults(), name);
			Near(result.gpuTimeMs, float(chunks), "Repeated terrain GPU draws were not fully accumulated");
			Near(result.cpuTimeMs, float(chunks), "Repeated terrain CPU draws were not fully accumulated");
		}
		f.profiler.SetUserEnabled(false);
		CheckInactiveTerrain(f);
		globals::profiler = nullptr;
	}

	void RepeatedDrawCapacity()
	{
		Fixture f;
		Check(f.device.queryCreations == Profiler::kFrameLatency * (1 + 2 * Profiler::kInitialTimers),
			"Repeated-draw capacity enlarged inactive startup query allocation");
		f.Arm(Mode::Both);
		constexpr unsigned draws = Profiler::kInitialTimers + 32;
		for (unsigned frame = 1; frame <= 2 * Profiler::kFrameLatency; ++frame) {
			const auto queryAllocations = f.context.deviceRequests;
			for (unsigned draw = 0; draw < draws; ++draw)
				Pass(f.profiler, "FurShells::Draw");
			Pass(f.profiler, "Upscaling::DLSS");
			if (frame > Profiler::kFrameLatency)
				Check(f.context.deviceRequests == queryAllocations, "Repeated capture failed to reuse grown queries");
			if (frame < 2 * Profiler::kFrameLatency)
				f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
		}
		Check(!f.profiler.GetSlotRefusals() && !f.profiler.GetCpuSlotRefusals(), "Repeated draws exhausted capture slots");
		f.Drain(2 * Profiler::kFrameLatency + 1);
		Near(Find(f.profiler.GetResults(), "FurShells::Draw").gpuTimeMs, float(draws), "Repeated GPU draws lost samples");
		Near(Find(f.profiler.GetResults(), "Upscaling::DLSS").gpuTimeMs, 1, "Later feature lost its GPU timing");
		f.profiler.SetUserEnabled(false);
		const auto requests = f.context.deviceRequests;
		Check(!f.profiler.BeginPass("FurShells::Draw", false) && requests == f.context.deviceRequests,
			"Disabled profiling allocated queries");
	}

	void QueryGrowthFailure()
	{
		for (int failedQuery : { 0, 1 }) {
			Fixture f;
			f.context.failedDynamicQueryIndex = failedQuery;
			f.Arm(Mode::Both);
			for (unsigned index = 0; index < Profiler::kInitialTimers + 4; ++index)
				Pass(f.profiler, "FurShells::Draw");
			Check(f.context.deviceRequests == 1, "Failed query growth retried for every remaining draw");
			f.profiler.EndFrame(1);
			Near(Find(f.profiler.GetImmediateCpuResults(), "FurShells::Draw").cpuTimeMs,
				float(Profiler::kInitialTimers + 4), "Query growth failure discarded CPU fallback timing");
			f.Drain(2);
		}
	}

	void CapacityAndMixedNesting()
	{
		// Thousands of scopes still represent a sub-second render frame.
		profilerTestFrequency = 100000;
		Fixture f;
		f.Arm(Mode::Both);
		Check(f.profiler.BeginPass("Root::Outer", false), "GPU root refused");
		for (uint32_t index = 1; index < Profiler::kMaxTimers; ++index)
			Pass(f.profiler, "Root::Repeated");
		Pass(f.profiler, "Child::Overflow");
		f.profiler.EndPass(false);
		f.profiler.EndFrame(1);
		Check(f.profiler.GetSlotRefusals() == 1, "GPU capacity refusal not counted");
		const auto& results = f.profiler.GetImmediateCpuResults();
		float sum = 0;
		for (const auto& result : results)
			sum += result.cpuTimeMs;
		Near(sum, Find(results, "Root::Outer").GetOutermostCpuHistorySample(0), "CPU fallback did not subtract from GPU-backed parent");
		Check(Find(results, "Child::Overflow").activeCpu, "GPU capacity discarded CPU sample");
		Check(Find(results, "Root::Repeated").cpuHistoryCount == 1, "repeated name pushed multiple history samples");
		f.Drain(2);
		Near(f.profiler.GetResolvedCpuTotalTimeMs(), sum, "paired CPU accounting changed");
		Fixture cpu;
		cpu.Arm(Mode::CPU);
		for (uint32_t index = 0; index < Profiler::kMaxTimers; ++index)
			Pass(cpu.profiler, "Cpu::Pass");
		Check(!cpu.profiler.BeginPass("Cpu::Overflow", false) && cpu.profiler.GetCpuSlotRefusals() == 1, "CPU capacity was not bounded or diagnosed");
		profilerTestFrequency = 1000;
	}

	void PartialRingDrain()
	{
		for (uint32_t count : { 1u, 2u }) {
			for (int mode = 0; mode < 3; ++mode) {
				Fixture f;
				f.Arm(Mode::Both);
				for (uint32_t frame = 1; frame <= count; ++frame) {
					Pass(f.profiler, "Gpu::Partial");
					f.profiler.RequestCapture(frame < count ? Mode::Both : mode == 1 ? Mode::CPU :
																					   Mode::None);
					f.profiler.EndFrame(frame);
				}
				if (mode == 2)
					f.profiler.SetUserEnabled(false);
				const auto writes = f.context.writes;
				f.Drain(count + 1);
				Check(f.profiler.GetCapturedFrameCount() == (mode == 2 ? 0u : count) && f.context.writes == writes,
					"partial GPU ring did not drain while enabled or cancel when disabled");
			}
		}
	}

	void DisablePendingGpuCapture()
	{
		for (bool openScope : { false, true }) {
			Fixture f;
			f.Arm(Mode::Both);
			Pass(f.profiler, "Published");
			f.profiler.EndFrame(1);
			f.Drain(2);
			const auto publishedFrame = f.profiler.GetCapturedFrameCount();
			f.context.pending = true;
			f.Arm(Mode::Both);
			for (uint32_t frame = 10; frame < 12; ++frame) {
				Pass(f.profiler, "Pending");
				f.profiler.RequestCapture();
				f.profiler.EndFrame(frame);
			}
			const auto capture = std::make_shared<Util::PassTimingCapture>();
			Check(f.profiler.BeginPass("Cancelled", false, capture), "final scope refused");
			if (!openScope) {
				f.profiler.EndPass(false);
				f.profiler.EndFrame(12);
			}
			f.profiler.SetUserEnabled(false);
			const auto reads = f.context.reads;
			if (openScope)
				f.profiler.EndPass(false);
			f.profiler.EndFrame(13);
			Check(!f.context.activeDisjointQueries, "disable left an open GPU interval");
			const auto clock = profilerTestClock;
			const auto writes = f.context.writes;
			const auto idleAllocations = allocations.load();
			for (uint32_t frame = 14; frame < 114; ++frame) {
				Check(!f.profiler.BeginPass("Off", false), "disabled pass acquired timing");
				f.profiler.RequestCapture();
				f.profiler.EndFrame(frame);
			}
			Check(f.context.reads == reads && f.context.writes == writes && profilerTestClock == clock && allocations.load() == idleAllocations,
				"disabled profiling kept polling pending queries, reading clocks or allocating");
			Check(f.profiler.GetCapturedFrameCount() == publishedFrame && f.profiler.GetResults().size() == 1,
				"disable lost published results or published cancelled queries");
			Check(capture->Read().gpuState == Util::PassTimingState::Unavailable,
				"disabled capture retained pending evidence");
			Check(!CSX::ProfilerRecording::CullingDetail::Enabled() && !CSX::ProfilerRecording::GrassUploadDetail::Enabled() &&
					  !CSX::ProfilerRecording::RuntimeDetail::Enabled(),
				"disabled profiler left detail collection enabled");
			f.context.pending = false;
			f.profiler.SetUserEnabled(true);
			f.Arm(Mode::Both);
			Pass(f.profiler, "Restarted");
			f.profiler.EndFrame(120);
			f.Drain(121);
			Check(f.profiler.GetCapturedFrameCount() == 120 && Find(f.profiler.GetResults(), "Restarted").hasGpu,
				"cancelled queries prevented a fresh capture");
			Check(std::none_of(f.profiler.GetResults().begin(), f.profiler.GetResults().end(),
					  [](const auto& timer) { return timer.name == "Pending" || timer.name == "Cancelled"; }),
				"re-enabling profiling resurrected cancelled samples");
		}
	}

	void PendingGpuPollDoesNotAllocate()
	{
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::GPU);
		Pass(f.profiler, "Pending");
		f.profiler.EndFrame(1);
		f.Drain(2);
		const auto before = allocations.load();
		const auto reads = f.context.reads;
		for (uint32_t frame = 10; frame < 110; ++frame)
			f.profiler.EndFrame(frame);
		Check(allocations.load() == before && f.context.reads == reads + 100,
			"pending GPU poll allocated result storage before readiness");
	}

	void FlatCountersStayLightweight()
	{
		Fixture f;
		f.profiler.Initialize(&f.device, &f.context, true);
		f.profiler.SetUserEnabled(false);
		globals::profiler = &f.profiler;
		const auto present = [&](uint32_t frame) {
			for (unsigned reader = 0; reader < 4; ++reader)
				f.profiler.RequestFlatTiming();
			CheckInactiveTerrain(f);
			Check(f.profiler.BeginFlatPresent(frame, 0), "live timing did not own Present");
			f.profiler.CompleteFlatPresent(S_OK);
		};
		for (uint32_t frame = 0; frame < 128; ++frame)
			present(frame);
		const auto beforeAllocations = allocations.load();
		const auto beforeQueries = f.device.queryCreations;
		const auto beforeClock = profilerTestClock;
		const auto beforeReads = f.context.reads;
		const auto beforeWrites = f.context.writes;
		for (uint32_t frame = 128; frame < 1128; ++frame)
			present(frame);
		Check(allocations.load() == beforeAllocations, "warm whole-frame counters allocated pass bookkeeping");
		Check(f.device.queryCreations == beforeQueries && f.profiler.GetAcquiredSlots() == 0 && !f.context.flushingReads &&
				  f.context.reads - beforeReads == 3000 && f.context.writes - beforeWrites == 4000 &&
				  profilerTestClock - beforeClock == 2000,
			"whole-frame counters exceeded two clock reads and one nonblocking query interval per frame");
		Check(!f.profiler.IsUserEnabled() && !f.profiler.IsEnabled() && !f.profiler.GetGpuCaptureEpoch() &&
				  !f.profiler.HasFrameObserver() && !f.profiler.HasDrawObservers() && !f.profiler.IsRenderTargetCaptureActive(),
			"whole-frame counters enabled a pass, recording, external GPU or draw capture");
		Check(!CSX::ProfilerRecording::CullingDetail::Enabled() && !CSX::ProfilerRecording::GrassUploadDetail::Enabled() &&
				  !CSX::ProfilerRecording::RuntimeDetail::Enabled(),
			"whole-frame counters enabled diagnostic capture");
		Check(f.profiler.GetResults().empty() && f.profiler.GetImmediateCpuResults().empty(),
			"whole-frame counters published pass data");
		globals::profiler = nullptr;
		f.profiler.Release();
	}

	void DisableCaptureTransitions()
	{
		for (bool flat : { false, true }) {
			for (bool recreate : { false, true }) {
				Fixture f;
				f.profiler.Initialize(&f.device, &f.context, flat);
				unsigned begins = 0, ends = 0;
				f.profiler.SetPerfEventCallbacks([&](auto) { ++begins; }, [&](auto) { ++ends; });
				f.Arm(Mode::Both);
				const auto outer = std::make_shared<Util::PassTimingCapture>();
				const auto detail = std::make_shared<Util::PassTimingCapture>();
				Check(f.profiler.BeginPass("Old::Outer", true, outer), "outer scope refused");
				Check(f.profiler.BeginPass("Old::Inner"), "nested scope refused");
				Check(f.profiler.BeginDetailPass("Old::Detail", detail), "detail scope refused");
				Check(f.profiler.BeginCpuPass("Old::Cpu"), "CPU scope refused");
				f.profiler.SetUserEnabled(false);
				f.profiler.SetUserEnabled(false);
				Check(!f.profiler.GetGpuCaptureEpoch() && !f.profiler.HasDrawObservers(), "disable retained capture admission");
				f.profiler.SetUserEnabled(true);
				Check(!f.profiler.BeginPass("Premature"), "re-enable admitted work before the next frame");
				f.profiler.EndCpuPass();
				f.profiler.EndDetailPass();
				f.profiler.EndPass();
				f.profiler.EndPass();
				Check(begins == ends && begins == 2, "disable unbalanced nested callbacks");
				Check(outer->Read().gpuState == Util::PassTimingState::Unavailable && detail->Read().gpuState == Util::PassTimingState::Unavailable,
					"disable retained nested capture evidence");
				if (recreate) {
					f.profiler.Initialize(&f.device, &f.context, flat);
					Check(!f.context.activeDisjointQueries, "device reset left the cancelled GPU interval open");
				}
				uint64_t capture = 0;
				Check(f.profiler.StartBoundedCapture(1, false, capture), "restart rejected a fresh bounded capture");
				f.profiler.EndFrame(1);
				Check(!f.context.activeDisjointQueries && f.profiler.GetBoundedCaptureProgress().submittedFrames == 0,
					"cancelled frame contaminated the replacement capture");
				Pass(f.profiler, "Fresh");
				f.profiler.EndFrame(2);
				f.Drain(3);
				const auto* results = f.profiler.GetBoundedCaptureResults(capture);
				Check(f.profiler.GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Completed &&
						  results && results->size() == 1 && results->front().name == "Fresh" && results->front().hasGpu,
					"replacement capture lost its sample or included cancelled work");
			}
		}
	}

	void BoundedCaptureIsolation()
	{
		Fixture f;
		f.context.pending = true;
		uint64_t id = 0;
		Check(f.profiler.StartBoundedCapture(3, true, id), "bounded capture refused");
		f.profiler.EndFrame(0);
		for (uint32_t frame = 1; frame <= 6; ++frame) {
			Pass(f.profiler, frame <= 3 ? "Capture::Owned" : "Cpu::Independent");
			f.profiler.RequestCapture(Mode::CPU);
			f.profiler.EndFrame(frame);
		}
		Check(f.profiler.GetBoundedCaptureProgress().submittedFrames == 3 && f.profiler.GetBoundedCaptureProgress().resolvedFrames == 0, "independent CPU publication completed a pending bounded capture");
		f.context.pending = false;
		f.Drain(7);
		const auto* captured = f.profiler.GetBoundedCaptureResults(id);
		Check(f.profiler.GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Completed && captured && captured->size() == 1, "bounded capture lost ownership or failed to complete");
		Check(captured->front().cpuHistoryCount == 3 && captured->front().historyCount == 3, "bounded CPU/GPU frame histories diverged");

		Fixture mid;
		mid.Arm(Mode::Both);
		Check(mid.profiler.BeginPass("Before::Session", false), "pre-session pass refused");
		Check(mid.profiler.StartBoundedCapture(1, false, id), "mid-frame bounded capture refused");
		mid.profiler.EndPass(false);
		mid.profiler.EndFrame(1);
		Check(mid.profiler.GetBoundedCaptureProgress().submittedFrames == 0, "session claimed a pre-existing frame");
		Pass(mid.profiler, "Session::Owned");
		mid.profiler.EndFrame(2);
		mid.Drain(3);
		captured = mid.profiler.GetBoundedCaptureResults(id);
		Check(captured && captured->size() == 1 && captured->front().name == "Session::Owned", "mid-frame start contaminated bounded results");
	}

	void BoundedSparseTimings()
	{
		for (bool aligned : { false, true }) {
			Fixture f;
			uint64_t id = 0;
			Check(f.profiler.StartBoundedCapture(4, false, id, aligned), "sparse capture refused");
			f.profiler.EndFrame(0);
			for (uint32_t frame = 1; frame <= 4; ++frame) {
				Pass(f.profiler, "Base::Always");
				if (frame == 2)
					Pass(f.profiler, "Sparse::Late");
				if (frame == 3) {
					Check(f.profiler.BeginCpuPass("Sparse::Late"), "late CPU timer refused");
					f.profiler.EndCpuPass();
				}
				f.profiler.EndFrame(frame);
			}
			f.Drain(5);
			const auto progress = f.profiler.GetBoundedCaptureProgress();
			const auto* results = f.profiler.GetBoundedCaptureResults(id);
			Check(progress.state == Profiler::CaptureSessionState::Completed && !progress.invalidGpuFrames &&
					  !progress.invalidCpuFrames && results,
				"sparse valid frames were rejected");
			const auto& sparse = Find(*results, "Sparse::Late");
			Check(sparse.historyCount == (aligned ? 4u : 3u) && sparse.cpuHistoryCount == (aligned ? 4u : 3u),
				"optional sparse alignment changed legacy captures or lost frames");
			if (aligned) {
				Near(sparse.GetHistorySample(0), 0, "GPU pre-observation idle frame was lost");
				Near(sparse.GetCpuHistorySample(0), 0, "CPU pre-observation idle frame was lost");
				Near(sparse.avgMs, .25f, "sparse GPU mean was biased toward active frames");
				Near(sparse.cpuAvgMs, .5f, "sparse CPU mean was biased toward active frames");
				Near(sparse.GetHistorySample(2), 0, "CPU-only update fabricated GPU work");
			}
		}
	}

	void BoundedInvalidTimings()
	{
		for (int failure = 0; failure < 5; ++failure) {
			Fixture f(failure == 3 ? 1 : -1);
			uint64_t id = 0;
			Check(f.profiler.StartBoundedCapture(1, false, id, true), "invalid-data capture refused");
			f.profiler.EndFrame(0);
			Check(f.profiler.BeginPass("Measured::Pass", false), "pass refused instead of falling back to CPU");
			if (failure == 4)
				profilerTestClock -= 10;
			f.profiler.EndPass(false);
			f.profiler.EndFrame(1);
			f.context.disjoint = failure == 0;
			f.context.failed = failure == 1;
			f.context.timestampsFailed = failure == 2;
			f.Drain(2);
			const auto progress = f.profiler.GetBoundedCaptureProgress();
			Check(progress.state == Profiler::CaptureSessionState::Completed && progress.resolvedFrames == 1,
				"invalid queries did not resolve bounded progress");
			Check(progress.invalidGpuFrames == (failure == 4 ? 0u : 1u) &&
					  progress.invalidCpuFrames == (failure == 4 ? 1u : 0u),
				"query errors were silently converted to valid idle timings");
		}
	}

	void RequestsRemovalAndReinitialization()
	{
		Fixture f;
		f.profiler.RequestCapture(Mode::CPU);
		f.profiler.RequestCapture(Mode::GPU);
		f.profiler.EndFrame(0);
		Pass(f.profiler, "Feature::Both");
		f.profiler.EndFrame(1);
		Check(f.context.writes > 0 && f.profiler.GetCpuPublicationCount() == 1, "capture requests did not combine");
		f.profiler.ClearTimersForFeature("Feature");
		f.Drain(2);
		Check(f.profiler.GetImmediateCpuResults().empty() && f.profiler.GetResults().empty(), "feature removal resurrected queued data");
		f.profiler.Initialize(&f.device, &f.context);
		Check(f.profiler.GetCpuPublicationCount() == 0 && f.profiler.GetImmediateCpuResults().empty(), "reinitialization retained CPU data");
	}

	void HistoryResetAndRetirement()
	{
		Fixture f;
		const auto initial = f.profiler.GetHistoryResetEpoch();
		f.Arm(Mode::CPU);
		Pass(f.profiler, "Expired::Pass");
		for (uint32_t frame = 1; frame <= Profiler::kTimerRetireCycles + 8; ++frame) {
			Pass(f.profiler, "Active::Pass");
			f.profiler.RequestCapture(Mode::CPU);
			f.profiler.EndFrame(frame);
		}
		Check(f.profiler.GetHistoryEpoch() > initial && f.profiler.GetHistoryResetEpoch() == initial,
			"Retiring idle timers must not reset feature graphs");
		f.profiler.ClearTimersForFeature("Active");
		Check(f.profiler.GetHistoryResetEpoch() == initial + 1, "Feature history clearing did not reset graphs");
		f.profiler.ClearTimers();
		Check(f.profiler.GetHistoryResetEpoch() == initial + 2, "Full history clearing did not reset graphs");
		f.profiler.Release();
		Check(f.profiler.GetHistoryResetEpoch() == initial + 3, "Device release did not reset graphs");
	}

	void LateGpuReadinessDoesNotClaimCpuFallback()
	{
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		uint64_t id = 0;
		for (uint32_t frame = 1; frame <= 3; ++frame) {
			Pass(f.profiler, "Before::Queued");
			if (frame == 3)
				Check(f.profiler.StartBoundedCapture(1, false, id), "queued-ring session refused");
			f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
		}
		Pass(f.profiler, "Cpu::Unpaired");
		f.context.pending = false;
		Pass(f.profiler, "Cpu::LateUnpaired");
		f.profiler.EndFrame(4);
		Check(f.profiler.GetBoundedCaptureProgress().submittedFrames == 0, "late GPU readiness claimed a CPU fallback as a paired frame");
		Check(Find(f.profiler.GetImmediateCpuResults(), "Cpu::Unpaired").activeCpu, "unpaired CPU result was lost");
		Check(Find(f.profiler.GetImmediateCpuResults(), "Cpu::LateUnpaired").activeCpu, "late unpaired CPU result was lost");
		Pass(f.profiler, "Capture::Paired");
		f.profiler.EndFrame(5);
		f.Drain(6);
		const auto* results = f.profiler.GetBoundedCaptureResults(id);
		Check(results && results->size() == 1 && results->front().name == "Capture::Paired", "bounded results contain an unpaired fallback");
	}

	void RefusedGpuFrameStaysClosed()
	{
		enum class FirstScope
		{
			Pass,
			Detail,
			RenderTarget
		};
		for (const auto mode : { Mode::GPU, Mode::Both }) {
			for (const auto first : { FirstScope::Pass, FirstScope::Detail, FirstScope::RenderTarget }) {
				Fixture f;
				f.context.pending = true;
				f.Arm(mode);
				for (uint32_t frame = 1; frame <= Profiler::kFrameLatency; ++frame) {
					Pass(f.profiler, "Frame::Early");
					Pass(f.profiler, "Frame::Late");
					f.profiler.RequestCapture(mode);
					if (frame == Profiler::kFrameLatency && first == FirstScope::RenderTarget)
						f.profiler.RequestRenderTargetCapture(true);
					f.profiler.EndFrame(frame);
				}
				const auto writes = f.context.writes;
				const auto evidence = std::make_shared<Util::PassTimingCapture>();
				if (first == FirstScope::Pass) {
					const bool started = f.profiler.BeginPass("Frame::Early", false);
					Check(started == (mode == Mode::Both), "refused first pass ignored CPU selection");
					if (started)
						f.profiler.EndPass(false);
				} else if (first == FirstScope::Detail) {
					Check(!f.profiler.BeginDetailPass("Frame::Detail", evidence), "pending detail acquired GPU timing");
				} else {
					f.profiler.CountRenderTargetDraw(0, 0);
				}
				const auto reads = f.context.reads;
				f.context.pending = false;
				const auto lateEvidence = std::make_shared<Util::PassTimingCapture>();
				const bool started = f.profiler.BeginPass("Frame::Late", false, lateEvidence);
				Check(started == (mode == Mode::Both), "late readiness reopened a refused GPU frame");
				if (started)
					f.profiler.EndPass(false);
				Check(lateEvidence->Read().gpuState == Util::PassTimingState::Unavailable, "refused late pass retained GPU evidence");
				Check(!f.profiler.BeginDetailPass("Frame::LateDetail", std::make_shared<Util::PassTimingCapture>()), "late detail reopened a refused GPU frame");
				f.profiler.CountRenderTargetDraw(0, 0);
				Check(f.context.reads == reads && f.context.writes == writes, "refused frame retried GPU queries mid-frame");
				f.profiler.RequestCapture(mode);
				f.profiler.EndFrame(4);
				Check(f.context.reads > reads && f.context.writes == writes, "refused frame did not drain without new GPU work");
				if (mode == Mode::Both)
					Check(Find(f.profiler.GetImmediateCpuResults(), "Frame::Late").activeCpu, "refusal lost independent CPU timing");
				else
					Check(f.profiler.GetCpuPublicationCount() == 0, "GPU-only refusal published CPU timing");
				Pass(f.profiler, "Frame::Early");
				Pass(f.profiler, "Frame::Late");
				f.profiler.EndFrame(5);
				f.Drain(6);
				for (const auto name : { "Frame::Early", "Frame::Late" }) {
					const auto& timer = Find(f.profiler.GetResults(), name);
					Check(timer.historyCount == 4, "refusal fabricated a GPU history sample or prevented recovery");
					Near(timer.avgMs, 1, "partial GPU frame biased timing history");
				}
			}
		}
	}

	void InvalidGpuAndOpenScopeReset()
	{
		for (bool failed : { false, true }) {
			Fixture f;
			f.context.failed = failed;
			f.context.disjoint = !failed;
			f.Arm(Mode::Both);
			Pass(f.profiler, "Cpu::Survives");
			f.profiler.EndFrame(1);
			Near(f.profiler.GetImmediateCpuTotalTimeMs(), 1, "invalid GPU clock discarded immediate CPU measurement");
			f.Drain(2);
			Near(f.profiler.GetResolvedCpuTotalTimeMs(), 1, "invalid GPU clock discarded paired CPU measurement");
		}

		Fixture f;
		f.Arm(Mode::Both);
		Check(f.profiler.BeginPass("Cleared::Gpu", false), "open GPU scope refused");
		Check(f.profiler.BeginCpuPass("Cleared::Cpu"), "open CPU scope refused");
		f.profiler.ClearTimers();
		f.profiler.EndCpuPass();
		f.profiler.EndPass(false);
		f.profiler.EndFrame(1);
		f.Drain(2);
		Check(f.profiler.GetImmediateCpuResults().empty() && f.profiler.GetResults().empty(), "open scopes republished after clear");

		Fixture disabled;
		disabled.Arm(Mode::CPU);
		Check(disabled.profiler.BeginPass("Cpu::Closing", false), "CPU fallback refused");
		disabled.profiler.SetUserEnabled(false);
		disabled.profiler.EndPass(false);
		disabled.profiler.EndFrame(1);
		Near(disabled.profiler.GetImmediateCpuTotalTimeMs(), 1, "disable lost an already-open CPU fallback");
		Check(!disabled.profiler.IsEnabled(), "disable re-enabled acquisition");
	}
}

int main()
{
	try {
		FlatCountersStayLightweight();
		DisableCaptureTransitions();
		PendingGpuPollDoesNotAllocate();
		DisablePendingGpuCapture();
		GrassUploadTiming();
		TerrainScopeGates();
		TerrainRepeatedDrawCapacity();
		InactiveCubemapTiming();
		CubemapDrawObservations();
		TimestampIssueCpu();
		TimestampIssueCaptureReuse();
		DrawObserverLifetime();
		ExternalGpuCaptureIsolation();
		ExternalGpuRecordingCompletions();
		ExternalGpuObserverLifetime();
		ShaderRecordingAdmission();
		BackgroundRecording();
		RecordingQualityAndOwnership();
		RecordingCpuQuality();
		RecordingProfilerRestoration();
		RetainedEvidenceModes();
		InactiveCaptureEvidence();
		QueryAllocationFailure();
		CpuOnlyAndModeSwitch();
		PendingGpuDoesNotBlockCpu();
		RepeatedDrawCapacity();
		QueryGrowthFailure();
		CapacityAndMixedNesting();
		PartialRingDrain();
		BoundedCaptureIsolation();
		BoundedSparseTimings();
		BoundedInvalidTimings();
		RequestsRemovalAndReinitialization();
		HistoryResetAndRetirement();
		LateGpuReadinessDoesNotClaimCpuFallback();
		RefusedGpuFrameStaysClosed();
		InvalidGpuAndOpenScopeReset();
		std::cout << "Profiler capture regression cases passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
