#pragma once
#include <nlohmann/json_fwd.hpp>

namespace MenuUI::ProfilerRecordingUI
{
	/** Draw the recording controls and status. */
	void Draw();
	/** Enable profiling for the lifetime of this recording when needed. */
	void DrawEnabledControl();
	/** Persistent recording notice and stop action, shared by every CSX settings page. */
	void DrawBanner();
	/** True only for this manual recorder; does not create an inactive session. */
	bool OwnsFrameObserver() noexcept;
	/** Restart recording after settings changes once the previous writer drains. */
	void Update();
	/** True while a recording restart waits for the previous writer to finish. */
	bool HasPendingStart() noexcept;
	/** Shared owner-thread controls for the production UI and optional DevBench adapter. */
	nlohmann::json Action(const nlohmann::json& arguments);
	/** Finalizes the writer before normal game shutdown, without changing profiler owner state. */
	void Shutdown();
}
