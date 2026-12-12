#include "Menu/ProfilerRecordingIntent.h"

constexpr bool TestRecordingIntent()
{
	MenuUI::ProfilerRecordingUI::RecordingIntent intent;
	if (intent.Pending() || intent.Ready(false, true))
		return false;
	intent.Arm();
	if (!intent.Pending() || intent.Restarting() || intent.Ready(true, true) ||
		intent.Ready(false, false) || !intent.Ready(false, true))
		return false;
	intent.Cancel();
	if (intent.Pending() || intent.Ready(false, true))
		return false;
	intent.RestartAfterSettingsChange();
	if (!intent.Restarting() || intent.Ready(true, true) ||
		intent.Ready(false, false) || !intent.Ready(false, true))
		return false;
	intent.Cancel();
	return !intent.Pending() && !intent.Restarting();
}

static_assert(TestRecordingIntent());

int main() {}
