#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace VRMenuPresentation
{
	/** Last accepted stereo menu presentation; a rendered texture alone is insufficient. */
	class State
	{
	public:
		void Invalidate() noexcept
		{
			for (auto& surface : stamps)
				for (auto& eye : surface)
					eye.store(0, std::memory_order_release);
		}

		void BeginEye(unsigned eye) noexcept
		{
			if (eye < 2)
				for (auto& surface : stamps)
					if ((surface[eye].load(std::memory_order_acquire) & 3u) == 1u)
						surface[eye].store(0, std::memory_order_release);
		}

		void Record(unsigned surface, unsigned eye, std::uint32_t frame, bool inScene) noexcept
		{
			if (surface < 2 && eye < 2)
				stamps[surface][eye].store((std::uint64_t(frame) << 2) | (inScene ? 1u : 2u), std::memory_order_release);
		}

		/** Draw hooks precede Submit, so only the current or immediately previous stereo frame qualifies. */
		bool IsRecent(unsigned surface, std::uint32_t frame, bool inScene) const noexcept
		{
			if (surface >= 2)
				return false;
			const auto left = stamps[surface][0].load(std::memory_order_acquire);
			const auto right = stamps[surface][1].load(std::memory_order_acquire);
			const auto presentedFrame = std::uint32_t(left >> 2);
			return left == right && (left & 3u) == (inScene ? 1u : 2u) &&
			       frame >= presentedFrame && frame - presentedFrame <= 1;
		}

	private:
		std::array<std::array<std::atomic_uint64_t, 2>, 2> stamps{};
	};
}
