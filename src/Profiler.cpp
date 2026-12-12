#include "Profiler.h"
#include "Utils/ProfilerTiming.h"
#include "Utils/ResourceName.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <spdlog/spdlog.h>
#include <unordered_map>
#include <utility>

namespace
{
	bool IsValidProfilerSample(float ms)
	{
		return Util::ProfilerTiming::IsValidSample(ms);
	}

	bool HasSameProfilerRoot(std::string_view left, std::string_view right)
	{
		return Profiler::GetTimerRootName(left) == Profiler::GetTimerRootName(right);
	}

	void PushAlignedProfilerSamples(
		Profiler::RollingHistory& fullHistory,
		Profiler::RollingHistory& outermostHistory,
		float fullMs,
		float outermostMs)
	{
		fullHistory.PushSample(fullMs);
		outermostHistory.PushSample(outermostMs);
	}

	void IncrementSaturating(uint64_t& value)
	{
		if (value != std::numeric_limits<uint64_t>::max())
			++value;
	}

	void BindGpuHistory(Profiler::TimerResult& result, const Profiler::RollingHistory& history, const Profiler::RollingHistory& outermost)
	{
		result.historyBuffer = history.history;
		result.outermostGpuHistoryBuffer = outermost.history;
		result.historyHead = history.head;
		result.historyCount = history.count;
	}

	void BindCpuHistory(Profiler::TimerResult& result, const Profiler::RollingHistory& history, const Profiler::RollingHistory& outermost)
	{
		result.cpuHistoryBuffer = history.history;
		result.outermostCpuHistoryBuffer = outermost.history;
		result.cpuHistoryHead = history.head;
		result.cpuHistoryCount = history.count;
	}

	void UpdateStatistics(std::vector<Profiler::TimerResult>& results, bool& dirty)
	{
		if (!dirty)
			return;
		for (auto& result : results) {
			if (result.hasGpu) {
				const auto stats = Util::ProfilerTiming::CalculateStatistics({ result.historyBuffer, result.historyCount });
				result.avgMs = stats.average;
				result.p95Ms = stats.p95;
				result.p99Ms = stats.p99;
			}
			if (result.hasCpu) {
				const auto stats = Util::ProfilerTiming::CalculateStatistics({ result.cpuHistoryBuffer, result.cpuHistoryCount });
				result.cpuAvgMs = stats.average;
				result.cpuP95Ms = stats.p95;
				result.cpuP99Ms = stats.p99;
			}
		}
		dirty = false;
	}
}

std::string_view Profiler::GetTimerRootName(std::string_view name)
{
	const auto separator = name.find("::");
	return separator == std::string_view::npos ? name : name.substr(0, separator);
}

Util::ProfilerTiming::Statistics Profiler::RollingHistory::GetStatistics() const
{
	if (count == 0)
		return { lastMs, lastMs, lastMs };
	return Util::ProfilerTiming::CalculateStatistics({ history, count });
}

const std::vector<Profiler::TimerResult>& Profiler::GetResults(bool includeStatistics) const
{
	if (includeStatistics)
		UpdateStatistics(results, resultsStatisticsDirty);
	return results;
}

const std::vector<Profiler::TimerResult>& Profiler::GetImmediateCpuResults(bool includeStatistics) const
{
	if (includeStatistics)
		UpdateStatistics(immediateCpuResults, immediateCpuStatisticsDirty);
	return immediateCpuResults;
}

void Profiler::ResetFrameState(FrameQueries& frame)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	DiscardRenderMapFrameTimings(frame);
#endif
	if (frame.renderTargets.tracked || !frame.renderTargets.spans.empty())
		RenderTargetStats::ResetFrame(frame.renderTargets);
	CancelFrameCaptures(frame, "capture_reset");
	frame.activeCount = 0;
	frame.detailCount = 0;
	frame.activeTimerStack.clear();
	frame.activeDetailStack.clear();
	frame.inFlight = false;
	frame.cpuTimers.clear();
	frame.captureSessionId = 0;
	frame.capturedCpu = false;
	frame.gpuTimingsIncomplete = false;
	frame.cpuTimingsIncomplete = false;
	frame.flatPresentId = 0;
	frame.wholeFrameStarted = false;
}

bool Profiler::HasPendingFrameData(const FrameQueries& frame)
{
	return frame.inFlight || !frame.cpuTimers.empty();
}

void Profiler::ResetPendingFrames()
{
	for (uint32_t i = 0; i < kFrameLatency; i++) {
		// An open GPU scope still relies on the current slot's query stack.
		if (frameActive && i == writeFrame)
			continue;
		ResetFrameState(frames[i]);
	}
}

void Profiler::Initialize(ID3D11Device* device, ID3D11DeviceContext* a_context, bool a_flatRuntime)
{
	Release();
	if (a_flatRuntime) {
		flatTiming = std::make_unique<FlatTiming>();
		flatTiming->history.epoch = ++flatSourceEpoch;
	}

	context = a_context;

	LARGE_INTEGER freq;
	QueryPerformanceFrequency(&freq);
	cpuTicksToMs = 1000.0 / static_cast<double>(freq.QuadPart);

	uint32_t failedQueries = 0;
	HRESULT firstFailure = S_OK;
	const auto createQuery = [&](D3D11_QUERY type, winrt::com_ptr<ID3D11Query>& query, const char* name) {
		D3D11_QUERY_DESC desc{ type, 0 };
		const HRESULT result = device->CreateQuery(&desc, query.put());
		if (FAILED(result)) {
			if (failedQueries++ == 0)
				firstFailure = result;
			return;
		}
		Util::SetResourceName(query.get(), name);
	};

	for (auto& frame : frames) {
		createQuery(D3D11_QUERY_TIMESTAMP_DISJOINT, frame.disjoint, "Profiler::Disjoint");
		if (flatTiming) {
			createQuery(D3D11_QUERY_TIMESTAMP, frame.wholeFrameBegin, "Profiler::WholeFrame Begin");
			createQuery(D3D11_QUERY_TIMESTAMP, frame.wholeFrameEnd, "Profiler::WholeFrame End");
		}

		frame.timers.resize(kMaxTimers);
		frame.activeTimerStack.reserve(kMaxTimers);
		for (auto& timer : frame.timers) {
			createQuery(D3D11_QUERY_TIMESTAMP, timer.begin, "Profiler::Pass Begin");
			createQuery(D3D11_QUERY_TIMESTAMP, timer.end, "Profiler::Pass End");
		}
		frame.cpuTimers.reserve(kMaxTimers);
		ResetFrameState(frame);
	}
	if (failedQueries)
		spdlog::warn("Profiler could not create {} GPU queries (first HRESULT 0x{:08X}); available queries and CPU timing remain enabled",
			failedQueries, static_cast<uint32_t>(firstFailure));

	writeFrame = 0;
	readFrame = 0;
	frameActive = false;
	resolvedTotalMs = 0.0f;
	resolvedCpuTotalMs = 0.0f;
	capturedFrameCount = 0;
	acquiredSlotsThisFrame = 0;
	acquiredSlots = 0;
	peakAcquiredSlots = 0;
	slotRefusals = 0;
	initialized = true;
	// Preserve the user's preference across renderer/device reinitialization.
	captureRequested.store(false, std::memory_order_release);
	captureActive.store(false, std::memory_order_release);
	boundedCapture = {};
	boundedCaptureTimers.clear();
	boundedCaptureTimerIndex.clear();
	boundedCaptureResults.clear();
	activePassUsesGpu.clear();
#ifdef DEVBENCH_BRIDGE_ENABLED
	activePassUsesGpu.reserve(kMaxTimers);
#endif
	activeCaptureMode = CaptureMode::None;
	activeCaptureSessionId = 0;
	gpuAcquisitionBlocked = false;
	ClearImmediateCpuResults();
	cpuSlotRefusals = 0;
}

void Profiler::Release()
{
	DetachFrameObserver("device_released");
	StopRenderTargetCapture();
	++historyEpoch;
	UpdateGpuCaptureEpoch(false, true);
	if (flatTiming && frameActive && context)
		context->End(frames[writeFrame].disjoint.get());
	for (auto& frame : frames) {
		CancelFrameCaptures(frame, "device_released");
		frame.disjoint = nullptr;
		frame.wholeFrameBegin = nullptr;
		frame.wholeFrameEnd = nullptr;
		frame.timers.clear();
		frame.detailTimers.clear();
		frame.activeTimerStack.clear();
		frame.activeDetailStack.clear();
		frame.cpuTimers.clear();
		frame.activeCount = 0;
		frame.detailCount = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		frame.pendingRenderMapEventTimings = 0;
#endif
		frame.inFlight = false;
	}
	results.clear();
	knownTimers.clear();
	knownTimerIndex.clear();
	collectedDetailedCycles = 0;
	activeCpuTimers.clear();
	completedCpuTimers.clear();
	totalTimeMs = 0.0f;
	cpuTotalTimeMs = 0.0f;
	resolvedTotalMs = 0.0f;
	resolvedCpuTotalMs = 0.0f;
	capturedFrameCount = 0;
	acquiredSlotsThisFrame = 0;
	acquiredSlots = 0;
	peakAcquiredSlots = 0;
	slotRefusals = 0;
	frameActive = false;
	initialized = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	{
		std::scoped_lock timingLock(renderMapTimingMutex);
		renderMapTimingCapture.store(false, std::memory_order_release);
		renderMapTimingDrain.store(false, std::memory_order_release);
		pendingRenderMapEventTimings.store(0, std::memory_order_release);
		renderMapTimingSnapshot = {};
		renderMapTimingSnapshotAvailable = false;
	}
#endif
	context = nullptr;
	// Preserve userEnabled; Initialize() reuses it after device recreation.
	captureRequested.store(false, std::memory_order_release);
	captureActive.store(false, std::memory_order_release);
	boundedCapture = {};
	boundedCaptureTimers.clear();
	boundedCaptureTimerIndex.clear();
	boundedCaptureResults.clear();
	activePassUsesGpu.clear();
	activeCaptureMode = CaptureMode::None;
	activeCaptureSessionId = 0;
	gpuAcquisitionBlocked = false;
	ClearImmediateCpuResults();
	cpuSlotRefusals = 0;
	if (flatTiming)
		flatSourceEpoch = flatTiming->history.epoch + 1;
	flatTiming.reset();
}

void Profiler::SetUserEnabled(bool a_enabled)
{
	userEnabled.store(a_enabled, std::memory_order_release);
	if (!a_enabled) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!renderMapTimingCapture.load(std::memory_order_acquire) && !renderMapTimingDrain.load(std::memory_order_acquire)) {
			std::scoped_lock timingLock(renderMapTimingMutex);
			if (!renderMapTimingCapture.load(std::memory_order_acquire) && !renderMapTimingDrain.load(std::memory_order_acquire)) {
				renderMapTimingSnapshot.timers.clear();
				renderMapTimingSnapshotAvailable = false;
			}
		}
#endif
		DetachFrameObserver("profiling_disabled", false);
		StopRenderTargetCapture();
		UpdateGpuCaptureEpoch(false);
		if (flatTiming) {
			flatTiming->history.Reset();
			flatTiming->cpuBeginMs = 0.0;
			frames[writeFrame].wholeFrameStarted = false;
		}
		for (auto& frame : frames)
			CancelFrameCaptures(frame, "profiler_disabled");
		captureRequested.store(false, std::memory_order_release);
		captureActive.store(false, std::memory_order_release);
		if (boundedCapture.state == CaptureSessionState::Running)
			boundedCapture.state = CaptureSessionState::Cancelled;
	}
}

void Profiler::StopRenderTargetCapture()
{
	renderTargetCaptureRequested = false;
	renderTargetFrameUnavailable = false;
	if (!renderTargetCaptureRetained)
		return;
	renderTargetCaptureRetained = false;
	renderTargetCaptureActive = false;
	for (auto& frame : frames)
		frame.renderTargets = {};
	renderTargetStats.Clear();
}

void Profiler::RequestRenderTargetCapture(bool requested)
{
	if (!requested || !initialized || !IsUserEnabled()) {
		StopRenderTargetCapture();
		return;
	}
	renderTargetCaptureRequested = true;
	renderTargetCaptureRetained = true;
	RequestCapture(CaptureMode::GPU);
}

void Profiler::CountRenderTargetDraw(uint32_t depthStencil, uint32_t renderTarget)
{
	if (!renderTargetCaptureActive || renderTargetFrameUnavailable || !IsEnabled() || !Captures(CaptureMode::GPU))
		return;
	if (!frameActive && gpuAcquisitionBlocked) {
		renderTargetFrameUnavailable = true;
		return;
	}
	if (!frameActive)
		BeginFrame();
	if (frameActive)
		renderTargetStats.CountDraw(frames[writeFrame].renderTargets, context, depthStencil, renderTarget);
	else
		renderTargetFrameUnavailable = true;
}

uint32_t Profiler::GetRenderTargetQueryCount() const
{
	uint32_t count = 0;
	for (const auto& frame : frames)
		for (const auto& span : frame.renderTargets.spans)
			count += static_cast<uint32_t>(static_cast<bool>(span.begin)) + static_cast<uint32_t>(static_cast<bool>(span.end));
	return count;
}

void Profiler::RequestCapture(CaptureMode a_mode)
{
	if (!IsUserEnabled())
		return;

	const auto sources = static_cast<uint8_t>(a_mode);
	if (sources <= static_cast<uint8_t>(CaptureMode::Both))
		captureRequested.fetch_or(sources, std::memory_order_release);
}

void Profiler::UpdateGpuCaptureEpoch(bool active, bool reset)
{
	if (!reset && active == (gpuCaptureEpoch.load(std::memory_order_acquire) != 0))
		return;
	std::scoped_lock lock(externalGpuMutex);
	const auto previous = gpuCaptureEpoch.load(std::memory_order_relaxed);
	if (reset || (active && previous == 0))
		externalGpuTimings.clear();
	if (active && (reset || previous == 0))
		gpuCaptureEpoch.store(++nextGpuCaptureEpoch, std::memory_order_release);
	else if (!active)
		gpuCaptureEpoch.store(0, std::memory_order_release);
}

bool Profiler::PublishExternalGpuTiming(uint64_t epoch, std::string_view name, uint32_t frameId, float milliseconds)
{
	if (!epoch || epoch != GetGpuCaptureEpoch() || name.empty() || !IsValidProfilerSample(milliseconds))
		return false;
	std::scoped_lock lock(externalGpuMutex);
	if (epoch != GetGpuCaptureEpoch())
		return false;
	auto found = std::find_if(externalGpuTimings.begin(), externalGpuTimings.end(), [&](const auto& timing) { return timing.published.name == name; });
	if (found == externalGpuTimings.end()) {
		if (externalGpuTimings.size() >= kMaxDetailTimers)
			return false;
		externalGpuTimings.push_back({ { std::string(name), {}, frameId }, frameId, milliseconds });
		return true;
	}
	if (found->pendingFrameId == frameId) {
		const float combined = found->pendingMilliseconds + milliseconds;
		if (!IsValidProfilerSample(combined))
			return false;
		found->pendingMilliseconds = combined;
	} else {
		if (static_cast<int32_t>(frameId - found->pendingFrameId) < 0)
			return false;
		// Advancing the queue's frame closes all same-frame eye and region contributions.
		found->published.history.PushSample(found->pendingMilliseconds);
		found->published.frameId = found->pendingFrameId;
		found->pendingFrameId = frameId;
		found->pendingMilliseconds = milliseconds;
	}
	return true;
}

std::vector<Profiler::ExternalGpuTiming> Profiler::GetExternalGpuTimings() const
{
	std::scoped_lock lock(externalGpuMutex);
	std::vector<ExternalGpuTiming> timings;
	timings.reserve(externalGpuTimings.size());
	for (const auto& timing : externalGpuTimings)
		if (timing.published.history.count)
			timings.push_back(timing.published);
	return timings;
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Profiler::DiscardRenderMapFrameTimings(FrameQueries& frame)
{
	if (frame.pendingRenderMapEventTimings == 0)
		return;
	std::scoped_lock timingLock(renderMapTimingMutex);
	for (auto& timer : std::span(frame.timers).first(frame.activeCount)) {
		if (!timer.hasRenderMapEventSequence)
			continue;
		auto& eventTimings = renderMapTimingSnapshot.eventTimings;
		const auto found = std::lower_bound(eventTimings.begin(), eventTimings.end(), timer.renderMapEventSequence,
			[](const auto& a_timing, std::uint64_t a_sequence) { return a_timing.eventSequence < a_sequence; });
		if (found != eventTimings.end() && found->eventSequence == timer.renderMapEventSequence) {
			found->profilerFrame = frame.capturedFrame;
			found->status = RenderMapEventTimingStatus::kQueryUnavailable;
		}
		timer.hasRenderMapEventSequence = false;
	}
	pendingRenderMapEventTimings.fetch_sub(std::exchange(frame.pendingRenderMapEventTimings, 0u), std::memory_order_acq_rel);
}

void Profiler::RetireFailedRenderMapFrameTimings(FrameQueries& frame) noexcept
{
	std::scoped_lock timingLock(renderMapTimingMutex);
	if (renderMapTimingCapture.load(std::memory_order_acquire) || renderMapTimingDrain.load(std::memory_order_acquire)) {
		renderMapTimingSnapshot.profilerFrame = frame.capturedFrame;
		renderMapTimingSnapshot.gpuFrameValid = false;
		renderMapTimingSnapshot.cpuFrameValid = false;
		renderMapTimingSnapshot.timers.clear();
		renderMapTimingSnapshotAvailable = true;
	}
	if (frame.pendingRenderMapEventTimings != 0)
		pendingRenderMapEventTimings.fetch_sub(std::exchange(frame.pendingRenderMapEventTimings, 0u), std::memory_order_acq_rel);
}

void Profiler::SetRenderMapTimingCapture(bool a_enabled)
{
	std::scoped_lock timingLock(renderMapTimingMutex);
	if (a_enabled) {
		renderMapTimingSnapshot = {};
		try { renderMapTimingSnapshot.eventTimings.reserve(kMaximumRenderMapEventTimings); }
		catch (...) { renderMapTimingSnapshot.eventTimingsTruncated = true; }
		renderMapTimingSnapshotAvailable = true;
		pendingRenderMapEventTimings.store(0, std::memory_order_release);
		renderMapTimingDrain.store(false, std::memory_order_release);
		renderMapTimingCapture.store(true, std::memory_order_release);
		captureRequested.fetch_or(static_cast<std::uint8_t>(CaptureMode::GPU), std::memory_order_release);
	} else {
		renderMapTimingCapture.store(false, std::memory_order_release);
		// Keep the snapshot protected from UI-disable cleanup until DevBench copies it, even when no queries remain.
		renderMapTimingDrain.store(true, std::memory_order_release);
	}
}

bool Profiler::CopyRenderMapTimingSnapshot(RenderMapTimingSnapshot& a_snapshot) const
{
	std::scoped_lock timingLock(renderMapTimingMutex);
	if (!renderMapTimingSnapshotAvailable)
		return false;
	a_snapshot = renderMapTimingSnapshot;
	return true;
}

bool Profiler::ShouldSampleRenderMapDraw() noexcept
{
	try {
		if (!renderMapTimingCapture.load(std::memory_order_acquire) || !initialized || !context)
			return false;
		if (!frameActive) BeginFrame();
		if (!frameActive || !Captures(CaptureMode::GPU)) return false;
		++renderMapDrawOrdinal;
		if ((renderMapDrawOrdinal % 128u) != 0u || renderMapDrawSamples >= 8u) return false;
		++renderMapDrawSamples;
		return true;
	} catch (...) { return false; }
}

bool Profiler::BeginRenderMapDrawSample(std::uint64_t a_eventSequence) noexcept
{
	try {
		if (!renderMapTimingCapture.load(std::memory_order_acquire)) return false;
		std::scoped_lock timingLock(renderMapTimingMutex);
		if (!renderMapTimingCapture.load(std::memory_order_acquire)) return false;
		auto& eventTimings = renderMapTimingSnapshot.eventTimings;
		if (eventTimings.size() >= kMaximumRenderMapEventTimings || eventTimings.capacity() < kMaximumRenderMapEventTimings) {
			renderMapTimingSnapshot.eventTimingsTruncated = true;
			return false;
		}
		if (!BeginPass("RenderMap::SampledDrawDispatch", false)) {
			try {
				eventTimings.push_back({ .eventSequence = a_eventSequence, .status = RenderMapEventTimingStatus::kQueryUnavailable });
			} catch (...) {
				renderMapTimingSnapshot.eventTimingsTruncated = true;
			}
			return false;
		}
		if (activePassUsesGpu.empty() || !activePassUsesGpu.back() || !frameActive || frames[writeFrame].activeTimerStack.empty()) {
			EndPass(false);
			try {
				eventTimings.push_back({ .eventSequence = a_eventSequence, .status = RenderMapEventTimingStatus::kQueryUnavailable });
			} catch (...) {
				renderMapTimingSnapshot.eventTimingsTruncated = true;
			}
			return false;
		}
		try {
			eventTimings.push_back({ .eventSequence = a_eventSequence, .status = RenderMapEventTimingStatus::kPending });
		} catch (...) {
			EndPass(false);
			renderMapTimingSnapshot.eventTimingsTruncated = true;
			return false;
		}
		auto& timer = frames[writeFrame].timers[frames[writeFrame].activeTimerStack.back()];
		timer.renderMapEventSequence = a_eventSequence;
		timer.hasRenderMapEventSequence = true;
		++frames[writeFrame].pendingRenderMapEventTimings;
		pendingRenderMapEventTimings.fetch_add(1, std::memory_order_acq_rel);
		return true;
	} catch (...) { return false; }
}

bool Profiler::IsRenderMapTimingDrained() const noexcept
{
	return !renderMapTimingCapture.load(std::memory_order_acquire) && pendingRenderMapEventTimings.load(std::memory_order_acquire) == 0;
}
void Profiler::FinishRenderMapTimingDrain() noexcept { renderMapTimingDrain.store(false, std::memory_order_release); }
std::uint32_t Profiler::GetPendingRenderMapEventTimingCount() const noexcept { return pendingRenderMapEventTimings.load(std::memory_order_acquire); }
#endif

void Profiler::LatchCaptureRequest()
{
	renderTargetFrameUnavailable = false;
	gpuAcquisitionBlocked = false;
// RenderMap contributes a GPU-only request directly to activeCaptureMode below.
	const auto requested = captureRequested.exchange(0, std::memory_order_acq_rel);
	activeCaptureMode = IsUserEnabled() ? static_cast<CaptureMode>(requested) : CaptureMode::None;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (renderMapTimingCapture.load(std::memory_order_acquire))
		activeCaptureMode = static_cast<CaptureMode>(static_cast<std::uint8_t>(activeCaptureMode) | static_cast<std::uint8_t>(CaptureMode::GPU));
#endif
	if (frameObserver && IsUserEnabled() && frameObserver->WantsCapture())
		activeCaptureMode = CaptureMode::Both;
	activeCaptureSessionId = IsUserEnabled() && boundedCapture.state == CaptureSessionState::Running &&
	                                 boundedCapture.submittedFrames < boundedCapture.requestedFrames ?
	                             boundedCapture.sessionId :
	                             0;
	if (activeCaptureSessionId != 0)
		activeCaptureMode = CaptureMode::Both;
	captureActive.store(activeCaptureMode != CaptureMode::None, std::memory_order_release);
	UpdateGpuCaptureEpoch(Captures(CaptureMode::GPU));
	renderTargetCaptureActive = renderTargetCaptureRequested && Captures(CaptureMode::GPU);
	renderTargetCaptureRequested = false;
}

bool Profiler::StartBoundedCapture(uint32_t a_frameCount, bool a_clearHistory, uint64_t& a_sessionId, bool a_alignInactiveFrames)
{
	a_sessionId = 0;
	if (!initialized || !IsUserEnabled() || a_frameCount == 0 || a_frameCount > kHistorySize ||
		boundedCapture.state == CaptureSessionState::Running || frameObserver) {
		return false;
	}

	if (a_clearHistory)
		ClearTimers();

	boundedCapture = {
		.sessionId = nextCaptureSessionId++,
		.state = CaptureSessionState::Running,
		.requestedFrames = a_frameCount,
	};
	boundedCaptureAlignInactiveFrames = a_alignInactiveFrames;
	boundedCaptureTimers.clear();
	boundedCaptureTimerIndex.clear();
	boundedCaptureResults.clear();
	a_sessionId = boundedCapture.sessionId;
	RequestCapture();
	return true;
}

bool Profiler::SetFrameObserver(FrameObserver* observer, bool enableProfiling)
{
	if (observer && (!initialized || (!IsUserEnabled() && !enableProfiling) || frameObserver ||
						boundedCapture.state == CaptureSessionState::Running))
		return false;
	DetachFrameObserver("detached");
	if (observer) {
		observerOwnsProfiling = !IsUserEnabled();
		if (observerOwnsProfiling)
			SetUserEnabled(true);
		frameObserver = observer;
	}
	observerCpuRefusals = cpuSlotRefusals;
	observerCpuIncomplete = false;
	return true;
}

void Profiler::DetachFrameObserver(const char* reason, bool restoreProfiling)
{
	auto* previous = std::exchange(frameObserver, nullptr);
	const bool ownedProfiling = std::exchange(observerOwnsProfiling, false);
	if (previous)
		previous->Stop(reason);
	if (ownedProfiling && restoreProfiling)
		SetUserEnabled(false);
}

bool Profiler::CancelBoundedCapture(uint64_t a_sessionId)
{
	if (boundedCapture.state != CaptureSessionState::Running || boundedCapture.sessionId != a_sessionId)
		return false;
	boundedCapture.state = CaptureSessionState::Cancelled;
	return true;
}

Profiler::CaptureSessionProgress Profiler::GetBoundedCaptureProgress() const
{
	return boundedCapture;
}

const std::vector<Profiler::TimerResult>* Profiler::GetBoundedCaptureResults(uint64_t a_sessionId, bool includeStatistics) const
{
	if (boundedCapture.sessionId == 0 || boundedCapture.sessionId != a_sessionId)
		return nullptr;
	if (includeStatistics)
		UpdateStatistics(boundedCaptureResults, boundedStatisticsDirty);
	return &boundedCaptureResults;
}

void Profiler::ClearTimers()
{
	DetachFrameObserver("profiler_history_cleared");
	StopRenderTargetCapture();
	++historyEpoch;
	UpdateGpuCaptureEpoch(GetGpuCaptureEpoch() != 0, true);
	if (flatTiming) {
		flatTiming->history.Reset();
		flatTiming->cpuBeginMs = 0.0;
		frames[writeFrame].wholeFrameStarted = false;
	}
	ClearImmediateCpuResults();
	results.clear();
	knownTimers.clear();
	knownTimerIndex.clear();
	collectedDetailedCycles = 0;
	// Open scopes still need to unwind; invalidating names prevents their republication.
	for (auto& timer : activeCpuTimers)
		timer.name.clear();
	if (frameActive) {
		for (auto& timer : frames[writeFrame].timers)
			timer.name.clear();
	}
	if (boundedCapture.state == CaptureSessionState::Running)
		boundedCapture.state = CaptureSessionState::Cancelled;
	completedCpuTimers.clear();
	totalTimeMs = 0.0f;
	cpuTotalTimeMs = 0.0f;
	resolvedTotalMs = 0.0f;
	resolvedCpuTotalMs = 0.0f;
	capturedFrameCount = 0;
	if (!frameActive)
		acquiredSlotsThisFrame = 0;
	acquiredSlots = 0;

	ResetPendingFrames();
}

void Profiler::ClearTimersForFeature(const std::string& featureName)
{
	DetachFrameObserver("profiler_history_cleared");
	++historyEpoch;
	std::string prefix = featureName + "::";
	{
		std::scoped_lock lock(externalGpuMutex);
		std::erase_if(externalGpuTimings, [&prefix](const auto& timing) { return timing.published.name.starts_with(prefix); });
		if (gpuCaptureEpoch.load(std::memory_order_relaxed))
			gpuCaptureEpoch.store(++nextGpuCaptureEpoch, std::memory_order_release);
	}
	std::erase_if(immediateCpuTimers, [&prefix](const ImmediateCpuTimer& timer) {
		return timer.name.starts_with(prefix);
	});
	RebuildImmediateCpuResults();
	std::erase_if(knownTimers, [&prefix](const KnownTimer& kt) {
		return kt.name.starts_with(prefix);
	});
	std::erase_if(results, [&prefix](const TimerResult& result) {
		return result.name.starts_with(prefix);
	});
	std::erase_if(completedCpuTimers, [&prefix](const CompletedCpuTimer& timer) {
		return timer.name.starts_with(prefix);
	});
	for (auto& timer : activeCpuTimers) {
		if (timer.name.starts_with(prefix)) {
			timer.name.clear();
		}
	}
	for (auto& frame : frames) {
		std::erase_if(frame.cpuTimers, [&prefix](const CompletedCpuTimer& timer) {
			return timer.name.starts_with(prefix);
		});
		for (auto& timer : frame.timers) {
			if (timer.name.starts_with(prefix)) {
				InvalidateCapture(timer.capture, "feature_timers_cleared");
				timer.capture.reset();
				timer.name.clear();
			}
		}
		for (auto& timer : frame.detailTimers) {
			if (timer.name.starts_with(prefix)) {
				InvalidateCapture(timer.capture, "feature_timers_cleared");
				timer.capture.reset();
				timer.name.clear();
			}
		}
	}

	RebuildTimerIndex();
	// Erasing timers can move surviving histories even when their samples are unchanged.
	for (auto& result : results) {
		const auto& timer = knownTimers[knownTimerIndex.at(result.name)];
		if (timer.hasGpu)
			BindGpuHistory(result, timer.gpu, timer.outermostGpu);
		if (timer.hasCpu)
			BindCpuHistory(result, timer.cpu, timer.outermostCpu);
	}
	resultsStatisticsDirty = true;
}

void Profiler::BeginFrame()
{
	if (!initialized || !context || frameActive || gpuAcquisitionBlocked || (!IsEnabled() && !IsRenderMapTimingCaptureActive()) || !Captures(CaptureMode::GPU))
		return;

	if (!CollectResults()) {
		gpuAcquisitionBlocked = true;
		return;
	}

	auto& frame = frames[writeFrame];
	if (!frame.disjoint) {
		gpuAcquisitionBlocked = true;
		return;
	}
	ResetFrameState(frame);
	frame.inFlight = true;
	if (activeCaptureSessionId == boundedCapture.sessionId && activeCaptureSessionId != 0 &&
		boundedCapture.state == CaptureSessionState::Running &&
		boundedCapture.submittedFrames < boundedCapture.requestedFrames) {
		frame.captureSessionId = boundedCapture.sessionId;
		boundedCapture.submittedFrames++;
	}
	frameActive = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
	renderMapDrawOrdinal = 0;
	renderMapDrawSamples = 0;
#endif
	frame.renderTargets.tracked = renderTargetCaptureActive;
	frame.renderTargets.failed = renderTargetFrameUnavailable;
	acquiredSlotsThisFrame = 0;
	context->Begin(frame.disjoint.get());
}

bool Profiler::BeginPass(std::string_view name, bool fireCallbacks, const PassTimingHandle& capture)
{
	auto claimedCapture = ClaimCapture(capture, false);
	if (!initialized || !context || (!IsUserEnabled() && !IsRenderMapTimingCaptureActive()))
		return false;
	if (!captureActive.load(std::memory_order_acquire))
		return false;
	if (!Captures(CaptureMode::GPU)) {
		InvalidateCapture(claimedCapture, "gpu_capture_inactive");
		return BeginFallbackCpuPass(name, fireCallbacks);
	}

	if (!frameActive)
		BeginFrame();
	if (!frameActive) {
		InvalidateCapture(claimedCapture, frames[writeFrame].disjoint ? "query_ring_pending" : "query_creation_failed");
		return BeginFallbackCpuPass(name, fireCallbacks);
	}

	auto& frame = frames[writeFrame];
	if (frame.activeCount >= kMaxTimers) {
		slotRefusals++;
		frame.gpuTimingsIncomplete = true;
		InvalidateCapture(claimedCapture, "query_capacity_exhausted");
		return BeginFallbackCpuPass(name, fireCallbacks);
	}
	if (!frame.timers[frame.activeCount].begin || !frame.timers[frame.activeCount].end) {
		frame.gpuTimingsIncomplete = true;
		InvalidateCapture(claimedCapture, "query_creation_failed");
		return BeginFallbackCpuPass(name, fireCallbacks);
	}

	const uint32_t timerIndex = frame.activeCount;
	auto& timer = frame.timers[timerIndex];
	try {
		timer.name.assign(name);
	} catch (const std::bad_alloc&) {
		frame.gpuTimingsIncomplete = true;
		InvalidateCapture(claimedCapture, "timing_allocation_failed");
		return false;
	}
	++frame.activeCount;
	++acquiredSlotsThisFrame;
	timer.capture = std::move(claimedCapture);
	timer.cpuMs = -1.0f;
	timer.cpuSelfMs = 0.0f;
	timer.nestedCpuMs = 0.0;
	timer.cpuOrdinal = Captures(CaptureMode::CPU) ? ++nextCpuOrdinal : 0;
	timer.parentSlot = frame.activeTimerStack.empty() ? -1 : static_cast<int32_t>(frame.activeTimerStack.back());
	timer.depth = static_cast<uint32_t>(frame.activeTimerStack.size());
	timer.ended = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	timer.renderMapEventSequence = 0;
	timer.hasRenderMapEventSequence = false;
#endif
	timer.outermostGpuInRoot = !HasActiveGpuAncestorWithSameRoot(name);
	timer.outermostCpuInRoot = timer.outermostGpuInRoot && !HasActiveCpuAncestorWithSameRoot(name);
	context->End(timer.begin.get());
	if (Captures(CaptureMode::CPU))
		QueryPerformanceCounter(&timer.cpuBegin);
	frame.activeTimerStack.push_back(timerIndex);
	activePassUsesGpu.push_back(true);

	if (fireCallbacks && beginPerfEvent)
		beginPerfEvent(name);

	return true;
}

bool Profiler::BeginFallbackCpuPass(std::string_view name, bool fireCallbacks)
{
	if (!BeginCpuPass(name))
		return false;
	activePassUsesGpu.push_back(false);
	if (fireCallbacks && beginPerfEvent)
		beginPerfEvent(name);
	return true;
}

void Profiler::EndPass(bool fireCallbacks)
{
	if (!initialized || !context || activePassUsesGpu.empty())
		return;
	const bool usesGpu = activePassUsesGpu.back();
	activePassUsesGpu.pop_back();
	if (!usesGpu) {
		EndCpuPass();
		if (fireCallbacks && endPerfEvent)
			endPerfEvent({});
		return;
	}
	if (!frameActive)
		return;

	auto& frame = frames[writeFrame];
	if (frame.activeTimerStack.empty())
		return;

	const uint32_t timerIndex = frame.activeTimerStack.back();
	frame.activeTimerStack.pop_back();
	if (timerIndex >= frame.activeCount || timerIndex >= frame.timers.size())
		return;

	auto& timer = frame.timers[timerIndex];

	if (timer.cpuOrdinal != 0) {
		LARGE_INTEGER cpuEnd;
		QueryPerformanceCounter(&cpuEnd);
		timer.cpuMs = static_cast<float>(static_cast<double>(cpuEnd.QuadPart - timer.cpuBegin.QuadPart) * cpuTicksToMs);
		const auto completion = Util::ProfilerTiming::CompleteCpuScope(timer.name.empty() ? -1.0 : timer.cpuMs, timer.nestedCpuMs);
		timer.cpuSelfMs = static_cast<float>(completion.selfMs);
		AddCpuChildTime(timer.cpuOrdinal, completion.coveredMs);
	}

	context->End(timer.end.get());
	timer.ended = true;
	CompleteCapturedCpu(timer);

	if (fireCallbacks && endPerfEvent)
		endPerfEvent({});
}

Profiler::PassTimingHandle Profiler::ClaimCapture(const PassTimingHandle& capture, bool detailOnly) noexcept
{
	if (!capture)
		return {};
	bool accepted = false;
	capture->Update([&](auto& result, bool& claimed) {
		if (claimed || !result.captureId)
			return;
		claimed = accepted = true;
		result.detailOnly = detailOnly;
		const char* unavailable = !initialized || !context                       ? "profiler_uninitialized" :
		                          !IsUserEnabled()                               ? "profiler_disabled" :
		                          !captureActive.load(std::memory_order_acquire) ? "capture_inactive" :
		                                                                           nullptr;
		result.cpuReason = unavailable ? unavailable : Captures(CaptureMode::CPU) ? "scope_pending" :
		                                                                            "cpu_capture_inactive";
		result.gpuReason = unavailable ? unavailable : Captures(CaptureMode::GPU) ? "scope_pending" :
		                                                                            "gpu_capture_inactive";
		result.cpuState = !unavailable && Captures(CaptureMode::CPU) ? Util::PassTimingState::Pending : Util::PassTimingState::Unavailable;
		result.gpuState = !unavailable && Captures(CaptureMode::GPU) ? Util::PassTimingState::Pending : Util::PassTimingState::Unavailable;
	});
	return accepted ? capture : PassTimingHandle{};
}

void Profiler::MarkCaptureUnavailable(const PassTimingHandle& capture, const char* reason, bool detailOnly) noexcept
{
	if (!capture)
		return;
	capture->Update([&](auto& result, bool& claimed) {
		if (claimed || !result.captureId)
			return;
		claimed = true;
		result.detailOnly = detailOnly;
		result.cpuReason = result.gpuReason = reason;
	});
}

void Profiler::InvalidateCapture(const PassTimingHandle& capture, const char* reason) noexcept
{
	if (!capture)
		return;
	capture->Update([&](auto& result, bool&) {
		if (result.cpuState == Util::PassTimingState::Pending) {
			result.cpuState = Util::PassTimingState::Unavailable;
			result.cpuReason = reason;
		}
		if (result.gpuState == Util::PassTimingState::Pending) {
			result.gpuState = Util::PassTimingState::Unavailable;
			result.gpuReason = reason;
		}
	});
}

void Profiler::CancelFrameCaptures(FrameQueries& frame, const char* reason) noexcept
{
	for (auto timers : { std::span(frame.timers).first(frame.activeCount), std::span(frame.detailTimers).first(frame.detailCount) }) {
		for (auto& timer : timers) {
			InvalidateCapture(timer.capture, reason);
			timer.capture.reset();
		}
	}
}

void Profiler::CompleteCapturedCpu(FrameQueries::TimerPair& timer) noexcept
{
	if (!timer.capture)
		return;
	timer.capture->Update([&](auto& result, bool&) {
		if (result.cpuState != Util::PassTimingState::Pending)
			return;
		const bool valid = !timer.name.empty() && IsValidProfilerSample(timer.cpuMs);
		result.cpuState = valid ? Util::PassTimingState::Ready : Util::PassTimingState::Failed;
		result.cpuReason = valid ? "sample_ready" : "invalid_duration";
		result.cpuInclusiveMs = valid ? timer.cpuMs : 0.0f;
		result.cpuSelfMs = valid ? timer.cpuSelfMs : 0.0f;
		result.gpuReason = "query_pending";
	});
}

void Profiler::CompleteCapturedGpu(FrameQueries::TimerPair& timer, double inclusiveMs, double selfMs, const char* failure) noexcept
{
	if (!timer.capture)
		return;
	timer.capture->Update([&](auto& result, bool&) {
		if (result.gpuState != Util::PassTimingState::Pending)
			return;
		const bool valid = Util::ProfilerTiming::IsValidSample(inclusiveMs);
		result.gpuState = valid ? Util::PassTimingState::Ready : Util::PassTimingState::Failed;
		result.gpuReason = valid ? "sample_ready" : failure;
		result.gpuInclusiveMs = valid ? static_cast<float>(inclusiveMs) : 0.0f;
		result.gpuSelfMs = valid ? static_cast<float>(selfMs) : 0.0f;
	});
}

void Profiler::BindCapturedFrame(FrameQueries::TimerPair& timer, uint32_t frame) noexcept
{
	if (!timer.capture)
		return;
	timer.capture->Update([&](auto& result, bool&) {
		result.capturedFrame = frame;
		if (!timer.ended) {
			result.cpuState = result.gpuState = Util::PassTimingState::Failed;
			result.cpuReason = result.gpuReason = "scope_not_ended";
		}
	});
}

bool Profiler::BeginDetailPass(std::string_view name, const PassTimingHandle& capture) noexcept
try {
	auto claimedCapture = ClaimCapture(capture, true);
	if (!claimedCapture || !initialized || !context || !IsEnabled())
		return false;
	if (!Captures(CaptureMode::GPU)) {
		InvalidateCapture(claimedCapture, "gpu_capture_inactive");
		return false;
	}
	if (!frameActive)
		BeginFrame();
	if (!frameActive) {
		InvalidateCapture(claimedCapture, frames[writeFrame].disjoint ? "query_ring_pending" : "query_creation_failed");
		return false;
	}
	auto& frame = frames[writeFrame];
	if (frame.detailCount >= kMaxDetailTimers) {
		InvalidateCapture(claimedCapture, "query_capacity_exhausted");
		return false;
	}
	if (frame.detailTimers.empty()) {
		frame.detailTimers.resize(kMaxDetailTimers);
	}
	frame.activeDetailStack.reserve(kMaxDetailTimers);
	auto& timer = frame.detailTimers[frame.detailCount];
	if (!timer.begin || !timer.end) {
		winrt::com_ptr<ID3D11Device> device;
		context->GetDevice(device.put());
		D3D11_QUERY_DESC desc{ D3D11_QUERY_TIMESTAMP, 0 };
		winrt::com_ptr<ID3D11Query> beginQuery, endQuery;
		if (!device || FAILED(device->CreateQuery(&desc, beginQuery.put())) ||
			FAILED(device->CreateQuery(&desc, endQuery.put()))) {
			InvalidateCapture(claimedCapture, "query_creation_failed");
			return false;
		}
		Util::SetResourceName(beginQuery.get(), "Profiler::DetailBegin[%u][%u]", writeFrame, frame.detailCount);
		Util::SetResourceName(endQuery.get(), "Profiler::DetailEnd[%u][%u]", writeFrame, frame.detailCount);
		timer.begin = std::move(beginQuery);
		timer.end = std::move(endQuery);
	}
	try {
		timer.name.assign(name);
	} catch (const std::bad_alloc&) {
		frame.gpuTimingsIncomplete = true;
		InvalidateCapture(claimedCapture, "timing_allocation_failed");
		return false;
	}
	timer.capture = std::move(claimedCapture);
	timer.cpuMs = -1.0f;
	timer.cpuSelfMs = 0.0f;
	timer.cpuOrdinal = Captures(CaptureMode::CPU) ? ++nextCpuOrdinal : 0;
	timer.nestedCpuMs = 0.0;
	timer.parentSlot = frame.activeDetailStack.empty() ? -1 : static_cast<int32_t>(frame.activeDetailStack.back());
	timer.ended = false;
	context->End(timer.begin.get());
	if (timer.cpuOrdinal != 0)
		QueryPerformanceCounter(&timer.cpuBegin);
	frame.activeDetailStack.push_back(frame.detailCount++);
	return true;
} catch (...) {
	InvalidateCapture(capture, "timing_allocation_failed");
	return false;
}

void Profiler::EndDetailPass() noexcept
{
	if (!initialized || !context || !frameActive)
		return;
	auto& frame = frames[writeFrame];
	if (frame.activeDetailStack.empty())
		return;
	auto& timer = frame.detailTimers[frame.activeDetailStack.back()];
	frame.activeDetailStack.pop_back();
	if (timer.cpuOrdinal != 0) {
		LARGE_INTEGER cpuEnd;
		QueryPerformanceCounter(&cpuEnd);
		timer.cpuMs = static_cast<float>(static_cast<double>(cpuEnd.QuadPart - timer.cpuBegin.QuadPart) * cpuTicksToMs);
		const auto completion = Util::ProfilerTiming::CompleteCpuScope(timer.name.empty() ? -1.0 : timer.cpuMs, timer.nestedCpuMs);
		timer.cpuSelfMs = static_cast<float>(completion.selfMs);
		if (!frame.activeDetailStack.empty())
			frame.detailTimers[frame.activeDetailStack.back()].nestedCpuMs += completion.coveredMs;
	}
	context->End(timer.end.get());
	timer.ended = true;
	CompleteCapturedCpu(timer);
}

bool Profiler::BeginCpuPass(std::string_view name)
{
	if (!initialized)
		return false;
	if (!IsEnabled() || !Captures(CaptureMode::CPU))
		return false;

	if (activeCpuTimers.size() + completedCpuTimers.size() >= kMaxTimers) {
		cpuSlotRefusals++;
		if (frameActive)
			frames[writeFrame].cpuTimingsIncomplete = true;
		return false;
	}

	const bool outermostCpuInRoot =
		!HasActiveGpuAncestorWithSameRoot(name) && !HasActiveCpuAncestorWithSameRoot(name);

	auto& timer = activeCpuTimers.emplace_back();
	timer.name.assign(name);
	timer.ordinal = ++nextCpuOrdinal;
	timer.outermostCpuInRoot = outermostCpuInRoot;
	QueryPerformanceCounter(&timer.cpuBegin);
	return true;
}

void Profiler::EndCpuPass()
{
	if (!initialized || activeCpuTimers.empty())
		return;

	auto timer = std::move(activeCpuTimers.back());
	activeCpuTimers.pop_back();

	LARGE_INTEGER cpuEnd;
	QueryPerformanceCounter(&cpuEnd);

	CompletedCpuTimer completed;
	completed.name = std::move(timer.name);
	completed.cpuMs = static_cast<float>(static_cast<double>(cpuEnd.QuadPart - timer.cpuBegin.QuadPart) * cpuTicksToMs);
	const auto completion = Util::ProfilerTiming::CompleteCpuScope(completed.name.empty() ? -1.0 : completed.cpuMs, timer.nestedCpuMs);
	completed.cpuSelfMs = static_cast<float>(completion.selfMs);
	AddCpuChildTime(timer.ordinal, completion.coveredMs);
	completed.outermostCpuInRoot = timer.outermostCpuInRoot;
	if (completed.name.empty() || !IsValidProfilerSample(completed.cpuMs)) {
		observerCpuIncomplete = true;
		if (frameActive)
			frames[writeFrame].cpuTimingsIncomplete = true;
		return;
	}
	completedCpuTimers.push_back(std::move(completed));
}

void Profiler::EndFrame(uint32_t a_frameCount)
{
	if (frameObserver) {
		if (frameObserver->Finished())
			SetFrameObserver(nullptr);
		else
			frameObserver->Boundary(a_frameCount);
	}
	if (!initialized || !context) {
		StopRenderTargetCapture();
		captureRequested.store(false, std::memory_order_release);
		captureActive.store(false, std::memory_order_release);
		activeCaptureMode = CaptureMode::None;
		if (boundedCapture.state == CaptureSessionState::Running)
			boundedCapture.state = CaptureSessionState::Cancelled;
		activeCpuTimers.clear();
		completedCpuTimers.clear();
		return;
	}

	// Empty target frames still retire old scene values through the shared clock.
	if (renderTargetCaptureActive && !frameActive && !gpuAcquisitionBlocked && !renderTargetFrameUnavailable)
		BeginFrame();
	if (frameActive && frames[writeFrame].renderTargets.open)
		RenderTargetStats::CloseSpan(frames[writeFrame].renderTargets, context);

	if (Captures(CaptureMode::CPU))
		PublishImmediateCpuResults(a_frameCount);
	// Failed GPU acquisition cannot become a paired sample if its slot frees at EndFrame.
	if (!frameActive && gpuAcquisitionBlocked)
		completedCpuTimers.clear();
	if (!IsEnabled()) {
		totalTimeMs = 0.0f;
		cpuTotalTimeMs = 0.0f;
	}

	auto& frame = frames[writeFrame];
	const bool hasCpuTimers = !completedCpuTimers.empty();
	const bool hadGpuFrame = frameActive;
	if (!frameActive) {
		const bool slotAvailable = CollectResults();
		if (renderTargetCaptureActive)
			renderTargetStats.MarkFrameUnavailable();
		if (!slotAvailable) {
			// The independent CPU view already owns this frame; never merge it into a later one.
			completedCpuTimers.clear();
			if (boundedCapture.state == CaptureSessionState::Running &&
				boundedCapture.submittedFrames < boundedCapture.requestedFrames) {
				RequestCapture();
			}
			LatchCaptureRequest();
			return;
		}
	}
	if (!frameActive && !hasCpuTimers) {
		totalTimeMs = 0.0f;
		cpuTotalTimeMs = 0.0f;
		// Walk every leftover ring slot while capture is idle so an old
		// session cannot be replayed as the first samples of the next one.
		for (const auto& pendingFrame : frames) {
			if (HasPendingFrameData(pendingFrame)) {
				writeFrame = (writeFrame + 1) % kFrameLatency;
				break;
			}
		}
		if (boundedCapture.state == CaptureSessionState::Running &&
			boundedCapture.submittedFrames < boundedCapture.requestedFrames) {
			RequestCapture();
		}
		LatchCaptureRequest();
		return;
	}

	if (frameActive) {
		frameActive = false;
		context->End(frame.disjoint.get());
		acquiredSlots = acquiredSlotsThisFrame;
		peakAcquiredSlots = std::max(peakAcquiredSlots, acquiredSlotsThisFrame);
	} else {
		ResetFrameState(frame);
		acquiredSlots = 0;
	}

	if (!activeCpuTimers.empty())
		frame.cpuTimingsIncomplete = true;
	StoreCompletedCpuTimers(frame);
	frame.capturedFrame = a_frameCount;
	for (auto timers : { std::span(frame.timers).first(frame.activeCount), std::span(frame.detailTimers).first(frame.detailCount) }) {
		for (auto& timer : timers)
			BindCapturedFrame(timer, a_frameCount);
	}
	frame.capturedCpu = Captures(CaptureMode::CPU);
	// CPU-only slots join the session latched before their frame began.
	// A mid-frame session start cannot claim an already-open GPU query set.
	if (!hadGpuFrame && hasCpuTimers && frame.captureSessionId == 0 &&
		activeCaptureSessionId == boundedCapture.sessionId && activeCaptureSessionId != 0 &&
		boundedCapture.state == CaptureSessionState::Running &&
		boundedCapture.submittedFrames < boundedCapture.requestedFrames) {
		frame.captureSessionId = boundedCapture.sessionId;
		boundedCapture.submittedFrames++;
	}
	if (boundedCapture.state == CaptureSessionState::Running &&
		boundedCapture.submittedFrames < boundedCapture.requestedFrames)
		RequestCapture();

	writeFrame = (writeFrame + 1) % kFrameLatency;
	LatchCaptureRequest();
}

double Profiler::ReadFlatClockMs() const
{
	LARGE_INTEGER counter{};
	return QueryPerformanceCounter(&counter) && counter.QuadPart > 0 ?
	           static_cast<double>(counter.QuadPart) * cpuTicksToMs :
	           0.0;
}

bool Profiler::BeginFlatPresent(uint32_t a_frameCount, UINT a_flags, bool a_supported)
{
	if (!flatTiming || !initialized || !context || flatTiming->presentPending || (a_flags & DXGI_PRESENT_TEST) != 0)
		return false;

	auto& timing = *flatTiming;
	timing.supported = a_supported;
	timing.presentPending = true;
	timing.presentStartMs = IsUserEnabled() ? ReadFlatClockMs() : 0.0;
	timing.pending = {};
	timing.pending.frame = a_frameCount;
	const double cpuMs = timing.presentStartMs - timing.cpuBeginMs;
	timing.pending.hasCpu = IsUserEnabled() && timing.cpuBeginMs > 0.0 && Util::FlatFrameTiming::IsValid(cpuMs);
	timing.pending.cpuMs = timing.pending.hasCpu ? static_cast<float>(cpuMs) : 0.0f;
	timing.pendingSlot = writeFrame;
	timing.pendingEpoch = timing.history.epoch;
	auto& frame = frames[writeFrame];
	timing.hasQuerySlot = frameActive && frame.wholeFrameStarted;
	timing.pending.resolved = !timing.hasQuerySlot;
	if (timing.hasQuerySlot)
		context->End(frame.wholeFrameEnd.get());
	EndFrame(a_frameCount);
	return true;
}

void Profiler::CompleteFlatPresent(HRESULT a_result)
{
	if (!flatTiming || !flatTiming->presentPending)
		return;

	auto& timing = *flatTiming;
	const bool accepted = timing.supported && IsUserEnabled() && a_result == S_OK &&
	                      timing.pendingEpoch == timing.history.epoch;
	const auto id = timing.history.Complete(timing.pending, timing.presentStartMs, accepted);
	if (timing.hasQuerySlot)
		frames[timing.pendingSlot].flatPresentId = id;
	timing.presentPending = false;
	timing.cpuBeginMs = 0.0;
	if (!IsEnabled() || !timing.supported)
		return;

	BeginFrame();
	if (frameActive) {
		auto& frame = frames[writeFrame];
		if (frame.wholeFrameBegin && frame.wholeFrameEnd) {
			// Whole-frame timestamps share the pass profiler's disjoint interval.
			context->End(frame.wholeFrameBegin.get());
			frame.wholeFrameStarted = true;
		}
	}
	timing.cpuBeginMs = ReadFlatClockMs();
}

void Profiler::PublishImmediateCpuResults(uint32_t a_frameCount)
{
	std::unordered_map<std::string, ActiveTimerData> samples;
	const auto add = [this, &samples](const auto& timer) {
		if (timer.name.empty() || !IsValidProfilerSample(timer.cpuMs)) {
			observerCpuIncomplete = true;
			return;
		}
		auto& sample = samples[timer.name];
		sample.cpuMs += timer.cpuSelfMs;
		if (timer.outermostCpuInRoot)
			sample.outermostCpuMs += timer.cpuMs;
	};
	if (frameActive) {
		const auto& frame = frames[writeFrame];
		for (uint32_t index = 0; index < frame.activeCount; ++index) {
			if (frame.timers[index].ended)
				add(frame.timers[index]);
		}
	}
	for (const auto& timer : completedCpuTimers)
		add(timer);

	IncrementSaturating(cpuPublicationCount);
	capturedCpuFrameCount = a_frameCount;
	for (const auto& sample : samples) {
		const auto& name = sample.first;
		if (immediateCpuTimerIndex.try_emplace(name, immediateCpuTimers.size()).second) {
			ImmediateCpuTimer timer;
			timer.name = name;
			immediateCpuTimers.push_back(std::move(timer));
		}
	}
	for (auto& timer : immediateCpuTimers) {
		const auto found = samples.find(timer.name);
		timer.active = found != samples.end();
		if (timer.active) {
			PushAlignedProfilerSamples(timer.history, timer.outermost, found->second.cpuMs, found->second.outermostCpuMs);
			timer.lastSampleCycle = cpuPublicationCount;
		} else {
			PushAlignedProfilerSamples(timer.history, timer.outermost, 0.0f, 0.0f);
		}
	}
	std::erase_if(immediateCpuTimers, [this](const ImmediateCpuTimer& timer) {
		return cpuPublicationCount - timer.lastSampleCycle >= kTimerRetireCycles;
	});
	RebuildImmediateCpuResults();
	if (frameObserver) {
		frameObserver->Cpu(a_frameCount, immediateCpuResults,
			!observerCpuIncomplete && activeCpuTimers.empty() && cpuSlotRefusals == observerCpuRefusals &&
				(!frameActive || (!frames[writeFrame].cpuTimingsIncomplete && frames[writeFrame].activeTimerStack.empty())));
		observerCpuRefusals = cpuSlotRefusals;
		observerCpuIncomplete = false;
	}
}

void Profiler::RebuildImmediateCpuResults()
{
	immediateCpuStatisticsDirty = true;
	immediateCpuTimerIndex.clear();
	immediateCpuResults.clear();
	immediateCpuResults.reserve(immediateCpuTimers.size());
	immediateCpuTotalMs = 0.0f;
	for (size_t index = 0; index < immediateCpuTimers.size(); ++index) {
		const auto& timer = immediateCpuTimers[index];
		immediateCpuTimerIndex.emplace(timer.name, index);
		TimerResult result;
		result.name = timer.name;
		result.hasCpu = true;
		result.activeCpu = timer.active;
		result.valid = true;
		result.cpuTimeMs = timer.history.lastMs;
		BindCpuHistory(result, timer.history, timer.outermost);
		immediateCpuTotalMs += result.cpuTimeMs;
		immediateCpuResults.push_back(std::move(result));
	}
}

void Profiler::ClearImmediateCpuResults()
{
	immediateCpuTimers.clear();
	immediateCpuTimerIndex.clear();
	immediateCpuResults.clear();
	capturedCpuFrameCount = 0;
	cpuPublicationCount = 0;
	immediateCpuTotalMs = 0.0f;
}

bool Profiler::CollectResults()
{
	readFrame = writeFrame;
	auto& frame = frames[readFrame];
	if (!HasPendingFrameData(frame))
		return true;

#ifdef DEVBENCH_BRIDGE_ENABLED
	struct RenderMapTimingRetirement
	{
		Profiler& owner;
		FrameQueries& frame;
		~RenderMapTimingRetirement() noexcept
		{
			// In-flight frames can retry; consumed frames must retire even when aggregate allocation fails.
			if (!frame.inFlight && frame.pendingRenderMapEventTimings != 0)
				owner.RetireFailedRenderMapFrameTimings(frame);
		}
	} timingRetirement{ *this, frame };
#endif

	D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjointData{};
	std::unordered_map<std::string, ActiveTimerData> activeTimers;
	float activeTotalMs = 0.0f;
	float activeCpuTotalMs = 0.0f;
	bool gpuFrameResolved = false;
	bool gpuCaptureValid = !frame.gpuTimingsIncomplete && frame.inFlight;
	bool cpuCaptureValid = frame.capturedCpu && !frame.cpuTimingsIncomplete;
	float flatGpuMs = 0.0f;
	const bool hadCpuTimers = !frame.cpuTimers.empty();

	if (frame.inFlight) {
		std::vector<Util::ProfilerTiming::Interval> intervals(frame.activeCount);
		std::array<Util::ProfilerTiming::Interval, kMaxDetailTimers> detailStorage{};
		const auto detailIntervals = std::span(detailStorage).first(frame.detailCount);
		std::array<const char*, kMaxTimers> failureStorage{};
		std::array<const char*, kMaxDetailTimers> detailFailureStorage{};
		const auto failures = std::span(failureStorage).first(frame.activeCount);
		const auto detailFailures = std::span(detailFailureStorage).first(frame.detailCount);
		std::fill(failures.begin(), failures.end(), "invalid_duration");
		std::fill(detailFailures.begin(), detailFailures.end(), "invalid_duration");
		for (uint32_t i = 0; i < frame.activeCount; ++i)
			intervals[i].parent = frame.timers[i].parentSlot;
		for (uint32_t i = 0; i < frame.detailCount; ++i)
			detailIntervals[i].parent = frame.detailTimers[i].parentSlot;
		HRESULT hr = context->GetData(frame.disjoint.get(), &disjointData, sizeof(disjointData), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		if (hr == S_FALSE)
			return false;
		if (hr == S_OK && !disjointData.Disjoint && disjointData.Frequency > 0) {
			const double ticksToMs = 1000.0 / static_cast<double>(disjointData.Frequency);
			if (flatTiming && frame.flatPresentId != 0 && frame.wholeFrameStarted) {
				UINT64 begin = 0;
				UINT64 end = 0;
				const HRESULT beginResult = context->GetData(frame.wholeFrameBegin.get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH);
				const HRESULT endResult = context->GetData(frame.wholeFrameEnd.get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
				if (beginResult == S_FALSE || endResult == S_FALSE)
					return false;
				if (beginResult == S_OK && endResult == S_OK && end >= begin)
					flatGpuMs = static_cast<float>(static_cast<double>(end - begin) * ticksToMs);
			}
			const auto readTimers = [&](const auto& timers, auto& timings, auto& reasons) {
				for (size_t i = 0; i < timings.size(); ++i) {
					const auto& timer = timers[i];
					if (timer.name.empty() || !timer.ended)
						continue;
					UINT64 tsBegin = 0;
					UINT64 tsEnd = 0;
					const HRESULT beginHr = context->GetData(timer.begin.get(), &tsBegin, sizeof(tsBegin), D3D11_ASYNC_GETDATA_DONOTFLUSH);
					const HRESULT endHr = context->GetData(timer.end.get(), &tsEnd, sizeof(tsEnd), D3D11_ASYNC_GETDATA_DONOTFLUSH);
					if (beginHr == S_FALSE || endHr == S_FALSE)
						return false;
					if (beginHr != S_OK || endHr != S_OK)
						reasons[i] = "query_failed";
					else if (tsEnd < tsBegin)
						reasons[i] = "invalid_timestamp_order";
					else {
						timings[i].inclusiveMs = static_cast<double>(tsEnd - tsBegin) * ticksToMs;
						reasons[i] = nullptr;
					}
				}
				return true;
			};
			if (!readTimers(frame.timers, intervals, failures) || !readTimers(frame.detailTimers, detailIntervals, detailFailures))
				return false;
			if (frame.renderTargets.tracked && !renderTargetStats.ResolveFrame(frame.renderTargets, context, disjointData.Frequency, true))
				return false;
			gpuFrameResolved = true;
		} else {
			if (frame.renderTargets.tracked)
				renderTargetStats.ResolveFrame(frame.renderTargets, context, 0, false);
			gpuCaptureValid = false;
			const char* reason = hr != S_OK ? "query_failed" : disjointData.Disjoint ? "gpu_clock_disjoint" :
			                                                                           "invalid_gpu_frequency";
			std::fill(failures.begin(), failures.end(), reason);
			std::fill(detailFailures.begin(), detailFailures.end(), reason);
		}

		const auto selfTimes = Util::ProfilerTiming::ResolveSelfTimes(intervals);
		try {
			const auto detailSelfTimes = Util::ProfilerTiming::ResolveSelfTimes(detailIntervals);
			for (uint32_t i = 0; i < frame.detailCount; ++i)
				CompleteCapturedGpu(frame.detailTimers[i], detailIntervals[i].inclusiveMs, detailSelfTimes[i], detailFailures[i]);
		} catch (const std::bad_alloc&) {
			for (uint32_t i = 0; i < frame.detailCount; ++i)
				InvalidateCapture(frame.detailTimers[i].capture, "timing_allocation_failed");
		}
		for (uint32_t i = 0; i < frame.activeCount; ++i) {
			auto& timer = frame.timers[i];
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (timer.hasRenderMapEventSequence) {
				const bool eventGpuValid = gpuFrameResolved && failures[i] == nullptr && Util::ProfilerTiming::IsValidSample(intervals[i].inclusiveMs);
				std::scoped_lock timingLock(renderMapTimingMutex);
				auto& eventTimings = renderMapTimingSnapshot.eventTimings;
				const auto found = std::lower_bound(eventTimings.begin(), eventTimings.end(), timer.renderMapEventSequence,
					[](const auto& a_timing, std::uint64_t a_sequence) { return a_timing.eventSequence < a_sequence; });
				if (found != eventTimings.end() && found->eventSequence == timer.renderMapEventSequence) {
					found->profilerFrame = frame.capturedFrame;
					if (eventGpuValid) {
						found->status = RenderMapEventTimingStatus::kObserved;
						found->gpuMilliseconds = static_cast<float>(intervals[i].inclusiveMs);
					} else if (failures[i] && std::string_view(failures[i]) == "gpu_clock_disjoint") {
						found->status = RenderMapEventTimingStatus::kGpuClockDisjoint;
					} else if (failures[i] && std::string_view(failures[i]) == "query_failed") {
						found->status = RenderMapEventTimingStatus::kQueryFailed;
					} else if (failures[i] && std::string_view(failures[i]) == "invalid_timestamp_order") {
						found->status = RenderMapEventTimingStatus::kInvalidTimestampOrder;
					} else {
						found->status = RenderMapEventTimingStatus::kInvalidDuration;
					}
				}
			}
#endif
			CompleteCapturedGpu(timer, intervals[i].inclusiveMs, selfTimes[i], failures[i]);
			if (timer.name.empty() || !timer.ended) {
				gpuCaptureValid = cpuCaptureValid = false;
				continue;
			}
			const bool gpuValid = Util::ProfilerTiming::IsValidSample(intervals[i].inclusiveMs);
			const bool cpuValid = IsValidProfilerSample(timer.cpuMs);
			gpuCaptureValid = gpuCaptureValid && gpuValid;
			cpuCaptureValid = cpuCaptureValid && cpuValid;
			if (!gpuValid && !cpuValid)
				continue;

			// Resolve nesting before aggregating repeated names into one history sample.
			auto& entry = activeTimers[timer.name];
			GetOrCreateTimer(timer.name);
			if (gpuValid) {
				const auto inclusiveMs = static_cast<float>(intervals[i].inclusiveMs);
				entry.gpuMs += static_cast<float>(selfTimes[i]);
				if (timer.outermostGpuInRoot)
					entry.outermostGpuMs += inclusiveMs;
				entry.hasGpu = true;
				if (timer.depth == 0) {
					activeTotalMs += inclusiveMs;
					entry.topLevelMs += inclusiveMs;
				}
			}
			// A disjoint GPU clock does not invalidate CPU wall-clock measurements.
			if (cpuValid) {
				entry.cpuMs += timer.cpuSelfMs;
				if (timer.outermostCpuInRoot)
					entry.outermostCpuMs += timer.cpuMs;
				entry.hasCpu = true;
				activeCpuTotalMs += timer.cpuSelfMs;
			}
		}
		frame.inFlight = false;
	}

	for (const auto& timer : frame.cpuTimers) {
		if (timer.name.empty() || !IsValidProfilerSample(timer.cpuMs)) {
			cpuCaptureValid = false;
			continue;
		}

		auto& entry = activeTimers[timer.name];
		entry.cpuMs += timer.cpuSelfMs;
		if (timer.outermostCpuInRoot)
			entry.outermostCpuMs += timer.cpuMs;
		entry.hasCpu = true;
		activeCpuTotalMs += timer.cpuSelfMs;

		GetOrCreateTimer(timer.name);
	}

	// Exactly one history sample per named timer and resolved cycle keeps all
	// histories aligned for percentile-of-sum calculations in the UI.
	const bool cpuCycleResolved = (frame.capturedCpu && gpuFrameResolved) || hadCpuTimers ||
	                              std::any_of(activeTimers.begin(), activeTimers.end(), [](const auto& timer) { return timer.second.hasCpu; });
	if (cpuCycleResolved || gpuFrameResolved)
		IncrementSaturating(collectedDetailedCycles);
	for (auto& known : knownTimers) {
		auto it = activeTimers.find(known.name);
		const bool freshGpu = it != activeTimers.end() && it->second.hasGpu;
		const bool freshCpu = it != activeTimers.end() && it->second.hasCpu;
		if (freshGpu) {
			known.hasGpu = true;
			PushAlignedProfilerSamples(known.gpu, known.outermostGpu, it->second.gpuMs, it->second.outermostGpuMs);
		} else if (gpuFrameResolved && known.hasGpu) {
			PushAlignedProfilerSamples(known.gpu, known.outermostGpu, 0.0f, 0.0f);
		}
		if (freshCpu) {
			known.hasCpu = true;
			PushAlignedProfilerSamples(known.cpu, known.outermostCpu, it->second.cpuMs, it->second.outermostCpuMs);
		} else if (cpuCycleResolved && known.hasCpu) {
			PushAlignedProfilerSamples(known.cpu, known.outermostCpu, 0.0f, 0.0f);
		}
		if (freshGpu || freshCpu)
			known.lastSampleCycle = collectedDetailedCycles;
	}
	if (cpuCycleResolved || gpuFrameResolved)
		RetireStaleTimers();

	if (flatTiming && frame.flatPresentId != 0) {
		flatTiming->history.Resolve(frame.flatPresentId, flatGpuMs);
		frame.flatPresentId = 0;
	}
	frame.cpuTimers.clear();
	CancelFrameCaptures(frame, "capture_reset");
	frame.activeCount = 0;
	frame.detailCount = 0;
	frame.activeTimerStack.clear();
	frame.activeDetailStack.clear();

	totalTimeMs = activeTotalMs;
	cpuTotalTimeMs = activeCpuTotalMs;
	resolvedTotalMs = activeTotalMs;
	resolvedCpuTotalMs = activeCpuTotalMs;
	capturedFrameCount = frame.capturedFrame;
	if (boundedCapture.state == CaptureSessionState::Running &&
		frame.captureSessionId == boundedCapture.sessionId) {
		if (!gpuCaptureValid)
			++boundedCapture.invalidGpuFrames;
		if (!cpuCaptureValid)
			++boundedCapture.invalidCpuFrames;
		StoreBoundedCaptureResults(activeTimers, gpuFrameResolved, cpuCycleResolved);
		boundedCapture.resolvedFrames++;
		if (boundedCapture.resolvedFrames >= boundedCapture.requestedFrames)
			boundedCapture.state = CaptureSessionState::Completed;
	}

	RebuildResults(&activeTimers);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (renderMapTimingCapture.load(std::memory_order_acquire) || renderMapTimingDrain.load(std::memory_order_acquire)) {
		try {
			const auto& currentResults = GetResults(false);
			std::scoped_lock timingLock(renderMapTimingMutex);
			// Recheck both controls under the snapshot lock: a concurrent disable must not republish stale data.
			if (renderMapTimingCapture.load(std::memory_order_acquire) || renderMapTimingDrain.load(std::memory_order_acquire)) {
				auto& snapshot = renderMapTimingSnapshot;
				snapshot.profilerFrame = capturedFrameCount;
				snapshot.gpuFrameValid = gpuCaptureValid && gpuFrameResolved;
				snapshot.cpuFrameValid = cpuCaptureValid;
				snapshot.timers.resize(currentResults.size());
				for (std::size_t index = 0; index < currentResults.size(); ++index) {
					const auto& timer = currentResults[index];
					auto& output = snapshot.timers[index];
					output.name = timer.name;
					output.hasGpu = timer.hasGpu;
					output.hasCpu = timer.hasCpu;
					output.gpuActiveLatestFrame = timer.activeGpu;
					output.cpuActiveLatestFrame = timer.activeCpu;
					output.gpuLatestSelfMs = timer.gpuTimeMs;
					output.cpuLatestSelfMs = timer.cpuTimeMs;
					output.gpuHistorySamples = timer.historyCount;
					output.cpuHistorySamples = timer.cpuHistoryCount;
					float gpuSum = 0.0f;
					for (std::uint32_t sample = 0; sample < timer.historyCount; ++sample)
						gpuSum += timer.GetHistorySample(sample);
					output.gpuAverageSelfMs = timer.historyCount ? gpuSum / static_cast<float>(timer.historyCount) : 0.0f;
					float cpuSum = 0.0f;
					for (std::uint32_t sample = 0; sample < timer.cpuHistoryCount; ++sample)
						cpuSum += timer.GetCpuHistorySample(sample);
					output.cpuAverageSelfMs = timer.cpuHistoryCount ? cpuSum / static_cast<float>(timer.cpuHistoryCount) : 0.0f;
				}
				renderMapTimingSnapshotAvailable = true;
			}
		} catch (...) {
			RetireFailedRenderMapFrameTimings(frame);
		}
	}
	// A drained consumer must observe both the event results and their snapshot header.
	if (frame.pendingRenderMapEventTimings != 0)
		pendingRenderMapEventTimings.fetch_sub(std::exchange(frame.pendingRenderMapEventTimings, 0u), std::memory_order_acq_rel);
#endif
	if (frameObserver)
		frameObserver->Resolved(capturedFrameCount, results, cpuCaptureValid, gpuCaptureValid && gpuFrameResolved);
	return true;
}

void Profiler::StoreBoundedCaptureResults(
	const std::unordered_map<std::string, ActiveTimerData>& a_activeTimers,
	bool a_gpuCycleResolved,
	bool a_cpuCycleResolved)
{
	for (const auto& [name, active] : a_activeTimers) {
		auto [found, inserted] = boundedCaptureTimerIndex.try_emplace(name, boundedCaptureTimers.size());
		if (inserted) {
			CaptureKnownTimer timer;
			timer.name = name;
			boundedCaptureTimers.push_back(std::move(timer));
		}
		(void)active;
	}

	for (auto& timer : boundedCaptureTimers) {
		const auto found = a_activeTimers.find(timer.name);
		const bool freshGpu = found != a_activeTimers.end() && found->second.hasGpu;
		const bool freshCpu = found != a_activeTimers.end() && found->second.hasCpu;
		if (freshGpu) {
			// Newly observed scopes were inactive on earlier valid session frames.
			if (boundedCaptureAlignInactiveFrames && !timer.hasGpu && boundedCapture.invalidGpuFrames == 0) {
				for (uint32_t i = 0; i < boundedCapture.resolvedFrames; ++i)
					PushAlignedProfilerSamples(timer.gpu, timer.outermostGpu, 0.0f, 0.0f);
			}
			timer.hasGpu = true;
			timer.topLevelMs = found->second.topLevelMs;
			PushAlignedProfilerSamples(timer.gpu, timer.outermostGpu, found->second.gpuMs, found->second.outermostGpuMs);
		} else if (a_gpuCycleResolved && timer.hasGpu) {
			timer.topLevelMs = 0.0f;
			PushAlignedProfilerSamples(timer.gpu, timer.outermostGpu, 0.0f, 0.0f);
		}
		if (freshCpu) {
			if (boundedCaptureAlignInactiveFrames && !timer.hasCpu && boundedCapture.invalidCpuFrames == 0) {
				for (uint32_t i = 0; i < boundedCapture.resolvedFrames; ++i)
					PushAlignedProfilerSamples(timer.cpu, timer.outermostCpu, 0.0f, 0.0f);
			}
			timer.hasCpu = true;
			PushAlignedProfilerSamples(timer.cpu, timer.outermostCpu, found->second.cpuMs, found->second.outermostCpuMs);
		} else if (a_cpuCycleResolved && timer.hasCpu) {
			PushAlignedProfilerSamples(timer.cpu, timer.outermostCpu, 0.0f, 0.0f);
		}
	}
	RebuildBoundedCaptureResults();
}

void Profiler::RebuildBoundedCaptureResults()
{
	boundedStatisticsDirty = true;
	boundedCaptureResults.clear();
	boundedCaptureResults.reserve(boundedCaptureTimers.size());
	for (const auto& known : boundedCaptureTimers) {
		TimerResult result;
		result.name = known.name;
		result.hasGpu = known.hasGpu;
		result.hasCpu = known.hasCpu;
		result.gpuTimeMs = known.gpu.lastMs;
		result.topLevelMs = known.topLevelMs;
		result.cpuTimeMs = known.cpu.lastMs;
		if (known.hasGpu) {
			BindGpuHistory(result, known.gpu, known.outermostGpu);
		}
		if (known.hasCpu) {
			BindCpuHistory(result, known.cpu, known.outermostCpu);
		}
		result.valid = result.hasGpu || result.hasCpu;
		boundedCaptureResults.push_back(std::move(result));
	}
}

Profiler::KnownTimer& Profiler::GetOrCreateTimer(const std::string& name)
{
	auto [it, inserted] = knownTimerIndex.try_emplace(name, knownTimers.size());
	if (inserted) {
		KnownTimer kt;
		kt.name = name;
		knownTimers.push_back(std::move(kt));
	}
	return knownTimers[it->second];
}

void Profiler::RetireStaleTimers()
{
	const size_t previousSize = knownTimers.size();
	std::erase_if(knownTimers, [this](const KnownTimer& known) {
		return collectedDetailedCycles >= known.lastSampleCycle &&
		       collectedDetailedCycles - known.lastSampleCycle >= kTimerRetireCycles;
	});
	if (knownTimers.size() != previousSize) {
		++historyEpoch;
		RebuildTimerIndex();
	}
}

void Profiler::RebuildTimerIndex()
{
	knownTimerIndex.clear();
	for (size_t i = 0; i < knownTimers.size(); ++i)
		knownTimerIndex[knownTimers[i].name] = i;
}

void Profiler::StoreCompletedCpuTimers(FrameQueries& frame)
{
	frame.cpuTimers.clear();
	frame.cpuTimers.reserve(completedCpuTimers.size());
	for (auto& timer : completedCpuTimers) {
		frame.cpuTimers.push_back(std::move(timer));
	}
	completedCpuTimers.clear();
}

bool Profiler::HasActiveGpuAncestorWithSameRoot(std::string_view name) const
{
	if (!frameActive)
		return false;

	const auto& frame = frames[writeFrame];
	for (const uint32_t activeTimerIndex : frame.activeTimerStack) {
		if (activeTimerIndex < frame.activeCount && HasSameProfilerRoot(frame.timers[activeTimerIndex].name, name))
			return true;
	}
	return false;
}

void Profiler::AddCpuChildTime(uint64_t childOrdinal, double coveredMs)
{
	uint64_t parentOrdinal = 0;
	double* nestedMs = nullptr;
	// GPU-backed and CPU-only scopes share one chronological CPU nesting order.
	if (frameActive) {
		auto& frame = frames[writeFrame];
		for (const auto index : frame.activeTimerStack) {
			auto& timer = frame.timers[index];
			if (timer.cpuOrdinal < childOrdinal && timer.cpuOrdinal > parentOrdinal) {
				parentOrdinal = timer.cpuOrdinal;
				nestedMs = &timer.nestedCpuMs;
			}
		}
	}
	for (auto& timer : activeCpuTimers) {
		if (timer.ordinal < childOrdinal && timer.ordinal > parentOrdinal) {
			parentOrdinal = timer.ordinal;
			nestedMs = &timer.nestedCpuMs;
		}
	}
	if (nestedMs)
		*nestedMs += coveredMs;
}

bool Profiler::HasActiveCpuAncestorWithSameRoot(std::string_view name) const
{
	for (const auto& activeTimer : activeCpuTimers) {
		if (HasSameProfilerRoot(activeTimer.name, name))
			return true;
	}
	return false;
}

void Profiler::RebuildResults(const std::unordered_map<std::string, ActiveTimerData>* activeTimers)
{
	resultsStatisticsDirty = true;
	results.clear();
	results.reserve(knownTimers.size());
	for (const auto& known : knownTimers) {
		TimerResult result;
		result.name = known.name;
		result.hasGpu = known.hasGpu;
		result.hasCpu = known.hasCpu;

		const ActiveTimerData* activeTimer = nullptr;
		if (activeTimers) {
			auto it = activeTimers->find(known.name);
			if (it != activeTimers->end()) {
				activeTimer = &it->second;
			}
		}

		if (activeTimer && activeTimer->hasGpu) {
			result.activeGpu = true;
			result.gpuTimeMs = activeTimer->gpuMs;
			result.topLevelMs = activeTimer->topLevelMs;
		} else {
			result.gpuTimeMs = known.gpu.lastMs;
		}
		if (activeTimer && activeTimer->hasCpu) {
			result.activeCpu = true;
			result.cpuTimeMs = activeTimer->cpuMs;
		} else {
			result.cpuTimeMs = known.cpu.lastMs;
		}

		if (known.hasGpu) {
			BindGpuHistory(result, known.gpu, known.outermostGpu);
		}

		if (known.hasCpu) {
			BindCpuHistory(result, known.cpu, known.outermostCpu);
		}

		result.valid = result.hasGpu || result.hasCpu;
		results.push_back(std::move(result));
	}
}
