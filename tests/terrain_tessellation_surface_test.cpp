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

	float ReferenceCurve(float a, float b, float c, float d, float t, float rise, float curvature)
	{
		const auto tangent = [rise, curvature](float previous, float current, float next) {
			return std::clamp((next - previous) * (0.5f * curvature),
				3 * std::min(0.0f, current - previous) - rise * (27.0f / 8),
				3 * std::max(0.0f, next - current) + rise * (27.0f / 8));
		};
		const float p = std::lerp(b, b + tangent(a, b, c) / 3, t);
		const float q = std::lerp(b + tangent(a, b, c) / 3, c - tangent(b, c, d) / 3, t);
		const float r = std::lerp(c - tangent(b, c, d) / 3, c, t);
		return std::lerp(std::lerp(p, q, t), std::lerp(q, r, t), t);
	}

	float ReferenceHeight(const HeightChannels& heights, float radius, float amount)
	{
		if (radius == 0 || amount == 0)
			return heights[0];
		constexpr std::array radii{ 0.0f, 128.0f, 256.0f, 512.0f };
		for (size_t level = 1; level < radii.size(); ++level)
			if (radius <= radii[level])
				return std::lerp(heights[0], std::lerp(heights[level - 1], heights[level], (radius - radii[level - 1]) / (radii[level] - radii[level - 1])), amount);
		throw std::runtime_error("Reference radius must stay within its tested contract");
	}

	float ReferenceSample(const HeightTexture& heights, int x, int y, float u, float v, float rise, float curvature, float radius, float amount)
	{
		std::array<float, 4> rows{};
		for (int row = 0; row < 4; ++row) {
			std::array<float, 4> knots{};
			for (int column = 0; column < 4; ++column)
				knots[column] = ReferenceHeight(heights[static_cast<size_t>(y + row) * TextureDimension + x + column], radius, amount);
			rows[row] = ReferenceCurve(knots[0], knots[1], knots[2], knots[3], u, rise * 0.5f, curvature);
		}
		return ReferenceCurve(rows[0], rows[1], rows[2], rows[3], v, rise * 0.5f, curvature);
	}

	float ReferenceNative(const Heights& heights, int x, int y, float u, float v)
	{
		const float a = Height(heights, x, y), b = Height(heights, x + 1, y);
		const float c = Height(heights, x, y + 1), d = Height(heights, x + 1, y + 1);
		if (((x ^ y) & 1) == 0)
			return u >= v ? a * (1 - u) + b * (u - v) + d * v : a * (1 - v) + d * u + c * (v - u);
		return u + v <= 1 ? a * (1 - u - v) + b * u + c * v : b * (1 - v) + d * (u + v - 1) + c * (1 - u);
	}

	void CheckBounds(const Heights& heights)
	{
		const auto texture = BuildHeightTexture(heights);
		const auto allBounds = BuildPatchBounds(texture);
		for (uint32_t quad = 0; quad < 4; ++quad) {
			const auto bounds = QuadBounds(allBounds, quad);
			Require(std::isfinite(bounds.minimum) && std::isfinite(bounds.maximum) && bounds.minimum < bounds.maximum,
				"Surface bounds must be finite and nonempty");
			const int firstX = static_cast<int>(quad & 1) * 16;
			const int firstY = static_cast<int>(quad >> 1) * 16;
			for (float rise : { 0.0f, 4.0f, 128.0f })
				for (float curvature : { 0.0f, 0.25f, 1.0f, 1.5f, 2.0f })
					for (float radius : { 0.0f, 64.0f, 128.0f, 192.0f, 256.0f, 384.0f, 512.0f })
						for (float amount : { 0.0f, 0.35f, 1.0f })
							for (int y : { firstY, firstY + 5, firstY + 10, firstY + 15 })
								for (int x : { firstX, firstX + 5, firstX + 10, firstX + 15 })
									for (int v = 0; v <= 4; ++v)
										for (int u = 0; u <= 4; ++u) {
											const auto patchBounds = allBounds[y * PatchDimension + x];
											const float height = ReferenceSample(texture, x, y, u / 4.0f, v / 4.0f, rise, curvature, radius, amount);
											Require(patchBounds.minimum >= bounds.minimum && patchBounds.maximum <= bounds.maximum, "Chunk must enclose patch bounds");
											Require(height >= patchBounds.minimum && height <= patchBounds.maximum, "Surface escaped patch bounds");
											Require(height >= bounds.minimum && height <= bounds.maximum, "Continuous mixed-control surface escaped its conservative bound");
											const float native = ReferenceNative(heights, x, y, u / 4.0f, v / 4.0f);
											for (float fade : { 0.0f, 0.3f, 1.0f }) {
												const float transitioned = std::lerp(native, height, fade);
												Require(transitioned >= patchBounds.minimum && transitioned <= patchBounds.maximum, "Native fade escaped patch bounds");
												Require(transitioned >= bounds.minimum && transitioned <= bounds.maximum, "Native boundary fades must stay inside the surface bound");
											}
										}
		}
	}

	void CheckFilter(const Heights& heights)
	{
		const auto texture = BuildHeightTexture(heights);
		for (uint32_t y = 0; y < TextureDimension; ++y)
			for (uint32_t x = 0; x < TextureDimension; ++x) {
				const auto& sample = texture[y * TextureDimension + x];
				Require(sample[0] == Height(heights, static_cast<int>(x) - 1, static_cast<int>(y) - 1), "Raw channel must preserve native heights and mirrored apron exactly");
				for (float radius : { 0.0f, 128.0f, 256.0f, 512.0f })
					Require(ReferenceHeight(sample, radius, 0) == sample[0], "Zero smoothing amount must preserve raw heights exactly");
				Require(ReferenceHeight(sample, 0, 1) == sample[0], "Zero smoothing radius must preserve raw heights exactly");
				for (float height : sample) {
					Require(std::isfinite(height), "All uploaded filter and apron samples must be finite");
					if (x > 0 && x < TextureDimension - 1 && y > 0 && y < TextureDimension - 1)
						Require(std::abs(height - sample[0]) <= MaximumSmoothingOffset, "Filtered native knot displacement must respect its fixed bound");
				}
			}
	}

	void CheckPlanarFilter()
	{
		Heights heights{};
		for (float offset : { -999000.0f, 0.0f, 999000.0f }) {
			for (uint32_t y = 0; y < CellDimension; ++y)
				for (uint32_t x = 0; x < CellDimension; ++x)
					heights[y * CellDimension + x] = offset + static_cast<float>(x) * 8 - static_cast<float>(y) * 4;
			const auto texture = BuildHeightTexture(heights);
			for (const auto& sample : texture)
				for (float value : sample)
					Require(value == sample[0], "Every radius must preserve planar fields including the exterior apron");
		}
	}

	void CheckImpulseFilter()
	{
		Heights heights{};
		heights[16 * CellDimension + 16] = 100;
		const auto texture = BuildHeightTexture(heights);
		const auto sample = [&](int x, int y, size_t channel) { return texture[static_cast<size_t>(y + 1) * TextureDimension + x + 1][channel]; };
		const auto near = [](float value, float expected) { return std::abs(value - expected) < 0.0001f; };
		Require(near(sample(16, 16, 1), 25) && near(sample(17, 16, 1), 12.5f) && sample(18, 16, 1) == 0,
			"Radius 128 must use the normalized [1,2,1] tent with one-sample support");
		Require(near(sample(16, 16, 2), 100.0f / 9) && near(sample(18, 16, 2), 100.0f / 27) && sample(19, 16, 2) == 0,
			"Radius 256 must widen the normalized tent to two-sample support");
		Require(near(sample(16, 16, 3), 4) && near(sample(20, 16, 3), 0.8f) && sample(21, 16, 3) == 0,
			"Radius 512 must widen the normalized tent to four-sample support");
		for (size_t channel = 1; channel < SmoothingRadiusSteps.size(); ++channel) {
			double total = 0;
			for (int y = 0; y < static_cast<int>(CellDimension); ++y)
				for (int x = 0; x < static_cast<int>(CellDimension); ++x) {
					Require(sample(x, y, channel) >= 0, "Positive tent weights must not ring around an interior impulse");
					total += sample(x, y, channel);
				}
			Require(std::abs(total - 100) < 0.0001, "Unclamped interior filtering must preserve impulse mass");
		}
		for (float peak : { -10000.0f, 10000.0f }) {
			heights[16 * CellDimension + 16] = peak;
			const auto limited = BuildHeightTexture(heights);
			for (size_t channel = 1; channel < SmoothingRadiusSteps.size(); ++channel) {
				const float center = limited[17 * TextureDimension + 17][channel];
				const float adjacent = limited[17 * TextureDimension + 18][channel];
				Require(center == peak - std::copysign(MaximumSmoothingOffset, peak) && adjacent == std::copysign(MaximumSmoothingOffset, peak),
					"Positive and negative extreme filtered knots must clamp to exactly 128 units of displacement");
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
		CheckPlanarFilter();
		CheckImpulseFilter();
		Heights heights{};
		CheckFilter(heights);
		CheckBounds(heights);
		for (uint32_t y = 0; y < CellDimension; ++y)
			for (uint32_t x = 0; x < CellDimension; ++x)
				heights[y * CellDimension + x] = static_cast<float>(x) * 200 - static_cast<float>(y) * 73;
		CheckBounds(heights);
		std::mt19937 generator(781);
		std::uniform_real_distribution<float> distribution(-10000.0f, 10000.0f);
		for (auto& height : heights)
			height = distribution(generator);
		CheckFilter(heights);
		CheckBounds(heights);
		for (uint32_t index = 0; index < heights.size(); ++index)
			heights[index] = (index & 1) ? 1000000.0f : -1000000.0f;
		CheckFilter(heights);
		CheckBounds(heights);
		std::puts("Terrain tessellation cached filters, mixed-control bounds and native patch topology passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
