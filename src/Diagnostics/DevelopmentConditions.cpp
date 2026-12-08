#include "DevelopmentConditions.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "DevelopmentConditionsPolicy.h"
#	include "Api/DevBenchJson.h"
#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"
#	include "CSEditor/EditorWindow.h"
#	include "Globals.h"
#	include "State.h"
#	include "Utils/VanityCamera.h"

#	include <DevBenchAPI.h>
#	include <array>
#	include <cmath>
#	include <mutex>
#	include <string_view>

namespace CSX::Diagnostics::DevelopmentConditions
{
	namespace
	{
		using json = nlohmann::json;
		LoadGeneration loadGeneration;
		// Only dispatched main-thread tasks access toggle receipts.
		Session session;
		std::mutex cameraMutex;
		Util::VanityCameraSuppressionLease cameraLease;
		std::mutex installMutex;
		bool registered = false;
		bool listening = false;

		CSX::Api::ServiceFoundation& Foundation()
		{
			static CSX::Api::ServiceFoundation foundation({ "communityshaders.development_conditions", 1, 0, 1 });
			static std::once_flag metadata;
			std::call_once(metadata, [&] { foundation.SetServerMetadataProvider([] { return BuildProvenance::GetProducer(); }); });
			return foundation;
		}

		const char* ToggleStatus(Toggle toggle)
		{
			switch (toggle) {
			case Toggle::Unrequested:
				return "not_requested";
			case Toggle::Attempted:
				return "dispatch_uncertain";
			case Toggle::Dispatched:
				return "dispatched";
			}
			return "dispatch_uncertain";
		}

		const char* CameraStatus()
		{
			using Status = Util::VanityCameraSuppressionLease::Status;
			switch (cameraLease.GetStatus()) {
			case Status::Idle:
				return "idle";
			case Status::Pending:
				return "pending";
			case Status::Active:
				return "active";
			case Status::Unavailable:
				return "unavailable";
			}
			return "unavailable";
		}

		bool LoadedGame()
		{
			auto* ui = RE::UI::GetSingleton();
			auto* player = RE::PlayerCharacter::GetSingleton();
			return ui && player && player->GetParentCell() && globals::state &&
			       !globals::state->IsMainOrLoadingMenuOpen(ui) && !globals::state->IsWorldLoadTransitionActive();
		}

		json FiniteValue(float value) { return std::isfinite(value) ? json(value) : json(nullptr); }

		json Snapshot()
		{
			std::unique_lock lock(cameraMutex);
			session.Observe(loadGeneration.Current());
			json result = {
				{ "generation", session.generation }, { "generationExhausted", session.generation == 0 },
				{ "aiToggle", ToggleStatus(session.ai) }, { "playerCollisionToggle", ToggleStatus(session.collision) },
				{ "aiEnabled", nullptr }, { "playerCollisionEnabled", nullptr },
				{ "cameraRequested", cameraLease.IsRequested() }, { "cameraStatus", CameraStatus() },
				{ "loadedGame", false }, { "commandMenuOpen", false },
				{ "gameHour", nullptr }, { "timeScale", nullptr }, { "speedMult", nullptr }, { "weatherFormId", nullptr }
			};
			lock.unlock();
			result["loadedGame"] = loadGeneration.Matches(session.generation) && LoadedGame();
			if (!result.at("loadedGame").get<bool>())
				return result;
			result["commandMenuOpen"] = !RE::UI::GetSingleton()->menuStack.empty();
			const auto* calendar = globals::game::calendar;
			if (calendar) {
				if (calendar->gameHour)
					result["gameHour"] = FiniteValue(calendar->gameHour->value);
				if (calendar->timeScale)
					result["timeScale"] = FiniteValue(calendar->timeScale->value);
			}
			if (auto* values = RE::PlayerCharacter::GetSingleton()->AsActorValueOwner())
				result["speedMult"] = FiniteValue(values->GetActorValue(RE::ActorValue::kSpeedMult));
			if (const auto* sky = globals::game::sky; sky && sky->currentWeather)
				result["weatherFormId"] = sky->currentWeather->GetFormID();
			return result;
		}

		struct Command
		{
			const char* text;
			bool attempted = false;
			bool dispatched = false;
		};
		using Commands = std::array<Command, 5>;

		void RequireGeneration(std::uint64_t expected)
		{
			if (!loadGeneration.Matches(expected))
				throw std::runtime_error("game generation changed during setup; remaining operations were stopped");
		}

		void Issue(Command& command, std::uint64_t generation)
		{
			RequireGeneration(generation);
			if (!LoadedGame() || RE::UI::GetSingleton()->menuStack.empty())
				throw std::runtime_error("loaded game or command menu became unavailable during setup");
			command.attempted = true;
			RE::Console::ExecuteCommand(command.text);
			command.dispatched = true;
			RequireGeneration(generation);
		}

		void Apply(const Request& request, Commands& commands, const char*& selectionRestore)
		{
			auto* ui = RE::UI::GetSingleton();
			auto* player = RE::PlayerCharacter::GetSingleton();
			const auto* calendar = globals::game::calendar;
			if (!LoadedGame() || ui->menuStack.empty() || !calendar || !calendar->gameHour || !calendar->timeScale ||
				!player->AsActorValueOwner() || !globals::game::sky || !RE::TESForm::LookupByID<RE::TESWeather>(0x81A))
				throw std::runtime_error("setup requires a loaded game, an open menu, calendar, player values and weather 81A");
			const bool toggleAI = request.toggleAI && session.ai == Toggle::Unrequested;
			const bool toggleCollision = request.togglePlayerCollision && session.collision == Toggle::Unrequested;
			auto console = ui->GetMenu<RE::Console>();
			if ((toggleAI || toggleCollision) && (!console || !ui->IsMenuOpen(RE::Console::MENU_NAME)))
				throw std::runtime_error("explicit AI/collision toggles require the Console menu open for selection ownership");
			const auto selected = toggleAI || toggleCollision ? RE::Console::GetSelectedRef() : RE::NiPointer<RE::TESObjectREFR>{};
			const SKSE::stl::scope_exit restoreSelection([&] {
				if (!toggleAI && !toggleCollision)
					return;
				selectionRestore = "skipped_reset";
				try {
					if (loadGeneration.Matches(request.generation) && LoadedGame() && ui->GetMenu<RE::Console>().get() == console.get()) {
						console->SetSelectedRef(selected);
						selectionRestore = "restored";
					}
				} catch (...) {
					selectionRestore = "failed";
				}
			});
			Issue(commands[0], request.generation);
			if (toggleAI) {
				RequireGeneration(request.generation);
				console->SetSelectedRef(static_cast<RE::TESObjectREFR*>(nullptr));
				RequireGeneration(request.generation);
				if (!Session::Claim(session.ai))
					throw std::runtime_error("AI toggle was already claimed");
				Issue(commands[1], request.generation);
				session.ai = Toggle::Dispatched;
			}
			if (toggleCollision) {
				RequireGeneration(request.generation);
				console->SetSelectedRef(player);
				RequireGeneration(request.generation);
				if (!Session::Claim(session.collision))
					throw std::runtime_error("collision toggle was already claimed");
				Issue(commands[2], request.generation);
				session.collision = Toggle::Dispatched;
			}
			RequireGeneration(request.generation);
			EditorWindow::GetSingleton()->PauseTime();
			Issue(commands[3], request.generation);
			Issue(commands[4], request.generation);
			if (request.suppressIdleCamera) {
				std::scoped_lock lock(cameraMutex);
				RequireGeneration(request.generation);
				cameraLease.Request();
			}
		}

		json Run(const json& args, const Request& request)
		{
			session.Observe(loadGeneration.Current());
			if (request.action != Action::Status && !loadGeneration.Matches(request.generation))
				return Foundation().MakeError(args, "stale_generation", "Fetch status with a new commandId before applying to this loaded game.");
			Commands commands{ Command{ "player.setav speedmult 500" }, Command{ "tai" }, Command{ "tcl" }, Command{ "set gamehour to 12" }, Command{ "fw 81a" } };
			auto response = Foundation().MakeEnvelope(args, true);
			const char* selectionRestore = "not_needed";
			try {
				if (request.action == Action::Apply)
					Apply(request, commands, selectionRestore);
				else if (request.action == Action::Release) {
					std::scoped_lock lock(cameraMutex);
					RequireGeneration(request.generation);
					cameraLease.Release();
				}
				if (selectionRestore == std::string_view("failed"))
					throw std::runtime_error("console selection restoration failed");
			} catch (const std::exception& error) {
				response = Foundation().MakeError(args, "setup_incomplete", error.what(), "execution");
			} catch (...) {
				response = Foundation().MakeError(args, "setup_incomplete", "unknown setup failure", "execution");
			}
			json receipts = json::array();
			for (const auto& command : commands)
				if (command.attempted)
					receipts.push_back({ { "command", command.text }, { "dispatched", command.dispatched } });
			response["result"] = { { "status", Snapshot() }, { "commands", std::move(receipts) }, { "selectionRestore", selectionRestore } };
			return response;
		}

		json Handle(const json& args)
		{
			Request request;
			try {
				request = ParseRequest(args);
			} catch (const std::exception& error) {
				return Foundation().MakeError(args, "invalid_request", error.what());
			}
			auto response = CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), [args, request] { return Run(args, request); }, CSX::Api::DevBenchDispatchErrorFormat::screenshot);
			if (!response.contains("contract")) {
				const auto& error = response.at("error");
				return Foundation().MakeError(args, error.value("code", "dispatcher_failed"), error.value("message", "main-thread dispatch failed"), "dispatch");
			}
			return response;
		}

		void ToolHandler(void*, const char* input, void* sink, DevBenchAPI::WriteFn write) noexcept
		{
			try {
				const std::string_view text = input ? input : "";
				if (text.size() > 4096)
					throw std::invalid_argument("request exceeds 4 KiB");
				const auto args = json::parse(text, [](int depth, json::parse_event_t, json&) {
					if (depth > 2)
						throw std::invalid_argument("request nesting exceeds two levels");
					return true;
				});
				json response;
				if (const auto mismatch = BuildProvenance::ValidateExpectedBuild(args))
					response = Foundation().MakeError(args, mismatch->value("code", "producer_mismatch"), mismatch->value("error", "loaded build differs from expectedBuildId"));
				else
					response = Foundation().Dispatch(args, &Handle);
				const auto output = CSX::Api::DumpForDevBench(response);
				write(sink, output.c_str());
			} catch (const std::exception& error) {
				try {
					const auto output = CSX::Api::DumpForDevBench(Foundation().MakeError(json::object(), "invalid_request", error.what()));
					write(sink, output.c_str());
				} catch (...) {
					write(sink, R"({"ok":false,"error":{"code":"serialization_failed"}})");
				}
			} catch (...) {
				write(sink, R"({"ok":false,"error":{"code":"internal_error"}})");
			}
		}

		struct MenuListener : RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (event && event->opening && event->menuName == RE::MainMenu::MENU_NAME)
					ResetGame();
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	void ResetGame()
	{
		std::scoped_lock lock(cameraMutex);
		loadGeneration.Invalidate();
		cameraLease.Release();
	}

	void InstallDevBench()
	{
		std::scoped_lock lock(installMutex);
		if (!listening)
			if (auto* ui = RE::UI::GetSingleton()) {
				static MenuListener listener;
				ui->AddEventSink(&listener);
				listening = true;
			}
		if (registered)
			return;
		auto* host = DevBenchAPI::GetDevBenchInterface001();
		if (!host)
			return;
		constexpr const char* descriptor = R"json({
			"description":"Developer-only in-place setup; absent without DEVBENCH_BRIDGE_ENABLED. status reports the load generation and observed values; generation zero indicates exhausted identifiers and rejects mutations. apply requires expectedGeneration from status, a loaded game and an open menu, sets speedmult 500, pauses time, sets noon and dispatches weather 81A without teleporting. Menu-protected pause can be deferred; inspect timeScale. Idle-camera suppression defaults true and is confirmed separately by cameraStatus. false does not release an existing lease; release explicitly drops only this tool's lease, with restoration on the next camera update and only after all owners release. It does not undo speed, time, weather or toggles. AI/collision toggles default false: each requires explicit true and an open Console on its first attempt per generation. Each toggle is attempted at most once per generation, even if dispatch fails. Global AI uses no selected reference; collision selects the player; original selection is restored unless a game reset or menu replacement intervenes; selectionRestore reports its outcome. Commands return no success value: dispatched does not mean AI/collision is off; enabled states are null. Toggles can enable already-disabled behavior. Repeating apply never repeats consumed toggles. Main menu and load/reset events invalidate generations and release this camera lease. Stale queued mutations are rejected. No settings are saved. Each fresh observation/update requires a new commandId; identical retries replay the old receipt. Partial failures include attempted command receipts. Requests are limited to 4 KiB and two nesting levels.",
			"inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"additionalProperties":false,"properties":{
				"contractMajor":{"type":"integer","const":1},"contractMinor":{"type":"integer","const":0},"clientId":{"type":"string","minLength":1,"maxLength":128},"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},
				"action":{"type":"string","enum":["status","apply","release"]},"expectedGeneration":{"type":"integer","minimum":1,"maximum":18446744073709551615},"toggleAI":{"type":"boolean","default":false},"togglePlayerCollision":{"type":"boolean","default":false},"suppressIdleCamera":{"type":"boolean","default":true}
			},"allOf":[{"if":{"properties":{"action":{"const":"status"}}},"then":{"not":{"required":["expectedGeneration"]}},"else":{"required":["expectedGeneration"]}},{"if":{"properties":{"action":{"const":"apply"}}},"else":{"not":{"anyOf":[{"required":["toggleAI"]},{"required":["togglePlayerCollision"]},{"required":["suppressIdleCamera"]}]}}}]},
			"outputSchema":{"type":"object","required":["ok"],"properties":{"ok":{"type":"boolean"},"error":{"type":"object"},"result":{"type":"object","required":["status","commands","selectionRestore"],"properties":{"selectionRestore":{"enum":["not_needed","restored","skipped_reset","failed"]},"status":{"type":"object","required":["generation","generationExhausted","aiToggle","playerCollisionToggle","aiEnabled","playerCollisionEnabled","cameraRequested","cameraStatus","loadedGame","commandMenuOpen","gameHour","timeScale","speedMult","weatherFormId"],"properties":{"generation":{"type":"integer","minimum":0},"generationExhausted":{"type":"boolean"},"aiToggle":{"enum":["not_requested","dispatch_uncertain","dispatched"]},"playerCollisionToggle":{"enum":["not_requested","dispatch_uncertain","dispatched"]},"aiEnabled":{"type":"null"},"playerCollisionEnabled":{"type":"null"},"cameraRequested":{"type":"boolean"},"cameraStatus":{"enum":["idle","pending","active","unavailable"]},"loadedGame":{"type":"boolean"},"commandMenuOpen":{"type":"boolean"},"gameHour":{"type":["number","null"]},"timeScale":{"type":["number","null"]},"speedMult":{"type":["number","null"]},"weatherFormId":{"type":["integer","null"]}}},"commands":{"type":"array","maxItems":5,"items":{"type":"object","required":["command","dispatched"],"properties":{"command":{"type":"string"},"dispatched":{"type":"boolean"}}}}}}}
		}})json";
		host->RegisterTool("communityshaders.development_conditions", descriptor, &ToolHandler, nullptr);
		registered = true;
	}
}
#endif
