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
			R"({"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. If the first D3D11 GPU frame acquisition fails, that entire frame has no D3D11 GPU sample; independent CPU timing continues. Bounded captures can require more rendered frames under query pressure. Inspect and control the CSX GPU/CPU profiler. enable/disable refuses an active incident recorder; stop it through communityshaders.profiler_recording first. tracy_per_draw_zones reports available and enabled for detailed Tracy State::Draw CPU zones, off by default. Optional boolean enabled changes future draws; omit it for a read-only query. Requires a Tracy build to mutate; unsupported builds return available=false and reject writes. Changes take effect without restarting or recompiling and persist only when settings are saved. This does not enable or disable CSX pass profiling. Detailed Tracy captures can increase CPU overhead and trace memory use; no frame-time improvement is claimed. render_targets inspects approximate D3D11 engine-target intervals and optionally stages ShowRenderTargets with boolean enabled, without saving settings or enabling background capture. Collection requires Profiling Enabled and a visible enabled overlay table or an open Profiling Render Targets section. Closing both views stops collection and releases target queries; allocatedQueries reports the retained count. Target intervals include intervening work and waits, combine VR eyes, exclude NR queue timings and are not added to pass totals. Invalid GPU values are null. cpu_burst_snapshot is a DevBench-only read-only main-thread snapshot of effective feature settings, preset compatibility, accepted-draw counters, OCU state and QPC/process/thread identity; it does not enable profiling or stack recording. accepted_draws reports VR accepted-draw API readiness, callbacks, isolated replays and faults without enabling capture. ocu_foveation reports requested and active peripheral GI sampling and its fallback reason without changing settings or enabling capture. set_ocu_foveation requires boolean enabled, stages this VR-only SSGI setting until settings are saved, and resets history on the next render pass. Timer values and statistics are self time with profiled descendants excluded; topLevelMs and resolvedTotalMs retain inclusive depth-zero GPU time. CPU totals sum CPU self time. status.externalGpuTimings reports NR D3D12 NGX evaluation summed across eyes and regions per sampled frame, with frameId and retained history statistics. These overlapping timings are excluded from timers and all totals. status.externalGpuCaptureActive indicates current GPU capture; no timestamp resources are allocated or new queries/readbacks issued while GPU capture is inactive, including CPU-only profiling. Every response identifies the exact producing DLL. expectedBuildId makes captures fail closed when the loaded binary is not the intended build.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["status","enable","disable","accepted_draws","ocu_foveation","set_ocu_foveation","cpu_burst_snapshot","render_targets","tracy_per_draw_zones"],"default":"status","description":"Status reports timingSemantics=gpu_cpu_self_time and featureViews with ownedRoot, ownedPrefixes (additional owned passes outside ownedRoot), ownedGpu, ownedCpu, sharedPrefixes, coverage and sharedTimingsAreFeatureCost=false. Neural Rendering includes its legacy Upscaling-named evaluation, colour and actor passes without including ordinary DLSS/FSR; views with additional ownedPrefixes sum selected pass self times to avoid nesting overlap. Shared stages include other features and do not isolate incremental cost. Screenshot capture timers are excluded; the VR view retains partial stereo and foveation-related coverage."},"enabled":{"type":"boolean","description":"Required by set_ocu_foveation; optional for render_targets to change its display/capture toggle and tracy_per_draw_zones to change detailed Tracy CPU zone emission. These stage settings without saving them."},"expectedBuildId":{"type":"string","description":"Exact 64-character CSX Build ID required for this operation."}}},"outputSchema":{"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged. If the first D3D11 GPU frame acquisition fails, that entire frame has no D3D11 GPU sample; independent CPU timing continues. Bounded captures can require more rendered frames under query pressure.","type":"object","properties":{"available":{"type":"boolean","description":"For tracy_per_draw_zones, whether this build includes Tracy support."},"enabled":{"type":"boolean","description":"For tracy_per_draw_zones, the requested zone emission preference; a Tracy client connection is still required to capture."},"renderTargets":{"type":"object","properties":{"enabled":{"type":"boolean"},"overlayEnabled":{"type":"boolean"},"profilingEnabled":{"type":"boolean"},"active":{"type":"boolean"},"allocatedQueries":{"type":"integer","minimum":0},"coverage":{"type":"string"},"includedInPassTotals":{"type":"boolean","const":false},"resolvedFrames":{"type":"integer","minimum":0},"invalidFrames":{"type":"integer","minimum":0},"gpuSampleValid":{"type":"boolean"},"timedGpuMs":{"type":["number","null"]},"spanLimitHit":{"type":"boolean"},"bindingLimitHit":{"type":"boolean"},"resourceFailure":{"type":"boolean"},"rows":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"depthStencil":{"type":"integer"},"renderTarget":{"type":"integer"},"drawCalls":{"type":"number"},"gpuMs":{"type":["number","null"]}}}}}},"featureViews":{"type":"array","items":{"type":"object","properties":{"feature":{"type":"string"},"ownedRoot":{"type":"string"},"ownedPrefixes":{"type":"array","items":{"type":"string"},"description":"Additional owned timer prefixes outside ownedRoot. These use selected self-time subtotals in the feature UI."}}}},"status":{"type":"object","properties":{"externalGpuCaptureActive":{"type":"boolean"},"externalGpuTimingsAreIncludedInTotals":{"type":"boolean","const":false},"externalGpuTimings":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"frameId":{"type":"integer"},"gpuMs":{"type":"number"},"avgMs":{"type":"number"},"p95Ms":{"type":"number"},"p99Ms":{"type":"number"},"historyCount":{"type":"integer"}}}}}}}}})";
		devBench->RegisterTool(
			"communityshaders.profiler",
			descriptor,
			&ProfilerToolHandler,
			nullptr);
		static constexpr const char* recordingDescriptor = R"json({
				"description":"Production stutter recorder using continuous CSX CPU/GPU pass profiling. Omit enabled for status; true starts, false stops. Requires Debug/Trace logging to start. The standard Enabled header switch starts recording and temporarily activates profiling if needed, restoring its prior state after the drain; returning to Info only hides the UI and leaves recording active. Mutations run on the owner thread. Thresholds are fixed while recording; stop before changing them. targetFps is the intended application rate (including deliberate half rate); marginMs is the direct Detection threshold (ms) slider value from 0 to 5ms, default 0.5ms. Lower values detect smaller stutters. A 90 FPS target with 0.5ms threshold triggers above 11.61ms. detectWithinBudgetJumps also detects engine-frame interval increases above the median of up to 60 preceding within-budget frames after at least 10 samples; the same margin applies and the baseline adapts to sustained changes. The Dev Tools Stutter recording section is only visible in Debug/Trace; hiding it preserves all settings and recording state. Records engine-frame intervals, frame-matched pass self times and independent completed OpenVR observations. Does not infer exact engine/HMD frame mapping or root cause. Keeps surrounding frames and pass increases versus preceding healthy frames in a bounded JSONL journal. Refuses other measurements. Stop drains briefly without waiting for GPU queries; poll finalized and inspect failure, droppedPackets and per-frame completeness. File limit is 256 MiB. No recording work runs before explicitly starting. Profiling overhead remains while recording.",
				"inputSchema":{"type":"object","properties":{"enabled":{"type":"boolean"},"targetFps":{"type":"number","minimum":10,"maximum":500},"marginMs":{"type":"number","minimum":0,"maximum":5,"default":0.5},"detectWithinBudgetJumps":{"type":"boolean","default":false},"expectedBuildId":{"type":"string"}},"additionalProperties":false}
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
