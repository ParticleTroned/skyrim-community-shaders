#include "Utils/RenderExtent.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

static_assert(Util::MipChainLength(0, 0, 5) == 1);
static_assert(Util::MipChainLength(1920, 1080, 0) == 1);

int main()
{
	try {
		struct MipCase
		{
			std::uint32_t width, height, cap, expected;
		};
		constexpr std::array cases{
			MipCase{ 1920, 1080, 5, 5 }, MipCase{ 8, 8, 5, 4 },
			MipCase{ 1, 1, 5, 1 }, MipCase{ 15, 15, 5, 4 },
			MipCase{ 16, 16, 5, 5 }, MipCase{ 8, 1024, 5, 5 },
			MipCase{ 1024, 8, 5, 5 }, MipCase{ 16384, 1, 15, 15 },
			MipCase{ 4096, 2048, 3, 3 }, MipCase{ 8, 8, 1, 1 }
		};
		for (const auto& value : cases)
			Require(Util::MipChainLength(value.width, value.height, value.cap) == value.expected, "Incorrect bounded mip count");

		for (std::uint32_t width = 1; width <= 65; ++width) {
			for (std::uint32_t height = 1; height <= 65; ++height) {
				for (const auto cap : { 1u, 3u, 5u, 15u }) {
					auto w = width, h = height;
					std::uint32_t expected = 1;
					while ((w > 1 || h > 1) && expected < cap) {
						w = std::max(w / 2, 1u);
						h = std::max(h / 2, 1u);
						++expected;
					}
					Require(Util::MipChainLength(width, height, cap) == expected, "Mip count exceeds physical reductions");
				}
			}
		}

		for (const auto small : { 0u, 1u, 8u, 15u }) {
			Require(Util::IsMinimizedExtent(small, 2048), "Tiny width accepted");
			Require(Util::IsMinimizedExtent(2048, small), "Tiny height accepted");
		}
		Require(!Util::IsMinimizedExtent(16, 16), "Boundary extent rejected");
		Require(!Util::IsMinimizedExtent(2048, 2048), "Normal eye extent rejected");
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
