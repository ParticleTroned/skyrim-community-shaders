#include "ProfilerDevBenchBridge.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"

#	include "Api/DevBenchMainThreadDispatch.h"
#	include "BuildProvenance.h"
#	include "Api/AcceptedDrawService.h"
#	include "Api/FeatureService.h"
#	include "Diagnostics/DevBenchCpuSnapshot.h"
#	include "Menu/ProfilerRecordingUI.h"
#	include "Features/ScreenSpaceGI.h"
#	include "Features/PerformanceOverlay.h"
#	include "Globals.h"
#	include "PresetCompatibility.h"
#	include "Profiler.h"
#	include "State.h"
#	include "Utils/FeatureProfiling.h"
#	include "Utils/TracyZones.h"

#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>

#	include <atomic>
#	include <exception>
#	include <functional>
#	include <stdexcept>
#	include <string>

namespace
{
	using json = nlohmann::json;

	constexpr unsigned int kDevBenchToolExtensionRevision = 5;
	std::atomic_bool g_installAttempted{ false };
	std::atomic_bool g_registered{ false };

	json RunOnMainThread(std::function<json()> a_run)
	{
		return CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), std::move(a_run));
	}

	json BuildStatus(Profiler& a_profiler)
	{
		a_profiler.RequestCapture();

		json timers = json::array();
		for (const auto& result : a_profiler.GetResults()) {
			if (!result.valid)
				continue;
			timers.push_back({
				{ "name", result.name },
				{ "gpuMs", result.gpuTimeMs },
				{ "topLevelMs", result.topLevelMs },
				{ "avgMs", result.avgMs },
				{ "p95Ms", result.p95Ms },
				{ "p99Ms", result.p99Ms },
				{ "cpuMs", result.cpuTimeMs },
				{ "cpuAvgMs", result.cpuAvgMs },
				{ "cpuP95Ms", result.cpuP95Ms },
				{ "cpuP99Ms", result.cpuP99Ms },
				{ "hasGpu", result.hasGpu },
				{ "hasCpu", result.hasCpu },
				{ "activeGpu", result.activeGpu },
				{ "activeCpu", result.activeCpu },
				{ "historyHead", result.historyHead },
				{ "historyCount", result.historyCount },
				{ "cpuHistoryHead", result.cpuHistoryHead },
				{ "cpuHistoryCount", result.cpuHistoryCount },
			});
		}

		json externalGpuTimings = json::array();
		for (const auto& timing : a_profiler.GetExternalGpuTimings()) {
			const auto statistics = timing.history.GetStatistics();
			externalGpuTimings.push_back({ { "name", timing.name }, { "frameId", timing.frameId },
				{ "gpuMs", timing.history.lastMs }, { "avgMs", statistics.average },
				{ "p95Ms", statistics.p95 }, { "p99Ms", statistics.p99 },
				{ "historyCount", timing.history.count } });
		}
		json featureViews = json::array();
		for (const auto& view : Util::FeatureProfiling::views) {
			json ownedPrefixes = json::array();
			for (auto prefix : view.ownedPrefixes)
				ownedPrefixes.push_back(prefix);
			json sharedPrefixes = json::array();
			for (auto prefix : view.sharedPrefixes)
				sharedPrefixes.push_back(prefix);
			featureViews.push_back({ { "feature", view.feature },
				{ "ownedRoot", view.ownedRoot },
				{ "ownedPrefixes", std::move(ownedPrefixes) },
				{ "ownedGpu", view.HasOwnedTimings(false) },
				{ "ownedCpu", view.HasOwnedTimings(true) },
				{ "sharedPrefixes", std::move(sharedPrefixes) },
				{ "sharedTimingsAreFeatureCost", false },
				{ "coverage", view.coverage } });
		}

		return {
			{ "timingSemantics", "gpu_cpu_self_time" },
			{ "externalGpuCaptureActive", a_profiler.GetGpuCaptureEpoch() != 0 },
			{ "externalGpuTimings", std::move(externalGpuTimings) },
			{ "externalGpuTimingsAreIncludedInTotals", false },
			{ "featureViews", std::move(featureViews) },
			{ "enabled", a_profiler.IsUserEnabled() },
			{ "capturing", a_profiler.IsEnabled() },
			{ "frame_count", globals::state ? globals::state->frameCount : 0u },
			{ "capturedFrameCount", a_profiler.GetCapturedFrameCount() },
			{ "totalMs", a_profiler.GetTotalTimeMs() },
			{ "cpuTotalMs", a_profiler.GetCpuTotalTimeMs() },
			{ "resolvedTotalMs", a_profiler.GetResolvedTotalTimeMs() },
			{ "resolvedCpuTotalMs", a_profiler.GetResolvedCpuTotalTimeMs() },
			{ "acquiredSlots", a_profiler.GetAcquiredSlots() },
			{ "peakAcquiredSlots", a_profiler.GetPeakAcquiredSlots() },
			{ "slotRefusals", a_profiler.GetSlotRefusals() },
			{ "maxTimers", Profiler::kMaxTimers },
			{ "timers", std::move(timers) },
		};
	}

	json BuildAcceptedDrawSnapshot()
	{
		const auto status = CSX::Api::InspectAcceptedDrawService();
		return {
			{ "action", "accepted_draws" }, { "ready", status.ready },
			{ "subscribers", status.registry.subscribers }, { "events", status.registry.events },
			{ "callbacks", status.registry.callbacks }, { "replays", status.registry.replays },
			{ "rejected_replays", status.registry.rejectedReplays }, { "observer_faults", status.registry.observerFaults },
			{ "filtered_draws", status.filteredDraws }, { "wrong_thread_draws", status.wrongThreadDraws },
			{ "geometry_scope_errors", status.geometryScopeErrors }
		};
	}

	json BuildCpuBurstSnapshot()
	{
		return RunOnMainThread([]() -> json {
			LARGE_INTEGER begin{}, end{}, frequency{};
			if (!QueryPerformanceCounter(&begin) || !QueryPerformanceFrequency(&frequency))
				throw std::runtime_error("diagnostic clock unavailable");
			const auto* api = CSX::Api::GetFeatureService001();
			if (!api)
				throw std::runtime_error("feature service unavailable");
			auto& gi = globals::features::screenSpaceGI;
			std::array<CSX::Api::AcceptedDrawRegistry::ObserverSnapshot, 8> observers;
			const bool observerSnapshotComplete = CSX::Api::InspectAcceptedDrawObservers(observers);
			json observerIdentities = json::array();
			for (const auto& observer : observers) {
				if (observer.subscription != 0)
					observerIdentities.push_back({ { "subscription", observer.subscription }, { "callbackAddress", observer.callbackAddress } });
			}
			json result{
				{ "action", "cpu_burst_snapshot" }, { "schema", "csx-cpu-burst-snapshot-v1" },
				{ "devbenchOnly", true }, { "processId", GetCurrentProcessId() },
				{ "mainThreadId", GetCurrentThreadId() }, { "vr", globals::game::isVR },
				{ "frame", globals::state ? globals::state->frameCount : 0u },
				{ "qpcBegin", begin.QuadPart }, { "qpcFrequency", frequency.QuadPart },
				{ "featureState", CSX::Diagnostics::CaptureFeatureSettings(*api) },
				{ "presetCompatibility", PresetCompatibility::ToJson(PresetCompatibility::GetPublished()) },
				{ "acceptedDraws", BuildAcceptedDrawSnapshot() },
				{ "acceptedDrawObserversComplete", observerSnapshotComplete },
				{ "acceptedDrawObservers", std::move(observerIdentities) },
				{ "profilerCapturing", globals::profiler && globals::profiler->IsEnabled() },
				{ "ocu", { { "loaded", gi.loaded }, { "enabled", gi.settings.Enabled },
							 { "requested", gi.settings.ExperimentalOCUEffectFoveation },
							 { "active", gi.loaded && gi.settings.Enabled && gi.settings.ExperimentalOCUEffectFoveation && gi.ocuEffectActive.load(std::memory_order_relaxed) },
							 { "status", gi.ocuEffectStatus.load(std::memory_order_relaxed) } } }
			};
			if (!QueryPerformanceCounter(&end))
				throw std::runtime_error("diagnostic clock unavailable");
			result["qpcEnd"] = end.QuadPart;
			return result;
		});
	}

	json BuildOCUEffectFoveationResult(const json& a_args)
	{
		const auto action = a_args.at("action").get<std::string>();
		const bool mutation = action == "set_ocu_foveation";
		if (mutation && (!a_args.contains("enabled") || !a_args.at("enabled").is_boolean()))
			return { { "error", "enabled must be a boolean" } };
		const bool enabled = mutation && a_args.at("enabled").get<bool>();
		return RunOnMainThread([action, mutation, enabled]() -> json {
			auto& gi = globals::features::screenSpaceGI;
			if (mutation) {
				if (!globals::game::isVR || !gi.loaded)
					return { { "error", "OCU peripheral sampling requires loaded SSGI in Skyrim VR" } };
				gi.SetOCUEffectFoveationEnabled(enabled);
			}
			return {
				{ "action", action }, { "vr", globals::game::isVR },
				{ "loaded", gi.loaded }, { "enabled", gi.settings.Enabled },
				{ "requested", gi.settings.ExperimentalOCUEffectFoveation },
				{ "active", gi.loaded && gi.settings.Enabled && gi.settings.ExperimentalOCUEffectFoveation && gi.ocuEffectActive.load(std::memory_order_relaxed) },
				{ "status", gi.ocuEffectStatus.load(std::memory_order_relaxed) }
			};
		});
	}

	json BuildTracyPerDrawZonesResult(const json& a_args)
	{
		if (a_args.contains("enabled") && !a_args.at("enabled").is_boolean())
			return { { "error", "enabled must be a boolean" } };
#	ifdef TRACY_SUPPORT
		if (a_args.contains("enabled"))
			Util::TracyZones::SetPerDrawZones(a_args.at("enabled").get<bool>());
		return { { "action", "tracy_per_draw_zones" }, { "available", true },
			{ "enabled", Util::TracyZones::PerDrawZonesEnabled() } };
#	else
		json result{ { "action", "tracy_per_draw_zones" }, { "available", false }, { "enabled", false } };
		if (a_args.contains("enabled"))
			result["error"] = "Tracy support is not compiled into this build";
		return result;
#	endif
	}

	json BuildProfilerResult(const json& a_args)
	{
		const std::string action = a_args.value("action", std::string("status"));
		if (action == "tracy_per_draw_zones")
			return BuildTracyPerDrawZonesResult(a_args);
		if (action == "render_targets") {
			if (a_args.contains("enabled") && !a_args.at("enabled").is_boolean())
				return { { "error", "enabled must be a boolean" } };
			return RunOnMainThread([a_args] {
				auto& overlay = globals::features::performanceOverlay;
				if (a_args.contains("enabled"))
					overlay.SetRenderTargetsEnabled(a_args.at("enabled").get<bool>());
				return json{ { "action", "render_targets" }, { "renderTargets", overlay.GetRenderTargetDiagnostics() } };
			});
		}
		if (action == "ocu_foveation" || action == "set_ocu_foveation")
			return BuildOCUEffectFoveationResult(a_args);
		if (action == "accepted_draws")
			return BuildAcceptedDrawSnapshot();
		if (action == "cpu_burst_snapshot")
			return BuildCpuBurstSnapshot();
		if (action != "status" && action != "enable" && action != "disable") {
			return {
				{ "error", "unknown action" },
				{ "action", action },
				{ "supported", json::array({ "status", "enable", "disable", "accepted_draws", "ocu_foveation", "set_ocu_foveation", "cpu_burst_snapshot", "render_targets", "tracy_per_draw_zones" }) },
			};
		}

		return RunOnMainThread([action]() -> json {
			auto* profiler = globals::profiler;
			if (!profiler)
				return { { "error", "profiler unavailable" } };
			if (action != "status" && profiler->HasFrameObserver())
				return { { "error", "Stop the active profiler recording before changing profiling state" } };
			if (action == "enable") {
				profiler->SetUserEnabled(true);
				return { { "action", "enable" }, { "enabled", true } };
			}
			if (action == "disable") {
				profiler->SetUserEnabled(false);
				return { { "action", "disable" }, { "enabled", false } };
			}
			return { { "action", "status" }, { "status", BuildStatus(*profiler) } };
		});
	}

	void RunHandler(
		json (*a_build)(const json&),
		const char* a_argsJson,
		void* a_sink,
		DevBenchAPI::WriteFn a_write) noexcept
	{
		json output;
		try {
			json args = json::object();
			if (a_argsJson && *a_argsJson)
				args = json::parse(a_argsJson);
			if (!args.is_object())
				throw std::runtime_error("arguments must be a JSON object");
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args))
				output = std::move(*mismatch);
			else
				output = a_build(args);
		} catch (const std::exception& e) {
			output = { { "error", "invalid request" }, { "detail", e.what() } };
		} catch (...) {
			output = { { "error", "unknown handler error" } };
		}

		BuildProvenance::AttachProducer(output);
		try {
			const std::string serialized = CSX::Api::DumpForDevBench(output);
			a_write(a_sink, serialized.c_str());
		} catch (...) {
			a_write(a_sink, R"({"error":"response serialization failed"})");
		}
	}

	void ProfilerToolHandler(
		void*,
		const char* a_argsJson,
		void* a_sink,
		DevBenchAPI::WriteFn a_write)
	{
		RunHandler(&BuildProfilerResult, a_argsJson, a_sink, a_write);
	}

	json BuildRecordingResult(const json& args)
	{
		return RunOnMainThread([args] { return MenuUI::ProfilerRecordingUI::Action(args); });
	}

	void RecordingToolHandler(void*, const char* args, void* sink, DevBenchAPI::WriteFn write)
	{
		RunHandler(&BuildRecordingResult, args, sink, write);
	}

	void ProfilerInspectExtensionHandler(
		void*,
		const char*,
		void* a_sink,
		DevBenchAPI::WriteFn a_write)
	{
		json result{
			{ "registered", g_registered.load(std::memory_order_acquire) },
			{ "tool", "communityshaders.profiler" },
			{ "usage", R"(Invoke the top-level devbench tool with {"action":"status"} when exposed. If the client has not exposed dynamic tools, dispatch it through devbench scenario with a tool step: {"tool":"communityshaders.profiler","args":{"action":"status"}}.)" },
			{ "actions", json::array({ "status", "enable", "disable", "accepted_draws", "ocu_foveation", "set_ocu_foveation", "cpu_burst_snapshot", "render_targets", "tracy_per_draw_zones" }) },
		};
		BuildProvenance::AttachProducer(result);
		const auto serialized = CSX::Api::DumpForDevBench(result);
		a_write(a_sink, serialized.c_str());
	}

	DevBenchAPI::IDevBenchInterface001* GetDevBenchToolExtensionInterface()
	{
		const auto messaging = SKSE::GetMessagingInterface();
		if (!messaging)
			return nullptr;

		DevBenchAPI::DevBenchMessage message;
		messaging->Dispatch(
			DevBenchAPI::DevBenchMessage::kMessage_GetInterface,
			&message,
			sizeof(DevBenchAPI::DevBenchMessage*),
			DevBenchAPI::DevBenchPluginName);
		if (!message.GetApiFunction)
			return nullptr;

		return static_cast<DevBenchAPI::IDevBenchInterface001*>(
			message.GetApiFunction(kDevBenchToolExtensionRevision));
	}
}

namespace ProfilerDevBenchBridge
{
	void Install()
	{
		if (g_installAttempted.exchange(true, std::memory_order_acq_rel))
			return;

		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench) {
			logger::info("ProfilerDevBenchBridge: devbench host not present; profiler tool not registered");
			return;
		}

		static constexpr const char* descriptor =
			R"({"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. If the first D3D11 GPU frame acquisition fails, that entire frame has no D3D11 GPU sample; independent CPU timing continues. Bounded captures can require more rendered frames under query pressure. Inspect and control the CSX GPU/CPU profiler. enable/disable refuses an active incident recorder; stop it through communityshaders.profiler_recording first. Disable cancels unresolved GPU samples without further polling and retains published pass histories; open scopes unwind before their GPU interval closes at the next frame boundary. tracy_per_draw_zones reports available and enabled for detailed Tracy State::Draw CPU zones, off by default. Optional boolean enabled changes future draws; omit it for a read-only query. Requires a Tracy build to mutate; unsupported builds return available=false and reject writes. Changes take effect without restarting or recompiling and persist only when settings are saved. This does not enable or disable CSX pass profiling. Detailed Tracy captures can increase CPU overhead and trace memory use; no frame-time improvement is claimed. render_targets inspects approximate D3D11 engine-target intervals and optionally stages ShowRenderTargets with boolean enabled, without saving settings or enabling background capture. Collection requires Profiling Enabled and a visible enabled overlay table or an open Profiling Render Targets section. Closing both views stops collection and releases target queries; allocatedQueries reports the retained count. Target intervals include intervening work and waits, combine VR eyes, exclude NR queue timings and are not added to pass totals. Invalid GPU values are null. cpu_burst_snapshot is a DevBench-only read-only main-thread snapshot of effective feature settings, preset compatibility, accepted-draw counters, OCU state and QPC/process/thread identity; it does not enable profiling or stack recording. accepted_draws reports VR accepted-draw API readiness, callbacks, isolated replays and faults without enabling capture. ocu_foveation reports requested and active peripheral GI sampling and its fallback reason without changing settings or enabling capture. set_ocu_foveation requires boolean enabled, stages this VR-only SSGI setting until settings are saved, and resets history on the next render pass. Timer values and statistics are self time with profiled descendants excluded; topLevelMs and resolvedTotalMs retain inclusive depth-zero GPU time. CPU totals sum CPU self time. status.externalGpuTimings reports NR D3D12 NGX evaluation summed across eyes and regions per sampled frame, with frameId and retained history statistics. These overlapping timings are excluded from timers and all totals. status.externalGpuCaptureActive indicates current GPU capture; no timestamp resources are allocated or new queries/readbacks issued while GPU capture is inactive, including CPU-only profiling. Every response identifies the exact producing DLL. expectedBuildId makes captures fail closed when the loaded binary is not the intended build.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["status","enable","disable","accepted_draws","ocu_foveation","set_ocu_foveation","cpu_burst_snapshot","render_targets","tracy_per_draw_zones"],"default":"status","description":"Disable cancels pending GPU samples and stops query polling while retaining published pass histories. Status reports timingSemantics=gpu_cpu_self_time and featureViews with ownedRoot, ownedPrefixes (additional owned passes outside ownedRoot), ownedGpu, ownedCpu, sharedPrefixes, coverage and sharedTimingsAreFeatureCost=false. Neural Rendering includes its legacy Upscaling-named evaluation, colour and actor passes without including ordinary DLSS/FSR; views with additional ownedPrefixes sum selected pass self times to avoid nesting overlap. Shared stages include other features and do not isolate incremental cost. Screenshot capture timers are excluded; the VR view retains partial stereo and foveation-related coverage."},"enabled":{"type":"boolean","description":"Required by set_ocu_foveation; optional for render_targets to change its display/capture toggle and tracy_per_draw_zones to change detailed Tracy CPU zone emission. These stage settings without saving them."},"expectedBuildId":{"type":"string","description":"Exact 64-character CSX Build ID required for this operation."}}},"outputSchema":{"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged. If the first D3D11 GPU frame acquisition fails, that entire frame has no D3D11 GPU sample; independent CPU timing continues. Bounded captures can require more rendered frames under query pressure.","type":"object","properties":{"available":{"type":"boolean","description":"For tracy_per_draw_zones, whether this build includes Tracy support."},"enabled":{"type":"boolean","description":"For tracy_per_draw_zones, the requested zone emission preference; a Tracy client connection is still required to capture."},"renderTargets":{"type":"object","properties":{"enabled":{"type":"boolean"},"overlayEnabled":{"type":"boolean"},"profilingEnabled":{"type":"boolean"},"active":{"type":"boolean"},"allocatedQueries":{"type":"integer","minimum":0},"coverage":{"type":"string"},"includedInPassTotals":{"type":"boolean","const":false},"resolvedFrames":{"type":"integer","minimum":0},"invalidFrames":{"type":"integer","minimum":0},"gpuSampleValid":{"type":"boolean"},"timedGpuMs":{"type":["number","null"]},"spanLimitHit":{"type":"boolean"},"bindingLimitHit":{"type":"boolean"},"resourceFailure":{"type":"boolean"},"rows":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"depthStencil":{"type":"integer"},"renderTarget":{"type":"integer"},"drawCalls":{"type":"number"},"gpuMs":{"type":["number","null"]}}}}}},"featureViews":{"type":"array","items":{"type":"object","properties":{"feature":{"type":"string"},"ownedRoot":{"type":"string"},"ownedPrefixes":{"type":"array","items":{"type":"string"},"description":"Additional owned timer prefixes outside ownedRoot. These use selected self-time subtotals in the feature UI."}}}},"status":{"type":"object","properties":{"externalGpuCaptureActive":{"type":"boolean"},"externalGpuTimingsAreIncludedInTotals":{"type":"boolean","const":false},"externalGpuTimings":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"frameId":{"type":"integer"},"gpuMs":{"type":"number"},"avgMs":{"type":"number"},"p95Ms":{"type":"number"},"p99Ms":{"type":"number"},"historyCount":{"type":"integer"}}}}}}}}})";
		devBench->RegisterTool(
			"communityshaders.profiler",
			descriptor,
			&ProfilerToolHandler,
			nullptr);
		static constexpr const char* recordingDescriptor = R"json({
				"description":"Production stutter recorder. Enabling starts immediately, including shader-event capture while CSX menus are open. Menu activity is excluded from gameplay stutter detection; manual recording leaves settings navigation and edits available. Active recordings include bounded NR CPU stages and existing fence wait evidence, plus separate shadow-data Map/copy/Unmap/bind phases in runtimeDetail. Its shaderPreparation records recorder-thread standalone preparation totals and full permutation inputs for requests, bounded to 128 records and 256 KiB of metadata per frame with explicit omittedRequests and permutationDetailsComplete, including source/profile/entry/defines, cache or source path, compiler callback and bytecode-consumer wall time, retries and failures. Failed compiler callbacks may stop before FXC; consumers may create D3D objects or validate bytecode. Oversized raw inputs are rejected before diagnostic metadata copying; stopping recording revokes in-flight probes. Async queued compiler and worker-thread standalone preparation are retained as separate shader_job events, including session job identity, task/generation, QPC/thread IDs, queued/observed/started/inputs/completed/failed/cancelled lifecycle, full bounded permutation inputs before compile, compiler and D3D consumer timings. Limits are 1024 tracked jobs, 1024 queued events, 64 KiB per input and 2 MiB queued inputs; footer asyncShaderDetail counters expose unfinished jobs, rejected jobs and dropped events. Background elapsed wall time never contributes to frame totals or detection; no inference of render-thread activation or contention cause is made. Recording stop does not wait for compiler jobs. Capture-generation changes revoke existing job probes; re-enabling does not revive their clocks. Saturated admission rejects jobs before diagnostic clocks and allocations. HTML retains the first 128 jobs and up to 512 KiB of input records; JSONL is the full bounded export. Frames with standalone requests are saved even without a timing trigger. HTML shows the eight slowest requests in its selected frame independently of pass increases; JSONL retains all captured requests. These overlap enclosing pass times; ordinary profiling alone does not enable them. No new diagnostic work is collected when recording is inactive. Process ID and a clock anchor support offline correlation with a separately requested concurrent WPR trace; the recorder never starts stack sampling. Omit enabled for status; API true starts immediately and false stops or cancels an armed UI start. The UI arms until its menu closes; editing thresholds during a recording finalizes the previous file and starts a new one after the menu closes. pendingStart and restartAfterSettingsChange report UI intent, and previousPath identifies the preceding file; existing files are never overwritten. cpuJumpMs and gpuJumpMs set baseline-relative increases; advanced enables individual frameCpuJumpMs, frameGpuJumpMs, engineCpuJumpMs, csxCpuJumpMs and csxGpuJumpMs instead. Frame means completed OpenVR timing in VR or accepted Present-based timing in SE/AE. VR engine update measures the main update call's elapsed wall time including waits; it is independently timestamped and not an exact engine-frame match. Eligibility uses frame-context snapshots across the update; unknown intervals are not detected, and an eligible update may arrive after opening the menu. Each source and domain has its own median baseline from up to 60 preceding valid eligible observations, with 10 required; it adapts to sustained changes and resets after loading, pause, or open CSX menu. Optional enableCaps enables shared cpuCapMs and gpuCapMs absolute limits, including during warm-up. Limits are 0.1..100 ms and fixed during recording. Dropped OpenVR frames trigger; mispresentations trigger on an increase above their adaptive recent median after 10 eligible observations. worldDetail enables bounded optional coarse world-rendering scopes on the frame-boundary thread; skipped scopes are counted. The journal initialBatchesDetail field records root CPU wall time, thread CPU accounting, PID/TID and exact QPC spans. In VR it subdivides the initial accumulator call through existing batch-step hooks into native batch work, state lookup and wrapper self time, retaining the longest batch spans and unattributed time. SE/AE have root timing only, with unavailable child counts and timings reported as null. Unfinished captures are omitted before writer publication; invalid child intervals preserve valid root duration, and interrupted collection suppresses complete child timings. It does not collect sampled stacks; correlate with a concurrently running WPR SampledProfile/CSwitch/ReadyThread trace. The journal cubemapDetail field records up to 8 engine cubemap invocations per frame with individual CPU/GPU timings, requested faces and per-face observed work counts, immediate caller module/offset, up to 8 input scene roots, and shader-category State::Draw observation counts. Counts are not hardware draws or per-shader GPU timings; input roots and face requests do not prove what was rendered or which consumer requested it. Timings overlap existing pass totals. skylightingDetail records bounded scheduling attempts with movement/refresh/recovery/cadence conditions, separate setup/render/restoration timings and mask shader observations. Its setupCpu breakdown observes culler collection/append, accumulator start/registration, CSX geometry filtering, old-pass cleanup and pass construction through temporary owner-thread observers, with a 65536-scope clock budget per capture. Inclusive CPU spans overlap; self and unattributed times, rejection counts, hook availability/errors and hook-management time are explicit. Unobserved engine work is not labelled as traversal or batch preparation. Observers are removed after each setup, including exception unwinding; ordinary profiling does not install them. In VR, worldDetail also records main-update thread user/kernel CPU accounting and raw execution cycles. Off-CPU time is a coarse estimate of elapsed minus accounted CPU, not a wait cause; failed, regressed or inconsistent counters are explicit. Omitted metadata and allocation failures are explicit. The additional scopes share profiler query capacity, so saturation can make pass timings incomplete. Profiling has overhead. Pass deltas use available values in a preceding eligible frame mean including detected frames, with at least 10 valid values per pass and independent CPU/GPU validity, and are correlations only, including for unmatched OpenVR observations. Native observations are not matched to engine frames; their eligibility uses the arrival frame. Observed frame-index gaps are counted. The bounded JSONL journal records sources, baseline increases, reasons, identity and surrounding frames; pass changes are correlations, not proof of cause. Refuses A/B testing and other measurements. Stop drains briefly; poll finalized and inspect failure, droppedPackets, unmatchedTimingPackets and completeness. worldDetailEffectsHookAvailable reports whether the optional effects hook installed. Completed updates awaiting context at stop are retained separately as unclassified intervals. Profiling adds overhead. New JSONL and matching offline CSX HTML reports are saved under SKSE/CSX/Stutter. Recording automatically continues into numbered parts of at most 256 MiB without resetting baselines, frame ordinals, incident IDs or shader-job identity. A recording has at most 8 parts (2 GiB JSONL), and the writer preserves a 5 GiB free-space reserve, checking at start, rollover, every 4 MiB or two seconds while writing, and before HTML output. Reaching a storage limit finalizes the current part and stops capture with session_size_limit or disk_space_reserve; an oversized record stops with record_size_limit and a failure diagnostic while preserving the preceding finalized data. Space-query failures retain disk_space_check_failed even during startup. No files are deleted or overwritten. Each part has a complete header/footer and adjacent-part links; footer counters are session-cumulative. storageRejectedRecords counts omitted tail records. Status includes part, partBytes, completedParts, currentPath, maximumPartBytes, maximumParts, maximumSessionBytes, minimumFreeBytes and reportsCompleted. bytes covers all JSONL parts. HTML is generated one part at a time only after capture stops; htmlReport identifies the first successfully generated report. Partial report success is reported explicitly. HTML is generated on the existing worker after JSONL finalization; HTML failure does not invalidate JSONL. Status includes reportState (not_requested, pending, generating, ready, partial, failed), htmlReport, reportError and previousHtmlReport. openReport queues the latest completed HTML (the previous one while a new recording is active); openFolder queues this recording directory. Request only one at a time. Both use only recorder-owned paths. Desktop opening runs off the game thread; poll openPending, openMessage and openError for completion or failure. Completion means Windows accepted the handoff, not that the browser is visible.",
				"inputSchema":{"type":"object","properties":{"openReport":{"type":"boolean","description":"Queue the latest completed HTML report in the default browser; poll openPending/openError. Cannot combine with openFolder."},"openFolder":{"type":"boolean","description":"Queue SKSE/CSX/Stutter in the file manager; poll openPending/openError. Cannot combine with openReport."},"enabled":{"type":"boolean","description":"Start recording immediately or stop it, including bounded synchronous and async shader preparation diagnostics. Shader events remain captured during menu settings changes; gameplay stutter detection requires CSX menus to be closed. Inactive recording and ordinary profiling alone collect no runtimeDetail."},"cpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"gpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"advanced":{"type":"boolean","default":false},"worldDetail":{"type":"boolean","default":false,"description":"Enable bounded extra world scopes, InitialBatches CPU batch breakdown (VR), root thread accounting and WPR correlation spans (all runtimes; no stack collection), cubemap timing/caller/input roots/requested and observed face work, Skylighting scheduling/setup/render/restoration, bounded SetupMask CPU interface and filtering/pass-building breakdown with rejection counts, and mask shader counts, plus VR engine-update CPU accounting and off-CPU estimates in the JSONL journal. Does not identify an unverified consumer such as water."},"frameCpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"frameGpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"engineCpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"csxCpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"csxGpuJumpMs":{"type":"number","minimum":0.1,"maximum":100,"default":3},"enableCaps":{"type":"boolean","default":false},"cpuCapMs":{"type":"number","minimum":0.1,"maximum":100,"default":11.6},"gpuCapMs":{"type":"number","minimum":0.1,"maximum":100,"default":11.6},"expectedBuildId":{"type":"string"}},"additionalProperties":false}
			})json";
		devBench->RegisterTool("communityshaders.profiler_recording", recordingDescriptor, &RecordingToolHandler, nullptr);
		if (devBench->GetBuildNumber() >= 10500) {
			static constexpr const char* inspectDescriptor =
				R"({"description":"Reports the Community Shaders profiler diagnostic tool registration and points callers to the top-level communityshaders.profiler tool."})";
			if (auto* extensionDevBench = GetDevBenchToolExtensionInterface()) {
				const bool inserted = extensionDevBench->RegisterToolExtension(
					"inspect",
					"communityshaders.profiler",
					inspectDescriptor,
					&ProfilerInspectExtensionHandler,
					nullptr);
				logger::info(
					"ProfilerDevBenchBridge: registered inspect extension communityshaders.profiler with devbench build {}{}",
					extensionDevBench->GetBuildNumber(),
					inserted ? "" : " (replaced existing handler)");
			} else {
				logger::warn("ProfilerDevBenchBridge: devbench revision-5 interface unavailable; inspect extension not registered");
			}
		}
		g_registered.store(true, std::memory_order_release);
		logger::info(
			"ProfilerDevBenchBridge: registered communityshaders.profiler with devbench build {}",
			devBench->GetBuildNumber());
	}

	bool IsBuilt()
	{
		return true;
	}

	bool IsRegistered()
	{
		return g_registered.load(std::memory_order_acquire);
	}
}

#else

namespace ProfilerDevBenchBridge
{
	void Install() {}

	bool IsBuilt()
	{
		return false;
	}

	bool IsRegistered()
	{
		return false;
	}
}

#endif
