#include "ShaderCompilationEstimate.h"
#include "ShaderCompilationPriors.h"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace
{
	using namespace ShaderCompilationEstimate;
	constexpr Category heavy{ 100, 60'000 };
	constexpr Category light{ 2, 1000 };

	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition) {
			std::cerr << a_message << '\n';
			throw std::runtime_error(a_message);
		}
	}

	void QueueMany(Estimator& a_estimate, Category a_category, unsigned a_count)
	{
		for (unsigned i = 0; i < a_count; ++i)
			a_estimate.Queue(a_category);
	}

	void ExpensiveFirstDoesNotScaleCheapWork()
	{
		Estimator estimate;
		QueueMany(estimate, heavy, 3);
		QueueMany(estimate, light, 100);
		for (unsigned i = 0; i < 3; ++i) {
			estimate.Start(i, heavy, 0);
			estimate.MarkSourceCompile(i);
		}
		Require(!estimate.Estimate(1000, 4).calibrated, "First-run estimates need calibration");
		for (unsigned i = 0; i < 3; ++i)
			estimate.Complete(i, 60'000, Outcome::Compiled, true);
		for (unsigned i = 0; i < 4; ++i)
			estimate.Start(10 + i, light, 60'000);
		const auto result = estimate.Estimate(60'000, 4);
		Require(!result.calibrated && result.remainingMs == 25'000, "One heavy category must not calibrate or inflate unknown work");
		Require(result.workers == 4 && result.sourceSamples == 3, "Use available workers and source samples");
	}

	void HistoryAndActiveTail()
	{
		Estimator estimate;
		Require(estimate.Seed({ heavy.index, 120'000 }), "Accept bounded history");
		estimate.Queue(heavy);
		estimate.Start(1, heavy, 0);
		estimate.MarkSourceCompile(1);
		const auto halfway = estimate.Estimate(60'000, 16);
		Require(halfway.calibrated && halfway.remainingMs == 60'000 && halfway.workers == 1,
			"One running shader is not accelerated by idle workers");
		const auto overrun = estimate.Estimate(150'000, 16);
		Require(overrun.remainingMs > 0 && overrun.lowerRemainingMs > 0, "Unfinished work cannot report zero remaining");
		estimate.Complete(1, 150'000, Outcome::Compiled, true);
		Require(!estimate.Estimate(150'001, 16).active, "Completion bypasses display refresh delay");
		const auto history = estimate.History();
		Require(history.size() == 1 && history.front().milliseconds > 120'000, "Source timings refine priors");
	}

	void ReuseCannotTeachCompileCost()
	{
		Estimator estimate;
		estimate.Seed({ heavy.index, 60'000 });
		QueueMany(estimate, heavy, 14);
		for (unsigned i = 0; i < 12; ++i) {
			estimate.Start(i, heavy, 0);
			estimate.Complete(i, 10, i % 2 ? Outcome::Disk : Outcome::Shared, true);
		}
		const auto warm = estimate.Estimate(2000, 1);
		Require(warm.remainingMs < 30'000, "Reuse rate reduces predicted queue work");
		Require(estimate.History().front().milliseconds == 60'000, "Reuse must not pollute source history");
		estimate.Start(20, heavy, 2000);
		estimate.MarkSourceCompile(20);
		const auto source = estimate.Estimate(3000, 8);
		Require(source.remainingMs >= 59'000, "Known running source compile ignores cache discounts");
		estimate.CancelQueued(heavy);
		estimate.CancelRunning(20);
		Require(estimate.PendingTasks() == 0 && !estimate.Estimate(3001, 1).active, "Cancellation retires all work");
		estimate.Queue(heavy);
		estimate.Start(30, heavy, 3002);
		Require(estimate.Estimate(3002, 1).remainingMs == 60'000, "New batch retains cost history, not cache hit rates");
	}

	void CacheHitsCannotCalibrateUnknownSourceWork()
	{
		Estimator estimate;
		QueueMany(estimate, heavy, 10);
		for (unsigned i = 0; i < 3; ++i) {
			estimate.Start(i, heavy, i * 10);
			estimate.Complete(i, 10, Outcome::Disk, true);
		}
		const auto result = estimate.Estimate(2000, 1);
		Require(result.enabled && result.active && !result.calibrated,
			"A few cheap cache hits cannot calibrate unmeasured source compilation");
		Require(result.learnedFraction < 0.01 && result.sourceSamples == 0,
			"Calibration must reflect known remaining cost, not just observed hit count");
	}

	void LoweredLimitDoesNotSerializeActiveWorkers()
	{
		Estimator estimate;
		estimate.Seed({ heavy.index, 60'000 });
		QueueMany(estimate, heavy, 8);
		for (unsigned i = 0; i < 8; ++i) {
			estimate.Start(i, heavy, 0);
			estimate.MarkSourceCompile(i);
		}
		const auto running = estimate.Estimate(10'000, 2);
		Require(running.remainingMs == 50'000, "Lowered dispatch capacity cannot slow already running work");
		QueueMany(estimate, heavy, 4);
		const auto queued = estimate.Estimate(11'000, 2);
		Require(queued.remainingMs == 169'000, "Future work still uses the reduced dispatch limit");
	}

	void InvalidationAndBadSamples()
	{
		Estimator estimate;
		Require(!estimate.Seed({ kCategoryCount, 1 }), "Reject invalid category");
		Require(!estimate.Seed({ light.index, 1, 0 }) && !estimate.Seed({ light.index, 1, 9 }), "Reject invalid history sample count");
		for (double value : { 0.0, -1.0, std::numeric_limits<double>::infinity(),
				 std::numeric_limits<double>::quiet_NaN(), kMaximumSampleMs + 1 })
			Require(!estimate.Seed({ light.index, value }), "Reject invalid duration");
		estimate.Seed({ light.index, 3000 });
		QueueMany(estimate, light, 5);
		estimate.Start(1, light, 0);
		estimate.Start(2, light, 0);
		estimate.ClearLearning();
		estimate.Complete(1, 200'000, Outcome::Compiled, false);
		estimate.Complete(2, 200'000, Outcome::Failed, true);
		Require(estimate.History().empty(), "Stale contexts and failed compiles must not teach costs");
		Require(estimate.PendingTasks() == 3, "Learning invalidation retains queued work");
		estimate.ClearWork();
		estimate.Complete(1, 10, Outcome::Compiled, true);
		Require(!estimate.Estimate(3000, 0).active && estimate.History().empty(), "Detached completion cannot revive cleared work");
	}

	void RefreshAndWorkerLimits()
	{
		Estimator estimate;
		estimate.Seed({ light.index, 1000 });
		QueueMany(estimate, light, 100);
		for (unsigned i = 0; i < 8; ++i)
			estimate.Start(i, light, 0);
		const auto full = estimate.Estimate(0, 8);
		Require(!full.calibrated, "Calibration remains provisional during worker startup, even with history");
		Require(full.remainingMs == 12'500, "Parallel queue estimate");
		estimate.Complete(1, 100, Outcome::Compiled, true);
		Require(estimate.Estimate(100, 8).remainingMs == full.remainingMs, "Completions do not force a per-frame scan");
		const auto limited = estimate.Estimate(100, 2);
		Require(limited.workers == 2 && limited.remainingMs > full.remainingMs, "Changed worker limit refreshes immediately");
		const auto zero = estimate.Estimate(1200, 0);
		Require(std::isfinite(zero.remainingMs) && zero.workers == 1, "Zero capacity cannot divide by zero");
	}

	void StartupCapacityDoesNotSwingDuringDispatch()
	{
		Estimator estimate;
		QueueMany(estimate, light, 100);
		const auto queued = estimate.Estimate(0, 8);
		estimate.Start(1, light, 0);
		const auto dispatching = estimate.Estimate(1000, 8);
		Require(queued.workers == 8 && dispatching.workers == 8 && dispatching.remainingMs <= queued.remainingMs,
			"The first dispatched worker cannot multiply an immediate queue estimate");
		const auto raised = estimate.Estimate(1001, 16);
		Require(raised.workers == 16 && raised.remainingMs < dispatching.remainingMs,
			"Raising dispatch capacity must update future work before extra workers start");
	}

	constexpr std::array<Category, 3> calibrationCategories{ { { 100, 60'000 }, { 124, 30'000 }, { 148, 12'000 } } };
	constexpr Category unmeasured{ 1, 1000 };

	void LearnCategory(Estimator& a_estimate, Category a_category, double a_scale, unsigned a_samples = 3,
		Outcome a_outcome = Outcome::Compiled, bool a_learn = true)
	{
		QueueMany(a_estimate, a_category, a_samples);
		for (unsigned i = 0; i < a_samples; ++i) {
			a_estimate.Start(i, a_category, 0);
			a_estimate.Complete(i, a_category.fallbackMs * a_scale, a_outcome, a_learn);
		}
	}

	void MachineSpeedScalesUnmeasuredCategories()
	{
		for (const double speed : { 0.25, 0.5, 1.0, 2.0, 4.0 }) {
			for (const unsigned workers : { 1u, 4u, 16u }) {
				Estimator estimate;
				QueueMany(estimate, unmeasured, 960);
				for (const auto category : calibrationCategories)
					LearnCategory(estimate, category, speed);
				for (unsigned i = 0; i < workers; ++i) {
					estimate.Start(100 + i, unmeasured, 2000);
					estimate.MarkSourceCompile(100 + i);
				}
				const auto result = estimate.Estimate(2000, workers);
				Require(result.calibrated && result.remainingMs == 960'000 * speed / workers,
					"Unmeasured work must follow machine speed in both directions and respect worker capacity");
				Require(result.learnedFraction == 0 && result.upperRemainingMs == result.remainingMs * 2,
					"Inferred costs must retain broad uncertainty rather than claim direct measurement");
			}
		}
	}

	void CalibrationResistsCategoryBiasAndSeparatesStages()
	{
		Estimator estimate;
		QueueMany(estimate, unmeasured, 100);
		LearnCategory(estimate, calibrationCategories[0], 8, 80);
		LearnCategory(estimate, calibrationCategories[1], 0.5);
		Require(!estimate.Estimate(2000, 1).calibrated, "Two categories cannot establish a stage speed");
		LearnCategory(estimate, calibrationCategories[2], 0.5);
		const auto inferred = estimate.Estimate(3000, 1);
		Require(inferred.calibrated && inferred.remainingMs == 50'000,
			"A common outlier cannot outweigh the median normalized category cost");
		QueueMany(estimate, light, 10);
		const auto mostlySupported = estimate.Estimate(4000, 1);
		Require(mostlySupported.calibrated && mostlySupported.remainingMs == 60'000,
			"A small unsupported stage must not hide an otherwise calibrated estimate");
		QueueMany(estimate, light, 90);
		const auto mixedStages = estimate.Estimate(5000, 1);
		Require(mixedStages.remainingMs == 150'000 && !mixedStages.calibrated,
			"A measured stage must not scale or calibrate an unmeasured stage");
		LearnCategory(estimate, unmeasured, 0.75);
		Require(estimate.Estimate(6000, 1).remainingMs == 175'000,
			"Direct category measurements override inferred machine speed");
	}

	void CalibrationHistoryAndInvalidation()
	{
		Estimator source;
		for (const auto category : calibrationCategories)
			LearnCategory(source, category, 0.5);
		Estimator restored;
		for (const auto& entry : source.History())
			Require(restored.Seed(entry), "Measured categories round-trip through existing history");
		QueueMany(restored, unmeasured, 100);
		restored.Start(100, unmeasured, 2000);
		Require(!restored.Estimate(4000, 1).calibrated,
			"History without a known category baseline cannot infer machine speed");
		for (const auto category : calibrationCategories) {
			restored.Queue(category);
			restored.CancelQueued(category);
		}
		Require(restored.Estimate(5000, 1).calibrated && restored.Estimate(5000, 1).remainingMs < 50'000,
			"Compatible history calibrates known baselines without new source compiles");
		restored.ClearLearning();
		const auto cleared = restored.Estimate(6000, 1);
		Require(!cleared.calibrated && cleared.remainingMs > 99'000,
			"Compiler-context invalidation removes inferred speed and preserves pending work");
		for (const auto category : calibrationCategories) {
			LearnCategory(restored, category, 0.01, 8, Outcome::Disk);
			LearnCategory(restored, category, 0.01, 8, Outcome::Shared);
			LearnCategory(restored, category, 0.01, 8, Outcome::Failed);
			LearnCategory(restored, category, 0.01, 8, Outcome::Compiled, false);
		}
		Require(!restored.Estimate(7000, 1).calibrated && restored.History().empty(),
			"Reuse, failures and stale completions cannot teach machine speed");
	}

	void FirstRunCostsRemainProvisional()
	{
		const auto grass = WithFirstRunPrior({ 4, 800 });
		const auto sky = WithFirstRunPrior({ 7, 800 });
		Require(grass.fallbackMs > sky.fallbackMs * 20,
			"First-run costs must distinguish expensive grass from cheap sky pixel shaders");
		Estimator estimate;
		QueueMany(estimate, grass, 20);
		QueueMany(estimate, sky, 20);
		const auto cold = estimate.Estimate(0, 4);
		Require(cold.sourceSamples == 0 && cold.learnedFraction == 0 && !cold.calibrated,
			"Reference priors cannot impersonate local source measurements");
		Require(cold.lowerRemainingMs == cold.remainingMs * 0.5 && cold.upperRemainingMs == cold.remainingMs * 2,
			"A cold reference estimate retains broad uncertainty");
		Require(estimate.History().empty(), "Reference costs must not be saved as measured history");
		estimate.Seed({ grass.index, 1000 });
		const auto local = estimate.Estimate(1000, 4);
		Require(local.remainingMs < cold.remainingMs / 2,
			"Compatible local measurements override reference costs immediately");
		estimate.ClearLearning();
		Require(estimate.Estimate(2000, 4).remainingMs == cold.remainingMs,
			"Invalidation falls back to the reference costs without losing queued work");
	}

	void FirstRunCostsCalibrateAcrossMachines()
	{
		const std::array calibration{ WithFirstRunPrior({ 4, 800 }), WithFirstRunPrior({ 10, 800 }),
			WithFirstRunPrior({ 22, 2000 }) };
		const auto sky = WithFirstRunPrior({ 7, 800 });
		for (double speed : { 0.25, 1.0, 4.0 }) {
			Estimator estimate;
			QueueMany(estimate, sky, 100);
			for (const auto category : calibration)
				LearnCategory(estimate, category, speed);
			estimate.Start(100, sky, 2000);
			const auto result = estimate.Estimate(2000, 4);
			Require(result.calibrated && std::abs(result.remainingMs - sky.fallbackMs * speed * 25) < 0.001,
				"Reference costs must adapt to the user's machine rather than retain reference speed");
			Require(result.learnedFraction == 0 && result.upperRemainingMs == result.remainingMs * 2,
				"Transferred reference costs retain uncertainty after stage calibration");
		}
		for (std::size_t i = 0; i < kCategoryCount; ++i) {
			const auto category = WithFirstRunPrior({ i, 1000 });
			Require(category.index == i && std::isfinite(category.fallbackMs) && category.fallbackMs > 0,
				"Every category retains a finite positive fallback and its history identity");
			if (i % kStageCount == 2)
				Require(category.fallbackMs == 1000 && category.useStageCalibration,
					"Stages without reference costs retain their structural defaults and calibration policy");
		}
		Require(WithFirstRunPrior({ kCategoryCount, 1000 }).fallbackMs == 1000,
			"An unsupported category must not index outside the reference model");
	}

	void UnsupportedPriorsCannotTeachStageSpeed()
	{
		const std::array unsupported{ WithFirstRunPrior({ 13, 800 }), WithFirstRunPrior({ 28, 800 }),
			WithFirstRunPrior({ 1, 800 }) };
		for (const auto category : unsupported)
			Require(category.fallbackMs == 800, "Excluded and unobserved categories retain their structural defaults");
		const auto sky = WithFirstRunPrior({ 7, 800 });
		Estimator estimate;
		QueueMany(estimate, sky, 100);
		for (const auto category : unsupported)
			LearnCategory(estimate, category, 100);
		const auto cold = estimate.Estimate(2000, 4);
		Require(!cold.calibrated && std::abs(cold.remainingMs - sky.fallbackMs * 25) < 0.001,
			"Unsupported reference ratios cannot inflate or calibrate other categories");

		Estimator restored;
		for (const auto& entry : estimate.History())
			Require(restored.Seed(entry), "Unsupported categories still retain valid local measurements");
		QueueMany(restored, sky, 100);
		for (const auto category : unsupported) {
			restored.Queue(category);
			restored.CancelQueued(category);
		}
		restored.Start(100, sky, 2000);
		const auto seeded = restored.Estimate(4000, 4);
		Estimator withoutHistory;
		QueueMany(withoutHistory, sky, 100);
		withoutHistory.Start(100, sky, 2000);
		Require(!seeded.calibrated && seeded.remainingMs == withoutHistory.Estimate(4000, 4).remainingMs,
			"Restored unsupported measurements cannot become stage calibration evidence");

		for (const auto category : { WithFirstRunPrior({ 4, 800 }), WithFirstRunPrior({ 10, 800 }),
				 WithFirstRunPrior({ 22, 2000 }) })
			LearnCategory(estimate, category, 0.5);
		const auto calibrated = estimate.Estimate(3000, 4);
		Require(calibrated.calibrated && std::abs(calibrated.remainingMs - sky.fallbackMs * 12.5) < 0.001,
			"Eligible reference measurements calibrate without contamination from unsupported ratios");
		estimate.ClearWork();
		estimate.Queue(unsupported.front());
		estimate.Start(200, unsupported.front(), 4000);
		estimate.MarkSourceCompile(200);
		Require(estimate.Estimate(4000, 4).remainingMs == 80'000,
			"Unsupported category measurements still override that category's fallback");
	}

	void UnsupportedPriorsCannotBorrowCalibration()
	{
		const auto unsupported = WithFirstRunPrior({ 13, 800 });
		Estimator estimate;
		QueueMany(estimate, unsupported, 100);
		for (const auto category : { WithFirstRunPrior({ 4, 800 }), WithFirstRunPrior({ 10, 800 }),
				 WithFirstRunPrior({ 22, 2000 }) })
			LearnCategory(estimate, category, 0.25);
		const auto unknown = estimate.Estimate(2000, 4);
		Require(!unknown.calibrated && unknown.learnedFraction == 0 && unknown.remainingMs == 20'000,
			"Unsupported work retains its structural cost without borrowing confidence from reference categories");
		LearnCategory(estimate, unsupported, 2);
		const auto measured = estimate.Estimate(3000, 4);
		Require(measured.calibrated && measured.learnedFraction == 1 && measured.remainingMs == 40'000,
			"Direct source measurements establish cost and confidence even without a transferable prior");
		Estimator bounded;
		bounded.Queue(WithFirstRunPrior({ 13, kMaximumSampleMs * 2 }));
		Require(bounded.Estimate(0, 1).remainingMs == kMaximumSampleMs,
			"Structural fallback paths retain the existing maximum duration bound");
	}
}

int main()
{
	ExpensiveFirstDoesNotScaleCheapWork();
	HistoryAndActiveTail();
	ReuseCannotTeachCompileCost();
	CacheHitsCannotCalibrateUnknownSourceWork();
	LoweredLimitDoesNotSerializeActiveWorkers();
	InvalidationAndBadSamples();
	RefreshAndWorkerLimits();
	StartupCapacityDoesNotSwingDuringDispatch();
	MachineSpeedScalesUnmeasuredCategories();
	CalibrationResistsCategoryBiasAndSeparatesStages();
	CalibrationHistoryAndInvalidation();
	FirstRunCostsRemainProvisional();
	FirstRunCostsCalibrateAcrossMachines();
	UnsupportedPriorsCannotTeachStageSpeed();
	UnsupportedPriorsCannotBorrowCalibration();
}
