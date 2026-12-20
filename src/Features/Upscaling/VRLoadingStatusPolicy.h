#pragma once

#include <cstdint>

namespace VRLoadingStatusPolicy
{
	inline constexpr std::uint64_t kDisplayDelayMilliseconds = 1000;

	enum class Stage : std::uint8_t
	{
		Hidden,
		RenderScale,
		Scene
	};

	struct Snapshot
	{
		Stage stage = Stage::Hidden;
		std::uint64_t elapsedMilliseconds = 0;
		std::uint64_t coverEpoch = 0;

		[[nodiscard]] constexpr bool IsVisible() const noexcept { return stage != Stage::Hidden; }
	};

	/** Select post-load text only while CSX still owns the presentation cover. */
	[[nodiscard]] constexpr Snapshot Select(
		bool a_coverActive,
		bool a_loadingMenuClosed,
		bool a_menuPresentationActive,
		bool a_renderTargetsRebuilding,
		std::uint64_t a_startTickMilliseconds,
		std::uint64_t a_currentTickMilliseconds) noexcept
	{
		if (!a_coverActive || !a_loadingMenuClosed || a_menuPresentationActive ||
			a_startTickMilliseconds == 0 || a_currentTickMilliseconds < a_startTickMilliseconds)
			return {};

		const auto elapsed = a_currentTickMilliseconds - a_startTickMilliseconds;
		const auto readyStage = a_renderTargetsRebuilding ? Stage::RenderScale : Stage::Scene;
		return {
			.stage = elapsed < kDisplayDelayMilliseconds ? Stage::Hidden : readyStage,
			.elapsedMilliseconds = elapsed,
		};
	}

	[[nodiscard]] constexpr const char* GetStageName(Stage a_stage) noexcept
	{
		switch (a_stage) {
		case Stage::RenderScale:
			return "render_scale";
		case Stage::Scene:
			return "scene";
		default:
			return "hidden";
		}
	}

	[[nodiscard]] constexpr const char* GetMessage(Stage a_stage) noexcept
	{
		switch (a_stage) {
		case Stage::RenderScale:
		case Stage::Scene:
			return "Setting up render scale.";
		default:
			return "";
		}
	}
}
