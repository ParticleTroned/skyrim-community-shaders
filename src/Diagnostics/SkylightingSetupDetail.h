#pragma once

#include "Diagnostics/CpuStageTiming.h"
#include "Diagnostics/WorldDetail.h"
#include <optional>

namespace CSX::ProfilerRecording::SkylightingSetupDetail
{
	inline constexpr uint32_t kMaximumScopes = 65536;
	inline constexpr uint32_t kPropertyTimingStride = 16;
	inline constexpr const char* kCoverage = "Owner-thread CPU wall intervals inside Precipitation::SetupMask. SceneCollection observes the culler's virtual Process2; GeometryAppend observes AppendNonAccum; AccumulatorStart/Register observe native accumulator entry points. Their self times exclude observed children but can contain other engine work and downstream hooks. Property timing samples one in sixteen geometry visits, rotating between captures; sampling retains all geometry outcomes and stage call counts; interrupted collection and scope omissions remain explicit. Sample sums and maxima describe only timed calls, never estimates of all work. The root SetupMask interval remains fully timed. GeometryFilter and PassConstruction measure CSX's existing lighting-property path; PassListClear includes its batch flag update and old-pass retirement. These are interface boundaries, not exhaustive engine internals. Unattributed time is unavailable when property calls are untimed and must not be relabelled as traversal or batch preparation. Child inclusive times overlap; sum self times only. Missing hooks, interrupted collection and scope saturation are explicit, not zero cost. Temporary hooks exist only around detailed SetupMask calls and preserve existing targets. Hook management is timed separately. No per-object allocation, GPU queries or sampled stacks; QPC spans support an external trace.";
	enum class Stage : size_t
	{
		SceneCollection,
		GeometryAppend,
		AccumulatorStart,
		AccumulatorRegister,
		PassBuilder,
		PassListClear,
		GeometryFilter,
		PassConstruction,
		Count
	};
	inline constexpr std::array kStageNames{ "SceneCollection", "GeometryAppend", "AccumulatorStart", "AccumulatorRegister", "PassBuilder", "PassListClear", "GeometryFilter", "PassConstruction" };
	inline constexpr size_t kPropertyHook = static_cast<size_t>(Stage::PassBuilder), kHookCount = kPropertyHook + 1;
	enum class Outcome : size_t
	{
		Accepted,
		Skinned,
		SmallBound,
		MaterialFlags,
		BelowGrid,
		BsxFlags,
		OutsideReceivers,
		Count
	};
	inline constexpr std::array kOutcomeNames{ "accepted", "skinned", "smallBound", "materialFlags", "belowGrid", "bsxFlags", "outsideReceivers" };
	struct HookStatus
	{
		bool installed = false;
		uint32_t installError = 0, restoreError = 0, protectionError = 0;
	};
	struct Capture
	{
		bool requested = false, finished = false, completed = false, collectionComplete = false;
		uint32_t process = 0, thread = 0, scopes = 0, omittedScopes = 0;
		uint64_t generation = 0;
		int64_t start = 0, end = 0, frequency = 0, observedTicks = 0, hookInstallTicks = 0, hookRestoreTicks = 0;
		std::array<CpuStageAggregate, static_cast<size_t>(Stage::Count)> stages{};
		std::array<uint64_t, static_cast<size_t>(Stage::Count)> untimedCalls{};
		uint64_t propertyCalls = 0;
		uint32_t propertyDepth = 0;
		bool timeProperty = true;
		std::array<HookStatus, kHookCount> hooks{};
		std::array<uint32_t, static_cast<size_t>(Outcome::Count)> outcomes{};
		CpuClock clock = nullptr;
		CpuStageScope<Capture>* scope = nullptr;
	};
	struct Context
	{
		Capture& capture;
		const void* culler;
		const void* accumulator;
	};
	inline thread_local Context* active = nullptr;
	/** Stopping or restarting a recording permanently revokes its existing captures. */
	inline bool IsCurrent(const Capture& capture) noexcept
	{
		return WorldDetail::enabled.load(std::memory_order_acquire) &&
		       capture.generation == WorldDetail::generation.load(std::memory_order_relaxed);
	}
	/** Only temporary hook entry points consult this owner-thread context. */
	inline Context* Active() noexcept
	{
		return active && IsCurrent(active->capture) ? active : nullptr;
	}
	class Activation
	{
	public:
		explicit Activation(Context* context) noexcept : previous(std::exchange(active, context)) {}
		~Activation() { active = previous; }
		Activation(const Activation&) = delete;
		Activation& operator=(const Activation&) = delete;

	private:
		Context* previous;
	};

	/** Rotate evenly spaced property samples between captures; count every geometry. */
	class PropertySampling
	{
	public:
		PropertySampling(Capture& capture, uint32_t phase) noexcept : capture(capture), previous(capture.timeProperty)
		{
			const auto ordinal = capture.propertyCalls++;
			capture.timeProperty = previous && (capture.propertyDepth || (ordinal + phase) % kPropertyTimingStride == 0);
			++capture.propertyDepth;
		}
		~PropertySampling()
		{
			--capture.propertyDepth;
			capture.timeProperty = previous;
		}
		PropertySampling(const PropertySampling&) = delete;
		PropertySampling& operator=(const PropertySampling&) = delete;

	private:
		Capture& capture;
		bool previous;
	};

	/** Empty specialization erases all instrumentation from the ordinary geometry body. */
	template <bool Detailed>
	class Scope;
	template <>
	class Scope<false>
	{
	public:
		constexpr Scope(Capture*, Stage) noexcept {}
	};
	template <>
	class Scope<true>
	{
	public:
		Scope(Capture* capture, Stage stage) noexcept
		{
			if (!IsCurrent(*capture)) {
				++capture->omittedScopes;
			} else if (stage >= Stage::PassBuilder && !capture->timeProperty) {
				++capture->untimedCalls[static_cast<size_t>(stage)];
			} else if (capture->scopes < kMaximumScopes) {
				++capture->scopes;
				timing.emplace(*capture, static_cast<size_t>(stage));
			} else {
				++capture->omittedScopes;
			}
		}

	private:
		std::optional<CpuStageScope<Capture>> timing;
	};
	/** A fixed call budget limits clock reads; saturation never skips an engine operation. */
	template <bool Detailed, class Function>
	decltype(auto) Measure(Capture* capture, Stage stage, Function&& function)
	{
		const Scope<Detailed> scope(capture, stage);
		return std::forward<Function>(function)();
	}

	template <bool Detailed>
	void Result(Capture* capture, Outcome outcome) noexcept
	{
		if constexpr (Detailed)
			++capture->outcomes[static_cast<size_t>(outcome)];
	}
}
