#include "ProfilerRecordingUI.h"
#include "BuildProvenance.h"
#include "Diagnostics/EngineCpuAccountingJson.h"
#include "Diagnostics/EngineUpdateSampler.h"
#include "Diagnostics/FrameTimeJump.h"
#include "Diagnostics/PresentationAnomaly.h"
#include "Diagnostics/ProfilerRecording.h"
#include "Diagnostics/WorldDetail.h"
#include "Features/PerformanceOverlay/ABTesting/ABTesting.h"
#include "Globals.h"
#include "Menu.h"
#include "PerformanceResults.h"
#include "PerformanceTuningRenderer.h"
#include "ProfilerRecordingIntent.h"
#include "ReportTheme.h"
#include "SettingsPage.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/FileSystem.h"
#include "Utils/OpenVRFrameTiming.h"
#include "Utils/ReportPaths.h"
#include "Utils/ShellOpen.h"
#include "Utils/StringUtils.h"
#include "Utils/UI.h"
#include "Utils/VRFrameTiming.h"
#include "Utils/WinApi.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace MenuUI::ProfilerRecordingUI
{
	namespace
	{
		using Json = nlohmann::json;
		RecordingIntent recordingIntent;

		struct Session
		{
			CSX::ProfilerRecording::Recorder recorder;
			int64_t frequency = 0, previous = 0;
			CSX::ProfilerRecording::Settings settings;
			std::string error;
			ActionFeedback openFeedback;
			Util::ShellOpenRequest openRequest;
			std::string previousPath, previousReport;
			~Session()
			{
				if (globals::profiler && globals::profiler->IsFrameObserver(&recorder))
					globals::profiler->SetFrameObserver(nullptr);
			}
#ifdef ENABLE_SKYRIM_VR
			Util::VRFrameTiming::Cursor cursor;
			CSX::ProfilerRecording::FrameTimeJump nativeCpuJump, nativeGpuJump, engineCpuJump;
			CSX::ProfilerRecording::PresentationAnomaly nativeMispresentation;
			CSX::ProfilerRecording::EngineEligibility engineEligibility;
			uint64_t engineLost = 0, engineEligibilityUnknown = 0, nativeIndexGaps = 0, nativeUnavailableFrames = 0;
			uint64_t nativeEpoch = 0;
			uint32_t nativeLastFrame = 0;
#endif
			CSX::ProfilerRecording::FrameContext Context(uint32_t frame, [[maybe_unused]] const CSX::ProfilerRecording::Settings& recordingSettings)
			{
				CSX::ProfilerRecording::FrameContext result;
				result.frame = frame;
				result.flatExpected = !globals::game::isVR;
				LARGE_INTEGER now{};
				if (!QueryPerformanceCounter(&now))
					throw std::runtime_error("Frame recording clock unavailable");
				result.qpc = now.QuadPart;
				if (previous > 0 && now.QuadPart > previous)
					result.intervalMs = static_cast<double>(now.QuadPart - previous) * 1000.0 / static_cast<double>(frequency);
				previous = now.QuadPart;
				if (auto* ui = globals::game::ui) {
					result.loading = ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) || ui->IsMenuOpen(RE::MainMenu::MENU_NAME);
					result.paused = ui->GameIsPaused();
				}
				result.compiling = globals::shaderCache && globals::shaderCache->IsCompiling();
				result.menuOpen = globals::menu && globals::menu->IsMenuSessionOpen();
				result.externalGpu = Json::array();
				result.worldDetailSkipped = CSX::ProfilerRecording::WorldDetail::skippedScopes.load(std::memory_order_relaxed);
				if (const auto* player = RE::PlayerCharacter::GetSingleton()) {
					const auto position = player->GetPosition();
					result.position = { position.x, position.y, position.z };
					if (const auto* cell = player->GetParentCell())
						result.cell = cell->GetFormID();
				}
#ifdef ENABLE_SKYRIM_VR
				if (globals::game::isVR) {
					bool fault = false;
					auto* compositor = Util::OpenVRFrameTiming::TryResolveCompositor(&fault);
					std::array<vr::Compositor_FrameTiming, Util::VRFrameTiming::kMaxCatchUpFrames + Util::VRFrameTiming::kCompletionLagFrames> history{};
					const auto count = compositor ? Util::VRFrameTiming::ReadRecentHistory(std::span<vr::Compositor_FrameTiming>(history), cursor.lastFrameIndex, [&](auto& timing, uint32_t ago) {
						return Util::OpenVRFrameTiming::TryGetFrameTiming(compositor, &timing, &fault, ago);
					}) :
					                                0;
					if (!count)
						++nativeUnavailableFrames;
					const bool eligible = !result.loading && !result.paused && !result.menuOpen;
					if (!count || !eligible) {
						nativeCpuJump.Reset();
						nativeGpuJump.Reset();
						nativeMispresentation.Reset();
					}
					Json observations = Json::array();
					cursor.Consume(std::span<const vr::Compositor_FrameTiming>(history.data(), count), [&](const auto& timing) {
						const auto sample = Util::VRFrameTiming::Decode(timing, cursor.lastFrameIndex, cursor.lastSystemTime);
						if (nativeEpoch == cursor.epoch && nativeLastFrame && sample.frameIndex > nativeLastFrame && sample.frameIndex - nativeLastFrame > 1)
							nativeIndexGaps += sample.frameIndex - nativeLastFrame - 1;
						if (nativeEpoch != cursor.epoch || (nativeLastFrame && sample.frameIndex - nativeLastFrame != 1)) {
							nativeCpuJump.Reset();
							nativeGpuJump.Reset();
							nativeMispresentation.Reset();
						}
						nativeEpoch = cursor.epoch;
						nativeLastFrame = sample.frameIndex;
						const auto cpu = nativeCpuJump.Observe(sample.cpuMs, sample.hasCpu, eligible, recordingSettings.FrameCpuJump(), recordingSettings.enableCaps, recordingSettings.cpuCapMs);
						const auto gpu = nativeGpuJump.Observe(sample.gpuMs, sample.hasGpu, eligible, recordingSettings.FrameGpuJump(), recordingSettings.enableCaps, recordingSettings.gpuCapMs);
						const auto mispresentation = nativeMispresentation.Observe(timing.m_nNumMisPresented, eligible);
						const bool overrun = cpu.jump.value_or(false) || gpu.jump.value_or(false) || cpu.capExceeded.value_or(false) ||
						                     gpu.capExceeded.value_or(false) || timing.m_nNumDroppedFrames || mispresentation.jump.value_or(false);
						result.nativeOverrun |= overrun;
						observations.push_back({ { "frame", sample.frameIndex }, { "systemTime", sample.systemTime },
							{ "intervalMs", sample.hasFrame ? Json(sample.frameMs) : Json(nullptr) },
							{ "cpuMs", sample.hasCpu ? Json(sample.cpuMs) : Json(nullptr) }, { "gpuMs", sample.hasGpu ? Json(sample.gpuMs) : Json(nullptr) },
							{ "overrun", overrun }, { "cpuDetection", CSX::ProfilerRecording::DetectionJson(cpu) }, { "gpuDetection", CSX::ProfilerRecording::DetectionJson(gpu) },
							{ "presents", timing.m_nNumFramePresents }, { "misPresented", timing.m_nNumMisPresented },
							{ "misPresentedBaseline", mispresentation.baselineMs ? Json(*mispresentation.baselineMs) : Json(nullptr) },
							{ "misPresentedBaselineSamples", mispresentation.baselineSamples },
							{ "misPresentedIncrease", mispresentation.increaseMs ? Json(*mispresentation.increaseMs) : Json(nullptr) },
							{ "misPresentedJump", mispresentation.jump ? Json(*mispresentation.jump) : Json(nullptr) },
							{ "dropped", timing.m_nNumDroppedFrames }, { "reprojectionFlags", timing.m_nReprojectionFlags } });
					});
					result.native = { { "source", "OpenVR completed timing history" }, { "epoch", cursor.epoch },
						{ "available", !fault && count != 0 }, { "fault", fault }, { "unavailableFrames", nativeUnavailableFrames },
						{ "frameIndexGaps", nativeIndexGaps }, { "eligibilityBasis", "arrival frame context" },
						{ "frames", std::move(observations) }, { "engineFrameMapping", "unmatched" } };
					auto& sampler = CSX::ProfilerRecording::GetEngineUpdateSampler();
					std::array<CSX::ProfilerRecording::EngineUpdateSample, CSX::ProfilerRecording::EngineUpdateSampler::kCapacity> updates{};
					engineEligibility.Observe(result.qpc, eligible);
					const auto updateCount = sampler.Drain(updates, result.qpc);
					const auto lost = sampler.Lost();
					if (lost != engineLost)
						engineCpuJump.Reset();
					engineLost = lost;
					Json engineUpdates = Json::array();
					for (size_t i = 0; i < updateCount; ++i) {
						const auto& update = updates[i];
						const auto duration = static_cast<double>(update.end - update.start) * 1000.0 / static_cast<double>(frequency);
						const auto updateEligible = engineEligibility.Eligible(update.start, update.end);
						if (!updateEligible)
							++engineEligibilityUnknown;
						const auto detection = engineCpuJump.Observe(duration, true, updateEligible.value_or(false), recordingSettings.EngineCpuJump(), recordingSettings.enableCaps, recordingSettings.cpuCapMs);
						const bool triggered = detection.jump.value_or(false) || detection.capExceeded.value_or(false);
						result.engineOverrun |= triggered;
						engineUpdates.push_back({ { "startQpc", update.start }, { "endQpc", update.end }, { "startFrame", update.startFrame },
							{ "endFrame", update.endFrame }, { "threadId", update.thread }, { "elapsedMs", duration },
							{ "cpuAccounting", CSX::ProfilerRecording::EngineCpuAccountingJson(update, frequency) },
							{ "eligible", updateEligible ? Json(*updateEligible) : Json(nullptr) }, { "detection", CSX::ProfilerRecording::DetectionJson(detection) }, { "triggered", triggered } });
					}
					if (!eligible)
						engineCpuJump.Reset();
					result.nativeIndexGaps = nativeIndexGaps;
					result.nativeUnavailableFrames = nativeUnavailableFrames;
					result.engineEligibilityUnknown = engineEligibilityUnknown;
					result.engine = { { "source", "main update elapsed time including waits" }, { "engineFrameMapping", "interval only" },
						{ "eligibilityBasis", "frame-context snapshots spanning the update" }, { "eligibilityUnknown", engineEligibilityUnknown },
						{ "lostUpdates", lost }, { "updates", std::move(engineUpdates) } };
				}
#endif
				if (globals::game::quitGame.load(std::memory_order_relaxed))
					recorder.Stop("game_shutdown");
				return result;
			}
		};
		Session* sessionInstance = nullptr;
		Session& Get()
		{
			static Session session;
			sessionInstance = &session;
			return session;
		}
		bool HasCurrentReport(const Json& status)
		{
			return (status["reportState"] == "ready" || status["reportState"] == "partial") && !status.value("htmlReport", std::string{}).empty();
		}
		std::string OpenRecordingFile(const Json& status, Session& session, bool report)
		try {
			const auto saved = report ? (HasCurrentReport(status) ? status["htmlReport"].get<std::string>() : session.previousReport) :
			                            (status["path"].get_ref<const std::string&>().empty() ? session.previousPath : status["path"].get<std::string>());
			if (report && saved.empty())
				return "No finalized HTML report is available yet.";
			auto target = Util::PathFromUtf8(saved);
			if (!report) {
				target = saved.empty() ? Util::ReportDirectory(Util::PathHelpers::GetLogPath().parent_path(), Util::ReportKind::Stutter) : target.parent_path();
			}
			if (!target.is_absolute())
				return "The recording file location is unavailable.";
			std::string error;
			session.openRequest.Start(std::move(target), error, !report && saved.empty());
			return error;
		} catch (const std::exception& failure) {
			return failure.what();
		}
		void DrawRecordingFiles(const Json& status, Session& session)
		{
			session.openFeedback.UpdateShellOpen(session.openRequest);
			MenuUI::SectionPanelScope sectionPanels;
			SectionHeading("Recording files");
			const auto open = [&](bool report) {
				auto error = OpenRecordingFile(status, session, report);
				session.openFeedback = { error, !error.empty() };
			};
			{
				const auto pending = Util::DisableGuard(session.openRequest.Pending());
				if (ImGui::Button("Open folder"))
					open(false);
			}
			Util::AddTooltip("Opens the recordings folder in desktop File Explorer. JSONL exports and matching HTML reports are saved together under SKSE/CSX/Stutter.");
			constexpr auto currentReportLabel = "Open session HTML###OpenStutterReport";
			constexpr auto previousReportLabel = "Open previous HTML###OpenStutterReport";
			const char* reportLabel = HasCurrentReport(status) ? currentReportLabel : previousReportLabel;
			const auto& style = ImGui::GetStyle();
			const float reportWidth = std::max(ImGui::CalcTextSize(currentReportLabel, nullptr, true).x, ImGui::CalcTextSize(previousReportLabel, nullptr, true).x) + style.FramePadding.x * 2;
			if (ImGui::GetItemRectSize().x + style.ItemSpacing.x + reportWidth <= ImGui::GetContentRegionAvail().x)
				ImGui::SameLine();
			{
				const auto unavailable = Util::DisableGuard(session.openRequest.Pending() || (!HasCurrentReport(status) && session.previousReport.empty()));
				if (ImGui::Button(reportLabel, { reportWidth, 0 }))
					open(true);
				Util::AddTooltip("Opens the latest completed stutter report in your desktop browser: timing timelines, CPU/GPU baseline comparisons, pass increases and detailed capture data. Generated after recording stops. Previous results are preserved.");
			}
			session.openFeedback.UpdateShellOpen(session.openRequest);
			session.openFeedback.Draw();
		}
	}

	void Shutdown()
	{
		recordingIntent.Cancel();
		Get().recorder.Shutdown();
	}

	bool OwnsFrameObserver() noexcept
	{
		return sessionInstance && globals::profiler && globals::profiler->IsFrameObserver(&sessionInstance->recorder);
	}

	bool HasPendingStart() noexcept
	{
		return recordingIntent.Pending();
	}

	Json Action(const Json& args)
	try {
		if (!args.is_object())
			return { { "error", "Arguments must be an object" } };
		for (const auto& [key, value] : args.items()) {
			if (key == "enabled" || key == "enableCaps" || key == "advanced" || key == "worldDetail" || key == "openReport" || key == "openFolder") {
				if (!value.is_boolean())
					return { { "error", key + " must be boolean" } };
			} else if (key == "cpuJumpMs" || key == "gpuJumpMs" || key == "cpuCapMs" || key == "gpuCapMs" || key == "frameCpuJumpMs" || key == "frameGpuJumpMs" ||
					   key == "engineCpuJumpMs" || key == "csxCpuJumpMs" || key == "csxGpuJumpMs") {
				if (!value.is_number() || !std::isfinite(value.get<double>()) ||
					value.get<double>() < CSX::ProfilerRecording::kMinimumThresholdMs || value.get<double>() > CSX::ProfilerRecording::kMaximumThresholdMs)
					return { { "error", "Jump and cap values must be 0.1..100 ms" } };
			} else if (key != "expectedBuildId")
				return { { "error", "Unknown recording argument: " + key } };
		}
		if (args.value("openReport", false) && args.value("openFolder", false))
			return { { "error", "Request either openReport or openFolder, not both" } };
		auto& session = Get();
		auto requested = session.settings;
		requested.cpuJumpMs = args.value("cpuJumpMs", requested.cpuJumpMs);
		requested.gpuJumpMs = args.value("gpuJumpMs", requested.gpuJumpMs);
		requested.enableCaps = args.value("enableCaps", requested.enableCaps);
		requested.cpuCapMs = args.value("cpuCapMs", requested.cpuCapMs);
		requested.gpuCapMs = args.value("gpuCapMs", requested.gpuCapMs);
		requested.advanced = args.value("advanced", requested.advanced);
		requested.worldDetail = args.value("worldDetail", requested.worldDetail);
		requested.frameCpuJumpMs = args.value("frameCpuJumpMs", requested.frameCpuJumpMs);
		requested.frameGpuJumpMs = args.value("frameGpuJumpMs", requested.frameGpuJumpMs);
		requested.engineCpuJumpMs = args.value("engineCpuJumpMs", requested.engineCpuJumpMs);
		requested.csxCpuJumpMs = args.value("csxCpuJumpMs", requested.csxCpuJumpMs);
		requested.csxGpuJumpMs = args.value("csxGpuJumpMs", requested.csxGpuJumpMs);
		if (!session.recorder.Finished() && requested != session.settings)
			return { { "error", "Stop recording before changing its thresholds" } };
		if (session.recorder.Finished())
			session.settings = requested;
		if (args.contains("enabled"))
			recordingIntent.Cancel();
		if (args.contains("enabled") && !args.at("enabled").get<bool>())
			session.recorder.Stop("requested");
		else if (args.value("enabled", false) && !session.recorder.WantsCapture()) {
			if (globals::game::quitGame.load(std::memory_order_acquire))
				return { { "error", "Game shutdown is in progress" } };
			auto* profiler = globals::profiler;
			if (profiler && profiler->IsFrameObserver(&session.recorder) && session.recorder.Finished())
				profiler->SetFrameObserver(nullptr);
			if (!profiler || !profiler->IsInitialized())
				return { { "error", "Profiler is unavailable" } };
			if (!session.recorder.Finished() || PerformanceTuningRenderer::HasActiveMeasurements() ||
				ABTestingManager::GetSingleton()->IsEnabled() || profiler->GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Running)
				return { { "error", "Another measurement is active or this recording is finalizing" } };

			LARGE_INTEGER frequency{};
			if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
				return { { "error", "Recording clock unavailable" } };
			session.frequency = frequency.QuadPart;
			session.previous = 0;
#ifdef ENABLE_SKYRIM_VR
			session.cursor.Reset();
			session.nativeCpuJump.Reset();
			session.nativeGpuJump.Reset();
			session.nativeMispresentation.Reset();
			session.engineCpuJump.Reset();
			session.engineEligibility.Reset();
			session.engineLost = session.engineEligibilityUnknown = session.nativeIndexGaps = session.nativeUnavailableFrames = 0;
			session.nativeEpoch = 0;
			session.nativeLastFrame = 0;
#endif
			const auto previousStatus = session.recorder.Status();
			const auto previous = previousStatus.value("path", std::string{});
			if (HasCurrentReport(previousStatus))
				session.previousReport = previousStatus["htmlReport"].get<std::string>();
			if (!previous.empty())
				session.previousPath = previous;
			const auto folder = Util::ReportDirectory(Util::PathHelpers::GetLogPath().parent_path(), Util::ReportKind::Stutter);
			if (!folder.is_absolute())
				return { { "error", "The SKSE log folder is unavailable." } };
			std::filesystem::create_directories(folder);
			const auto path = folder / ("CSX-ProfilerIncidents-" + PerformanceResults::NewId() + ".jsonl");
			LARGE_INTEGER anchor{};
			FILETIME utc{};
			if (!QueryPerformanceCounter(&anchor))
				return { { "error", "Recording clock anchor unavailable" } };
			GetSystemTimeAsFileTime(&utc);
			Json header{ { "producer", BuildProvenance::GetProducer() }, { "processId", GetCurrentProcessId() }, { "qpcFrequency", session.frequency },
				{ "clockAnchor", { { "qpc", anchor.QuadPart }, { "utcFileTime", (uint64_t(utc.dwHighDateTime) << 32) | utc.dwLowDateTime } } },
				{ "vr", globals::game::isVR }, { "started", PerformanceResults::Timestamp() }, { "presentation", CaptureReportPresentation(*globals::menu) } };
			CSX::ProfilerRecording::GetEngineUpdateSampler().Start(globals::game::isVR, session.settings.worldDetail);
			if (session.recorder.Start(path, session.settings, std::move(header), [&session, recordingSettings = session.settings](uint32_t frame) { return session.Context(frame, recordingSettings); }, [] { Util::SetCurrentThreadCooperativeBackgroundPriority(); }, [](const auto& destination, std::string_view contents) {
					std::string error;
					if (!Util::FileHelpers::WriteTextFileAtomic(destination, contents, error, false, false))
						throw std::runtime_error(error); })) {
				if (!profiler->SetFrameObserver(&session.recorder, true)) {
					session.recorder.Stop("profiler_admission_failed");
					return { { "error", "Profiler could not admit the recording" } };
				}
			} else {
				CSX::ProfilerRecording::GetEngineUpdateSampler().Stop();
				const auto status = session.recorder.Status();
				return { { "error", status["failure"].is_string() ? status["failure"].get<std::string>() : "Could not start recording" } };
			}
		}
		auto result = session.recorder.Status();
		session.openFeedback.UpdateShellOpen(session.openRequest);
		if (args.value("openReport", false) || args.value("openFolder", false)) {
			if (const auto error = OpenRecordingFile(result, session, args.value("openReport", false)); !error.empty())
				return { { "error", error } };
			session.openFeedback.UpdateShellOpen(session.openRequest);
		}
		result["openPending"] = session.openRequest.Pending();
		result["openMessage"] = session.openFeedback.message;
		result["openError"] = session.openFeedback.error;
		result["pendingStart"] = recordingIntent.Pending();
		result["restartAfterSettingsChange"] = recordingIntent.Restarting();
		result["previousPath"] = session.previousPath;
		result["previousHtmlReport"] = session.previousReport;
		result["cpuJumpMs"] = session.settings.cpuJumpMs;
		result["gpuJumpMs"] = session.settings.gpuJumpMs;
		result["enableCaps"] = session.settings.enableCaps;
		result["cpuCapMs"] = session.settings.cpuCapMs;
		result["gpuCapMs"] = session.settings.gpuCapMs;
		result["advanced"] = session.settings.advanced;
		result["worldDetail"] = session.settings.worldDetail;
		result["frameCpuJumpMs"] = session.settings.frameCpuJumpMs;
		result["frameGpuJumpMs"] = session.settings.frameGpuJumpMs;
		result["engineCpuJumpMs"] = session.settings.engineCpuJumpMs;
		result["csxCpuJumpMs"] = session.settings.csxCpuJumpMs;
		result["csxGpuJumpMs"] = session.settings.csxGpuJumpMs;
		return result;
	} catch (const std::exception& error) {
		return { { "error", error.what() } };
	} catch (...) {
		return { { "error", "Cannot change profiler recording state" } };
	}

	void Update()
	{
		if (!recordingIntent.Pending() || !globals::menu)
			return;
		auto& session = Get();
		if (!recordingIntent.Ready(session.recorder.Finished()))
			return;
		if (recordingIntent.Restarting()) {
			const auto status = session.recorder.Status();
			if (!status["failure"].is_null() || !status.value("finalized", false)) {
				session.error = status["failure"].is_string() ? "Previous recording failed: " + status["failure"].get<std::string>() :
				                                                "Previous recording did not finalize; a new recording was not started.";
				logger::error("{}", session.error);
				recordingIntent.Cancel();
				return;
			}
		}
		recordingIntent.Cancel();
		const auto result = Action({ { "enabled", true } });
		session.error = result.value("error", std::string{});
		if (!session.error.empty())
			logger::error("Stutter recording could not start: {}", session.error);
	}

	void DrawBanner()
	{
		if (!sessionInstance)
			return;
		auto& session = *sessionInstance;
		const bool recording = session.recorder.WantsCapture();
		const bool pending = recordingIntent.Pending();
		const bool busy = !session.recorder.Finished();
		if (!recording && !pending && !busy && session.error.empty())
			return;
		if (ImGui::BeginTable("##StutterRecordingNotice", 2, ImGuiTableFlags_SizingStretchProp)) {
			const SKSE::stl::scope_exit endTable([] { ImGui::EndTable(); });
			ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed,
				ImGui::CalcTextSize("Stop recording").x + ImGui::GetStyle().FramePadding.x * 2);
			ImGui::TableNextColumn();
			if (recording)
				PageNotice("Stutter recording is active. Shader recording starts on Enable and continues while you navigate and change settings. Gameplay stutter detection is paused while CSX menus are open. Recording adds profiling overhead.", NoticeKind::Pending);
			else if (pending)
				PageNotice("Stutter recording is restarting after a threshold change. Shader events resume after the previous file finishes saving.", NoticeKind::Pending);
			else if (busy)
				PageNotice("Stutter recording has stopped. Finishing the recording and report; no new events are being captured.", NoticeKind::Pending);
			if (!session.error.empty())
				PageNotice(session.error, NoticeKind::Error);
			ImGui::TableNextColumn();
			if (recording || pending) {
				if (ImGui::Button("Stop recording")) {
					const auto result = Action({ { "enabled", false } });
					session.error = result.value("error", std::string{});
				}
			} else if (!session.error.empty() && ImGui::Button("Dismiss")) {
				session.error.clear();
			}
		}
		ImGui::Separator();
	}

	void DrawEnabledControl()
	{
		auto& session = Get();
		bool recording = session.recorder.WantsCapture() || recordingIntent.Pending();
		const bool busy = !session.recorder.Finished();
		const bool available = globals::profiler && globals::profiler->IsInitialized();
		const bool boundedCapture = available && globals::profiler->GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Running;
		auto disabled = Util::DisableGuard(!recording && (!available || busy || boundedCapture || PerformanceTuningRenderer::HasActiveMeasurements() || ABTestingManager::GetSingleton()->IsEnabled()));
		if (Util::Widgets::Checkbox("Record stutters", &recording)) {
			const auto result = Action({ { "enabled", recording } });
			session.error = result.value("error", std::string{});
			if (recording)
				session.openFeedback = {};
		}
		Util::AddTooltip("Recording starts immediately, including shader preparation while you change settings. Files continue automatically at 256 MiB into numbered parts without resetting detection. Each recording is limited to 8 parts (2 GiB of JSONL); a 5 GiB free-space reserve is checked on the writer. Old files are preserved. Each part gets an HTML report after recording stops, with links between parts. Gameplay stutter detection is paused while CSX menus are open. Changing recording thresholds finishes the current file and starts a new one after it is saved; earlier files are kept. Recording also captures synchronous standalone shader preparation, including compiler time and cached-bytecode creation costs; the report identifies the slowest shader variants. The JSONL also retains full permutation inputs, even without a timing trigger; capacity limits and omissions are explicit. Queued and worker-thread shader preparation is recorded separately, with job IDs, inputs, timing and completion status. Worker time is not added to frame time or treated as a stutter. Jobs still running at stop and dropped records are explicit. These details are inactive outside recording. A/B testing under Performance Tuning is separate; stop it before recording. Profiling adds measurement overhead. In VR, dropped frames trigger immediately. Mispresentations trigger when their count exceeds the recent median by more than 0.5, after 10 valid observations.");
	}

	void Draw()
	{
		auto& session = Get();
		MenuUI::SectionPanelScope sectionPanels;
		SectionHeading("Stutter recording", "Record timing jumps and associated CSX pass timings during a manual walk. Close the menu before walking. This is separate from A/B testing.");
		DrawEnabledControl();
		const bool recording = session.recorder.WantsCapture();
		const bool busy = !session.recorder.Finished();
		{
			const auto previousSettings = session.settings;
			Util::Widgets::Checkbox("Detailed world rendering", &session.settings.worldDetail);
			Util::AddTooltip("Record extra engine world, effects, cubemap and shadow-mask sections. InitialBatches records root thread CPU accounting and exact thread/QPC spans; in VR it also breaks down batch-step calls, native work and CSX wrapper time. Sampled stacks require a concurrent external WPR trace; this recorder does not collect them. Cubemap records include each capture's timing, requested faces, faces with observed work, caller module/offset, input scene roots and observed shader categories. Skylighting records scheduler conditions (movement, refresh, recovery and cadence), projection setup, mask setup/render and restoration timings, plus mask shader observations. In VR, detailed mode also records main-update thread CPU accounting and execution cycles. Off-CPU time is a coarse estimate, not a blocking-wait diagnosis; inconsistent or unavailable accounting is flagged. This identifies engine capture work separately from the Dynamic Cubemaps feature; it does not prove which material requested it. Shader counts are observations, not GPU timings or a complete object list. This adds profiling overhead; per-frame limits bound timing queries and metadata. Skipped scopes, omitted captures and allocation failures are recorded. These queries share profiler capacity, so saturation can leave timings incomplete. Existing recordings cannot be expanded retroactively.");
			const auto slider = [](const char* label, double& value, const char* tooltip) {
				float display = static_cast<float>(value);
				if (Util::Widgets::SliderFloat(label, &display, static_cast<float>(CSX::ProfilerRecording::kMinimumThresholdMs), static_cast<float>(CSX::ProfilerRecording::kMaximumThresholdMs), "%.2f ms", ImGuiSliderFlags_AlwaysClamp))
					value = display;
				Util::AddTooltip(tooltip);
			};
			Util::Widgets::Checkbox("Advanced jump thresholds", &session.settings.advanced);
			Util::AddTooltip("Set separate jump thresholds for each timing source instead of shared CPU and GPU thresholds. Each source uses its own recent baseline and needs at least 10 valid samples.");
			if (session.settings.advanced) {
				slider(globals::game::isVR ? "OpenVR CPU jump (ms)" : "Present CPU jump (ms)", session.settings.frameCpuJumpMs, "Record when this CPU timing increases above its recent baseline by more than this amount. At least 10 valid samples are needed.");
				slider(globals::game::isVR ? "OpenVR GPU jump (ms)" : "Present GPU jump (ms)", session.settings.frameGpuJumpMs, "Record when this GPU timing increases above its recent baseline by more than this amount. At least 10 valid samples are needed.");
				if (globals::game::isVR)
					slider("Engine update CPU jump (ms)", session.settings.engineCpuJumpMs, "Record when the main engine update's elapsed time, including waits, increases above its recent baseline by more than this amount. At least 10 valid samples are needed.");
				slider("CSX CPU pass jump (ms)", session.settings.csxCpuJumpMs, "Record when the total CPU time in instrumented CSX passes increases above its recent baseline by more than this amount. At least 10 valid samples are needed.");
				slider("CSX GPU pass jump (ms)", session.settings.csxGpuJumpMs, "Record when the total GPU time in instrumented CSX passes increases above its recent baseline by more than this amount. At least 10 valid samples are needed.");
			} else {
				slider("CPU jump (ms)", session.settings.cpuJumpMs, "Record when a CPU timing increases above its recent baseline by more than this amount. Each source has its own baseline and needs at least 10 valid samples.");
				slider("GPU jump (ms)", session.settings.gpuJumpMs, "Record when a GPU timing increases above its recent baseline by more than this amount. Each source has its own baseline and needs at least 10 valid samples.");
			}
			Util::Widgets::Checkbox("Enable absolute CPU/GPU caps", &session.settings.enableCaps);
			Util::AddTooltip("Also record CPU or GPU timings above their fixed caps, including while the baseline is warming up.");
			{
				auto capsDisabled = Util::DisableGuard(!session.settings.enableCaps);
				slider("CPU cap (ms)", session.settings.cpuCapMs, "Record when a CPU timing exceeds this fixed limit, including during baseline warm-up. Enable absolute CPU/GPU caps to use it.");
				slider("GPU cap (ms)", session.settings.gpuCapMs, "Record when a GPU timing exceeds this fixed limit, including during baseline warm-up. Enable absolute CPU/GPU caps to use it.");
			}
			if (session.settings != previousSettings && recording) {
				session.recorder.Stop("settings_changed");
				recordingIntent.RestartAfterSettingsChange();
			}
		}
		if (recordingIntent.Pending())
			ImGui::TextUnformatted(busy ? "Finishing the previous recording; restarts as soon as it is saved." : "Recording restart pending.");
		if (!session.error.empty())
			PageNotice(session.error, NoticeKind::Error);
		const auto status = session.recorder.Status();
		if (!status["failure"].is_null())
			ImGui::TextWrapped("Recording error: %s", status["failure"].get_ref<const std::string&>().c_str());
		if (!status["path"].get_ref<const std::string&>().empty()) {
			ImGui::Text("Part %u of %u | %.1f MiB in this part | %.1f MiB total",
				status["part"].get<uint32_t>(), status["maximumParts"].get<uint32_t>(),
				status["partBytes"].get<double>() / (1024 * 1024), status["bytes"].get<double>() / (1024 * 1024));
			const auto reason = status.value("finishReason", std::string{});
			if (reason == "session_size_limit")
				PageNotice("Recording stopped at the 2 GiB session limit. Completed parts are preserved.", NoticeKind::Information);
			else if (reason == "disk_space_reserve")
				PageNotice("Recording stopped to preserve 5 GiB of free disk space. Completed parts are preserved.", NoticeKind::Information);
			ImGui::Text("%s | %llu frames | %llu incidents | %llu dropped packets", recording ? "Recording" : busy                  ? "Finalizing" :
																										  recordingIntent.Pending() ? "Restart pending" :
																																	  "Stopped",
				static_cast<unsigned long long>(status["frames"].get<uint64_t>()), static_cast<unsigned long long>(status["incidents"].get<uint64_t>()), static_cast<unsigned long long>(status["droppedPackets"].get<uint64_t>()));
			if (globals::game::isVR && status["engineUpdateLost"].get<uint64_t>() != 0)
				ImGui::Text("%llu engine updates dropped", static_cast<unsigned long long>(status["engineUpdateLost"].get<uint64_t>()));
			if (status["worldDetailSkippedScopes"].get<uint64_t>() != 0)
				ImGui::Text("%llu world detail scopes skipped", static_cast<unsigned long long>(status["worldDetailSkippedScopes"].get<uint64_t>()));
			if (status["unmatchedTimingPackets"].get<uint64_t>() != 0)
				ImGui::Text("%llu timing packets without frame context", static_cast<unsigned long long>(status["unmatchedTimingPackets"].get<uint64_t>()));
			if (session.settings.worldDetail && !status["worldDetailEffectsHookAvailable"].get<bool>())
				ImGui::TextUnformatted("Effects detail hook unavailable; other world sections remain available.");
			if (session.settings.worldDetail && (status["incompleteCpuFrames"].get<uint64_t>() != 0 || status["incompleteGpuFrames"].get<uint64_t>() != 0))
				ImGui::Text("Incomplete pass frames: CPU %llu, GPU %llu",
					static_cast<unsigned long long>(status["incompleteCpuFrames"].get<uint64_t>()), static_cast<unsigned long long>(status["incompleteGpuFrames"].get<uint64_t>()));
			ImGui::TextWrapped("%s", status["currentPath"].get_ref<const std::string&>().c_str());
		}
		if (!session.previousPath.empty())
			ImGui::TextWrapped("Previous recording: %s", session.previousPath.c_str());
		if (status["reportState"] == "generating")
			ImGui::TextUnformatted("Building HTML report...");
		if (!status["reportError"].is_null())
			ImGui::TextWrapped("HTML report error: %s", status["reportError"].get_ref<const std::string&>().c_str());
		DrawRecordingFiles(status, session);
	}

}
