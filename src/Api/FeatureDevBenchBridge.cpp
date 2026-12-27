#include "Api/FeatureDevBenchBridge.h"
#include "Features/Skin.h"
#include "LegacyUtilityCompatibility.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"

#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Diagnostics/SunReceiverTrace.h"
#	include "Diagnostics/PerformanceCostExperiments.h"
#	include "Diagnostics/GpuCrashDiagnostics.h"
#	include "EngineFixes/SunShadowReceiverFix.h"
#	include "EngineFixes/LightListSearchFix.h"
#	include "EngineFixes/EmptyOverlayCullFix.h"
#	include "EngineFixes/ShadowCasterFlagFix.h"
#	include "EngineFixes/VRAlphaPassListFix.h"
#	include "EngineFixes/VRAlphaSort.h"
#	include "Api/FeatureService.h"
#	include "Features/TextureStreaming.h"
#	include "Features/LightLimitFix.h"
#	include "Features/TerrainBlending.h"
#	include "Features/TerrainTessellation.h"
#	include "Features/Wetterness.h"
#	include "Features/Wetterness/WaterRainRipples.h"
#	include "Features/ReverseZ.h"
#	include "Features/TerrainSeams.h"
#	include "Features/FurShells.h"
#	include "Features/DetailMaps.h"
#	include "Features/Skylighting.h"
#	include "Features/SnowCover.h"
#	include "Features/SeasonalWeather.h"
#	include "Features/Upscaling.h"
#	include "TruePBR.h"
#	include "Features/LightLimitFix/ShadowCulling.h"
#	include "Features/LightLimitFix/LightAttach.h"
#	include "Features/TextureStreaming/Settings.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"
#	include "FeatureIssues.h"
#	include "Globals.h"
#	include "Api/FeatureSettingsMutation.h"
#	include "Utils/GpuMemoryBudget.h"
#	include "PresetCompatibility.h"
#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>
#	include <atomic>
#	include <cmath>
#	include <exception>
#	include <functional>
#	include <mutex>
#	include <optional>
#	include <stdexcept>
#	include <string>

namespace
{
	using json = nlohmann::json;
	using namespace CSX::FeatureAPI;
	using CSX::Api::RunFeatureControl;
	constexpr auto DevBenchSchemaRevision = 55;
	std::atomic_bool g_registered{ false };

	CSX::Api::ServiceFoundation& Foundation()
	{
		static CSX::Api::ServiceFoundation value({ ServiceName, 1, 1, DevBenchSchemaRevision });
		static std::once_flag once;
		std::call_once(once, [&] { value.SetServerMetadataProvider([] { auto p = BuildProvenance::GetProducer(); p["serviceSessionId"] = Foundation().SessionId(); return p; }); });
		return value;
	}

	const char* StatusName(Status value)
	{
		switch (value) {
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
		case Status::kBlocked:
			return "blocked";
		case Status::kPersistenceFailed:
			return "persistence_failed";
		default:
			return "internal_error";
		}
	}

	json OnMain(std::function<json()> run)
	{
		return CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), std::move(run));
	}

	json SnapshotJson(const Snapshot001& v)
	{
		return { { "available", v.available != 0 }, { "persistentMutationBlocked", v.persistentMutationBlocked != 0 },
			{ "saveLoadSafeModeActive", v.saveLoadSafeModeActive != 0 }, { "featureCount", v.featureCount },
			{ "loadedFeatureCount", v.loadedFeatureCount }, { "activeConstraintCount", v.activeConstraintCount },
			{ "stateRevision", v.stateRevision }, { "capabilities", v.capabilities }, { "buildId", v.buildId ? v.buildId : "" } };
	}

	json FeatureIssueJson(const FeatureIssues::FeatureIssueInfo& issue)
	{
		return {
			{ "shortName", issue.shortName },
			{ "displayName", issue.displayName },
			{ "version", issue.version },
			{ "issueType", magic_enum::enum_name(issue.issueType) },
			{ "rejectionReason", issue.rejectionReason },
			{ "replacementFeature", issue.replacementFeature },
			{ "replacementFeatureDisplayName", issue.replacementFeatureDisplayName },
			{ "replacementFeatureInstalled", issue.replacementFeatureInstalled },
			{ "replacementFeatureModLink", issue.replacementFeatureModLink },
			{ "userMessage", issue.userMessage },
			{ "minimumVersionRequired", issue.minimumVersionRequired },
			{ "modifiedShaderDirectory", issue.modifiedShaderDirectory },
			{ "iniPath", issue.iniPath },
			{ "removedInVersion", issue.removedInVersion.string(".") },
		};
	}

	MutationRequest001 Mutation(const json& args, std::string& feature, std::string& token)
	{
		if (!args.contains("mutation") || !args["mutation"].is_object())
			throw std::runtime_error("mutation object is required");
		const auto& m = args["mutation"];
		if (m.value("action", std::string{}) != "set_disabled_at_boot")
			throw std::runtime_error("mutation.action is unknown");
		if (!m.contains("expectedStateRevision") || !m["expectedStateRevision"].is_number_unsigned())
			throw std::runtime_error("mutation.expectedStateRevision is required and must be unsigned");
		feature = m.value("featureShortName", std::string{});
		token = m.value("preflightToken", std::string{});
		std::uint64_t flags = 0;
		if (m.value("persist", false))
			flags |= kMutationPersist;
		if (m.value("allowDisruptive", false))
			flags |= kMutationAllowDisruptive;
		return { .structSize = sizeof(MutationRequest001), .action = MutationAction::kSetDisabledAtBoot, .expectedStateRevision = m["expectedStateRevision"].get<std::uint64_t>(), .flags = flags, .featureShortName = feature.empty() ? nullptr : feature.c_str(), .disabled = m.value("disabled", false) ? 1u : 0u, .preflightToken = token.empty() ? nullptr : token.c_str() };
	}

	json StreamingPressureResult(const json& args)
	{
		std::optional<StreamingTextures::PressureSimulationRequest> request;
		try {
			for (const auto& [name, value] : args.items()) {
				(void)value;
				if (name != "action" && name != "contractMajor" && name != "clientId" && name != "commandId" &&
					name != "expectedBuildId" && name != "pressureSimulation")
					throw std::invalid_argument("Unknown texture_streaming_pressure argument");
			}
			if (args.contains("pressureSimulation"))
				request = StreamingTextures::ParsePressureSimulation(args.at("pressureSimulation"));
		} catch (const std::exception& e) {
			return Foundation().MakeError(args, "invalid_pressure_simulation", e.what(), "validation", false, "pressureSimulation");
		}
		auto result = OnMain([request] {
			auto& streaming = TextureStreaming::Instance();
			if (request) {
				if (request->durationMilliseconds && (!streaming.loaded || streaming.GetStatus().at("externalStreamingConflict").get<bool>()))
					return json{ { "errorCode", "feature_unavailable" }, { "error", "Texture Streaming feature is unavailable" } };
				if (!Util::GpuMemoryBudget::Get().ConfigureStreamingPressure(globals::d3d::device, request->durationMilliseconds, request->freeMiB))
					return json{ { "errorCode", "budget_unavailable" }, { "error", "Pressure test requires fresh physical GPU memory telemetry" } };
			}
			return streaming.GetStatus();
		});
		if (result.contains("error"))
			return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")),
				result.at("error"), "admission", result.value("errorCode", std::string{}) == "budget_unavailable");
		auto response = Foundation().MakeEnvelope(args, true);
		response["result"] = std::move(result);
		return response;
	}

	json ControlAntiLag2(const json& args)
	{
		for (const auto& [name, value] : args.items()) {
			(void)value;
			if (name != "action" && name != "contractMajor" && name != "clientId" && name != "commandId" &&
				name != "expectedBuildId" && name != "antiLag2")
				throw std::invalid_argument("Unknown anti_lag2 argument");
		}
		auto& upscaling = globals::features::upscaling;
		const auto before = upscaling.dx12SwapChain.GetAntiLag2Status();
		if (const auto patch = args.find("antiLag2"); patch != args.end()) {
			if (!patch->is_object() || patch->size() != 1 || !patch->contains("enabled") || !patch->at("enabled").is_boolean())
				throw std::invalid_argument("antiLag2 requires exactly one boolean enabled field");
			const bool enabled = patch->at("enabled").get<bool>();
			if (enabled && (!upscaling.loaded || !upscaling.IsFrameGenerationDx12PathActive() ||
							   !before.available || before.faulted || before.suspended))
				throw std::invalid_argument("Anti-Lag 2 requires a healthy supported AMD SE/AE FSR Frame Generation session");
			upscaling.settings.antiLag2Enabled = enabled;
			upscaling.dx12SwapChain.RequestAntiLag2(enabled);
		}
		const auto status = upscaling.dx12SwapChain.GetAntiLag2Status();
		return { { "antiLag2", { { "available", status.available && upscaling.IsFrameGenerationDx12PathActive() },
								   { "enabled", upscaling.settings.antiLag2Enabled }, { "requested", status.requested },
								   { "active", status.active && upscaling.IsFrameGenerationDx12PathActive() },
								   { "driverEnabled", status.driverEnabled }, { "disableConfirmed", status.disableConfirmed },
								   { "suspended", status.suspended }, { "faulted", status.faulted },
								   { "resultCode", static_cast<int32_t>(status.result) }, { "disableResultCode", static_cast<int32_t>(status.disableResult) },
								   { "lastOperation", status.operation }, { "sessionOnly", true }, { "latencyMeasured", false }, { "fpsLimit", 0 } } } };
	}

	json ControlLightDiagnostics(const json& args)
	{
		for (const auto& [name, value] : args.items()) {
			(void)value;
			if (name != "action" && name != "contractMajor" && name != "clientId" && name != "commandId" &&
				name != "expectedBuildId" && name != "lightDiagnostics")
				throw std::invalid_argument("Unknown light_diagnostics argument");
		}
		auto& feature = globals::features::lightLimitFix;
		const auto patch = args.find("lightDiagnostics");
		if (patch != args.end() && (!patch->is_object() || patch->size() != 1 ||
									   !patch->contains("capture") || !patch->at("capture").is_boolean()))
			throw std::invalid_argument("lightDiagnostics requires exactly one boolean capture field");
		if (patch != args.end() && patch->at("capture").get<bool>()) {
			if (!feature.GetLightCountDiagnostics().at("available").get<bool>())
				return { { "error", "Light diagnostics require available Light Limit Fix" }, { "errorCode", "feature_unavailable" } };
			const auto requestedCaptureId = feature.RequestLightCountDiagnostics();
			auto status = feature.GetLightCountDiagnostics();
			status["requestedCaptureId"] = requestedCaptureId;
			return { { "lightDiagnostics", std::move(status) } };
		}
		return { { "lightDiagnostics", feature.GetLightCountDiagnostics() } };
	}

	void AddLightDiagnosticsSchema(json& spec)
	{
		spec["inputSchema"]["properties"]["action"]["enum"].push_back("light_diagnostics");
		spec["inputSchema"]["properties"]["lightDiagnostics"] = {
			{ "type", "object" }, { "additionalProperties", false }, { "required", { "capture" } },
			{ "properties", { { "capture", { { "type", "boolean" } } } } }
		};
		const json count{ { "type", "integer" }, { "minimum", 0 } };
		spec["outputSchema"]["properties"]["result"]["properties"]["lightDiagnostics"] = {
			{ "type", "object" }, { "additionalProperties", false }, { "required", { "available", "captureId", "status", "requestedFrame", "sample" } },
			{ "properties", { { "available", { { "type", "boolean" } } },
								{ "captureId", count }, { "requestedCaptureId", count },
								{ "status", { { "type", "string" }, { "enum", { "idle", "pending", "complete", "expired", "failed" } } } },
								{ "requestedFrame", { { "type", { "integer", "null" } }, { "minimum", 0 } } },
								{ "sample", { { "type", { "object", "null" } }, { "additionalProperties", false },
												{ "required", { "frame", "ageFrames", "pointLights", "shadowCastingPointLights", "colouredPointLights", "generatedParticleLights" } },
												{ "properties", { { "frame", count }, { "ageFrames", count }, { "pointLights", count },
																	{ "shadowCastingPointLights", count }, { "colouredPointLights", count }, { "generatedParticleLights", count } } } } } } }
		};
		spec["description"] = spec["description"].get<std::string>() +
		                      " light_diagnostics reads the last explicitly requested CPU light-count capture. lightDiagnostics.capture=true requests one prepared light-list update in this or the next engine frame and returns requestedCaptureId; false or omission only reads. Poll captureId/status and require captureId=requestedCaptureId: a newer explicit capture supersedes an older request. Status is idle, pending, complete, expired or failed. Completed results remain available with sample.frame and ageFrames until the next explicit request; sample=null is not zero lights. Visible LLF Diagnostics and expanded visualisation Statistics request live UI counts independently and cannot overwrite the retained API capture. Collection is bounded and skips all light iteration when inactive. Counts cover the uploaded light-list prefix. Engine omnidirectional point-light counts exclude spot and particle lights; generatedParticleLights counts uploaded particle-light entries separately, not emitter or billboard sources. Coloured means finite nonnegative CPU RGB with channel spread greater than 1% of the maximum, before per-pixel colour adjustments. Colour and shadow categories overlap. Shadow-casting counts describe admitted light flags, not shadow-map redraws, GPU visibility or caster geometry cost. No GPU readback, shader changes or persistent settings are involved.";
	}

	json BuildResult(const json& args)
	{
		const auto action = args.value("action", std::string{});
		if (args.contains("receiverCulling") && (action != "skylighting_receiver_culling" || !args["receiverCulling"].is_boolean()))
			return Foundation().MakeError(args, "invalid_settings", "receiverCulling must be boolean and requires skylighting_receiver_culling", "validation", false, "receiverCulling");
		if (action == "skylighting_receiver_culling") {
			auto result = OnMain([args] {
				auto& sky = globals::features::skylighting;
				return RunFeatureControl(sky, args.contains("receiverCulling"), false, [&]() -> json {
					if (args.contains("receiverCulling"))
						sky.settings.EnableReceiverCulling = args["receiverCulling"].get<bool>();
					return { { "enabled", sky.settings.EnableReceiverCulling }, { "projectionCompatible", !sky.receiverCullingUnsupported }, { "settingsPersisted", false } };
				});
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")), result.at("error"), "request", false, "receiverCulling");
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (args.contains("shadowCasterFlag") && action != "shadow_caster_flag")
			return Foundation().MakeError(args, "invalid_settings", "shadowCasterFlag requires the shadow_caster_flag action", "validation", false, "shadowCasterFlag");
		if (args.contains("lightDiagnostics") && action != "light_diagnostics")
			return Foundation().MakeError(args, "invalid_settings", "lightDiagnostics requires the light_diagnostics action", "validation", false, "lightDiagnostics");

		if (args.contains("alphaPassIntegrity") && action != "vr_alpha_list")
			return Foundation().MakeError(args, "invalid_settings", "alphaPassIntegrity requires the vr_alpha_list action", "validation", false, "alphaPassIntegrity");
		if (args.contains("wetterness")) {
			const auto& settings = args.at("wetterness");
			if (action != "wetterness" || !settings.is_object() || settings.empty())
				return Foundation().MakeError(args, "invalid_settings", "wetterness requires the wetterness action and a nonempty settings object", "validation", false, "wetterness");
			for (const auto& [name, value] : settings.items()) {
				const bool validToggle = (name == "restrictPuddleSlopes" || name == "preserveWetnessHighlights" || name == "enableVanillaRipples") && value.is_boolean();
				const bool validPercent = name == "rainFilmPercent" && value.is_number() &&
				                          std::isfinite(value.get<double>()) && value.get<double>() >= 0.0 && value.get<double>() <= 100.0;
				if (!validToggle && !validPercent)
					return Foundation().MakeError(args, "invalid_settings", "Expected restrictPuddleSlopes, preserveWetnessHighlights or enableVanillaRipples boolean, or rainFilmPercent in [0,100]", "validation", false, "wetterness." + name);
			}
		}
		for (const auto* field : { "skin", "skinOperation" })
			if (args.contains(field) && action != "skin")
				return Foundation().MakeError(args, "invalid_settings", "Skin fields require the skin action", "validation", false, field);
		if (action == "skin") {
			auto result = OnMain([args] {
				try {
					return RunFeatureControl(globals::features::skin, args.contains("skin") || args.value("skinOperation", std::string("inspect")) != "inspect",
						args.value("skinOperation", std::string{}) == "reload", [&] { return globals::features::skin.Control(args); });
				} catch (const std::exception& error) {
					return json{ { "error", error.what() } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("skin_request_failed")), result.at("error"), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = json{ { "skin", std::move(result) } };
			return response;
		}
		for (const auto* field : { "detailMaps", "detailMapsOperation" })
			if (args.contains(field) && action != "detail_maps")
				return Foundation().MakeError(args, "invalid_settings", "Detail Maps fields require detail_maps", "validation", false, field);
		if (action == "detail_maps") {
			auto result = OnMain([args] {
				try {
					return RunFeatureControl(globals::features::detailMaps, args.contains("detailMaps") || args.value("detailMapsOperation", std::string("inspect")) != "inspect",
						args.value("detailMapsOperation", std::string{}) == "reload", [&] { return globals::features::detailMaps.Control(args); });
				} catch (const std::exception& error) {
					return json{ { "error", error.what() } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("detail_maps_request_failed")), result.at("error"), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = json{ { "detailMaps", std::move(result) } };
			return response;
		}
		if (action == "gpu_crash_diagnostics") {
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = CSX::Diagnostics::GpuCrash::Status();
			return response;
		}
		if (args.contains("performanceCosts") && action != "performance_costs")
			return Foundation().MakeError(args, "invalid_settings", "performanceCosts requires the performance_costs action", "validation", false, "performanceCosts");
		for (const auto* field : { "seasonalWeather", "seasonalRegion" })
			if (args.contains(field) && action != "seasonal_weather")
				return Foundation().MakeError(args, "invalid_settings", "Seasonal fields require the seasonal_weather action", "validation", false, field);
		if (args.contains("antiLag2") && action != "anti_lag2")
			return Foundation().MakeError(args, "invalid_settings", "antiLag2 requires the anti_lag2 action", "validation", false, "antiLag2");
		if (action == "anti_lag2") {
			auto result = OnMain([args] {
				try {
					return ControlAntiLag2(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")), result.at("error"), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "light_diagnostics") {
			auto result = OnMain([args] {
				try {
					return ControlLightDiagnostics(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")), result.at("error"), "request", false, "lightDiagnostics");
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (args.contains("lightAttach") && action != "light_attach")
			return Foundation().MakeError(args, "invalid_settings", "lightAttach requires the light_attach action", "validation", false, "lightAttach");
		if (action == "light_attach") {
			auto result = OnMain([args] {
				try {
					return LightLimitFixDetail::LightAttach::Control(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				} catch (const json::exception& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "performance_costs") {
			auto result = OnMain([args] {
				try {
					return CSX::Diagnostics::PerformanceCosts::Control(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, "performance_reference_request_failed", result.at("error"), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = json{ { "performanceCosts", std::move(result) } };
			return response;
		}
		if (args.contains("lightListSearch") && action != "light_list_search")
			return Foundation().MakeError(args, "invalid_settings", "lightListSearch requires the light_list_search action", "validation", false, "lightListSearch");
		if (action == "light_list_search") {
			auto result = OnMain([args] {
				try {
					return LightListSearch::Control(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "shadow_caster_flag") {
			auto result = OnMain([args] {
				try {
					return ShadowCasterFlag::Control(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (args.contains("emptyOverlayCull") && action != "empty_overlay_cull")
			return Foundation().MakeError(args, "invalid_settings", "emptyOverlayCull requires the empty_overlay_cull action", "validation", false, "emptyOverlayCull");
		if (action == "empty_overlay_cull") {
			auto result = OnMain([args] {
				try {
					return EmptyOverlayCull::Control(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("main_thread_dispatch_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "seasonal_weather") {
			auto result = OnMain([args] {
				try {
					return RunFeatureControl(globals::features::seasonalWeather, args.contains("seasonalWeather"),
						false, [&] { return globals::features::seasonalWeather.Control(args); });
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() } };
				} catch (const json::exception& error) {
					return json{ { "error", error.what() } };
				} catch (const std::exception& error) {
					return json{ { "error", error.what() } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("seasonal_request_failed")), result.at("error").get<std::string>(), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = json{ { "seasonalWeather", std::move(result) } };
			return response;
		}
		if (action == "snow_cover") {
			auto result = OnMain([args] {
				try {
					return RunFeatureControl(globals::features::snowCover, args.contains("snowCover") || args.value("snowOperation", std::string("inspect")) != "inspect" || args.contains("snowWorld"),
						args.value("snowOperation", std::string{}) == "reload", [&] { return globals::features::snowCover.Control(args); });
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				} catch (const json::exception& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				} catch (const std::runtime_error& error) {
					return json{ { "error", error.what() }, { "errorCode", "snow_request_failed" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("snow_request_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = json{ { "snowCover", std::move(result) } };
			return response;
		}
		for (const auto* field : { "snowCover", "snowWorld", "snowOperation", "snowScope" })
			if (args.contains(field) && action != "snow_cover")
				return Foundation().MakeError(args, "invalid_settings", "Snow fields require the snow_cover action", "validation", false, field);
		for (const auto* field : { "terrainTessellation", "terrainOperation" })
			if (args.contains(field) && action != "terrain_tessellation")
				return Foundation().MakeError(args, "invalid_settings", "Terrain fields require the terrain_tessellation action", "validation", false, field);
		if (action == "terrain_tessellation") {
			auto result = OnMain([args] {
				try {
					return globals::features::terrainTessellation.Control(args);
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				} catch (const json::exception& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("terrain_request_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = json{ { "terrainTessellation", std::move(result) } };
			return response;
		}
		if (action == "fur_shells") {
			auto result = OnMain([args] {
				try {
					return RunFeatureControl(globals::features::furShells, args.contains("furShells") || args.value("overrideAction", std::string("")) != "",
						args.value("overrideAction", std::string{}) == "reload" || args.value("overrideAction", std::string{}) == "apply", [&] { return globals::features::furShells.Control(args); });
				} catch (const std::invalid_argument& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				} catch (const json::exception& error) {
					return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
				} catch (const std::exception& error) {
					return json{ { "error", error.what() } };
				}
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, result.value("errorCode", std::string("fur_request_failed")),
					result.value("detail", result.at("error").get<std::string>()), "request", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		for (const auto* field : { "furShells", "shellTexture", "shellOverride", "overrideAction" })
			if (args.contains(field))
				return Foundation().MakeError(args, "invalid_settings", "Fur fields require the fur_shells action", "validation", false, field);
		const bool known = action == "vr_alpha_list" || action == "wetterness" || action == "reverse_z" || action == "terrain_seams" || action == "sun_receiver" || action == "sun_receiver_trace" || action == "shadow_culling" || action == "texture_streaming_pressure" || action == "texture_streaming" || action == "registry" || action == "snapshot" || action == "features" || action == "issues" || action == "preset_compatibility" || action == "settings" || action == "constraints" || action == "preflight" || action == "execute";
		if (!known)
			return Foundation().MakeError(args, "unknown_action", "action is not supported", "validation", false, "action");
		if (action == "reverse_z") {
			if (args.contains("reverseZEnabled") && !args.at("reverseZEnabled").is_boolean())
				return Foundation().MakeError(args, "invalid_settings", "reverseZEnabled must be boolean", "validation", false, "reverseZEnabled");
			auto result = OnMain([args] {
				auto& feature = globals::features::reverseZ;
				std::string error;
				if (args.contains("reverseZEnabled") && !feature.SetEnabledAtStartup(args.at("reverseZEnabled").get<bool>(), &error))
					return json{ { "error", std::move(error) } };
				return feature.GetDiagnostics();
			});
			if (result.contains("error"))
				return Foundation().MakeError(args, "reverse_z_request_failed", result.value("detail", result.value("error", std::string{})), "dispatch", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "vr_alpha_sort") {
			auto result = OnMain([] { return json{ { "alphaSort", VRAlphaSort::GetDiagnostics() } }; });
			if (result.contains("error"))
				return Foundation().MakeError(args, "alpha_sort_request_failed", result.value("detail", result.value("error", std::string{})), "dispatch", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "vr_alpha_list") {
			auto result = OnMain([args] { return json{ { "alphaPassIntegrity", VRAlphaPassListFix::Control(args) } }; });
			if (result.contains("error"))
				return Foundation().MakeError(args, "alpha_list_request_failed", result.value("detail", result.value("error", std::string{})), "dispatch", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}
		if (action == "sun_receiver") {
			auto result = OnMain([args] { return json{ { "receiver", SunShadowReceiver::Control(args) } }; });
			if (result.contains("error"))
				return Foundation().MakeError(args, "receiver_request_failed", result.value("detail", result.value("error", std::string{})), "dispatch", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result["receiver"]);
			return response;
		}
		if (args.contains("sunReceiver"))
			return Foundation().MakeError(args, "invalid_settings", "sunReceiver requires the sun_receiver action", "validation", false, "sunReceiver");
		if (action == "sun_receiver_trace") {
			auto result = OnMain([args] { return json{ { "trace", Diagnostics::SunReceiverTrace::Handle(args) } }; });
			if (result.contains("error"))
				return Foundation().MakeError(args, "trace_request_failed", result.value("detail", result.value("error", std::string{})), "dispatch", false);
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result["trace"]);
			return response;
		}
		if (action == "texture_streaming_pressure")
			return StreamingPressureResult(args);
		if (args.contains("pressureSimulation"))
			return Foundation().MakeError(args, "invalid_pressure_simulation", "pressureSimulation requires texture_streaming_pressure", "validation", false, "pressureSimulation");
		if (args.contains("shadowCulling")) {
			try {
				if (action != "shadow_culling")
					throw std::invalid_argument("shadowCulling requires the shadow_culling action");
				LightLimitFixDetail::ShadowCulling::ValidateOverride(args.at("shadowCulling"));
			} catch (const std::exception& error) {
				return Foundation().MakeError(args, "invalid_settings", error.what(), "validation", false, "shadowCulling");
			}
		}
		std::optional<bool> debugForceStreaming;
		try {
			debugForceStreaming = StreamingTextures::ParseDebugForceStreaming(args);
		} catch (const std::exception& e) {
			return Foundation().MakeError(args, "invalid_settings", e.what(), "validation", false, "debugForceStreaming");
		}
		if (args.contains("terrainSeams")) {
			const auto& settings = args.at("terrainSeams");
			if (action != "terrain_seams" || !settings.is_object() || settings.size() != 1 ||
				!settings.contains("enabled") || !settings.at("enabled").is_boolean())
				return Foundation().MakeError(args, "invalid_settings", "terrainSeams requires the terrain_seams action and exactly one boolean enabled field", "validation", false, "terrainSeams");
		}
		if (action == "registry") {
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = { { "service", ServiceName }, { "major", 1 }, { "minor", 1 }, { "schemaRevision", DevBenchSchemaRevision },
				{ "capabilities", ServiceCapabilities }, { "mainThreadAffine", true }, { "registryMainThreadAffine", false },
				{ "preflightTokenLifetimeMs", 30000 }, { "actions", json::array({ "reverse_z", "fur_shells", "terrain_seams", "registry", "snapshot", "features", "issues", "preset_compatibility", "settings", "sun_receiver", "sun_receiver_trace", "shadow_culling", "texture_streaming", "texture_streaming_pressure", "constraints", "preflight", "execute" }) },
				{ "mutations", json::array({ "set_disabled_at_boot" }) }, { "legacyInterfacesPreserved", true } };
			response["result"]["actions"].push_back("light_list_search");
			response["result"]["actions"].push_back("performance_costs");
			response["result"]["actions"].push_back("gpu_crash_diagnostics");
			response["result"]["actions"].push_back("empty_overlay_cull");
			response["result"]["actions"].push_back("shadow_caster_flag");
			response["result"]["actions"].push_back("vr_alpha_list");
			response["result"]["actions"].push_back("vr_alpha_sort");
			response["result"]["actions"].push_back("light_attach");
			response["result"]["actions"].push_back("light_diagnostics");
			response["result"]["actions"].push_back("anti_lag2");
			response["result"]["actions"].push_back("wetterness");
			response["result"]["actions"].push_back("skin");
			response["result"]["actions"].push_back("terrain_tessellation");
			return response;
		}
		if (action == "preflight" || action == "execute")
			try {
				std::string f, t;
				(void)Mutation(args, f, t);
			} catch (const std::exception& e) {
				return Foundation().MakeError(args, "invalid_mutation", e.what(), "validation", false, "mutation");
			}
		if (args.contains("textureStreaming")) {
			try {
				const auto& settings = args.at("textureStreaming");
				if (action != "texture_streaming" || !settings.is_object() || settings.size() != 2u + settings.contains("categories") + settings.contains("modes") + settings.contains("options") ||
					!settings.contains("enabled") || !settings.at("enabled").is_boolean() || !settings.contains("maximumMipDrop"))
					throw std::invalid_argument("textureStreaming requires the texture_streaming action, enabled, maximumMipDrop and optional categories/modes/options");
				(void)StreamingTextures::ParseMaximumMipDrop(settings.at("maximumMipDrop"));
				if (settings.contains("modes")) {
					const auto modes = StreamingTextures::ParseModes(settings.at("modes"));
					if (debugForceStreaming && *debugForceStreaming != modes.continuous)
						throw std::invalid_argument("debugForceStreaming conflicts with modes.continuous");
				}
				if (settings.contains("options"))
					(void)StreamingTextures::ParseOptions(settings.at("options"));
				if (settings.contains("categories"))
					(void)StreamingTextures::ParseCategories(settings.at("categories"));
			} catch (const std::exception& e) {
				return Foundation().MakeError(args, "invalid_settings", e.what(), "validation", false, "textureStreaming");
			}
		}
		auto result = OnMain([action, args, debugForceStreaming] {
			const auto* api = CSX::Api::GetFeatureService001();
			if (!api)
				return json{ { "error", "feature API unavailable" } };
			if (action == "wetterness") {
				auto& wetterness = globals::features::wetterness;
				if (args.contains("wetterness")) {
					const auto& settings = args.at("wetterness");
					if (!wetterness.loaded && (settings.value("restrictPuddleSlopes", false) ||
												  settings.value("preserveWetnessHighlights", false) || settings.contains("rainFilmPercent") || settings.contains("enableVanillaRipples")))
						return json{ { "error", "Wetterness must be loaded" }, { "errorCode", "feature_unavailable" } };
					if (settings.contains("enableVanillaRipples") && WaterRainRipples::IsExternallyControlled())
						return json{ { "error", "Vanilla ripples are controlled by Splashes of Storms" }, { "errorCode", "external_owner" } };
					wetterness.restrictPuddleSlopes = settings.value("restrictPuddleSlopes", wetterness.restrictPuddleSlopes);
					wetterness.preserveWetnessHighlights = settings.value("preserveWetnessHighlights", wetterness.preserveWetnessHighlights);
					if (settings.contains("rainFilmPercent"))
						wetterness.SetRainFilmPercent(settings.at("rainFilmPercent").get<float>());
					if (settings.contains("enableVanillaRipples"))
						wetterness.SetVanillaRipplesEnabled(settings.at("enableVanillaRipples").get<bool>());
				}
				return json{ { "available", wetterness.loaded }, { "enabled", wetterness.IsRuntimeActive() },
					{ "restrictPuddleSlopes", wetterness.restrictPuddleSlopes },
					{ "preserveWetnessHighlights", wetterness.preserveWetnessHighlights },
					{ "enableVanillaRipples", wetterness.enableVanillaRipples.load(std::memory_order_relaxed) },
					{ "vanillaRipplesExternallyControlled", WaterRainRipples::IsExternallyControlled() },
					{ "rainFilmPercent", wetterness.GetRainFilmPercent() }, { "sessionOnly", true } };
			}
			if (action == "terrain_seams") {
				auto& terrain = globals::features::terrainBlending;
				const auto& pbr = globals::features::truePBR;
				const bool available = terrain.loaded && pbr.loaded;
				if (args.contains("terrainSeams")) {
					const bool enabled = args.at("terrainSeams").at("enabled").get<bool>();
					if (enabled && !available)
						return json{ { "error", "Terrain Blending and True PBR must be loaded" }, { "errorCode", "feature_unavailable" } };
					terrain.settings.LandscapeSeams = enabled ? 1u : 0u;
				}
				auto status = TerrainSeams::GetInstance().GetStatus();
				status["enabled"] = terrain.settings.LandscapeSeams != 0;
				status["available"] = available;
				status["terrainEnabled"] = terrain.settings.Enabled != 0;
				status["pbrEnabled"] = pbr.settings.Enabled != 0;
				return status;
			}
			if (action == "shadow_culling") {
				auto& lighting = globals::features::lightLimitFix;
				if (args.contains("shadowCulling")) {
					const auto status = LightLimitFixDetail::ShadowCulling::Status(lighting.settings.ShadowCulling);
					if (!lighting.loaded || !status.at("available").get<bool>())
						return json{ { "error", "CSX native shadow culling is unavailable; SPS retains control when loaded" }, { "errorCode", "feature_unavailable" } };
					try {
						lighting.settings.ShadowCulling = LightLimitFixDetail::ShadowCulling::Parse(args.at("shadowCulling"), lighting.settings.ShadowCulling);
					} catch (const std::invalid_argument& error) {
						return json{ { "error", error.what() }, { "errorCode", "invalid_settings" } };
					}
				}
				auto status = LightLimitFixDetail::ShadowCulling::Status(lighting.settings.ShadowCulling);
				status["unavailableReason"] = std::move(status["error"]);
				status.erase("error");
				return status;
			}
			if (action == "texture_streaming") {
				auto& streaming = TextureStreaming::Instance();
				if ((args.contains("textureStreaming") || debugForceStreaming.has_value()) && !streaming.loaded)
					return json{ { "error", "Texture Streaming feature is not loaded" }, { "errorCode", "feature_unavailable" } };
				if (debugForceStreaming.value_or(false)) {
					const bool enabled = args.contains("textureStreaming") ? args.at("textureStreaming").at("enabled").get<bool>() : streaming.GetStatus().at("enabled").get<bool>();
					if (!enabled)
						return json{ { "error", "Enable Texture Streaming before forcing reductions" } };
				}
				if (args.contains("textureStreaming")) {
					const auto& settings = args.at("textureStreaming");
					streaming.Configure(settings.at("enabled"), StreamingTextures::ParseMaximumMipDrop(settings.at("maximumMipDrop")),
						settings.contains("categories") ? std::optional(StreamingTextures::ParseCategories(settings.at("categories"))) : std::nullopt,
						settings.contains("modes") ? std::optional(StreamingTextures::ParseModes(settings.at("modes"))) : std::nullopt,
						settings.contains("options") ? std::optional(StreamingTextures::ParseOptions(settings.at("options"))) : std::nullopt);
				}
				if (debugForceStreaming)
					streaming.SetDebugForceStreaming(*debugForceStreaming);
				return streaming.GetStatus();
			}
			if (action == "snapshot") {
				Snapshot001 v;
				const auto s = api->GetSnapshot(api->context, &v);
				return json{ { "status", StatusName(s) }, { "snapshot", SnapshotJson(v) } };
			}
			if (action == "issues") {
				json issues = json::array();
				for (const auto& issue : FeatureIssues::GetFeatureIssues()) issues.push_back(FeatureIssueJson(issue));
				return json{ { "featureIssues", std::move(issues) }, { "hasIssues", FeatureIssues::HasFeatureIssues() },
					{ "loadFailureCount", FeatureIssues::CountLoadFailures() },
					{ "hasObsoleteShaderModifyingFeatures", FeatureIssues::HasObsoleteShaderModifyingFeatures() },
					{ "hasPotentialShaderModifyingFeatures", FeatureIssues::HasPotentialShaderModifyingFeatures() } };
			}
			if (action == "preset_compatibility")
				return json{ { "presetCompatibility", PresetCompatibility::ToJson(PresetCompatibility::GetPublished()) } };
			if (action == "features") {
				json values = json::array();
				const auto count = api->GetFeatureCount(api->context);
				for (std::uint32_t i = 0; i < count; ++i) {
					FeatureDescriptor001 v;
					if (api->GetFeatureDescriptor(api->context, i, &v) != Status::kSuccess)
						continue;
					values.push_back({ { "shortName", v.shortName ? v.shortName : "" }, { "name", v.name ? v.name : "" }, { "displayName", v.displayName ? v.displayName : "" },
						{ "category", v.category ? v.category : "" }, { "installedVersion", v.installedVersion ? v.installedVersion : "" }, { "requiredVersion", v.requiredVersion ? v.requiredVersion : "" },
						{ "shaderDefineName", v.shaderDefineName ? v.shaderDefineName : "" }, { "failureMessage", v.failureMessage ? v.failureMessage : "" }, { "summary", v.summary ? v.summary : "" },
						{ "summaryItems", json::parse(v.summaryItemsJson ? v.summaryItemsJson : "[]") }, { "loaded", v.loaded != 0 }, { "core", v.core != 0 }, { "inMenu", v.inMenu != 0 },
						{ "supportsVR", v.supportsVR != 0 }, { "disabledAtBoot", v.disabledAtBoot != 0 }, { "runtimeDisabledByMissingDependency", v.runtimeDisabledByMissingDependency != 0 },
						{ "hiddenFromUserView", v.hiddenFromUserView != 0 }, { "hasFeatureSettings", v.hasFeatureSettings != 0 },
						{ "hasShaderDefine", v.hasShaderDefine != 0 }, { "activeConstraintCount", v.activeConstraintCount } });
				}
				return json{ { "count", count }, { "features", std::move(values) } };
			}
			if (action == "settings") {
				const auto name = args.value("featureShortName", std::string{});
				SettingsSnapshot001 v;
				const auto s = api->GetFeatureSettings(api->context, name.c_str(), &v);
				return json{ { "status", StatusName(s) }, { "featureShortName", name }, { "canonicalFeatureShortName", LegacyUtilityCompatibility::IsAlias(name) ? "AdaptiveBrightness" : name }, { "compatibilityAlias", LegacyUtilityCompatibility::IsAlias(name) }, { "settings", s == Status::kSuccess ? json::parse(v.settingsJson ? v.settingsJson : "{}") : json(nullptr) } };
			}
			if (action == "constraints") {
				json values = json::array();
				const auto count = api->GetConstraintCount(api->context);
				for (std::uint32_t i = 0; i < count; ++i) {
					ConstraintDescriptor001 v;
					if (api->GetConstraintDescriptor(api->context, i, &v) != Status::kSuccess)
						continue;
					values.push_back({ { "sourceFeatureShortName", v.sourceFeatureShortName ? v.sourceFeatureShortName : "" }, { "targetFeatureShortName", v.targetFeatureShortName ? v.targetFeatureShortName : "" },
						{ "targetSettingPath", v.targetSettingPath ? v.targetSettingPath : "" }, { "forcedValue", json::parse(v.forcedValueJson ? v.forcedValueJson : "null") },
						{ "reason", v.reason ? v.reason : "" }, { "recommendDisableAtBoot", v.recommendDisableAtBoot != 0 } });
				}
				return json{ { "count", count }, { "constraints", std::move(values) } };
			}
			std::string feature, token;
			auto mutation = Mutation(args, feature, token);
			if (action == "preflight") {
				Preflight001 v;
				const auto s = api->Preflight(api->context, &mutation, &v);
				return json{ { "status", StatusName(s) }, { "allowed", v.allowed != 0 }, { "disruptive", v.disruptive != 0 },
					{ "willPersist", v.willPersist != 0 }, { "stateRevision", v.stateRevision }, { "requiredFlags", v.requiredFlags }, { "preflightToken", v.token ? v.token : "" },
					{ "reasonCode", v.reasonCode ? v.reasonCode : "" }, { "message", v.message ? v.message : "" } };
			}
			MutationReceipt001 v;
			const auto s = api->Execute(api->context, &mutation, &v);
			Snapshot001 current;
			(void)api->GetSnapshot(api->context, &current);
			return json{ { "status", StatusName(s) }, { "applied", v.applied != 0 }, { "changed", v.changed != 0 }, { "persisted", v.persisted != 0 },
				{ "previousStateRevision", v.previousStateRevision }, { "stateRevision", v.stateRevision }, { "message", v.message ? v.message : "" }, { "current", SnapshotJson(current) } };
		});
		if (result.value("errorCode", std::string{}) == "invalid_settings")
			return Foundation().MakeError(args, "invalid_settings", result.at("error"), "validation", false, "shadowCulling");
		if (result.value("errorCode", std::string{}) == "feature_unavailable")
			return Foundation().MakeError(args, "feature_unavailable", result.at("error"), "admission", false, "textureStreaming");
		if (result.contains("error"))
			return Foundation().MakeError(args, "main_thread_dispatch_failed", result.value("detail", result.value("error", std::string("feature API dispatch failed"))), "dispatch", true);
		auto response = Foundation().MakeEnvelope(args, true);
		response["result"] = std::move(result);
		return response;
	}

	void Handler(void*, const char* text, void* sink, DevBenchAPI::WriteFn write) noexcept
	{
		json output;
		try {
			json args = text && *text ? json::parse(text) : json::object();
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args))
				output = Foundation().MakeError(args, mismatch->value("code", std::string("producer_mismatch")), mismatch->value("error", std::string("loaded build mismatch")), "validation", false, "expectedBuildId");
			else
				output = Foundation().Dispatch(args, &BuildResult);
		} catch (const std::exception& e) {
			output = Foundation().MakeError(json::object(), "invalid_request", e.what());
		} catch (...) {
			output = Foundation().MakeError(json::object(), "internal_error", "unknown feature API error", "dispatch", true);
		}
		try {
			const auto serialized = CSX::Api::DumpForDevBench(output);
			write(sink, serialized.c_str());
		} catch (...) {
			write(sink, R"({"ok":false,"error":{"code":"serialization_failed"}})");
		}
	}
}

namespace CSX::Api::FeatureDevBenchBridge
{
	void Install()
	{
		if (g_registered.load(std::memory_order_acquire))
			return;
		auto* host = DevBenchAPI::GetDevBenchInterface001();
		if (!host) {
			logger::info("FeatureDevBenchBridge: devbench host not present; feature API tool not registered");
			return;
		}
		const char* descriptor = R"({"description":"Shadow culling uses actor-position distance with a 90% return band for skinned characters, independent of ordinary shadow size and indoor torch rules; both VR eyes and low sun remain protected. shadowCulling.worldObjects (default true) includes non-skinned movable and animated casters; false retains static-only eligibility. Point-light rejection affects isolated shadow draws, preserving native illumination. The worldObjects texture category (default false) enables supported non-actor movable and animated world geometry, including doors, furniture, containers and clutter. It requires live attached reference ownership and current rigid or complete skinned bounds; unsupported morphing and animated texture sampling remain protected. Switching off queues full-detail restoration, including size-capped textures. These resources load at full size until validated in the current scene. Bounds and material results share the renderer-owned per-update cache and bounded skin budget. Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. Shadow-culling carriedLightNearCutoff is a default-off runtime toggle for actor-carried point lights; near object shadows may be removed. Versioned CSX feature catalog, settings/constraint inspection, detected feature issues, legacy CSUtility/OSUtility settings aliases backed by Visuals, preset compatibility diagnostics based on supported settings formats and conversions (older preset IDs, revisions and expired release ranges do not block readable settings; future formats and runtime mismatches remain protected), texture streaming inspection/configuration, and guarded boot-configuration API. texture_streaming exposes uploadCount/uploadLimit for bounded in-flight transfers; developer-only materialDemandCache reports cumulative hits/computations within renderer-owned updates. Transfers share a native-frame byte allowance and a cooperative CPU budget with maintenance; GPU completion and memory reservations remain required. texture_streaming reports paused for blocked active work; detail distinguishes world loading from render-scale or NR transitions and clears when the pause ends. Developer-only materialDiagnostics gives cumulative first-failed material checks, geometry type and disallowed shader-flag bit observations, with one bounded representative per check. Texture demand uses projected world bounds and distance for both eyes, with conservative whole-actor bounds for validated actor consumers, with both material UV scales accounted for and without CPU vertex inspection. Shared terrain/static path consent is accumulated independently of scan order. Unnamed or excluded path aliases protect the shared resource, and the SRV must reference the tracked texture. Explicit exclusions protect player textures, unsupported actor consumers, LOD, water, animated/projected texture sampling and special texture slots; ordinary lighting flags do not require whitelisting. Developer-only demandDiagnostics separates invalid demand, full detail and reducible demand, with bounded texture/limiting-mesh samples and raw eye inputs. Developer-only textureDiagnostics identifies the first failed texture resource contract, with one bounded path, engine metadata and actual DirectX texture/view descriptions per result. GPU descriptions are authoritative; zero engine dimensions or mip fields are unavailable and remain unset during replacement. DDS textures up to 16384 pixels per edge, including non-power-of-two rectangles and shorter mip chains, are supported. BC1-BC7 and supported uncompressed DXGI families retain their original resource format and typed view; typeless resources and compatible DDS linear/sRGB interpretations are accepted. Different block encodings, depth/stencil resources and legacy pixel expansion remain rejected. Distance minimums use the longest edge. Compressed replacements retain a larger mip when necessary for valid 4x4 block dimensions. Source size is bounded to 3 GiB; actual allocation still requires commit and VRAM headroom. Non-seekable archive restoration reopens and verifies the source before sequential bounded reads. These are observations, not unique meshes; unavailable material metadata values are null. diagnostics counters report scan, exclusion, demand and admission observations rather than unique textures. pressureEpisode summarizes each pressure interval, including committed reductions and completed GPU retirements; memory.recoveryDemandBytes is soft future NR demand that constrains optional refill only. Memory telemetry uses the shared sampled budget and reports logical capacities; optional textureStreaming applies session settings and disabling queues gradual restoration. issues returns boot warning data; preset_compatibility reports whether marked SettingsUser content was accepted or rejected. Optional categories independently admit landscape-folder static meshes, alpha-tested statics, diffuse/normal maps on emissive statics, and near-terrain layers. Landscape, Cutouts, Emissive, Terrain and Parallax default on for fresh or absent category settings; Characters and Clothing default off. Saved explicit selections are retained. The experimental Parallax category admits diffuse/normal maps on known static parallax materials, including Terrain Helper and PBR; terrain also requires Terrain. Height/displacement, inner-layer and auxiliary maps remain protected, including resource aliases. Parallax can change appearance and can be disabled independently. Static PBR emission requires the Emissive toggle; actor coverage uses the independent Characters or Clothing toggle. Auxiliary texture aliases and unknown material features are rejected. Shared terrain layers retain the highest demand across observed patches; terrain overlays, noise, LOD and DynDOLOD atlases stay protected. Omitted categories preserve the current session selection; a supplied categories object replaces the selection, with omitted fields disabled. Changes invalidate unfinished reductions and queue restoration. Water, LOD/DynDOLOD atlases, player textures, unsupported actor uses, maps, books, fonts, effects, sky, height/displacement maps, glow maps and generated textures remain protected. Persistent modes independently select onPressure (default true) and continuous (default false). enabled is the independent master switch and defaults true; requestedEnabled reports the saved choice even when SPS or rejected scene inventory blocks streaming. Malformed or oversized world/preview child inventories suspend streaming until restart, invalidate unfinished reductions, and queue full-detail restoration. unavailableReason retains the suspension reason; settings changes cannot clear this session safety latch. Omitting modes retains both trigger choices, including while disabled. Turning both triggers off stops distance reductions while retaining an enabled texture-size cap. Info-mode streaming controls retain their state across menu pages. Older saved Enabled settings retain their intent; absent settings keep the master on with onPressure selected. debugForceStreaming is a deprecated developer API alias for modes.continuous and now follows its saved-settings behavior; contradictory modes/alias input is rejected before mutation. reductionRequested identifies the effective reduction policy, not proof of a completed reduction. Shrinking copies resident lower mips directly on the GPU after a bounded source-header check; sourcePayloadReads counts full DDS reads for restoration only. Restorations reuse immutable pixels from a configurable LRU RAM cache (512 MiB by default) keyed by DDS resource serial and exact path/metadata; a new texture identity cannot reuse stale pixels. Cache entries are evicted under the byte/entry limits, cleared for low system-memory headroom (including a one-second idle-worker check) and device changes, and released after disabled streaming finishes restoration. transfers counts committed GPU-copy reductions and cached/file-backed restorations; source read counters count completed reads, including cancelled requests. restorationCache reports retained CPU pixel bytes, hit/miss/eviction counts and failed optional stores; GPU uploads and retirement remain required for cache hits. Loaded SPS.dll (both SE/AE and VR builds) blocks native streaming before its DDS hook is installed; the feature remains visible with disabled controls and a warning. Runtime settings cannot bypass this conflict. Saved trigger preferences are retained. externalStreamingConflict and unavailableReason explain the inhibition; disable the SPS mod and restart the game to use CSX native streaming. Options configure reserveMiB (256-8192 in 256 MiB steps), rememberedSizes (default true), and maximumSize (0/unlimited, 256, 512, 1024, 2048, 4096 or 8192). Reserve controls pressure entry and refill admission; optional refill uses an additional 1024 MiB recovery gap. Remembered sizes persist validated source metadata and only reduce later loads under a selected streaming trigger; a cap applies even without pressure. Disabling the master restores full detail as headroom permits; disabling both triggers stops distance streaming but keeps an enabled size cap. Exclusions and shared NR/render-scale admission remain enforced. Developer-only terrainDiagnostics separately counts committed terrain-consumer reductions/restorations and completed GPU retirements, with one bounded last-reduction path and actual replacement dimensions. Shared terrain/static consumers are included. Terrain material rejection observations reuse materialDiagnostics semantics. Ordinary static textures remain eligible with all optional coverage switches off. Terrain diagnostics also report current admitted records, desired reductions, measurable bounds, texture registration exclusions, DirectX contract checks, demand and record admission blockers independently of other categories. Each exclusion/admission check retains one bounded texture path and geometry sample. Failed terrain materials remain in materials; texture observations cover materials carrying Terrain consent. Shared terrain/static records count once on first terrain observation. Registered PBR terrain is identified through its material registry despite sharing the vanilla feature ID. Its actual base-colour and normal layer arrays are streamed; displacement/RMAOS, overlays, noise and GPU resource aliases remain protected. Generated default fillers cannot reject an otherwise eligible terrain patch and are never streamed themselves. texture_streaming_pressure inspects or configures a DevBench-only streaming budget simulation, independently of NR being enabled. Optional pressureSimulation starts a fixed lower budget from current physical usage plus pending allocations and freeMiB (0-65536), for durationMilliseconds (1-30000). Zero duration with no freeMiB clears it; omitting pressureSimulation inspects. It never allocates filler VRAM, increases physical headroom, changes saved settings or changes NR. Streaming demand, remembered loads and replacement/refill admission use the same effective budget; NR and render scale keep physical samples. Expiry and device replacement restore physical sampling automatically. pressureSimulation reports device generation and deadline; memory separates effective budgetBytes, physicalBudgetBytes and pressureSimulated. Use pressure mode with continuous off and unlimited size to test pressure entry, recovery hysteresis and reserve-limited refill. shadow_culling inspects or stages optional native shadow-map caster culling under Light Limit Fix Performance. shadowCulling is a partial object; all values are validated before mutation. Ordinary object culling protects both VR eyes, low sun angles, near lights and large projected shadows. With worldObjects enabled, valid non-skinned casters are eligible regardless of animation or base-object type. Distant skinned actors use their owner position and 90% return band independently of projected size; invalid bounds or unknown ownership retain their shadows. Point-light collection and lighting assignment always run; torch and point-lit NPC shadows are rejected only at lightless Utility shadow-map draws inside a matched native point-light render scope. Unknown or unscoped draws retain their shadows. skipFlameEnclosure defaults on and independently omits only small holders enclosing or directly below their own non-actor parabolic light. It runs indoors and outdoors independently of distance settings, preserves illumination assignment, and retains shadows for other lights, actors, large fixtures or uncertain ownership. Disable it to retain a modded holder shadow. Developer-only flameHolderDrawsSkipped counts these draw rejections. sunSkipped counts collection rejections; torchSkipped counts point-shadow draw rejections. npcSkipped counts actor rejections across both stages; these counters do not count unique objects. Developer-only pointDrawsTested counts matched point-shadow draws reaching the existing caster policy. Sun, torch, distant NPC and indoor torch culling default on. smallActorParts is independent and defaults on; explicit saved off choices remain off: only skinned geometry with a real actor owner and bounded part/projected-shadow radius is eligible. actorPartRadiusCentimeters controls that radius from 0 to 50 cm, default 11.424 cm (8 units). Larger positive values admit larger parts while retaining stereo, angular-size and lighting safeguards. Zero in either tiny-part distance slider or its radius slider disables the entire tiny-part policy without changing its checkbox. NPC and object policies remain independent. Actor-position cutoff and return distances are configurable independently with actorPartDistanceMeters (default 7.14 m) and actorPartReturnDistanceMeters (default 6.426 m), each 0..300 m before the fixed 512-unit stereo movement margin. When cutoff is positive, return must not exceed cutoff; equal positive values remove the return band. A zero cutoff preserves the return setting for re-enabling. The defaults give effective actor-distance gates of about 14.45 m / 13.74 m. Other geometric and lighting safeguards may retain shadows. Partial updates are validated against current settings on the main thread before mutation; submit both distances together when changing their order would otherwise invalidate the pair. Tiny-part rejection runs only during matched sun or point-light draws, preserves collection, and reports actorPartDrawsSkipped separately. History uses native actor handles and resets when its distance band changes, the rule is disabled, or scene, loading or snapshot continuity is lost, including frame-counter rewind. Unrelated shadow settings preserve the band. Slot collisions use the normal cutoff without borrowing or replacing another actor's history. An unobserved frame discards the old return decision before the actor is evaluated again. Older-frame observations and occupied handle-slot collisions keep the draw without changing live history. Separate sunDistanceMeters, torchDistanceMeters and actorDistanceMeters sliders range from 5 to 300 m and default to rounded distances 20, 15 and 50 m. Existing legacy saved distance defaults migrate to these values; new separate saved choices are retained. The deprecated minimumDistanceMeters session alias sets both object distances and cannot be combined with the separate fields. Ordinary-object angular/radius limits use SPS values 0.035 and 150 units; the nearest sun cascade is retained. CSX keeps both-eye and lifetime safeguards. The 512-unit movement margin applies to ordinary objects and tiny actor parts, not whole-actor distance culling; this is not an exact SPS rendering-equivalence claim. Native hooks and mutations are disabled while SPS.dll is loaded. Streaming now admits bounded 8K BC5/BC7 sources, protects inventory and loading-screen preview consumers and ranks required restorations by urgency with aging. sun_receiver_trace is a developer-only bounded receiver experiment. start defaults to mode observe and scope selected. scope all discovers eligible missing sun receivers across lighting draws; mode repair explicitly restores missing sun-mask bits during that capture. An active trace replaces ordinary repair globally, including observe captures; configured ordinary repair resumes after capture. It requires normal primary-camera draws, ReceiveShadows, non-LOD geometry, native exterior/shadow gates, the frame-cached sun mapping and finite bounds inside shadow range. Sun masks refresh once at the render-frame boundary; trace sun pointers describe the live scene. VR uses the first matching sun entry; SE/AE collect matching entries. No additional shadow-map rendering is requested. Counter totals count pass calls, not unique objects. All-object captures retain only candidate events; selected captures also retain available upstream events. Events include reference/mesh identity, camera, bound, eligibility, masks before/after repair, and resulting native pass IDs. This proves a receiver-state intervention, not its upstream cause or visual improvement. SE/AE have pass-boundary coverage; deeper culling/mask probes are verified only on VR 1.4.15. Unsupported or conflicting hooks fail closed and report errors. Disable ShadowFixes.dll for an uncontaminated experiment. Captures expire after maximumFrames or 30 seconds, whichever comes first. Stop and await quiescent before paged read or release; evidence remains until release. Buffers are bounded: overflow is reported, counters remain cumulative and repairs continue after detail overflow. All-object start must omit mesh identifiers; selected start requires a fresh meshes identity. Discovery pointers cannot replace a fresh meshes query. shadow_culling uses unavailableReason for feature status; it does not report an empty dispatch error. Receiver trace schema 4 binds eligibility and repairs to the same light-data identity. Selected pass records match the mesh, including changed properties; other meshes sharing its property are excluded. Native names use UTF-8 replacement on serialization. Hook receipts include partial helper installation. Release clears capture-specific status. sun_receiver inspects the ordinary SE/AE/VR sun receiver fix, enabled by default independently of DevBench. DevBench builds alone include repair counters, examples, session controls, and periodic logging; production builds retain only the repair. Optional sunReceiver configures session-only enabled and logging booleans. CSX.log reports counts at most once per 10 seconds when changed plus one initial summary and at most four repair examples per process. A background callback performs formatting and file I/O; rendering only increments a successful-repair counter and fills the first four immutable examples. Logging follows the CSX info level. No shadow maps or graphics resources are added. A loaded ShadowFixes.dll inhibits the CSX hook. Counts and bounded examples remain retained when logging is disabled; re-enabling reports accumulated changes. This is a receiver workaround, not proof of the upstream culling cause. terrain_seams inspects optional landscape seam blending under Terrain Blending. Optional terrainSeams.enabled changes the session toggle (default off); normal settings save persists it. Changes apply at the next render-frame boundary. Terrain Blending and True PBR must both be loaded and enabled and shaders active. Off bypasses seam shaders and rebuilding and retires retained quad resources; cachedQuads/loadedQuads/blendedQuads reach zero after that boundary. Up to two borrowed layers blend color, normal and material; parallax height remains on the original six layers. active reports the applied gate, enabled the requested toggle, and failed reports a capture failure until the control is disabled and re-enabled. fur_shells inspects Fur Shells resources, frame counters and resolved shell textures. Optional furShells partially updates global session settings, with ordered fade distances. The feature defaults disabled and adds layered rendering cost when enabled. shellTexture must be an exact resolved path; overrideAction apply sets a session shellOverride, reload reads the saved texture override, and save writes the current values beside its shell texture. Global settings are not persisted by this action. Invalid input is rejected before mutation. Fur fractional layer coverage preserves the distance-based shell-count limit. MinFurPixels (0-16, default 0) optionally thins strands below the selected projected fur thickness; zero disables size-based thinning. maxShellsLastFrame and minDensityLastFrame summarize bound fur passes, not unique meshes; with no fur passes they are 0 and 1 respectively. Fur supports independently enabled wind, Wetterness response, contact compression, dent recovery, hand fitting, HIGGS held objects and inertia. Additional effects default off and their CSX runtime costs are unmeasured. reverse_z inspects requested, boot-requested and effective depth conventions, generation and renderingBlocked. The first failure is retained once with failurePhase and failureGeneration: activation/target_recreation identifies the attempted target generation, rendering identifies the committed generation. activationRejected retains standard depth for the session; active failures remain blocked. restartRequired reports a failed Reverse Z attempt or a changed boot request; restart to retry, or disable Reverse Z and restart. Late camera or state failures block reversed scene draws until restart; standard render domains remain available. Optional boolean reverseZEnabled changes the in-memory restart request; it never activates reverse depth live. Reverse Z defaults off. Startup and Depth precision controls share the saved boot request; active reports the renderer state, including restart-pending and failed-activation cases. Setting reverseZEnabled clears a legacy startup-disable gate without changing the active depth convention. A changed request is marked unsaved; an unavailable feature or settings baseline returns an error without applying the change. vr_alpha_list inspects the verified Skyrim VR 1.4.15 native linked-alpha-list integrity guard. Optional alphaPassIntegrity.enabled is a session-only developer comparison override, not a saved setting. The guard suppresses only repeated pass pointers in the same pending linked queue; non-linked storage and distinct pass identities retain native behavior. The bounded per-thread dense membership cache is refreshed on native header, frame, configuration or queue ownership changes. Allocation failure uses bounded native-link scans; unknown membership retains the native append and is counted. No GPU work or pass cloning is added. SE/AE and modified native entrypoints remain unhooked. Native alpha consume/group render and renderer destruction invalidate the per-thread membership generation, including same-frame queue reuse. Opaque bucket clearing retains alpha membership and does not invalidate this cache. Dense storage grows to observed demand, capped at the native 16-bit queue bound, and retains its capacity across frames. Texture streaming supports 1-6 removed mip levels, optional 0-16384 MiB restoration RAM cache and automatic admission (0) or a 1-16384 new-reduction limit, and maximum-size caps including 256/512. Omitted capacity options retain legacy defaults. Minimum distance size is selectable from 256, 512, 1024, 2048 and 4096 pixels; older settings default to 256. Restoration options retryOnHeadroom, urgentRestores and adaptiveRestoreHold default on and can be toggled independently for comparisons. Memory-blocked restores retry early only after fresh usable capacity improves; source/resource failures retain their backoff. Urgent detail may borrow at most 256 MiB while preserving a 256 MiB minimum reserve and all pending allocations. Post-restore distance reduction holds adapt to headroom, cap at 30 seconds and release under pressure. A tighter size cap may still apply without authorizing deeper distance reductions or resetting the hold deadline. Shadow-culling pointLightFastPath is a default-on CPU comparison toggle for conservative near-light keep decisions. It leaves shadow policy thresholds and actor-part history unchanged; uncertain bounds use the full decision. Developer-only pointLightFastKeeps counts successful shortcuts, not time saved. Character and clothing texture coverage are separate default-off categories. Actor textures load at full size and require current attached NPC ownership, conservative animated bounds and player/preview protection before reduction. Ordinary sun/point radius and angular controls retain existing defaults; H3 uses the configured limits. Options characterMinimumSize and clothingMinimumSize independently override the distance floor for their category; zero follows the global minimumSize. Shared consumers keep the strongest floor, while maximumSize remains an explicit override. Options excludedPaths adds reversible full-detail protection using bounded normalized path fragments, including remembered loads; clearing the list permits streaming again. Applying residency settings invalidates unfinished reductions; restoration remains memory-admitted. Texture streaming auxiliary-map switches independently cover height/displacement, PBR properties, glow, 2D reflection masks, lighting maps, layers/PBR features, file-backed character detail, and terrain overlay/noise. All default on, require applicable surface/actor coverage, and retain file/resource protection. Disabling a map group restores its shared textures as memory allows. Supplying categories replaces the selection: omitted fields are false. Omit categories to retain all current choices. Common typed uncompressed DDS maps are supported when their source layout is canonical and tightly packed.","inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"properties":{"contractMajor":{"type":"integer","const":1},"clientId":{"type":"string","minLength":1,"maxLength":128},"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},"action":{"type":"string","enum":["registry","snapshot","features","issues","preset_compatibility","settings","texture_streaming","texture_streaming_pressure","constraints","preflight","execute","shadow_culling","sun_receiver_trace","sun_receiver","terrain_seams","fur_shells","reverse_z","vr_alpha_list"]},"textureStreaming":{"type":"object","additionalProperties":false,"required":["enabled","maximumMipDrop"],"properties":{"enabled":{"type":"boolean","description":"Default-enabled master switch; SPS or rejected scene inventory can keep effective enabled false until restart. Inspect unavailableReason.","default":true},"maximumMipDrop":{"type":"integer","minimum":1,"maximum":6,"description":"Maximum distance-based mip reduction; each level halves dimensions, retaining the selected minimum size and live stereo demand. Default 2."},"categories":{"type":"object","additionalProperties":false,"properties":{"landscapeStatics":{"type":"boolean","default":true},"alphaTestedStatics":{"type":"boolean","default":true},"emissiveStatics":{"type":"boolean","default":true},"terrain":{"type":"boolean","default":true},"parallax":{"type":"boolean","default":true},"characters":{"type":"boolean","default":false,"description":"Allow supported file-backed NPC body, face and hair diffuse/normal textures. Player, preview, generated and unsupported shared resources remain protected."},"clothing":{"type":"boolean","default":false,"description":"Allow supported skinned NPC clothing and armor diffuse/normal textures independently of character coverage."},"heightMaps":{"type":"boolean"},"materialProperties":{"type":"boolean"},"glowMaps":{"type":"boolean"},"reflectionMasks":{"type":"boolean"},"lightingMaps":{"type":"boolean"},"layerMaps":{"type":"boolean"},"characterDetailMaps":{"type":"boolean"},"terrainDetailMaps":{"type":"boolean"},"worldObjects":{"type":"boolean"}}},"modes":{"type":"object","additionalProperties":false,"required":["onPressure","continuous"],"properties":{"onPressure":{"type":"boolean","default":true},"continuous":{"type":"boolean","default":false}}},"options":{"type":"object","additionalProperties":false,"required":["reserveMiB","rememberedSizes","maximumSize"],"properties":{"reserveMiB":{"type":"integer","minimum":256,"maximum":8192,"multipleOf":256,"default":1024},"rememberedSizes":{"type":"boolean","default":true},"maximumSize":{"type":"integer","enum":[0,256,512,1024,2048,4096,8192],"default":0,"description":"Zero is unlimited; cap applies to eligible textures even nearby and without memory pressure."},"ramCacheMiB":{"type":"integer","minimum":0,"maximum":16384,"default":512,"description":"Restoration RAM-cache budget in MiB; zero disables caching. Active payloads remain separately owned. System-memory pressure can clear cached entries."},"maximumReducedTextures":{"type":"integer","minimum":0,"maximum":16384,"default":0,"description":"0 uses automatic admission within bounded tracking memory and frame work; positive values limit new reductions. Lowering it preserves existing reductions and restoration service; remembered loads may exceed this count."},"minimumSize":{"type":"integer","enum":[256,512,1024,2048,4096],"default":256,"description":"Minimum longest edge for distance streaming. Explicit maximumSize caps can override this floor; the mip-depth limit and live stereo demand still apply."},"retryOnHeadroom":{"type":"boolean","default":true,"description":"Retry memory-blocked restores within the normal one-second wait only after fresh headroom improves enough for admission. Source/resource failures retain their backoff."},"urgentRestores":{"type":"boolean","default":true,"description":"Required preview detail or finite projected demand at least twice the resident edge can use up to 256 MiB of reserve, keeping at least 256 MiB. Pending allocations and priority work remain enforced."},"adaptiveRestoreHold":{"type":"boolean","default":true,"description":"Hold restored detail against distance reduction for up to 30 seconds, scaled by headroom above reserve after pending and soft recovery demand. Releases under pressure or priority work. A tighter size cap may still apply without authorizing deeper distance reductions or resetting the hold deadline."},"characterMinimumSize":{"type":"integer","enum":[0,256,512,1024,2048,4096],"default":0,"description":"Minimum longest edge for distance-streamed NPC body, face and hair; 0 follows minimumSize. Shared consumers retain the strongest minimum. maximumSize can override this floor. Requires the matching category."},"clothingMinimumSize":{"type":"integer","enum":[0,256,512,1024,2048,4096],"default":0,"description":"Minimum longest edge for distance-streamed NPC clothing and armor; 0 follows minimumSize. Shared consumers retain the strongest minimum. maximumSize can override this floor. Requires the matching category."},"excludedPaths":{"type":"array","maxItems":64,"items":{"type":"string","minLength":1,"maxLength":260},"default":[],"description":"Plain texture-path fragments; case and slashes are normalized, optional Data/Textures prefix removed, and duplicates collapsed. No wildcards, absolute paths, traversal or control characters. At most 8192 characters including one separator per entry. Matching resources stay full size, including remembered loads; existing reductions restore as safe memory headroom permits. An empty array clears these additional exclusions."}}}}},"featureShortName":{"type":"string","description":"Canonical feature short name. settings also accepts CSUtility, CS Utility, OSUtility and OS Utility compatibility aliases. Legacy utility names return their old settings shape backed by Visuals; responses identify canonicalFeatureShortName and compatibilityAlias. Legacy vlIntensity and godrayFinalBrightness are retained only for preset/API round trips and have no rendering effect; use Volumetric Lighting godray tuning. Boot mutations require AdaptiveBrightness."},"mutation":{"type":"object","required":["action","expectedStateRevision","featureShortName","disabled"],"properties":{"action":{"type":"string","const":"set_disabled_at_boot"},"expectedStateRevision":{"type":"integer","minimum":0},"featureShortName":{"type":"string"},"disabled":{"type":"boolean"},"persist":{"type":"boolean"},"allowDisruptive":{"type":"boolean"},"preflightToken":{"type":"string"}}},"debugForceStreaming":{"type":"boolean","description":"Deprecated alias for modes.continuous; requires enabled streaming, now saved normally. Accepted only with texture_streaming; conflicting modes input is rejected."},"pressureSimulation":{"type":"object","additionalProperties":false,"properties":{"durationMilliseconds":{"type":"integer","minimum":0,"maximum":30000},"freeMiB":{"type":"integer","minimum":0,"maximum":65536}},"required":["durationMilliseconds"],"allOf":[{"if":{"properties":{"durationMilliseconds":{"minimum":1}},"required":["durationMilliseconds"]},"then":{"required":["freeMiB"]},"else":{"not":{"required":["freeMiB"]}}}]},"shadowCulling":{"type":"object","additionalProperties":false,"description":"Partial Light Limit Fix shadow-culling update. Existing sun/torch/NPC distances are 5..300 m. Tiny-part distances are 0..300 m and radius is 0..50 cm; any zero tiny-part slider disables that policy. No settings are saved by this action.","properties":{"sun":{"type":"boolean","default":true},"torch":{"type":"boolean","default":true},"actors":{"type":"boolean","default":true},"skipFlameEnclosure":{"type":"boolean","default":true,"description":"Omit small placed flame-holder shadows for their own parabolic light, and rigid same-actor carried meshes whose bounds enclose their dynamic point light. Skinned carried meshes retain shadows. Independent of distance culling and interiorTorches; uncertain ownership retains the shadow."},"carriedLightNearCutoff":{"type":"boolean","default":false,"description":"Opt-in near-shadow cutoff for dynamic actor-carried point lights. Suppresses fragments within the smaller of 12 game units and 4.6875 percent of light radius; can remove nearby object shadows. Placed lights unaffected. Independent of distance culling and interiorTorches; disabled with SPS. Runtime toggle does not recompile shaders."},"smallActorParts":{"type":"boolean","default":true,"description":"Omit tiny skinned actor-part shadow draws using actor-distance hysteresis, stereo checks and projected-shadow safeguards. Defaults on; saved explicit off choices are retained."},"actorPartDistanceMeters":{"type":"number","minimum":0,"maximum":300,"default":7.14,"description":"Actor-distance cutoff in metres before the fixed movement margin. 0 disables smallActorParts while preserving the return setting. Positive cutoff must be at least a positive return distance."},"actorPartReturnDistanceMeters":{"type":"number","minimum":0,"maximum":300,"default":6.426,"description":"Actor-distance return threshold in metres before the fixed movement margin. 0 disables smallActorParts; when cutoff is positive, return must not exceed it. Equal positive distances remove hysteresis."},"interiorTorches":{"type":"boolean","default":true},"minimumDistanceMeters":{"type":"number","minimum":5,"maximum":300,"description":"Deprecated session alias setting both sun/torch distances; cannot be combined with their separate fields."},"actorDistanceMeters":{"type":"number","minimum":5,"maximum":300,"default":50,"description":"Actor-position cutoff in metres for skinned character shadows; return at 90%. Uses the nearer VR eye, without the ordinary world-object movement margin or projected-size tests."},"sunDistanceMeters":{"type":"number","minimum":5,"maximum":300,"default":20},"torchDistanceMeters":{"type":"number","minimum":5,"maximum":300,"default":15},"actorPartRadiusCentimeters":{"type":"number","minimum":0,"maximum":50,"default":11.424,"description":"Maximum eligible actor-part and projected-shadow bounding radius in centimetres, not diameter. 0 disables smallActorParts; larger positive values admit larger parts. Stereo, angular-size and lighting safeguards remain."},"worldObjects":{"type":"boolean","default":true,"description":"Include non-skinned movable and animated world casters in ordinary sun/torch culling. False retains static-only eligibility. Does not enable culling by itself or change texture streaming."},"pointLightFastPath":{"type":"boolean","default":true,"description":"Optional CPU fast path for ordinary point-light shadow checks. Keeps a caster early only when finite conservative bounds prove it cannot be culled, including the largest enabled object/actor limit. Borderline values use the full policy. Preserves small actor-part return history, flame-holder decisions and native illumination. Does not enable culling by itself; no shader recompilation."},"sunRadiusLimit":{"type":"number","minimum":1,"maximum":1024,"default":150,"description":"Ordinary sun projected shadow-radius limit in game units. Higher permits more culling; NPC limits remain independent."},"torchRadiusLimit":{"type":"number","minimum":1,"maximum":1024,"default":150,"description":"Ordinary point-light projected shadow-radius limit in game units. Light magnification still applies. Higher permits more culling."},"sunAngularSize":{"type":"number","minimum":0.001,"maximum":0.25,"default":0.035,"description":"Ordinary sun projected shadow-radius / eye-distance limit. Higher permits more culling."},"torchAngularSize":{"type":"number","minimum":0.001,"maximum":0.25,"default":0.035,"description":"Ordinary point-light projected shadow-radius / eye-distance limit. Higher permits more culling."}},"allOf":[{"not":{"required":["minimumDistanceMeters","sunDistanceMeters"]}},{"not":{"required":["minimumDistanceMeters","torchDistanceMeters"]}}]},"operation":{"type":"string","enum":["status","meshes","start","stop","read","release"]},"formId":{"type":"string"},"geometryIndex":{"type":"integer","minimum":0,"maximum":255,"description":"Requires an integer JSON token; floating-point values are rejected."},"expectedGeometry":{"type":"integer","minimum":1,"maximum":18446744073709551615,"description":"Requires an integer JSON token; floating-point values are rejected."},"expectedProperty":{"type":"integer","minimum":1,"maximum":18446744073709551615,"description":"Requires an integer JSON token; floating-point values are rejected."},"maximumFrames":{"type":"integer","minimum":1,"maximum":3600,"description":"Expires at this many CSX render frames or 30 seconds, whichever comes first. Requires an integer JSON token; floating-point values are rejected."},"traceId":{"type":"string","minLength":1,"maxLength":64},"lane":{"type":"integer","minimum":0,"maximum":15,"description":"Requires an integer JSON token; floating-point values are rejected."},"offset":{"type":"integer","minimum":0,"maximum":4096,"description":"Requires an integer JSON token; floating-point values are rejected."},"limit":{"type":"integer","minimum":1,"maximum":256,"description":"Requires an integer JSON token; floating-point values are rejected."},"mode":{"type":"string","enum":["observe","repair"],"default":"observe"},"scope":{"type":"string","enum":["selected","all"],"default":"selected"},"sunReceiver":{"type":"object","additionalProperties":false,"properties":{"enabled":{"type":"boolean"},"logging":{"type":"boolean"}},"description":"DevBench-build-only session overrides for the ordinary sun receiver repair and periodic CSX.log reporting; omitted fields are retained."},"terrainSeams":{"type":"object","additionalProperties":false,"required":["enabled"],"properties":{"enabled":{"type":"boolean"}}},"furShells":{"type":"object","additionalProperties":false,"properties":{"Enabled":{"type":"boolean","default":false},"HideCoveredFur":{"type":"boolean"},"OverlayFur":{"type":"boolean"},"ShellCount":{"type":"integer","minimum":1,"maximum":32,"default":12},"Length":{"type":"number","minimum":0.05,"maximum":6},"BodyLength":{"type":"number","minimum":0.05,"maximum":3},"Droop":{"type":"number","minimum":0,"maximum":2},"RootThreshold":{"type":"number","minimum":0,"maximum":1},"TipThreshold":{"type":"number","minimum":0,"maximum":1},"RootDarkening":{"type":"number","minimum":0,"maximum":1},"ShellColor":{"type":"number","minimum":0,"maximum":1},"FadeStart":{"type":"number","minimum":0,"maximum":8000},"FadeEnd":{"type":"number","minimum":0,"maximum":8000},"MinFurPixels":{"type":"number","minimum":0,"maximum":16,"default":0,"description":"Projected fur thickness in pixels below which strand density fades; zero disables size thinning. DistanceShellBudget independently controls distance layer reduction."},"EnableWind":{"type":"boolean","default":false,"description":"Weather-driven bending using Skyrim wind; additional vertex work."},"EnableWetFur":{"type":"boolean","default":false,"description":"Clumping, darkening and collapse from active CSX Wetterness weather wetness on actors; additional vertex and pixel work."},"EnableTouch":{"type":"boolean","default":false,"description":"Actor and VR hand contact compression. Adds CPU tracking and per-shell vertex capsule loops."},"EnableDentRecovery":{"type":"boolean","default":false,"description":"Retain up to four fading dents per skinned mesh while contact compression is enabled. Adds CPU skin sampling and vertex capsule loops."},"FitHandCapsules":{"type":"boolean","default":false,"description":"Fit VR hand radii from CPU mesh data instead of fixed skeleton radii. Adds fitting and periodic equipment checks."},"PreciseContactSelection":{"type":"boolean","default":false,"description":"Rank contacts against sampled skinned vertices instead of mesh bounds. Additional CPU work."},"EnableHeldObjects":{"type":"boolean","default":false,"description":"Include HIGGS held weapon and grabbed-object capsules in VR. HIGGS remains optional."},"EnableInertia":{"type":"boolean","default":false,"description":"Per-mesh critically damped inertia spring; additional CPU and vertex work."},"ShowTouchEdges":{"type":"boolean","default":false,"description":"Visualize live contact and recovering dents while EnableTouch is on."},"DistanceShellBudget":{"type":"boolean","default":true,"description":"Reduce layer count with distance. Disable for OS projected-size layers with distance density thinning, potentially drawing more layers."},"WindStrength":{"type":"number","minimum":0,"maximum":2,"default":1},"WetStrength":{"type":"number","minimum":0,"maximum":1,"default":1},"TouchStrength":{"type":"number","minimum":0,"maximum":2,"default":1},"InertiaStrength":{"type":"number","minimum":0,"maximum":2,"default":1},"InertiaFrequency":{"type":"number","minimum":0.5,"maximum":100,"default":3.82},"InertiaGain":{"type":"number","minimum":0.1,"maximum":4,"default":2},"InertiaLengthExponent":{"type":"number","minimum":0,"maximum":2.5,"default":0.5},"InertiaDroopExponent":{"type":"number","minimum":0,"maximum":1.5,"default":0.5},"InertiaMaxBend":{"type":"number","minimum":0.05,"maximum":2,"default":1},"ContactRange":{"type":"number","minimum":100,"maximum":1600,"default":800},"InertiaPreset":{"type":"integer","enum":[0,1,2],"default":0,"description":"0 Stylized, 1 Realistic, 2 Custom. Tuning sliders apply to Custom."},"ContactLimit":{"type":"integer","minimum":1,"maximum":8,"default":8,"description":"Live contacts per mesh; dent recovery can add four more."}}},"shellTexture":{"type":"string","minLength":1,"maxLength":1024,"description":"Exact resolved shell path returned in shellTextures; requires overrideAction."},"overrideAction":{"type":"string","enum":["apply","reload","save"],"description":"apply requires shellOverride; reload and save use the resolved texture. No implicit global persistence."},"shellOverride":{"type":"object","additionalProperties":false,"properties":{"Enabled":{"type":"boolean","default":true},"ShellCount":{"type":"integer","minimum":1,"maximum":32,"default":12},"Length":{"type":"number","minimum":0.05,"maximum":6},"Droop":{"type":"number","minimum":0,"maximum":2},"RootThreshold":{"type":"number","minimum":0,"maximum":1},"TipThreshold":{"type":"number","minimum":0,"maximum":1},"RootDarkening":{"type":"number","minimum":0,"maximum":1},"ShellColor":{"type":"number","minimum":0,"maximum":1},"FadeStart":{"type":"number","minimum":0,"maximum":8000},"FadeEnd":{"type":"number","minimum":0,"maximum":8000}}},"reverseZEnabled":{"type":"boolean","description":"Next-boot request only; changes are marked unsaved and require Save and restart. Unavailable features or an unavailable settings baseline are rejected without changing the request. Requires action reverse_z."},"alphaPassIntegrity":{"type":"object","additionalProperties":false,"required":["enabled"],"properties":{"enabled":{"type":"boolean"}}}},"allOf":[{"if":{"properties":{"action":{"const":"texture_streaming_pressure"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","contractMajor","clientId","commandId","expectedBuildId","pressureSimulation"]}},"else":{"not":{"required":["pressureSimulation"]}}},{"if":{"properties":{"action":{"const":"sun_receiver_trace"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","contractMajor","clientId","commandId","expectedBuildId","operation","formId","geometryIndex","expectedGeometry","expectedProperty","maximumFrames","traceId","lane","offset","limit","mode","scope"]},"allOf":[{"if":{"properties":{"operation":{"const":"start"}},"required":["operation"]},"then":{"required":["traceId","maximumFrames"],"allOf":[{"if":{"properties":{"scope":{"const":"all"}},"required":["scope"]},"then":{"not":{"anyOf":[{"required":["formId"]},{"required":["geometryIndex"]},{"required":["expectedGeometry"]},{"required":["expectedProperty"]}]}},"else":{"required":["formId","geometryIndex","expectedGeometry","expectedProperty"]}}]},"else":{"not":{"anyOf":[{"required":["mode"]},{"required":["scope"]}]}}},{"if":{"properties":{"operation":{"const":"meshes"}},"required":["operation"]},"then":{"required":["formId"]}},{"if":{"properties":{"operation":{"const":"stop"}},"required":["operation"]},"then":{"required":["traceId"]}},{"if":{"properties":{"operation":{"const":"read"}},"required":["operation"]},"then":{"required":["traceId","lane"]}},{"if":{"properties":{"operation":{"const":"release"}},"required":["operation"]},"then":{"required":["traceId"]}}]},"else":{"not":{"anyOf":[{"required":["mode"]},{"required":["scope"]}]}}},{"if":{"properties":{"action":{"const":"sun_receiver"}},"required":["action"]},"then":{"propertyNames":{"enum":["contractMajor","clientId","commandId","action","expectedBuildId","sunReceiver"]}},"else":{"not":{"required":["sunReceiver"]}}},{"if":{"required":["alphaPassIntegrity"]},"then":{"properties":{"action":{"const":"vr_alpha_list"}}}},{"if":{"properties":{"action":{"const":"vr_alpha_list"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","contractMajor","clientId","commandId","expectedBuildId","alphaPassIntegrity"]}}}]},"outputSchema":{"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged.","type":"object","$defs":{"streamingObservations":{"type":"object","description":"Cumulative observation/check counters, not unique textures; logical retirement totals do not measure physical VRAM reclaimed.","properties":{"excludedObservations":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"blockedChecks":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"lastBlock":{"type":"string"},"nodesVisited":{"type":"integer","minimum":0},"geometryObservations":{"type":"integer","minimum":0},"textureObservations":{"type":"integer","minimum":0},"candidateRegistrations":{"type":"integer","minimum":0},"staticGeometryObservations":{"type":"integer","minimum":0},"supportedMaterialObservations":{"type":"integer","minimum":0},"measurableGeometryObservations":{"type":"integer","minimum":0},"scansCompleted":{"type":"integer","minimum":0},"demandChecks":{"type":"integer","minimum":0},"shrinkCandidates":{"type":"integer","minimum":0},"requiredRestoreCandidates":{"type":"integer","minimum":0},"retiredReplacements":{"type":"integer","minimum":0},"retiredReductions":{"type":"integer","minimum":0},"retiredLogicalReductionBytes":{"type":"integer","minimum":0},"retiredCancelledUploads":{"type":"integer","minimum":0}}},"streamingDiagnosticSample":{"type":"object","properties":{"texturePath":{"type":"string","maxLength":256},"geometryName":{"type":"string","maxLength":128}}}},"properties":{"result":{"properties":{"diagnostics":{"$ref":"#/$defs/streamingObservations","description":"measurableGeometryObservations counts valid world bounds; CPU vertex availability does not govern admission."},"inventory":{"type":"object","description":"Cached inventory and requested mip changes; desired counts are not admission decisions.","properties":{"scan":{"type":"integer","minimum":0},"completeScan":{"type":"integer","minimum":0},"frontierNodes":{"type":"integer","minimum":0},"desiredShrinks":{"type":"integer","minimum":0},"desiredRestores":{"type":"integer","minimum":0}}},"demand":{"type":"object","properties":{"eyeCount":{"type":"integer","minimum":0},"sourceFrame":{"type":"integer","minimum":0},"sampledAtMs":{"type":"integer","minimum":0},"mipBias":{"type":"number"}}},"pressureEpisode":{"type":"object","properties":{"active":{"type":"boolean"},"startedAtMs":{"type":"integer","minimum":0},"summaryReported":{"type":"boolean"},"committedShrinks":{"type":["integer","null"],"minimum":0},"committedRestores":{"type":["integer","null"],"minimum":0},"observations":{"anyOf":[{"$ref":"#/$defs/streamingObservations"},{"type":"null"}]}}},"memory":{"type":"object","properties":{"recoveryDemandBytes":{"type":"integer","minimum":0,"description":"Soft future recovery demand; only optional refill is constrained."},"physicalBudgetBytes":{"type":"integer","minimum":0,"description":"Physical DXGI budget before the streaming-only test limit."},"pressureSimulated":{"type":"boolean","description":"This streaming observation applied an active lower-budget test; physical usage, pending bytes and other owners remain unchanged."}}},"categories":{"type":"object","additionalProperties":false,"properties":{"landscapeStatics":{"type":"boolean","default":true},"alphaTestedStatics":{"type":"boolean","default":true},"emissiveStatics":{"type":"boolean","default":true},"terrain":{"type":"boolean","default":true},"parallax":{"type":"boolean","default":true},"characters":{"type":"boolean","default":false,"description":"Allow supported file-backed NPC body, face and hair diffuse/normal textures. Player, preview, generated and unsupported shared resources remain protected."},"clothing":{"type":"boolean","default":false,"description":"Allow supported skinned NPC clothing and armor diffuse/normal textures independently of character coverage."},"heightMaps":{"type":"boolean"},"materialProperties":{"type":"boolean"},"glowMaps":{"type":"boolean"},"reflectionMasks":{"type":"boolean"},"lightingMaps":{"type":"boolean"},"layerMaps":{"type":"boolean"},"characterDetailMaps":{"type":"boolean"},"terrainDetailMaps":{"type":"boolean"},"worldObjects":{"type":"boolean"}}},"materialDiagnostics":{"type":"object","description":"Developer-only cumulative first-failed classification observations and bounded representatives for unprotected static or supported actor geometry.","properties":{"reasons":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"geometryTypes":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"disallowedFlagBits":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"samples":{"type":"object","additionalProperties":{"type":"object","properties":{"geometryName":{"type":"string","maxLength":128},"geometryType":{"type":"integer","minimum":0,"maximum":255},"shaderFlags":{"type":"integer","minimum":0},"disallowedFlags":{"type":"integer","minimum":0},"materialType":{"type":["integer","null"]},"materialFeature":{"type":["integer","null"]}}}}}},"debugForceStreaming":{"type":"boolean","description":"Deprecated mirror of modes.continuous."},"reductionRequested":{"type":"boolean","description":"Enabled distance streaming or size cap. Eligibility, demand and GPU safety still apply."},"textureDiagnostics":{"type":"object","description":"Developer-only cumulative first-failed resource contract checks and one bounded representative per result; unavailable DirectX descriptions are null.","properties":{"reasons":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"samples":{"type":"object","additionalProperties":{"type":"object","properties":{"texturePath":{"type":"string","maxLength":256},"unorderedAccess":{"type":"boolean"},"viewAvailable":{"type":"boolean"},"engineWidth":{"type":"integer","minimum":0,"description":"Zero means unavailable optional wrapper metadata."},"engineHeight":{"type":"integer","minimum":0,"description":"Zero means unavailable optional wrapper metadata."},"engineMips":{"type":"integer","minimum":0,"description":"Zero means unavailable optional wrapper metadata."},"texture":{"type":["object","null"],"properties":{"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0},"mipLevels":{"type":"integer","minimum":0},"arraySize":{"type":"integer","minimum":0},"format":{"type":"integer","minimum":0},"sampleCount":{"type":"integer","minimum":0},"sampleQuality":{"type":"integer","minimum":0},"usage":{"type":"integer","minimum":0},"bindFlags":{"type":"integer","minimum":0},"cpuAccessFlags":{"type":"integer","minimum":0},"miscFlags":{"type":"integer","minimum":0}}},"view":{"type":["object","null"],"properties":{"format":{"type":["integer","null"],"minimum":0},"dimension":{"type":["integer","null"],"minimum":0},"firstMip":{"type":["integer","null"],"minimum":0},"mipLevels":{"type":["integer","null"],"minimum":0}}}}}}}},"demandDiagnostics":{"type":"object","description":"Developer-only projected-bound demand observations after consumer validation; requiredEdge null means invalid or unavailable demand. One bounded first sample per result.","properties":{"reasons":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"samples":{"type":"object","additionalProperties":{"type":"object","properties":{"texturePath":{"type":"string","maxLength":256},"geometryName":{"type":"string","maxLength":128},"requiredEdge":{"type":["number","null"]},"fullWidth":{"type":"integer","minimum":0},"fullHeight":{"type":"integer","minimum":0},"mipLevels":{"type":"integer","minimum":0},"desiredDrop":{"type":"integer","minimum":0,"maximum":3},"consumers":{"type":"integer","minimum":0},"boundCenter":{"type":"array","minItems":3,"maxItems":3,"items":{"type":"number"}},"boundRadius":{"type":"number"},"currentFrame":{"type":"integer","minimum":0},"sourceFrame":{"type":"integer","minimum":0},"sampledAtMs":{"type":"integer","minimum":0},"mipBias":{"type":"number"},"eyeCount":{"type":"integer","minimum":0},"eyes":{"type":"array","maxItems":2,"items":{"type":"object","properties":{"position":{"type":"array","minItems":3,"maxItems":3,"items":{"type":"number"}},"renderWidth":{"type":"number"},"renderHeight":{"type":"number"},"outputWidth":{"type":"number"},"outputHeight":{"type":"number"},"projectionX":{"type":"number"},"projectionY":{"type":"number"}}}}}}}}},"transfers":{"type":"object","description":"Cumulative committed transfer counts and actual completed source reads; no physical memory or FPS claim.","properties":{"gpuCopyShrinks":{"type":"integer","minimum":0},"cachedRestores":{"type":"integer","minimum":0},"ddsRestores":{"type":"integer","minimum":0},"sourceHeaderReads":{"type":"integer","minimum":0},"sourcePayloadReads":{"type":"integer","minimum":0},"sourceBytesRead":{"type":"integer","minimum":0}}},"restorationCache":{"type":"object","description":"Bounded immutable CPU pixels, independent of GPU memory accounting; evicted pixels may remain pinned by one active restoration.","properties":{"limitBytes":{"type":"integer","minimum":0},"bytes":{"type":"integer","minimum":0},"entries":{"type":"integer","minimum":0},"generation":{"type":"integer","minimum":0},"hits":{"type":"integer","minimum":0},"misses":{"type":"integer","minimum":0},"evictions":{"type":"integer","minimum":0},"storeFailures":{"type":"integer","minimum":0}}},"modes":{"type":"object","additionalProperties":false,"required":["onPressure","continuous"],"properties":{"onPressure":{"type":"boolean","default":true},"continuous":{"type":"boolean","default":false}}},"externalStreamingConflict":{"type":"boolean","description":"Loaded SPS.dll inhibits CSX streaming before installing its DDS hook."},"unavailableReason":{"type":"string"},"options":{"type":"object","additionalProperties":false,"required":["reserveMiB","rememberedSizes","maximumSize","ramCacheMiB","maximumReducedTextures","minimumSize","retryOnHeadroom","urgentRestores","adaptiveRestoreHold"],"properties":{"reserveMiB":{"type":"integer","minimum":256,"maximum":8192,"multipleOf":256,"default":1024},"rememberedSizes":{"type":"boolean","default":true},"maximumSize":{"type":"integer","enum":[0,256,512,1024,2048,4096,8192],"default":0,"description":"Zero is unlimited; cap applies to eligible textures even nearby and without memory pressure."},"ramCacheMiB":{"type":"integer","minimum":0,"maximum":16384,"default":512,"description":"Restoration RAM-cache budget in MiB; zero disables caching. Active payloads remain separately owned. System-memory pressure can clear cached entries."},"maximumReducedTextures":{"type":"integer","minimum":0,"maximum":16384,"default":0,"description":"0 uses automatic admission within bounded tracking memory and frame work; positive values limit new reductions. Lowering it preserves existing reductions and restoration service; remembered loads may exceed this count."},"minimumSize":{"type":"integer","enum":[256,512,1024,2048,4096],"default":256,"description":"Minimum longest edge for distance streaming. Explicit maximumSize caps can override this floor; the mip-depth limit and live stereo demand still apply."},"retryOnHeadroom":{"type":"boolean","default":true,"description":"Retry memory-blocked restores within the normal one-second wait only after fresh headroom improves enough for admission. Source/resource failures retain their backoff."},"urgentRestores":{"type":"boolean","default":true,"description":"Required preview detail or finite projected demand at least twice the resident edge can use up to 256 MiB of reserve, keeping at least 256 MiB. Pending allocations and priority work remain enforced."},"adaptiveRestoreHold":{"type":"boolean","default":true,"description":"Hold restored detail against distance reduction for up to 30 seconds, scaled by headroom above reserve after pending and soft recovery demand. Releases under pressure or priority work. A tighter size cap may still apply without authorizing deeper distance reductions or resetting the hold deadline."},"characterMinimumSize":{"type":"integer","enum":[0,256,512,1024,2048,4096],"default":0,"description":"Minimum longest edge for distance-streamed NPC body, face and hair; 0 follows minimumSize. Shared consumers retain the strongest minimum. maximumSize can override this floor. Requires the matching category."},"clothingMinimumSize":{"type":"integer","enum":[0,256,512,1024,2048,4096],"default":0,"description":"Minimum longest edge for distance-streamed NPC clothing and armor; 0 follows minimumSize. Shared consumers retain the strongest minimum. maximumSize can override this floor. Requires the matching category."},"excludedPaths":{"type":"array","maxItems":64,"items":{"type":"string","minLength":1,"maxLength":260},"default":[],"description":"Plain texture-path fragments; case and slashes are normalized, optional Data/Textures prefix removed, and duplicates collapsed. No wildcards, absolute paths, traversal or control characters. At most 8192 characters including one separator per entry. Matching resources stay full size, including remembered loads; existing reductions restore as safe memory headroom permits. An empty array clears these additional exclusions."}}},"rememberedSizes":{"type":"object","description":"Bounded persistent metadata for previously validated DDS sources. Reduced loads verify the current header and length and retain full-source restoration metadata. First-time, protected and externally capped loads are unchanged.","properties":{"hookReady":{"type":"boolean"},"ready":{"type":"boolean"},"entries":{"type":"integer"},"loadedReduced":{"type":"integer"},"rejectedSources":{"type":"integer"},"failures":{"type":"integer"},"activeLoads":{"type":"integer"},"unsaved":{"type":"boolean"},"error":{"type":"string"},"protectionLimit":{"type":"boolean","description":"Protection inventory is full; remembered loads fail closed for this session."},"previewLoadGuardActive":{"type":"boolean","description":"Inventory preview loading bypasses remembered dimension reductions."}}},"distanceReductionRequested":{"type":"boolean","description":"Enabled continuous mode or the selected pressure trigger; excludes the independent size cap."},"uploadCount":{"type":"integer","minimum":0,"maximum":2,"description":"Submitted replacements waiting for completion or retirement outside the active preparation slot."},"uploadLimit":{"type":"integer","const":2},"materialDemandCache":{"type":"object","description":"Developer-only cumulative reuse within renderer-owned updates; invalidated between updates and after inventory/publication changes.","properties":{"hits":{"type":"integer","minimum":0},"computations":{"type":"integer","minimum":0}}},"terrainDiagnostics":{"type":"object","description":"Developer-only terrain attribution; counts operations, not unique textures. A shared terrain/static resource counts as terrain. Retirement totals are logical capacity, not measured physical VRAM.","properties":{"committedShrinks":{"type":"integer","minimum":0},"committedRestores":{"type":"integer","minimum":0},"retiredReductions":{"type":"integer","minimum":0},"retiredLogicalReductionBytes":{"type":"integer","minimum":0},"materials":{"type":"object","description":"Developer-only cumulative first-failed classification observations and bounded representatives for unprotected static or supported actor geometry.","properties":{"reasons":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"geometryTypes":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"disallowedFlagBits":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"samples":{"type":"object","additionalProperties":{"type":"object","properties":{"geometryName":{"type":"string","maxLength":128},"geometryType":{"type":"integer","minimum":0,"maximum":255},"shaderFlags":{"type":"integer","minimum":0},"disallowedFlags":{"type":"integer","minimum":0},"materialType":{"type":["integer","null"]},"materialFeature":{"type":["integer","null"]}}}}}},"lastReduction":{"type":["object","null"],"description":"Last committed terrain-consumer reduction; GPU completion is reported separately by retiredReductions.","properties":{"texturePath":{"type":"string","maxLength":256},"resourceSerial":{"type":"integer","minimum":0},"requiredCategories":{"type":"integer","minimum":0},"fullWidth":{"type":"integer","minimum":0},"fullHeight":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0},"previousDrop":{"type":"integer","minimum":0},"drop":{"type":"integer","minimum":0}}},"records":{"type":"integer","minimum":0},"reducedTextures":{"type":"integer","minimum":0},"desiredShrinks":{"type":"integer","minimum":0},"inventory":{"$ref":"#/$defs/streamingObservations"},"exclusionSamples":{"type":"object","additionalProperties":{"$ref":"#/$defs/streamingDiagnosticSample"}},"blockedSamples":{"type":"object","additionalProperties":{"$ref":"#/$defs/streamingDiagnosticSample"}},"textures":{"type":"object","description":"Terrain-only texture contract observations, using textureDiagnostics semantics."},"demand":{"type":"object","description":"Terrain-only stereo demand observations, using demandDiagnostics semantics."}}},"pressureSimulation":{"type":"object","description":"DevBench-only streaming test configuration. active describes the timer; memory.pressureSimulated identifies an applied observation. Expiry retains the last configuration for inspection but restores physical sampling.","properties":{"active":{"type":"boolean"},"headroomMiB":{"type":"integer","minimum":0,"maximum":65536},"budgetBytes":{"type":"integer","minimum":0},"startedAtMs":{"type":"integer","minimum":0},"expiresAtMs":{"type":"integer","minimum":0},"remainingMilliseconds":{"type":"integer","minimum":0,"maximum":30000},"deviceGeneration":{"type":"integer","minimum":0}}},"requestedEnabled":{"type":"boolean","description":"Persistent master switch; enabled reports effective state after conflict inhibition."},"settings":{"type":"object","properties":{"sun":{"type":"boolean"},"torch":{"type":"boolean"},"actors":{"type":"boolean"},"skipFlameEnclosure":{"type":"boolean","default":true,"description":"Omit small placed flame-holder shadows for their own parabolic light, and rigid same-actor carried meshes whose bounds enclose their dynamic point light. Skinned carried meshes retain shadows. Independent of distance culling and interiorTorches; uncertain ownership retains the shadow."},"carriedLightNearCutoff":{"type":"boolean","default":false,"description":"Opt-in near-shadow cutoff for dynamic actor-carried point lights. Suppresses fragments within the smaller of 12 game units and 4.6875 percent of light radius; can remove nearby object shadows. Placed lights unaffected. Independent of distance culling and interiorTorches; disabled with SPS. Runtime toggle does not recompile shaders."},"smallActorParts":{"type":"boolean","default":true,"description":"Omit tiny skinned actor-part shadow draws using actor-distance hysteresis, stereo checks and projected-shadow safeguards. Defaults on; saved explicit off choices are retained."},"actorPartDistanceMeters":{"type":"number","minimum":0,"maximum":300,"default":7.14,"description":"Actor-distance cutoff in metres before the fixed movement margin. 0 disables smallActorParts while preserving the return setting. Positive cutoff must be at least a positive return distance."},"actorPartReturnDistanceMeters":{"type":"number","minimum":0,"maximum":300,"default":6.426,"description":"Actor-distance return threshold in metres before the fixed movement margin. 0 disables smallActorParts; when cutoff is positive, return must not exceed it. Equal positive distances remove hysteresis."},"interiorTorches":{"type":"boolean"},"actorDistanceMeters":{"type":"number","minimum":5,"maximum":300,"default":50,"description":"Actor-position cutoff in metres for skinned character shadows; return at 90%. Uses the nearer VR eye, without the ordinary world-object movement margin or projected-size tests."},"sunDistanceMeters":{"type":"number","minimum":5,"maximum":300,"default":20},"torchDistanceMeters":{"type":"number","minimum":5,"maximum":300,"default":15},"actorPartRadiusCentimeters":{"type":"number","minimum":0,"maximum":50,"default":11.424,"description":"Maximum eligible actor-part and projected-shadow bounding radius in centimetres, not diameter. 0 disables smallActorParts; larger positive values admit larger parts. Stereo, angular-size and lighting safeguards remain."},"worldObjects":{"type":"boolean","default":true,"description":"Include non-skinned movable and animated world casters in ordinary sun/torch culling. False retains static-only eligibility. Does not enable culling by itself or change texture streaming."},"pointLightFastPath":{"type":"boolean","default":true,"description":"Optional CPU fast path for ordinary point-light shadow checks. Keeps a caster early only when finite conservative bounds prove it cannot be culled, including the largest enabled object/actor limit. Borderline values use the full policy. Preserves small actor-part return history, flame-holder decisions and native illumination. Does not enable culling by itself; no shader recompilation."},"sunRadiusLimit":{"type":"number","minimum":1,"maximum":1024,"default":150,"description":"Ordinary sun projected shadow-radius limit in game units. Higher permits more culling; NPC limits remain independent."},"torchRadiusLimit":{"type":"number","minimum":1,"maximum":1024,"default":150,"description":"Ordinary point-light projected shadow-radius limit in game units. Light magnification still applies. Higher permits more culling."},"sunAngularSize":{"type":"number","minimum":0.001,"maximum":0.25,"default":0.035,"description":"Ordinary sun projected shadow-radius / eye-distance limit. Higher permits more culling."},"torchAngularSize":{"type":"number","minimum":0.001,"maximum":0.25,"default":0.035,"description":"Ordinary point-light projected shadow-radius / eye-distance limit. Higher permits more culling."}},"additionalProperties":false},"available":{"type":"boolean"},"spsConflict":{"type":"boolean"},"active":{"type":"boolean"},"shadowCameras":{"type":"integer","minimum":0},"eyes":{"type":"integer","minimum":0,"maximum":2},"sunSkipped":{"type":"integer","minimum":0},"torchSkipped":{"type":"integer","minimum":0,"description":"Rejected point-light shadow draw passes; native light collection is preserved."},"pointDrawsTested":{"type":"integer","minimum":0,"description":"Developer-only matched point-shadow draws evaluated by the caster policy; counts draws, not unique objects."},"actorPartDrawsSkipped":{"type":"integer","minimum":0,"description":"Developer-only tiny actor-part shadow draw rejections across sun and point lights; not unique actors."},"npcSkipped":{"type":"integer","minimum":0,"description":"Developer-only actor rejections: sun collection rejections plus point-shadow draw rejections, not unique actors."},"previewActive":{"type":"boolean"},"maximumPayloadMiB":{"type":"integer","const":3072},"mode":{"type":"string","enum":["observe","repair"]},"scope":{"type":"string","enum":["selected","all"]},"traceId":{"type":"string"},"generation":{"type":"integer","minimum":0},"quiescent":{"type":"boolean","description":"No admitted trace writers remain; terminal reads and release require true."},"appliedRepairs":{"type":"integer","minimum":0,"description":"Successful native mask OR operations; cumulative for this capture, not unique meshes."},"changedBeforeRepair":{"type":"integer","minimum":0,"description":"Candidates skipped because light data or mask changed before applying the repair."},"decisions":{"type":"object","additionalProperties":{"type":"integer","minimum":0}},"eventCount":{"type":"integer","minimum":0},"dropped":{"type":"integer","minimum":0,"description":"Detailed events lost to thread-lane or event capacity; absence cannot be inferred."},"observationOnly":{"type":"boolean"},"nativeWritesChanged":{"type":"boolean"},"upstreamObserversAvailable":{"type":"boolean"},"upstreamObserverError":{"type":"string"},"rootCauseVerdict":{"type":"string","const":"not_evaluated"},"events":{"type":"array","items":{"type":"object","properties":{"qpc":{"type":"integer"},"repairQpc":{"type":"integer","description":"QPC immediately after a successful repair; zero if none."},"call":{"type":"integer"},"frame":{"type":"integer"},"graphicsFrame":{"type":"integer"},"after":{"type":"integer","enum":[0,1]},"receiverEvaluated":{"type":"boolean"},"decision":{"type":["string","null"]},"repairApplied":{"type":"boolean"},"maskBefore":{"type":"integer"},"maskAfterRepair":{"type":"integer"},"mask":{"type":"integer"},"sunMask":{"type":"integer"},"referenceFormId":{"type":"integer"},"referenceIdentified":{"type":"boolean"},"geometryName":{"type":"string"},"distanceSquared":{"type":["number","null"]},"rangeSquared":{"type":["number","null"]},"passes":{"type":"array","items":{"type":"integer"}},"passOverflow":{"type":"integer","enum":[0,1]},"evaluatedLightData":{"type":"integer","description":"Light-data identity used for eligibility, checked again before repair."},"evaluatedMask":{"type":"integer","description":"Native mask used for eligibility, checked again before repair."},"frustum":{"type":"array","minItems":7,"maxItems":7,"items":{"type":["number","null"]},"description":"Left, right, top, bottom, near, far and orthographic 0/1; cull records use the culler frustum."}}}},"loggingAvailable":{"type":"boolean"},"loggingFailures":{"type":"integer"},"totalRepairs":{"type":"integer","description":"DevBench-build-only count of successful native repair calls since process start, including explicit developer repairs; not unique meshes."},"logIntervalMilliseconds":{"type":"integer","const":10000},"maximumExamples":{"type":"integer","const":4},"detailedCaptureActive":{"type":"boolean"},"ordinaryFix":{"type":"object","description":"Ordinary repair configuration; an active trace temporarily replaces its pass policy."},"failed":{"type":"boolean"},"enabled":{"type":"boolean"},"terrainEnabled":{"type":"boolean"},"pbrEnabled":{"type":"boolean"},"cachedQuads":{"type":"integer","minimum":0},"loadedQuads":{"type":"integer","minimum":0},"blendedQuads":{"type":"integer","minimum":0},"maximumBorrowedLayers":{"type":"integer","minimum":0},"blendRadius":{"type":"integer","minimum":0},"resourcesReady":{"type":"boolean"},"passesLastFrame":{"type":"integer","minimum":0},"stereoDrawsLastFrame":{"type":"integer","minimum":0},"monoDrawsLastFrame":{"type":"integer","minimum":0},"depthCopyWidth":{"type":"integer","minimum":0},"depthCopyHeight":{"type":"integer","minimum":0},"depthCopyFormat":{"type":"integer","minimum":0},"deferredPasses":{"type":"integer","minimum":0},"deferredOverlayPasses":{"type":"integer","minimum":0},"frameBodies":{"type":"integer","minimum":0},"rootTest":{"type":"boolean"},"depthCopyFailed":{"type":"boolean"},"resolvedShellTextures":{"type":"integer","minimum":0},"overriddenShellTextures":{"type":"integer","minimum":0},"shellTextures":{"type":"array","items":{"type":"object","properties":{"path":{"type":"string"},"overridden":{"type":"boolean"},"skin":{"type":"boolean"},"values":{"type":"object","additionalProperties":false,"properties":{"Enabled":{"type":"boolean","default":true},"ShellCount":{"type":"integer","minimum":1,"maximum":32,"default":12},"Length":{"type":"number","minimum":0.05,"maximum":6},"Droop":{"type":"number","minimum":0,"maximum":2},"RootThreshold":{"type":"number","minimum":0,"maximum":1},"TipThreshold":{"type":"number","minimum":0,"maximum":1},"RootDarkening":{"type":"number","minimum":0,"maximum":1},"ShellColor":{"type":"number","minimum":0,"maximum":1},"FadeStart":{"type":"number","minimum":0,"maximum":8000},"FadeEnd":{"type":"number","minimum":0,"maximum":8000}}}}}},"maxShellsLastFrame":{"type":"integer","minimum":0,"maximum":32,"description":"Maximum shell count bound for fur passes in the previous frame; 0 when no fur pass was bound."},"minDensityLastFrame":{"type":"number","minimum":0,"maximum":1,"description":"Minimum strand density bound for fur passes in the previous frame; 1 when no fur pass was bound."},"requested":{"type":"boolean"},"bootRequested":{"type":"boolean"},"renderingBlocked":{"type":"boolean"},"activationRejected":{"type":"boolean"},"additionalDepthBytesPerPixel":{"type":"number","minimum":0},"convertedTargetMask":{"type":"integer","minimum":0},"failure":{"type":"string","description":"First failure reason; empty when no failure has occurred."},"failurePhase":{"type":"string","enum":["none","activation","target_recreation","rendering"]},"failureGeneration":{"type":"integer","minimum":0,"description":"Failed target generation: attempted for preparation, committed for rendering; zero when no failure has occurred."},"restartRequired":{"type":"boolean","description":"Restart is needed to retry Reverse Z after a failure or apply a changed boot request. An activation decline retains standard depth for the current session."},"alphaPassIntegrity":{"type":"object","properties":{"installed":{"type":"boolean"},"enabled":{"type":"boolean"},"active":{"type":"boolean"},"installationError":{"type":"string"},"duplicatesSuppressed":{"type":"integer","minimum":0},"cacheAllocationFailures":{"type":"integer","minimum":0},"unverifiableMemberships":{"type":"integer","minimum":0},"maximumCachedGroups":{"type":"integer","const":32},"maximumCachedPasses":{"type":"integer","const":65536},"maximumWalkNodes":{"type":"integer","const":65536},"generation":{"type":"integer","minimum":0,"description":"Native queue lifecycle and override revision; changes during rendering."}}},"pointLightFastKeeps":{"type":"integer","minimum":0,"description":"Developer-only cumulative ordinary point-caster checks ended by a conservative near-light keep proof. Counts checks, not unique casters or measured time saved."}}}}}})";
		static const std::string snowDescriptor = [descriptor] {
			auto spec = json::parse(descriptor);
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("terrain_tessellation");
			spec["inputSchema"]["properties"]["terrainTessellation"] = TerrainTessellationPolicy::Schema();
			spec["inputSchema"]["properties"]["terrainTessellation"]["minProperties"] = 1;
			spec["inputSchema"]["properties"]["terrainTessellation"]["description"] = "Session settings patch. Uses the same measurement, save/load, startup and scene-ownership locks as the UI; rejected mutations return settings_locked with the reason.";
			spec["inputSchema"]["properties"]["terrainOperation"] = { { "type", "string" }, { "enum", { "inspect", "retry" } },
				{ "description", "inspect is read-only unless a settings patch is supplied. retry cannot include a patch and uses the UI mutation locks; an accepted retry invalidates previous tuning results." } };
			spec["outputSchema"]["properties"]["result"]["properties"]["terrainTessellation"] = {
				{ "type", "object" }, { "properties", { { "settings", TerrainTessellationPolicy::Schema() },
														  { "appliedSettings", TerrainTessellationPolicy::Schema() },
														  { "available", { { "type", "boolean" } } }, { "sessionOnly", { { "const", true } } },
														  { "failure", { { "type", "string" } } },
														  { "cacheFailed", { { "type", "boolean" } } }, { "deviceRemoved", { { "type", "boolean" } } },
														  { "warmingShaders", { { "type", "boolean" } } } } }
			};
			auto& terrainStatus = spec["outputSchema"]["properties"]["result"]["properties"]["terrainTessellation"]["properties"];
			for (const auto* flag : { "retryAvailable", "retryPending", "restartRequired" })
				terrainStatus[flag] = { { "type", "boolean" } };
			for (const auto* count : { "cachedQuads", "readyQuads", "rejectedQuads", "drawCount", "fallbackCount", "shaderVariants" })
				terrainStatus[count] = { { "type", "integer" }, { "minimum", 0 } };
			terrainStatus["fallbackCount"]["description"] = "Renderer failure transitions; explicit retry can recover eligible failures. Cache and decal failures have separate status fields.";
			terrainStatus["sharedBorderCells"] = { { "type", "integer" }, { "minimum", 0 }, { "description", "Complete landscape cells prepared for shared internal borders in the last completed frame. SharedBorders defaults off; its cached preflight requires all four compatible neighbours and prepared shader passes. Decals and material displacement retain protected borders." } };
			auto& coverage = terrainStatus["decalCoverage"];
			coverage = { { "type", "object" }, { "description", "Developer-only last completed frame: following counts successfully drawn decals once, footprintFallback counts decal-to-chunk associations, wholeChunkFallback counts decal-protected chunks. Reasons include requested modes and failed admission checks. No GPU readback; diagnostic storage and updates compile out of production." } };
			for (const auto* count : { "frame", "following", "footprintFallback", "wholeChunkFallback" })
				coverage["properties"][count] = { { "type", "integer" }, { "minimum", 0 } };
			coverage["properties"]["reasons"] = { { "type", "object" }, { "additionalProperties", { { "type", "integer" }, { "minimum", 0 } } } };
			terrainStatus["decals"] = { { "type", "object" }, { "properties", { { "installed", { { "type", "boolean" } } }, { "failed", { { "type", "boolean" } } },
																				  { "trackedDecals", { { "type", "integer" }, { "minimum", 0 } } },
																				  { "protectedQuads", { { "type", "integer" }, { "minimum", 0 } } },
																				  { "associations", { { "type", "integer" }, { "minimum", 0 } } } } } };
			spec["description"] = spec["description"].get<std::string>() +
			                      " terrain_tessellation inspects Terrain Tessellation on SE, AE and VR. Terrain shader preparation follows the global Shader Cache async setting (default true), queues complete bundles on the existing compiler pool and keeps native draws until frame-boundary publication. Disabling global async restores synchronous preparation and stops speculative prewarming. Async mode automatically warms bounded recorded permutations from the optional TerrainTessellationPrewarm.json export when verified disk-cache reuse is enabled, skipping mismatched runtime/compiler flags. There are no terrain-specific shader compilation settings. Diagnostic recording admission and unrelated required shader compilation are unchanged. Optional terrainTessellation applies a validated partial settings object atomically at a following render-frame boundary. PatchCulling (default true) skips offscreen terrain patches using conservative displaced bounds and the current pass projection, AutomaticCulling (default true) selects whether to cull each chunk from matching bound-camera side-plane coverage and a subdivision-cost heuristic; adaptive and range-boundary chunks require whole-chunk rejection because their actual subdivision work is unknown. Disable AutomaticCulling with PatchCulling enabled to force culling for A/B tests. AggressiveCulling (default true) selects experimental full-frustum and per-eye rejection. Disable AggressiveCulling for side-plane culling that retains either-eye visibility; disable PatchCulling for the original workload. Paraboloid shadows keep all patches. MaterialDisplacement (default false) replaces terrain pixel parallax with bounded height-map geometry using existing materials and Terrain Variation. AutomaticMaterialDisplacement (default true) reuses the cached camera, projected coverage and sixteen cached material-activity regions to estimate selective subdivision work. Previous-frame camera and shadow draw instances are priced separately, including the shadow-detail cap; unobserved passes retain a conservative stereo reserve. With hysteresis, it adjusts the material subdivision cap between 4 and MaterialFactor while retaining full displacement strength and fixed height-map samples across view changes. Terrain and following decals use the same chunk detail cap. SeparateShadowDetail can further cap shadow density; smoothing may require higher detail. This heuristic does not measure live GPU time or occlusion; disable it to retain the configured cap. MaterialFactor (4..16, default 4) caps selective material subdivision independently of smoothing; active layers, fades and projected size determine actual detail. AggressiveMaterialDisplacement (default true) additionally removes residual pixel parallax, self-shadow and pixel height blending on supported chunks for A/B testing. Both retain native collision and cap material displacement at 32 units. materialSnapshots reports cumulative per-chunk/frame preparation counts by reason; automaticCost means ready material with a reduced detail cap, not rejected displacement. Compare deltas when testing. Enabled (default false) controls live use; the feature loads at startup by default. Mode selects fixed (0) or adaptive (1) quads, FixedFactor selects 1..16 subdivisions, AdaptiveMaxFactor selects 1/2/4/8/16, and AdaptiveErrorPixels (default 0.125) sets the projected detail target for adaptive smoothing and material displacement. ReusePatchSurface (default true) selects shaders that prepare height samples and smoothing weights once per patch for terrain and following decals. Canonical edge samples, current/previous surfaces, normals and material sampling are retained. The change publishes at a frame boundary, cancels stale preparation and resets temporal history; native draws remain until matching stages are ready. Savings depend on subdivision density and GPU. SeparateShadowDetail (default true) enables a separate shadow-map subdivision cap, ShadowMaxFactor (1..16, default 4), for terrain and following decals. It caps the configured smoothing and material subdivision limits; camera colour, depth and shadow-mask passes retain normal detail. Heights and material mips remain unchanged, but coarse shadow geometry can alter silhouettes and self-shadowing. Changes publish at a render-frame boundary and invalidate temporal lighting history without recompiling shaders. Range is 0..40960 horizontal game units around the player; 0 allows all loaded full-detail terrain, leaving distant LOD unchanged. FadeFraction (default 0.15) defines the smooth outer transition, Strength scales displacement, and RiseLimit (default 3) bounds the interpolation rise allowance. Curvature (0..2, default 1.5) scales interpolation tangents before the rise limiter; 0 gives horizontal endpoint tangents. SmoothingRadius (0..512 game units, default 180) sets the broad smoothing neighbourhood and SmoothingAmount (0..1, default 0.25) blends its cached heights; either value at 0 disables broad smoothing. These controls alter terrain shape without changing native collision. SurfaceNormals (default false) derives lighting normals from terrain smoothing while retaining authored material normal maps and blending to native lighting at coverage borders; material displacement does not add geometric normal gradients; it changes shading without changing geometry. SharedBorders (default true) removes internal fades only for complete compatible four-chunk cells after cached shader preparation. Decals, material displacement and unavailable neighbours retain protected borders. The disabled path skips preparation; enabling can increase geometry work. DecalMode selects protect whole chunk (0), protect decal footprint (1), or follow terrain (2, default). Follow projects supported native decal triangles onto the same tessellated patches; mixed-source, unsupported or unobserved decals keep footprint protection, and unknown or excessive coverage keeps the whole chunk native. Footprint protection aligns outward to touched 128-unit native patches with a 64-unit fade. Developer-only decalCoverage reports last-frame following decals, footprint associations, whole-chunk fallbacks and rejection reasons. These are alternative policies, not additive effects. Settings are session changes without a restart; menu Save persists them. Settings edits and retries use the shared UI measurement, save/load, startup and scene-ownership locks and return settings_locked with the reason when unavailable. Inspection remains available while locked. Settings edits preserve the menu saved-settings baseline and refresh unsaved-change tracking; failure to preserve that baseline returns settings_unavailable without applying the patch. Changed settings and accepted retries invalidate prior tuning results; identical settings do not. Optional terrainOperation=retry, without a settings object, queues one rebuild of terrain resources and shader stages after loading and compilation finish. retryPending is acceptance, not completed recovery. Retry execution rechecks device/context identity and device health; restartRequired identifies failures that need a game restart. Availability and requested settings do not establish completed rendering or visual correctness.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("skin");
			spec["inputSchema"]["properties"]["skin"] = Skin::SettingsSchema();
			spec["inputSchema"]["properties"]["skinOperation"] = { { "type", "string" }, { "enum", { "inspect", "reload" } } };
			spec["outputSchema"]["properties"]["result"]["properties"]["skin"] = {
				{ "type", "object" }, { "properties", { { "available", { { "type", "boolean" } } },
														  { "ready", { { "type", "boolean" } } }, { "settings", Skin::SettingsSchema() },
														  { "detailLoaded", { { "type", "boolean" } } }, { "resourceError", { { "type", "string" } } },
														  { "sessionOnly", { { "const", true } } } } }
			};
			spec["description"] = spec["description"].get<std::string>() +
			                      " skin inspects Advanced Skin on SE, AE and VR. Optional skin applies validated partial session settings without shader compilation. WetParams is a four-component array. EnableSkin controls runtime lighting, detail and actor wetness; EnableSkinDetail and UseSSS control detail normals and transmission. SSSAmount scales the Advanced Skin post-process diffusion mask from 0 to 1; male/female Burley tuning still applies, while zero skips diffusion and its color adjustments. WetResponse scales rain, sweat and retained water on Advanced Skin from 0 to 1 without changing hair or clothing. Both default to 1. Sweat and retained water require Wetterness. skinOperation=reload reloads optional DDS maps; do not combine it with settings. Menu Save persists settings. Reports resource availability and optional detail loading. No editor or per-character profiles are exposed.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("vr_alpha_sort");
			spec["description"] = spec["description"].get<std::string>() +
			                      " vr_alpha_sort inspects VR 1.4.15 distance ordering: active provider (engineFixes, csx or none), local installation, metric, and local sorted queue and consume-scope counts. CSX defers when Engine Fixes reports AlphaDistanceSort installed; otherwise it attempts its guarded fallback. installed and the counters describe CSX only; active also includes a confirmed Engine Fixes provider. It changes no live settings; replacement builds are required for A/B. Distance ordering covers alpha lists, grouped depth keys, queue peeking and consumption; opaque ordering is unchanged. This remains object-level transparency ordering, not per-pixel sorting.";
			spec["outputSchema"]["properties"]["result"]["properties"]["alphaSort"] = {
				{ "type", "object" },
				{ "properties", { { "installed", { { "type", "boolean" } } }, { "candidate", { { "const", true } } },
									{ "active", { { "type", "boolean" }, { "description", "Distance ordering is installed by CSX or confirmed by Engine Fixes." } } },
									{ "provider", { { "type", "string" }, { "enum", { "engineFixes", "csx", "none" } } } },
									{ "installationError", { { "type", "string" } } }, { "metric", { { "const", "signedSquaredCameraDistance" } } },
									{ "sortedQueues", { { "type", "integer" }, { "minimum", 0 } } },
									{ "consumeScopes", { { "type", "integer" }, { "minimum", 0 } } }, { "liveToggleSupported", { { "const", false } } } } }
			};
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("wetterness");
			spec["inputSchema"]["properties"]["wetterness"] = {
				{ "type", "object" }, { "additionalProperties", false }, { "minProperties", 1 },
				{ "properties", { { "restrictPuddleSlopes", { { "type", "boolean" }, { "default", true } } },
									{ "preserveWetnessHighlights", { { "type", "boolean" }, { "default", true } } },
									{ "enableVanillaRipples", { { "type", "boolean" }, { "default", false } } },
									{ "rainFilmPercent", { { "type", "number" }, { "minimum", 0 }, { "maximum", 100 }, { "default", 70 }, { "description", "Rain-film coverage, darkening and environment sheen between puddles. Preserve Wetness enables the stronger film-only reflection response; zero removes the rain film." } } } } }
			};
			spec["outputSchema"]["properties"]["result"]["properties"]["restrictPuddleSlopes"] = { { "type", "boolean" } };
			spec["outputSchema"]["properties"]["result"]["properties"]["preserveWetnessHighlights"] = { { "type", "boolean" } };
			spec["outputSchema"]["properties"]["result"]["properties"]["enableVanillaRipples"] = { { "type", "boolean" } };
			spec["outputSchema"]["properties"]["result"]["properties"]["vanillaRipplesExternallyControlled"] = { { "type", "boolean" } };
			spec["outputSchema"]["properties"]["result"]["properties"]["rainFilmPercent"] = { { "type", "number" }, { "minimum", 0 }, { "maximum", 100 } };
			spec["description"] = spec["description"].get<std::string>() +
			                      " wetterness inspects live puddle, rain-film and native rain-ripple controls. Optional wetterness accepts partial restrictPuddleSlopes, preserveWetnessHighlights and enableVanillaRipples booleans plus rainFilmPercent [0,100]. enableVanillaRipples defaults false and controls Skyrim's textured rain rings separately from Wetterness ripple normals and surface wetness marks; changes refresh on the game thread, and disabling Wetterness restores native weather control. vanillaRipplesExternallyControlled reports Splashes of Storms ownership; writes then return external_owner without applying any settings. Changing enableVanillaRipples requires Wetterness to be loaded. Changes apply on a following rendered frame without resetting rain accumulation or recompiling shaders. restrictPuddleSlopes and preserveWetnessHighlights default to true. Puddles have full eligibility below 3 degrees of mesh slope and none at 8 degrees when slope restriction is on. Highlight preservation keeps continuous rain-film strength and view-independent roughness while compressing highlight peaks. Turning it off restores grazing-angle suppression. rainFilmPercent maps the saved ground-film scale 0..2.5 to 0..100 (default 70); corrected mode uses it for rain-film coverage, darkening and stronger indirect environment sheen. The reflection lift scales only the rain-film share before energy attenuation and peak compression; puddle interiors, shoreline-only wetness, skin, hair and direct-light glare are unchanged. The existing Wet Highlight Reduction control sets compression, not roughness, in corrected mode. API changes are session-only; normal menu Save persists them. Enabling controls or changing the percentage requires Wetterness to be loaded. available reports loading; enabled reports its runtime master toggle.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("gpu_crash_diagnostics");
			spec["description"] = spec["description"].get<std::string>() +
			                      " gpu_crash_diagnostics reads developer-only GPU completion journal status without issuing GPU work. The dedicated logging build arms it at startup. First device loss writes pending and completed GPU boundaries plus CPU dispatch/resource observations beside CSX.log. Pending commands and last CPU observations do not identify the faulting GPU instruction; query gaps are explicit. No renderer settings are changed.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("anti_lag2");
			spec["inputSchema"]["properties"]["antiLag2"] = {
				{ "type", "object" }, { "additionalProperties", false }, { "required", { "enabled" } },
				{ "properties", { { "enabled", { { "type", "boolean" }, { "default", false } } } } }
			};
			json antiLagProperties;
			for (const auto* name : { "available", "enabled", "requested", "active", "driverEnabled", "disableConfirmed", "suspended", "faulted", "sessionOnly", "latencyMeasured" })
				antiLagProperties[name] = { { "type", "boolean" } };
			for (const auto* name : { "resultCode", "disableResultCode", "fpsLimit" })
				antiLagProperties[name] = { { "type", "integer" } };
			antiLagProperties["lastOperation"] = { { "type", "string" } };
			spec["outputSchema"]["properties"]["result"]["properties"]["antiLag2"] = { { "type", "object" }, { "properties", antiLagProperties } };
			spec["description"] = spec["description"].get<std::string>() + " anti_lag2 inspects optional default-off AMD Anti-Lag 2 for supported SE/AE FSR Frame Generation sessions. Optional antiLag2.enabled changes the session preference; omit antiLag2 for read-only status. Menu Save persists the preference. Driver changes apply before the next physical input poll. Enabling is rejected on VR, unsupported hardware, missing FSR proxy, or a faulted/retired session. Active means the last pre-input driver update succeeded; it is not measured latency reduction. driverEnabled is the last acknowledged driver state; a fault with disableConfirmed=false means actual driver state is uncertain. Failures stop CPU delay calls until restart; context and device ownership survive incomplete presentation retirement. Temporary FSR generation suspension in menus retains session eligibility. No SDK FPS cap is used. Enabled mode adds driver calls and CPU waiting; latency/FPS effects are unmeasured. Supported AMD sessions retain an input hook and atomic checks while disabled, without per-frame driver work. No shader compilation is triggered.";
			const auto lightAttachSchemas = LightLimitFixDetail::LightAttach::GetControlSchemas();
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("performance_costs");
			spec["inputSchema"]["properties"]["performanceCosts"] = CSX::Diagnostics::PerformanceCosts::SettingsSchema();
			spec["outputSchema"]["properties"]["result"]["properties"]["performanceCosts"] = {
				{ "type", "object" }, { "properties", { { "settings", { { "type", "object" } } }, { "requestedSettings", { { "type", "object" } } },
														  { "referenceMask", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 127 } } },
														  { "pending", { { "type", "boolean" } } }, { "sessionOnly", { { "type", "boolean" } } },
														  { "shaderCompiling", { { "type", "boolean" } } }, { "ready", { { "type", "boolean" } } },
														  { "failedShaderTasks", { { "type", "integer" }, { "minimum", 0 } } },
														  { "transitionEpoch", { { "type", "integer" }, { "minimum", 0 } } },
														  { "nrShaderInvalidationPending", { { "type", "boolean" } } },
														  { "requiredConditions", { { "type", "object" } } } } }
			};
			spec["description"] = spec["description"].get<std::string>() +
			                      " performance_costs inspects or stages independent DevBench-only optimization references. Optional performanceCosts is a partial object: true selects the optimized path, false its previous calculation. Settings are session-only and apply together at the next render-frame boundary; active measurements and shader compilation defer application without cancelling work. Feature enablement, visual parameters and temporal histories are preserved. GPU changes invalidate memory shader caches; default optimized permutations reuse production inputs, but first reference use may compile. Wait for pending=false and shaderCompiling=false, then settle before measuring total frame time. ready reports this control/compilation barrier only; requiredConditions explains scene applicability and is not proof of observed work. failedShaderTasks reports compiler failures separately. These controls do not start measurements, change weather, save settings, or clear disk caches.";
			AddLightDiagnosticsSchema(spec);
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("light_attach");
			spec["inputSchema"]["properties"]["lightAttach"] = lightAttachSchemas.at("settings");
			spec["outputSchema"]["properties"]["result"]["properties"]["lightAttach"] = lightAttachSchemas.at("status");
			spec["description"] = spec["description"].get<std::string>() + " light_attach inspects the default-on experimental world-light update gate. Optional lightAttach.enabled and refreshFrames (1..600, default 60) change session settings; omit lightAttach for read-only status. Interval 1 keeps native updates. Unsupported hooks cannot be enabled. Shadow lights, engine-path strict lights and non-world scenes retain native updates; loading suspends tracking. Geometry and portal-content changes can leave membership stale until refresh, including first-person lighting. Visual correctness and CSX performance are unmeasured. Counters are cumulative eligible native walks, skips and ineligible bypasses while active; disabled calls are not counted. trackedLights includes references awaiting retirement. Fixed trackingStorageBytes includes retirement storage. A hook call and atomic check remain when disabled; no shader compilation is triggered.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("shadow_caster_flag");
			spec["inputSchema"]["properties"]["shadowCasterFlag"] = { { "type", "object" }, { "additionalProperties", false },
				{ "required", { "enabled" } }, { "properties", { { "enabled", { { "type", "boolean" } } } } } };
			auto& casterOutput = spec["outputSchema"]["properties"]["result"]["properties"];
			for (const auto* name : { "available", "enabled", "sessionOnly" })
				casterOutput[name] = { { "type", "boolean" } };
			casterOutput["installationError"] = { { "type", "string" } };
			casterOutput["suppressedReturns"] = { { "type", "integer" }, { "minimum", 0 },
				{ "description", "Cumulative non-null native pass-list returns suppressed while enabled; not unique objects, passes or GPU draws." } };
			spec["description"] = spec["description"].get<std::string>() + " shadow_caster_flag inspects the default-on cast-shadow flag correction for lighting geometry in plain, clamped and PB shadow-map modes on SE/AE/VR. Optional shadowCasterFlag.enabled toggles an installed correction for session-only comparisons; omit it for status. Native pass bookkeeping always runs; receiving-shadow masks and other modes are unchanged. Reports available, enabled, installationError, suppressedReturns and sessionOnly. Unavailable hooks reject changes. Disabling retains hook, mode-check and activation-check overhead. Counters count suppressed non-null returns, not objects or GPU draws. No settings are persisted and no shader compilation is triggered.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("empty_overlay_cull");
			spec["inputSchema"]["properties"]["emptyOverlayCull"] = { { "type", "object" }, { "additionalProperties", false },
				{ "required", { "enabled" } }, { "properties", { { "enabled", { { "type", "boolean" } } } } } };
			auto& overlayOutput = spec["outputSchema"]["properties"]["result"]["properties"];
			overlayOutput["verifiedTexture"] = { { "type", "string" } };
			overlayOutput["culledPassBuilds"] = { { "type", "integer" }, { "minimum", 0 } };
			spec["description"] = spec["description"].get<std::string>() + " empty_overlay_cull inspects the transparent default-overlay optimization. Optional emptyOverlayCull.enabled toggles an installed hook for session-only comparisons. Reports available, enabled, verifiedTexture, installationError, culledPassBuilds and sessionOnly. Texture verification occurs at DataLoaded; all mips must have zero alpha. Nonstandard materials, depth-writing geometry and other blend modes retain native rendering. Missing, oversized, nontransparent or unsupported textures leave the hook unavailable. Disabling retains hook overhead. No settings are persisted.";
			spec["inputSchema"]["properties"]["action"]["enum"].push_back("light_list_search");
			spec["inputSchema"]["properties"]["lightListSearch"] = { { "type", "object" }, { "additionalProperties", false },
				{ "required", { "enabled" } }, { "properties", { { "enabled", { { "type", "boolean" } } } } } };
			auto& lightSearchOutput = spec["outputSchema"]["properties"]["result"]["properties"];
			lightSearchOutput["available"] = { { "type", "boolean" } };
			lightSearchOutput["avx2Supported"] = { { "type", "boolean" } };
			lightSearchOutput["installationError"] = { { "type", "string" } };
			lightSearchOutput["minimumLightCount"] = { { "type", "integer" }, { "minimum", 1 } };
			lightSearchOutput["sessionOnly"] = { { "type", "boolean" } };
			spec["description"] = spec["description"].get<std::string>() + " light_list_search inspects the guarded AVX2 duplicate-light search. Optional lightListSearch.enabled toggles an installed hook for session-only A/B comparisons; omit it for read-only status. Unavailable hooks cannot be enabled. Reports available, enabled, avx2Supported, installationError and minimumLightCount. Short lists, fenced lists and misses retain native engine handling; misses incur an additional scan. Disabling retains the detour trampoline overhead. The toggle exists only in DevBench builds and does not persist settings.";
			spec["description"] = spec["description"].get<std::string>() + " issues reports expected mod conflicts as CONFLICT with a rejectionReason; loadFailureCount excludes these warnings. features keeps genuine load errors in failureMessage and includes conflict reasons in summaryItems. Boot changes retain the existing preflight, persistence and restart requirements.";
			auto& issueOutput = spec["outputSchema"]["properties"]["result"]["properties"];
			issueOutput["loadFailureCount"] = { { "type", "integer" }, { "minimum", 0 }, { "description", "Number of detected failure issues, excluding expected mod conflicts." } };
			issueOutput["featureIssues"] = { { "type", "array" }, { "items", { { "type", "object" }, { "properties", { { "issueType", { { "type", "string" }, { "enum", { "OBSOLETE", "VERSION_MISMATCH", "OVERRIDE_FAILED", "UNKNOWN", "CONFLICT" } } } },
																														 { "rejectionReason", { { "type", "string" }, { "description", "Reason for a failure or expected mod-conflict disable." } } } } } } } };
			auto& properties = spec["inputSchema"]["properties"];
			properties["action"]["enum"].push_back("snow_cover");
			const auto schemas = SnowCover::GetControlSchemas();
			properties["snowCover"] = schemas.at("settings");
			properties["snowWorld"] = schemas.at("world");
			properties["snowScope"] = { { "type", "string" }, { "enum", { "region", "global" } }, { "default", "region" }, { "description", "Scope for snowWorld edits. Global excludes EnableSnowCover and MapTexture/MapMin/MapMax/MapZscale." } };
			properties["snowOperation"] = { { "type", "string" }, { "enum", { "inspect", "reload", "save", "world_defaults", "use_global", "global_defaults" } } };
			spec["description"] = spec["description"].get<std::string>() + " snow_cover inspects or changes optional seasonal snow, quality controls and world config. Omit settings for read-only inspection. Enable snow and wait for Worldspace to match the current world before editing snowWorld. Mutations are blocked during save/load or active measurements. Saving persists all stored regions without requiring the current world to match. Commands must be separate from edits. snowScope selects region (default) or global for snowWorld edits. Personal Global and Regions overrides are also included in snowCover settings. save persists all personal snow settings and pending valid menu edits through SettingsUser.json, never overwriting installed region files; invalid drafts reject the save. reload rereads installed region defaults while retaining personal edits. world_defaults removes all current-region overrides; use_global removes only its shared appearance overrides, retaining map and enable overrides; global_defaults removes global edits. Global appearance edits apply after installed world defaults and before personal regional overrides. Unedited worlds retain their existing appearance. Off/on preserves weather accumulation in the same world and excludes time spent disabled; actual save loads and world changes reset accumulation. Snow quality controls default off; bounds culling defaults on. snowWorld.ObjectFadeAmount defaults to zero and applies equally to full-detail objects and their distant models; saved region values are retained and terrain/world-map surfaces are exempt. With automatic seasonal coverage, Survival cold overrides require a CPU-readable R8/BC4 map and an in-map sample, or the constant fallback map.";
			spec["description"] = spec["description"].get<std::string>() + " snowWorld.UseLandscapeSnowColor defaults true; explicit saved values are retained. It follows canonical main/alternate snow landscape records, their effective texture-set paths, seasonal swaps and PBR classification. It matches source colour across coatings and PBR terrain without a spatial lookup. False uses configured colors without terrain correction. Missing or ambiguous canonical records use standard snow01/snow02 texture paths. Source changes refresh automatically. Color follows native legacy/PBR diffuse controls while keeping configured normals, material maps and tints. Missing or unsupported color textures fall back independently to configured snow colors. LandscapeSnowColorMask reports uploaded source bits 0/1 for main/alternate and PBR-source bits 2/3; LandscapeSnowColorPaths lists the loaded Data-relative source paths in that order, empty for configured fallback. Apply changes before snowOperation=save to persist the chosen scope. Footprint shading is unchanged.";
			spec["description"] = spec["description"].get<std::string>() + " When MeltWetnessEnabled and Wetterness are enabled, lost local Snow Cover feeds surface and puddle wetness using Wetterness material/weather drying times. Coverage is the thickness proxy: light early-cleared patches dry first. MeltWetnessEnabled defaults off and can be changed through snowCover. Fire melting remains controlled independently. MeltWetness reports bounded world-history activity and light/heavy drying hours in stone, grass, dirt, puddle order. Game time advances drying during waiting, sleeping and travel; up to 32 visited world histories survive travel loading screens. Time skips use current weather and retain drying already completed. Newly observed fire footprints start at arrival. Save loads, time rewinds and config changes clear history. Melt applies to stationary world surfaces and grass; moving geometry has no reconstructed history. Camera distance and shelter masks remain local. No synthetic rain or raindrops are generated.";
			spec["description"] = spec["description"].get<std::string>() + " snowWorld.SnowfallOnly defaults false. True removes automatic altitude/map/seasonal and rooftop background snow, retaining actual snowfall accumulation, existing melting speeds, fire melting and optional melt wetness. Seasonal foliage tint and weather selection remain independent; summer snowfall can still accumulate. Installed terrain snow is unchanged. This mode uses weather accumulation for Survival without requiring a map sample. Changing modes retains weather accumulation and clears melt history so a settings change does not create meltwater. Supports global and regional overrides and ordinary save/reload.";
			auto& snowResult = spec["outputSchema"]["properties"]["result"]["properties"]["snowCover"];
			snowResult = { { "type", "object" }, { "description", "Snow settings, world config, activity and fire/Survival/melt-wetness diagnostics." } };
			snowResult["properties"]["LandscapeSnowColorMask"] = { { "type", "integer" }, { "minimum", 0 }, { "maximum", 15 },
				{ "description", "Uploaded landscape color sources: bits 0/1 main/alternate loaded, bits 2/3 main/alternate PBR. Zero uses configured colors." } };
			snowResult["properties"]["LandscapeSnowColorPaths"] = { { "type", "array" }, { "minItems", 2 }, { "maxItems", 2 },
				{ "items", { { "type", "string" } } }, { "description", "Loaded main/alternate Data-relative source paths, empty for configured fallback." } };
			const json dryingHours = { { "type", "array" }, { "minItems", 4 }, { "maxItems", 4 },
				{ "items", { { "type", "number" }, { "minimum", 0 }, { "maximum", 24 } } } };
			snowResult["properties"]["MeltWetness"] = { { "type", "object" }, { "additionalProperties", false },
				{ "properties", { { "Active", { { "type", "boolean" } } },
									{ "HistorySamples", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 32 } } },
									{ "MaximumHistoryHours", { { "type", "number" }, { "const", 24 } } },
									{ "LightDryingHours", dryingHours }, { "HeavyDryingHours", dryingHours } } } };
			properties["action"]["enum"].push_back("seasonal_weather");
			properties["action"]["enum"].push_back("detail_maps");
			const auto detailSchemas = DetailMaps::GetControlSchemas();
			properties["detailMaps"] = detailSchemas.at("settings");
			properties["detailMapsOperation"] = { { "type", "string" }, { "enum", { "inspect", "reload" } } };
			spec["outputSchema"]["properties"]["result"]["properties"]["detailMaps"] = detailSchemas.at("status");
			spec["description"] = spec["description"].get<std::string>() + " detail_maps inspects surface detail on SE, AE and VR. Optional detailMaps applies validated session settings; omit it for read-only status. FadeEnd must be at least FadeStart+1. detailMapsOperation=reload queues a render-thread reload of bundled and additional DDS sets and JSON rules while enabled; do not combine reload with settings edits. reloadPending reports whether the request is queued. Disabled detail maps release their textures and load them on enable. Missing content, unavailable shaders or resource failures preserve the existing surface shader. Reports loaded/ready, settings, set/rule counts, draws, ruleMatchesLastFrame (rule evaluations on cache misses), pending shader draws, content errors and resourceError. Menu Save persists settings; this action does not persist them.";
			properties["seasonalWeather"] = SeasonalWeatherConfig::Schema();
			properties["seasonalWeather"]["description"] = "Seasonal Weathers settings for monthly regional weather chances.";
			properties["seasonalRegion"] = SeasonalWeatherConfig::FormKeySchema();
			properties["seasonalRegion"]["description"] = "Optional portable region key (0xLOCAL~Plugin.esp); defaults to the sky's region.";
			spec["outputSchema"]["properties"]["result"]["properties"]["seasonalWeather"] = { { "type", "object" },
				{ "properties", { { "frameworkDetected", { { "type", "boolean" }, { "description", "Seasonal Weathers Framework is loaded; regions with weather globals are always left unchanged." } } } } },
				{ "description", "Seasonal Weathers availability, fault, frameworkDetected, settings, region, fractional month, bypassReason, candidate base weights and projected integer chancePercent, adjustedSelections and persistence." } };
			spec["description"] = spec["description"].get<std::string>() + " seasonal_weather inspects or changes Seasonal Weathers, the default-off monthly regional weather controller. Omit seasonalWeather for read-only inspection; optional seasonalRegion selects a portable region key. MonthlyWeights is twelve rows (Morning Star through Evening Star), each in clear/cloudy/rain/snow order, bounded 0..20, smoothly interpolated on the same game calendar as Snow Cover. Weights are relative; projected integer percentages sum to 100. Original entries and global pointers are restored after each native region selection; no weather is forced and no ESP or save records are edited. Quest overrides, editor locks, excluded worlds/regions, ambiguous/invalid lists, invalid clocks/global values and zero-total plans keep native behavior. Global-controlled lists are skipped by default. When Seasonal Weathers Framework.esp is loaded (full or light), frameworkDetected is true and such lists always retain native candidates and chances, regardless of SkipGlobalControlledRegions; bypassReason/eligibilityReason is seasonal_weathers_framework. Regions without globals can still use CSX monthly weights and snow assignments. Snow Cover, melting and wetness are independent. Without the framework, opt out only after resolving ownership with other seasonal controllers. SnowAssignments uses portable Region/Weather keys and Weight 0.01..100; only snow-flagged records absent from that region are added. Existing zero entries stay excluded. WeatherCategories overrides classification (0 clear, 1 cloudy, 2 rain, 3 snow, 4 unchanged). Missing snow assignments bypass the affected region. Keys are canonicalized across hex padding and case; duplicate identities are rejected. Unchanged missing references do not block disabling or editing unrelated settings. Changes take effect at the next natural weather roll; Menu Save persists them. Climate-only and custom scripted selection retain native behavior. Runtime compatibility and visuals require in-game testing.";
			const std::string mutationHelp = "Mutations follow the menu's save/load, measurement and scene-control locks. Changed settings or reloaded resources invalidate previous performance comparisons. Read-only inspection remains available.";
			properties["action"]["enum"].push_back("skylighting_receiver_culling");
			properties["receiverCulling"] = { { "type", "boolean" }, { "description", "Optional session toggle for skylighting_receiver_culling; omit for read-only status." } };
			for (const char* field : { "enabled", "projectionCompatible", "settingsPersisted" })
				spec["outputSchema"]["properties"]["result"]["properties"][field] = { { "type", "boolean" } };
			spec["description"] = spec["description"].get<std::string>() + " skylighting_receiver_culling inspects or toggles conservative static-occluder rejection for incremental Skylighting. receiverCulling stages a session setting; Menu Save persists it. Broad footprints, animated meshes, movement and recovery retain coverage. projectionCompatible=false means a capture-to-probe mapping check disabled rejection for the session. No profiling is enabled by this action.";
			for (const char* field : { "skin", "skinOperation", "detailMaps", "detailMapsOperation", "furShells", "overrideAction", "snowCover", "snowWorld", "snowOperation", "seasonalWeather" })
				properties[field]["description"] = properties[field].value("description", std::string{}) + " " + mutationHelp;
			spec["description"] = spec["description"].get<std::string>() + " Feature controls: " + mutationHelp;
			return spec.dump();
		}();
		host->RegisterTool("communityshaders.feature_api", snowDescriptor.c_str(), &Handler, nullptr);
		g_registered.store(true, std::memory_order_release);
		logger::info("FeatureDevBenchBridge: registered communityshaders.feature_api with devbench build {}", host->GetBuildNumber());
	}
	bool IsRegistered() { return g_registered.load(std::memory_order_acquire); }
}

#else
namespace CSX::Api::FeatureDevBenchBridge
{
	void Install() {}
	bool IsRegistered() { return false; }
}
#endif
