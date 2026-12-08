#ifdef NDEBUG
#	undef NDEBUG
#endif
#include "Features/UnifiedWater/CellBounds.h"
#include <cassert>
#include <random>

int main()
{
	using namespace UnifiedWaterBounds;
	CellBounds bounds;
	assert(TryCellBounds(-96 * 4096.0f, -96 * 4096.0f, 97 * 4096.0f, 97 * 4096.0f, bounds));
	bool clamped = true;
	assert(ClampFlowScanBounds(bounds, clamped) && !clamped);
	assert(bounds.minX == -96 && bounds.maxX == 96);
	assert(TryCellBounds(-2048 * 4096.0f, -2048 * 4096.0f, 2048 * 4096.0f, 2048 * 4096.0f, bounds));
	assert(ClampFlowScanBounds(bounds, clamped) && clamped);
	assert(bounds.minX == -256 && bounds.maxX == 256);
	assert((bounds.maxX - bounds.minX) * (bounds.maxY - bounds.minY) == 262144);

	int32_t cell = 17;
	for (const float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
			 -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
			 std::numeric_limits<float>::min(), 1e30f, -1e30f }) {
		assert(!TryCellCoordinate(invalid, cell) && cell == 17);
		assert(!TryCellBounds(invalid, 0, 4096, 4096, bounds));
		assert(!TryCellBounds(0, invalid, 4096, 4096, bounds));
		assert(!TryCellBounds(0, 0, invalid, 4096, bounds));
		assert(!TryCellBounds(0, 0, 4096, invalid, bounds));
	}
	assert(TryCellCoordinate(-0.5f, cell) && cell == -1);
	assert(TryCellCoordinate(-4096.0f, cell) && cell == -1);
	assert(!TryCellBounds(0, 0, -4096, 4096, bounds));
	assert(!TryCellBounds(0, 0, -8796093022208.0f, 4096, bounds));
	assert(TryCellBounds(600 * 4096.0f, 0, 610 * 4096.0f, 40960, bounds));
	assert(!ClampFlowScanBounds(bounds, clamped));

	int32_t extent = 0;
	assert(TryExtent(-128, 127, 256, extent) && extent == 256);
	assert(!TryExtent(-128, 128, 256, extent));
	assert(!TryExtent(std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max(), 512, extent));
	assert(!TryExtent(1, 0, 512, extent));

	std::mt19937 random(3251);
	std::uniform_int_distribution<int32_t> value(-100000, 100000);
	for (int i = 0; i < 25000; ++i) {
		const auto minX = value(random), minY = value(random), maxX = value(random), maxY = value(random);
		if (TryCellBounds(minX * 4096.0f, minY * 4096.0f, maxX * 4096.0f, maxY * 4096.0f, bounds) && ClampFlowScanBounds(bounds, clamped)) {
			assert(bounds.minX >= -256 && bounds.minY >= -256 && bounds.maxX <= 256 && bounds.maxY <= 256);
			assert(bounds.maxX > bounds.minX && bounds.maxY > bounds.minY);
			assert(bounds.minX >= minX && bounds.minY >= minY && bounds.maxX < maxX && bounds.maxY < maxY);
		}
	}
}
