#pragma once

#include <atomic>

namespace WaterRainRipples
{
	/** Publishes settings across threads; native weather requests and refreshes run on the game thread. */
	class Controller
	{
	public:
		/** Returns true only when the effective suppression policy changes. */
		bool Publish(bool featureEnabled, bool vanillaRipplesEnabled) noexcept
		{
			const bool next = featureEnabled && !vanillaRipplesEnabled;
			if (suppressed.load(std::memory_order_relaxed) == next)
				return false;
			return suppressed.exchange(next, std::memory_order_acq_rel) != next;
		}

		/** Retains the engine's request so a settings refresh cannot enable ripples in dry weather. */
		void RecordWeather(bool enabled, float fadeAmount) noexcept
		{
			weatherEnabled = enabled;
			weatherFadeAmount = fadeAmount;
			hasWeather = true;
		}

		/** Applies the latest policy and weather together, including after queued settings changes. */
		template <class Apply>
		void Refresh(Apply&& apply) const
		{
			if (hasWeather)
				apply(weatherEnabled && !suppressed.load(std::memory_order_acquire), weatherFadeAmount);
		}

	private:
		std::atomic<bool> suppressed{ false };
		bool hasWeather = false;
		bool weatherEnabled = false;
		float weatherFadeAmount = 0.0f;
	};
}
