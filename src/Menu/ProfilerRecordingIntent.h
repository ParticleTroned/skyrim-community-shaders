#pragma once

namespace MenuUI::ProfilerRecordingUI
{
	/** Owner-thread restart intent that waits for the previous writer to finish. */
	class RecordingIntent
	{
	public:
		constexpr void RestartAfterSettingsChange() noexcept { pending = true; }
		constexpr void Cancel() noexcept { pending = false; }
		[[nodiscard]] constexpr bool Pending() const noexcept { return pending; }
		[[nodiscard]] constexpr bool Restarting() const noexcept { return pending; }
		[[nodiscard]] constexpr bool Ready(bool recorderFinished) const noexcept
		{
			return pending && recorderFinished;
		}

	private:
		bool pending = false;
	};
}
