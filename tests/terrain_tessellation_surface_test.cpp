#include "../src/Features/TerrainTessellation/TerrainTessellationSurface.h"

#include <cstdio>
#include <random>
#include <stdexcept>

namespace
{
	using namespace TerrainTessellationSurface;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	float ReferenceCurve(float a, float b, float c, float d, float t, float rise)
	{
		const auto tangent = [rise](float previous, float current, float next) {
			return std::clamp((next - previous) * 0.5f,
				3 * std::min(0.0f, current - previous) - rise * (27.0f / 8),
				3 * std::max(0.0f, next - current) + rise * (27.0f / 8));
		};
		const float p = std::lerp(b, b + tangent(a, b, c) / 3, t);
		const float q = std::lerp(b + tangent(a, b, c) / 3, c - tangent(b, c, d) / 3, t);
		const float r = std::lerp(c - tangent(b, c, d) / 3, c, t);
		return std::lerp(std::lerp(p, q, t), std::lerp(q, r, t), t);
	}

	float ReferenceSample(const Heights& heights, int x, int y, float u, float v, float rise)
	{
		std::array<float, 4> rows{};
		for (int row = 0; row < 4; ++row)
			rows[row] = ReferenceCurve(Height(heights, x - 1, y + row - 1), Height(heights, x, y + row - 1),
				Height(heights, x + 1, y + row - 1), Height(heights, x + 2, y + row - 1), u, rise * 0.5f);
		return ReferenceCurve(rows[0], rows[1], rows[2], rows[3], v, rise * 0.5f);
	}

	void CheckBounds(const Heights& heights)
	{
		for (uint32_t quad = 0; quad < 4; ++quad) {
			const auto bounds = QuadBounds(heights, quad);
			Require(std::isfinite(bounds.minimum) && std::isfinite(bounds.maximum) && bounds.minimum < bounds.maximum,
				"Surface bounds must be finite and nonempty");
			const int firstX = static_cast<int>(quad & 1) * 16;
			const int firstY = static_cast<int>(quad >> 1) * 16;
			for (float rise : { 0.0f, 4.0f, 128.0f })
				for (int y = firstY; y < firstY + 16; ++y)
					for (int x = firstX; x < firstX + 16; ++x)
						for (int v = 0; v <= 8; ++v)
							for (int u = 0; u <= 8; ++u) {
								const float height = ReferenceSample(heights, x, y, u / 8.0f, v / 8.0f, rise);
								Require(height >= bounds.minimum && height <= bounds.maximum, "Continuous surface escaped its conservative bound");
							}
		}
	}

	void CheckIndices()
	{
		constexpr auto patches = PatchIndices();
		std::array<uint16_t, NativeIndexCount> triangles{};
		for (uint32_t patch = 0; patch < 16 * 16; ++patch) {
			const auto* points = patches.data() + patch * 4;
			// D3D11's quad domain divides uv10--uv01; normalize triangle order to native order.
			const bool even = (((patch % 16) ^ (patch / 16)) & 1) == 0;
			const std::array<uint16_t, 6> indices = even ?
			                                            std::array<uint16_t, 6>{ points[1], points[3], points[2], points[2], points[0], points[1] } :
			                                            std::array<uint16_t, 6>{ points[2], points[0], points[1], points[1], points[3], points[2] };
			for (uint32_t index = 0; index < 6; ++index) {
				Require(indices[index] < VertexCount, "Patch index exceeds the native vertex buffer");
				triangles[patch * 6 + index] = indices[index];
			}
		}
		Require(HasNativeIndices(triangles.data()), "Factor-one patch topology must reproduce every native checkerboard triangle");
		std::swap(triangles[0], triangles[1]);
		Require(!HasNativeIndices(triangles.data()), "Changed native winding must be rejected");
	}
}

int main()
{
	try {
		CheckIndices();
		Heights heights{};
		CheckBounds(heights);
		for (uint32_t y = 0; y < CellDimension; ++y)
			for (uint32_t x = 0; x < CellDimension; ++x)
				heights[y * CellDimension + x] = static_cast<float>(x) * 200 - static_cast<float>(y) * 73;
		CheckBounds(heights);
		std::mt19937 generator(781);
		std::uniform_real_distribution<float> distribution(-10000.0f, 10000.0f);
		for (auto& height : heights)
			height = distribution(generator);
		CheckBounds(heights);
		for (uint32_t index = 0; index < heights.size(); ++index)
			heights[index] = (index & 1) ? 1000000.0f : -1000000.0f;
		CheckBounds(heights);
		std::puts("Terrain tessellation surface bounds and native patch topology passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
