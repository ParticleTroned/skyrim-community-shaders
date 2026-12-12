#pragma once
#include <nlohmann/json_fwd.hpp>

namespace MenuUI::ProfilerRecordingUI
{
	/** Draw the recording controls and status. */
	void Draw();
	/** Enable profiling for the lifetime of this recording when needed. */
	void DrawEnabledControl();
	/** Start an armed UI recording after the menu closes and any previous writer drains. */
	void Update();
	/** True while a UI-requested recording is waiting for its start boundary. */
	bool HasPendingStart() noexcept;
	/** Shared owner-thread controls for the production UI and optional DevBench adapter. */
	nlohmann::json Action(const nlohmann::json& arguments);
	/** Finalizes the writer before normal game shutdown, without changing profiler owner state. */
	void Shutdown();
}
