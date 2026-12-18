#pragma once

#include "RenderTargetStats.h"
#include "Utils/FlatFrameTiming.h"
#include "Utils/PassTimingCapture.h"
#include "Utils/ProfilerTiming.h"

#include <atomic>
#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <winrt/base.h>

class Profiler
{
public:
#ifdef DEVBENCH_BRIDGE_ENABLED
	static constexpr uint32_t kInitialTimers = 512;
#else
	static constexpr uint32_t kInitialTimers = 128;
#endif
	// Repeated draw scopes grow only an active capture, without enlarging startup allocation.
	static constexpr uint32_t kMaxTimers = 4096;
	static constexpr uint32_t kMaxDetailTimers = 64;
	static constexpr uint32_t kFrameLatency = 3;
	static constexpr uint32_t kHistorySize = 300;
	// Retain intermittent passes while removing entries absent across sustained capture.
	static constexpr uint64_t kTimerRetireCycles = 60;

	using PerfEventCallback = std::function<void(std::string_view)>;
	using PassTimingHandle = Util::PassTimingHandle;
	/** @brief Records a scope that cannot enter the profiler without replacing an earlier invocation. */
	static void MarkCaptureUnavailable(const PassTimingHandle& capture, const char* reason, bool detailOnly) noexcept;

	enum class CaptureMode : uint8_t
	{
		None = 0,
		GPU = 1,
		CPU = 2,
		Both = 3
	};

	struct RollingHistory
	{
		float history[kHistorySize]{};
		uint32_t head = 0;
		uint32_t count = 0;
		float lastMs = 0.0f;

		void PushSample(float ms)
		{
			history[head] = ms;
			head = (head + 1) % kHistorySize;
			if (count < kHistorySize)
				count++;
			lastMs = ms;
		}

		/** @brief Calculates statistics from this owned history snapshot. */
		Util::ProfilerTiming::Statistics GetStatistics() const;
	};

	struct TimerResult
	{
		std::string name;
		// Self time; profiled descendants are excluded before same-name aggregation.
		float gpuTimeMs = 0.0f;
		// Inclusive depth-0 contribution; its sum remains the resolved GPU total.
		float topLevelMs = 0.0f;
		float avgMs = 0.0f;
		float p95Ms = 0.0f;
		float p99Ms = 0.0f;
		float cpuTimeMs = 0.0f;
		float cpuAvgMs = 0.0f;
		float cpuP95Ms = 0.0f;
		float cpuP99Ms = 0.0f;
		bool hasGpu = false;
		bool hasCpu = false;
		bool activeGpu = false;
		bool activeCpu = false;
		bool valid = false;

		const float* historyBuffer = nullptr;
		uint32_t historyHead = 0;
		uint32_t historyCount = 0;
		const float* cpuHistoryBuffer = nullptr;
		uint32_t cpuHistoryHead = 0;
		uint32_t cpuHistoryCount = 0;
		// Inclusive feature-root histories remain aligned with the self-time histories.
		const float* outermostGpuHistoryBuffer = nullptr;
		const float* outermostCpuHistoryBuffer = nullptr;

		float GetHistorySample(uint32_t index) const
		{
			if (!historyBuffer || index >= historyCount)
				return 0.0f;
			return historyBuffer[(historyHead - historyCount + index + kHistorySize) % kHistorySize];
		}

		float GetCpuHistorySample(uint32_t index) const
		{
			if (!cpuHistoryBuffer || index >= cpuHistoryCount)
				return 0.0f;
			return cpuHistoryBuffer[(cpuHistoryHead - cpuHistoryCount + index + kHistorySize) % kHistorySize];
		}

		/** @brief Reads GPU work not already covered by an ancestor in this timer root. */
		float GetOutermostGpuHistorySample(uint32_t index) const
		{
			if (!outermostGpuHistoryBuffer || index >= historyCount)
				return 0.0f;
			return outermostGpuHistoryBuffer[(historyHead - historyCount + index + kHistorySize) % kHistorySize];
		}

		/** @brief Reads CPU work not already covered by an ancestor in this timer root. */
		float GetOutermostCpuHistorySample(uint32_t index) const
		{
			if (!outermostCpuHistoryBuffer || index >= cpuHistoryCount)
				return 0.0f;
			return outermostCpuHistoryBuffer[(cpuHistoryHead - cpuHistoryCount + index + kHistorySize) % kHistorySize];
		}
	};

	struct ExternalGpuTiming
	{
		std::string name;
		RollingHistory history;
		uint32_t frameId = 0;
	};

	struct ExternalGpuSample
	{
		std::string name;
		uint64_t captureEpoch = 0;
		uint32_t frameId = 0;
		float milliseconds = 0;
	};

	enum class CaptureSessionState : uint32_t
	{
		None = 0,
		Running = 1,
		Completed = 2,
		Cancelled = 3
	};

	struct CaptureSessionProgress
	{
		uint64_t sessionId = 0;
		CaptureSessionState state = CaptureSessionState::None;
		uint32_t requestedFrames = 0;
		uint32_t submittedFrames = 0;
		uint32_t resolvedFrames = 0;
		// A resolved frame can contain missing or invalid query data.
		uint32_t invalidGpuFrames = 0;
		uint32_t invalidCpuFrames = 0;
	};

	/** Owner-thread consumer of source-frame publications; callbacks must not wait for I/O. */
	class FrameObserver
	{
	public:
		virtual ~FrameObserver() = default;
		virtual bool WantsCapture() const noexcept = 0;
		virtual bool Finished() const noexcept = 0;
		virtual void Boundary(uint32_t frame) noexcept = 0;
		virtual void Cpu(uint32_t frame, const std::vector<TimerResult>& timers, bool complete) noexcept = 0;
		virtual void Resolved(uint32_t frame, const std::vector<TimerResult>& timers, bool cpuComplete, bool gpuComplete) noexcept = 0;
		/** Flat Present samples can be updated later when their GPU query resolves. */
		virtual void FlatTiming(const Util::FlatFrameTiming::Sample&, uint64_t, bool, bool) noexcept {}
		/** Completed queue contributions; may run on a submission thread and must not re-enter Profiler. */
		virtual void ExternalGpu(uint64_t, std::string_view, uint32_t, float) noexcept {}
		virtual void Stop(const char* reason) noexcept = 0;
	};
	/** Attaches one continuous owner; optional profiling activation is restored on detach. */
	bool SetFrameObserver(FrameObserver* observer, bool enableProfiling = false);
	bool HasFrameObserver() const { return frameObserver != nullptr; }
	bool IsFrameObserver(const FrameObserver* observer) const { return frameObserver == observer; }

	/** @brief Flat timing is opt-in; VR retains the original pass capture lifecycle. */
	void Initialize(ID3D11Device* device, ID3D11DeviceContext* context, bool flatRuntime = false);
	void Release();
	/** Disabling cancels unresolved GPU samples; published histories remain available. */
	void SetUserEnabled(bool a_enabled);
	bool IsUserEnabled() const { return userEnabled.load(std::memory_order_acquire); }
	/** @brief Requests sources for the next frame; concurrent requests combine. */
	void RequestCapture(CaptureMode a_mode = CaptureMode::Both);
	/** Render-thread request for the next capture frame; false immediately releases target queries. */
	void RequestRenderTargetCapture(bool requested);
	/** Allocation-free draw-path gate; target intervals are independent of pass totals. */
	bool IsRenderTargetCaptureActive() const { return renderTargetCaptureActive; }
	/** Owner-thread observations at the existing State::Draw boundary, not hardware draw counts. */
	struct DrawObserver
	{
		virtual ~DrawObserver() = default;
		virtual void Observe(uint32_t shaderType, uint32_t cubeFace) noexcept = 0;
	};
	/** Share one inactive draw-path gate with render-target profiling. */
	bool HasDrawObservers() const { return drawObservationActive.load(std::memory_order_relaxed); }
	/** Scoped owner-thread callers restore the returned observer before destroying it. */
	DrawObserver* SetDrawObserver(DrawObserver* observer) noexcept;
	/** Restore nested observation ownership even when the instrumented engine call exits early. */
	class ScopedDrawObserver
	{
	public:
		ScopedDrawObserver(Profiler* owner, DrawObserver* observer) noexcept :
			owner(owner), previous(owner ? owner->SetDrawObserver(observer) : nullptr) {}
		~ScopedDrawObserver()
		{
			if (owner)
				owner->SetDrawObserver(previous);
		}
		ScopedDrawObserver(const ScopedDrawObserver&) = delete;
		ScopedDrawObserver& operator=(const ScopedDrawObserver&) = delete;

	private:
		Profiler* owner;
		DrawObserver* previous;
	};
	/** Fan an existing draw boundary out to active observers; compute calls do not count as shader draws. */
	void ObserveDraw(uint32_t shaderType, uint32_t depthStencil, uint32_t renderTarget, bool isCompute = false, uint32_t cubeFace = UINT32_MAX);
	/** Record one engine draw using the active profiler frame's shared GPU clock. */
	void CountRenderTargetDraw(uint32_t depthStencil, uint32_t renderTarget);
	/** Owner-thread published view, sharing the existing frame clock but no pass slots. */
	const RenderTargetStats& GetRenderTargetStats() const { return renderTargetStats; }
	/** Number of retained target timestamps; zero after capture is stopped. */
	uint32_t GetRenderTargetQueryCount() const;
	/** Optionally align newly observed scopes with preceding valid inactive frames. */
	bool StartBoundedCapture(uint32_t a_frameCount, bool a_clearHistory, uint64_t& a_sessionId, bool a_alignInactiveFrames = false);
	bool CancelBoundedCapture(uint64_t a_sessionId);
	CaptureSessionProgress GetBoundedCaptureProgress() const;
	/** @brief Owner-thread view; false skips statistics for count/history-only readers. */
	const std::vector<TimerResult>* GetBoundedCaptureResults(uint64_t a_sessionId, bool includeStatistics = true) const;
	bool IsEnabled() const { return IsUserEnabled() && captureActive.load(std::memory_order_acquire); }
	bool IsInitialized() const { return initialized; }
	/** @brief Thread-safe token for active GPU capture; zero disables external queries. */
	uint64_t GetGpuCaptureEpoch() const { return IsUserEnabled() ? gpuCaptureEpoch.load(std::memory_order_acquire) : 0; }
	/** @brief Records valid completions; returns whether the queue-ordered UI accumulator accepted them. */
	bool PublishExternalGpuTiming(uint64_t epoch, std::string_view name, uint32_t frameId, float milliseconds);
	/** @brief Copies external histories so a submission thread cannot invalidate UI samples. */
	std::vector<ExternalGpuTiming> GetExternalGpuTimings() const;
	/** @brief Copies latest published values and their capture epoch without copying histories. */
	std::vector<ExternalGpuSample> GetExternalGpuSamples() const;

	void SetPerfEventCallbacks(PerfEventCallback beginCb, PerfEventCallback endCb)
	{
		beginPerfEvent = std::move(beginCb);
		endPerfEvent = std::move(endCb);
	}

	/** @brief Attempts GPU acquisition once per frame; refusal lasts until EndFrame without blocking CPU timing. */
	void BeginFrame();
	bool BeginPass(std::string_view name, bool fireCallbacks = true, const PassTimingHandle& capture = {});
	void EndPass(bool fireCallbacks = true);
	/** @brief Captures a detail scope without changing legacy nesting, slots, or aggregate rows. */
	bool BeginDetailPass(std::string_view name, const PassTimingHandle& capture) noexcept;
	void EndDetailPass() noexcept;
	bool BeginCpuPass(std::string_view name);
	void EndCpuPass();
	void EndFrame(uint32_t a_frameCount);
	/** @brief Closes flat timing before Present; true grants ownership of the matching completion. */
	bool BeginFlatPresent(uint32_t frameCount, UINT flags, bool supported = true);
	/** @brief Accepts or rejects that Present, then starts the next flat frame. */
	void CompleteFlatPresent(HRESULT result);
	/** Render-thread demand for whole-frame counters until the next Present, without pass capture. */
	void RequestFlatTiming();
	/** @brief Null on VR; flat history retains source IDs while GPU queries are pending. */
	const Util::FlatFrameTiming::History* GetFlatTiming() const { return flatTiming ? &flatTiming->history : nullptr; }

	/** @brief Owner-thread view; false leaves statistics unspecified and avoids calculating them. */
	const std::vector<TimerResult>& GetResults(bool includeStatistics = true) const;
	/** @brief Changes when live histories are reset or removed, invalidating display caches. */
	uint64_t GetHistoryEpoch() const { return historyEpoch; }
	/** @brief Changes on explicit history resets; idle timer retirement preserves graphs. */
	uint64_t GetHistoryResetEpoch() const { return historyResetEpoch; }
	/** @brief Returns the namespace used to group and aggregate a timer name. */
	static std::string_view GetTimerRootName(std::string_view name);
	float GetTotalTimeMs() const { return totalTimeMs; }
	float GetCpuTotalTimeMs() const { return cpuTotalTimeMs; }
	float GetResolvedTotalTimeMs() const { return resolvedTotalMs; }
	float GetResolvedCpuTotalTimeMs() const { return resolvedCpuTotalMs; }
	uint32_t GetCapturedFrameCount() const { return capturedFrameCount; }
	uint32_t GetAcquiredSlots() const { return acquiredSlots; }
	uint32_t GetPeakAcquiredSlots() const { return peakAcquiredSlots; }
	uint32_t GetSlotRefusals() const { return slotRefusals; }
	/** @brief Owner-thread CPU view, independent of GPU queries; false skips statistics. */
	const std::vector<TimerResult>& GetImmediateCpuResults(bool includeStatistics = true) const;
	/** @brief Engine frame stamped on the retained independent CPU publication. */
	uint32_t GetCapturedCpuFrameCount() const { return capturedCpuFrameCount; }
	/** @brief CPU publications since initialization or history reset; zero means no data. */
	uint64_t GetCpuPublicationCount() const { return cpuPublicationCount; }
	/** @brief Sum of CPU self times in the retained publication, including while idle. */
	float GetImmediateCpuTotalTimeMs() const { return immediateCpuTotalMs; }
	/** @brief Cumulative CPU-only/fallback capacity refusals since initialization. */
	uint32_t GetCpuSlotRefusals() const { return cpuSlotRefusals; }
	bool IsCpuCaptureActive() const { return IsEnabled() && Captures(CaptureMode::CPU); }
	void ClearTimers();
	void ClearTimersForFeature(const std::string& featureName);

	class ScopedCpuPass
	{
	public:
		ScopedCpuPass(Profiler* a_profiler, std::string_view a_name)
		{
			if (a_profiler && a_profiler->IsEnabled() && a_profiler->BeginCpuPass(a_name)) {
				profiler = a_profiler;
			}
		}

		~ScopedCpuPass()
		{
			if (profiler) {
				profiler->EndCpuPass();
			}
		}

		ScopedCpuPass(const ScopedCpuPass&) = delete;
		ScopedCpuPass& operator=(const ScopedCpuPass&) = delete;
		ScopedCpuPass(ScopedCpuPass&&) = delete;
		ScopedCpuPass& operator=(ScopedCpuPass&&) = delete;

	private:
		Profiler* profiler = nullptr;
	};

private:
	struct ActiveTimerData
	{
		float gpuMs = 0.0f;
		float topLevelMs = 0.0f;
		float cpuMs = 0.0f;
		float outermostGpuMs = 0.0f;
		float outermostCpuMs = 0.0f;
		bool hasGpu = false;
		bool hasCpu = false;
	};

	struct CompletedCpuTimer
	{
		std::string name;
		float cpuMs = 0.0f;
		float cpuSelfMs = 0.0f;
		bool outermostCpuInRoot = true;
	};

	struct FrameQueries
	{
		RenderTargetStats::Frame renderTargets;
		winrt::com_ptr<ID3D11Query> disjoint;
		winrt::com_ptr<ID3D11Query> wholeFrameBegin;
		winrt::com_ptr<ID3D11Query> wholeFrameEnd;
		uint64_t flatPresentId = 0;
		bool wholeFrameStarted = false;
		struct TimerPair
		{
			winrt::com_ptr<ID3D11Query> begin;
			winrt::com_ptr<ID3D11Query> end;
			std::string name;
			LARGE_INTEGER cpuBegin{};
			float cpuMs = 0.0f;
			float cpuSelfMs = 0.0f;
			double nestedCpuMs = 0.0;
			uint64_t cpuOrdinal = 0;
			int32_t parentSlot = -1;
			uint32_t depth = 0;
			bool ended = false;
			bool outermostGpuInRoot = true;
			bool outermostCpuInRoot = true;
			PassTimingHandle capture;
		};
		std::vector<TimerPair> timers;
		std::vector<TimerPair> detailTimers;
		std::vector<CompletedCpuTimer> cpuTimers;
		std::vector<uint32_t> activeTimerStack;
		std::vector<uint32_t> activeDetailStack;
		uint32_t activeCount = 0;
		uint32_t detailCount = 0;
		uint32_t capturedFrame = 0;
		uint64_t captureSessionId = 0;
		bool capturedCpu = false;
		bool capturedGpu = false;
		bool gpuTimingsIncomplete = false;
		bool timerGrowthFailed = false;
		bool cpuTimingsIncomplete = false;
		bool inFlight = false;
	};

	bool CreateTimestampPair(FrameQueries::TimerPair& timer, const char* category, uint32_t slot);
	bool GrowPassQueries(FrameQueries& frame) noexcept;
	ID3D11DeviceContext* context = nullptr;
	RenderTargetStats renderTargetStats;
	bool renderTargetCaptureRequested = false;
	bool renderTargetCaptureActive = false;
	std::atomic_bool drawObservationActive{ false };
	std::atomic<const void*> drawObserverOwner{ nullptr };
	inline static thread_local unsigned char drawObserverThreadTag;
	DrawObserver* drawObserver = nullptr;
	void UpdateDrawObservationGate() noexcept;
	bool renderTargetCaptureRetained = false;
	bool renderTargetFrameUnavailable = false;
	void StopRenderTargetCapture();

	FrameQueries frames[kFrameLatency];
	struct FlatTiming
	{
		Util::FlatFrameTiming::History history;
		Util::FlatFrameTiming::Sample pending;
		double cpuBeginMs = 0.0;
		double presentStartMs = 0.0;
		uint32_t pendingSlot = 0;
		uint64_t pendingEpoch = 0;
		bool presentPending = false;
		bool pendingEnabled = false;
		bool hasQuerySlot = false;
		bool supported = true;
		bool requested = false;
		bool liveActive = false;
	};
	std::unique_ptr<FlatTiming> flatTiming;
	uint64_t flatSourceEpoch = 0;
	double ReadFlatClockMs() const;
	uint32_t writeFrame = 0;
	uint32_t readFrame = 0;
	bool initialized = false;
	FrameObserver* frameObserver = nullptr;
	bool observerOwnsProfiling = false;
	void DetachFrameObserver(const char* reason, bool restoreProfiling = true);
	uint32_t observerCpuRefusals = 0;
	bool observerCpuIncomplete = false;
	bool frameActive = false;
	bool discardActiveFrame = false;
	std::atomic_bool userEnabled{ false };
	std::atomic<uint8_t> captureRequested{ 0 };
	std::atomic_bool captureActive{ false };
	CaptureMode activeCaptureMode = CaptureMode::None;
	std::atomic<uint64_t> gpuCaptureEpoch{ 0 };
	uint64_t nextGpuCaptureEpoch = 0;
	mutable std::mutex externalGpuMutex;
	struct PendingExternalGpuTiming
	{
		ExternalGpuTiming published;
		uint32_t pendingFrameId;
		float pendingMilliseconds;
	};
	std::vector<PendingExternalGpuTiming> externalGpuTimings;
	void UpdateGpuCaptureEpoch(bool active, bool reset = false);
	// Requires externalGpuMutex; recording admission must also publish its consumer under this lock.
	void UpdateGpuCaptureEpochLocked(bool active, bool reset);
	uint64_t activeCaptureSessionId = 0;
	// Retrying a refused frame at a later pass would record earlier GPU work as zero.
	bool gpuAcquisitionBlocked = false;
	// Each successful BeginPass owns either a GPU interval or a CPU fallback scope.
	std::vector<bool> activePassUsesGpu;
	double cpuTicksToMs = 0.0;

	PerfEventCallback beginPerfEvent;
	PerfEventCallback endPerfEvent;

	mutable std::vector<TimerResult> results;
	mutable bool resultsStatisticsDirty = true;
	uint64_t historyEpoch = 0;
	uint64_t historyResetEpoch = 0;

	struct CpuTimer
	{
		std::string name;
		LARGE_INTEGER cpuBegin{};
		double nestedCpuMs = 0.0;
		uint64_t ordinal = 0;
		bool outermostCpuInRoot = true;
	};

	struct KnownTimer
	{
		std::string name;
		RollingHistory gpu;
		RollingHistory cpu;
		RollingHistory outermostGpu;
		RollingHistory outermostCpu;
		bool hasGpu = false;
		bool hasCpu = false;
		uint64_t lastSampleCycle = 0;
	};
	struct CaptureKnownTimer
	{
		std::string name;
		RollingHistory gpu;
		RollingHistory cpu;
		RollingHistory outermostGpu;
		RollingHistory outermostCpu;
		float topLevelMs = 0.0f;
		bool hasGpu = false;
		bool hasCpu = false;
	};
	std::vector<KnownTimer> knownTimers;
	std::unordered_map<std::string, size_t> knownTimerIndex;
	uint64_t collectedDetailedCycles = 0;
	std::vector<CpuTimer> activeCpuTimers;
	std::vector<CompletedCpuTimer> completedCpuTimers;
	uint64_t nextCpuOrdinal = 0;
	float totalTimeMs = 0.0f;
	float cpuTotalTimeMs = 0.0f;
	// Resolve-consistent totals remain paired with results while live totals idle at zero.
	float resolvedTotalMs = 0.0f;
	float resolvedCpuTotalMs = 0.0f;
	uint32_t capturedFrameCount = 0;
	uint32_t acquiredSlotsThisFrame = 0;
	uint32_t acquiredSlots = 0;
	uint32_t peakAcquiredSlots = 0;
	uint32_t slotRefusals = 0;
	uint64_t nextCaptureSessionId = 1;
	CaptureSessionProgress boundedCapture;
	bool boundedCaptureAlignInactiveFrames = false;
	std::vector<CaptureKnownTimer> boundedCaptureTimers;
	std::unordered_map<std::string, size_t> boundedCaptureTimerIndex;
	mutable std::vector<TimerResult> boundedCaptureResults;
	mutable bool boundedStatisticsDirty = true;

	struct ImmediateCpuTimer
	{
		std::string name;
		RollingHistory history;
		RollingHistory outermost;
		uint64_t lastSampleCycle = 0;
		bool active = false;
	};
	std::vector<ImmediateCpuTimer> immediateCpuTimers;
	std::unordered_map<std::string, size_t> immediateCpuTimerIndex;
	mutable std::vector<TimerResult> immediateCpuResults;
	mutable bool immediateCpuStatisticsDirty = true;
	uint32_t capturedCpuFrameCount = 0;
	uint64_t cpuPublicationCount = 0;
	float immediateCpuTotalMs = 0.0f;
	uint32_t cpuSlotRefusals = 0;
	FrameObserver* externalGpuObserver = nullptr;  // Protected through callback completion by externalGpuMutex.

	bool Captures(CaptureMode a_mode) const
	{
		return (static_cast<uint8_t>(activeCaptureMode) & static_cast<uint8_t>(a_mode)) != 0;
	}
	void LatchCaptureRequest();
	bool BeginFallbackCpuPass(std::string_view name, bool fireCallbacks);
	void PublishImmediateCpuResults(uint32_t a_frameCount);
	void RebuildImmediateCpuResults();
	void ClearImmediateCpuResults();

	bool CollectResults();
	bool CollectPassResults(FrameQueries& frame, const D3D11_QUERY_DATA_TIMESTAMP_DISJOINT& disjointData, HRESULT disjointResult);
	PassTimingHandle ClaimCapture(const PassTimingHandle& capture, bool detailOnly) noexcept;
	void IssueTimestamp(ID3D11Query* query, const FrameQueries::TimerPair& timer, bool opening) noexcept;
	static void InvalidateCapture(const PassTimingHandle& capture, const char* reason) noexcept;
	static void CompleteCapturedCpu(FrameQueries::TimerPair& timer) noexcept;
	static void CompleteCapturedGpu(FrameQueries::TimerPair& timer, double inclusiveMs, double selfMs, const char* failure) noexcept;
	static void BindCapturedFrame(FrameQueries::TimerPair& timer, uint32_t frame) noexcept;
	static void CancelFrameCaptures(FrameQueries& frame, const char* reason) noexcept;
	KnownTimer& GetOrCreateTimer(const std::string& name);
	void RetireStaleTimers();
	void RebuildTimerIndex();
	void RebuildResults(const std::unordered_map<std::string, ActiveTimerData>* activeTimers);
	void StoreBoundedCaptureResults(
		const std::unordered_map<std::string, ActiveTimerData>& a_activeTimers,
		bool a_gpuCycleResolved,
		bool a_cpuCycleResolved);
	void RebuildBoundedCaptureResults();
	void StoreCompletedCpuTimers(FrameQueries& frame);
	bool HasActiveGpuAncestorWithSameRoot(std::string_view name) const;
	bool HasActiveCpuAncestorWithSameRoot(std::string_view name) const;
	void AddCpuChildTime(uint64_t childOrdinal, double coveredMs);
	void ResetFrameState(FrameQueries& frame);
	void ResetPendingFrames();
	static bool HasPendingFrameData(const FrameQueries& frame);
};

#define CS_PROFILE_SCOPE_CONCAT_INNER(a, b) a##b
#define CS_PROFILE_SCOPE_CONCAT(a, b) CS_PROFILE_SCOPE_CONCAT_INNER(a, b)
#define CS_PROFILE_CPU_SCOPE(name) Profiler::ScopedCpuPass CS_PROFILE_SCOPE_CONCAT(csCpuProfileScope_, __LINE__)(globals::profiler, name)
