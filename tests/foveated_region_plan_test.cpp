struct float2
{
	float x = 0.0f;
	float y = 0.0f;
};

#include "Features/Upscaling/FoveatedRegionPlan.h"
#include "Features/Upscaling/Foveation/ExteriorBands.h"
#include "Features/Upscaling/Foveation/ExteriorPolicy.h"

#include <array>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <vector>

namespace ExteriorShaderPolicyTest
{
	float2 operator+(float2 a, float2 b) { return { a.x + b.x, a.y + b.y }; }
	float2 operator-(float2 a, float2 b) { return { a.x - b.x, a.y - b.y }; }
	float2 operator*(float2 a, float2 b) { return { a.x * b.x, a.y * b.y }; }
	float2 operator/(float2 a, float2 b) { return { a.x / b.x, a.y / b.y }; }
	float dot(float2 a, float2 b) { return a.x * b.x + a.y * b.y; }
	float min(float a, float b) { return std::min(a, b); }
	float max(float a, float b) { return std::max(a, b); }
	float2 max(float2 a, float2 b) { return { max(a.x, b.x), max(a.y, b.y) }; }
	float clamp(float value, float minValue, float maxValue) { return std::clamp(value, minValue, maxValue); }
	float2 clamp(float2 value, float2 minValue, float2 maxValue)
	{
		return { std::clamp(value.x, minValue.x, maxValue.x), std::clamp(value.y, minValue.y, maxValue.y) };
	}
	float2 abs(float2 value) { return { std::abs(value.x), std::abs(value.y) }; }
	float smoothstep(float minValue, float maxValue, float value)
	{
		const float t = clamp((value - minValue) / (maxValue - minValue), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}
	using std::sqrt;
	struct ShaderScalar
	{
		float value;
		float2 xx;
		operator float() const { return value; }
	};
	const ShaderScalar minimumFeather{ 1e-4f, { 1e-4f, 1e-4f } };
	// Keep production mask arithmetic, including its rounding, in the shader policy checks.
#define FOVEATED_CENTER_FEATHER_MIN minimumFeather
#include "../package/Shaders/Common/FoveatedMask.hlsli"
#include "../package/Shaders/Common/FoveatedReceiverSupport.hlsli"

#include "../features/Upscaling/Shaders/Upscaling/FoveatedExterior.hlsli"
#undef FOVEATED_CENTER_FEATHER_MIN
#undef FOVEATED_MASK_SHAPE_POWER
#undef FOVEATED_MASK_HLSLI
}

namespace
{
	void Require(bool a_condition)
	{
		if (!a_condition)
			std::abort();
	}

	bool Equal(
		const FoveatedRegionPlan::Rect& a_left,
		const FoveatedRegionPlan::Rect& a_right)
	{
		return a_left.minX == a_right.minX &&
		       a_left.minY == a_right.minY &&
		       a_left.maxX == a_right.maxX &&
		       a_left.maxY == a_right.maxY;
	}

	bool Contains(
		const FoveatedRegionPlan::Rect& a_outer,
		const FoveatedRegionPlan::Rect& a_inner)
	{
		return a_outer.minX <= a_inner.minX &&
		       a_outer.minY <= a_inner.minY &&
		       a_outer.maxX >= a_inner.maxX &&
		       a_outer.maxY >= a_inner.maxY;
	}

	void CheckRectangularExteriorSupport()
	{
		using namespace FoveatedExterior;
		constexpr uint32_t maximum = std::numeric_limits<uint32_t>::max();
		Require(RectangularSupportPadding(16384, 16384, 3) == 5);
		Require(RectangularSupportPadding(512, 384, 2) == 3);
		Require(RectangularSupportPadding(0, 0, maximum) == 0);
		Require(RectangularSupportPadding(16384, 1, maximum) == 16384);
		Require(RectangularSupportPadding(maximum, maximum, maximum) == maximum);

		const Mask mask{ .75f, 0.0f, 1.0f, {} };
		const auto plan = FoveatedRegionPlan::Build(8192, 8192, 16384, 16384, true,
			.25f, 0.0f, 1.0f, {}, 0, mask.scale);
		Require(plan.IsValid());
		const auto& outer = plan.eyes[0].peripheryTAAOuterOutput;
		Require(outer.minX == 2048);
		Require(!RectIsOutsideProtectedMask(2045, 8192, 2046, 8193, 16384, 16384, mask));
		const FoveatedRegionPlan::Rect tap{ 2044, 8192, 2045, 8193 };
		Require(!Contains(FoveatedRegionPlan::ExpandRect(outer, 3, 16384, 16384), tap));
		Require(Contains(FoveatedRegionPlan::ExpandRect(outer, RectangularSupportPadding(16384, 16384, 3), 16384, 16384), tap));

		struct Case
		{
			uint32_t width, height;
			Mask mask;
		};
		for (const auto& test : {
				 Case{ 16384, 16384, mask },
				 Case{ 16384, 8191, { .5f, 0.0f, 2.0f, { .01f, -.1f } } },
				 Case{ 10000, 16000, { .8f, 0.0f, 1.8f, { -.3f, .3f } } },
				 Case{ 6144, 4096, { .98f, 0.0f, 2.0f, {} } },
				 Case{ 3, 2, { .25f, 0.0f, 1.0f, {} } } }) {
			const auto geometry = FoveatedRegionPlan::Build(test.width, test.height, test.width, test.height, true,
				.25f, 0.0f, test.mask.horizontalScale, { test.mask.offset, test.mask.offset }, 0, test.mask.scale);
			Require(geometry.IsValid());
			const auto& rect = geometry.eyes[0].peripheryTAAOuterOutput;
			for (const uint32_t inputRadius : { 0u, kSharpeningInputPadding }) {
				const auto padding = RectangularSupportPadding(test.width, test.height, kOutputSupportPadding + inputRadius);
				const auto support = FoveatedRegionPlan::ExpandRect(rect, padding, test.width, test.height);
				unsigned checked = 0;
				const auto check = [&](uint32_t x, uint32_t y) {
					if (RectIsOutsideProtectedMask(x, y, x + 1, y + 1, test.width, test.height, test.mask))
						return;
					++checked;
					for (int dy = -int(inputRadius); dy <= int(inputRadius); ++dy)
						for (int dx = -int(inputRadius); dx <= int(inputRadius); ++dx) {
							const auto sx = uint32_t(std::clamp(int(x) + dx, 0, int(test.width) - 1));
							const auto sy = uint32_t(std::clamp(int(y) + dy, 0, int(test.height) - 1));
							Require(Contains(support, { sx, sy, sx + 1, sy + 1 }));
						}
				};
				// Check every edge coordinate where mask tolerance can extend beyond the aligned rectangle.
				const int reach = int(padding + inputRadius + 1u);
				for (int delta = -reach; delta <= reach; ++delta) {
					for (uint32_t x = 0; x < test.width; ++x)
						for (const uint32_t edge : { rect.minY, rect.maxY })
							check(x, uint32_t(std::clamp(int(edge) + delta, 0, int(test.height) - 1)));
					for (uint32_t y = 0; y < test.height; ++y)
						for (const uint32_t edge : { rect.minX, rect.maxX })
							check(uint32_t(std::clamp(int(edge) + delta, 0, int(test.width) - 1)), y);
				}
				Require(checked != 0);
			}
		}
	}

	void CheckExteriorDispatchSize(const FoveatedExterior::Bands& bands)
	{
		const uint32_t groups = bands.GroupCount();
		const uint64_t launched = uint64_t(bands.groupsPerRow) * bands.rows;
		Require(bands.groupsPerRow <= 65535 && bands.rows <= 65);
		Require(launched >= groups);
		if (!groups) {
			Require(bands.groupsPerRow == 0 && bands.rows == 0);
			return;
		}
		Require(bands.groupsPerRow != 0 && bands.rows != 0);
		Require(launched - groups < bands.rows);
		if (groups <= 65535)
			Require(bands.rows == 1 && launched == groups);
	}

	void CheckExteriorBands()
	{
		for (const uint32_t width : { 1u, 7u, 8u, 17u, 63u, 128u })
			for (const uint32_t height : { 1u, 5u, 8u, 19u, 64u })
				for (const FoveatedRegionPlan::Rect hole : {
						 FoveatedRegionPlan::Rect{ 0, 0, width, height },
						 FoveatedRegionPlan::Rect{ width / 4, height / 4, std::max(width / 4 + 1, width * 3 / 4), std::max(height / 4 + 1, height * 3 / 4) },
						 FoveatedRegionPlan::Rect{ 0, 0, 1, 1 },
						 FoveatedRegionPlan::Rect{ width - 1, height - 1, width, height } }) {
					const auto bands = FoveatedExterior::Bands::Build(width, height, hole);
					std::vector<uint8_t> writes(width * height, 0);
					for (uint32_t group = 0; group < bands.GroupCount(); ++group) {
						const uint32_t band = (group >= bands.groupEnds[0]) + (group >= bands.groupEnds[1]) + (group >= bands.groupEnds[2]);
						const auto& rect = bands.rectangles[band];
						const auto first = band ? bands.groupEnds[band - 1] : 0u;
						const auto columns = (rect[2] + 7u) / 8u;
						Require(columns != 0);
						for (uint32_t ly = 0; ly < 8; ++ly)
							for (uint32_t lx = 0; lx < 8; ++lx) {
								const uint32_t x = ((group - first) % columns) * 8 + lx;
								const uint32_t y = ((group - first) / columns) * 8 + ly;
								if (x >= rect[2] || y >= rect[3])
									continue;
								Require(rect[0] + x < width && rect[1] + y < height);
								++writes[(rect[1] + y) * width + rect[0] + x];
							}
					}
					for (uint32_t y = 0; y < height; ++y)
						for (uint32_t x = 0; x < width; ++x)
							Require(writes[y * width + x] == (x < hole.minX || x >= hole.maxX || y < hole.minY || y >= hole.maxY));
					CheckExteriorDispatchSize(bands);
				}
		const auto nearFull = FoveatedRegionPlan::Build(1032, 1032, 2064, 2064, true,
			.25f, 0.0f, 1.0f, {}, 0, .99f);
		Require(nearFull.IsValid());
		const auto narrowExterior = FoveatedExterior::Bands::Build(2064, 2064, nearFull.eyes[0].peripheryTAAOuterOutput);
		Require(narrowExterior.GroupCount() == 1028);
		CheckExteriorDispatchSize(narrowExterior);
		const auto singleRowLimit = FoveatedExterior::Bands::Build(2040, 2057, { 0, 0, 2040, 1 });
		const auto twoRows = FoveatedExterior::Bands::Build(2048, 2049, { 0, 0, 2048, 1 });
		const auto paddedRows = FoveatedExterior::Bands::Build(2048, 2049, { 0, 0, 2047, 1 });
		Require(singleRowLimit.GroupCount() == 65535 && twoRows.GroupCount() == 65536 && paddedRows.GroupCount() == 65537);
		for (const auto& bands : { singleRowLimit, twoRows, paddedRows })
			CheckExteriorDispatchSize(bands);
		const auto large = FoveatedExterior::Bands::Build(16384, 16384, { 8192, 8192, 8193, 8193 });
		Require(large.GroupCount() > 65535 && large.rows == 65);
		CheckExteriorDispatchSize(large);
		const auto maximum = FoveatedExterior::Bands::Build(16384, 16384, { 1, 1, 2, 16383 });
		Require(maximum.GroupCount() == 4200448 && maximum.rows == 65);
		CheckExteriorDispatchSize(maximum);
		Require(FoveatedExterior::Bands::Build(0, 5, {}).GroupCount() == 0);
		Require(FoveatedExterior::Bands::Build(16385, 5, { 0, 0, 1, 1 }).GroupCount() == 0);
		Require(FoveatedExterior::Bands::Build(8, 8, { 7, 7, 9, 9 }).GroupCount() == 0);
		CheckRectangularExteriorSupport();
	}

	void CheckHardBoundaryFilterMargins()
	{
		const std::array<float2, 2> offsets{ float2{}, float2{ -0.25f, 0.25f } };
		const auto fov = FoveatedRegionPlan::Build(
			512u, 512u, 1024u, 1024u, true, 0.5f, 0.0f, 1.0f, offsets);
		const auto taa = FoveatedRegionPlan::Build(
			512u, 512u, 1024u, 1024u, true, 0.25f, 0.05f, 1.0f, offsets, 0u, 0.5f);
		Require(fov.IsValid() && taa.IsValid());
		Require(Equal(fov.eyes[0].output, { 256u, 256u, 768u, 768u }));
		Require(Equal(fov.eyes[1].output, { 0u, 512u, 512u, 1024u }));
		Require(Equal(taa.eyes[0].peripheryTAAHistoryOutput, { 254u, 254u, 770u, 770u }));
		Require(Equal(taa.eyes[1].peripheryTAAHistoryOutput, { 0u, 510u, 514u, 1024u }));
		Require(Equal(taa.eyes[0].peripheryTAAOuterInput, { 126u, 126u, 386u, 386u }));
		Require(Equal(taa.eyes[1].peripheryTAAOuterInput, { 0u, 254u, 258u, 512u }));
		for (std::size_t eye = 0; eye < fov.eyes.size(); ++eye) {
			Require(Equal(fov.eyes[eye].output, taa.eyes[eye].peripheryTAAOuterOutput));
			Require(Contains(taa.eyes[eye].peripheryTAAOuterOutput, taa.eyes[eye].output));
			Require(Equal(taa.eyes[eye].encodeInput, taa.eyes[eye].peripheryTAAOuterInput));
			for (const auto* region : { &fov.eyes[eye], &taa.eyes[eye] }) {
				Require(region->centerUnderlayHoleOutput.IsValid());
				Require(region->centerUnderlayHoleOutput.minX == region->centerInteriorOutput.minX + 2u);
				Require(region->centerUnderlayHoleOutput.minY == region->centerInteriorOutput.minY + 2u);
				Require(region->centerUnderlayHoleOutput.maxX + 2u == region->centerInteriorOutput.maxX);
				Require(region->centerUnderlayHoleOutput.maxY + 2u == region->centerInteriorOutput.maxY);
			}
		}

		const auto tiny = FoveatedRegionPlan::Build(
			3u, 2u, 9u, 5u, true, 0.25f, 0.05f, 1.0f, offsets, 0u, 0.5f);
		Require(tiny.IsValid());
		for (const auto& eye : tiny.eyes) {
			Require(eye.peripheryTAAHistoryOutput.CoversExtent(9u, 5u));
			Require(eye.peripheryTAAOuterInput.CoversExtent(3u, 2u));
			Require(eye.encodeInput.CoversExtent(3u, 2u));
			Require(!eye.centerUnderlayHoleOutput.IsValid());
		}
	}

	void CheckProtectedExteriorFootprints()
	{
		using namespace FoveatedExterior;
		const Mask baseline{ 0.5f, 0.0f, 1.0f, {} };
		Require(baseline.IsValid() && !Mask{}.IsValid());
		Require(!RectIsOutsideProtectedMask(97u, 63u, 98u, 64u, 128u, 128u, baseline));
		Require(RectIsOutsideProtectedMask(98u, 63u, 99u, 64u, 128u, 128u, baseline));
		Require(!RectIsOutsideProtectedMask(98u, 63u, 99u, 64u, 128u, 128u, baseline,
			kOutputSupportPadding + kSharpeningInputPadding));
		for (unsigned field = 0; field < 5; ++field) {
			auto invalid = baseline;
			const std::array fields{ &invalid.scale, &invalid.feather, &invalid.horizontalScale, &invalid.offset.x, &invalid.offset.y };
			*fields[field] = std::numeric_limits<float>::quiet_NaN();
			Require(!invalid.IsValid() && !RectIsOutsideProtectedMask(0u, 0u, 1u, 1u, 128u, 128u, invalid));
		}
		Require(!RectIsOutsideProtectedMask(0u, 0u, 1u, 1u, 0u, 128u, baseline));
		Require(!RectIsOutsideProtectedMask(0u, 0u, 0u, 1u, 128u, 128u, baseline));
		Require(!RectIsOutsideProtectedMask(0u, 0u, 129u, 1u, 128u, 128u, baseline));

		struct Case
		{
			uint32_t width, height;
			Mask mask;
		};
		for (const auto& test : {
				 Case{ 31u, 23u, { 0.25f, 0.0f, 1.0f, {} } },
				 Case{ 127u, 95u, { 0.6f, 0.0f, 1.2f, { -0.3f, 0.3f } } },
				 Case{ 193u, 129u, { 0.98f, 0.0f, 2.0f, { 0.3f, -0.3f } } },
				 Case{ 65u, 73u, { 0.4f, 0.05f, 1.5f, { 0.14f, -0.12f } } },
				 Case{ 17u, 11u, { 0.6f, 0.00005f, 1.0f, { 0.3f, 0.3f } } },
				 Case{ 3u, 2u, { 0.25f, 0.0f, 1.0f, {} } } }) {
			const auto& mask = test.mask;
			const float support = 1.0f + (mask.feather <= 0.0f ? 0.0f :
				std::max(mask.feather, FoveatedCommon::kMinimumFeather) / (mask.scale * 0.5f));
			for (uint32_t y = 0; y < test.height; ++y)
				for (uint32_t x = 0; x < test.width; ++x) {
					const bool outside = RectIsOutsideProtectedMask(x, y, x + 1u, y + 1u, test.width, test.height, mask);
					const bool outsideSharpening = RectIsOutsideProtectedMask(x, y, x + 1u, y + 1u, test.width, test.height, mask,
						kOutputSupportPadding + kSharpeningInputPadding);
					Require(!outsideSharpening || outside);
					const float2 uv{ (x + 0.5f) / test.width, (y + 0.5f) / test.height };
					for (uint32_t padding : { kOutputSupportPadding, kOutputSupportPadding + kSharpeningInputPadding }) {
						const bool shaderOutside = ExteriorShaderPolicyTest::FoveatedOutsideProtectedSupport(uv, uv,
							mask.scale, mask.feather, mask.horizontalScale, mask.offset,
							{ static_cast<float>(padding) / test.width, static_cast<float>(padding) / test.height });
						Require(shaderOutside == RectIsOutsideProtectedMask(x, y, x + 1u, y + 1u, test.width, test.height, mask, padding));
					}
					if (!outside)
						for (int dy = -static_cast<int>(kSharpeningInputPadding); dy <= static_cast<int>(kSharpeningInputPadding); ++dy)
							for (int dx = -static_cast<int>(kSharpeningInputPadding); dx <= static_cast<int>(kSharpeningInputPadding); ++dx) {
								const auto sampleX = static_cast<uint32_t>(std::clamp(static_cast<int>(x) + dx, 0, static_cast<int>(test.width) - 1));
								const auto sampleY = static_cast<uint32_t>(std::clamp(static_cast<int>(y) + dy, 0, static_cast<int>(test.height) - 1));
								Require(!RectIsOutsideProtectedMask(sampleX, sampleY, sampleX + 1u, sampleY + 1u,
									test.width, test.height, mask, kOutputSupportPadding + kSharpeningInputPadding));
							}
					const float distance = FoveatedCommon::MaskDistanceUV((x + 0.5f) / test.width, (y + 0.5f) / test.height,
						mask.scale, mask.horizontalScale, mask.offset.x, mask.offset.y);
					if (distance > support)
						continue;
					for (uint32_t padding : { kOutputSupportPadding, kOutputSupportPadding + kSharpeningInputPadding })
						for (int dy = -static_cast<int>(padding); dy <= static_cast<int>(padding); ++dy)
							for (int dx = -static_cast<int>(padding); dx <= static_cast<int>(padding); ++dx) {
								const auto sampleX = static_cast<uint32_t>(std::clamp(static_cast<int>(x) + dx, 0, static_cast<int>(test.width) - 1));
								const auto sampleY = static_cast<uint32_t>(std::clamp(static_cast<int>(y) + dy, 0, static_cast<int>(test.height) - 1));
								Require(!RectIsOutsideProtectedMask(sampleX, sampleY, sampleX + 1u, sampleY + 1u,
									test.width, test.height, mask, padding));
							}
				}
		}
	}

	void CheckPeripheryHistoryRoundingReserve()
	{
		using namespace FoveatedExterior;
		constexpr uint32_t historyPadding = FoveatedRegionPlan::kDefaultPeripheryHistoryPadding;
		constexpr uint32_t maximum = std::numeric_limits<uint32_t>::max();
		Require(HistorySupportPadding(0u, historyPadding) == 3u);
		Require(HistorySupportPadding(2u, historyPadding) == 3u);
		Require(HistorySupportPadding(3u, historyPadding) == 4u);
		Require(HistorySupportPadding(maximum, historyPadding) == maximum);

		constexpr uint32_t width = 5864u, height = 12056u;
		constexpr uint32_t tileX = 3328u, tileY = 6160u;
		const Mask mask{ 0.387383371591568f, 0.0f, 1.0948255062103271f,
			{ 0.01147895585745573f, 0.20521551370620728f } };
		const float2 historyUV{ 0.5672749280929565f, 0.5117368698120117f };
		const float shaderDistance = ExteriorShaderPolicyTest::FoveatedComputeMaskDistance(historyUV,
			mask.scale, mask.horizontalScale, mask.offset);
		Require(shaderDistance <= 1.0f + 1e-4f);
		Require(ExteriorShaderPolicyTest::FoveatedComputeCenterBlendWeight(historyUV,
			0.25f, 0.01f, mask.horizontalScale, mask.offset) < 1.0f);
		const auto plan = FoveatedRegionPlan::Build(width, height, width, height, true,
			0.25f, 0.01f, mask.horizontalScale, { mask.offset, mask.offset }, 0u, mask.scale);
		const auto& historyRect = plan.eyes[0].peripheryTAAHistoryOutput;
		const float historyX = historyUV.x * width;
		const float historyY = historyUV.y * height;
		Require(historyX >= historyRect.minX && historyX < historyRect.maxX &&
			historyY >= historyRect.minY && historyY < historyRect.maxY);
		const auto tapX = static_cast<uint32_t>(std::floor(historyX - 0.5f)) + 2u;
		const auto tapY = static_cast<uint32_t>(std::floor(historyY - 0.5f)) - 1u;
		Require(tapX >= tileX && tapX < tileX + 8u && tapY >= tileY && tapY < tileY + 8u);
		// Float rounding can admit a 4x4 tap into a tile rejected by the exact two-pixel CPU guard.
		Require(RectIsOutsideProtectedMask(tileX, tileY, tileX + 8u, tileY + 8u,
			width, height, mask, historyPadding));
		for (const uint32_t requestedPadding : { 2u, 3u }) {
			const uint32_t padding = HistorySupportPadding(requestedPadding, historyPadding);
			const float2 invDim{ 1.0f / width, 1.0f / height };
			const float2 minUV{ (tileX + 0.5f) * invDim.x, (tileY + 0.5f) * invDim.y };
			const float2 maxUV{ (tileX + 7.5f) * invDim.x, (tileY + 7.5f) * invDim.y };
			Require(!RectIsOutsideProtectedMask(tileX, tileY, tileX + 8u, tileY + 8u,
				width, height, mask, padding));
			Require(!ExteriorShaderPolicyTest::FoveatedOutsideProtectedSupport(minUV, maxUV,
				mask.scale, mask.feather, mask.horizontalScale, mask.offset,
				{ padding * invDim.x, padding * invDim.y }));
		}
	}

	void CheckPeripheryHistoryFootprint()
	{
		// Every accepted subpixel history lookup must keep its complete 4x4 footprint.
		const std::array<FoveatedExterior::Mask, 5> masks{
			FoveatedExterior::Mask{ 0.25f, 0.0f, 1.0f, {} },
			FoveatedExterior::Mask{ 0.50f, 0.0f, 1.35f, { -0.123f, 0.071f } },
			FoveatedExterior::Mask{ 0.80f, 0.0f, 2.0f, { 0.30f, -0.30f } },
			FoveatedExterior::Mask{ 0.80f, 0.0f, 1.0f, { -0.30f, 0.30f } },
			FoveatedExterior::Mask{ 1.0f, 0.0f, 1.0f, {} }
		};
		uint32_t rejectedTiles = 0;
		for (const auto& [width, height] : std::array<std::array<uint32_t, 2>, 3>{ { { 9u, 5u }, { 127u, 95u }, { 256u, 192u } } }) {
			for (const auto& mask : masks) {
				// Offset grids exercise rectangular fallback bands as well as cached aligned tiles.
				for (const uint32_t origin : { 0u, 3u, 7u }) {
					const uint32_t padding = FoveatedExterior::HistorySupportPadding(origin == 3u ? 3u : 2u,
						FoveatedRegionPlan::kDefaultPeripheryHistoryPadding);
					std::vector<bool> rejected(width * height, false);
					for (uint32_t y = origin; y < height; y += 8u) {
						for (uint32_t x = origin; x < width; x += 8u) {
							const uint32_t maxX = std::min(x + 8u, width);
							const uint32_t maxY = std::min(y + 8u, height);
							if (!FoveatedExterior::RectIsOutsideProtectedMask(x, y, maxX, maxY, width, height, mask, padding))
								continue;
							++rejectedTiles;
							for (uint32_t py = y; py < maxY; ++py) {
								for (uint32_t px = x; px < maxX; ++px)
									rejected[py * width + px] = true;
							}
						}
					}
					for (uint32_t y = 0; y < height; ++y) {
						for (uint32_t x = 0; x < width; ++x) {
							for (const float phase : { 0.0f, 0.499f, 0.5f, 0.999f }) {
								const float historyX = static_cast<float>(x) + phase;
								const float historyY = static_cast<float>(y) + (1.0f - phase);
								if (historyY >= static_cast<float>(height) ||
									FoveatedCommon::MaskDistanceUV(historyX / width, historyY / height,
										mask.scale, mask.horizontalScale, mask.offset.x, mask.offset.y) > 1.0f + 1e-4f)
									continue;
								const int baseX = static_cast<int>(std::floor(historyX - 0.5f));
								const int baseY = static_cast<int>(std::floor(historyY - 0.5f));
								for (int dy = -1; dy <= 2; ++dy) {
									for (int dx = -1; dx <= 2; ++dx) {
										const auto tapX = static_cast<uint32_t>(std::clamp(baseX + dx, 0, static_cast<int>(width) - 1));
										const auto tapY = static_cast<uint32_t>(std::clamp(baseY + dy, 0, static_cast<int>(height) - 1));
										Require(!rejected[tapY * width + tapX]);
									}
								}
								const auto auxX = std::min(static_cast<uint32_t>(historyX), width - 1u);
								const auto auxY = std::min(static_cast<uint32_t>(historyY), height - 1u);
								Require(!rejected[auxY * width + auxX]);
							}
						}
					}
				}
			}
		}
		Require(rejectedTiles > 0);
	}
}

int main()
{
	CheckHardBoundaryFilterMargins();
	CheckExteriorBands();
	CheckProtectedExteriorFootprints();
	CheckPeripheryHistoryRoundingReserve();
	CheckPeripheryHistoryFootprint();
	Require(FoveatedRegionPlan::Rect{ 0u, 0u, 9u, 5u }.CoversExtent(9u, 5u));
	Require(!FoveatedRegionPlan::Rect{}.CoversExtent(0u, 0u));
	Require(!FoveatedRegionPlan::Rect{ 1u, 0u, 9u, 5u }.CoversExtent(9u, 5u));
	Require(!FoveatedRegionPlan::Rect{ 0u, 1u, 9u, 5u }.CoversExtent(9u, 5u));
	Require(!FoveatedRegionPlan::Rect{ 0u, 0u, 8u, 5u }.CoversExtent(9u, 5u));
	Require(!FoveatedRegionPlan::Rect{ 0u, 0u, 9u, 4u }.CoversExtent(9u, 5u));
	Require(!FoveatedRegionPlan::Rect{ 0u, 0u, 10u, 5u }.CoversExtent(9u, 5u));
	const auto fullImage = FoveatedRegionPlan::Build(9u, 5u, 17u, 11u, true,
		1.0f, 0.0f, 1.0f, {});
	Require(fullImage.IsValid());
	for (const auto& eye : fullImage.eyes) {
		Require(eye.output.CoversExtent(17u, 11u));
	}
	const std::array<float2, 2> offsets{
		float2{ -0.04f, 0.02f },
		float2{ 0.04f, 0.02f }
	};
	const auto baseline = FoveatedRegionPlan::Build(
		960u, 1080u, 1920u, 2160u, true,
		0.60f, 0.05f, 1.20f, offsets);
	Require(baseline.IsValid());
	for (const auto& eye : baseline.eyes) {
		Require(!eye.output.CoversExtent(1920u, 2160u));
		Require(Contains(eye.output, eye.centerInteriorOutput));
		Require(Contains(eye.centerInteriorOutput, eye.centerUnderlayHoleOutput));
		Require(Equal(eye.input, eye.encodeInput));
		const auto expected = FoveatedCommon::BuildCenteredDispatchBounds(
			0u, 1920u, 2160u, 0.60f, eye.centerOffset.x, eye.centerOffset.y, 0.05f, 1.20f);
		Require(Equal(eye.output, { static_cast<uint32_t>(expected.minX),
									  static_cast<uint32_t>(expected.minY), static_cast<uint32_t>(expected.maxX),
									  static_cast<uint32_t>(expected.maxY) }));
	}

	for (const uint32_t width : { 17u, 127u, 513u, 2064u }) {
		const uint32_t height = width * 3u / 4u + 1u;
		for (const float scale : { 0.25f, 0.6f, 0.99f })
			for (const float horizontal : { 0.5f, 1.0f, 2.0f })
				for (const float offset : { -0.3f, 0.0f, 0.3f })
					for (const float feather : { 0.0f, 0.05f, 0.15f }) {
						const auto plan = FoveatedRegionPlan::Build(width, height, width, height, true,
							scale, feather, horizontal, { float2{ offset, -offset }, float2{ -offset, offset } });
						for (const auto& eye : plan.eyes) {
							const auto& hole = eye.centerUnderlayHoleOutput;
							if (!hole.IsValid())
								continue;
							Require(Contains(eye.output, hole));
							for (const auto x : { hole.minX, hole.maxX - 1u })
								for (const auto y : { hole.minY, hole.maxY - 1u })
									Require(ExteriorShaderPolicyTest::FoveatedComputeCenterBlendWeight(
												{ (x + .5f) / width, (y + .5f) / height }, plan.centerScale,
												plan.centerFeather, plan.centerHorizontalScale, eye.centerOffset) == 1.0f);
						}
					}
	}

	const auto narrowFeather = FoveatedRegionPlan::Build(
		960u, 1080u, 1920u, 2160u, true,
		0.60f, 0.02f, 1.20f, offsets);
	const auto wideFeather = FoveatedRegionPlan::Build(
		960u, 1080u, 1920u, 2160u, true,
		0.60f, 0.08f, 1.20f, offsets);
	Require(narrowFeather.IsValid());
	Require(wideFeather.IsValid());
	for (std::size_t eyeIndex = 0; eyeIndex < wideFeather.eyes.size(); ++eyeIndex) {
		const auto& narrowEye = narrowFeather.eyes[eyeIndex];
		const auto& wideEye = wideFeather.eyes[eyeIndex];
		Require(Contains(wideEye.output, narrowEye.output));
		Require(!Equal(wideEye.output, narrowEye.output));
	}

	const auto edgeClamped = FoveatedRegionPlan::Build(
		960u, 1080u, 1920u, 2160u, false,
		0.60f, 0.05f, 1.0f,
		{ float2{ -0.30f, -0.30f }, float2{} },
		0u, 0.0f);
	Require(edgeClamped.IsValid());
	const auto& edgeEye = edgeClamped.eyes[0];
	Require(edgeEye.output.minX == 0u);
	Require(edgeEye.output.minY == 0u);
	Require(edgeEye.input.minX == 0u && edgeEye.input.minY == 0u);
	const auto taa = FoveatedRegionPlan::Build(
		960u, 1080u, 1920u, 2160u, true, 0.35f, 0.05f, 1.20f, offsets, 0u, 0.80f);
	Require(taa.IsValid());
	for (const auto& eye : taa.eyes) {
		Require(Contains(eye.peripheryTAAOuterOutput, eye.output));
		Require(Contains(eye.peripheryTAAHistoryOutput, eye.peripheryTAAOuterOutput));
		Require(Contains(eye.encodeInput, eye.input));
		Require(Contains(eye.encodeInput, eye.peripheryTAAOuterInput));
	}
	return 0;
}
