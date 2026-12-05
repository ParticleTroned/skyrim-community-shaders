#include "Features/ScreenshotReadback.h"

#include <array>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace
{
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}
}

int main()
try {
	using namespace CSX::ScreenshotReadback;
	using namespace std::chrono_literals;
	std::array<std::byte, 30> source;
	source.fill(std::byte{ 91 });
	std::array<std::byte, 32> destination{};
	RowCopy rows;
	std::size_t budget = 5;
	Require(rows.Copy(destination, 8, 4, source.data(), 6, 18, budget) == CopyResult::Pending && rows.nextRow == 0 && budget == 5,
		"insufficient budget must not copy a partial row");
	budget = 12;
	Require(rows.Copy(destination, 8, 4, source.data(), 6, 18, budget) == CopyResult::Pending && rows.nextRow == 2 && budget == 0,
		"copy must account for source pitch and consume exactly two rows");
	budget = 8;
	Require(rows.Copy(destination, 8, 4, source.data(), 6, 18, budget) == CopyResult::Complete && rows.nextRow == 3 && budget == 2,
		"short mapped extents must terminate without accessing a fourth source row");
	for (std::size_t index = 0; index < destination.size(); ++index)
		Require(destination[index] == (index / 8 < 3 && index % 8 < 6 ? std::byte{ 91 } : std::byte{}),
			"row padding and unmapped rows must retain initialized pixels");
	budget = BytesPerPresent;
	Require(rows.Copy(destination, 8, 4, source.data(), 7, 18, budget) == CopyResult::Invalid,
		"layout changes between mappings must invalidate the image");
	RowCopy invalid;
	Require(invalid.Copy(destination, 8, 5, source.data(), 6, 18, budget) == CopyResult::Invalid,
		"destination extent must bound every row");
	Require(invalid.Copy(destination, 8, 4, source.data(), 6, 5, budget) == CopyResult::Invalid,
		"a mapping smaller than one row is invalid");
	Require(invalid.Copy(destination, 8, 4, source.data(), std::numeric_limits<std::size_t>::max(), 0, budget) == CopyResult::Invalid,
		"implicit mapped extent must not overflow");
	Require(invalid.Copy(destination, 8, 4, nullptr, 6, 18, budget) == CopyResult::Invalid,
		"missing mapped memory must fail closed");
	Require(invalid.Copy(destination, 8, 4, source.data(), 6, 0, budget) == CopyResult::Complete,
		"zero depth pitch must infer a checked full mapped extent");

	constexpr std::size_t pitch = 4096;
	constexpr std::size_t height = BytesPerPresent / pitch + 1;
	std::vector<std::byte> largeSource(pitch * height, std::byte{ 42 });
	std::vector<std::byte> largeDestination(largeSource.size());
	RowCopy large;
	budget = BytesPerPresent;
	Require(large.Copy(largeDestination, pitch, height, largeSource.data(), pitch, 0, budget) == CopyResult::Pending && budget == 0,
		"a large plane must stop at the aggregate Present budget");
	Require(largeDestination.back() == std::byte{}, "uncopied rows must remain untouched between frames");
	budget = BytesPerPresent;
	Require(large.Copy(largeDestination, pitch, height, largeSource.data(), pitch, 0, budget) == CopyResult::Complete &&
				largeDestination == largeSource && budget == BytesPerPresent - pitch,
		"resuming must finish the same immutable image without recopying rows");
	RowCopy secondEye;
	Require(secondEye.Copy(largeDestination, pitch, height, largeSource.data(), pitch, 0, budget) == CopyResult::Pending && budget == 0,
		"both eyes must share the same Present budget");

	const Deadline::Time start{};
	Deadline deadline(start);
	Require(!deadline.Expired(start + 499ms) && deadline.Expired(start + 500ms), "no-progress timeout must be bounded");
	deadline = Deadline(start);
	deadline.SetPaused(true, start + 100ms);
	deadline.SetPaused(true, start + 5s);
	Require(!deadline.Expired(start + 20s), "intentional burst deferral must not expire");
	deadline.SetPaused(false, start + 20100ms);
	Require(!deadline.Expired(start + 20499ms) && deadline.Expired(start + 20500ms),
		"deferral must preserve remaining active time without repeated-pause drift");
	deadline = Deadline(start);
	for (int tick = 1; tick <= 99; ++tick) {
		const auto now = start + tick * 100ms;
		Require(!deadline.Expired(now), "continuous progress must refresh the inactivity deadline");
		deadline.Progress(now);
	}
	Require(deadline.Expired(start + TotalTimeout), "progress must not extend the total active timeout");
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
