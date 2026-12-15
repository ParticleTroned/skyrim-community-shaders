#pragma once

struct ABTestingManager
{
	bool enabled = false;
	static ABTestingManager* GetSingleton()
	{
		static ABTestingManager instance;
		return &instance;
	}
	bool IsEnabled() const { return enabled; }
};
namespace MenuUI::ProfilerRecordingUI
{
	using Json = nlohmann::json;
	struct Session
	{
		struct Recorder
		{
			bool recording = false, finished = true;
			bool WantsCapture() const { return recording; }
			bool Finished() const { return finished; }
			bool failed = false;
			Json Status() const { return { { "failure", failed ? Json("Writer failed") : Json(nullptr) }, { "finalized", !failed } }; }
		} recorder;
		std::string error;
		ActionFeedback openFeedback;
	};
	Session* sessionInstance = nullptr;
	RecordingIntent recordingIntent;
	int sessionAccesses = 0, starts = 0, stops = 0;
	bool rejectStart = false;
	Session& Get()
	{
		static Session session;
		++sessionAccesses;
		sessionInstance = &session;
		return session;
	}
	Json Action(const Json& args)
	{
		recordingIntent.Cancel();
		auto& session = Get();
		if (args.at("enabled").get<bool>()) {
			++starts;
			if (rejectStart)
				return { { "error", "Recording could not start" } };
			session.recorder.recording = true;
			session.recorder.finished = false;
			globals::profiler->observer = &session.recorder;
		} else {
			++stops;
			session.recorder.recording = false;
		}
		return Json::object();
	}
	bool TrackedRecordingButton(const char* label)
	{
		const bool clicked = ImGui::Button(label);
		Util::controls[label] = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
		return clicked;
	}
#include "settings_recording_controls_under_test.h"
#include "settings_recording_owner_under_test.h"
}
#include "settings_measurement_ownership_under_test.h"

void TestProfilerRecordingControls()
{
	using namespace MenuUI::ProfilerRecordingUI;
	globals::profiler->enabled = false;
	frame([] { Update(); DrawBanner(); });
	globals::profiler->enabled = true;
	require(sessionAccesses == 0 && !OwnsFrameObserver() && !PerformanceTuningRenderer::BlocksSettingsInteraction(),
		"inactive notice and ownership checks must not construct a recording session");
	ImRect enableBounds;
	const auto enableControl = [&] {
		DrawEnabledControl();
		enableBounds = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
	};
	frame(enableControl);
	click(enableBounds.GetCenter(), enableControl);
	require(starts == 1 && sessionInstance->recorder.WantsCapture() && !recordingIntent.Pending(),
		"Enable must start recording directly without waiting for a menu-close update");
	require(OwnsFrameObserver() && PerformanceTuningRenderer::HasActiveMeasurements() && !PerformanceTuningRenderer::BlocksSettingsInteraction(),
		"manual recording must exclude other measurements while allowing settings edits");
	require(MenuUI::GetGlobalSettingsActionBlockReason(MenuUI::GlobalSettingsAction::Save) == nullptr,
		"manual recording must allow shared settings actions");

	for (float zoom : { 1.0f, 1.8f }) {
		ImGui::GetStyle().FontScaleMain = zoom;
		for (float width : { 420.0f, 850.0f }) {
			ImRect panel;
			frame([&] {
				ImGui::BeginChild("Recording notice", { width, 550 });
				const auto start = ImGui::GetCursorScreenPos(), size = ImGui::GetContentRegionAvail();
				panel = { start, { start.x + size.x, start.y + size.y } };
				DrawBanner();
				ImGui::EndChild();
			});
			require(panel.Contains(Util::controls.at("Stop recording")) && VisibleTextIndices(panel) > 0,
				"recording notice and stop control must remain visible at narrow widths and enlarged text");
		}
	}
	ImGui::GetStyle().FontScaleMain = 1;
	const auto banner = [] { DrawBanner(); };
	frame(banner);
	frame(banner);
	click(Util::controls.at("Stop recording").GetCenter(), banner);
	require(stops == 1 && !sessionInstance->recorder.WantsCapture(), "global Stop must stop the manual recorder");
	frame([] {
		ImGui::LogToBuffer();
		DrawBanner();
		require(std::string_view(GImGui->LogBuffer.c_str()).find("no new events") != std::string_view::npos,
			"finalizing notice must explain that capture has stopped");
		ImGui::LogFinish();
	});
	recordingIntent.RestartAfterSettingsChange();
	frame(banner);
	frame(banner);
	click(Util::controls.at("Stop recording").GetCenter(), banner);
	require(stops == 2 && !recordingIntent.Pending(), "Stop must also cancel a threshold-change restart");
	sessionInstance->recorder.finished = true;
	globals::profiler->observer = nullptr;
	frame([] {
		const auto before = ImGui::GetCursorPos();
		DrawBanner();
		require(ImGui::GetCursorPos().y == before.y, "finished recording must not leave a notice or empty gap");
	});

	globals::profiler->observer = &starts;
	require(PerformanceTuningRenderer::BlocksSettingsInteraction() && PerformanceTuningRenderer::HasActiveMeasurements(),
		"a foreign observer must retain exclusive settings ownership");
	globals::profiler->observer = &sessionInstance->recorder;
	PerformanceTuningRenderer::measuring = true;
	require(PerformanceTuningRenderer::BlocksSettingsInteraction(), "exclusive measurements must remain locked even with a manual observer");
	PerformanceTuningRenderer::measuring = false;
	globals::profiler->observer = nullptr;

	globals::profiler->progress.state = Profiler::CaptureSessionState::Running;
	frame(enableControl);
	click(enableBounds.GetCenter(), enableControl);
	require(starts == 1, "bounded capture must block a recording start");
	globals::profiler->progress.state = Profiler::CaptureSessionState::Idle;
	rejectStart = true;
	frame(enableControl);
	click(enableBounds.GetCenter(), enableControl);
	require(starts == 2 && !sessionInstance->error.empty(), "failed admission must be shown immediately");
	frame(banner);
	frame(banner);
	click(Util::controls.at("Dismiss").GetCenter(), banner);
	require(sessionInstance->error.empty(), "recording admission error must be dismissible from the shared notice");
	rejectStart = false;
	recordingIntent.RestartAfterSettingsChange();
	sessionInstance->recorder.finished = false;
	Update();
	require(starts == 2 && recordingIntent.Pending(), "threshold restart must wait for the previous writer");
	sessionInstance->recorder.finished = true;
	Update();
	require(starts == 3 && sessionInstance->recorder.WantsCapture() && !recordingIntent.Pending(),
		"threshold restart must resume after saving without waiting for menu closure");
	sessionInstance->recorder.recording = false;
	sessionInstance->recorder.finished = true;
	sessionInstance->recorder.failed = true;
	recordingIntent.RestartAfterSettingsChange();
	Update();
	require(starts == 3 && !recordingIntent.Pending() && !sessionInstance->error.empty(),
		"writer failure must cancel a restart and report the failure");
	require(logger::errors == 1, "writer failure must be logged once");
	sessionInstance->recorder.failed = false;
	sessionInstance->error.clear();
	globals::profiler->observer = nullptr;
}
