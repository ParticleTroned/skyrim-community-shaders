#include "Menu/ProfilerRecordingIntent.h"

constexpr bool TestRecordingIntent()
{
	MenuUI::ProfilerRecordingUI::RecordingIntent intent;
	if (intent.Pending() || intent.Ready(true))
		return false;
	intent.RestartAfterSettingsChange();
	if (!intent.Restarting() || intent.Ready(false) || !intent.Ready(true))
		return false;
	intent.Cancel();
	return !intent.Pending() && !intent.Restarting() && !intent.Ready(true);
}

static_assert(TestRecordingIntent());

int main() {}
