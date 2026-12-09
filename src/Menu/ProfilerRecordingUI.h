#pragma once
#include <nlohmann/json_fwd.hpp>

namespace MenuUI::ProfilerRecordingUI
{
	/** Debug visibility is independent of the session's recording state. */
	void Draw();
	/** Standard header switch; enables profiling only for the lifetime of this recording. */
	void DrawEnabledControl();
	/** Shared owner-thread controls for the production UI and optional DevBench adapter. */
	nlohmann::json Action(const nlohmann::json& arguments);
	/** Finalizes the writer before normal game shutdown, without changing profiler owner state. */
	void Shutdown();
}
