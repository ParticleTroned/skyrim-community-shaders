#include "Features/TerrainTessellation/TerrainTessellationCullingPolicy.h"
#include "Features/TerrainTessellation/TerrainTessellationMaterialPolicy.h"

#include <chrono>
#include <cstdio>
#include <limits>
#include <random>
#include <stdexcept>

namespace
{
	using namespace TerrainTessellationCulling;

	void Require(bool condition, const char* reason)
	{
		if (!condition)
			throw std::runtime_error(reason);
	}

	bool UniformWorthwhile(float pixels, float layers, uint32_t factor, uint32_t passes, uint32_t eyes,
		bool variation, bool aggressive, bool retained)
	{
		const double vertices = 384.0 * (factor + 1) * (factor + 1);
		return TerrainTessellationMaterialPolicy::Worthwhile(pixels, layers, { vertices, vertices }, { passes }, eyes, variation, aggressive, retained);
	}

	void TestMaterialWork()
	{
		namespace Work = TerrainTessellationMaterialWork;
		Work::Regions regions;
		for (uint32_t vertex = 0; vertex < TerrainTessellationSurface::VertexCount; ++vertex)
			Require(Work::AddVertex(regions, vertex, vertex == 4 + 4 * 17 ? 2 : 1, 0), "Valid material corner rejected");
		for (uint32_t region = 0; region < regions.size(); ++region)
			Require(regions[region].layers == (region == 0 || region == 1 || region == 4 || region == 5 ? 3u : 1u),
				"Shared native corners must contribute to every neighbouring detail region");
		Work::Detail detail;
		detail.bounds = { 0, 0, 2048, 2048 };
		detail.eye = { 1024, 1024, 32 };
		detail.pixelScale = 4096;
		detail.potential[0] = detail.potential[1] = 32;
		const auto near = Work::Estimate(regions, detail);
		Require(near.camera == 384 * 81 && near.shadow == near.camera, "Full-detail work must preserve the measured uniform calibration");
		detail.eye[2] = 12000;
		const auto far = Work::Estimate(regions, detail);
		Require(far.camera == 384 * 9 && far.camera < near.camera, "Distant selective material detail must reduce estimated work");
		Require(!TerrainTessellationMaterialPolicy::Worthwhile(400000, 6, near, { 6 }, 2, true, false, false) &&
					TerrainTessellationMaterialPolicy::Worthwhile(400000, 6, far, { 6 }, 2, true, false, false),
			"Selective work must change automatic admission without relaxing its calibrated margin");
		detail.smoothingMaximum = 3;
		detail.shadowMaximum = 1;
		const auto capped = Work::Estimate(regions, detail);
		Require(capped.camera == 384 * 16 && capped.shadow == 384 * 4, "Smoothing must bound camera cost while shadow caps affect only shadow cost");
		Require(TerrainTessellationMaterialPolicy::Worthwhile(400000, 6, { near.camera, capped.shadow }, { 6, 6, 2, 5 }, 2, true, false, false),
			"Observed capped mono shadows must receive credit independently of stereo camera work");
		Work::Passes passes;
		passes.Begin();
		passes.Record(false, 2);
		passes.Begin();
		passes.Record(true, 1);
		Require(Work::InstanceWork(capped, passes, 2) == 2 * capped.camera + capped.shadow,
			"Stereo camera and mono shadow draws must retain their own instance and subdivision costs");
		passes.Begin();
		Require(Work::InstanceWork(capped, passes, 2) == 4 * capped.camera + capped.shadow, "Unobserved passes must retain stereo camera reserve");
		passes.Record(true, 1);
		passes.Record(true, 1);
		Require(passes.observed == 3 && passes.shadowInstances == 3, "Repeated draws must count instances without inventing passes");
		passes.Record(false, 0);
		Require(!std::isfinite(Work::InstanceWork(capped, passes, 2)), "Invalid draw counts must fail closed");
		detail.potential = {};
		detail.smoothingMaximum = 1;
		Require(Work::Estimate(regions, detail).camera == 384 * 4, "Inactive material regions must retain only native-density work");
		detail.potential[0] = 32;
		detail.playerRange = detail.previousPlayerRange = { -10000, 0, 0, 10 };
		Require(Work::Estimate(regions, detail).camera == 384 * 4, "Out-of-range regions must retain native-density work");
		detail.pixelScale = std::numeric_limits<float>::quiet_NaN();
		Require(!std::isfinite(Work::Estimate(regions, detail).camera), "Invalid detail inputs must fail closed");
		Require(!Work::AddVertex(regions, 289, 1, 0) && !Work::AddVertex(regions, 0, 64, 0) &&
					!Work::AddVertex(regions, 0, 1, std::numeric_limits<float>::quiet_NaN()),
			"Invalid cached material corners must be rejected");
		std::mt19937 random(4832);
		for (uint32_t trial = 0; trial < 512; ++trial) {
			detail = {};
			detail.bounds = { 0, 0, 2048, 2048 };
			detail.origin = { trial & 1 ? 2000000.0f : 0.0f, -2000000, 1000 };
			detail.eye = { detail.origin[0] + float(random() % 6000), detail.origin[1] + float(random() % 6000), 1000 + float(random() % 8000) };
			detail.pixelScale = 256 + float(random() % 4096);
			detail.errorPixels = .125f * float(1 + random() % 64);
			detail.materialMaximum = 4 + random() % 13;
			detail.smoothingMaximum = 1 + random() % 16;
			detail.shadowMaximum = 1 + random() % 16;
			detail.potential[0] = float(random() % 33);
			detail.potential[1] = float(random() % 33);
			const auto bounded = Work::Estimate(regions, detail);
			Work::Vertices exhaustive;
			for (uint32_t y = 0; y < 16; ++y)
				for (uint32_t x = 0; x < 16; ++x) {
					float potential = detail.potential[0];
					if ((x == 3 || x == 4) && (y == 3 || y == 4))
						potential = std::max(potential, detail.potential[1]);
					float camera = float(detail.smoothingMaximum), shadow = float(std::min(detail.smoothingMaximum, detail.shadowMaximum));
					for (const auto offset : { std::array<float, 2>{ 0, 64 }, { 64, 0 }, { 128, 64 }, { 64, 128 }, { 64, 64 } }) {
						const float dx = detail.eye[0] - (detail.origin[0] + x * 128 + offset[0]);
						const float dy = detail.eye[1] - (detail.origin[1] + y * 128 + offset[1]);
						const float dz = detail.eye[2] - detail.origin[2];
						const float pixels = detail.pixelScale / std::max(32.0f, std::sqrt(dx * dx + dy * dy + dz * dz));
						camera = std::max(camera, TerrainMaterialSubdivision::Factor(float(detail.materialMaximum), 128, pixels, detail.errorPixels, potential));
						shadow = std::max(shadow, TerrainMaterialSubdivision::Factor(float(std::min(detail.materialMaximum, detail.shadowMaximum)), 128, pixels, detail.errorPixels, potential));
					}
					exhaustive.camera += 1.5 * (camera + 1) * (camera + 1);
					exhaustive.shadow += 1.5 * (shadow + 1) * (shadow + 1);
				}
			if (!(bounded.camera >= exhaustive.camera && bounded.shadow >= exhaustive.shadow))
				std::fprintf(stderr, "Trial %u: bounded %.1f/%.1f, exhaustive %.1f/%.1f, caps %u/%u/%u\n", trial,
					bounded.camera, bounded.shadow, exhaustive.camera, exhaustive.shadow, detail.materialMaximum, detail.smoothingMaximum, detail.shadowMaximum);
			Require(bounded.camera >= exhaustive.camera && bounded.shadow >= exhaustive.shadow,
				"Cached regions must bound every native patch's camera and capped-shadow subdivision work");
		}
		std::printf("512 randomized detail estimates bounded all 256 patches in camera and shadow passes.\n");

		detail = {};
		detail.bounds = { 0, 0, 2048, 2048 };
		detail.eye = { 1024, 1024, 32 };
		detail.pixelScale = 1484;
		detail.potential[0] = 6.4f;
		detail.smoothingMaximum = 3;
		detail.shadowMaximum = 2;
		double checksum = 0;
		constexpr uint32_t iterations = 100000;
		const auto start = std::chrono::steady_clock::now();
		for (uint32_t iteration = 0; iteration < iterations; ++iteration) {
			detail.eye[0] = float(iteration % 4096);
			const auto estimate = Work::Estimate(regions, detail);
			checksum += estimate.camera + estimate.shadow;
		}
		const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / iterations;
		std::printf("Selective material work with shadow cap: %.1f ns/chunk (checksum %.1f).\n", ns, checksum);
	}

	Source Camera(float shift = 0)
	{
		Source result;
		result.eyes = 2;
		result.depth[0] = result.depth[1] = { 0, 0, 1, 0 };
		for (auto& matrix : result.projection)
			matrix = { 1.0f / 1024, 0, 0, shift, 0, 1.0f / 1024, 0, 0, 0, 0, .001f, 0, 0, 0, 0, 1 };
		return result;
	}

	float Oracle(const View& view, const Point& center, const Point& extent, bool aggressive)
	{
		uint32_t hidden = 0, monoHidden = 0;
		for (uint32_t y = 0; y < 16; ++y)
			for (uint32_t x = 0; x < 16; ++x) {
				std::array<bool, 2> outside{};
				for (uint32_t eye = 0; eye < view.eyes; ++eye)
					for (const auto& plane : view.sides[eye]) {
						double distance = plane[3];
						const Point position{ center[0] - 960 + x * 128, center[1] - 960 + y * 128, center[2] };
						const Point radius{ 65, 65, extent[2] };
						for (size_t axis = 0; axis < 3; ++axis)
							distance += double(plane[axis]) * (position[axis] - view.cameraOrigin[eye][axis]) + std::abs(double(plane[axis])) * radius[axis];
						outside[eye] = outside[eye] || distance < 0;
					}
				hidden += aggressive ? outside[0] + (view.eyes == 2 && outside[1]) : outside[0] && (view.eyes == 1 || outside[1]);
				monoHidden += outside[0];
			}
		const float stereoFraction = float(hidden) / (256 * (aggressive ? view.eyes : 1));
		return aggressive ? std::min(stereoFraction, float(monoHidden) / 256) : stereoFraction;
	}
}

int main()
{
	try {
		TestMaterialWork();
		{
			namespace Material = TerrainTessellationMaterialPolicy;
			auto source = Camera();
			auto view = Prepare(source);
			const Point materialCenter{ 0, 0, 100 }, materialExtent{ 1024, 1024, 64 }, player{};
			const float fullPixels = Material::PixelCoverage(source, view, materialCenter, materialExtent, 2048, 1024, player, 0, true);
			const float interiorPixels = Material::PixelCoverage(source, view, materialCenter, materialExtent, 2048, 1024, player, 0, false);
			Require(std::abs(fullPixels - 2048 * 1024) < 1 && std::abs(interiorPixels / fullPixels - .765625f) < 1e-5f,
				"Material policy must price stereo pixels once and exclude conservative border fades");
			Require(Material::PixelCoverage(source, view, materialCenter, materialExtent, 2048, 1024, { 9000, 0, 0 }, 100, false) == 0,
				"Material policy counted pixels outside the full-coverage range");
			const float rangedPixels = Material::PixelCoverage(source, view, materialCenter, materialExtent, 2048, 1024, player, 512, false);
			Require(rangedPixels > 0 && rangedPixels < interiorPixels * .3f, "Material range clipping failed to reduce the benefit");
			auto shifted = Camera(3);
			Require(Material::PixelCoverage(shifted, Prepare(shifted), materialCenter, materialExtent, 2048, 1024, player, 0, true) == 0,
				"Offscreen material chunks must retain native parallax");
			Require(Material::PixelCoverage(source, {}, materialCenter, materialExtent, 2048, 1024, player, 0, true) == 0,
				"Unusable camera data must not enable material replacement");

			auto translated = source;
			translated.cameraOrigin[0] = translated.cameraOrigin[1] = { 2000000, -2000000, 10000 };
			Require(Material::PixelCoverage(translated, Prepare(translated), { 2000000, -2000000, 10100 }, materialExtent, 2048, 1024, player, 0, true) == fullPixels,
				"Camera-relative material coverage lost precision at large world origins");
			auto perspective = source;
			for (auto& projection : perspective.projection)
				projection = { 1.0f / 1024, 0, 0, 0, 0, 1.0f / 1024, 0, 0, 0, 0, .001f, 0, 1.0f / 2048, 0, 0, .25f };
			const float crossingPixels = Material::PixelCoverage(perspective, Prepare(perspective), materialCenter, materialExtent, 2048, 1024, player, 0, true);
			Require(crossingPixels > 0 && crossingPixels <= fullPixels, "Near/eye-plane crossing must yield bounded projected coverage");
			Require(Material::PixelCoverage(source, view, { 0, 0, -100 }, materialExtent, 2048, 1024, player, 0, true) == 0,
				"Behind-near-plane geometry must not claim pixel savings");
			auto distant = source;
			distant.depth[0] = distant.depth[1] = { 0, 0, 1, 2048 };
			Require(Material::PixelCoverage(distant, Prepare(distant), materialCenter, materialExtent, 2048, 1024, player, 0, true) == 0,
				"Pixels with faded native POM must not be credited as full-quality savings");
			const float nan = std::numeric_limits<float>::quiet_NaN();
			Require(!UniformWorthwhile(nan, 6, 8, 1, 1, true, false, false) &&
						!UniformWorthwhile(1e8f, 6, 8, 65, 1, true, true, false),
				"Invalid or unbounded workload must fail closed");
			for (bool variation : { false, true })
				for (float layers : { 1.0f, 6.0f }) {
					Require(!UniformWorthwhile(65536 * .765625f, layers, 16, 1, 1, variation, false, false),
						"Automatic material selection enabled a measured losing low-coverage factor-16 case");
					Require(UniformWorthwhile(1048576 * .765625f, layers, 8, 1, 1, variation, false, false),
						"Automatic material policy suppressed a high-coverage winning case");
				}
			bool band = false;
			for (float pixels = 10000; pixels < 2000000; pixels += 1000) {
				const bool enter = UniformWorthwhile(pixels, 6, 8, 6, 1, true, false, false);
				const bool retain = UniformWorthwhile(pixels, 6, 8, 6, 1, true, false, true);
				Require(!enter || retain, "Material hysteresis thresholds are inverted");
				band |= retain && !enter;
			}
			Require(band, "Material policy has no hysteresis band");
			Require(UniformWorthwhile(800000, 6, 8, 1, 1, true, false, false) &&
						!UniformWorthwhile(800000, 6, 16, 32, 2, true, false, false),
				"Geometry-pass count must affect material profitability");
		}
		const Point center{}, extent{ 1024, 1024, 64 };
		for (bool aggressive : { false, true }) {
			Require(HiddenFraction(Prepare(Camera()), center, extent, aggressive) == 0, "A contained chunk must bypass patch tests");
			for (uint32_t columns = 0; columns <= 16; ++columns) {
				const auto view = Prepare(Camera(float(columns) / 8 + .002f));
				Require(HiddenFraction(view, center, extent, aggressive) == float(columns) / 16, "Aligned views must count whole columns");
			}
		}
		auto source = Camera(3);
		source.projection[1] = Camera().projection[1];
		Require(HiddenFraction(Prepare(source), center, extent, false) == 0, "Either-eye visibility must retain the conservative workload");
		Require(HiddenFraction(Prepare(source), center, extent, true) == .5f, "Aggressive estimates must count the hidden eye separately");
		std::swap(source.projection[0], source.projection[1]);
		Require(HiddenFraction(Prepare(source), center, extent, true) == 0, "A mono pass cannot claim savings from inactive eye one");
		source = Camera(1);
		source.projection[1] = Camera(-1).projection[1];
		Require(HiddenFraction(Prepare(source), center, extent, false) == 0, "Different hidden halves are not a shared hidden half");
		for (float invalid : { std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			source = Camera();
			source.projection[1][0] = invalid;
			Require(Prepare(source).eyes == 0, "Invalid projections must disable automatic culling");
			Require(HiddenFraction(Prepare(Camera()), { invalid, 0, 0 }, extent, false) == 0, "Invalid bounds must disable automatic culling");
		}
		Require(Prepare(Source{}).eyes == 0, "Uninitialized view must select off");
		Require(MinimumHiddenFraction(true, 1, true) == 1 && MinimumHiddenFraction(true, 2, true) == .375f &&
					MinimumHiddenFraction(true, 3, true) == .25f && MinimumHiddenFraction(true, 8, true) == .125f,
			"Fixed thresholds must follow measured subdivision work");
		Require(MinimumHiddenFraction(false, 8, true) == 1 && MinimumHiddenFraction(false, 16, true) == 1 &&
					MinimumHiddenFraction(true, 16, false) == 1 && MinimumHiddenFraction(false, 16, false) == 1,
			"Caps and partly native chunks must not be classified as high actual work");
		Require(MinimumHiddenFraction(true, 8, true, 8, true) == .125f &&
					MinimumHiddenFraction(true, 16, true, 8, true) == .125f,
			"Selective materials must retain fixed-work culling when smoothing dominates");
		Require(MinimumHiddenFraction(true, 3, true, 8, true) == 1 &&
					MinimumHiddenFraction(true, 8, true, 8, false) == 1 &&
					MinimumHiddenFraction(false, 8, true, 8, true) == 1,
			"Variable material work must not be priced as its subdivision cap");

		std::mt19937 random(3411);
		std::uniform_real_distribution<float> value(-1, 1);
		for (uint32_t trial = 0; trial < 4000; ++trial) {
			source = Camera();
			source.eyes = trial % 3 == 0 ? 1u : 2u;
			const Point location{ float(int(trial % 31) - 15) * 4096, float(int(trial % 29) - 14) * 4096, 200 };
			for (uint32_t eye = 0; eye < source.eyes; ++eye) {
				auto& matrix = source.projection[eye];
				matrix[0] = value(random) / 512;
				matrix[1] = value(random) / 512;
				matrix[2] = value(random) / 1024;
				matrix[3] = value(random) * 3;
				matrix[4] = value(random) / 512;
				matrix[5] = value(random) / 512;
				matrix[7] = value(random) * 3;
				matrix[14] = trial % 2 ? .001f : 0;
				source.cameraOrigin[eye] = { location[0] + value(random) * 32, location[1], location[2] };
			}
			const auto view = Prepare(source);
			for (bool aggressive : { false, true }) {
				const auto fraction = HiddenFraction(view, location, extent, aggressive);
				Require(fraction >= 0 && fraction <= 1 && fraction <= Oracle(view, location, extent, aggressive) + 1e-5f,
					"Automatic estimate overstated the number of completely hidden patches");
			}
		}

		auto materialSource = Camera();
		const auto materialView = Prepare(materialSource);
		double materialSum = 0;
		constexpr uint32_t materialIterations = 100000;
		const auto materialBegin = std::chrono::steady_clock::now();
		for (uint32_t index = 0; index < materialIterations; ++index)
			materialSum += TerrainTessellationMaterialPolicy::PixelCoverage(materialSource, materialView,
				{ float(index % 17), 0, 100 }, extent, 2048, 1024, { 0, 0, 0 }, 768, false);
		const auto materialNs = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - materialBegin).count() / materialIterations;
		std::printf("Material coverage with range clipping: %.1f ns/chunk (checksum %.1f).\n", materialNs, materialSum);
		std::array<View, 64> views;
		for (size_t i = 0; i < views.size(); ++i)
			views[i] = Prepare(Camera(float(i) / 24));
		double sum = 0;
		constexpr uint32_t iterations = 1000000;
		const auto begin = std::chrono::steady_clock::now();
		for (uint32_t i = 0; i < iterations; ++i)
			sum += HiddenFraction(views[i % views.size()], { float(i % 17), 0, 0 }, extent, false);
		const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count() / iterations;
		std::printf("8000 randomized mono/stereo estimates stayed within exhaustive 256-patch coverage.\nCPU uncached coverage estimate: %.1f ns/chunk (checksum %.1f).\n", ns, sum);
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
