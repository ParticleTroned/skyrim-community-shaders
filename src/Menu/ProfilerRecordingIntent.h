#pragma once

namespace MenuUI::ProfilerRecordingUI
{
	/** Owner-thread intent to start after configuration and any prior drain complete. */
	class RecordingIntent
	{
	public:
		constexpr void Arm() noexcept
		{
			pending = true;
			restart = false;
		}
		constexpr void RestartAfterSettingsChange() noexcept
		{
			pending = true;
			restart = true;
		}
		constexpr void Cancel() noexcept { pending = restart = false; }
		[[nodiscard]] constexpr bool Pending() const noexcept { return pending; }
		[[nodiscard]] constexpr bool Restarting() const noexcept { return pending && restart; }
		[[nodiscard]] constexpr bool Ready(bool menuOpen, bool recorderFinished) const noexcept
		{
			return pending && !menuOpen && recorderFinished;
		}

	private:
		bool pending = false;
		bool restart = false;
	};
}
