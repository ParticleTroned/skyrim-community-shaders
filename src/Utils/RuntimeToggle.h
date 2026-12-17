#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>

namespace Util
{
	/** Settings may be staged at the main menu, but not during world or persistence transitions. */
	template <class State>
	bool IsSettingsMutationBlocked(const State* state)
	{
		return !state || state->IsPersistentMutationBlocked() || state->IsSaveLoadSafeModeActive() ||
		       state->IsEngineSaveLoadActivityActive() || state->isLoadingMenuOpen || state->pendingPostLoadRuntimeReset;
	}

	/** Save loaded configuration during the stable startup window; defer initialization and world transitions. */
	template <class State>
	bool IsSettingsSaveBlocked(const State* state)
	{
		return !state || (state->IsStartupMenuInitializationComplete() ? IsSettingsMutationBlocked(state) : !state->CanSaveSettingsDuringStartup());
	}

	/** @brief Retain feature changes while engine state is unsafe to reconcile. */
	template <class State>
	bool IsRuntimeToggleBlocked(const State* state)
	{
		return !state || state->IsSaveLoadSafeModeActive() || state->IsEngineSaveLoadActivityActive() ||
		       state->IsMainOrLoadingMenuOpen() || state->pendingPostLoadRuntimeReset;
	}

	/** @brief Thread-safe preference with one render-owned application per frame. */
	class RuntimeToggle
	{
	public:
		explicit RuntimeToggle(bool enabled) : requested(enabled) {}
		bool Get() const { return requested.load(std::memory_order_acquire); }
		void Set(bool enabled) { requested.store(enabled, std::memory_order_release); }

		/** @brief Owner-thread settings replacement; retain the applied flag after rendering starts. */
		template <class Settings, class Flag>
		void ReplaceSettings(Settings& settings, Settings updated, Flag Settings::* enabled)
		{
			Set(updated.*enabled != 0);
			if (frame)
				updated.*enabled = settings.*enabled;
			settings = std::move(updated);
		}

		template <class Flag, class State>
		bool Apply(Flag& enabled, const State* state)
		{
			if (!state || frame == state->frameCount)
				return false;
			frame = state->frameCount;
			if (IsRuntimeToggleBlocked(state))
				return false;
			const auto target = static_cast<Flag>(Get());
			const bool changed = enabled != target;
			enabled = target;
			return changed;
		}

	private:
		std::atomic<bool> requested;
		std::optional<uint32_t> frame;
	};
}
