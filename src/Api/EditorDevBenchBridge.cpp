#include "Api/EditorDevBenchBridge.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"

#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Api/EditorService.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"
#	include "CSEditor/EditorWindow.h"

#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>

#	include <atomic>
#	include <exception>
#	include <functional>
#	include <mutex>
#	include <optional>
#	include <stdexcept>
#	include <string>

namespace
{
	using json = nlohmann::json;
	using CSX::EditorAPI::MutationAction;
	using CSX::EditorAPI::MutationReceipt001;
	using CSX::EditorAPI::MutationRequest001;
	using CSX::EditorAPI::Preflight001;
	using CSX::EditorAPI::Snapshot001;
	using CSX::EditorAPI::Status;
	std::atomic_bool g_registered{ false };

	CSX::Api::ServiceFoundation& Foundation()
	{
		static CSX::Api::ServiceFoundation foundation({
			CSX::EditorAPI::ServiceName,
			CSX::EditorAPI::ServiceMajor,
			CSX::EditorAPI::ServiceMinor,
			CSX::EditorAPI::SchemaRevision,
		});
		static std::once_flag initialized;
		std::call_once(initialized, [&] {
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
		case Status::kBlocked:
			return "blocked";
		default:
			return "internal_error";
		}
	}

	const char* PreviewName(CSX::EditorAPI::PreviewMode a_mode)
	{
		switch (a_mode) {
		case CSX::EditorAPI::PreviewMode::kFreeCamera:
			return "free_camera";
		case CSX::EditorAPI::PreviewMode::kFreeCameraLocked:
			return "free_camera_locked";
		case CSX::EditorAPI::PreviewMode::kPlayMode:
			return "play_mode";
		default:
			return "none";
		}
	}

	std::optional<MutationAction> ParseAction(std::string_view a_action)
	{
		if (a_action == "open")
			return MutationAction::kOpen;
		if (a_action == "close")
			return MutationAction::kClose;
		if (a_action == "toggle")
			return MutationAction::kToggle;
		if (a_action == "reset_layout")
			return MutationAction::kResetLayout;
		if (a_action == "exit_preview")
			return MutationAction::kExitPreview;
		if (a_action == "open_light_editor")
			return MutationAction::kOpenLightEditor;
		if (a_action == "begin_light_pick")
			return MutationAction::kBeginLightPick;
		if (a_action == "cancel_light_pick")
			return MutationAction::kCancelLightPick;
		if (a_action == "enable_always_discard")
			return MutationAction::kEnableAlwaysDiscard;
		if (a_action == "disable_always_discard")
			return MutationAction::kDisableAlwaysDiscard;
		if (a_action == "save_light_prompt")
			return MutationAction::kSaveLightPrompt;
		if (a_action == "discard_light_prompt")
			return MutationAction::kDiscardLightPrompt;
		if (a_action == "cancel_light_prompt")
			return MutationAction::kCancelLightPrompt;
		if (a_action == "duplicate_focused_view")
			return MutationAction::kDuplicateFocusedView;
		if (a_action == "close_focused_view")
			return MutationAction::kCloseFocusedView;
		return std::nullopt;
	}

	json RunOnMainThread(std::function<json()> a_run)
	{
		return CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), std::move(a_run));
	}

	json SnapshotJson(const Snapshot001& a_value)
	{
		auto value = json{
			{ "available", a_value.available != 0 },
			{ "dataAvailable", a_value.dataAvailable != 0 },
			{ "canOpen", a_value.canOpen != 0 },
			{ "resourcesInitialized", a_value.resourcesInitialized != 0 },
			{ "editorOpen", a_value.editorOpen != 0 },
			{ "menuSessionOpen", a_value.menuSessionOpen != 0 },
			{ "mainMenuOpen", a_value.mainMenuOpen != 0 },
			{ "loadingMenuOpen", a_value.loadingMenuOpen != 0 },
			{ "persistentMutationBlocked", a_value.persistentMutationBlocked != 0 },
			{ "saveLoadSafeModeActive", a_value.saveLoadSafeModeActive != 0 },
			{ "weatherLocked", a_value.weatherLocked != 0 },
			{ "timePaused", a_value.timePaused != 0 },
			{ "undoAvailable", a_value.undoAvailable != 0 },
			{ "previewMode", PreviewName(a_value.previewMode) },
			{ "stateRevision", a_value.stateRevision },
			{ "capabilities", a_value.capabilities },
			{ "unavailableReason", a_value.unavailableReason ? a_value.unavailableReason : "" },
			{ "buildId", a_value.buildId ? a_value.buildId : "" },
		};
		auto* editor = EditorWindow::GetSingleton();
		value["lightEditor"] = {
			{ "selected", editor && editor->IsLightEditorSelected() },
			{ "enabled", editor && editor->IsLightEditorEnabled() },
			{ "viewportVisible", editor && editor->IsEditorViewportVisible() },
			{ "pickerActive", editor && editor->IsLightPickerActive() },
			{ "deferredWorkPending", editor && editor->HasLightEditorDeferredWork() },
			{ "discardPromptPending", editor && editor->lightEditor.HasDiscardPrompt() },
			{ "unwrittenChanges", editor && editor->lightEditor.HasUnwrittenChanges() },
			{ "alwaysDiscard", editor && editor->settings.skipToolDiscardPrompt },
		};
		const auto views = editor ? editor->GetRecordViewStatus() : EditorWindow::RecordViewStatus{};
		value["recordViews"] = {
			{ "revision", views.revision },
			{ "openViews", views.openViews },
			{ "focusedFormId", views.focusedFormId },
			{ "focusedViewId", views.focusedViewId },
			{ "canDuplicate", views.canDuplicate },
			{ "canClose", views.canClose },
			{ "maxViewsPerRecord", 16 },
		};
		return value;
	}

	MutationRequest001 ParseMutation(const json& a_args, std::string& a_token)
	{
		if (!a_args.contains("mutation") || !a_args["mutation"].is_object())
			throw std::runtime_error("mutation object is required");
		const auto& mutation = a_args["mutation"];
		const auto action = ParseAction(mutation.value("action", std::string{}));
		if (!action)
			throw std::runtime_error("mutation.action is unknown");
		if (!mutation.contains("expectedStateRevision") || !mutation["expectedStateRevision"].is_number_unsigned())
			throw std::runtime_error("mutation.expectedStateRevision is required and must be unsigned");
		a_token = mutation.value("preflightToken", std::string{});
		return { .structSize = sizeof(MutationRequest001), .action = *action, .expectedStateRevision = mutation["expectedStateRevision"].get<std::uint64_t>(), .flags = mutation.value("allowDisruptive", false) ? CSX::EditorAPI::kMutationAllowDisruptive : CSX::EditorAPI::kMutationNone, .preflightToken = a_token.empty() ? nullptr : a_token.c_str() };
	}

	json BuildResult(const json& a_args)
	{
		const auto action = a_args.value("action", std::string{});
		if (action != "registry" && action != "snapshot" && action != "preflight" && action != "execute")
			return Foundation().MakeError(a_args, "unknown_action", "action is not supported", "validation", false, "action");
		if (action == "registry") {
			auto response = Foundation().MakeEnvelope(a_args, true);
			response["result"] = {
				{ "service", CSX::EditorAPI::ServiceName },
				{ "major", CSX::EditorAPI::ServiceMajor },
				{ "minor", CSX::EditorAPI::ServiceMinor },
				{ "schemaRevision", CSX::EditorAPI::SchemaRevision },
				{ "capabilities", CSX::EditorAPI::ServiceCapabilities },
				{ "mainThreadAffine", true },
				{ "registryMainThreadAffine", false },
				{ "preflightTokenLifetimeMs", 30000 },
				{ "actions", json::array({ "registry", "snapshot", "preflight", "execute" }) },
				{ "mutations", json::array({ "open", "close", "toggle", "reset_layout", "exit_preview",
								   "open_light_editor", "begin_light_pick", "cancel_light_pick",
								   "enable_always_discard", "disable_always_discard", "save_light_prompt", "discard_light_prompt", "cancel_light_prompt", "duplicate_focused_view", "close_focused_view" }) },
				{ "legacyInterfacesPreserved", true },
			};
			return response;
		}
		if (action == "preflight" || action == "execute") {
			try {
				std::string token;
				(void)ParseMutation(a_args, token);
			} catch (const std::exception& e) {
				return Foundation().MakeError(a_args, "invalid_mutation", e.what(), "validation", false, "mutation");
			}
		}

		auto result = RunOnMainThread([action, a_args] {
			const auto* api = CSX::Api::GetEditorService001();
			if (!api)
				return json{ { "error", "editor API unavailable" } };
			if (action == "snapshot") {
				Snapshot001 value;
				const auto status = api->GetSnapshot(api->context, &value);
				return json{ { "status", StatusName(status) }, { "snapshot", SnapshotJson(value) } };
			}
			std::string token;
			auto mutation = ParseMutation(a_args, token);
			if (action == "preflight") {
				Preflight001 value;
				const auto status = api->Preflight(api->context, &mutation, &value);
				return json{ { "status", StatusName(status) }, { "allowed", value.allowed != 0 },
					{ "disruptive", value.disruptive != 0 }, { "stateRevision", value.stateRevision },
					{ "requiredFlags", value.requiredFlags }, { "preflightToken", value.token ? value.token : "" },
					{ "reasonCode", value.reasonCode ? value.reasonCode : "" }, { "message", value.message ? value.message : "" } };
			}
			MutationReceipt001 receipt;
			const auto status = api->Execute(api->context, &mutation, &receipt);
			Snapshot001 current;
			(void)api->GetSnapshot(api->context, &current);
			return json{ { "status", StatusName(status) }, { "applied", receipt.applied != 0 }, { "changed", receipt.changed != 0 },
				{ "previousStateRevision", receipt.previousStateRevision }, { "stateRevision", receipt.stateRevision },
				{ "message", receipt.message ? receipt.message : "" }, { "current", SnapshotJson(current) } };
		});
		if (result.contains("error"))
			return Foundation().MakeError(a_args, "main_thread_dispatch_failed", result.value("detail", result.value("error", std::string("editor API dispatch failed"))), "dispatch", true);
		auto response = Foundation().MakeEnvelope(a_args, true);
		response["result"] = std::move(result);
		return response;
	}

	void ToolHandler(void*, const char* a_argsJson, void* a_sink, DevBenchAPI::WriteFn a_write) noexcept
	{
		json output;
		try {
			json args = a_argsJson && *a_argsJson ? json::parse(a_argsJson) : json::object();
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args))
				output = Foundation().MakeError(args, mismatch->value("code", std::string("producer_mismatch")), mismatch->value("error", std::string("loaded CSX build does not match the request")), "validation", false, "expectedBuildId");
			else
				output = Foundation().Dispatch(args, &BuildResult);
		} catch (const std::exception& e) {
			output = Foundation().MakeError(json::object(), "invalid_request", e.what());
		} catch (...) {
			output = Foundation().MakeError(json::object(), "internal_error", "unknown editor API error", "dispatch", true);
		}
		try {
			const auto serialized = CSX::Api::DumpForDevBench(output);
			a_write(a_sink, serialized.c_str());
		} catch (...) {
			a_write(a_sink, R"({"ok":false,"error":{"code":"serialization_failed"}})");
		}
	}
}

namespace CSX::Api::EditorDevBenchBridge
{
	void Install()
	{
		if (g_registered.load(std::memory_order_acquire))
			return;
		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench) {
			logger::info("EditorDevBenchBridge: devbench host not present; editor API tool not registered");
			return;
		}
		const char* descriptor = R"({
			"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. Versioned CSX Editor state, bounded record views with focus-safe duplication and closure, window lifecycle, and Light Editor picker, three-pane editor and unwritten-change decision API. Mutations require preflight then execute with identical arguments and the returned token.",
			"inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"properties":{
				"contractMajor":{"type":"integer","const":1},"clientId":{"type":"string","minLength":1,"maxLength":128},
				"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},
				"action":{"type":"string","enum":["registry","snapshot","preflight","execute"]},
				"mutation":{"type":"object","required":["action","expectedStateRevision"],"properties":{
					"action":{"type":"string","enum":["open","close","toggle","reset_layout","exit_preview","open_light_editor","begin_light_pick","cancel_light_pick","enable_always_discard","disable_always_discard","save_light_prompt","discard_light_prompt","cancel_light_prompt","duplicate_focused_view","close_focused_view"],"description":"open_light_editor selects and enables Light Editor; begin_light_pick starts pointer capture after a fresh snapshot reports lightEditor.viewportVisible=true; cancel_light_pick stops only the active picker. enable_always_discard and disable_always_discard persist the editor preference. Close or begin-pick can return a pending decision; resolve it with save_light_prompt, discard_light_prompt or cancel_light_prompt. Failed saves retain edits. open_light_editor exposes the clipped pinned list and adjustable three-pane layout; reset_layout restores its dividers. duplicate_focused_view opens an independent view of shared settings (maximum 16 per record); close_focused_view closes only that view. Inspect recordViews in snapshot first. Both actions reject changed focus, active text input, popups, preview and save/load guards."},
					"expectedStateRevision":{"type":"integer","minimum":0},"allowDisruptive":{"type":"boolean","description":"Required for open_light_editor, begin_light_pick, enable_always_discard, save_light_prompt, discard_light_prompt and preview-disrupting lifecycle actions."},"preflightToken":{"type":"string"}
				}}
			}},
			"outputSchema":{"type":"object","description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged."}
		})";
		devBench->RegisterTool("communityshaders.editor_api", descriptor, &ToolHandler, nullptr);
		g_registered.store(true, std::memory_order_release);
		logger::info("EditorDevBenchBridge: registered communityshaders.editor_api with devbench build {}", devBench->GetBuildNumber());
	}

	bool IsRegistered() { return g_registered.load(std::memory_order_acquire); }
}

#else

namespace CSX::Api::EditorDevBenchBridge
{
	void Install() {}
	bool IsRegistered() { return false; }
}

#endif
