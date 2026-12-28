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
}

int main()
{
	CheckHardBoundaryFilterMargins();
	CheckExteriorBands();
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
