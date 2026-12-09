#include "ProfilerRecordingUI.h"
#include "BuildProvenance.h"
#include "Diagnostics/ProfilerRecording.h"
#include "Globals.h"
#include "Menu.h"
#include "PerformanceResults.h"
#include "PerformanceTuningRenderer.h"
#include "SettingsPage.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/FileSystem.h"
#include "Utils/OpenVRFrameTiming.h"
#include "Utils/UI.h"
#include "Utils/VRFrameTiming.h"
#include "Utils/WinApi.h"

#include <cmath>
#include <stdexcept>

namespace MenuUI::ProfilerRecordingUI
{
	namespace
	{
		using Json = nlohmann::json;
		struct Session
		{
			CSX::ProfilerRecording::Recorder recorder;
			int64_t frequency = 0, previous = 0;
			double targetFps = globals::game::isVR ? 90.0 : 60.0, marginMs = 0.5;
			bool detectWithinBudgetJumps = false;
			std::string error;
			~Session()
			{
				if (globals::profiler && globals::profiler->IsFrameObserver(&recorder))
					globals::profiler->SetFrameObserver(nullptr);
			}
#ifdef ENABLE_SKYRIM_VR
			Util::VRFrameTiming::Cursor cursor;
#endif
			CSX::ProfilerRecording::FrameContext Context(uint32_t frame)
			{
				CSX::ProfilerRecording::FrameContext result;
				result.frame = frame;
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
				for (const auto& timing : globals::profiler->GetExternalGpuTimings()) {
					result.externalGpu.push_back({ { "pass", timing.name }, { "frame", timing.frameId },
						{ "captureEpoch", globals::profiler->GetGpuCaptureEpoch() },
						{ "gpuMs", timing.history.lastMs }, { "includedInPassTotals", false } });
				}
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
					const auto count = Util::VRFrameTiming::ReadRecentHistory(std::span<vr::Compositor_FrameTiming>(history), cursor.lastFrameIndex, [&](auto& timing, uint32_t ago) {
						return Util::OpenVRFrameTiming::TryGetFrameTiming(compositor, &timing, &fault, ago);
					});
					Json observations = Json::array();
					cursor.Consume(std::span<const vr::Compositor_FrameTiming>(history.data(), count), [&](const auto& timing) {
						const auto sample = Util::VRFrameTiming::Decode(timing);
						const bool overrun = (sample.hasFrame && sample.frameMs > 1000.0 / targetFps + marginMs) || timing.m_nNumDroppedFrames || timing.m_nNumMisPresented;
						result.nativeOverrun |= overrun;
						observations.push_back({ { "frame", sample.frameIndex }, { "systemTime", sample.systemTime },
							{ "intervalMs", sample.hasFrame ? Json(sample.frameMs) : Json(nullptr) },
							{ "cpuMs", sample.hasCpu ? Json(sample.cpuMs) : Json(nullptr) }, { "gpuMs", sample.hasGpu ? Json(sample.gpuMs) : Json(nullptr) },
							{ "overrun", overrun }, { "presents", timing.m_nNumFramePresents }, { "misPresented", timing.m_nNumMisPresented },
							{ "dropped", timing.m_nNumDroppedFrames }, { "reprojectionFlags", timing.m_nReprojectionFlags } });
					});
					result.native = { { "source", "OpenVR completed timing history" }, { "epoch", cursor.epoch },
						{ "available", !fault && count != 0 }, { "frames", std::move(observations) }, { "engineFrameMapping", "unmatched" } };
				}
#endif
				if (globals::game::quitGame.load(std::memory_order_relaxed))
					recorder.Stop("game_shutdown");
				return result;
			}
		};
		Session& Get()
		{
			static Session session;
			return session;
		}
	}

	void Shutdown()
	{
		Get().recorder.Shutdown();
	}

	Json Action(const Json& args)
	try {
		if (!args.is_object())
			return { { "error", "Arguments must be an object" } };
		for (const auto& [key, value] : args.items()) {
			if (key == "enabled" || key == "detectWithinBudgetJumps") {
				if (!value.is_boolean())
					return { { "error", key + " must be boolean" } };
			} else if (key == "targetFps" || key == "marginMs") {
				if (!value.is_number() || !std::isfinite(value.get<double>()) ||
					value.get<double>() < (key == "targetFps" ? 10.0 : 0.0) || value.get<double>() > (key == "targetFps" ? 500.0 : 5.0))
					return { { "error", "targetFps must be 10..500 and marginMs 0..5" } };
			} else if (key != "expectedBuildId")
				return { { "error", "Unknown recording argument: " + key } };
		}
		auto& session = Get();
		if (!session.recorder.Finished() &&
			(args.value("targetFps", session.targetFps) != session.targetFps || args.value("marginMs", session.marginMs) != session.marginMs ||
				args.value("detectWithinBudgetJumps", session.detectWithinBudgetJumps) != session.detectWithinBudgetJumps))
			return { { "error", "Stop recording before changing its thresholds" } };
		if (args.contains("enabled") && !args.at("enabled").get<bool>())
			session.recorder.Stop("requested");
		else if (args.value("enabled", false) && !session.recorder.WantsCapture()) {
			if (globals::game::quitGame.load(std::memory_order_acquire))
				return { { "error", "Game shutdown is in progress" } };
			if (!globals::state || !globals::state->IsDeveloperMode())
				return { { "error", "Enable Debug logging to start a recording" } };
			auto* profiler = globals::profiler;
			if (profiler && profiler->IsFrameObserver(&session.recorder) && session.recorder.Finished())
				profiler->SetFrameObserver(nullptr);
			if (!profiler || !profiler->IsInitialized())
				return { { "error", "Profiler is unavailable" } };
			if (!session.recorder.Finished() || PerformanceTuningRenderer::HasActiveMeasurements() ||
				profiler->GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Running)
				return { { "error", "Another measurement is active or this recording is finalizing" } };
			session.targetFps = args.value("targetFps", session.targetFps);
			session.marginMs = args.value("marginMs", session.marginMs);
			session.detectWithinBudgetJumps = args.value("detectWithinBudgetJumps", session.detectWithinBudgetJumps);
			if (!std::isfinite(session.targetFps) || session.targetFps < 10 || session.targetFps > 500 ||
				!std::isfinite(session.marginMs) || session.marginMs < 0 || session.marginMs > 5)
				return { { "error", "targetFps must be 10..500 and marginMs 0..5" } };
			LARGE_INTEGER frequency{};
			if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
				return { { "error", "Recording clock unavailable" } };
			session.frequency = frequency.QuadPart;
			session.previous = 0;
#ifdef ENABLE_SKYRIM_VR
			session.cursor.Reset();
#endif
			const auto path = Util::PathHelpers::GetLogPath().parent_path() / ("CSX-ProfilerIncidents-" + PerformanceResults::NewId() + ".jsonl");
			Json header{ { "producer", BuildProvenance::GetProducer() }, { "qpcFrequency", session.frequency },
				{ "vr", globals::game::isVR }, { "targetFps", session.targetFps }, { "started", PerformanceResults::Timestamp() } };
			if (session.recorder.Start(path, { 1000.0 / session.targetFps, session.marginMs, session.detectWithinBudgetJumps }, std::move(header), [&session](uint32_t frame) { return session.Context(frame); }, [] { Util::SetCurrentThreadCooperativeBackgroundPriority(); })) {
				if (!profiler->SetFrameObserver(&session.recorder, true))
					session.recorder.Stop("profiler_admission_failed");
			}
		}
		auto result = session.recorder.Status();
		result["targetFps"] = session.targetFps;
		result["marginMs"] = session.marginMs;
		result["detectWithinBudgetJumps"] = session.detectWithinBudgetJumps;
		return result;
	} catch (const std::exception& error) {
		return { { "error", error.what() } };
	} catch (...) {
		return { { "error", "Cannot change profiler recording state" } };
	}

	void DrawEnabledControl()
	{
		if (!globals::state || !globals::state->IsDeveloperMode())
			return;
		auto& session = Get();
		bool recording = session.recorder.WantsCapture();
		const bool busy = !session.recorder.Finished();
		const bool available = globals::profiler && globals::profiler->IsInitialized();
		auto disabled = Util::DisableGuard(!recording && (!available || busy || PerformanceTuningRenderer::HasActiveMeasurements()));
		if (Util::Widgets::Checkbox("Enabled", &recording)) {
			const auto result = Action({ { "enabled", recording } });
			session.error = result.value("error", std::string{});
		}
		Util::AddTooltip("Record stutters and CPU/GPU pass timings during a walk. Temporarily enables profiling if needed, then restores its previous state after stopping. Switching to Info logging keeps recording active.", ImGuiHoveredFlags_AllowWhenDisabled);
	}

	void Draw()
	{
		if (!globals::state || !globals::state->IsDeveloperMode())
			return;
		auto& session = Get();
		const bool recording = session.recorder.WantsCapture();
		const bool busy = !session.recorder.Finished();
		SectionHeading("Stutter recording", "Record a manual walk with frame-matched CPU/GPU pass timings. Close the menu before walking. Settings and recording remain active when switching to Info logging.");
		{
			auto disabled = Util::DisableGuard(busy);
			ImGui::InputDouble("Stutter target FPS", &session.targetFps, 1, 10, "%.1f");
			float thresholdMs = static_cast<float>(session.marginMs);
			if (Util::Widgets::SliderFloat("Detection threshold (ms)", &thresholdMs, 0, static_cast<float>(CSX::ProfilerRecording::kMaximumMarginMs), "%.2f ms", ImGuiSliderFlags_AlwaysClamp))
				session.marginMs = thresholdMs;
			Util::AddTooltip("Minimum extra frame time that triggers a recording. Lower values catch smaller stutters; 0 ms includes ordinary timing jitter. Stop recording to change settings.");
			ImGui::TextWrapped("Lower values detect smaller stutters.");
			if (std::isfinite(session.targetFps) && session.targetFps >= 10 && session.targetFps <= 500)
				ImGui::TextWrapped("At %.1f FPS: record frames above %.2f ms (%.2f ms budget + %.2f ms threshold).", session.targetFps, 1000.0 / session.targetFps + session.marginMs, 1000.0 / session.targetFps, session.marginMs);
			Util::Widgets::Checkbox("Detect jumps within frame budget", &session.detectWithinBudgetJumps);
			Util::AddTooltip("Also records frame-time increases above the recent median by the same threshold, even within the FPS budget. Learns from at least 10 frames and adapts over up to 60 frames.");
			if (session.detectWithinBudgetJumps)
				ImGui::TextWrapped("Within budget: also record jumps more than %.2f ms above recent typical frame time.", session.marginMs);
		}
		ImGui::TextWrapped("Use Enabled above to record. Active profiling adds measurement overhead.");
		if (!session.error.empty())
			ImGui::TextWrapped("%s", session.error.c_str());
		const auto status = session.recorder.Status();
		if (!status["failure"].is_null())
			ImGui::TextWrapped("Recording error: %s", status["failure"].get_ref<const std::string&>().c_str());
		if (!status["path"].get_ref<const std::string&>().empty()) {
			ImGui::Text("%s | %llu frames | %llu incidents | %llu dropped packets", recording ? "Recording" : busy ? "Finalizing" :
																													 "Stopped",
				static_cast<unsigned long long>(status["frames"].get<uint64_t>()), static_cast<unsigned long long>(status["incidents"].get<uint64_t>()), static_cast<unsigned long long>(status["droppedPackets"].get<uint64_t>()));
			ImGui::TextWrapped("%s", status["path"].get_ref<const std::string&>().c_str());
		}
	}

}
