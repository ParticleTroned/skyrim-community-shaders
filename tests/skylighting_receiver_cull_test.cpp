#include "skylighting_camera_projection_cases.h"
#include "skylighting_receiver_scene.h"
#include <chrono>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace SkylightingReceiverCulling;

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	// Independent oracle: ray/sphere intersection at all four bilinear depth texels.
	bool ReferenceContributes(const View& view, const Grid& grid, const Sphere& sphere, unsigned resolution)
	{
		for (unsigned z = grid.start; z < grid.start + grid.count; ++z)
			for (unsigned y = 0; y < grid.dimensions[1]; ++y)
				for (unsigned x = 0; x < grid.dimensions[0]; ++x) {
					const auto p = ProbePosition(grid, x, y, z);
					double px = view.matrix[3], py = view.matrix[7];
					for (unsigned axis = 0; axis < 3; ++axis) {
						px += static_cast<double>(view.matrix[axis]) * p[axis];
						py += static_cast<double>(view.matrix[4 + axis]) * p[axis];
					}
					if (std::abs(px) >= 1 || std::abs(py) >= 1)
						continue;
					const double tx = (px * 0.5 + 0.5) * resolution - 0.5;
					const double ty = (-py * 0.5 + 0.5) * resolution - 0.5;
					for (int tap = 0; tap < 4; ++tap) {
						const double sampleX = (std::clamp(std::floor(tx) + (tap & 1), 0.0, resolution - 1.0) + 0.5) / resolution * 2 - 1;
						const double sampleY = 1 - (std::clamp(std::floor(ty) + (tap >> 1), 0.0, resolution - 1.0) + 0.5) / resolution * 2;
						const double du = (sampleX - px) * view.field * 0.375;
						const double dv = (sampleY - py) * view.field * 0.375;
						double distance2 = 0, along = 0;
						for (unsigned axis = 0; axis < 3; ++axis) {
							const double delta = sphere.center[axis] - (p[axis] + du * view.u[axis] + dv * view.v[axis]);
							distance2 += delta * delta;
							along -= delta * view.direction[axis];
						}
						const double closest = std::max(0.0, along);
						if (distance2 - closest * closest <= static_cast<double>(sphere.radius) * sphere.radius)
							return true;
					}
				}
		return false;
	}

	void CameraProjectionContract()
	{
		unsigned originNegativeControls = 0;
		for (const auto& pair : cameraProjectionPairs) {
			auto grid = TestGrid();
			grid.offset = pair.cameraOrigin;
			for (unsigned resolution : { 512u, 1024u, 2048u, 4096u, 8192u }) {
				for (const Vector offset : { Vector{}, Vector{ -0.00586f, 2.0127f, 0.5933f } }) {
					Vector eye{};
					for (unsigned axis = 0; axis < 3; ++axis)
						eye[axis] = pair.cameraOrigin[axis] - offset[axis];
					const auto footprint = Footprint::FromCamera(grid, pair.native, pair.frustum, true, resolution, offset);
					Require(footprint.count && footprint.MatchesProjection(pair.shader, eye, grid.offset, resolution), "matched live camera pair rejected");
					Require(!Footprint::Build(grid, pair.native, resolution, offset).MatchesProjection(pair.shader, eye, grid.offset, resolution), "uncorrected quarter projection passed negative control");
					originNegativeControls += !Footprint::FromCamera(grid, pair.native, pair.frustum, true, resolution).MatchesProjection(pair.shader, eye, grid.offset, resolution);
					auto changed = pair.shader;
					changed[3] += 0.1f;
					Require(!footprint.MatchesProjection(changed, eye, grid.offset, resolution), "changed camera projection bypassed safety guard");
				}
			}
		}
		Require(originNegativeControls > 0, "camera origin mismatch was not exercised");
		const auto view = MakeView(0.3, 0.7);
		const auto symmetric = Footprint::FromCamera(TestGrid(), view.matrix, { -1, 1, 1, -1 }, true, 1024);
		Require(symmetric.projection == view.matrix, "symmetric camera projection changed");
		Require(!Footprint::FromCamera(TestGrid(), view.native, view.frustum, false, 1024).count, "perspective camera enabled receiver culling");
		for (unsigned field = 0; field < 4; ++field) {
			for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
				auto frustum = view.frustum;
				frustum[field] = invalid;
				Require(!Footprint::FromCamera(TestGrid(), view.native, frustum, true, 1024).count, "invalid frustum enabled culling");
			}
		}
		for (const std::array<float, 4> frustum : { std::array{ 0.0f, 0.0f, 1.0f, -1.0f }, std::array{ 1.0f, -1.0f, 1.0f, -1.0f },
				 std::array{ -1.0f, 1.0f, 0.0f, 0.0f }, std::array{ -1.0f, 1.0f, -1.0f, 1.0f } })
			Require(!Footprint::FromCamera(TestGrid(), view.native, frustum, true, 1024).count, "unordered frustum enabled culling");
		for (unsigned axis = 0; axis < 3; ++axis) {
			Vector offset{};
			offset[axis] = std::numeric_limits<float>::quiet_NaN();
			Require(!Footprint::FromCamera(TestGrid(), view.native, view.frustum, true, 1024, offset).count, "invalid receiver origin enabled culling");
		}
		std::cout << "Camera conversion: 8 live pairs, all quarters, 5 resolutions, mono/stereo origins; safety controls passed\n";
	}

	void Correctness()
	{
		CameraProjectionContract();
		Require(!Footprint::Build(Grid{}, Matrix{}, 1024).count, "empty grid enabled culling");
		{
			auto grid = TestGrid();
			grid.start = 3;
			const auto low = Footprint::Build(grid, MakeView(0.001, 0.5).matrix, 1024);
			Require(low.IsSelective(), "selective capture bypassed filtering");
			grid.count = grid.dimensions[2];
			grid.start = 0;
			auto projection = MakeView(std::numbers::pi / 2, 0).matrix;
			projection[0] *= 2;
			projection[1] *= 2;
			projection[4] *= 2;
			projection[5] *= 2;
			Require(!Footprint::Build(grid, projection, 1024).IsSelective(), "broad capture enabled per-object work");
			const Vector eye{ 75000, -60000, 8000 };
			auto shader = low.projection;
			for (unsigned row = 0; row < 2; ++row)
				for (unsigned axis = 0; axis < 3; ++axis)
					shader[row * 4 + 3] += shader[row * 4 + axis] * eye[axis];
			Require(low.MatchesProjection(shader, eye, grid.offset, 1024), "camera-relative projection rejected");
			shader[3] += 0.1f;
			Require(!low.MatchesProjection(shader, eye, grid.offset, 1024), "shifted projection accepted");
		}
		uint64_t tested = 0, trueContributors = 0, rejected = 0, unsafeSlabFailures = 0;
		std::mt19937 random(0x8192);
		std::uniform_real_distribution<float> coord(-14000, 14000), radius(0.01f, 6500);
		for (double degrees : { 0.0001, 0.1, 3.0, 15.0, 45.0, 75.0, 89.9999, 90.0 }) {
			for (unsigned origin = 0; origin < 8; ++origin) {
				for (unsigned start : { 0u, 3u, 6u }) {
					Grid grid = TestGrid();
					grid.origin[2] = origin;
					grid.start = start;
					grid.count = 2;
					const auto view = MakeView(degrees * std::numbers::pi / 180, (origin + start) * 0.773, (origin + start) % 4);
					const Vector offset = origin & 1 ? Vector{ 57, 230, -121 } : Vector{};
					const auto footprint = Footprint::FromCamera(grid, view.native, view.frustum, true, 1024, offset);
					auto receiverGrid = grid;
					for (unsigned axis = 0; axis < 3; ++axis)
						receiverGrid.offset[axis] += offset[axis];
					Require(footprint.count > 0, "valid plan disabled");
					for (unsigned i = 0; i < 800; ++i) {
						Sphere sphere{ { coord(random), coord(random), coord(random) }, radius(random) };
						if (i < 128) {
							sphere.center = ProbePosition(receiverGrid, i % 8, (i / 8) % 8, start + i / 64);
							for (unsigned axis = 0; axis < 3; ++axis)
								sphere.center[axis] -= static_cast<float>(view.direction[axis] * (i % 4 == 0 ? 30000.0 : 1000.0));
							sphere.radius = i % 3 == 0 ? 0.001f : 40.0f;
						}
						const bool reference = ReferenceContributes(view, receiverGrid, sphere, 1024);
						const bool retained = footprint.Retain(sphere);
						Require(!reference || retained, "false rejection against ray oracle");
						++tested;
						trueContributors += reference;
						rejected += !retained;
						unsafeSlabFailures += reference && sphere.center[2] - sphere.radius > 2560;
					}
				}
			}
		}
		Require(rejected > 1000 && trueContributors > 1000 && unsafeSlabFailures > 0, "oracle did not exercise rejection and roofs");
		unsigned bilinearContributors = 0;
		for (double degrees : { 0.0001, 15.0, 45.0, 89.9999 }) {
			for (unsigned start : { 0u, 2u, 6u }) {
				Grid grid = TestGrid();
				grid.start = start;
				const auto view = MakeView(degrees * std::numbers::pi / 180, 0.9);
				const auto footprint = Footprint::Build(grid, view.matrix, 1024);
				for (unsigned index = 0; index < 128; ++index) {
					const auto p = ProbePosition(grid, index % 8, (index / 8) % 8, start + index / 64);
					double px = view.matrix[3], py = view.matrix[7];
					for (unsigned axis = 0; axis < 3; ++axis) {
						px += static_cast<double>(view.matrix[axis]) * p[axis];
						py += static_cast<double>(view.matrix[4 + axis]) * p[axis];
					}
					if (std::abs(px) >= 1 || std::abs(py) >= 1)
						continue;
					for (unsigned tap = 0; tap < 4; ++tap) {
						const double sx = (std::floor((px * 0.5 + 0.5) * 1024 - 0.5) + (tap & 1) + 0.5) / 1024 * 2 - 1;
						const double sy = 1 - (std::floor((-py * 0.5 + 0.5) * 1024 - 0.5) + (tap >> 1) + 0.5) / 1024 * 2;
						Sphere sphere{ {}, 0.1f };
						for (unsigned axis = 0; axis < 3; ++axis)
							sphere.center[axis] = static_cast<float>(p[axis] + view.u[axis] * (sx - px) * view.field * 0.375 +
																	 view.v[axis] * (sy - py) * view.field * 0.375 - view.direction[axis] * 10000);
						Require(ReferenceContributes(view, grid, sphere, 1024), "bilinear control failed to cover its sample ray");
						Require(footprint.Retain(sphere), "bilinear footprint false rejection");
						++bilinearContributors;
					}
				}
			}
		}
		const auto view = MakeView(0.1, 0.7);
		const auto good = Footprint::Build(TestGrid(), view.matrix, 1024);
		for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
			Sphere sphere{ { 1e20f, 1e20f, 1e20f }, 1 };
			for (unsigned axis = 0; axis < 3; ++axis) {
				const auto saved = sphere.center[axis];
				sphere.center[axis] = invalid;
				Require(good.Retain(sphere), "invalid center rejected");
				sphere.center[axis] = saved;
			}
			sphere.radius = invalid;
			Require(good.Retain(sphere), "invalid radius rejected");
			for (unsigned index = 0; index < 16; ++index) {
				auto matrix = view.matrix;
				matrix[index] = invalid;
				Require(Footprint::Build(TestGrid(), matrix, 1024).count == 0, "invalid matrix accepted");
			}
		}
		for (float radiusValue : { 0.0f, -1.0f })
			Require(good.Retain({ { 1e20f, 1e20f, 1e20f }, radiusValue }), "nonpositive radius rejected");
		auto overflowing = view.matrix;
		overflowing[0] = std::numeric_limits<float>::max();
		Require(Footprint::Build(TestGrid(), overflowing, 1024).count == 0, "overflowing projection enabled");
		for (unsigned bad = 0; bad < 9; ++bad) {
			Grid grid = TestGrid();
			auto matrix = view.matrix;
			unsigned resolution = 1024;
			switch (bad) {
			case 0:
				grid.count = 0;
				break;
			case 1:
				grid.start = 8;
				break;
			case 2:
				grid.count = 9;
				break;
			case 3:
				grid.origin[2] = 8;
				break;
			case 4:
				grid.dimensions[2] = 0;
				break;
			case 5:
				grid.fieldSize = -1;
				break;
			case 6:
				matrix[15] = 0;
				break;
			case 7:
				resolution = 0;
				break;
			case 8:
				grid.offset[0] = std::numeric_limits<float>::quiet_NaN();
				break;
			}
			Require(Footprint::Build(grid, matrix, resolution).Retain({ { 1e20f, 1e20f, 1e20f }, 1 }), "invalid plan failed closed");
		}
		std::cout << "Reference: " << tested << " spheres, " << trueContributors << " contributors, " << rejected
				  << " safe rejections, zero false rejections; " << bilinearContributors << " tiny bilinear-tap occluders retained; unsafe world-Z slab rejected "
				  << unsafeSlabFailures << " contributors\n";
	}

	__declspec(noinline) uint64_t Baseline(const std::vector<Sphere>& objects)
	{
		uint64_t sum = 0;
		for (size_t i = 0; i < objects.size(); ++i)
			sum += objects[i].radius > 0 ? i + 1 : 0;
		return sum;
	}

	__declspec(noinline) uint64_t Candidate(const std::vector<Sphere>& objects, const Footprint& footprint)
	{
		uint64_t sum = 0;
		for (size_t i = 0; i < objects.size(); ++i)
			if (objects[i].radius > 0 && footprint.Retain(objects[i]))
				sum += i + 1;
		return sum;
	}

	volatile uint64_t sink = 0;
	void Benchmark()
	{
		for (unsigned count : { 7700u, 8700u }) {
			for (unsigned scenario = 0; scenario < 3; ++scenario) {
				const bool allRetained = scenario != 1, wrapped = scenario == 2;
				const auto view = MakeView(0.07, 0.5);
				Grid grid = TestGrid();
				grid.start = wrapped ? 2 : 3;
				const auto footprint = Footprint::Build(grid, view.matrix, 1024);
				std::vector<Sphere> objects;
				for (const auto& box : MakeScene(count, count)) {
					auto sphere = box.sphere;
					if (allRetained)
						sphere.radius = 30000;
					if (wrapped) {
						sphere.center = ProbePosition(grid, static_cast<unsigned>(objects.size()) % 8,
							static_cast<unsigned>(objects.size() / 8) % 8, 3);
						sphere.radius = 40;
					}
					objects.push_back(sphere);
				}
				std::vector<double> base, candidate, delta;
				const auto measure = [&](bool enabled) {
					const auto begin = std::chrono::steady_clock::now();
					for (unsigned repeat = 0; repeat < 100; ++repeat)
						sink = enabled ? Candidate(objects, footprint) : Baseline(objects);
					return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 100;
				};
				for (unsigned round = 0; round < 45; ++round) {
					double a, b;
					if (round & 1) {
						b = measure(true);
						a = measure(false);
					} else {
						a = measure(false);
						b = measure(true);
					}
					if (round >= 5) {
						base.push_back(a);
						candidate.push_back(b);
						delta.push_back(b - a);
					}
				}
				std::sort(base.begin(), base.end());
				std::sort(candidate.begin(), candidate.end());
				std::sort(delta.begin(), delta.end());
				unsigned retained = 0;
				for (const auto& object : objects) retained += footprint.Retain(object);
				Require(!allRetained || retained == count, "all-retained CPU workload rejected objects");
				std::cout << "CPU " << count << " " << (wrapped ? "wrapped-second-part-all-retained" : (allRetained ? "all-retained" : "synthetic-mixed")) << " retained=" << retained
						  << " baseline_ms=" << base[20] << " candidate_ms=" << candidate[20] << " paired_delta_ms=" << delta[20]
						  << " delta_p95_ms=" << delta[38] << '\n';
			}
		}
	}
}

int main(int argc, char**)
{
	try {
		Correctness();
		if (argc > 1)
			Benchmark();
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
