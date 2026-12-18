#pragma once
#include "Features/Skylighting/ReceiverCulling.h"
#include <algorithm>
#include <random>
#include <vector>

namespace SkylightingReceiverCulling
{
	inline Grid TestGrid() { return { { 8, 8, 8 }, { 1, 2, 3 }, 0, 2, 10240.0f, {} }; }
	struct View
	{
		std::array<double, 3> u{}, v{}, direction{};
		Matrix matrix{};
		Matrix native{};
		std::array<float, 4> frustum{};
		float field = 10240.0f;
		unsigned corner = 0;
	};

	inline View MakeView(double altitude, double azimuth, unsigned corner = 0)
	{
		View result;
		result.corner = corner;
		result.u = { -std::sin(azimuth), std::cos(azimuth), 0 };
		result.v = { std::sin(altitude) * std::cos(azimuth), std::sin(altitude) * std::sin(azimuth), std::cos(altitude) };
		result.direction = { std::cos(altitude) * std::cos(azimuth), std::cos(altitude) * std::sin(azimuth), -std::sin(altitude) };
		for (unsigned axis = 0; axis < 3; ++axis) {
			result.matrix[axis] = static_cast<float>(result.u[axis] * 2.0 / (result.field * 0.75));
			result.matrix[4 + axis] = static_cast<float>(result.v[axis] * 2.0 / (result.field * 0.75));
			result.matrix[8 + axis] = static_cast<float>(result.direction[axis] / (result.field * 3.0));
		}
		result.matrix[3] = corner & 1 ? -1.0f : 1.0f;
		result.matrix[7] = corner & 2 ? -1.0f : 1.0f;
		result.matrix[11] = 0.5f;
		result.matrix[15] = 1.0f;
		result.native = result.matrix;
		result.native[3] = -result.matrix[3];
		result.native[7] = -result.matrix[7];
		const float extent = result.field * 0.75f;
		result.frustum = { corner & 1 ? 0.0f : -extent, corner & 1 ? extent : 0.0f,
			corner & 2 ? extent : 0.0f, corner & 2 ? 0.0f : -extent };
		return result;
	}

	inline Vector ProbePosition(const Grid& grid, unsigned x, unsigned y, unsigned z)
	{
		Vector result{};
		const std::array ids{ x, y, z };
		for (unsigned axis = 0; axis < 3; ++axis) {
			const unsigned id = (ids[axis] + grid.dimensions[axis] - grid.origin[axis]) % grid.dimensions[axis];
			result[axis] = (id + 0.5f - grid.dimensions[axis] * 0.5f) / grid.dimensions[axis] *
			                   (grid.fieldSize * (axis == 2 ? 0.5f : 1.0f)) +
			               grid.offset[axis];
		}
		return result;
	}

	struct Box
	{
		Sphere sphere;
		Vector halfSize{};
	};

	inline std::vector<Box> MakeScene(unsigned count, unsigned seed, bool roof = true)
	{
		std::mt19937 random(seed);
		std::uniform_real_distribution<float> xy(-5100, 5100), z(-3500, 6000), extent(35, 160);
		std::vector<Box> result;
		for (unsigned i = 0; i < count; ++i) {
			Box box{ { { xy(random), xy(random), z(random) }, 0 }, { extent(random), extent(random), extent(random) } };
			if (i % 17 == 0)
				box.halfSize = { 400, 350, 25 };
			if (roof && i == 0) {
				box.sphere.center = { 0, 0, 3500 };
				box.halfSize = { 4500, 4500, 40 };
			}
			const auto& e = box.halfSize;
			box.sphere.radius = std::nextafter(std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]), std::numeric_limits<float>::infinity());
			result.push_back(box);
		}
		return result;
	}
}
