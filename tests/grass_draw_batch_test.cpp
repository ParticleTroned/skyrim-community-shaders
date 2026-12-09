#include "Features/GrassOptimizations/GrassFadeHistory.h"
#include "Features/GrassOptimizations/GrassFadePolicy.h"
#include "Features/GrassOptimizations/GrassFrustum.h"
#include "Features/GrassOptimizations/GrassPolicy.h"
#include "grass_culling_cost_simd_test.h"
#include "grass_culling_hierarchy_test.h"
#include "grass_draw_state_test.h"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>
namespace
{
	void CheckFadePolicy()
	{
		const auto require = [](bool condition) {
			if (!condition)
				throw std::runtime_error("Grass live fade policy failed");
		};
		GrassPolicy::FadePolicy policy;
		GrassPolicy::FadeHistory<int> history;
		history.Generated(1, 10.f);
		const auto fade = [&](int group, float now) { return policy.Evaluate(now - history.Start(group)); };
		require(fade(1, 10.f) == 1.f);
		policy.Update(.5f);
		require(fade(1, 10.25f) == .5f);
		policy.Update(2.f);
		require(fade(1, 10.25f) == .125f && history.Capture(1) == 10.f);
		require(fade(2, 10.25f) == 1.f && fade(1, 10.f) == 0.f && fade(1, 9.f) == 0.f);
		for (float duration : { 0.f, -0.f, -1.f, 100001.f, INFINITY, -INFINITY, NAN }) {
			policy.Update(duration);
			require(policy.Evaluate(0.f) == 1.f && fade(2, 10.25f) == 1.f);
		}
		for (float duration : { .001f, .3f, 2.f, 100000.f, std::numeric_limits<float>::min(), std::numeric_limits<float>::denorm_min() }) {
			policy.Update(duration);
			require(policy.Evaluate(0.f) == 0.f && policy.Evaluate(-duration) == 0.f);
			require(policy.Evaluate(duration) == 1.f);
			require(policy.Evaluate(duration * 2.f) == 1.f && fade(2, 10.25f) == 1.f);
			for (float ratio : { .125f, .5f, .999999f, 1.f }) {
				const float age = ratio * duration;
				const float expected = std::clamp(age / duration, 0.f, 1.f);
				const float actual = policy.Evaluate(age);
				require(Util::IsFinite(actual) && std::abs(actual - expected) <= std::numeric_limits<float>::epsilon());
			}
			policy.Update(duration);
			require(policy.Evaluate(0.f) == 0.f);
		}
	}

	void CheckSpawnFades()
	{
		const auto require = [](bool condition) {
			if (!condition)
				throw std::runtime_error("Grass spawn fade history failed");
		};
		GrassPolicy::FadeHistory<int> history;
		const auto fade = [&](int group, float now) {
			return std::clamp((now - history.Start(group)) / 2.f, 0.f, 1.f);
		};
		// Generation can precede GPU readiness and the first visible traversal by many frames.
		history.Generated(1, 10.f);
		require(fade(1, 10.f) == 0.f && fade(1, 11.f) == .5f);
		require(fade(1, 30.f) == 1.f && history.Capture(1) == 10.f);
		// Cache-loaded or already visible grass without a creation receipt must stay visible.
		require(fade(2, 30.f) == 1.f);
		require(history.Capture(2) == history.Start(2));
		require(fade(2, 30.f) == 1.f && fade(2, 60.f) == 1.f);
		// Finishing generation or recapturing must not restart surviving groups' fades.
		history.Generated(1, 40.f);
		history.Generated(2, 40.f);
		history.Generated(3, 40.f);
		require(fade(1, 40.f) == 1.f && fade(2, 40.f) == 1.f && fade(3, 40.f) == 0.f);
		for (int repeat = 0; repeat < 10; ++repeat) {
			require(history.Capture(1) == 10.f && history.Capture(3) == 40.f);
			require(history.Capture(2) == history.Start(2) && fade(2, 40.f) == 1.f);
		}
		require(fade(3, 42.f) == 1.f);
		// Reusing a removed group's native address is a new spawn, not a surviving group.
		history.Removed(1);
		history.Generated(1, 50.f);
		require(fade(1, 50.f) == 0.f && fade(1, 51.f) == .5f);
		require(fade(2, 51.f) == 1.f);
		// AddGroup may reuse storage without a separate observed removal.
		history.Generated(1, 55.f, true);
		require(fade(1, 55.f) == 0.f && fade(1, 56.f) == .5f);
		// Subtracting a short duration from a large float clock can round to the clock itself.
		require(std::clamp((65536.f - history.Start(4)) / .001f, 0.f, 1.f) == 1.f);
		history.Generated(4, std::numeric_limits<float>::quiet_NaN());
		require(fade(4, 50.f) == 1.f);
		// A fresh shape lifetime cannot inherit fade state from the previous save.
		history = {};
		require(fade(1, 70.f) == 1.f);
		history.Generated(1, 70.f);
		require(fade(1, 70.f) == 0.f);
	}

	void CheckWindHistory()
	{
		const auto require = [](bool condition) {
			if (!condition)
				throw std::runtime_error("Grass rendered wind history changed across passes or representatives");
		};
		GrassPolicy::WindHistory history;
		require(history.Previous(100, 10.f) == 10.f);
		// Preparation without submission cannot become the next frame's history.
		require(history.Previous(101, 11.f) == 11.f);
		history.Commit(101, 11.f);
		require(history.Previous(102, 12.f) == 11.f);
		history.Commit(102, 12.f);
		require(history.Previous(102, 12.f) == 11.f);
		history.Commit(102, 12.5f);
		require(history.Previous(102, 12.5f) == 11.f);
		require(history.Previous(103, 13.f) == 12.f);

		GrassPolicy::FrameQueue<int> queue;
		std::array<int, 2> cells{};
		for (uint32_t frame = 103; frame < 113; ++frame) {
			require(queue.Claim(frame, &cells[frame % 2]));
			const auto phase = float(frame - 90);
			require(history.Previous(frame, phase) == phase - 1);
			history.Commit(frame, phase);
			// Repreparing after a same-frame cache reset must retain the original previous phase.
			require(history.Previous(frame, phase) == phase - 1);
		}
		require(history.Previous(115, 25.f) == 25.f);
		history.Commit(115, 25.f);
		require(history.Previous(116, 26.f) == 25.f);
		history.Commit(116, std::numeric_limits<float>::quiet_NaN());
		require(history.Previous(117, 27.f) == 27.f);

		GrassPolicy::WindHistory wrapped;
		require(wrapped.Previous(UINT32_MAX, 30.f) == 30.f);
		wrapped.Commit(UINT32_MAX, 30.f);
		require(wrapped.Previous(0, 31.f) == 30.f);
		wrapped.Commit(0, 31.f);
		require(wrapped.Previous(0, 31.f) == 30.f);
		require(wrapped.Previous(1, 32.f) == 31.f);
		require(wrapped.Previous(3, 34.f) == 34.f);
	}
}

int main()
{
	try {
		CheckFadePolicy();
		CheckSpawnFades();
		CheckWindHistory();
		CheckCullingHierarchy();
		CheckGrassCostAndSimd();
		CheckGrassDrawState();
		const auto require = [](bool condition) {if(!condition)throw std::runtime_error("Grass settings policy failed"); };
		require(GrassPolicy::MeshAttributesValid(28, 16, 16, 20, 24));
		require(GrassPolicy::MeshAttributesValid(20, 8, 8, 12, 16));
		require(GrassPolicy::MeshAttributesValid(32, 16, 16, 24, 28));
		require(!GrassPolicy::MeshAttributesValid(24, 16, 16, 20, 24));
		require(!GrassPolicy::MeshAttributesValid(28, 16, 12, 20, 24));
		require(!GrassPolicy::MeshAttributesValid(28, 16, 16, 20, 20));
		require(!GrassPolicy::MeshAttributesValid(32, 16, 18, 24, 28));
		require(!GrassPolicy::MeshAttributesValid(3, 8, 0, 0, 0));
		require(!GrassPolicy::MeshAttributesValid(32, 16, UINT32_MAX, 24, 28));
		GrassFrustum::Matrix identity{};
		for (size_t i = 0; i < 4; ++i) identity[i * 5] = 1;
		const auto planes = GrassFrustum::Extract(identity);
		require(planes.has_value());
		require(GrassFrustum::Visible(*planes, { 0, 0, .1f }, { .1f, .1f, .9f }));
		require(GrassFrustum::Visible(*planes, { 128, 0, 0 }, { 129, 1, 1 }));
		require(!GrassFrustum::Visible(*planes, { 130, 0, 0 }, { 132, 1, 1 }));
		require(GrassFrustum::Visible(*planes, { NAN, 0, 0 }, { 1, 1, 1 }));
		require(!GrassFrustum::Extract({}).has_value());
		auto stale = identity;
		stale[3] = 5;
		require(GrassFrustum::SelectProjection(identity, identity, stale, identity) == identity);
		auto jittered = identity;
		jittered[3] = .001f;
		require(GrassFrustum::SelectProjection(jittered, identity, jittered, identity) == identity);
		{
			auto perspective = identity;
			perspective[14] = 1;
			perspective[15] = 0;
			const auto visible = [&](const auto& matrix, float x, float z, float cutoff) {
				return GrassFrustum::AbovePixelThreshold(GrassFrustum::PreparePixelProjection(matrix, 1000), { x, 0, z }, { x + 1, 1, z + 1 }, 1, cutoff);
			};
			require(visible(perspective, 0, 100, 5));
			require(visible(perspective, 100, 100, 5));
			require(!visible(perspective, 0, 100, 6));
			require(visible(perspective, 0, -.5f, 10000));
			require(visible(perspective, 0, 0, 10000));
			require(visible(identity, 0, 10000, 500));
			require(!visible(identity, 0, 10000, 501));
			auto rightEye = perspective;
			rightEye[15] = -50;
			require(!visible(perspective, 0, 100, 8) && visible(rightEye, 0, 100, 8));
			auto invalid = perspective;
			invalid[0] = NAN;
			require(visible(invalid, 0, 100, 10000));
			require(visible(perspective, NAN, 100, 10000));
		}
		const auto dense = GrassPolicy::PlanCullCapacity({}, 32769, 1);
		require(dense && *dense == GrassPolicy::CullCapacity{ 65536, 1 });
		const auto stereoLOD = GrassPolicy::PlanCullCapacity(*dense, 64, 6);
		require(stereoLOD && *stereoLOD == GrassPolicy::CullCapacity{ 65536, 6 });
		require(GrassPolicy::PlanCullCapacity(*stereoLOD, 32769, 1) == stereoLOD);
		require(!GrassPolicy::PlanCullCapacity({}, 0, 1));
		require(!GrassPolicy::PlanCullCapacity({}, 1, 0));
		require(!GrassPolicy::PlanCullCapacity({}, UINT64_MAX, 1));
		require(!GrassPolicy::PlanCullCapacity({}, 1, 7));
		require(!GrassPolicy::PlanCullCapacity({ UINT32_MAX, 1 }, 1, 1));
		{
			GrassPolicy::CullCapacityRetention retention;
			const GrassPolicy::CullCapacity current{ 65536, 6 }, small{ 1024, 2 };
			uint32_t frame = UINT32_MAX - GrassPolicy::kCullResultTrimFrames / 2;
			for (uint32_t i = 1; i < GrassPolicy::kCullResultTrimFrames; ++i, ++frame)
				require(!retention.Observe(current, small, frame));
			require(!retention.Observe(current, current, frame++));
			for (uint32_t i = 1; i < GrassPolicy::kCullResultTrimFrames; ++i, ++frame)
				require(!retention.Observe(current, small, frame));
			frame += 10;
			for (uint32_t i = 1; i < GrassPolicy::kCullResultTrimFrames; ++i, ++frame)
				require(!retention.Observe(current, small, frame));
			require(retention.Observe(current, small, frame) == GrassPolicy::CullCapacity{ 2048, 2 });
		}
		{
			GrassPolicy::CullCapacityRetention retention;
			const GrassPolicy::CullCapacity current{ 4096, 6 };
			for (uint32_t frame = 0; frame < GrassPolicy::kCullResultTrimFrames; ++frame)
				require(!retention.Observe(current, frame % 2 ? GrassPolicy::CullCapacity{ 4096, 1 } : GrassPolicy::CullCapacity{ 1024, 6 }, frame));
			for (uint32_t frame = GrassPolicy::kCullResultTrimFrames; frame < 2 * GrassPolicy::kCullResultTrimFrames - 1; ++frame)
				require(!retention.Observe(current, { 1024, 2 }, frame));
			require(retention.Observe(current, { 1024, 2 }, 2 * GrassPolicy::kCullResultTrimFrames - 1) == GrassPolicy::CullCapacity{ 2048, 2 });
		}
		require(GrassPolicy::ReplacementFitsBudget(40, 60, 100));
		require(!GrassPolicy::ReplacementFitsBudget(40, 61, 100));
		require(!GrassPolicy::ReplacementFitsBudget(101, 0, 100));
		require(GrassPolicy::ReplacementFitsBudget(UINT64_MAX - 1, 1, UINT64_MAX));
		require(!GrassPolicy::ReplacementFitsBudget(UINT64_MAX, 1, UINT64_MAX));
		GrassPolicy::FrameQueue<int> queue;
		std::array<int, 16> shapes{};
		for (uint32_t frame : { UINT32_MAX - 1, UINT32_MAX, 0u, 1u }) {
			std::atomic_uint winners{ 0 };
			std::vector<std::thread> workers;
			for (auto& shape : shapes)
				workers.emplace_back([&queue, &winners, frame, identity = &shape]() {
					if (queue.Claim(frame, identity))
						++winners;
				});
			for (auto& worker : workers) worker.join();
			require(winners == 1 && queue.queuedFrame == frame);
			require(queue.representative >= shapes.data() && queue.representative < shapes.data() + shapes.size());
			require(!queue.Claim(frame, &shapes.front()));
		}
		require(GrassFrustum::WithinDistance(identity, { 0, 0, 0 }, { 10, 10, 10 }, 100));
		require(GrassFrustum::WithinDistance(identity, { 227, 0, 0 }, { 229, 1, 1 }, 100));
		require(!GrassFrustum::WithinDistance(identity, { 230, 0, 0 }, { 240, 1, 1 }, 100));
		auto rotated = identity;
		rotated[0] = rotated[5] = 0;
		rotated[1] = -1;
		rotated[4] = 1;
		rotated[3] = -200;
		require(GrassFrustum::WithinDistance(rotated, { 0, -210, 0 }, { 10, -190, 10 }, 100));
		require(!GrassFrustum::WithinDistance(rotated, { 1000, 0, 0 }, { 1010, 10, 10 }, 100));
		require(GrassFrustum::WithinDistance(rotated, { NAN, 0, 0 }, { 1, 1, 1 }, 100));
		rotated[15] = 0;
		require(GrassFrustum::WithinDistance(rotated, { 1000, 0, 0 }, { 1010, 10, 10 }, 100));
		require(GrassFrustum::DeformationPadding(identity, { 0, 0, 0 }, { 10, 10, 10 }, 20, 5, 100) == 65);
		require(GrassFrustum::DeformationPadding(identity, { 0, 0, 0 }, { 10, 10, 10 }, 20, 5, 100, 0) == 65);
		require(GrassFrustum::DeformationPadding(identity, { 0, 0, 0 }, { 10, 10, 10 }, 20, 5, 100, 3) == 145);
		require(GrassFrustum::DeformationPadding(identity, { 0, 0, 0 }, { 10, 10, 10 }, 20, 5, 100, 5) == 225);
		require(GrassFrustum::DeformationPadding(identity, { 1000, 0, 0 }, { 1010, 10, 10 }, 20, 5, 100, 5) == 25);
		require(GrassFrustum::DeformationPadding(identity, { 1000, 0, 0 }, { 1010, 10, 10 }, 20, 5, 100) == 25);
		require(GrassFrustum::DeformationPadding(identity, { 0, 0, 0 }, { 10, 10, 10 }, 20, 5, 0) == 25);
		require(GrassFrustum::DeformationPadding(identity, { NAN, 0, 0 }, { 1, 1, 1 }, 20, 5, 100) == 65);
		require(GrassFrustum::DeformationPadding(rotated, { 1000, 0, 0 }, { 1010, 10, 10 }, 20, 5, 100) == 65);
		// Every sampled root that can collide must retain the full displacement bound.
		for (int translation : { -500, 0, 500 }) {
			auto world = identity;
			world[3] = float(translation);
			for (int x = -1000; x <= 1000; x += 37) {
				const float lo = float(x), hi = lo + 100;
				const float padding = GrassFrustum::DeformationPadding(world, { lo, -10, -10 }, { hi, 10, 10 }, 20, 5, 100);
				require(padding == 25 || padding == 65);
				for (float root = lo; root <= hi; root += 5)
					if (std::abs(root + translation) <= 120)
						require(padding == 65);
			}
		}
		using Basis = std::array<std::array<float, 3>, 3>;
		const Basis unit{ std::array{ 1.f, 0.f, 0.f }, std::array{ 0.f, 1.f, 0.f }, std::array{ 0.f, 0.f, 1.f } };
		require(GrassPolicy::BasisNorm(unit) >= 1 && GrassPolicy::BasisNorm(unit) < 1.0001f);
		for (const auto& basis : { unit, Basis{ std::array{ 1.f, 2.f, -.5f }, std::array{ 0.f, .1f, 1.f }, std::array{ 3.f, 0.f, .1f } } }) {
			const float bound = GrassPolicy::BasisNorm(basis);
			for (int x = -4; x <= 4; ++x)
				for (int y = -4; y <= 4; ++y)
					for (int z = -4; z <= 4; ++z) {
						if (!x && !y && !z)
							continue;
						const float length = std::sqrt(float(x * x + y * y + z * z));
						float squared = 0;
						for (const auto& row : basis) {
							const float transformed = (row[0] * x + row[1] * y + row[2] * z) / length;
							squared += transformed * transformed;
						}
						require(std::sqrt(squared) <= bound);
					}
		}
		GrassPolicy::Settings settings;
		require(settings.Valid());
		require(settings.Enabled && settings.CrossCellBatching && settings.FrustumCulling &&
				settings.DensityReduction && settings.EnableOcclusionCulling && settings.RefineHiZ && !settings.EnableMeshLOD);
		require(settings.CollisionDistance == 4096.0f);
		for (float distance : { 0.0f, GrassPolicy::kMaxCollisionDistance }) {
			settings.CollisionDistance = distance;
			require(settings.Valid());
		}
		settings.CollisionDistance = GrassPolicy::kMaxCollisionDistance + 1;
		require(!settings.Valid());
		settings = {};
		require(GrassPolicy::BatchCapacityValid(GrassPolicy::kMaxBatchInstances, GrassPolicy::kMaxBatchSlices));
		require(!GrassPolicy::BatchCapacityValid(GrassPolicy::kMaxBatchInstances + 1ull, 1));
		require(!GrassPolicy::BatchCapacityValid(1, GrassPolicy::kMaxBatchSlices + 1ull));
		require(!GrassPolicy::BatchCapacityValid(0, 1));
		require(!GrassPolicy::BatchCapacityValid(1, 0));
		require(!GrassPolicy::BatchCapacityValid(UINT64_MAX, UINT64_MAX));
		require(GrassPolicy::SnapshotBudgetValid(GrassPolicy::kMaxCpuRecordBytes, 32, 32));
		require(!GrassPolicy::SnapshotBudgetValid(GrassPolicy::kMaxCpuRecordBytes, 32, 33));
		require(!GrassPolicy::SnapshotBudgetValid(0, 32, 0));
		require(!GrassPolicy::SnapshotBudgetValid(UINT64_MAX, 0, 0));
		GrassPolicy::Residency generated{ 10, {} };
		generated.Observe(200, true);
		require(generated.VisibleInFrame(200));
		generated.Observe(250, false);
		require(generated.IdleFrames(250) == 50 && !generated.VisibleInFrame(250));
		require(generated.IdleFrames(250, 249) == 1);
		require(generated.IdleFrames(250, 150) == 50);
		require(generated.IdleFrames(250, UINT64_MAX) == 50);
		GrassPolicy::Residency wrapped{ UINT32_MAX - 60, {} };
		require(wrapped.IdleFrames(59) == 120);
		require(wrapped.IdleFrames(59, UINT32_MAX) == 60);
		require(wrapped.IdleFrames(59, 58) == 1);
		wrapped.Observe(0, true);
		require(wrapped.VisibleInFrame(0) && wrapped.IdleFrames(0) == 0);
		require(GrassPolicy::MeshStride(0x8000000000000087ull) == 28);
		require(GrassPolicy::MeshStride(0x8000000000000080ull) == 0);
		require(GrassPolicy::MeshWeight(0) == 1);
		require(GrassPolicy::MeshWeight(24) == 1);
		require(GrassPolicy::MeshWeight(96) == 2);
		require(GrassPolicy::MeshWeight(384) == 4);
		require(GrassPolicy::BillboardCoverageScale(10, 20, 0) == 1);
		require(GrassPolicy::BillboardCoverageScale(10, 20, 1) == .25f);
		require(GrassPolicy::BillboardCoverageScale(10, 20, .5f) == .625f);
		require(GrassPolicy::BillboardCoverageScale(20, 10, 1) == 1);
		for (float invalid : { 0.f, -1.f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			require(GrassPolicy::BillboardCoverageScale(invalid, 20, 1) == 1);
			require(GrassPolicy::BillboardCoverageScale(10, invalid, 1) == 1);
		}
		require(!settings.FarLODOptimization && !settings.ProportionalDensityFade);
		settings.FarLODPixelSize = .5f;
		require(settings.Valid());
		settings.FarLODOptimization = true;
		require(!settings.Valid());
		settings.FarLODMinPixelSize = .49f;
		require(settings.Valid());
		settings.FarLODMinDensity = settings.FarLODMaxDensity;
		require(settings.Valid());
		settings.FarLODMinDensity += .01f;
		require(!settings.Valid());
		settings = {};
		require(GrassPolicy::NativeCountMatches(10, 10));
		require(!GrassPolicy::NativeCountMatches(10, 20));
		require(!GrassPolicy::NativeCountMatches(10, 21));
		require(!GrassPolicy::NativeCountMatches(UINT32_MAX, UINT32_MAX - 1));
		for (float invalid : { -1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			settings = {};
			settings.MinDensity = invalid;
			require(!settings.Valid());
		}
		settings = {};
		settings.FullDetailPixelSize = settings.MinPixelSize;
		require(!settings.Valid());
		settings = {};
		settings.FarLODPixelSize = settings.MidLODPixelSize + 1;
		require(!settings.Valid());
		settings = {};
		settings.OcclusionBias = .051f;
		require(!settings.Valid());
		settings = {};
		require(settings.OcclusionTightness == .9f);
		for (float valid : { .25f, .9f, 1.0f }) {
			settings.OcclusionTightness = valid;
			require(settings.Valid());
		}
		for (float invalid : { .249f, 1.001f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			settings.OcclusionTightness = invalid;
			require(!settings.Valid());
		}
		settings = {};
		settings.MinDensity = 0;
		require(settings.Valid());
		settings.MinDensity = 1;
		require(settings.Valid());
		for (float GrassPolicy::Settings::* field : { &GrassPolicy::Settings::MeshCostBias,
				 &GrassPolicy::Settings::CostBiasStartDistance, &GrassPolicy::Settings::InvisibleFadeCull,
				 &GrassPolicy::Settings::RenderDistanceOverride, &GrassPolicy::Settings::EdgeFadeStart,
				 &GrassPolicy::Settings::SimpleShadingPixelSize, &GrassPolicy::Settings::CollisionDistance,
				 &GrassPolicy::Settings::FarLODMinPixelSize, &GrassPolicy::Settings::FarLODMinDensity,
				 &GrassPolicy::Settings::FarLODMaxDensity, &GrassPolicy::Settings::FarLODCoverageBias }) {
			settings = {};
			settings.*field = std::numeric_limits<float>::quiet_NaN();
			require(!settings.Valid());
			settings.*field = -1;
			require(!settings.Valid());
		}
		std::cout << "Grass spawn fades, rendered wind history, bounded settings and threshold ordering passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
