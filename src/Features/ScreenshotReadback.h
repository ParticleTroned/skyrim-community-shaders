#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>

namespace CSX::ScreenshotReadback
{
	inline constexpr std::size_t BytesPerPresent = 8 * 1024 * 1024;
	inline constexpr auto ProgressTimeout = std::chrono::milliseconds(500);
	inline constexpr auto TotalTimeout = std::chrono::seconds(10);

	enum class CopyResult
	{
		Invalid,
		Pending,
		Complete
	};

	/** Copy complete rows within a shared payload budget; unmapped destination bytes stay initialized. */
	struct RowCopy
	{
		std::size_t nextRow = 0;
		std::size_t sourcePitch = 0;
		std::size_t sourceExtent = 0;

		CopyResult Copy(std::span<std::byte> a_destination, std::size_t a_destinationPitch,
			std::size_t a_height, const void* a_source, std::size_t a_sourcePitch,
			std::size_t a_sourceExtent, std::size_t& a_budget) noexcept
		{
			if (!a_source || !a_destinationPitch || !a_sourcePitch || !a_height ||
				a_height > a_destination.size() / a_destinationPitch)
				return CopyResult::Invalid;
			if (!a_sourceExtent) {
				if (a_height > std::numeric_limits<std::size_t>::max() / a_sourcePitch)
					return CopyResult::Invalid;
				a_sourceExtent = a_sourcePitch * a_height;
			}
			const auto rowBytes = std::min(a_destinationPitch, a_sourcePitch);
			const auto rows = std::min(a_height, a_sourceExtent / a_sourcePitch);
			if (!rows || rowBytes > BytesPerPresent || nextRow > rows ||
				(sourcePitch && (sourcePitch != a_sourcePitch || sourceExtent != a_sourceExtent)))
				return CopyResult::Invalid;
			sourcePitch = a_sourcePitch;
			sourceExtent = a_sourceExtent;
			const auto count = std::min(rows - nextRow, a_budget / rowBytes);
			const auto* source = static_cast<const std::byte*>(a_source);
			for (std::size_t row = nextRow; row < nextRow + count; ++row)
				std::memcpy(a_destination.data() + row * a_destinationPitch, source + row * sourcePitch, rowBytes);
			nextRow += count;
			a_budget -= count * rowBytes;
			return nextRow == rows ? CopyResult::Complete : CopyResult::Pending;
		}
	};

	/** Bound active readback time while excluding deliberate measurement deferral. */
	class Deadline
	{
	public:
		using Clock = std::chrono::steady_clock;
		using Time = Clock::time_point;
		explicit Deadline(Time a_now) : progress(a_now + ProgressTimeout), total(a_now + TotalTimeout) {}
		void Progress(Time a_now) noexcept { progress = a_now + ProgressTimeout; }
		void SetPaused(bool a_paused, Time a_now) noexcept
		{
			if (a_paused == paused)
				return;
			if (a_paused)
				pauseStart = a_now;
			else {
				const auto duration = a_now - pauseStart;
				progress += duration;
				total += duration;
			}
			paused = a_paused;
		}
		bool Paused() const noexcept { return paused; }
		Time Next() const noexcept { return std::min(progress, total); }
		bool Expired(Time a_now) const noexcept { return !paused && a_now >= Next(); }

	private:
		Time progress;
		Time total;
		Time pauseStart{};
		bool paused = false;
	};
}
