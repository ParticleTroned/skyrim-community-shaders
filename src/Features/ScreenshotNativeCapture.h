#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace ScreenshotNativeCapture
{
	/** Publish UI preferences; only the input owner applies the native override. */
	class Control
	{
	public:
		struct Status
		{
			bool disabled = true;
			bool pending = true;
			bool applied = false;
			std::optional<bool> allowed;
		};

		/** Coalesce settings edits without writing engine memory from the UI thread. */
		void SetDisabled(bool value)
		{
			std::scoped_lock lock(mutex);
			disabled = value;
			pending.store(true, std::memory_order_release);
		}

		/** Return the requested state and last input-owner observation. */
		Status GetStatus() const
		{
			std::scoped_lock lock(mutex);
			const auto value = observed.load(std::memory_order_acquire);
			return { disabled, pending.load(std::memory_order_relaxed), applied, value == Unknown ? std::nullopt : std::optional(value == Allowed) };
		}

		/** Game thread, before native input dispatch; missing settings remain untouched. */
		void Apply(bool* setting)
		{
			if (!pending.load(std::memory_order_acquire) && setting == target)
				return;
			std::scoped_lock lock(mutex);
			if (!pending.exchange(false, std::memory_order_relaxed) && setting == target)
				return;
			if (setting != target) {
				target = setting;
				owned = false;
			}
			applied = setting != nullptr;
			if (setting) {
				if (disabled && !owned) {
					original = *setting;
					owned = true;
					if (*setting)
						*setting = false;
				} else if (!disabled && owned) {
					// A different value belongs to a newer writer, not this override.
					if (!*setting && original)
						*setting = original;
					owned = false;
				}
			}
			Observe(setting ? std::optional(*setting) : std::nullopt);
		}

		/** Publish the effective value already read by the native queue guard. */
		void Observe(std::optional<bool> allowed)
		{
			const auto value = !allowed ? Unknown : *allowed ? Allowed :
			                                                   Blocked;
			if (observed.load(std::memory_order_relaxed) != value)
				observed.store(value, std::memory_order_release);
		}

	private:
		enum Observation : std::uint8_t
		{
			Unknown,
			Blocked,
			Allowed
		};
		mutable std::mutex mutex;
		bool disabled = true;
		bool applied = false;
		bool owned = false;
		bool original = false;
		bool* target = nullptr;
		std::atomic_bool pending{ true };
		std::atomic<Observation> observed{ Unknown };
	};
}
