#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Util
{
	inline constexpr std::uint64_t RecommendedSystemCommitBytes = 128ull * 1024ull * 1024ull * 1024ull;

	/** System-wide commit and usable physical RAM from one Windows sample. */
	struct SystemMemorySample
	{
		bool valid = false;
		std::uint32_t error = 0;
		std::uint64_t commitUsedBytes = 0;
		std::uint64_t commitLimitBytes = 0;
		std::uint64_t physicalTotalBytes = 0;
		std::uint64_t physicalAvailableBytes = 0;
	};

	/** Query the same commit counters used by the menu; failure remains explicit. */
	[[nodiscard]] SystemMemorySample QuerySystemMemory() noexcept;

	/** Current allocation across all paging files, independent of configured maxima. */
	struct SystemPagefileSample
	{
		bool valid = false;
		std::uint32_t error = 0;
		std::uint32_t count = 0;
		std::uint64_t allocatedBytes = 0;
		std::uint64_t usedBytes = 0;
	};

	/** Query aggregate paging-file allocation without retaining file paths. */
	[[nodiscard]] SystemPagefileSample QuerySystemPagefiles() noexcept;

	/** Installed physical capacity, independent of logging and current memory pressure. */
	[[nodiscard]] std::optional<std::uint64_t> QueryInstalledPhysicalMemory() noexcept;

	/** Log RAM, current pagefile allocation and commit capacity, without pagefile paths. */
	void LogSystemMemory(std::string_view a_context);
}
