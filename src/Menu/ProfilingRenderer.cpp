#include "ProfilingRenderer.h"
#include "Diagnostics/CullingDetailJson.h"
#include "Diagnostics/GrassUploadDetailJson.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/NvPerf.h"
#endif
#include "PerformanceTuningRenderer.h"
#include "SettingsPage.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <imgui.h>
#include <string>
#include <string_view>
#include <unordered_map>

#include "Feature.h"
#include "Features/PerformanceOverlay.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "RE/M/Misc.h"
#include "State.h"
#include "Util.h"
#include "Utils/FeatureProfiling.h"
#include "Utils/OpenCompositeTiming.h"
#include "Utils/OpenVRFrameTiming.h"
#include "Utils/ProfilerTiming.h"
#include "Utils/UI.h"

static constexpr float kGraphHeadroomScale = 1.2f;
static constexpr float kMainGraphHeight = 180.0f;
static constexpr float kCompactGraphHeight = 120.0f;
static constexpr float kTimingHistoryWidthFraction = .45f;
static constexpr float kMinimumPassLabelEm = 8.0f;
static constexpr float kMinimumHistoryWidth = 100.0f;
static constexpr float kMinimumLegendWidth = 280.0f;
static constexpr float kMinimumPassTableRows = 8.0f;
static constexpr float kMaximumPassTableRows = 18.0f;
static constexpr float kMainGraphMinFrameTimeSec = 0.0001f;
static constexpr float kFeatureGraphMinFrameTimeSec = 0.00001f;
static constexpr float kTimingTableMetricColumnWidth = 55.0f;
static constexpr float kTimingTablePercentColumnWidth = 45.0f;
static constexpr float kStatsRefreshSeconds = 1.0f;
static constexpr uint32_t kDisplayedRollingFrameCount = 60;
static constexpr float kMaxDisplayTimingSampleMs = 1000.0f;
#ifdef ENABLE_SKYRIM_VR
static constexpr auto kOpenVRTimingRetryDelay = std::chrono::milliseconds(250);
static constexpr auto kOpenVRTimingPollDelay = std::chrono::milliseconds(10);
#endif

static bool IsPositiveFinite(float value)
{
	return std::isfinite(value) && value > 0.0f;
}

static bool IsDisplayTimingSampleValid(float value)
{
	return std::isfinite(value) && value >= 0.0f && value <= kMaxDisplayTimingSampleMs;
}

struct TimingAverage
{
	void Push(float value)
	{
		if (!IsPositiveFinite(value))
			return;

		sum += value;
		count++;
	}

	[[nodiscard]] bool HasSamples() const { return count > 0; }
	[[nodiscard]] float Get() const { return HasSamples() ? sum / static_cast<float>(count) : 0.0f; }

	float sum = 0.0f;
	uint32_t count = 0;
};

struct RollingTimingAverage
{
	void Push(float value)
	{
		if (!IsPositiveFinite(value))
			return;

		samples[head] = value;
		head = (head + 1) % kDisplayedRollingFrameCount;
		count = std::min<uint32_t>(count + 1, kDisplayedRollingFrameCount);
	}

	[[nodiscard]] float Get() const
	{
		TimingAverage average;
		for (uint32_t i = 0; i < count; ++i)
			average.Push(samples[i]);

		return average.Get();
	}

	std::array<float, kDisplayedRollingFrameCount> samples{};
	uint32_t head = 0;
	uint32_t count = 0;
};

#ifdef ENABLE_SKYRIM_VR
struct OpenVRGameTimingCache
{
	Util::VRFrameTiming::Cursor cursor;
	Util::VRFrameTiming::Window window;
	std::vector<Util::VRFrameTiming::Sample> samples;
	std::chrono::steady_clock::time_point lastObservation{};
	std::chrono::steady_clock::time_point lastPoll{};
	std::chrono::steady_clock::time_point nextPoll{};
	double observedSystemTime = 0.0;
	uint32_t lastSampleFrame = 0;
};
#endif

static float GetAverageGameFrameMs(float& sampleMs, bool& hasSample)
{
	static RollingTimingAverage frameMsAverage;
	static uint32_t lastFrameCount = 0;
	static uint32_t lastFrameSampleFrame = 0;
	static float lastFrameSampleMs = 0.0f;
	static LARGE_INTEGER frequency{};
	static LARGE_INTEGER lastCounter{};

	sampleMs = 0.0f;
	hasSample = false;

	const uint32_t frameCount = globals::state ? globals::state->frameCount : 0;
	if (frameCount != 0 && frameCount != lastFrameCount) {
		const bool consecutiveFrame = lastFrameCount != 0 && frameCount == lastFrameCount + 1;
		if (!consecutiveFrame) {
			frameMsAverage = {};
			lastFrameSampleFrame = 0;
			lastFrameSampleMs = 0.0f;
		}

		if (frequency.QuadPart == 0)
			QueryPerformanceFrequency(&frequency);

		LARGE_INTEGER currentCounter{};
		QueryPerformanceCounter(&currentCounter);

		float presentFrameMs = 0.0f;
		if (consecutiveFrame && frequency.QuadPart > 0 && lastCounter.QuadPart != 0) {
			presentFrameMs = static_cast<float>(
				static_cast<double>(currentCounter.QuadPart - lastCounter.QuadPart) * 1000.0 /
				static_cast<double>(frequency.QuadPart));
		}

		const float engineFrameMs = RE::GetSecondsSinceLastFrame() * 1000.0f;
		const bool hasEngineFrame = IsPositiveFinite(engineFrameMs);
		const bool hasPresentFrame = IsPositiveFinite(presentFrameMs);
		if (hasEngineFrame || hasPresentFrame) {
			lastFrameSampleMs =
				hasEngineFrame && hasPresentFrame ?
					std::max(engineFrameMs, presentFrameMs) :
					(hasEngineFrame ? engineFrameMs : presentFrameMs);
			lastFrameSampleFrame = frameCount;
			frameMsAverage.Push(lastFrameSampleMs);
		}

		lastCounter = currentCounter;
		lastFrameCount = frameCount;
	}

	if (frameCount != 0 && frameCount == lastFrameCount && frameCount == lastFrameSampleFrame && IsPositiveFinite(lastFrameSampleMs)) {
		sampleMs = lastFrameSampleMs;
		hasSample = true;
	}

	return frameMsAverage.Get();
}

static void CaptureOpenVRGameTiming(ProfilingRenderer::PerformanceTimingSummary& summary,
	std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(), bool includeSamples = true)
{
#ifdef ENABLE_SKYRIM_VR
	static OpenVRGameTimingCache cache;
	summary.vrTiming = true;
	const uint32_t frameCount = summary.frameCount;
	if (frameCount == 0)
		return;
	if (Util::OpenCompositeTiming::IsRuntime()) {
		auto captured = Util::OpenCompositeTiming::RequestSnapshot(includeSamples);
		summary.openCompositeTiming = true;
		summary.vrTimingEpoch = captured.epoch;
		summary.vrLatestFrameIndex = captured.latestFrameIndex;
		summary.vrDisplay = captured.display;
		summary.vrSamples = std::move(captured.samples);
		summary.frameMs = captured.display.frame.Average();
		summary.gameGpuMs = captured.display.gpu.Average();
		summary.gameCpuMs = captured.display.cpu.Average();
		summary.hasGameGpu = captured.display.gpu.count != 0;
		summary.hasGameCpu = captured.display.cpu.count != 0;
		summary.sampleFrameCount = captured.latest.frameIndex;
		summary.frameSampleMs = captured.latest.frameMs;
		summary.gameGpuSampleMs = captured.latest.gpuMs;
		summary.gameCpuSampleMs = captured.latest.cpuMs;
		summary.hasFrameSample = captured.latest.hasFrame;
		summary.hasGameGpuSample = captured.latest.hasGpu;
		summary.hasGameCpuSample = captured.latest.hasCpu;
		return;
	}
	if (cache.lastSampleFrame != 0 && frameCount != cache.lastSampleFrame && frameCount != cache.lastSampleFrame + 1) {
		cache.cursor.Reset();
		cache.window = {};
		cache.samples.clear();
	}
	const bool newGameFrame = cache.lastSampleFrame != frameCount;
	cache.lastSampleFrame = frameCount;
	if (newGameFrame)
		cache.samples.clear();
	if (now >= cache.nextPoll && (newGameFrame || now - cache.lastPoll >= kOpenVRTimingPollDelay)) {
		cache.samples.clear();
		cache.lastPoll = now;
		cache.nextPoll = now + kOpenVRTimingRetryDelay;
		bool faulted = false;
		auto* compositor = Util::OpenVRFrameTiming::TryResolveCompositor(&faulted);
		if (compositor && !faulted) {
			std::array<vr::Compositor_FrameTiming,
				Util::VRFrameTiming::kMaxCatchUpFrames + Util::VRFrameTiming::kCompletionLagFrames>
				history{};
			const auto count = Util::VRFrameTiming::ReadRecentHistory(
				std::span<vr::Compositor_FrameTiming>(history), cache.cursor.lastFrameIndex, [&](auto& timing, uint32_t framesAgo) {
					return Util::OpenVRFrameTiming::TryGetFrameTiming(compositor, &timing, &faulted, framesAgo);
				});
			const auto epoch = cache.cursor.epoch;
			cache.cursor.Consume(std::span<const vr::Compositor_FrameTiming>(history.data(), count), [&](const auto& timing) {
				cache.samples.push_back(Util::VRFrameTiming::Decode(timing));
			});
			if (epoch != cache.cursor.epoch)
				cache.window = {};
			for (const auto& sample : cache.samples)
				cache.window.Push(sample);
			if (cache.cursor.latestSystemTime > 0.0 && cache.cursor.latestSystemTime != cache.observedSystemTime) {
				cache.lastObservation = now;
				cache.observedSystemTime = cache.cursor.latestSystemTime;
			}
			if (count != 0 && !faulted)
				cache.nextPoll = {};
		}
		if (faulted) {
			// A failed read invalidates measurement ownership, not future live polling.
			cache.cursor.Reset();
			cache.window = {};
			cache.samples.clear();
		}
	}
	summary.vrTimingEpoch = cache.cursor.epoch;
	summary.vrLatestFrameIndex = cache.cursor.latestFrameIndex;
	const double age = std::chrono::duration<double>(now - cache.lastObservation).count();
	summary.vrDisplay = cache.window.Get(cache.cursor.latestSystemTime + age);
	summary.frameMs = summary.vrDisplay.frame.Average();
	summary.gameGpuMs = summary.vrDisplay.gpu.Average();
	summary.gameCpuMs = summary.vrDisplay.cpu.Average();
	summary.hasGameGpu = summary.vrDisplay.gpu.count != 0;
	summary.hasGameCpu = summary.vrDisplay.cpu.count != 0;
	if (frameCount == cache.lastSampleFrame && age < Util::VRFrameTiming::kDisplayWindowSeconds) {
		if (includeSamples)
			summary.vrSamples = cache.samples;
		if (!cache.samples.empty()) {
			const auto& sample = cache.samples.back();
			summary.sampleFrameCount = sample.frameIndex;
			summary.frameSampleMs = sample.frameMs;
			summary.gameGpuSampleMs = sample.gpuMs;
			summary.gameCpuSampleMs = sample.cpuMs;
			summary.hasFrameSample = sample.hasFrame;
			summary.hasGameGpuSample = sample.hasGpu;
			summary.hasGameCpuSample = sample.hasCpu;
		}
	}
#else
	(void)summary;
	(void)now;
	(void)includeSamples;
#endif
}

static void CaptureFlatGameTiming(Profiler& profiler, ProfilingRenderer::PerformanceTimingSummary& summary, bool includeSamples)
{
	summary.flatTiming = true;
	const auto* history = profiler.GetFlatTiming();
	if (!history)
		return;
	summary.flatPresentId = history->presentId;
	summary.flatTimingEpoch = history->epoch;
	// D3D11 timestamps cannot describe the frame-generation swap chain's D3D12 work.
	if (globals::features::upscaling.IsFrameGenerationDx12PathActive())
		return;
	if (includeSamples)
		summary.flatSamples.assign(history->samples.begin(), history->samples.end());
	TimingAverage gpuAverage, cpuAverage;
	uint32_t count = 0;
	for (auto it = history->samples.rbegin(); it != history->samples.rend() && count < kDisplayedRollingFrameCount; ++it) {
		if (!it->resolved)
			continue;
		++count;
		if (it->hasGpu)
			gpuAverage.Push(it->gpuMs);
		if (it->hasCpu)
			cpuAverage.Push(it->cpuMs);
		if (count == 1) {
			summary.samplePresentId = it->presentId;
			summary.sampleFrameCount = it->frame;
			summary.gameGpuSampleMs = it->gpuMs;
			summary.gameCpuSampleMs = it->cpuMs;
			summary.hasGameGpuSample = it->hasGpu;
			summary.hasGameCpuSample = it->hasCpu;
		}
	}
	summary.gameGpuMs = gpuAverage.Get();
	summary.gameCpuMs = cpuAverage.Get();
	summary.hasGameGpu = gpuAverage.HasSamples() && summary.hasGameGpuSample;
	summary.hasGameCpu = cpuAverage.HasSamples() && summary.hasGameCpuSample;
}

static void NormalizeGameFrameTiming(ProfilingRenderer::PerformanceTimingSummary& summary)
{
	// Frame cadence is independent of overlapping CPU/GPU work and compositor waits.
	if (!IsPositiveFinite(summary.frameMs))
		summary.frameMs = 0.0f;
	summary.fps = summary.frameMs > 0.0f ? 1000.0f / summary.frameMs : 0.0f;
	summary.hasFrameSample = summary.hasFrameSample && IsPositiveFinite(summary.frameSampleMs);
	if (!summary.hasFrameSample)
		summary.frameSampleMs = 0.0f;
	summary.fpsSample = summary.hasFrameSample ? 1000.0f / summary.frameSampleMs : 0.0f;
}

static int ScaleToUiInt(float value)
{
	return std::max(1, static_cast<int>(std::round(value * Util::GetUIScale())));
}

static ImU32 HslToImU32(float h, float s, float l)
{
	auto hue2rgb = [](float p, float q, float t) -> float {
		if (t < 0.0f)
			t += 1.0f;
		if (t > 1.0f)
			t -= 1.0f;
		if (t < 1.0f / 6.0f)
			return p + (q - p) * 6.0f * t;
		if (t < 0.5f)
			return q;
		if (t < 2.0f / 3.0f)
			return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
		return p;
	};

	float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
	float p = 2.0f * l - q;
	float r = hue2rgb(p, q, h + 1.0f / 3.0f);
	float g = hue2rgb(p, q, h);
	float b = hue2rgb(p, q, h - 1.0f / 3.0f);

	return IM_COL32(
		static_cast<uint8_t>(r * 255.0f),
		static_cast<uint8_t>(g * 255.0f),
		static_cast<uint8_t>(b * 255.0f),
		255);
}

static uint32_t FinalizeHash(uint32_t hash)
{
	hash ^= hash >> 16;
	hash *= 0x7feb352du;
	hash ^= hash >> 15;
	hash *= 0x846ca68bu;
	hash ^= hash >> 16;
	return hash;
}

static uint32_t StableHash(std::string_view value)
{
	uint32_t hash = 2166136261u;
	for (const unsigned char c : value) {
		hash ^= c;
		hash *= 16777619u;
	}

	return FinalizeHash(hash);
}

static uint32_t MixHash(uint32_t hash, uint32_t salt)
{
	hash ^= salt + 0x9e3779b9u + (hash << 6) + (hash >> 2);
	return FinalizeHash(hash);
}

static float HashToUnitFloat(uint32_t hash)
{
	return static_cast<float>(static_cast<double>(hash) / 4294967296.0);
}

static float GetColorMarkerExtraWidth()
{
	return std::ceil(std::max(6.0f, ImGui::GetTextLineHeight() * 0.65f) + ImGui::GetStyle().ItemInnerSpacing.x);
}

static void RenderColorMarker(ImU32 color)
{
	const float lineHeight = ImGui::GetTextLineHeight();
	const float markerSize = std::max(6.0f, std::floor(lineHeight * 0.65f));
	const ImVec2 cursor = ImGui::GetCursorScreenPos();
	const float markerY = cursor.y + (lineHeight - markerSize) * 0.5f;
	const ImVec2 markerMin(cursor.x, markerY);
	const ImVec2 markerMax(cursor.x + markerSize, markerY + markerSize);

	auto* drawList = ImGui::GetWindowDrawList();
	drawList->AddRectFilled(markerMin, markerMax, color, 2.0f);
	drawList->AddRect(markerMin, markerMax, ImGui::GetColorU32(ImGuiCol_Border), 2.0f);

	ImGui::Dummy(ImVec2(markerSize, lineHeight));
	ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
}

static void ReplaceAll(std::string& value, std::string_view from, std::string_view to)
{
	if (from.empty())
		return;

	size_t pos = 0;
	while ((pos = value.find(from.data(), pos, from.size())) != std::string::npos) {
		value.replace(pos, from.size(), to.data(), to.size());
		pos += to.size();
	}
}

static std::string BuildProfilerGraphLabel(std::string_view label)
{
	std::string result(label.data(), label.size());
	ReplaceAll(result, "ScreenSpaceShadows", "SSShadows");
	ReplaceAll(result, "ScreenSpace", "SS");
	ReplaceAll(result, "CommunityShaders", "CS");
	ReplaceAll(result, "SubsurfaceScattering", "SSS");
	ReplaceAll(result, "DynamicResolution", "DynRes");
	ReplaceAll(result, "Visualization", "Viz");
	ReplaceAll(result, "Composite", "Comp");
	ReplaceAll(result, "Dispatch", "Disp");
	ReplaceAll(result, "Foveated", "Fov");
	ReplaceAll(result, "Periphery", "Periph");
	ReplaceAll(result, "Temporal", "Temp");
	ReplaceAll(result, "Dynamic", "Dyn");
	ReplaceAll(result, "Resolution", "Res");
	ReplaceAll(result, "Upscaling", "Upscale");
	ReplaceAll(result, "Render", "Rnd");
	ReplaceAll(result, "Shader", "Shd");
	ReplaceAll(result, "::", ":");

	constexpr size_t kMaxGraphLabelLength = 34;
	if (result.size() > kMaxGraphLabelLength)
		result = result.substr(0, kMaxGraphLabelLength - 2) + "..";

	return result;
}

static bool TryMatchTimingPrefix(std::string_view timerName, std::string_view prefix, bool compactLabel, std::string& label)
{
	if (!Util::FeatureProfiling::Matches(timerName, prefix))
		return false;

	if (compactLabel && timerName != prefix) {
		const auto compact = timerName.substr(prefix.size() + 2);
		label.assign(compact.data(), compact.size());
	} else {
		label.assign(timerName.data(), timerName.size());
	}
	return true;
}

static int ComputeGraphLegendWidth(const std::vector<legit::ProfilerTask>& tasks, int totalWidth, int minGraphWidth, float& textScale)
{
	if (tasks.empty())
		return 0;

	const float uiScale = Util::GetUIScale();
	const int availableLegendWidth = std::max(0, totalWidth - std::min(minGraphWidth, totalWidth));
	const float markerAndConnectorWidth = (3.0f + 5.0f + 18.0f + 8.0f + 5.0f) * uiScale;
	const float timeWidth = ImGui::CalcTextSize("000.00ms").x;
	float labelWidth = 0.0f;
	for (const auto& task : tasks) {
		const auto& label = task.displayName.empty() ? task.name : task.displayName;
		labelWidth = std::max(labelWidth, ImGui::CalcTextSize(label.c_str()).x);
	}
	const float textMargin = 5.0f * uiScale;
	const float trailingMargin = 10.0f * uiScale;
	const float textSpace = std::max(0.0f, availableLegendWidth - markerAndConnectorWidth - trailingMargin);
	const float fitScale = std::min(
		(textSpace - textMargin) / std::max(1.0f, timeWidth + labelWidth),
		(textSpace - 48.0f * uiScale) / std::max(1.0f, labelWidth));
	textScale = std::clamp(fitScale, ImGuiUtils::ProfilerGraph::kLegendTextScale, textScale);
	const float textColumnWidth = std::max(48.0f * uiScale, timeWidth * textScale + textMargin);
	const int desiredLegendWidth = static_cast<int>(std::ceil(markerAndConnectorWidth + textColumnWidth + labelWidth * textScale + trailingMargin));
	return std::min(desiredLegendWidth, availableLegendWidth);
}

static bool HasLiveTimingMode(const Profiler::TimerResult& result, bool cpuMode)
{
	return cpuMode ? result.activeCpu : result.activeGpu;
}

static bool HasTimingHistory(const Profiler::TimerResult& result, bool cpuMode)
{
	return cpuMode ? result.hasCpu && result.cpuHistoryCount != 0 : result.hasGpu && result.historyCount != 0;
}

static bool HasAnyLiveTimingMode(const Profiler::TimerResult& result)
{
	return result.activeGpu || result.activeCpu;
}

struct DisplayTimingStats
{
	float timeMs = 0.0f;
	float avgMs = 0.0f;
	float p95Ms = 0.0f;
	float p99Ms = 0.0f;
};

enum class DisplayTimingContribution
{
	Self,
	Outermost
};

static uint32_t CollectDisplayTimingSamples(
	const Profiler::TimerResult& result,
	bool cpuMode,
	std::array<float, kDisplayedRollingFrameCount>& samples,
	DisplayTimingContribution contribution = DisplayTimingContribution::Self)
{
	samples.fill(0.0f);

	const uint32_t historyCount = cpuMode ? result.cpuHistoryCount : result.historyCount;
	if (historyCount == 0)
		return 0;

	std::array<float, kDisplayedRollingFrameCount> collectedSamples{};
	uint32_t sampleCount = 0;
	const bool outermost = contribution == DisplayTimingContribution::Outermost;
	for (uint32_t offset = 0; offset < historyCount && sampleCount < kDisplayedRollingFrameCount; ++offset) {
		const uint32_t historyIndex = historyCount - 1 - offset;
		const float sample = cpuMode ?
		                         (outermost ? result.GetOutermostCpuHistorySample(historyIndex) : result.GetCpuHistorySample(historyIndex)) :
		                         (outermost ? result.GetOutermostGpuHistorySample(historyIndex) : result.GetHistorySample(historyIndex));
		if (!IsDisplayTimingSampleValid(sample))
			continue;

		collectedSamples[kDisplayedRollingFrameCount - 1 - sampleCount] = sample;
		sampleCount++;
	}

	const uint32_t sourceOffset = kDisplayedRollingFrameCount - sampleCount;
	for (uint32_t i = 0; i < sampleCount; ++i)
		samples[i] = collectedSamples[sourceOffset + i];

	return sampleCount;
}

static DisplayTimingStats ComputeDisplayTimingStats(
	const std::array<float, kDisplayedRollingFrameCount>& samples,
	uint32_t sampleCount,
	bool includePercentiles = true)
{
	const auto stats = Util::ProfilerTiming::CalculateStatistics(
		{ samples.data(), sampleCount }, includePercentiles);
	return { stats.average, stats.average, stats.p95, stats.p99 };
}

static bool TryGetDisplayTimingStats(const Profiler::TimerResult& result, bool cpuMode, DisplayTimingStats& stats)
{
	std::array<float, kDisplayedRollingFrameCount> samples{};
	const uint32_t sampleCount = CollectDisplayTimingSamples(result, cpuMode, samples);
	if (sampleCount == 0)
		return false;

	stats = ComputeDisplayTimingStats(samples, sampleCount);
	return true;
}

struct DisplayTimingSampleAccumulator
{
	void Add(const std::array<float, kDisplayedRollingFrameCount>& sourceSamples, uint32_t sourceSampleCount)
	{
		if (sourceSampleCount == 0)
			return;

		sampleCount = std::max(sampleCount, sourceSampleCount);
		const uint32_t sampleOffset = kDisplayedRollingFrameCount - sourceSampleCount;
		for (uint32_t i = 0; i < sourceSampleCount; ++i)
			samples[sampleOffset + i] += sourceSamples[i];
	}

	[[nodiscard]] DisplayTimingStats GetStats(bool includePercentiles = true) const
	{
		if (sampleCount == 0)
			return {};

		std::array<float, kDisplayedRollingFrameCount> compactSamples{};
		const uint32_t sampleOffset = kDisplayedRollingFrameCount - sampleCount;
		for (uint32_t i = 0; i < sampleCount; ++i)
			compactSamples[i] = samples[sampleOffset + i];

		return ComputeDisplayTimingStats(compactSamples, sampleCount, includePercentiles);
	}

	[[nodiscard]] bool HasSamples() const { return sampleCount > 0; }

	std::array<float, kDisplayedRollingFrameCount> samples{};
	uint32_t sampleCount = 0;
};

static float GetTimingTableMetricWidth()
{
	return std::max(kTimingTableMetricColumnWidth * Util::GetUIScale(), ImGui::CalcTextSize("000.000").x);
}

static float GetTimingTablePercentWidth()
{
	return std::max(kTimingTablePercentColumnWidth * Util::GetUIScale(), ImGui::CalcTextSize("100.0").x);
}

static float GetPassTableMinimumWidth()
{
	return GetTimingTableMetricWidth() * 3 + GetTimingTablePercentWidth() +
	       ImGui::GetStyle().CellPadding.x * 10 + ImGui::GetStyle().ScrollbarSize +
	       ImGui::GetFontSize() * kMinimumPassLabelEm;
}

static float GetTextColumnWidth(const char* header, const std::vector<std::string>& labels, float extraWidth = 0.0f)
{
	float width = ImGui::CalcTextSize(header).x;
	for (const auto& label : labels)
		width = std::max(width, ImGui::CalcTextSize(label.c_str()).x);

	return std::ceil(width + ImGui::GetStyle().CellPadding.x * 2.0f + extraWidth);
}

ImU32 ProfilingRenderer::GetGroupColor(std::string_view groupName)
{
	const uint32_t hash = StableHash(groupName);
	const float hue = HashToUnitFloat(hash);
	const float saturation = 0.68f + HashToUnitFloat(MixHash(hash, 0xA511E9B3u)) * 0.12f;
	const float lightness = 0.50f + HashToUnitFloat(MixHash(hash, 0x63D83595u)) * 0.10f;
	return HslToImU32(hue, saturation, lightness);
}

uint32_t ProfilingRenderer::ToLegitColor(ImU32 imColor)
{
	uint8_t r = (imColor >> 0) & 0xFF;
	uint8_t g = (imColor >> 8) & 0xFF;
	uint8_t b = (imColor >> 16) & 0xFF;
	return (0xFF << 24) | (b << 16) | (g << 8) | r;
}

ImVec4 ProfilingRenderer::HeatColor(float value, float maxValue)
{
	if (maxValue <= 0.0f)
		return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

	float x = std::clamp(value / maxValue, 0.0f, 1.0f);

	float x2 = x * x;
	float x3 = x2 * x;
	float x4 = x2 * x2;
	float x5 = x3 * x2;

	float r = 0.13572138f + 4.61539260f * x - 42.66032258f * x2 + 132.13108234f * x3 - 152.94239396f * x4 + 59.28637943f * x5;
	float g = 0.09140261f + 2.19418839f * x + 4.84296658f * x2 - 14.18503333f * x3 + 4.27729857f * x4 + 2.82956604f * x5;
	float b = 0.10667330f + 12.64194608f * x - 60.58204836f * x2 + 110.36276771f * x3 - 89.90310912f * x4 + 27.34824973f * x5;

	float alpha = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).w;

	return ImVec4(std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), alpha);
}

void ProfilingRenderer::TextHeat(const char* fmt, float value, float maxValue)
{
	ImVec4 bg = HeatColor(value, maxValue);
	ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, ImGui::GetColorU32(bg));
	ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), fmt, value);
}

void ProfilingRenderer::RenderTimingModeToggle()
{
	int mode = static_cast<int>(timingMode);

	const MenuUI::Choice choices[] = {
		{ "gpu", "GPU", "", "Graphics-card timings. Inspect render-pass self time, excluding profiled descendants." },
		{ "cpu", "CPU", "", "Processor timings. Inspect processor self time, excluding profiled descendants." }
	};
	const int chosen = MenuUI::ChoiceCards("ProfilingTimingMode", timingMode == TimingMode::GPU ? 0 : 1, choices);
	if (chosen >= 0)
		mode = static_cast<int>(chosen == 0 ? TimingMode::GPU : TimingMode::CPU);

	const auto newMode = static_cast<TimingMode>(mode);
	if (newMode != timingMode) {
		timingMode = newMode;
		timeSinceLastUpdate = kStatsRefreshSeconds;
		gpuGraph = ImGuiUtils::ProfilerGraph{ Profiler::kHistorySize };
		gpuGraphGate.Reset();
	}
}

void ProfilingRenderer::SetupTimingTableColumns(float passColumnWidth, bool includePercentColumn)
{
	const float metricWidth = GetTimingTableMetricWidth();
	ImGui::TableSetupColumn("Pass", passColumnWidth > 0 ? ImGuiTableColumnFlags_WidthFixed : ImGuiTableColumnFlags_WidthStretch, passColumnWidth);
	ImGui::TableSetupColumn("Avg", ImGuiTableColumnFlags_WidthFixed, metricWidth);
	ImGui::TableSetupColumn("P95", ImGuiTableColumnFlags_WidthFixed, metricWidth);
	ImGui::TableSetupColumn("P99", ImGuiTableColumnFlags_WidthFixed, metricWidth);
	if (includePercentColumn)
		ImGui::TableSetupColumn("%", ImGuiTableColumnFlags_WidthFixed, GetTimingTablePercentWidth());
}

void ProfilingRenderer::RenderGraph(float height)
{
	auto& profiler = (*globals::profiler);
	std::vector<legit::ProfilerTask> tasks;
	double accumulated = 0.0;
	const auto appendPass = [&](const std::string& name, const std::string& group, float averageMs) {
		legit::ProfilerTask task;
		task.startTime = accumulated / 1000.0;
		task.endTime = (accumulated + averageMs) / 1000.0;
		task.name = name;
		task.displayName = BuildProfilerGraphLabel(name);
		task.color = ToLegitColor(GetGroupColor(group));
		tasks.push_back(task);
		accumulated += averageMs;
	};
	for (const auto& group : cachedGroups) {
		if (group.passes.empty())
			appendPass(group.name, group.name, group.totalAvgMs);
		else
			for (const auto& pass : group.passes)
				appendPass(group.name + "::" + pass.label, group.name, pass.avgMs);
	}

	if (tasks.empty())
		return;

	if (globals::state && gpuGraphGate.ShouldSample(globals::state->frameCount, profiler.GetHistoryEpoch()))
		gpuGraph.LoadFrameData(tasks.data(), tasks.size());

	float maxFrameTimeSec = gpuGraph.GetPeakFrameTime() * kGraphHeadroomScale;
	if (maxFrameTimeSec < kMainGraphMinFrameTimeSec)
		maxFrameTimeSec = kMainGraphMinFrameTimeSec;

	const float uiScale = Util::GetUIScale();
	const int totalWidth = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x));
	const float graphHeight = height > 0 ? height : kMainGraphHeight * uiScale;
	float legendTextScale = gpuGraph.GetLegendTextScale(graphHeight, uiScale);
	const int legendWidth = ComputeGraphLegendWidth(tasks, totalWidth, ScaleToUiInt(kMinimumHistoryWidth), legendTextScale);
	const int graphWidth = std::max(1, totalWidth - legendWidth);

	gpuGraph.RenderTimings(static_cast<float>(graphWidth), static_cast<float>(legendWidth), graphHeight, 0, maxFrameTimeSec, uiScale, legendTextScale);

	ImGui::Spacing();
}

ProfilingRenderer::FeatureTimingData ProfilingRenderer::CollectFeatureTimingData(
	const std::string& featurePrefix,
	bool cpuMode,
	bool includePercentiles)
{
	const auto* view = Util::FeatureProfiling::Find(featurePrefix);
	if (view && !view->HasOwnedTimings(cpuMode))
		return {};
	std::vector<std::string> prefixes;
	if (view) {
		if (!view->ownedRoot.empty())
			prefixes.emplace_back(view->ownedRoot);
		for (auto prefix : view->ownedPrefixes)
			prefixes.emplace_back(prefix);
	} else {
		prefixes.push_back(featurePrefix);
	}
	return CollectFeatureTimingData(prefixes, cpuMode, includePercentiles, TimingAttribution::Feature, view && !view->ownedPrefixes.empty());
}

ProfilingRenderer::FeatureTimingData ProfilingRenderer::CollectFeatureTimingData(
	const std::vector<std::string>& featurePrefixes,
	bool cpuMode,
	bool includePercentiles,
	TimingAttribution attribution,
	bool useSelfTimesForTotal,
	const std::vector<Profiler::TimerResult>* timingResults)
{
	FeatureTimingData data;
	data.attribution = attribution;
	if (!globals::profiler || !globals::profiler->IsInitialized())
		return data;
	const auto& results = timingResults ? *timingResults : globals::profiler->GetResults(false);
	DisplayTimingSampleAccumulator totalSamples;
	const bool compactLabel = featurePrefixes.size() == 1;
	for (const auto& r : results) {
		if (!r.valid || !HasTimingHistory(r, cpuMode))
			continue;

		std::string label;
		for (const auto& prefix : featurePrefixes) {
			if (TryMatchTimingPrefix(r.name, prefix, compactLabel, label))
				break;
		}
		if (label.empty())
			continue;

		std::array<float, kDisplayedRollingFrameCount> samples{};
		const uint32_t sampleCount = CollectDisplayTimingSamples(r, cpuMode, samples);
		if (sampleCount == 0)
			continue;

		const auto stats = ComputeDisplayTimingStats(samples, sampleCount, includePercentiles);
		float timeMs = stats.timeMs;
		float avg = stats.avgMs;
		float p95 = stats.p95Ms;
		float p99 = stats.p99Ms;
		data.entries.push_back({ label, r.name, timeMs, avg, p95, p99 });
		data.maxAvg = std::max(data.maxAvg, avg);
		data.maxP95 = std::max(data.maxP95, p95);
		data.maxP99 = std::max(data.maxP99, p99);
		if (attribution == TimingAttribution::Feature) {
			// Selected passes can nest across roots or inside an unselected parent.
			const auto contribution = useSelfTimesForTotal ? DisplayTimingContribution::Self : DisplayTimingContribution::Outermost;
			std::array<float, kDisplayedRollingFrameCount> contributionSamples{};
			const uint32_t contributionSampleCount = CollectDisplayTimingSamples(r, cpuMode, contributionSamples, contribution);
			totalSamples.Add(contributionSamples, contributionSampleCount);
		}
	}

	const auto totalStats = totalSamples.GetStats(includePercentiles);
	data.totalAvg = totalStats.avgMs;
	data.totalP95 = totalStats.p95Ms;
	data.totalP99 = totalStats.p99Ms;

	data.maxAvg = std::max(data.maxAvg, data.totalAvg);
	data.maxP95 = std::max(data.maxP95, data.totalP95);
	data.maxP99 = std::max(data.maxP99, data.totalP99);

	return data;
}

void ProfilingRenderer::UpdateStableFeatureStatistics(FeatureTimingData& retained, FeatureTimingData current)
{
	std::unordered_map<std::string, size_t> rowIndices;
	rowIndices.reserve(retained.entries.size() + current.entries.size());
	for (size_t index = 0; index < retained.entries.size(); ++index) {
		auto& row = retained.entries[index];
		rowIndices.emplace(row.colorKey, index);
		row.timeMs = row.avgMs = row.p95Ms = row.p99Ms = 0.0f;
		row.hasSamples = false;
	}
	for (auto& row : current.entries) {
		const auto [it, inserted] = rowIndices.try_emplace(row.colorKey, retained.entries.size());
		if (inserted)
			retained.entries.push_back(std::move(row));
		else
			retained.entries[it->second] = std::move(row);
	}
	current.entries = std::move(retained.entries);
	retained = std::move(current);
}

bool ProfilingRenderer::RenderFeatureTimingGraph(const std::string& featurePrefix, const FeatureTimingData& data, ImGuiUtils::ProfilerGraph& graph, Util::GraphSampleGate& gate, int graphHeight)
{
	(void)featurePrefix;

	if (data.entries.empty())
		return false;

	std::vector<legit::ProfilerTask> tasks;
	tasks.reserve(data.entries.size());
	double accumulated = 0.0;
	for (const auto& e : data.entries) {
		legit::ProfilerTask task;
		task.startTime = accumulated / 1000.0;
		task.endTime = (accumulated + e.timeMs) / 1000.0;
		task.name = e.colorKey;
		task.displayName = BuildProfilerGraphLabel(e.label);
		task.color = ToLegitColor(GetGroupColor(e.colorKey));
		tasks.push_back(task);
		accumulated += e.timeMs;
	}

	if (tasks.empty())
		return false;

	if (globals::state && gate.ShouldSample(globals::state->frameCount, globals::profiler->GetHistoryEpoch()))
		graph.LoadFrameData(tasks.data(), tasks.size());

	float maxFrameTimeSec = graph.GetPeakFrameTime() * kGraphHeadroomScale;
	if (maxFrameTimeSec < kFeatureGraphMinFrameTimeSec)
		maxFrameTimeSec = kFeatureGraphMinFrameTimeSec;

	const float uiScale = Util::GetUIScale();
	const int totalWidth = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x));
	const float legendHeight = static_cast<float>(tasks.size()) * ImGuiUtils::ProfilerGraph::GetLegendRowHeight(uiScale) +
	                           ImGuiUtils::ProfilerGraph::kLegendBottomMargin * uiScale;
	const float scaledGraphHeight = std::max(static_cast<float>(graphHeight) * uiScale, std::min(legendHeight, kMainGraphHeight * uiScale));
	float legendTextScale = graph.GetLegendTextScale(scaledGraphHeight, uiScale);
	const int legendWidth = ComputeGraphLegendWidth(tasks, totalWidth, ScaleToUiInt(24.0f), legendTextScale);
	const int graphWidth = std::max(1, totalWidth - legendWidth);

	graph.RenderTimings(static_cast<float>(graphWidth), static_cast<float>(legendWidth), scaledGraphHeight, 0, maxFrameTimeSec, uiScale, legendTextScale);
	return true;
}

bool ProfilingRenderer::RenderTimingSection(const std::string& key, const FeatureTimingData& data, bool cpuMode, bool showTable)
{
	const bool shared = data.attribution == TimingAttribution::Shared;
	if (data.entries.empty()) {
		ImGui::TextDisabled("No %s samples in this section.", cpuMode ? "CPU" : "GPU");
		Util::AddTooltip("These timers have no valid recorded samples. Other sections may show shared-pass timings or results from a separate measurement. No samples does not mean zero cost.");
		return false;
	}

	ImGui::PushID(key.c_str());
	const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
	auto& state = featureGraphs[key];
	auto& graph = cpuMode ? state.cpuGraph : state.gpuGraph;
	auto& gate = cpuMode ? state.cpuGate : state.gpuGate;
	if (RenderFeatureTimingGraph(key, data, graph, gate, 100))
		ImGui::Spacing();

	if (!showTable && !shared) {
		ImGui::Text("Instrumented average: %.3f ms", data.totalAvg);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextWrapped(
				"Average %s time per frame recorded by this feature's profiler timers, over up to %u recent valid frame samples. Refreshed every %.0f second.\n\n"
				"Nested timings are counted only once. Work outside these timers is not included, so this is not total frame time or the saving from disabling the feature. Use Performance Tuning's on/off comparison to measure that saving.",
				cpuMode ? "CPU" : "GPU", kDisplayedRollingFrameCount, kStatsRefreshSeconds);
	}

	if (showTable || shared) {
		const auto& table = data;
		std::vector<std::string> passLabels;
		passLabels.reserve(table.entries.size() + 1);
		for (const auto& e : table.entries)
			passLabels.push_back(e.label);
		if (!shared)
			passLabels.emplace_back("Instrumented subtotal");
		const float metricAndPaddingWidth = GetTimingTableMetricWidth() * 3 + ImGui::GetStyle().CellPadding.x * 8;
		const bool scroll = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 8 + metricAndPaddingWidth;
		const float innerWidth = scroll ? GetTextColumnWidth("Pass", passLabels, GetColorMarkerExtraWidth()) + metricAndPaddingWidth : 0;
		const float height = scroll ? static_cast<float>(passLabels.size() + 1) * (ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2) + ImGui::GetStyle().ScrollbarSize + 2 : 0;
		if (!ImGui::BeginTable("##FeatureTimers", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX | (scroll ? ImGuiTableFlags_ScrollX : ImGuiTableFlags_None), { 0, height }, innerWidth))
			return true;
		const SKSE::stl::scope_exit endTable([] { ImGui::EndTable(); });
		SetupTimingTableColumns(0, false);
		ImGui::TableHeadersRow();

		for (const auto& e : table.entries) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			RenderColorMarker(GetGroupColor(e.colorKey));
			ImGui::TextWrapped("%s", e.label.c_str());
			if (e.hasSamples && shared)
				Util::AddTooltip(Util::FeatureProfiling::sharedCoverage);
			if (!e.hasSamples) {
				Util::AddTooltip("No samples in the current capture. The row is retained so pass positions stay fixed.");
				for (int column = 0; column < 3; ++column) {
					ImGui::TableNextColumn();
					ImGui::TextDisabled("-");
				}
				continue;
			}
			ImGui::TableNextColumn();
			TextHeat("%.3f", e.avgMs, table.maxAvg);
			ImGui::TableNextColumn();
			TextHeat("%.3f", e.p95Ms, table.maxP95);
			ImGui::TableNextColumn();
			TextHeat("%.3f", e.p99Ms, table.maxP99);
		}

		if (!shared) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.6f, 1.0f), "Instrumented subtotal");
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::TextWrapped("Subtotal excludes nesting overlap. Each row is self time, excluding profiled descendants.");
			ImGui::TableNextColumn();
			ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.6f, 1.0f), "%.3f", table.totalAvg);
			ImGui::TableNextColumn();
			ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.6f, 1.0f), "%.3f", table.totalP95);
			ImGui::TableNextColumn();
			ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.6f, 1.0f), "%.3f", table.totalP99);
		}
	}
	return true;
}

bool ProfilingRenderer::RenderFeatureTimingData(const std::string& featurePrefix, FeatureTimingMode featureMode, bool showTable)
{
	const bool cpuMode = featureMode == FeatureTimingMode::CPU;
	ImGui::PushID(cpuMode ? "CPU" : "GPU");
	const SKSE::stl::scope_exit restoreMode([] { ImGui::PopID(); });
	const auto* view = Util::FeatureProfiling::Find(featurePrefix);
	const auto renderSection = [&](const std::string& key, bool table, const auto& collect, uint64_t externalEpoch = 0) {
		auto& cache = featureStatistics[key][cpuMode ? 1 : 0];
		const double now = ImGui::GetTime();
		const uint64_t epoch = globals::profiler->GetHistoryEpoch();
		const uint64_t captureEpoch = globals::profiler->GetGpuCaptureEpoch();
		if (cache.lastDrawAt >= 0 && (now < cache.lastDrawAt || now - cache.lastDrawAt > 2.0 * kStatsRefreshSeconds))
			cache = {};
		cache.lastDrawAt = now;
		const bool historyCleared = cache.historyEpoch != epoch && globals::profiler->GetResults(false).empty();
		const bool resetDisplay = cache.updatedAt < 0.0 || historyCleared || cache.captureEpoch != captureEpoch || cache.externalEpoch != externalEpoch;
		if (resetDisplay) {
			if (auto graph = featureGraphs.find(key); graph != featureGraphs.end()) {
				(cpuMode ? graph->second.cpuGraph : graph->second.gpuGraph) = ImGuiUtils::ProfilerGraph{ kFeatureGraphHistorySize };
				(cpuMode ? graph->second.cpuGate : graph->second.gpuGate).Reset();
			}
		}
		if (resetDisplay || now - cache.updatedAt >= kStatsRefreshSeconds) {
			UpdateStableFeatureStatistics(cache.data, collect(true));
			cache.updatedAt = now;
			cache.historyEpoch = epoch;
			cache.externalEpoch = externalEpoch;
			cache.captureEpoch = captureEpoch;
		}
		return RenderTimingSection(key, cache.data, cpuMode, table);
	};
	bool rendered = false;
	if (!view || view->HasOwnedTimings(cpuMode)) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading(cpuMode ? "Feature CPU timings (ms)" : "Feature GPU timings (ms)");
		rendered = renderSection(featurePrefix, showTable,
			[&](bool statistics) { return CollectFeatureTimingData(featurePrefix, cpuMode, statistics); });
	}
	if (!cpuMode && featurePrefix == "NeuralRendering") {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("NR inference GPU timings (D3D12, ms)", "Latest completed NGX evaluation times, summed per frame across eyes/regions. Overlap feature GPU timings and are excluded from their subtotal.");
		const auto timings = globals::profiler->GetExternalGpuTimings();
		const auto sampled = std::find_if(timings.begin(), timings.end(), [&](const auto& timing) { return timing.name.starts_with(featurePrefix + "::"); });
		if (sampled != timings.end())
			ImGui::TextDisabled("Latest sampled frame: %u", sampled->frameId);
		std::vector<Profiler::TimerResult> results;
		for (const auto& timing : timings) {
			Profiler::TimerResult result;
			result.name = timing.name;
			result.valid = result.hasGpu = result.activeGpu = timing.history.count != 0;
			result.historyBuffer = timing.history.history;
			result.historyHead = timing.history.head;
			result.historyCount = timing.history.count;
			results.push_back(std::move(result));
		}
		rendered = renderSection(featurePrefix + "::inference", true, [&](bool statistics) { return CollectFeatureTimingData({ featurePrefix }, false, statistics, TimingAttribution::Shared, true, &results); }, globals::profiler->GetGpuCaptureEpoch()) || rendered;
	}
	if (view && !view->sharedPrefixes.empty()) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading(cpuMode ? "Shared CPU pass timings (ms)" : "Shared GPU pass timings (ms)", Util::FeatureProfiling::sharedCoverage);
		std::vector<std::string> prefixes(view->sharedPrefixes.begin(), view->sharedPrefixes.end());
		rendered = renderSection(featurePrefix + "::shared", true,
					   [&](bool statistics) { return CollectFeatureTimingData(prefixes, cpuMode, statistics, TimingAttribution::Shared); }) ||
		           rendered;
	}
	return rendered;
}

bool ProfilingRenderer::RenderFeatureSwitches()
{
	if (!globals::profiler || !globals::profiler->IsInitialized())
		return false;
	std::vector<Feature*> features;
	for (auto* feature : Feature::GetFeatureList())
		if (feature && !feature->IsHiddenFromUserView() && feature->IsInMenu() && CanProfileFeature(feature->GetShortName()))
			features.push_back(feature);
	std::ranges::sort(features, [](Feature* left, Feature* right) { return left->GetDisplayName() < right->GetDisplayName(); });

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Features (in-game switches)", "Switch effects on or off to see the live aggregate change. Your feature settings are retained. Shared shaders are included in the graph, not attributed as individual feature costs.");
	bool changed = false;
	const bool capturing = globals::profiler->GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Running;
	if (ImGui::BeginTable("##ProfilingFeatures", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
		const SKSE::stl::scope_exit endTable([] { ImGui::EndTable(); });
		ImGui::TableSetupColumn("Feature", ImGuiTableColumnFlags_WidthStretch, 2.0f);
		ImGui::TableSetupColumn("In game");
		ImGui::TableHeadersRow();
		for (auto* feature : features) {
			ImGui::PushID(feature->GetShortName().c_str());
			const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextWrapped("%s", feature->GetDisplayName().c_str());
			if (const auto* view = Util::FeatureProfiling::Find(feature->GetShortName()))
				Util::AddTooltip(view->coverage);
			ImGui::TableNextColumn();
			const bool before = feature->IsPerformanceToggleEnabled();
			const auto disabled = Util::DisableGuard(capturing);
			PerformanceTuningRenderer::RenderFeatureEnabledControl(feature, capturing ? "Wait for the active profiling capture to finish." : nullptr);
			if (const auto* failure = PerformanceTuningRenderer::GetFeatureToggleFailureReason(feature))
				MenuUI::AvailabilityNotice(failure);
			changed |= before != feature->IsPerformanceToggleEnabled();
		}
	}
	if (changed)
		globals::profiler->ClearTimers();
	return !features.empty();
}

bool ProfilingRenderer::CanProfileFeature(std::string_view a_feature)
{
	return !Util::FeatureProfiling::IsExcluded(a_feature) &&
	       (Util::FeatureProfiling::Find(a_feature) || HasFeatureTimers(std::string(a_feature)));
}

const char* ProfilingRenderer::GetProfilingDisabledReason()
{
	if (!globals::profiler || !globals::profiler->IsInitialized())
		return "Profiler is unavailable.";
	if (!globals::profiler->IsUserEnabled())
		return "Profiling is off. Open Performance > Profiling to enable it.";
	return nullptr;
}

bool ProfilingRenderer::HasFeatureTimers(const std::string& featurePrefix)
{
	if (!globals::profiler || !globals::profiler->IsInitialized() || Util::FeatureProfiling::IsExcluded(featurePrefix))
		return false;

	const auto* view = Util::FeatureProfiling::Find(featurePrefix);
	for (const auto& result : globals::profiler->GetResults(false)) {
		if (!result.valid || !HasAnyLiveTimingMode(result))
			continue;
		const bool hasOwnedSamples = !view ||
		                             (view->HasOwnedTimings(false) && HasLiveTimingMode(result, false)) ||
		                             (view->HasOwnedTimings(true) && HasLiveTimingMode(result, true));
		if (hasOwnedSamples && (view ? Util::FeatureProfiling::MatchesOwned(*view, result.name) : Util::FeatureProfiling::Matches(result.name, featurePrefix)))
			return true;
		if (view && std::ranges::any_of(view->sharedPrefixes, [&](auto prefix) { return Util::FeatureProfiling::Matches(result.name, prefix); }))
			return true;
	}
	return false;
}

bool ProfilingRenderer::RenderEnabledControl()
{
	const bool available = globals::profiler && globals::profiler->IsInitialized();
	bool enabled = available && globals::profiler->IsUserEnabled();
	const auto disabled = Util::DisableGuard(!available || PerformanceTuningRenderer::HasActiveMeasurements());
	if (Util::Widgets::Checkbox("Enabled", &enabled)) {
		globals::profiler->SetUserEnabled(enabled);
		timeSinceLastUpdate = kStatsRefreshSeconds;
	}
	Util::AddTooltip(available ? "Enable runtime CPU and GPU profiling. No restart required." : "Profiler is unavailable.", ImGuiHoveredFlags_AllowWhenDisabled);
	return enabled;
}

void ProfilingRenderer::RenderStatistics(bool showTable, bool showModeToggle, bool showEnabledToggle)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (showTable)
		NvPerf::DrawSettings();
#endif
	if (!globals::profiler || !globals::profiler->IsInitialized()) {
		MenuUI::PageNotice("Profiler is unavailable.", MenuUI::NoticeKind::Unavailable);
		return;
	}
	auto& profiler = (*globals::profiler);
	if (statisticsHistoryEpoch != profiler.GetHistoryEpoch()) {
		statisticsHistoryEpoch = profiler.GetHistoryEpoch();
		gpuGraph = ImGuiUtils::ProfilerGraph{ Profiler::kHistorySize };
		gpuGraphGate.Reset();
		timeSinceLastUpdate = kStatsRefreshSeconds;
	}
	const bool fullProfilerPage = showTable || showModeToggle;
	const SKSE::stl::scope_exit featureList([fullProfilerPage] { if (fullProfilerPage) RenderFeatureSwitches(); });

	if (fullProfilerPage) {
		const bool profilingEnabled = showEnabledToggle ? RenderEnabledControl() : profiler.IsUserEnabled();
		if (showEnabledToggle)
			ImGui::Separator();
		if (!profilingEnabled) {
			MenuUI::PageNotice("Profiling is off. Turn on Enabled to capture timings.", MenuUI::NoticeKind::Unavailable);
			return;
		}
	} else if (const auto* reason = GetProfilingDisabledReason()) {
		ImGui::TextDisabled("%s", reason);
		return;
	}

	profiler.RequestCapture();
	if (showTable && ImGui::TreeNode("Grass upload details")) {
		const SKSE::stl::scope_exit closeDetails([] { ImGui::TreePop(); });
		const auto snapshot = CSX::ProfilerRecording::GrassUploadDetail::Latest();
		if (snapshot) {
			ImGui::Text("Engine frame %u: %u upload observations", snapshot->frame, snapshot->uploadCount);
			const auto detail = CSX::ProfilerRecording::GrassUploadDetail::ToJson(snapshot).dump(2);
			ImGui::TextUnformatted(detail.c_str());
		} else {
			ImGui::TextUnformatted("Waiting for a captured frame.");
		}
	}
	if (showTable && ImGui::TreeNode("Culling details")) {
		const auto snapshot = CSX::ProfilerRecording::CullingDetail::Latest();
		if (snapshot) {
			ImGui::Text("Engine frame %u: %u native culling observations", snapshot->frame, snapshot->nativeCount);
			const auto detail = CSX::ProfilerRecording::CullingDetail::ToJson(snapshot).dump(2);
			ImGui::TextUnformatted(detail.c_str());
		} else {
			ImGui::TextUnformatted("Waiting for a captured frame.");
		}
		ImGui::TreePop();
	}

	bool cpuMode = (timingMode == TimingMode::CPU);
	if (showModeToggle) {
		RenderTimingModeToggle();
		cpuMode = (timingMode == TimingMode::CPU);
		ImGui::Separator();
	}
	if (fullProfilerPage)
		globals::features::performanceOverlay.DrawRenderTargetProfiling();

	float currentTime = static_cast<float>(ImGui::GetTime());
	float deltaTime = currentTime - lastFrameTime;
	lastFrameTime = currentTime;
	timeSinceLastUpdate += deltaTime;

	if (timeSinceLastUpdate >= kStatsRefreshSeconds) {
		timeSinceLastUpdate = 0.0f;

		cachedGroups.clear();
		cachedTotalAvgMs = 0.0f;
		cachedTotalP95Ms = 0.0f;
		cachedTotalP99Ms = 0.0f;
		cachedMaxAvgMs = 0.0f;
		cachedMaxP95Ms = 0.0f;
		cachedMaxP99Ms = 0.0f;
		std::unordered_map<std::string, size_t> groupIndex;
		std::unordered_map<std::string, DisplayTimingSampleAccumulator> groupSampleTotals;
		DisplayTimingSampleAccumulator totalSamples;

		for (const auto& result : profiler.GetResults(false)) {
			if (!result.valid || !HasTimingHistory(result, cpuMode))
				continue;

			std::array<float, kDisplayedRollingFrameCount> samples{};
			const uint32_t sampleCount = CollectDisplayTimingSamples(result, cpuMode, samples);
			if (sampleCount == 0)
				continue;

			const auto stats = ComputeDisplayTimingStats(samples, sampleCount);
			float avg = stats.avgMs;
			float p95 = stats.p95Ms;
			float p99 = stats.p99Ms;
			totalSamples.Add(samples, sampleCount);

			auto pos = result.name.find("::");
			if (pos != std::string::npos) {
				std::string groupName = result.name.substr(0, pos);
				std::string passLabel = result.name.substr(pos + 2);

				auto it = groupIndex.find(groupName);
				if (it == groupIndex.end()) {
					groupIndex[groupName] = cachedGroups.size();
					cachedGroups.push_back({ groupName, 0, 0, 0 });
				}

				auto& group = cachedGroups[groupIndex[groupName]];
				group.passes.push_back({ passLabel, avg, p95, p99 });
				groupSampleTotals[groupName].Add(samples, sampleCount);
			} else {
				groupIndex[result.name] = cachedGroups.size();
				cachedGroups.push_back({ result.name, avg, p95, p99 });
			}
		}

		const auto totalStats = totalSamples.GetStats();
		cachedTotalAvgMs = totalStats.avgMs;
		cachedTotalP95Ms = totalStats.p95Ms;
		cachedTotalP99Ms = totalStats.p99Ms;

		for (auto& group : cachedGroups) {
			if (!group.passes.empty()) {
				if (auto it = groupSampleTotals.find(group.name); it != groupSampleTotals.end()) {
					const auto groupStats = it->second.GetStats();
					group.totalAvgMs = groupStats.avgMs;
					group.totalP95Ms = groupStats.p95Ms;
					group.totalP99Ms = groupStats.p99Ms;
				}
			}

			cachedMaxAvgMs = std::max(cachedMaxAvgMs, group.totalAvgMs);
			cachedMaxP95Ms = std::max(cachedMaxP95Ms, group.totalP95Ms);
			cachedMaxP99Ms = std::max(cachedMaxP99Ms, group.totalP99Ms);
		}
	}

	if (cachedGroups.empty()) {
		ImGui::TextDisabled("No %s timing samples available.", cpuMode ? "CPU" : "GPU");
		Util::AddTooltip("Enter the game world and allow profiling to collect samples. Missing samples do not indicate zero rendering cost.");
		return;
	}
	if (fullProfilerPage)
		ImGui::TextWrapped("Instrumented %s total: %.3f ms | P95: %.3f ms | P99: %.3f ms",
			cpuMode ? "CPU" : "GPU", cachedTotalAvgMs, cachedTotalP95Ms, cachedTotalP99Ms);
	if (showTable)
		RenderTimingDetails();
	else
		RenderGraph();
}

void ProfilingRenderer::RenderTimingDetails()
{
	const auto available = ImGui::GetContentRegionAvail();
	const auto& style = ImGui::GetStyle();
	const float line = ImGui::GetTextLineHeightWithSpacing();
	const float row = ImGui::GetTextLineHeight() + style.CellPadding.y * 2;
	const float graphHeight = std::min(kCompactGraphHeight * Util::GetUIScale(), row * kMinimumPassTableRows);
	const float minimumGraphWidth = (kMinimumHistoryWidth + kMinimumLegendWidth) * Util::GetUIScale();
	const float minimumTableWidth = GetPassTableMinimumWidth();
	const float gap = style.CellPadding.x * 2;
	const auto tableHeight = [&](float remaining) {
		return std::clamp(remaining - line * 2, row * kMinimumPassTableRows, row * kMaximumPassTableRows);
	};
	if (available.x >= minimumGraphWidth + minimumTableWidth + gap &&
		ImGui::BeginTable("##ProfilingDetails", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
		const SKSE::stl::scope_exit endTable([] { ImGui::EndTable(); });
		const float graphWidth = std::clamp(available.x * kTimingHistoryWidthFraction, minimumGraphWidth, available.x - minimumTableWidth - gap);
		ImGui::TableSetupColumn("History", ImGuiTableColumnFlags_WidthFixed, graphWidth);
		ImGui::TableSetupColumn("Passes", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableNextColumn();
		RenderGraph(graphHeight);
		ImGui::TableNextColumn();
		RenderPassTable(tableHeight(available.y));
		return;
	}
	RenderGraph(graphHeight);
	RenderPassTable(tableHeight(ImGui::GetContentRegionAvail().y));
}

void ProfilingRenderer::RenderPassTable(float height)
{
	const float minimumWidth = GetPassTableMinimumWidth();
	const bool scroll = ImGui::GetContentRegionAvail().x < minimumWidth;
	if (ImGui::BeginTable("##Profiler", 5,
			ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_ScrollY |
				(scroll ? ImGuiTableFlags_ScrollX : ImGuiTableFlags_None),
			ImVec2(0.0f, height), scroll ? minimumWidth : 0)) {
		const SKSE::stl::scope_exit endTable([] { ImGui::EndTable(); });
		ImGui::TableSetupScrollFreeze(0, 1);
		SetupTimingTableColumns(0, true);
		ImGui::TableHeadersRow();

		for (const auto& group : cachedGroups) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();

			if (group.passes.empty()) {
				RenderColorMarker(GetGroupColor(group.name));
				ImGui::TreeNodeEx(group.name.c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
				Util::AddTooltip(group.name.c_str());
				ImGui::TableNextColumn();
				TextHeat("%.3f", group.totalAvgMs, cachedMaxAvgMs);
				ImGui::TableNextColumn();
				TextHeat("%.3f", group.totalP95Ms, cachedMaxP95Ms);
				ImGui::TableNextColumn();
				TextHeat("%.3f", group.totalP99Ms, cachedMaxP99Ms);
				ImGui::TableNextColumn();
				if (cachedTotalAvgMs > 0.0f)
					TextHeat("%5.1f", (group.totalAvgMs / cachedTotalAvgMs) * 100.0f, 100.0f);
			} else {
				const ImU32 groupColor = GetGroupColor(group.name);
				RenderColorMarker(groupColor);
				bool open = ImGui::TreeNodeEx(group.name.c_str(), 0);
				Util::AddTooltip(group.name.c_str());
				ImGui::TableNextColumn();
				TextHeat("%.3f", group.totalAvgMs, cachedMaxAvgMs);
				ImGui::TableNextColumn();
				TextHeat("%.3f", group.totalP95Ms, cachedMaxP95Ms);
				ImGui::TableNextColumn();
				TextHeat("%.3f", group.totalP99Ms, cachedMaxP99Ms);
				ImGui::TableNextColumn();
				if (cachedTotalAvgMs > 0.0f)
					TextHeat("%5.1f", (group.totalAvgMs / cachedTotalAvgMs) * 100.0f, 100.0f);
				if (open) {
					for (const auto& pass : group.passes) {
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						RenderColorMarker(groupColor);
						ImGui::TreeNodeEx(pass.label.c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
						Util::AddTooltip(pass.label.c_str());
						ImGui::TableNextColumn();
						TextHeat("%.3f", pass.avgMs, cachedMaxAvgMs);
						ImGui::TableNextColumn();
						TextHeat("%.3f", pass.p95Ms, cachedMaxP95Ms);
						ImGui::TableNextColumn();
						TextHeat("%.3f", pass.p99Ms, cachedMaxP99Ms);
						ImGui::TableNextColumn();
						if (cachedTotalAvgMs > 0.0f)
							TextHeat("%5.1f", (pass.avgMs / cachedTotalAvgMs) * 100.0f, 100.0f);
					}
					ImGui::TreePop();
				}
			}
		}
	}
}

void ProfilingRenderer::RenderFeatureTimers(const std::string& featurePrefix)
{
	if (!CanProfileFeature(featurePrefix))
		return;
	if (const auto* reason = GetProfilingDisabledReason()) {
		MenuUI::PageNotice(reason, MenuUI::NoticeKind::Unavailable);
		return;
	}
	const auto* view = Util::FeatureProfiling::Find(featurePrefix);
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Live timings", view ? view->coverage : nullptr);
	auto& profiler = (*globals::profiler);
	auto& featureMode = featureTimingModes[featurePrefix];

	int mode = static_cast<int>(featureMode);
	const MenuUI::Choice choices[] = {
		{ "off", "Off", "Stop live profiling", "No feature timing capture." },
		{ "gpu", "GPU", "Graphics-card timings", "Show instrumented graphics-card pass timings." },
		{ "cpu", "CPU", "Processor timings", "Show CPU updates and rendering submission timings." }
	};
	const int chosen = MenuUI::ChoiceCards("FeatureTimingMode", mode, choices);
	if (chosen >= 0)
		mode = chosen;

	mode = std::clamp(mode, static_cast<int>(FeatureTimingMode::Off), static_cast<int>(FeatureTimingMode::CPU));
	if (chosen >= 0 && featureMode != static_cast<FeatureTimingMode>(mode)) {
		featureMode = static_cast<FeatureTimingMode>(mode);
		if (auto it = featureGraphs.find(featurePrefix); it != featureGraphs.end()) {
			it->second.gpuGate.Reset();
			it->second.cpuGate.Reset();
		}
	}

	if (featureMode == FeatureTimingMode::Off) {
		MenuUI::PageNotice("Feature profiling is off.", MenuUI::NoticeKind::Unavailable);
		return;
	}

	profiler.RequestCapture(featurePrefix == "NeuralRendering" ?
								(featureMode == FeatureTimingMode::GPU ? Profiler::CaptureMode::GPU : Profiler::CaptureMode::CPU) :
								Profiler::CaptureMode::Both);
	RenderFeatureTimingData(featurePrefix, featureMode, true);
}

void ProfilingRenderer::RenderFeaturePerformanceSummary(const std::string& featurePrefix)
{
	if (!CanProfileFeature(featurePrefix))
		return;
	if (const auto* reason = GetProfilingDisabledReason()) {
		MenuUI::PageNotice(reason, MenuUI::NoticeKind::Unavailable);
		return;
	}
	MenuUI::SectionPanelScope sectionPanels;
	if (const auto* view = Util::FeatureProfiling::Find(featurePrefix))
		MenuUI::SectionHeading("Current timings", view->coverage);
	RenderFeatureTimingData(featurePrefix, FeatureTimingMode::GPU, false);
	RenderFeatureTimingData(featurePrefix, FeatureTimingMode::CPU, false);
}

ProfilingRenderer::PerformanceTimingSummary ProfilingRenderer::CaptureFrameTimingSummary(bool requestCapture, bool includeSamples)
{
	PerformanceTimingSummary summary;
	summary.frameCount = globals::state ? globals::state->frameCount : 0;
	if (!globals::profiler) {
		return summary;
	}

	auto& profiler = (*globals::profiler);
	if (requestCapture && !profiler.IsUserEnabled())
		profiler.SetUserEnabled(true);
	if (requestCapture)
		profiler.RequestCapture();

	if (globals::game::isVR) {
		CaptureOpenVRGameTiming(summary, std::chrono::steady_clock::now(), includeSamples);
	} else {
		summary.frameMs = GetAverageGameFrameMs(summary.frameSampleMs, summary.hasFrameSample);
		CaptureFlatGameTiming(profiler, summary, includeSamples);
	}
	NormalizeGameFrameTiming(summary);
	summary.valid = summary.hasFrameSample || summary.hasGameGpuSample || summary.hasGameCpuSample;
	return summary;
}

ProfilingRenderer::PerformanceTimingSummary ProfilingRenderer::CapturePerformanceTimingSummary(const std::vector<std::string>& featurePrefixes, bool requestCapture)
{
	auto summary = CaptureFrameTimingSummary(requestCapture);
	if (!globals::profiler)
		return summary;
	auto& profiler = *globals::profiler;

	struct TimingBucket
	{
		DisplayTimingSampleAccumulator gpuSamples;
		DisplayTimingSampleAccumulator cpuSamples;
	};

	for (const auto& featurePrefix : featurePrefixes) {
		summary.features.try_emplace(featurePrefix);
	}
	auto isRequestedFeatureRoot = [&](const std::string& rootName) {
		if (featurePrefixes.empty())
			return true;

		for (const auto& featurePrefix : featurePrefixes) {
			if (featurePrefix == rootName)
				return true;
		}

		return false;
	};

	std::unordered_map<std::string, TimingBucket> timingBuckets;
	DisplayTimingSampleAccumulator gpuTotalSamples;
	DisplayTimingSampleAccumulator cpuTotalSamples;
	for (const auto& result : profiler.GetResults(false)) {
		if (!result.valid || !HasAnyLiveTimingMode(result))
			continue;

		const std::string rootName(Profiler::GetTimerRootName(result.name));
		if (!isRequestedFeatureRoot(rootName))
			continue;

		auto& bucket = timingBuckets[rootName];
		if (HasLiveTimingMode(result, false)) {
			std::array<float, kDisplayedRollingFrameCount> samples{};
			const uint32_t sampleCount =
				CollectDisplayTimingSamples(result, false, samples, DisplayTimingContribution::Outermost);
			bucket.gpuSamples.Add(samples, sampleCount);
			const auto selfCount = CollectDisplayTimingSamples(result, false, samples);
			gpuTotalSamples.Add(samples, selfCount);
		}

		if (HasLiveTimingMode(result, true)) {
			std::array<float, kDisplayedRollingFrameCount> samples{};
			const uint32_t sampleCount =
				CollectDisplayTimingSamples(result, true, samples, DisplayTimingContribution::Outermost);
			bucket.cpuSamples.Add(samples, sampleCount);
			const auto selfCount = CollectDisplayTimingSamples(result, true, samples);
			cpuTotalSamples.Add(samples, selfCount);
		}
	}

	if (gpuTotalSamples.HasSamples())
		summary.gpuTotalMs = gpuTotalSamples.GetStats(false).avgMs;
	if (cpuTotalSamples.HasSamples())
		summary.cpuTotalMs = cpuTotalSamples.GetStats(false).avgMs;
	for (const auto& [rootName, bucket] : timingBuckets) {
		const auto gpuStats = bucket.gpuSamples.GetStats(false);
		const auto cpuStats = bucket.cpuSamples.GetStats(false);
		const bool hasGpu = bucket.gpuSamples.HasSamples();
		const bool hasCpu = bucket.cpuSamples.HasSamples();
		for (const auto& featurePrefix : featurePrefixes) {
			if (rootName != featurePrefix)
				continue;

			auto& totals = summary.features[featurePrefix];
			if (hasGpu) {
				totals.gpuAvgMs += gpuStats.avgMs;
				totals.hasGpu = true;
			}
			if (hasCpu) {
				totals.cpuAvgMs += cpuStats.avgMs;
				totals.hasCpu = true;
			}
			break;
		}
	}
	NormalizeGameFrameTiming(summary);
	summary.valid =
		summary.frameMs > 0.0f ||
		summary.hasFrameSample ||
		summary.hasGameGpu ||
		summary.hasGameCpu ||
		summary.hasGameGpuSample ||
		summary.hasGameCpuSample ||
		summary.gpuTotalMs > 0.0f ||
		summary.cpuTotalMs > 0.0f;
	return summary;
}

nlohmann::json ProfilingRenderer::GetFrameTimingDefinitions()
{
	using json = nlohmann::json;
	const bool openCompositeTiming = Util::OpenCompositeTiming::IsRuntime();
	return {
		{ "version", openCompositeTiming ? Util::OpenCompositeTiming::kDefinitionVersion : Util::VRFrameTiming::kDefinitionVersion },
		{ "source", openCompositeTiming ? "opencomposite_application" : globals::game::isVR ? "steamvr" :
																							  "flat" },
		{ "runtime", globals::game::isVR ? "vr" : "flat" },
		{ "clock", openCompositeTiming ? "steady_clock" : globals::game::isVR ? "openvr_system_time" :
																				"qpc" },
		{ "frame", openCompositeTiming ? "steady-clock pose-ready cadence" : globals::game::isVR ? "OpenVR ClientFrameIntervalMs" :
																								   "game frame cadence" },
		{ "gpu", openCompositeTiming ? "D3D11 poses-ready to final-eye-submit GPU; excludes OpenXR compositor" : globals::game::isVR ? "OpenVR TotalRenderGpuMs" :
																																	   "D3D11 whole-frame GPU" },
		{ "cpu", openCompositeTiming ? "steady-clock poses-ready to final-eye-submit CPU" : globals::game::isVR ? "OpenVR NewFrameReadyMs - NewPosesReadyMs + CompositorRenderCpuMs" :
																												  "QPC render-to-present CPU" },
		{ "displayWindowMs", globals::game::isVR ? json(Util::VRFrameTiming::kDisplayWindowSeconds * 1000.0) : json(nullptr) },
		{ "displayStatistic", globals::game::isVR ? "mean and peak" : "mean of 60 samples" },
		{ "comparisonStatistic", "mean difference with standard error" },
		{ "completionLagFrames", openCompositeTiming ? json(nullptr) : json(globals::game::isVR ? Util::VRFrameTiming::kCompletionLagFrames : 0) },
		{ "gpuCompletion", openCompositeTiming ? "asynchronous timestamp queries; unavailable after 250 ms" : "runtime" },
	};
}
