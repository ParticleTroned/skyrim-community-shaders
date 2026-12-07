#include "Api/ShaderDevBenchBridge.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"

#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Api/ServiceFoundation.h"
#	include "Api/ShaderService.h"
#	include "BuildProvenance.h"
#	include "Globals.h"
#	include "ShaderCache.h"
#	include "Utils/FileSystem.h"
#	include "Utils/ShaderCachePack.h"
#	include "Utils/StringUtils.h"

#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>

#	include <algorithm>
#	include <atomic>
#	include <cstdint>
#	include <exception>
#	include <filesystem>
#	include <functional>
#	include <mutex>
#	include <optional>
#	include <stdexcept>
#	include <string>
#	include <system_error>

namespace
{
	using json = nlohmann::json;
	using CSX::ShaderAPI::MutationAction;
	using CSX::ShaderAPI::MutationReceipt001;
	using CSX::ShaderAPI::MutationRequest001;
	using CSX::ShaderAPI::Preflight001;
	using CSX::ShaderAPI::Snapshot001;
	using CSX::ShaderAPI::Status;
	std::atomic_bool g_registered{ false };

	CSX::Api::ServiceFoundation& Foundation()
	{
		static CSX::Api::ServiceFoundation foundation({ CSX::ShaderAPI::ServiceName, 1, 0, 1 });
		static std::once_flag metadataInitialized;
		std::call_once(metadataInitialized, [&] {
			foundation.SetServerMetadataProvider([] {
				auto producer = BuildProvenance::GetProducer();
				producer["serviceSessionId"] = Foundation().SessionId();
				return producer;
			});
		});
		return foundation;
	}

	const char* StatusName(Status a_status)
	{
		switch (a_status) {
		case Status::kSuccess:
			return "success";
		case Status::kInvalidArgument:
			return "invalid_argument";
		case Status::kStructureTooSmall:
			return "structure_too_small";
		case Status::kUnavailable:
			return "unavailable";
		case Status::kWrongThread:
			return "wrong_thread";
		case Status::kRevisionConflict:
			return "revision_conflict";
		case Status::kPreflightRequired:
			return "preflight_required";
		case Status::kPreflightExpired:
			return "preflight_expired";
		case Status::kPreflightMismatch:
			return "preflight_mismatch";
		case Status::kFeatureNotFound:
			return "feature_not_found";
		case Status::kBusy:
			return "busy";
		case Status::kBlocked:
			return "blocked";
		case Status::kPersistenceFailed:
			return "persistence_failed";
		default:
			return "internal_error";
		}
	}

	std::optional<MutationAction> ParseAction(std::string_view a_action)
	{
		if (a_action == "set_custom_shaders")
			return MutationAction::kSetCustomShaders;
		if (a_action == "set_disk_cache")
			return MutationAction::kSetDiskCache;
		if (a_action == "set_async_compilation")
			return MutationAction::kSetAsyncCompilation;
		if (a_action == "set_skip_unchanged")
			return MutationAction::kSetSkipUnchangedShaders;
		if (a_action == "set_feature_disabled_at_boot")
			return MutationAction::kSetFeatureDisabledAtBoot;
		if (a_action == "clear_memory_cache")
			return MutationAction::kClearMemoryCache;
		if (a_action == "clear_disk_cache")
			return MutationAction::kClearDiskCache;
		if (a_action == "clear_all_caches")
			return MutationAction::kClearAllCaches;
		if (a_action == "restore_previous_disk_cache")
			return MutationAction::kRestorePreviousDiskCache;
		if (a_action == "accept_cache_rebuild")
			return MutationAction::kAcceptCacheRebuild;
		if (a_action == "stop_compilation")
			return MutationAction::kStopCompilation;
		if (a_action == "capture_active_shaders")
			return MutationAction::kCaptureActiveShaders;
		return std::nullopt;
	}

	json CompilationActivityJson(const SIE::ShaderCache& a_cache)
	{
		const auto activity = a_cache.GetCompilationActivity();
		return {
			{ "activityAvailable", true },
			{ "active", activity.pendingTasks != 0 || activity.standaloneRequestsActive != 0 },
			{ "matrixActive", activity.pendingTasks != 0 },
			{ "generation", activity.generation },
			{ "totalTasks", activity.totalTasks },
			{ "completedTasks", activity.completedTasks },
			{ "failedTasks", activity.failedTasks },
			{ "pendingTasks", activity.pendingTasks },
			{ "standaloneRequestsActive", activity.standaloneRequestsActive },
		};
	}

	json SnapshotJson(const Snapshot001& a_snapshot)
	{
		return {
			{ "available", a_snapshot.available != 0 },
			{ "stateRevision", a_snapshot.stateRevision },
			{ "capabilities", a_snapshot.capabilities },
			{ "customShaders", {
								   { "requested", a_snapshot.customShadersRequested != 0 },
								   { "effective", a_snapshot.customShadersEffective != 0 },
								   { "transitionPending", a_snapshot.customShaderTransitionPending != 0 },
							   } },
			{ "diskCache", {
							   { "requested", a_snapshot.diskCacheRequested != 0 },
							   { "active", a_snapshot.diskCacheActive != 0 },
							   { "held", a_snapshot.diskCacheHeld != 0 },
							   { "previousAvailable", a_snapshot.previousCacheAvailable != 0 },
							   { "featureSetChanged", a_snapshot.featureSetChanged != 0 },
							   { "featureSetRevertPending", a_snapshot.featureSetRevertPending != 0 },
						   } },
			{ "persistence", {
								 { "mutationBlocked", a_snapshot.persistentMutationBlocked != 0 },
								 { "saveLoadSafeModeActive", a_snapshot.saveLoadSafeModeActive != 0 },
							 } },
			{ "compilation", {
								 { "active", a_snapshot.compiling != 0 },
								 { "async", a_snapshot.asyncCompilation != 0 },
								 { "skipUnchanged", a_snapshot.skipUnchangedShaders != 0 },
								 { "activeShaderCapture", a_snapshot.activeShaderCapture != 0 },
								 { "totalTasks", a_snapshot.totalTasks },
								 { "completedTasks", a_snapshot.completedTasks },
								 { "failedTasks", a_snapshot.failedTasks },
								 { "currentFailedShaders", a_snapshot.currentFailedShaders },
								 { "memoryCacheHits", a_snapshot.memoryCacheHits },
								 { "diskCacheHits", a_snapshot.diskCacheHits },
								 { "sourceCompiles", a_snapshot.sourceCompiles },
								 { "slowTasks", a_snapshot.slowTasks },
								 { "verySlowTasks", a_snapshot.verySlowTasks },
								 { "heavyTasksInFlight", a_snapshot.heavyTasksInFlight },
								 { "foregroundThreadCount", a_snapshot.foregroundThreadCount },
								 { "backgroundThreadCount", a_snapshot.backgroundThreadCount },
								 { "statisticsText", a_snapshot.statisticsText ? a_snapshot.statisticsText : "" },
							 } },
			{ "provenance", {
								{ "buildId", a_snapshot.buildId ? a_snapshot.buildId : "" },
								{ "shaderCacheAbiId", a_snapshot.shaderCacheAbiId ? a_snapshot.shaderCacheAbiId : "" },
								{ "shaderCompilerIdentity", a_snapshot.shaderCompilerIdentity ? a_snapshot.shaderCompilerIdentity : "" },
							} },
		};
	}

	json RecentFailuresJson(const std::vector<SIE::ShaderCache::CompileFailure>& a_failures)
	{
		json failures = json::array();
		for (const auto& failure : a_failures) {
			failures.push_back({
				{ "key", failure.key },
				{ "path", failure.path },
				{ "error", failure.error },
				{ "epoch", failure.epoch },
				{ "frame", failure.frame },
			});
		}
		return failures;
	}

	json RunOnMainThread(std::function<json()> a_run)
	{
		return CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), std::move(a_run));
	}

	json ReadSnapshot(const CSX::ShaderAPI::Interface001& a_api)
	{
		Snapshot001 snapshot;
		const auto status = a_api.GetSnapshot(a_api.context, &snapshot);
		auto snapshotJson = SnapshotJson(snapshot);
		if (const auto* cache = globals::shaderCache)
			snapshotJson["compilation"].update(CompilationActivityJson(*cache));
		else {
			snapshotJson["compilation"]["activityAvailable"] = false;
			snapshotJson["compilation"]["active"] = nullptr;
		}
		snapshotJson["diskCache"]["installation"] = nullptr;
		if (globals::shaderCache) {
			using Issue = Util::ShaderCachePack::InstallationIssue;
			const auto issue = globals::shaderCache->GetDiskCacheInstallationIssue();
			const bool wrongRuntime = issue == Issue::FlatCacheInVR || issue == Issue::VRCacheInFlat;
			const auto* issueName = "none";
			if (wrongRuntime)
				issueName = "wrong_runtime";
			else if (issue == Issue::InvalidPack)
				issueName = "invalid_pack";
			else if (issue == Issue::NotChecked)
				issueName = "not_checked";
			snapshotJson["diskCache"]["installation"] = {
				{ "issue", issueName },
				{ "cachedRuntime", wrongRuntime ? json(issue == Issue::FlatCacheInVR ? "SE" : "VR") : json(nullptr) },
				{ "requiredRuntime", globals::game::isVR ? "VR" : "SE" },
				{ "repairRequired", Util::ShaderCachePack::RequiresInstallationRepair(issue) },
			};
		}
		snapshotJson["compilation"]["contentDedupeTasks"] = globals::shaderCache ? globals::shaderCache->GetContentDedupeTasks() : 0;
		snapshotJson["compilation"]["activeReuseTasks"] = globals::shaderCache ? globals::shaderCache->GetActiveReuseTasks() : 0;
		snapshotJson["compilation"]["previousReuseTasks"] = globals::shaderCache ? globals::shaderCache->GetPreviousReuseTasks() : 0;
		const auto estimate = globals::shaderCache ? globals::shaderCache->GetCompilationEstimate() : ShaderCompilationEstimate::Snapshot{};
		const bool hasEstimate = estimate.enabled;
		snapshotJson["compilation"]["estimate"] = {
			{ "enabled", estimate.enabled },
			{ "active", estimate.active }, { "calibrated", estimate.calibrated },
			{ "elapsedMs", estimate.elapsedMs },
			{ "remainingMs", hasEstimate ? json(estimate.remainingMs) : json(nullptr) },
			{ "lowerRemainingMs", hasEstimate ? json(estimate.lowerRemainingMs) : json(nullptr) },
			{ "upperRemainingMs", hasEstimate ? json(estimate.upperRemainingMs) : json(nullptr) },
			{ "learnedFraction", estimate.learnedFraction },
			{ "sourceSamples", estimate.sourceSamples }, { "workers", estimate.workers }
		};
		snapshotJson["compilation"]["recentFailures"] = globals::shaderCache ?
		                                                    RecentFailuresJson(globals::shaderCache->GetRecentCompileFailures()) :
		                                                    json::array();
		return { { "status", StatusName(status) }, { "snapshot", std::move(snapshotJson) } };
	}

	MutationRequest001 ParseMutation(const json& a_args, std::string& a_feature, std::string& a_token)
	{
		if (!a_args.contains("mutation") || !a_args["mutation"].is_object())
			throw std::runtime_error("mutation object is required");
		const auto& mutation = a_args["mutation"];
		const auto actionName = mutation.value("action", std::string{});
		const auto action = ParseAction(actionName);
		if (!action)
			throw std::runtime_error("mutation.action is unknown");
		if (!mutation.contains("expectedStateRevision") || !mutation["expectedStateRevision"].is_number_unsigned())
			throw std::runtime_error("mutation.expectedStateRevision is required and must be unsigned");
		std::uint64_t flags = CSX::ShaderAPI::kMutationNone;
		if (mutation.value("persist", false))
			flags |= CSX::ShaderAPI::kMutationPersist;
		if (mutation.value("allowDisruptive", false))
			flags |= CSX::ShaderAPI::kMutationAllowDisruptive;
		if (mutation.value("allowDestructive", false))
			flags |= CSX::ShaderAPI::kMutationAllowDestructive;
		a_feature = mutation.value("featureName", std::string{});
		a_token = mutation.value("preflightToken", std::string{});
		return {
			.structSize = sizeof(MutationRequest001),
			.action = *action,
			.expectedStateRevision = mutation["expectedStateRevision"].get<std::uint64_t>(),
			.flags = flags,
			.boolValue = mutation.value("value", false) ? 1u : 0u,
			.featureName = a_feature.empty() ? nullptr : a_feature.c_str(),
			.preflightToken = a_token.empty() ? nullptr : a_token.c_str(),
		};
	}

	json BuildResult(const json& a_args)
	{
		const auto action = a_args.value("action", std::string{});
		const bool knownAction = action == "registry" || action == "snapshot" || action == "features" ||
		                         action == "preflight" || action == "execute" || action == "backgroundCompile" ||
		                         action == "exportTrace" || action == "compilationStatus";
		if (!knownAction)
			return Foundation().MakeError(a_args, "unknown_action", "action is not supported", "validation", false, "action");
		if (action == "registry") {
			auto response = Foundation().MakeEnvelope(a_args, true);
			response["result"] = {
				{ "service", CSX::ShaderAPI::ServiceName },
				{ "major", CSX::ShaderAPI::ServiceMajor },
				{ "minor", CSX::ShaderAPI::ServiceMinor },
				{ "schemaRevision", CSX::ShaderAPI::SchemaRevision },
				{ "capabilities", CSX::ShaderAPI::ServiceCapabilities },
				{ "mainThreadAffine", true },
				{ "registryMainThreadAffine", false },
				{ "backgroundCompileMainThreadAffine", false },
				{ "exportTraceMainThreadAffine", false },
				{ "compilationStatusMainThreadAffine", false },
				{ "preflightTokenLifetimeMs", 30000 },
				{ "actions", json::array({ "registry", "snapshot", "features", "preflight", "execute", "backgroundCompile", "exportTrace", "compilationStatus" }) },
				{ "statusCodes", json::array({
									 "success",
									 "invalid_argument",
									 "structure_too_small",
									 "unavailable",
									 "wrong_thread",
									 "revision_conflict",
									 "preflight_required",
									 "preflight_expired",
									 "preflight_mismatch",
									 "feature_not_found",
									 "busy",
									 "blocked",
									 "persistence_failed",
									 "internal_error",
								 }) },
				{ "mutations", json::array({
								   "set_custom_shaders",
								   "set_disk_cache",
								   "set_async_compilation",
								   "set_skip_unchanged",
								   "set_feature_disabled_at_boot",
								   "clear_memory_cache",
								   "clear_disk_cache",
								   "clear_all_caches",
								   "restore_previous_disk_cache",
								   "accept_cache_rebuild",
								   "stop_compilation",
								   "capture_active_shaders",
							   }) },
			};
			return response;
		}
		if (action == "compilationStatus") {
			const auto* cache = globals::shaderCache;
			if (!cache)
				return Foundation().MakeError(a_args, "service_unavailable", "shader cache is not initialized", "dispatch", true);
			auto response = Foundation().MakeEnvelope(a_args, true);
			response["result"] = {
				{ "action", "compilationStatus" },
				{ "compilation", CompilationActivityJson(*cache) },
			};
			return response;
		}
		if (action == "backgroundCompile") {
			auto* cache = globals::shaderCache;
			if (!cache)
				return Foundation().MakeError(a_args, "service_unavailable", "shader cache is not initialized", "dispatch", true);
			const bool wasEnabled = cache->SetBackgroundCompilation(true);
			auto response = Foundation().MakeEnvelope(a_args, true);
			response["result"] = {
				{ "action", "backgroundCompile" },
				{ "backgroundCompilation", true },
				{ "changed", !wasEnabled },
			};
			return response;
		}
		if (action == "exportTrace") {
			auto* cache = globals::shaderCache;
			if (!cache)
				return Foundation().MakeError(a_args, "service_unavailable", "shader cache is not initialized", "dispatch", true);
			if (cache->IsCompiling())
				return Foundation().MakeError(a_args, "busy", "wait for the current shader build to finish", "dispatch", true);

			const auto logPath = Util::PathHelpers::GetLogPath();
			if (logPath.empty())
				return Foundation().MakeError(a_args, "service_unavailable", "Community Shaders log directory is unavailable", "dispatch", true);
			const auto logDirectory = logPath.parent_path();
			std::filesystem::path destination = logDirectory / "compile-trace.json";
			if (a_args.contains("path")) {
				if (!a_args["path"].is_string())
					return Foundation().MakeError(a_args, "invalid_path", "path must be a string", "validation", false, "path");
				const auto& pathText = a_args["path"].get_ref<const std::string&>();
				if (pathText.find('\0') != std::string::npos)
					return Foundation().MakeError(a_args, "invalid_path", "path must not contain null characters", "validation", false, "path");
				std::filesystem::path requested;
				try {
					requested = std::filesystem::u8path(pathText);
				} catch (const std::system_error&) {
					return Foundation().MakeError(a_args, "invalid_path", "path must be valid UTF-8", "validation", false, "path");
				}
				const bool hasParentTraversal = std::any_of(
					requested.begin(), requested.end(), [](const auto& a_part) { return a_part == ".."; });
				if (requested.empty() || requested.filename().empty() || requested.is_absolute() ||
					requested.has_root_name() || requested.has_root_directory() || hasParentTraversal) {
					return Foundation().MakeError(
						a_args,
						"invalid_path",
						"path must name a file below the Community Shaders log directory",
						"validation",
						false,
						"path");
				}
				destination = (logDirectory / requested).lexically_normal();
			}
			std::error_code pathError;
			const auto resolvedDestination = std::filesystem::weakly_canonical(destination, pathError);
			if (pathError || !Util::IsPathWithinDirectory(logDirectory, resolvedDestination)) {
				return Foundation().MakeError(
					a_args,
					"invalid_path",
					"path must resolve below the Community Shaders log directory",
					"validation",
					false,
					"path");
			}
			destination = resolvedDestination;

			if (!cache->ExportCompileTrace(destination)) {
				return Foundation().MakeError(
					a_args,
					"export_failed",
					"trace export failed or the current build has no task records; check CSX.log",
					"dispatch",
					false);
			}
			auto response = Foundation().MakeEnvelope(a_args, true);
			response["result"] = {
				{ "action", "exportTrace" },
				{ "path", Util::PathToUtf8(destination) },
				{ "success", true },
			};
			return response;
		}
		if (action == "preflight" || action == "execute") {
			// Validate the JSON contract before entering the game-thread dispatch.
			// The request is rebuilt in the task so its borrowed string pointers are local.
			try {
				std::string feature;
				std::string token;
				(void)ParseMutation(a_args, feature, token);
			} catch (const std::exception& e) {
				return Foundation().MakeError(a_args, "invalid_mutation", e.what(), "validation", false, "mutation");
			}
		}

		auto result = RunOnMainThread([action, a_args] {
			const auto* api = CSX::Api::GetShaderService001();
			if (!api)
				return json{ { "error", "shader API unavailable" } };
			if (action == "snapshot")
				return ReadSnapshot(*api);
			if (action == "features") {
				json features = json::array();
				const auto count = api->GetFeatureCount(api->context);
				for (std::uint32_t index = 0; index < count; ++index) {
					CSX::ShaderAPI::FeatureDescriptor001 feature;
					const auto status = api->GetFeatureDescriptor(api->context, index, &feature);
					if (status != Status::kSuccess)
						continue;
					features.push_back({
						{ "shortName", feature.shortName ? feature.shortName : "" },
						{ "displayName", feature.displayName ? feature.displayName : "" },
						{ "version", feature.version ? feature.version : "" },
						{ "category", feature.category ? feature.category : "" },
						{ "shaderDefine", feature.shaderDefine ? feature.shaderDefine : "" },
						{ "loadFailure", feature.loadFailure ? feature.loadFailure : "" },
						{ "loaded", feature.loaded != 0 },
						{ "disabledAtBoot", feature.disabledAtBoot != 0 },
						{ "runtimeDisabledByMissingDependency", feature.runtimeDisabledByMissingDependency != 0 },
						{ "core", feature.core != 0 },
						{ "visibleInMenu", feature.visibleInMenu != 0 },
						{ "hiddenFromUser", feature.hiddenFromUser != 0 },
						{ "supportsVR", feature.supportsVR != 0 },
						{ "contributesShaderDefines", feature.contributesShaderDefines != 0 },
					});
				}
				return json{ { "count", count }, { "features", std::move(features) } };
			}
			if (action == "preflight" || action == "execute") {
				std::string feature;
				std::string token;
				auto request = ParseMutation(a_args, feature, token);
				if (action == "preflight") {
					Preflight001 preflight;
					const auto status = api->Preflight(api->context, &request, &preflight);
					return json{
						{ "status", StatusName(status) },
						{ "allowed", preflight.allowed != 0 },
						{ "disruptive", preflight.disruptive != 0 },
						{ "destructive", preflight.destructive != 0 },
						{ "restartRequired", preflight.restartRequired != 0 },
						{ "shaderRecompileExpected", preflight.shaderRecompileExpected != 0 },
						{ "stateRevision", preflight.stateRevision },
						{ "requiredFlags", preflight.requiredFlags },
						{ "preflightToken", preflight.token ? preflight.token : "" },
						{ "reasonCode", preflight.reasonCode ? preflight.reasonCode : "" },
						{ "message", preflight.message ? preflight.message : "" },
					};
				}
				MutationReceipt001 receipt;
				const auto status = api->Execute(api->context, &request, &receipt);
				return json{
					{ "status", StatusName(status) },
					{ "applied", receipt.applied != 0 },
					{ "changed", receipt.changed != 0 },
					{ "pending", receipt.pending != 0 },
					{ "restartRequired", receipt.restartRequired != 0 },
					{ "shaderRecompileExpected", receipt.shaderRecompileExpected != 0 },
					{ "persistenceRequested", receipt.persistenceRequested != 0 },
					{ "persisted", receipt.persisted != 0 },
					{ "previousStateRevision", receipt.previousStateRevision },
					{ "stateRevision", receipt.stateRevision },
					{ "message", receipt.message ? receipt.message : "" },
					{ "current", ReadSnapshot(*api) },
				};
			}
			return json{ { "error", "validated action was not dispatched" } };
		});
		if (result.contains("error")) {
			const auto message = result.value("detail", result.value("error", std::string("shader API dispatch failed")));
			return Foundation().MakeError(a_args, "main_thread_dispatch_failed", message, "dispatch", true);
		}
		auto response = Foundation().MakeEnvelope(a_args, true);
		response["result"] = std::move(result);
		return response;
	}

	void ToolHandler(void*, const char* a_argsJson, void* a_sink, DevBenchAPI::WriteFn a_write) noexcept
	{
		json output;
		try {
			json args = a_argsJson && *a_argsJson ? json::parse(a_argsJson) : json::object();
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args)) {
				output = Foundation().MakeError(
					args,
					mismatch->value("code", std::string("producer_mismatch")),
					mismatch->value("error", std::string("loaded CSX build does not match the request")),
					"validation",
					false,
					"expectedBuildId");
			} else {
				output = Foundation().Dispatch(args, &BuildResult);
			}
		} catch (const std::exception& e) {
			output = Foundation().MakeError(json::object(), "invalid_request", e.what());
		} catch (...) {
			output = Foundation().MakeError(json::object(), "internal_error", "unknown shader API error", "dispatch", true);
		}
		try {
			const auto serialized = CSX::Api::DumpForDevBench(output);
			a_write(a_sink, serialized.c_str());
		} catch (...) {
			a_write(a_sink, R"({"ok":false,"error":{"code":"serialization_failed"}})");
		}
	}
}

namespace CSX::Api::ShaderDevBenchBridge
{
	void Install()
	{
		if (g_registered.load(std::memory_order_acquire))
			return;
		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench) {
			logger::info("ShaderDevBenchBridge: devbench host not present; shader API tool not registered");
			return;
		}
		const char* descriptor = R"({
			"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. Versioned CSX shader, feature, compilation, and cache lifecycle API. Disk-cache rollback flags in each snapshot come from one publication. compilationStatus returns result.compilation on the request thread without game-thread dispatch. Use a fresh commandId for each sample; repeated commands replay their original receipt. It exposes the same activity fields as snapshot.compilation: activityAvailable, active, matrixActive, generation, totalTasks, completedTasks, failedTasks, pendingTasks and standaloneRequestsActive. Queue counters are copied together under their writer lock; standalone activity is sampled while that lock holds. active covers pending matrix tasks or active standalone requests; matrix counters exclude standalone work and discarded stale tasks. generation is the observed queue invalidation epoch; a clear can retain old counters until its bookkeeping finishes. standaloneRequestsActive counts validated synchronous cache requests through cache lookup, compilation, shader acceptance and immediate persistence, even across a matrix clear. It excludes future requests, work before cache entry and deferred disk writes; idle is not a feature-readiness guarantee. An unavailable cache returns an error for compilationStatus and activityAvailable=false, active=null in snapshots. Other compilation counters and estimates remain independently sampled. Activity tracking is compiled only with DEVBENCH_BRIDGE_ENABLED. snapshot.compilation.estimate exposes the read-only startup UI ETA with elapsed and remaining milliseconds, heuristic bounds, enabled/calibration status, learned fraction, source sample count and dispatch capacity capped by remaining tasks. Unmeasured costs adapt from median measured-to-default ratios across at least three categories in the same shader stage, with three source samples per category. Calibration requires direct measurements or a calibrated stage model to support half the remaining cost; inferred stage costs do not increase learnedFraction. The UI labels the central total separately from its heuristic range. Remaining times are available immediately, including before calibration, null when disabled and zero when enabled but idle. Startup timing history is retained beside CSX.log as CSX-CompileTimeHistory.json and checkpointed as tasks complete at most every five seconds, with a final flush at DataLoaded. The model is detached before waiting for active writers, and all history I/O drains before startup returns. ETA collection stops at DataLoaded, including when background compilation continues. Observation never schedules compilation. snapshot.diskCache.installation reports the boot admission issue (not_checked, none, wrong_runtime, invalid_pack) without triggering cache admission, cachedRuntime when mismatched, requiredRuntime (SE includes AE), and repairRequired. Rejected installations require resolving the installation or access problem and restarting; accept_cache_rebuild is blocked with cache_installation_repair_required. snapshot.compilation.sourceCompiles counts actual compiler invocations; contentDedupeTasks counts tasks reusing identical preprocessed bytecode across different shader keys. activeReuseTasks counts matching content in installed packs or the active loose cache; previousReuseTasks counts matching content in the loose rollback cache. snapshot.compilation.recentFailures contains the last 32 source compile failures as {key,path,error,epoch,frame}; error text is capped at 2000 bytes. Mutations use preflight followed by execute with the exact same arguments and returned token. backgroundCompile releases the boot compile wait and wakes the dispatcher to apply the background thread budget. exportTrace writes completed task timings as Chrome Trace JSON after a build finishes. set_skip_unchanged permits only content-verified disk hits when true; false skips disk reads while preserving disk writes.",
			"inputSchema":{
				"type":"object",
				"required":["contractMajor","clientId","commandId","action"],
				"properties":{
					"contractMajor":{"type":"integer","const":1},
					"clientId":{"type":"string","minLength":1,"maxLength":128},
					"commandId":{"type":"string","minLength":1,"maxLength":128},
					"expectedBuildId":{"type":"string"},
					"action":{"type":"string","enum":["registry","snapshot","features","preflight","execute","backgroundCompile","exportTrace","compilationStatus"],"description":"compilationStatus returns read-only activity counters without game-thread dispatch; use a fresh commandId per sample. snapshot includes compilation.contentDedupeTasks for shared bytecode and activeReuseTasks/previousReuseTasks for verified disk content reuse. backgroundCompile enables demand-only background compilation, drops unstarted startup precompiles that no draw or explicit compile requested, and wakes the dispatcher; result.changed reports whether the mode changed."},
					"path":{"type":"string","description":"exportTrace only: UTF-8 destination relative to the Community Shaders log directory; defaults to compile-trace.json. The returned path is UTF-8. Null characters, malformed UTF-8 and paths outside that directory are rejected."},
					"mutation":{
						"type":"object",
						"required":["action","expectedStateRevision"],
						"properties":{
							"action":{"type":"string","enum":["set_custom_shaders","set_disk_cache","set_async_compilation","set_skip_unchanged","set_feature_disabled_at_boot","clear_memory_cache","clear_disk_cache","clear_all_caches","restore_previous_disk_cache","accept_cache_rebuild","stop_compilation","capture_active_shaders"]},
							"expectedStateRevision":{"type":"integer","minimum":0},
							"value":{"type":"boolean","description":"For set_skip_unchanged, true permits verified disk reuse; false forces source compilation for disk requests while retaining disk writes."},
							"featureName":{"type":"string"},
							"persist":{"type":"boolean"},
							"allowDisruptive":{"type":"boolean"},
							"allowDestructive":{"type":"boolean"},
							"preflightToken":{"type":"string"}
						}
					}
				}
			},
			"outputSchema":{
				"type":"object",
				"$defs":{
					"compilationActivity":{
						"type":"object",
						"required":["activityAvailable","active"],
						"properties":{
							"activityAvailable":{"type":"boolean"},
							"active":{"type":["boolean","null"],"description":"Pending matrix work or active standalone requests; null if unavailable. A momentary sample, not a readiness guarantee."},
							"matrixActive":{"type":"boolean"},
							"generation":{"type":"integer","minimum":0,"description":"Observed invalidation epoch; old counters may persist until clear bookkeeping finishes."},
							"totalTasks":{"type":"integer","minimum":0},
							"completedTasks":{"type":"integer","minimum":0},
							"failedTasks":{"type":"integer","minimum":0},
							"pendingTasks":{"type":"integer","minimum":0,"description":"Saturating total minus completed and failed; excludes discarded stale tasks."},
							"standaloneRequestsActive":{"type":"integer","minimum":0,"description":"Entered synchronous standalone cache requests, including cache hits and shader creation; excludes future requests and deferred writes."}
						},
						"if":{"properties":{"activityAvailable":{"const":true}},"required":["activityAvailable"]},
						"then":{
							"required":["matrixActive","generation","totalTasks","completedTasks","failedTasks","pendingTasks","standaloneRequestsActive"],
							"properties":{"active":{"type":"boolean"}}
						},
						"else":{"properties":{"active":{"type":"null"}}}
					}
				},
				"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged. Disk-cache rollback flags in each snapshot are coherent; installation remains not_checked until boot admission finishes, then remains fixed. Compilation activity counters are coherent within their sample; other counters may advance independently.",
				"properties":{
					"result":{
						"type":"object",
						"properties":{
							"compilation":{"$ref":"#/$defs/compilationActivity"},
							"snapshot":{
								"type":"object",
								"properties":{
									"compilation":{
										"type":"object",
										"allOf":[{"$ref":"#/$defs/compilationActivity"}],
										"properties":{
											"estimate":{
												"type":"object",
												"description":"Read-only startup UI ETA. Disabled after startup with no in-game learning. Remaining times are available immediately, including before calibration, null when disabled, and zero when enabled but idle. Startup timing history is checkpointed beside CSX.log as CSX-CompileTimeHistory.json at most every five seconds as tasks complete, and flushed at DataLoaded. The UI shows the central total and a labelled range. Unmeasured costs adapt from at least three measured categories in the same stage. Calibration requires direct measurements or a calibrated stage model to support half the remaining cost. Bounds are heuristic, not a statistical confidence interval.",
												"properties":{
													"enabled":{"type":"boolean"},
													"active":{"type":"boolean"},
													"calibrated":{"type":"boolean","description":"Diagnostic measurement coverage; false does not hide the initial estimate."},
													"elapsedMs":{"type":"number","minimum":0},
													"remainingMs":{"type":["number","null"],"minimum":0},
													"lowerRemainingMs":{"type":["number","null"],"minimum":0},
													"upperRemainingMs":{"type":["number","null"],"minimum":0},
													"learnedFraction":{"type":"number","minimum":0,"maximum":1,"description":"Fraction of remaining cost supported by direct measurements; inferred stage costs do not increase this fraction."},
													"sourceSamples":{"type":"integer","minimum":0},
													"workers":{"type":"integer","minimum":0,"description":"Dispatch capacity capped by remaining tasks; active jobs retain their individual tail estimates."}
												}
											}
										}
									},
									"diskCache":{
										"type":"object",
										"properties":{
											"installation":{
												"type":["object","null"],
												"description":"Null when the shader cache is unavailable. not_checked means admission has not completed. none means no managed installation rejection, including when no managed cache is installed.",
												"required":["issue","cachedRuntime","requiredRuntime","repairRequired"],
												"properties":{
													"issue":{"type":"string","enum":["not_checked","none","wrong_runtime","invalid_pack"]},
													"cachedRuntime":{"enum":["SE","VR",null],"description":"Known opposite runtime; otherwise null."},
													"requiredRuntime":{"type":"string","enum":["SE","VR"],"description":"SE covers Skyrim SE and AE."},
													"repairRequired":{"type":"boolean"}
												}
											}
										}
									}
								}
							}
						}
					}
				}
			}
		})";
		devBench->RegisterTool("communityshaders.shader_api", descriptor, &ToolHandler, nullptr);
		g_registered.store(true, std::memory_order_release);
		logger::info("ShaderDevBenchBridge: registered communityshaders.shader_api with devbench build {}", devBench->GetBuildNumber());
	}

	bool IsRegistered()
	{
		return g_registered.load(std::memory_order_acquire);
	}
}

#else

namespace CSX::Api::ShaderDevBenchBridge
{
	void Install() {}
	bool IsRegistered() { return false; }
}

#endif
